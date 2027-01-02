/***********************************************************************
 *          c_doccenter.c
 *          Doccenter GClass.
 *
 *          Keep private documents in an encrypted store, and give each one
 *          to who can read it.
 *
 *          The documents come from `sources`, git repositories or directories
 *          of the node. Each source has a C_DOCUMENT_SOURCE that brings them
 *          to memory. This gclass keeps them in `treedb_doccenter`, and that
 *          store is encrypted with the file of keys `keys_file`.
 *
 *          What of the store is in clear: see "What the store can encrypt" in
 *          DESIGN-encryption-at-rest.md. The key of a record is the name of a
 *          directory, so a document has a number for id, and its path goes
 *          inside the record. The id of a source is in clear.
 *
 *          The permission `read-documents` has the parameter `source`: a role
 *          gives one source, or a list of them. Every command and every event
 *          asks it, and a source that the user cannot read is answered as one
 *          that does not exist.
 *
 *          No timer reads the sources. A source is read when the yuno plays,
 *          and when a client asks for it (refresh-source), at most once each
 *          `min_refresh_seconds`. The end is told to everybody who can read
 *          the source, with EV_SOURCE_UPDATED.
 *
 *          Copyright (c) 2027, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <stdio.h>
#include <limits.h>
#include <string.h>

#include "document_paths.h"
#include "memory_directory.h"
#include "c_document_source.h"
#include "c_doccenter.h"
#include "treedb_schema_doccenter.c"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define TREEDB_NAME     "treedb_doccenter"
#define SOURCE_ID_MAX   64
#define TITLE_MAX       200
#define OPENING_MAX     800     // bytes of the start of a document, for the home page

/***************************************************************************
 *              Structures
 ***************************************************************************/

/***************************************************************************
 *              Prototypes
 ***************************************************************************/

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
PRIVATE json_t *cmd_help(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_authzs(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_list_sources(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_list_documents(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_get_document(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_refresh_source(hgobj gobj, const char *cmd, json_t *kw, hgobj src);

PRIVATE sdata_desc_t pm_help[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "cmd",          0,              0,          "command about you want help."),
SDATAPM (DTP_INTEGER,   "level",        0,              0,          "command search level in childs"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_authzs[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "authz",        0,              0,          "permission to search"),
SDATAPM (DTP_STRING,    "service",      0,              0,          "Service where to search the permission. If empty print all service's permissions"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_source[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "source",       SDF_REQUIRED,   0,          "The id of the source"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_get_document[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "source",       SDF_REQUIRED,   0,          "The id of the source"),
SDATAPM (DTP_STRING,    "document",     SDF_REQUIRED,   0,          "The path of the document, as list-documents gives it"),
SDATA_END()
};

PRIVATE const char *a_help[] = {"h", "?", 0};

PRIVATE sdata_desc_t command_table[] = {
/*-CMD---type-----------name----------------flag------------alias---items-----------json_fn-------------description---------- */
SDATACM (DTP_SCHEMA,    "help",                             a_help, pm_help,        cmd_help,           "Command's help"),
SDATACM2 (DTP_SCHEMA,   "authzs",           0,              0,      pm_authzs,      cmd_authzs,         "Authorization's help"),
SDATACM2 (DTP_SCHEMA,   "list-sources",     SDF_AUTHZ_X,    0,      0,              cmd_list_sources,   "List the sources that the user can read, and how the last read of each one ended"),
SDATACM2 (DTP_SCHEMA,   "list-documents",   SDF_AUTHZ_X,    0,      pm_source,      cmd_list_documents, "List the documents of a source, and its home page"),
SDATACM2 (DTP_SCHEMA,   "get-document",     SDF_AUTHZ_X,    0,      pm_get_document,cmd_get_document,   "Get a document with its content"),
SDATACM2 (DTP_SCHEMA,   "refresh-source",   SDF_AUTHZ_X,    0,      pm_source,      cmd_refresh_source, "Read a source again, at most once each min_refresh_seconds. The end comes with the event EV_SOURCE_UPDATED"),
SDATA_END()
};

/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type------------name--------------------flag--------default-----description---------- */
SDATA (DTP_STRING,      "__username__",         SDF_RD,     "",         "The user of the yuno: its own commands to its C_TREEDB are asked with it"),
SDATA (DTP_LIST,        "sources",              SDF_RD,     "[]",       "The sources: [{id, title, home, and the attributes of C_DOCUMENT_SOURCE: type, url, branch, ssh_key_file, ssh_known_hosts_file, directory, include, exclude}]. The id (a-z, 0-9, - and _) is a name of a directory of the store, in clear. home: the sections of the home page, [{title, include, exclude}]"),
SDATA (DTP_STRING,      "keys_file",            SDF_RD,     "",         "Encryption at rest of the documents: the path of the file with the keys of the store, never the keys (create-store-key of the agent makes it). With a file that is not there the yuno ends and says why. Empty: a store in clear, with a WARNING at each start"),
SDATA (DTP_LIST,        "own_memory_paths",     SDF_RD|SDF_PERSIST, "[]", "The memory_path of the sources that have one of their own, written at each start. The next start removes what a yuno that died left there, also for a source that is not in the configuration then"),
SDATA (DTP_INTEGER,     "min_refresh_seconds",  SDF_RD,     "30",       "Seconds between two reads of a source, whoever asks for them"),
SDATA (DTP_POINTER,     "user_data",            0,          0,          "user data"),
SDATA (DTP_POINTER,     "user_data2",           0,          0,          "more user data"),
SDATA (DTP_POINTER,     "subscriber",           0,          0,          "Subscriber of output-events"),
SDATA_END()
};

/*---------------------------------------------*
 *      GClass trace levels
 *---------------------------------------------*/
enum {
    TRACE_READS = 0x0001,
};
PRIVATE const trace_level_t s_user_trace_level[16] = {
{"reads",       "Trace what each read of a source changes in the store. Never a content"},
{0, 0},
};

/*---------------------------------------------*
 *      GClass authz levels
 *---------------------------------------------*/
PRIVATE sdata_desc_t pm_authz_read_documents[] = {
/*-PM-----type--------------name----------------flag--------authpath--------description-- */
SDATAPM0 (DTP_STRING,       "source",           0,          "",             "The id of the source"),
SDATA_END()
};
PRIVATE sdata_desc_t authz_table[] = {
/*-AUTHZ-- type---------name----------------flag----alias---items-------------------description--*/
SDATAAUTHZ (DTP_SCHEMA, "read-documents",   0,      0,      pm_authz_read_documents, "Permission to read the documents of a source, to refresh it, and to hear that it changed"),
SDATA_END()
};

/*---------------------------------------------*
 *              Private data
 *---------------------------------------------*/
typedef struct _PRIVATE_DATA {
    hgobj gobj_treedbs;
    hgobj gobj_treedb;
    hgobj gobj_input_side;
    json_t *sources;    // {source: {title, home, commit, changed_at, read_at, result, comment, failed_at, next_read, skipped}}
    json_t *documents;  // {source: {path: {id, digest, title, opening, size, changed_at}}}
} PRIVATE_DATA;





                    /******************************
                     *      Framework Methods
                     ******************************/




/***************************************************************************
 *  A name that can be a directory and go in a script
 ***************************************************************************/
PRIVATE BOOL valid_source_id(const char *id)
{
    if(empty_string(id) || strlen(id) > SOURCE_ID_MAX) {
        return FALSE;
    }
    return id[strspn(id, "abcdefghijklmnopqrstuvwxyz0123456789-_")] == 0 && id[0] != '-';
}

/***************************************************************************
 *  One C_DOCUMENT_SOURCE for each source of the configuration
 ***************************************************************************/
PRIVATE void create_sources(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    size_t idx; json_t *jn_config;
    json_array_foreach(gobj_read_json_attr(gobj, "sources"), idx, jn_config) {
        const char *id = json_string_value(json_object_get(jn_config, "id"));
        if(!valid_source_id(id) || json_object_get(priv->sources, id)) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "A source with no valid id, or with the id of another one: it is left out",
                "source",       "%s", id? id : "",
                "idx",          "%d", (int)idx,
                NULL
            );
            continue;
        }
        const char *title = json_string_value(json_object_get(jn_config, "title"));
        json_t *jn_home = json_object_get(jn_config, "home");
        json_t *kw_source = json_deep_copy(jn_config);
        const char *not_of_source[] = {"id", "title", "home", 0};
        for(int i=0; not_of_source[i]; i++) {
            json_object_del(kw_source, not_of_source[i]);
        }
        if(!gobj_create_pure_child(id, C_DOCUMENT_SOURCE, kw_source, gobj)) {
            continue;   // Error already logged
        }
        json_object_set_new(priv->sources, id, json_pack("{s:s, s:O, s:s, s:I, s:I, s:s, s:s, s:I, s:I, s:[]}",
            "title", empty_string(title)? id : title,
            "home", json_is_array(jn_home)? jn_home : json_null(),
            "commit", "",
            "changed_at", (json_int_t)0,
            "read_at", (json_int_t)0,
            "result", "",
            "comment", "",
            "failed_at", (json_int_t)0,
            "next_read", (json_int_t)0,
            "skipped"
        ));
        json_object_set_new(priv->documents, id, json_object());
    }
}

/***************************************************************************
 *      Framework Method create
 ***************************************************************************/
PRIVATE void mt_create(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_write_str_attr(gobj, "__username__", gobj_read_str_attr(gobj_yuno(), "__username__"));
    priv->sources = json_object();
    priv->documents = json_object();
    create_sources(gobj);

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
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    JSON_DECREF(priv->sources)
    JSON_DECREF(priv->documents)
}

/***************************************************************************
 *      Framework Method start
 ***************************************************************************/
PRIVATE int mt_start(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->gobj_input_side = gobj_find_service("__input_side__", TRUE);
    if(priv->gobj_input_side) {
        gobj_subscribe_event(priv->gobj_input_side, 0, 0, gobj);
    }
    return 0;
}

/***************************************************************************
 *      Framework Method stop
 ***************************************************************************/
PRIVATE int mt_stop(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->gobj_input_side) {
        gobj_unsubscribe_event(priv->gobj_input_side, 0, 0, gobj);
        priv->gobj_input_side = 0;
    }
    return 0;
}

/***************************************************************************
 *  This is all that an encrypted store needs: the path of its file of keys,
 *  in the `keys_file` of the service that opens it.
 ***************************************************************************/
PRIVATE int open_store(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *keys_file = gobj_read_str_attr(gobj, "keys_file");
    if(empty_string(keys_file)) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "The documents are kept in clear: this yuno has no keys_file",
            NULL
        );
    }

    char path[PATH_MAX];
    if(!yuneta_realm_store_dir(
        path,
        sizeof(path),
        gobj_yuno_role(),
        gobj_yuno_realm_owner(),
        gobj_yuno_realm_id(),
        "",  // tenant
        "",  // gclass-treedb controls the directories
        TRUE
    )) {
        gobj_log_critical(gobj, LOG_OPT_EXIT_ZERO,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot build or create the store directory",
            NULL
        );
        return -1;
    }
    priv->gobj_treedbs = gobj_create_service(
        "treedbs",
        C_TREEDB,
        json_pack("{s:s, s:s, s:s, s:b, s:i, s:i, s:i}",
            "path", path,
            "keys_file", keys_file,
            "filename_mask", "%Y",
            "master", 1,
            "xpermission", 02770,
            "rpermission", 0660,
            "exit_on_error", LOG_OPT_EXIT_ZERO
        ),
        gobj
    );
    gobj_subscribe_event(priv->gobj_treedbs, 0, 0, gobj);
    gobj_start_tree(priv->gobj_treedbs);

    helper_quote2doublequote(treedb_schema_doccenter);
    json_t *jn_schema = legalstring2json(treedb_schema_doccenter, TRUE);
    if(!jn_schema || parse_schema(jn_schema) < 0) {
        gobj_log_critical(gobj, LOG_OPT_EXIT_ZERO,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_APP,
            "msg",          "%s", "The schema of the store is not good",
            NULL
        );
        return -1;
    }
    json_t *jn_resp = gobj_command(
        priv->gobj_treedbs,
        "open-treedb",
        json_pack("{s:s, s:i, s:s, s:o, s:b}",
            "filename_mask", "%Y",
            "exit_on_error", LOG_OPT_EXIT_ZERO,
            "treedb_name", TREEDB_NAME,
            "treedb_schema", jn_schema,
            "impose_c_schema", 1
        ),
        gobj
    );
    if(kw_get_int(gobj, jn_resp, "result", -1, KW_REQUIRED) < 0) {
        gobj_log_critical(gobj, LOG_OPT_EXIT_ZERO,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "The store of the documents does not open",
            "comment",      "%s", kw_get_str(gobj, jn_resp, "comment", "", 0),
            NULL
        );
        JSON_DECREF(jn_resp)
        return -1;
    }
    JSON_DECREF(jn_resp)
    priv->gobj_treedb = gobj_find_service(TREEDB_NAME, TRUE);
    if(!priv->gobj_treedb) {
        return -1;  // Error already logged
    }

    /*
     *  An old copy of the file of keys, or none in a store that was
     *  encrypted: what is read is not all that is there
     */
    json_t *jn_keys_info = tranger2_keys_info(gobj_read_pointer_attr(priv->gobj_treedb, "tranger"));
    BOOL reads_all = kw_get_bool(gobj, jn_keys_info, "reads_all", 0, KW_REQUIRED);
    JSON_DECREF(jn_keys_info)
    if(!reads_all) {
        gobj_log_critical(gobj, LOG_OPT_EXIT_ZERO,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TRANGER,
            "msg",          "%s", "The store of the documents is encrypted, and its keys do not read all of it",
            "keys_file",    "%s", keys_file,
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
PRIVATE void close_store(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->gobj_treedb) {
        priv->gobj_treedb = 0;
        json_decref(gobj_command(
            priv->gobj_treedbs,
            "close-treedb",
            json_pack("{s:s}",
                "treedb_name", TREEDB_NAME
            ),
            gobj
        ));
    }
    if(priv->gobj_treedbs) {
        gobj_unsubscribe_event(priv->gobj_treedbs, 0, 0, gobj);
        gobj_stop_tree(priv->gobj_treedbs);
        EXEC_AND_RESET(gobj_destroy, priv->gobj_treedbs)
    }
}

/***************************************************************************
 *  Length of `text` cut at `max` bytes, never in the middle of a character
 ***************************************************************************/
PRIVATE size_t utf8_cut(const char *text, size_t len, size_t max)
{
    if(len <= max) {
        return len;
    }
    while(max > 0 && ((unsigned char)text[max] & 0xC0) == 0x80) {
        max--;
    }
    return max;
}

/***************************************************************************
 *  The title of a document is its first heading `# `, out of a block of
 *  code. The opening is what comes after it, whole lines only. Both are
 *  markdown.
 ***************************************************************************/
PRIVATE void title_and_opening(const char *content, json_t **jn_title, json_t **jn_opening)
{
    const char *title = NULL;
    size_t title_len = 0;
    const char *opening = content;
    BOOL in_code = FALSE;

    for(const char *line = content; *line; ) {
        size_t len = strcspn(line, "\n");
        if(strncmp(line, "```", 3)==0 || strncmp(line, "~~~", 3)==0) {
            in_code = !in_code;
        } else if(!in_code && strncmp(line, "# ", 2)==0) {
            title = line + 2;
            title_len = len - 2;
            opening = line + len;
            break;
        }
        line += len;
        if(*line) {
            line++;
        }
    }
    while(title_len > 0 && strchr(" \t\r#", title[title_len - 1])) {
        title_len--;
    }
    *jn_title = json_stringn(title? title : "", utf8_cut(title? title : "", title_len, TITLE_MAX));

    opening += strspn(opening, "\r\n");
    size_t opening_len = strlen(opening);
    if(opening_len > OPENING_MAX) {
        size_t cut = OPENING_MAX;
        while(cut > 0 && opening[cut - 1] != '\n') {
            cut--;
        }
        opening_len = cut > 0? cut : utf8_cut(opening, opening_len, OPENING_MAX);
    }
    *jn_opening = json_stringn(opening, opening_len);
}

/***************************************************************************
 *  What is kept in memory of a document, to list it without its content
 ***************************************************************************/
PRIVATE void index_document(hgobj gobj, const char *source, json_t *node)   // node not owned
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_title = 0;
    json_t *jn_opening = 0;
    title_and_opening(kw_get_str(gobj, node, "content", "", KW_REQUIRED), &jn_title, &jn_opening);
    json_object_set_new(
        json_object_get(priv->documents, source),
        kw_get_str(gobj, node, "path", "", KW_REQUIRED),
        json_pack("{s:s, s:s, s:o, s:o, s:I, s:I}",
            "id", kw_get_str(gobj, node, "id", "", KW_REQUIRED),
            "digest", kw_get_str(gobj, node, "digest", "", KW_REQUIRED),
            "title", jn_title,
            "opening", jn_opening,
            "size", kw_get_int(gobj, node, "size", 0, KW_REQUIRED),
            "changed_at", kw_get_int(gobj, node, "changed_at", 0, KW_REQUIRED)
        )
    );
}

/***************************************************************************
 *  Where a source reads its documents. It is kept with them in the store
 ***************************************************************************/
PRIVATE json_t *origin_of_source(hgobj gobj, const char *source)
{
    hgobj gobj_source = gobj_child_by_name(gobj, source);
    const char *type = gobj_read_str_attr(gobj_source, "type");
    if(strcmp(type, "directory")==0) {
        return json_sprintf("%s %s", type, gobj_read_str_attr(gobj_source, "directory"));
    }
    return json_sprintf("%s %s %s", type,
        gobj_read_str_attr(gobj_source, "url"), gobj_read_str_attr(gobj_source, "branch"));
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int delete_document_node(hgobj gobj, json_t *node)  // node not owned
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    return gobj_delete_node(
        priv->gobj_treedb,
        "documents",
        json_pack("{s:O}", "id", json_object_get(node, "id")),
        json_pack("{s:b}", "force", 1),
        gobj
    );
}

/***************************************************************************
 *  What the store gives is what the configuration of now lets give, before
 *  any read: the next one can fail. So the documents that its patterns do
 *  not serve are removed, and all of them when they come from another origin
 *  (the same id, with another repository or directory).
 *
 *  The store holds a document more than once only after a write that was cut
 *  in two: the second one is removed.
 ***************************************************************************/
PRIVATE void load_index(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_other_origin = json_object();    // {source: the origin of now}
    const char *source; json_t *jn_source;
    json_object_foreach(priv->sources, source, jn_source) {
        json_object_clear(json_object_get(priv->documents, source));
        json_t *jn_origin = origin_of_source(gobj, source);
        json_t *node = gobj_get_node(priv->gobj_treedb, "sources",
            json_pack("{s:s}", "id", source), 0, gobj);
        if(!node) {
            node = gobj_create_node(priv->gobj_treedb, "sources",
                json_pack("{s:s, s:O}", "id", source, "origin", jn_origin), 0, gobj);
        }
        BOOL same_origin = node && json_equal(json_object_get(node, "origin"), jn_origin);
        if(!same_origin) {
            json_object_set(jn_other_origin, source, jn_origin);
        }
        json_object_set_new(jn_source, "commit",
            json_string(same_origin? kw_get_str(gobj, node, "commit", "", 0) : ""));
        json_object_set_new(jn_source, "changed_at",
            json_integer(same_origin? kw_get_int(gobj, node, "changed_at", 0, 0) : 0));
        JSON_DECREF(node)
        JSON_DECREF(jn_origin)
    }

    json_t *jn_removed = json_object();     // {source: how many}
    json_t *jn_failed = json_object();      // {source: how many could not be removed}
    json_t *jn_unknown = json_object();     // {source that is not in the configuration: how many}

    json_t *nodes = gobj_list_nodes(priv->gobj_treedb, "documents", 0,
        json_pack("{s:b}", "fkey_only_id", 1), gobj);
    size_t idx; json_t *node;
    json_array_foreach(nodes, idx, node) {
        json_t *jn_fkey = json_object_get(node, "source");
        if(json_is_array(jn_fkey)) {
            jn_fkey = json_array_get(jn_fkey, 0);
        }
        source = json_string_value(jn_fkey);
        json_t *documents = json_object_get(priv->documents, source? source : "");
        if(!documents) {
            json_object_set_new(jn_unknown, source? source : "", json_integer(
                json_integer_value(json_object_get(jn_unknown, source? source : "")) + 1
            ));
            continue;
        }
        const char *path = kw_get_str(gobj, node, "path", "", KW_REQUIRED);
        hgobj gobj_source = gobj_child_by_name(gobj, source);
        BOOL other_origin = json_object_get(jn_other_origin, source)? TRUE : FALSE;
        if(other_origin || !path_is_served(
            gobj_read_json_attr(gobj_source, "include"), gobj_read_json_attr(gobj_source, "exclude"), path
        )) {
            json_t *jn_count = delete_document_node(gobj, node) < 0? jn_failed : jn_removed;
            json_object_set_new(jn_count, source, json_integer(
                json_integer_value(json_object_get(jn_count, source)) + 1
            ));
            continue;
        }
        if(json_object_get(documents, path)) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "A document is twice in the store: the second one is removed",
                "source",       "%s", source,
                "id",           "%s", kw_get_str(gobj, node, "id", "", 0),
                NULL
            );
            delete_document_node(gobj, node);
            continue;
        }
        index_document(gobj, source, node);
    }
    JSON_DECREF(nodes)

    json_t *jn_origin;
    json_object_foreach(jn_other_origin, source, jn_origin) {
        if(json_object_get(jn_failed, source)) {
            continue;   // Error already logged. The next start removes them
        }
        json_t *node2 = gobj_update_node(priv->gobj_treedb, "sources",
            json_pack("{s:s, s:O, s:s}", "id", source, "origin", jn_origin, "commit", ""), 0, gobj);
        JSON_DECREF(node2)  // Error already logged
    }
    json_t *jn_count;
    json_object_foreach(jn_removed, source, jn_count) {
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", json_object_get(jn_other_origin, source)?
                "The source reads from another place now: the documents of the last one are removed" :
                "The configuration does not serve these documents now: they are removed",
            "source",       "%s", source,
            "documents",    "%d", (int)json_integer_value(jn_count),
            NULL
        );
    }
    json_object_foreach(jn_unknown, source, jn_count) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "The store has documents of a source that is not in the configuration: nobody can read them, and they stay",
            "source",       "%s", source,
            "documents",    "%d", (int)json_integer_value(jn_count),
            NULL
        );
    }
    JSON_DECREF(jn_other_origin)
    JSON_DECREF(jn_removed)
    JSON_DECREF(jn_failed)
    JSON_DECREF(jn_unknown)
}

/***************************************************************************
 *  A yuno that was killed in the middle of a read left a repository in
 *  memory. The source can be out of the configuration now, so this is not a
 *  work of each one, and the yuno keeps the directories that are not the
 *  default one.
 ***************************************************************************/
PRIVATE void remove_left_reads(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    remove_left_memory_directories(gobj, DEFAULT_MEMORY_PATH);

    json_t *jn_done = json_pack("{s:b}", DEFAULT_MEMORY_PATH, 1);
    json_t *jn_own = json_array();
    const char *source; json_t *jn_source;
    json_object_foreach(priv->sources, source, jn_source) {
        const char *memory_path = gobj_read_str_attr(gobj_child_by_name(gobj, source), "memory_path");
        if(!empty_string(memory_path) && !json_object_get(jn_done, memory_path)) {
            json_object_set_new(jn_done, memory_path, json_true());
            json_array_append_new(jn_own, json_string(memory_path));
            remove_left_memory_directories(gobj, memory_path);
        }
    }

    json_t *jn_before = gobj_read_json_attr(gobj, "own_memory_paths");  // not owned
    size_t idx; json_t *jn_path;
    json_array_foreach(jn_before, idx, jn_path) {
        const char *memory_path = json_string_value(jn_path);
        if(!empty_string(memory_path) && !json_object_get(jn_done, memory_path) && is_directory(memory_path)) {
            json_object_set_new(jn_done, memory_path, json_true());
            remove_left_memory_directories(gobj, memory_path);
        }
    }
    if(!json_equal(jn_before, jn_own)) {
        gobj_write_json_attr(gobj, "own_memory_paths", jn_own);
        gobj_save_persistent_attrs(gobj, json_string("own_memory_paths"));  // Error already logged
    }
    JSON_DECREF(jn_own)
    JSON_DECREF(jn_done)
}

/***************************************************************************
 *      Framework Method play
 ***************************************************************************/
PRIVATE int mt_play(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(open_store(gobj) < 0) {
        return -1;  // Error already logged
    }
    load_index(gobj);
    remove_left_reads(gobj);

    const char *source; json_t *jn_source;
    json_object_foreach(priv->sources, source, jn_source) {
        json_object_set_new(jn_source, "next_read", json_integer(0));
        gobj_start(gobj_child_by_name(gobj, source));
    }
    if(json_object_size(priv->sources)==0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "No sources in the configuration: there is no document to give",
            NULL
        );
    }

    if(priv->gobj_input_side) {
        gobj_start_tree(priv->gobj_input_side);
    }

    gobj_post_event(gobj, EV_READ_SOURCE, json_object(), gobj);     // of all of them

    return 0;
}

/***************************************************************************
 *      Framework Method pause
 ***************************************************************************/
PRIVATE int mt_pause(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->gobj_input_side) {
        if(gobj_is_playing(priv->gobj_input_side)) {
            gobj_pause(priv->gobj_input_side);
        }
        gobj_stop_tree(priv->gobj_input_side);
    }
    const char *source; json_t *jn_source;
    json_object_foreach(priv->sources, source, jn_source) {
        gobj_stop(gobj_child_by_name(gobj, source));
    }
    close_store(gobj);

    return 0;
}

/***************************************************************************
 *      Framework Method publication_filter
 *  An event of a source goes only to who can read it NOW
 ***************************************************************************/
PRIVATE BOOL mt_publication_filter(hgobj gobj, gobj_event_t event, json_t *kw, hgobj subscriber)
{
    if(event != EV_SOURCE_UPDATED || !gobj_typeof_gclass(subscriber, C_IEVENT_SRV)) {
        return 1;
    }
    json_t *kw_who = json_object();
    BOOL allowed = gobj_user_has_authz_on(
        gobj,
        "read-documents",
        json_pack("{s:s}", "source", kw_get_str(gobj, kw, "source", "", KW_REQUIRED)),
        kw_who,
        subscriber
    );
    JSON_DECREF(kw_who)
    return allowed? 1 : 0;
}




                    /***************************
                     *      Commands
                     ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_help(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    KW_INCREF(kw);
    json_t *jn_resp = gobj_build_cmds_doc(gobj, kw);
    return msg_iev_build_response(
        gobj,
        0,
        jn_resp,
        0,
        0,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_authzs(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    KW_INCREF(kw)
    json_t *jn_resp = gobj_build_authzs_doc(gobj, cmd, kw);
    return msg_iev_build_response(
        gobj,
        0,
        0,
        0,
        jn_resp,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE BOOL user_may_read(hgobj gobj, const char *source, json_t *kw, hgobj src)
{
    return gobj_user_has_authz_on(
        gobj,
        "read-documents",
        json_pack("{s:s}", "source", source),
        kw,
        src
    );
}

/***************************************************************************
 *  The state of the source that a command names. NULL when there is none,
 *  and NULL too when the user cannot read it: the answer is the same, so it
 *  does not say that the source exists.
 ***************************************************************************/
PRIVATE json_t *source_of_request(hgobj gobj, json_t *kw, hgobj src, const char **source)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    *source = kw_get_str(gobj, kw, "source", "", 0);
    json_t *jn_source = json_object_get(priv->sources, *source);    // a name of a peer is a key, not a path
    if(!jn_source || !priv->gobj_treedb) {
        return NULL;
    }
    if(!user_may_read(gobj, *source, kw, src)) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_AUTH,
            "msg",          "%s", "No permission to read the source",
            "source",       "%s", *source,
            "username",     "%s", kw_get_str(gobj, kw, "__username__", "", 0),
            NULL
        );
        return NULL;
    }
    return jn_source;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *answer_no_source(hgobj gobj, json_t *kw)
{
    return msg_iev_build_response(
        gobj,
        -1,
        json_sprintf("%s: source not found: '%.64s'",
            gobj_yuno_role_plus_name(), kw_get_str(gobj, kw, "source", "", 0)),
        0,
        0,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE BOOL source_is_reading(hgobj gobj, const char *source)
{
    hgobj gobj_source = gobj_child_by_name(gobj, source);
    return gobj_source && !gobj_in_this_state(gobj_source, ST_IDLE);
}

/***************************************************************************
 *  What a client sees of the state of a source
 ***************************************************************************/
PRIVATE json_t *source_row(hgobj gobj, const char *source, json_t *jn_source)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    return json_pack("{s:s, s:O, s:O, s:O, s:O, s:O, s:O, s:O, s:b, s:I}",
        "source", source,
        "title", json_object_get(jn_source, "title"),
        "commit", json_object_get(jn_source, "commit"),
        "changed_at", json_object_get(jn_source, "changed_at"),
        "read_at", json_object_get(jn_source, "read_at"),
        "result", json_object_get(jn_source, "result"),
        "comment", json_object_get(jn_source, "comment"),
        "failed_at", json_object_get(jn_source, "failed_at"),
        "reading", source_is_reading(gobj, source),
        "documents", (json_int_t)json_object_size(json_object_get(priv->documents, source))
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_list_sources(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_data = json_array();
    const char *source; json_t *jn_source;
    json_object_foreach(priv->sources, source, jn_source) {
        if(user_may_read(gobj, source, kw, src)) {
            json_array_append_new(jn_data, source_row(gobj, source, jn_source));
        }
    }
    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: %d sources", gobj_yuno_role_plus_name(), (int)json_array_size(jn_data)),
        0,
        jn_data,
        kw  // owned
    );
}

/***************************************************************************
 *  The sections of the home page, with the start of each document. With no
 *  `home` in the configuration, the README of the root.
 ***************************************************************************/
PRIVATE json_t *home_of_source(hgobj gobj, const char *source, json_t *jn_source)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_sections = json_object_get(jn_source, "home");
    json_t *jn_default = NULL;
    if(!json_is_array(jn_sections)) {
        jn_default = json_pack("[{s:s, s:[s]}]", "title", "", "include", "/README.md");
        jn_sections = jn_default;
    }
    json_t *jn_home = json_array();
    size_t idx; json_t *jn_section;
    json_array_foreach(jn_sections, idx, jn_section) {
        const char *title = json_string_value(json_object_get(jn_section, "title"));
        json_t *jn_list = json_array();
        const char *path; json_t *document;
        json_object_foreach(json_object_get(priv->documents, source), path, document) {
            if(!path_matches_patterns(json_object_get(jn_section, "include"), path) ||
                    path_matches_patterns(json_object_get(jn_section, "exclude"), path)) {
                continue;
            }
            json_array_append_new(jn_list, json_pack("{s:s, s:O, s:O, s:O}",
                "path", path,
                "title", json_object_get(document, "title"),
                "opening", json_object_get(document, "opening"),
                "changed_at", json_object_get(document, "changed_at")
            ));
        }
        json_array_append_new(jn_home, json_pack("{s:s, s:o}",
            "title", title? title : "",
            "documents", jn_list
        ));
    }
    JSON_DECREF(jn_default)
    return jn_home;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_list_documents(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *source;
    json_t *jn_source = source_of_request(gobj, kw, src, &source);
    if(!jn_source) {
        return answer_no_source(gobj, kw);
    }

    json_t *jn_list = json_array();
    const char *path; json_t *document;
    json_object_foreach(json_object_get(priv->documents, source), path, document) {
        json_array_append_new(jn_list, json_pack("{s:s, s:O, s:O, s:O}",
            "path", path,
            "title", json_object_get(document, "title"),
            "size", json_object_get(document, "size"),
            "changed_at", json_object_get(document, "changed_at")
        ));
    }
    json_t *jn_data = source_row(gobj, source, jn_source);
    json_object_set_new(jn_data, "documents", jn_list);
    json_object_set_new(jn_data, "home", home_of_source(gobj, source, jn_source));
    json_object_set(jn_data, "skipped", json_object_get(jn_source, "skipped"));

    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: %d documents", gobj_yuno_role_plus_name(), (int)json_array_size(jn_list)),
        0,
        jn_data,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_get_document(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *source;
    if(!source_of_request(gobj, kw, src, &source)) {
        return answer_no_source(gobj, kw);
    }
    const char *path = kw_get_str(gobj, kw, "document", "", 0);
    json_t *document = json_object_get(json_object_get(priv->documents, source), path);
    json_t *node = document?
        gobj_get_node(priv->gobj_treedb, "documents",
            json_pack("{s:O}", "id", json_object_get(document, "id")), 0, gobj) : NULL;
    if(!node) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: document not found: '%.256s'", gobj_yuno_role_plus_name(), path),
            0,
            0,
            kw  // owned
        );
    }
    json_t *jn_data = json_pack("{s:s, s:s, s:O, s:O, s:O, s:O}",
        "source", source,
        "path", path,
        "title", json_object_get(document, "title"),
        "size", json_object_get(document, "size"),
        "changed_at", json_object_get(document, "changed_at"),
        "content", json_object_get(node, "content")
    );
    JSON_DECREF(node)
    return msg_iev_build_response(
        gobj,
        0,
        0,
        0,
        jn_data,
        kw  // owned
    );
}

/***************************************************************************
 *  Ask for a read of a source. FALSE when it does not start: it is being
 *  read, or it was read a moment ago. Its end can come inside this call.
 ***************************************************************************/
PRIVATE BOOL read_source(hgobj gobj, const char *source, json_t *jn_source)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    hgobj gobj_source = gobj_child_by_name(gobj, source);
    if(!gobj_source || !gobj_is_running(gobj_source) || source_is_reading(gobj, source)) {
        return FALSE;
    }
    uint64_t next_read = (uint64_t)json_integer_value(json_object_get(jn_source, "next_read"));
    if(next_read && !test_msectimer(next_read)) {
        return FALSE;
    }
    json_object_set_new(jn_source, "next_read", json_integer((json_int_t)start_msectimer(
        (uint64_t)gobj_read_integer_attr(gobj, "min_refresh_seconds") * 1000
    )));

    json_t *jn_digests = json_object();
    const char *path; json_t *document;
    json_object_foreach(json_object_get(priv->documents, source), path, document) {
        json_object_set(jn_digests, path, json_object_get(document, "digest"));
    }
    /*
     *  The first read of a start says no commit: the configuration may be
     *  another one, and the same commit can have other documents to serve
     */
    BOOL read_before = json_integer_value(json_object_get(jn_source, "read_at")) > 0;
    gobj_send_event(
        gobj_source,
        EV_READ_SOURCE,
        json_pack("{s:s, s:o}",
            "commit", read_before? json_string_value(json_object_get(jn_source, "commit")) : "",
            "digests", jn_digests
        ),
        gobj
    );
    return TRUE;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_refresh_source(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *source;
    json_t *jn_source = source_of_request(gobj, kw, src, &source);
    if(!jn_source) {
        return answer_no_source(gobj, kw);
    }
    BOOL started = read_source(gobj, source, jn_source);
    BOOL reading = source_is_reading(gobj, source);
    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: %s", gobj_yuno_role_plus_name(),
            reading? "the source is being read" : started? "the source was read" : "the source was read a moment ago"),
        0,
        source_row(gobj, source, jn_source),
        kw  // owned
    );
}




                    /***************************
                     *      Local Methods
                     ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int remove_document(hgobj gobj, const char *source, const char *path)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *documents = json_object_get(priv->documents, source);
    if(delete_document_node(gobj, json_object_get(documents, path)) < 0) {
        return -1;  // Error already logged
    }
    json_object_del(documents, path);
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int save_document(hgobj gobj, const char *source, json_t *jn_read)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *path = kw_get_str(gobj, jn_read, "path", "", KW_REQUIRED);
    json_t *jn_content = json_object_get(jn_read, "content");
    json_t *jn_title = 0;
    json_t *jn_opening = 0;
    title_and_opening(json_string_value(jn_content), &jn_title, &jn_opening);
    JSON_DECREF(jn_opening)
    json_int_t changed_at = kw_get_int(gobj, jn_read, "changed_at", 0, KW_REQUIRED);

    json_t *kw_node = json_pack("{s:s, s:o, s:O, s:I, s:I, s:O}",
        "path", path,
        "title", jn_title,
        "digest", json_object_get(jn_read, "digest"),
        "size", (json_int_t)json_string_length(jn_content),
        "changed_at", changed_at > 0? changed_at : (json_int_t)time_in_seconds(),
        "content", jn_content
    );
    json_t *jn_options = NULL;
    json_t *document = json_object_get(json_object_get(priv->documents, source), path);
    if(document) {
        json_object_set(kw_node, "id", json_object_get(document, "id"));
    } else {
        json_object_set_new(kw_node, "source", json_sprintf("sources^%s^documents", source));
        jn_options = json_pack("{s:b, s:b}", "create", 1, "autolink", 1);
    }
    json_t *node = gobj_update_node(priv->gobj_treedb, "documents", kw_node, jn_options, gobj);
    if(!node) {
        return -1;  // Error already logged
    }
    index_document(gobj, source, node);
    JSON_DECREF(node)
    return 0;
}

/***************************************************************************
 *  Put in the store what a read brought. Return how many documents changed,
 *  -1 when the store did not take all of it: then the commit is not noted,
 *  and the next read brings what is missing.
 ***************************************************************************/
PRIVATE int save_read(hgobj gobj, const char *source, json_t *jn_source, json_t *kw)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    int saved = 0, removed = 0, failed = 0;
    json_t *jn_paths = kw_get_dict(gobj, kw, "paths", 0, KW_REQUIRED);

    const char *path; json_t *document; void *tmp;
    json_object_foreach_safe(json_object_get(priv->documents, source), tmp, path, document) {
        if(json_object_get(jn_paths, path)) {
            continue;
        }
        if(remove_document(gobj, source, path) < 0) {
            failed++;
        } else {
            removed++;
        }
    }
    size_t idx; json_t *jn_read;
    json_array_foreach(kw_get_list(gobj, kw, "documents", 0, KW_REQUIRED), idx, jn_read) {
        if(save_document(gobj, source, jn_read) < 0) {
            failed++;
        } else {
            saved++;
        }
    }

    json_int_t now = (json_int_t)time_in_seconds();
    const char *commit = kw_get_str(gobj, kw, "commit", "", KW_REQUIRED);
    BOOL new_commit = strcmp(commit, json_string_value(json_object_get(jn_source, "commit")))!=0;
    if(failed == 0 && (saved || removed || new_commit)) {
        json_t *kw_node = json_pack("{s:s, s:s}", "id", source, "commit", commit);
        if(saved || removed) {
            json_object_set_new(kw_node, "changed_at", json_integer(now));
        }
        json_t *node = gobj_update_node(priv->gobj_treedb, "sources", kw_node, 0, gobj);
        if(node) {
            json_object_set_new(jn_source, "commit", json_string(commit));
            if(saved || removed) {
                json_object_set_new(jn_source, "changed_at", json_integer(now));
            }
        } else {
            failed++;   // Error already logged
        }
        JSON_DECREF(node)
    }
    if(gobj_trace_level(gobj) & TRACE_READS) {
        gobj_trace_msg(gobj, "source '%s': saved %d, removed %d, failed %d, commit %s",
            source, saved, removed, failed, commit);
    }
    return failed? -1 : saved + removed;
}

/***************************************************************************
 *  A source that fails is said once, and once more when it is good again: a
 *  client asks for a read each time that it opens
 ***************************************************************************/
PRIVATE void note_result(hgobj gobj, const char *source, json_t *jn_source, const char *result, const char *comment)
{
    const char *last = json_string_value(json_object_get(jn_source, "result"));
    if(strcmp(last, result)!=0) {
        if(empty_string(result)) {
            gobj_log_info(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INFO,
                "msg",          "%s", "The source is read again",
                "source",       "%s", source,
                "last_result",  "%s", last,
                NULL
            );
        } else {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_APP,
                "msg",          "%s", "The source cannot be read: its last documents go on being served",
                "source",       "%s", source,
                "result",       "%s", result,
                "comment",      "%s", comment,
                NULL
            );
        }
    }
    json_int_t now = (json_int_t)time_in_seconds();
    json_object_set_new(jn_source, "result", json_string(result));
    json_object_set_new(jn_source, "comment", json_string(comment));
    if(empty_string(result)) {
        json_object_set_new(jn_source, "read_at", json_integer(now));
        json_object_set_new(jn_source, "failed_at", json_integer(0));
    } else {
        json_object_set_new(jn_source, "failed_at", json_integer(now));
    }
}

/***************************************************************************
 *  Said when the list changes: a document that is not served is a surprise.
 *  Never its path: the log is in clear
 ***************************************************************************/
PRIVATE void note_skipped(hgobj gobj, const char *source, json_t *jn_source, json_t *jn_skipped)
{
    if(json_equal(json_object_get(jn_source, "skipped"), jn_skipped)) {
        return;
    }
    json_object_set(jn_source, "skipped", jn_skipped);
    if(json_array_size(jn_skipped)==0) {
        return;
    }
    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_APP,
        "msg",          "%s", "Documents of the source are not served (see skipped in list-documents)",
        "source",       "%s", source,
        "skipped",      "%d", (int)json_array_size(jn_skipped),
        "first_cause",  "%s", kw_get_str(gobj, json_array_get(jn_skipped, 0), "cause", "", 0),
        NULL
    );
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  The first read of every source, posted by mt_play()
 ***************************************************************************/
PRIVATE int ac_read_sources(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(gobj_is_playing(gobj)) {
        const char *source; json_t *jn_source;
        json_object_foreach(priv->sources, source, jn_source) {
            read_source(gobj, source, jn_source);
        }
    }
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  End of a read
 ***************************************************************************/
PRIVATE int ac_source_read(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *source = gobj_name(src);
    json_t *jn_source = json_object_get(priv->sources, source);
    if(!priv->gobj_treedb || !jn_source) {
        KW_DECREF(kw)
        return 0;   // the read that a pause cut
    }

    const char *result = kw_get_str(gobj, kw, "result", "", KW_REQUIRED);
    const char *comment = kw_get_str(gobj, kw, "comment", "", KW_REQUIRED);
    int changed = 0;
    if(empty_string(result) && !kw_get_bool(gobj, kw, "unchanged", 0, KW_REQUIRED)) {
        changed = save_read(gobj, source, jn_source, kw);
        if(changed < 0) {
            result = "store-failed";
            comment = "the store did not take all the documents, see the log";
        } else {
            note_skipped(gobj, source, jn_source, kw_get_list(gobj, kw, "skipped", 0, KW_REQUIRED));
        }
    }
    note_result(gobj, source, jn_source, result, comment);

    json_t *kw_updated = source_row(gobj, source, jn_source);
    json_object_set_new(kw_updated, "changed", json_boolean(changed != 0));
    KW_DECREF(kw)
    gobj_publish_event(gobj, EV_SOURCE_UPDATED, kw_updated);
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_on_open(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_on_close(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *                          FSM
 ***************************************************************************/
/*---------------------------------------------*
 *          Global methods table
 *---------------------------------------------*/
PRIVATE const GMETHODS gmt = {
    .mt_create  = mt_create,
    .mt_destroy = mt_destroy,
    .mt_start   = mt_start,
    .mt_stop    = mt_stop,
    .mt_play    = mt_play,
    .mt_pause   = mt_pause,
    .mt_publication_filter = mt_publication_filter,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_DOCCENTER);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/
GOBJ_DEFINE_EVENT(EV_SOURCE_UPDATED);

/***************************************************************************
 *          Create the GClass
 ***************************************************************************/
PRIVATE int create_gclass(gclass_name_t gclass_name)
{
    static hgclass __gclass__ = 0;
    if(__gclass__) {
        gobj_log_error(0, 0,
            "function", "%s", __FUNCTION__,
            "msgset",   "%s", MSGSET_INTERNAL,
            "msg",      "%s", "GClass ALREADY created",
            "gclass",   "%s", gclass_name,
            NULL
        );
        return -1;
    }

    /*------------------------*
     *      States
     *------------------------*/
    ev_action_t st_idle[] = {
        {EV_READ_SOURCE,            ac_read_sources,         0},
        {EV_SOURCE_READ,            ac_source_read,          0},
        {EV_ON_OPEN,                ac_on_open,              0},
        {EV_ON_CLOSE,               ac_on_close,             0},
        {0,0,0}
    };

    states_t states[] = {
        {ST_IDLE, st_idle},
        {0, 0}
    };

    /*------------------------*
     *      Events
     *------------------------*/
    event_type_t event_types[] = {
        {EV_SOURCE_UPDATED,         EVF_PUBLIC_EVENT|EVF_OUTPUT_EVENT|EVF_NO_WARN_SUBS|EVF_AUTHZ_SUBSCRIBE},
        {EV_READ_SOURCE,            0},
        {EV_SOURCE_READ,            0},
        {EV_ON_OPEN,                0},
        {EV_ON_CLOSE,               0},
        {NULL, 0}
    };

    /*----------------------------------------*
     *          Register GClass
     *----------------------------------------*/
    __gclass__ = gclass_create(
        gclass_name,
        event_types,
        states,
        &gmt,
        0, // local methods
        attrs_table,
        sizeof(PRIVATE_DATA),
        authz_table,
        command_table,
        s_user_trace_level,
        0 // gcflags
    );
    if(!__gclass__) {
        return -1;
    }

    return 0;
}

/***************************************************************************
 *              Public access
 ***************************************************************************/
PUBLIC int register_c_doccenter(void)
{
    return create_gclass(C_DOCCENTER);
}
