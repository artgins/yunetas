/***********************************************************************
 *          C_NODE.C
 *          Node GClass.
 *
 *          Nodes: resources with treedb
 *
 *          Copyright (c) 2020 Niyamaka.
 *          Copyright (c) 2024-2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <stdio.h>
#include <limits.h>
#include <sys/stat.h>

#include <gobj.h>
#include <g_ev_kernel.h>
#include <g_st_kernel.h>
#include <helpers.h>
#include <command_parser.h>
#include <tr_treedb.h>
#include <timeranger2.h>

#include "msg_ievent.h"
#include "yunetas_environment.h"
#include "c_node.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
/*
 *  A fault of the DATA of a node: an ERROR with its stack for a C caller, a
 *  WARNING without it when a command of this gclass handed a peer's data to
 *  the treedb (treedb_set_peer_data())
 */
#define log_data_fault(gobj_, opt_, ...)                    \
    do {                                                    \
        if(treedb_peer_data()) {                            \
            gobj_log_warning((gobj_), 0, __VA_ARGS__);      \
        } else {                                            \
            gobj_log_error((gobj_), (opt_), __VA_ARGS__);   \
        }                                                   \
    } while(0)

/***************************************************************************
 *              Structures
 ***************************************************************************/

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE int treedb_callback(
    void *user_data,
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name,
    const char *operation,  // EV_TREEDB_NODE_CREATED,
                            // EV_TREEDB_NODE_UPDATED,
                            // EV_TREEDB_NODE_DELETED,
                            // EV_TREEDB_NODE_LINKED,
                            // EV_TREEDB_NODE_UNLINKED
    json_t *node            // owned
);
PRIVATE int set_treedb_callback(hgobj gobj);
PRIVATE json_t *list_nodes_views(
    hgobj gobj,
    const char *topic_name,
    json_t *jn_filter,  // owned
    json_t *jn_options, // owned
    json_int_t from,
    json_int_t limit,
    json_int_t *total_rows
);

PRIVATE json_t *fetch_node(  // WARNING Return is NOT YOURS, pure node
    hgobj gobj,
    const char *topic_name,
    json_t *kw  // NOT owned, 'id' and pkey2s fields are used to find the node
);
PRIVATE json_t *kw_of_its_own(
    hgobj gobj,
    json_t *kw  // owned
);

PRIVATE json_t *hidden_columns(hgobj gobj, hgobj src);
PRIVATE int export_treedb(
    hgobj gobj,
    const char *path,
    BOOL with_metadata,
    BOOL without_rowid,
    hgobj src
);
PRIVATE BOOL split_child_ref(
    hgobj gobj,
    const char *child_ref,
    char *topic_name, size_t topic_name_size,
    char *id, size_t id_size
);
PRIVATE BOOL refuse_peer_col_name(
    hgobj gobj,
    const char *what,
    const char *name
);
PRIVATE BOOL refuse_peer_parent_ref(
    hgobj gobj,
    const char *parent_ref
);
PRIVATE BOOL refuse_peer_topic_name(
    hgobj gobj,
    const char *topic_name
);
PRIVATE BOOL refuse_peer_write_of_snaps(
    hgobj gobj,
    const char *command,
    const char *topic_name
);
PRIVATE BOOL refuse_peer_col_without_flag(
    hgobj gobj,
    const char *topic_name,
    const char *what,
    const char *name,
    const char *flag
);
PRIVATE BOOL refuse_peer_hook_without_child_topic(
    hgobj gobj,
    const char *parent_topic_name,
    const char *hook_name,
    const char *child_topic_name
);
PRIVATE const char *refuse_peer_record(
    hgobj gobj,
    const char *topic_name,
    json_t *record
);
PRIVATE json_t *refuse_peer_filter_on_hidden_col(
    hgobj gobj,
    const char *topic_name,
    json_t *jn_filter,  // NOT owned
    json_t *kw          // owned only when refused
);
PRIVATE void mask_hidden_cols(
    hgobj gobj,
    const char *topic_name,
    json_t *record      // NOT owned
);

PRIVATE int apply_initial_load(hgobj gobj);
PRIVATE const char *seed_ref_fault(hgobj gobj, const char *ref, const char *child_topic);
PRIVATE BOOL seed_declares_link(
    hgobj gobj,
    const char *topic_name,
    const char *id,
    const char *ref
);
PRIVATE const char *seed_link_missing_in_kw(
    hgobj gobj,
    const char *topic_name,
    json_t *node,
    json_t *kw,         // NOT owned
    BOOL only_file_cols_in_kw,
    char *bf,
    int bfsize
);
PRIVATE const char *seed_link_overwritten_by(
    hgobj gobj,
    const char *parent_topic,
    const char *hook,
    const char *child_topic,
    json_t *child_node, // NOT owned, pure node
    const char *new_ref,
    char *bf,
    int bfsize
);
PRIVATE const char *seed_hanging_from(
    hgobj gobj,
    const char *parent_topic,
    const char *parent_id,
    char *bf,
    int bfsize
);
PRIVATE BOOL treedb_is_master(hgobj gobj);

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
PRIVATE json_t *cmd_help(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_authzs(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_create_node(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_update_node(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_delete_node(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_link_nodes(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_unlink_nodes(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_treedbs(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_treedb_info(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_topics(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_jtree(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_desc(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_trace(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_set_link_events(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_hooks(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_links(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_parents(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_children(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_list_nodes(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE void mark_copy_not_pure(json_t *jn);
PRIVATE json_t *cmd_get_node(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_node_instances(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_node_pkey2s(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_list_snaps(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_snap_content(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_shoot_snap(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_activate_snap(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_deactivate_snap(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_remove_snap(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_import_db(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_export_db(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_print_tranger(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t* cmd_system_schema(hgobj gobj, const char* cmd, json_t* kw, hgobj src);
PRIVATE json_t *cmd_schema_file(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_import_assets(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_gc_assets(hgobj gobj, const char *cmd, json_t *kw, hgobj src);

PRIVATE sdata_desc_t pm_help[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "cmd",          0,              0,          "command about you want help."),
SDATAPM (DTP_INTEGER,  "level",        0,              0,          "level=1: search in bottoms, level=2: search in all childs"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_authzs[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "authz",        0,              0,          "permission to search"),
SDATAPM (DTP_STRING,    "service",      0,              0,          "Service where to search the permission. If empty print all service's permissions"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_jtree[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "topic_name",   0,              0,          "Topic name"),
SDATAPM (DTP_STRING,    "node_id",      0,              0,          "Node id"),
SDATAPM (DTP_STRING,    "hook",         0,              0,          "Hook to build the tree"),
SDATAPM (DTP_STRING,    "rename_hook",  0,              0,          "Rename the hook field in the response"),
SDATAPM (DTP_DICT,      "filter",       0,              0,          "Filter to children"),
SDATAPM (DTP_JSON,      "options",      0,              0,          "Options: refs, hook_refs, fkey_refs, only_id, hook_only_id, fkey_only_id, list_dict, hook_list_dict, fkey_list_dict, size, hook_size"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_create_node[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "topic_name",   0,              0,          "Topic name"),
SDATAPM (DTP_STRING,    "content64",    0,              0,          "Node content in base64"),
SDATAPM (DTP_JSON,      "record",       0,              0,          "Node content in json"),
SDATAPM (DTP_JSON,      "options",      0,              0,          "Options: refs, hook_refs, fkey_refs, only_id, hook_only_id, fkey_only_id, list_dict, hook_list_dict, fkey_list_dict, size, hook_size"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_update_node[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "topic_name",   0,              0,          "Topic name"),
SDATAPM (DTP_STRING,    "content64",    0,              0,          "Node content in base64"),
SDATAPM (DTP_JSON,      "record",       0,              0,          "Node content in json"),
SDATAPM (DTP_JSON,      "options",      0,              0,          "Options: create, create_only, autolink, volatil, refs, hook_refs, fkey_refs, only_id, hook_only_id, fkey_only_id, list_dict, hook_list_dict, fkey_list_dict, size, hook_size"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_delete_node[] = {
SDATAPM (DTP_STRING,    "topic_name",   0,              0,          "Topic name"),
SDATAPM (DTP_JSON,      "record",       0,              0,          "Node content in json"),
SDATAPM (DTP_JSON,      "options",      0,              0,          "Options: 'force' unlinks the children, 'ignore_snaps' deletes a node a snapshot holds (asks 'create' too)"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_link_nodes[] = {
SDATAPM (DTP_STRING,    "parent_ref",   0,              0,          "Parent node ref (parent_topic_name^parent_id^hook_name)"),
SDATAPM (DTP_STRING,    "child_ref",    0,              0,          "Child node ref (child_topic_name^child_id)"),
SDATAPM (DTP_JSON,      "options",      0,              0,          "Options: create, autolink, volatil, refs, hook_refs, fkey_refs, only_id, hook_only_id, fkey_only_id, list_dict, hook_list_dict, fkey_list_dict, size, hook_size"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_trace[] = {
SDATAPM (DTP_BOOLEAN,   "set",          0,              0,          "Trace: set 1 o 0"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_set_link_events[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_JSON,      "set",          0,              "",         "1: a link/unlink publishes EV_TREEDB_NODE_LINKED/UNLINKED; 0: it publishes the parent's EV_TREEDB_NODE_UPDATED. Empty: show the current value"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_topics[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "treedb_name",  0,              0,          "Treedb name"),
SDATAPM (DTP_JSON,      "options",      0,              0,          "Options: 'dict'"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_treedb_info[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "treedb_name",  0,              0,          "Treedb name (default: this service's own)"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_desc[] = {
SDATAPM (DTP_STRING,    "topic_name",   0,              0,          "Topic name"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_hooks[] = {
SDATAPM (DTP_STRING,    "topic_name",   0,              0,          "Topic name"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_links[] = {
SDATAPM (DTP_STRING,    "topic_name",   0,              0,          "Topic name"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_parents[] = {
SDATAPM (DTP_STRING,    "topic_name",   0,              0,          "Topic name"),
SDATAPM (DTP_STRING,    "node_id",      0,              0,          "Node id"),
SDATAPM (DTP_STRING,    "link",         0,              0,          "Link port (fkey) to parents"),
SDATAPM (DTP_JSON,      "options",      0,              0,          "Options: refs, fkey_refs, only_id, fkey_only_id, list_dict, fkey_list_dict"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_children[] = {
SDATAPM (DTP_STRING,    "topic_name",   0,              0,          "Topic name"),
SDATAPM (DTP_STRING,    "node_id",      0,              0,          "Node id"),
SDATAPM (DTP_STRING,    "hook",         0,              0,          "Hook port to children"),
SDATAPM (DTP_DICT,      "filter",       0,              0,          "Filter to children"),
SDATAPM (DTP_JSON,      "options",      0,              0,          "Options: recursive, refs, hook_refs, only_id, hook_only_id, list_dict, fkey_list_dict, size, hook_size"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_list_nodes[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "topic_name",   0,              0,          "Topic name"),
SDATAPM (DTP_DICT,      "filter",       0,              0,          "Search filter"),
SDATAPM (DTP_INTEGER,   "from",         0,              0,          "First matching node to return, 1-based (with limit)"),
SDATAPM (DTP_INTEGER,   "limit",        0,              0,          "How many nodes to return. 0 = every one, and the answer is the plain list it has always been"),
SDATAPM (DTP_JSON,      "options",      0,              0,          "Options: refs, hook_refs, fkey_refs, only_id, hook_only_id, fkey_only_id, list_dict, hook_list_dict, fkey_list_dict, size, hook_size"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_get_node[] = {
SDATAPM (DTP_STRING,    "topic_name",   0,              0,          "Topic name"),
SDATAPM (DTP_STRING,    "node_id",      0,              0,          "Node id"),
SDATAPM (DTP_JSON,      "options",      0,              0,          "Options: refs, hook_refs, fkey_refs, only_id, hook_only_id, fkey_only_id, list_dict, hook_list_dict, fkey_list_dict, size, hook_size"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_node_instances[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "topic_name",   0,              0,          "Topic name"),
SDATAPM (DTP_STRING,    "node_id",      0,              0,          "Node id"),
SDATAPM (DTP_STRING,    "pkey2",        0,              0,          "PKey2 field"),
SDATAPM (DTP_DICT,      "filter",       0,              0,          "Search filter"),
SDATAPM (DTP_JSON,      "options",      0,              0,          "Options: only_id, list_dict, size"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_node_pkey2s[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "topic_name",   0,              0,          "Topic name"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_snap_content[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "snap_id",      0,              0,          "Snap id (numeric, as listed by `snaps`)"),
SDATAPM (DTP_STRING,    "id",           0,              0,          "Snap id (alias of snap_id)"),
SDATAPM (DTP_STRING,    "name",         0,              0,          "Snap name (resolved to its id)"),
SDATAPM (DTP_STRING,    "topic_name",   0,              0,          "Topic name (optional: omit for which records, every topic)"),
SDATAPM (DTP_BOOLEAN,   "with_file",    0,              0,          "Without topic_name: add the file of each record"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_shoot_snap[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "name",         0,              0,          "Snap name"),
SDATAPM (DTP_STRING,    "description",  0,              0,          "Snap description"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_activate_snap[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "name",         0,              0,          "Snap name"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_remove_snap[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "name",         0,              0,          "Snap name"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_import_db[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "content64",    0,              0,          "Content in base64"),
SDATAPM (DTP_STRING,    "if-resource-exists", 0,        0,          "abort, skip, overwrite"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_export_db[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "filename",     0,              0,          "Filename to save db"),
SDATAPM (DTP_BOOLEAN,   "overwrite",    0,              0,          "Overwrite the file if it exits"),
SDATAPM (DTP_BOOLEAN,   "with_metadata",0,              0,          "Write metadata"),
SDATAPM (DTP_BOOLEAN,   "without_rowid",0,              "0",        "Without id in records with rowid id"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_import_assets[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "source_dir",   0,              0,          "Directory to import, RELATIVE to the configured import_root"),
SDATAPM (DTP_BOOLEAN,   "dry_run",      0,              0,          "Say what it would do and write nothing"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_gc_assets[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_BOOLEAN,   "dry_run",      0,              0,          "Say what it would delete and delete nothing"),
SDATA_END()
};

PRIVATE const char *a_help[] = {"h", "?", 0};
PRIVATE const char *a_nodes[] = {"list-nodes", "list-records", 0};
PRIVATE const char *a_node[] = {"get-node", "get-record", 0};
PRIVATE const char *a_create[] = {"create-record", 0};
PRIVATE const char *a_update[] = {"update-record", 0};
PRIVATE const char *a_delete[] = {"delete-record", 0};
PRIVATE const char *a_schemas[] = {"schemas","list-schemas", 0};
PRIVATE const char *a_schema[] = {"schema", 0};

PRIVATE sdata_desc_t pm_print_tranger[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_BOOLEAN,   "expanded",     0,              0,          "No expanded (default) return [[size]]"),
SDATAPM (DTP_INTEGER,   "lists_limit",  0,              0,          "Expand lists only if size < limit. 0 no limit"),
SDATAPM (DTP_INTEGER,   "dicts_limit",  0,              0,          "Expand dicts only if size < limit. 0 no limit"),
SDATAPM (DTP_STRING,    "path",         0,              0,          "Drill into a subpath (kw_find_path style, `-delimited) to lazily expand it"),
SDATA_END()
};

PRIVATE sdata_desc_t command_table[] = {
/*-CMD---type-----------name----------------alias-------items-------json_fn---------description--*/
SDATACM (DTP_SCHEMA,    "help",             a_help,     pm_help,    cmd_help,       "Command's help"),
SDATACM (DTP_SCHEMA,    "authzs",           0,          pm_authzs,  cmd_authzs,     "Authorization's help"),

/*-CMD2---type----------name------------flag------------ali-items-----------json_fn-------------description--*/
SDATACM2 (DTP_SCHEMA,   "treedbs",      SDF_AUTHZ_X,    0,  0,              cmd_treedbs,        "List treedb's"),
SDATACM2 (DTP_SCHEMA,   "treedb-info",  SDF_AUTHZ_X,    0,  pm_treedb_info, cmd_treedb_info,    "Treedb name, MASTER flag (only the master can write) and topic count"),
SDATACM2 (DTP_SCHEMA,   "topics",       SDF_AUTHZ_X,    0,  pm_topics,      cmd_topics,         "List topics"),
SDATACM2 (DTP_SCHEMA,   "jtree",        SDF_AUTHZ_X,    0,  pm_jtree,       cmd_jtree,          "List hierarchical tree (topic with self-link). Webix option return dict-list else return list of dicts. Always with __path__ "),
SDATACM2 (DTP_SCHEMA,   "create-node",  SDF_AUTHZ_X,    a_create, pm_create_node, cmd_create_node, "Create node"),
SDATACM2 (DTP_SCHEMA,   "update-node",  SDF_AUTHZ_X,    a_update, pm_update_node, cmd_update_node, "Update node"),
SDATACM2 (DTP_SCHEMA,   "delete-node",  SDF_AUTHZ_X,    a_delete, pm_delete_node, cmd_delete_node, "Delete node"),
SDATACM2 (DTP_SCHEMA,   "nodes",        SDF_AUTHZ_X,    a_nodes, pm_list_nodes, cmd_list_nodes,  "List nodes"),
SDATACM2 (DTP_SCHEMA,   "node",         SDF_AUTHZ_X,    a_node, pm_get_node, cmd_get_node,       "Get node by id"),
SDATACM2 (DTP_SCHEMA,   "instances",    SDF_AUTHZ_X,    0,  pm_node_instances,cmd_node_instances,"List node's instances"),
SDATACM2 (DTP_SCHEMA,   "link-nodes",   SDF_AUTHZ_X,    0,  pm_link_nodes,  cmd_link_nodes,     "Link nodes"),
SDATACM2 (DTP_SCHEMA,   "unlink-nodes", SDF_AUTHZ_X,    0,  pm_link_nodes,  cmd_unlink_nodes,   "Unlink nodes"),
SDATACM2 (DTP_SCHEMA,   "hooks",        SDF_AUTHZ_X,    0,  pm_hooks,       cmd_hooks,          "Hooks of node"),
SDATACM2 (DTP_SCHEMA,   "links",        SDF_AUTHZ_X,    0,  pm_links,       cmd_links,          "Links of node"),
SDATACM2 (DTP_SCHEMA,   "parents",      SDF_AUTHZ_X,    0,  pm_parents,     cmd_parents,        "Parent Refs of node"),
SDATACM2 (DTP_SCHEMA,   "children",       SDF_AUTHZ_X,    0,  pm_children,      cmd_children,         "Childs of node"),
SDATACM2 (DTP_SCHEMA,   "snaps",        SDF_AUTHZ_X,    0,  0,              cmd_list_snaps,     "List snaps"),
SDATACM2 (DTP_SCHEMA,   "snap-content", SDF_AUTHZ_X,    0,  pm_snap_content,cmd_snap_content,   "Show snap content"),
SDATACM2 (DTP_SCHEMA,   "shoot-snap",   SDF_AUTHZ_X,    0,  pm_shoot_snap,  cmd_shoot_snap,     "Shoot snap"),
SDATACM2 (DTP_SCHEMA,   "activate-snap",SDF_AUTHZ_X,    0,  pm_activate_snap,cmd_activate_snap, "Activate snap"),
SDATACM2 (DTP_SCHEMA,   "deactivate-snap",SDF_AUTHZ_X,  0,  0,              cmd_deactivate_snap,"De-Activate snap"),
SDATACM2 (DTP_SCHEMA,   "remove-snap",  SDF_AUTHZ_X,    0,  pm_remove_snap, cmd_remove_snap,    "Remove a snap: what it held can be deleted, its records stay on disk"),
SDATACM2 (DTP_SCHEMA,   "import-db",    SDF_AUTHZ_X,    0,  pm_import_db,   cmd_import_db, "Import db"),
SDATACM2 (DTP_SCHEMA,   "export-db",    SDF_AUTHZ_X,    0,  pm_export_db,   cmd_export_db, "Export db"),
SDATACM2 (DTP_SCHEMA,   "print-tranger",SDF_AUTHZ_X,    0,  pm_print_tranger,cmd_print_tranger,"Print internal tranger json (pass path= to lazily drill into a subtree)"),
SDATACM2 (DTP_SCHEMA,   "pkey2s",       SDF_AUTHZ_X,    0,  pm_node_pkey2s, cmd_node_pkey2s,    "List node's pkey2"),
SDATACM2 (DTP_SCHEMA,   "desc",         SDF_AUTHZ_X,    a_schema, pm_desc,  cmd_desc,           "Schema of topic"),
SDATACM2 (DTP_SCHEMA,   "descs",        SDF_AUTHZ_X,    a_schemas, 0,       cmd_desc,           "Schema of topics"),
SDATACM (DTP_SCHEMA,    "system-schema",0,              0,  cmd_system_schema, "Get the treedb meta-schema"),
SDATACM2 (DTP_SCHEMA,   "schema-file",  SDF_AUTHZ_X,    0,  0,              cmd_schema_file,    "The schema as STORED: the <treedb>.treedb_schema.json beside the topics, read from disk"),
SDATACM2 (DTP_SCHEMA,   "import-assets",SDF_AUTHZ_X,    0,  pm_import_assets,cmd_import_assets,"Import a directory already on this node into __assets__: N files, no bytes on the wire, answers path -> id"),
SDATACM2 (DTP_SCHEMA,   "gc-assets",    SDF_AUTHZ_X,    0,  pm_gc_assets,   cmd_gc_assets,      "Delete the assets that no live node and no snapshot links. Never automatic"),
SDATACM2 (DTP_SCHEMA,   "trace",        SDF_AUTHZ_X,    0,  pm_trace,       cmd_trace,          "Set trace"),
SDATACM2 (DTP_SCHEMA,   "set-link-events",SDF_AUTHZ_X,  0,  pm_set_link_events,cmd_set_link_events,"Events of a link/unlink, at run time: 1 EV_TREEDB_NODE_LINKED/UNLINKED, 0 the parent's EV_TREEDB_NODE_UPDATED. Not persistent"),
SDATA_END()
};

/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type------------name----------------flag----------------default---------description---------- */
SDATA (DTP_POINTER,     "tranger",          0,                  0,              "Tranger handler, EXTERNALLY set, IMPORTANT!"),
SDATA (DTP_STRING,      "treedb_name",      SDF_RD|SDF_REQUIRED,"",             "Treedb name"),
SDATA (DTP_JSON,        "treedb_schema",    SDF_RD|SDF_REQUIRED,0,              "Treedb schema"),
SDATA (DTP_JSON,        "initial_load",     SDF_RD,             "{}",           "Seed records, created if missing and marked immutable; the links they declare cannot be cut"),
SDATA (DTP_BOOLEAN,     "peer_initial_load",SDF_RD,             0,              "initial_load is a peer's data (an external open-treedb, set by C_TREEDB): what its seeds get wrong is a WARNING at every start, not an ERROR"),
SDATA (DTP_INTEGER,     "exit_on_error",    0,                  "2",            "exit on error, 2=LOG_OPT_EXIT_ZERO"),
SDATA (DTP_BOOLEAN,     "with_link_events", SDF_RD,             "1",            "Publish EV_TREEDB_NODE_LINKED/UNLINKED events instead of the parent's EV_TREEDB_NODE_UPDATED (on by default since 7.26.0: the parent's update collapses the whole parent, every child id, on every link). Set it 0 for a client that reads the parent's update (the v1 SPAs). Changed at run time with set-link-events"),
SDATA (DTP_BOOLEAN,     "impose_c_schema",  SDF_RD,             0,              "Open with treedb_schema over a NEWER schema on disk too (treedb_open_db option 'impose'). Set by C_TREEDB's impose_c_schema"),
SDATA (DTP_INTEGER,     "files_max_size",   SDF_RD,             "134217728",    "Largest file a 'file' column accepts, in bytes (128M). A MEMORY limit as much as a policy one: the file is hashed and written whole, and it arrived in base64 inside a message the transport had already accepted, so keep it below the transport's ceiling (tcp4h: max_pkt_size; websocket: a frame has no ceiling of its own, its gbuffer is capped by MEM_MAX_BLOCK)"),
SDATA (DTP_JSON,        "files_content_types",SDF_RD,           "[\"image/jpeg\",\"image/png\",\"image/webp\",\"image/gif\",\"application/pdf\",\"video/mp4\",\"video/webm\",\"video/quicktime\",\"video/ogg\",\"video/x-matroska\",\"audio/mpeg\",\"audio/mp4\",\"audio/ogg\",\"audio/wav\",\"audio/webm\",\"audio/flac\"]",
                                                                                "Mime types a 'file' column may hold, checked on the BYTES. A column narrows this list through its properties.content_types, never widens it. 'image/svg+xml' is NOT here on purpose: an svg served from the app's own origin runs script"),
SDATA (DTP_STRING,      "import_root",      SDF_RD,             "",             "Root that 'import-assets' is confined to. Empty: 'import-assets' is refused"),
SDATA (DTP_POINTER,     "user_data",        0,                  0,              "user data"),
SDATA (DTP_POINTER,     "user_data2",       0,                  0,              "more user data"),
SDATA (DTP_POINTER,     "subscriber",       0,                  0,              "subscriber of output-events. Not a child gobj."),
SDATA_END()
};

/*---------------------------------------------*
 *      GClass trace levels
 *---------------------------------------------*/
enum {
    TRACE_MESSAGES  = 0x0001,
    TRACE_METHODS   = 0x0002,
};
PRIVATE const trace_level_t s_user_trace_level[16] = {
{"messages",        "Trace messages"},
{"methods",         "Trace methods create/update/delete/link/unlink"},
{0, 0},
};

/*---------------------------------------------*
 *      GClass authz levels
 *---------------------------------------------*/

PRIVATE sdata_desc_t pm_authz_create[] = {
/*-PM-----type--------------name----------------flag--------authpath--------description-- */
SDATAPM0 (DTP_STRING,    "treedb_name",      0,          "",             "Treedb name"),
SDATAPM0 (DTP_STRING,    "topic_name",       0,          "",             "Topic name"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_authz_write[] = {
/*-PM-----type--------------name----------------flag--------authpath--------description-- */
SDATAPM0 (DTP_STRING,    "treedb_name",      0,          "",             "Treedb name"),
SDATAPM0 (DTP_STRING,    "topic_name",       0,          "",             "Topic name"),
SDATAPM0 (DTP_STRING,    "id",               0,          "record`id",    "Node Id"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_authz_read[] = {
/*-PM-----type--------------name----------------flag--------authpath--------description-- */
SDATAPM0 (DTP_STRING,    "treedb_name",      0,          "__md_treedb__`treedb_name",             "Treedb name"),
SDATAPM0 (DTP_STRING,    "topic_name",       0,          "__md_treedb__`topic_name", "Topic name"),
SDATAPM0 (DTP_STRING,    "id",               0,          "id",           "Node Id"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_authz_delete[] = {
/*-PM-----type--------------name----------------flag--------authpath--------description-- */
SDATAPM0 (DTP_STRING,    "treedb_name",      0,          "",             "Treedb name"),
SDATAPM0 (DTP_STRING,    "topic_name",       0,          "",             "Topic name"),
SDATAPM0 (DTP_STRING,    "id",               0,          "record`id",    "Node Id"),
SDATA_END()
};

/*
 *  `read` also guards a subscription to the EV_TREEDB_NODE_* feed, when the
 *  yuno sets `enable_subscription_authz` (see C_IEVENT_SRV).
 */
PRIVATE const char *read_alias[] = {"__subscribe_event__", 0};

PRIVATE sdata_desc_t authz_table[] = {
/*-AUTHZ-- type---------name------------flag----alias-------items---------------description--*/
SDATAAUTHZ (DTP_SCHEMA, "create",       0,      0,          pm_authz_create,    "Permission to create nodes"),
SDATAAUTHZ (DTP_SCHEMA, "update",       0,      0,          pm_authz_write,     "Permission to update nodes"),
SDATAAUTHZ (DTP_SCHEMA, "read",         0,      read_alias, pm_authz_read,      "Permission to read nodes, and to subscribe to their events"),
SDATAAUTHZ (DTP_SCHEMA, "delete",       0,      0,          pm_authz_delete,    "Permission to delete nodes"),
SDATA_END()
};

/*---------------------------------------------*
 *              Private data
 *---------------------------------------------*/
typedef struct _PRIVATE_DATA {
    json_t *tranger;
    const char *treedb_name;
    json_t *treedb_schema;
    int32_t exit_on_error;

    /*  The last mt_update_node saved the record but refused some link:
     *  cmd_update_node must not answer that as a plain success. Written
     *  once, when mt_update_node RETURNS, so an update nested inside it (a
     *  subscriber of its events updating this service) cannot reset it.  */
    BOOL links_refused;

    /*  treedb_open_db() opened the treedb at mt_start. When it refused the
     *  schema the service is still created and running, and a close of a
     *  treedb that never opened logs "TreeDB not found" with a stack.  */
    BOOL opened;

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
     *  Do copy of heavy-used parameters, for quick access.
     *  HACK The writable attributes must be repeated in mt_writing method.
     */
    SET_PRIV(tranger,                   gobj_read_pointer_attr)
    SET_PRIV(treedb_name,               gobj_read_str_attr)
    SET_PRIV(treedb_schema,             gobj_read_json_attr)
    SET_PRIV(exit_on_error,             gobj_read_integer_attr)
}

/***************************************************************************
 *      Framework Method writing
 ***************************************************************************/
PRIVATE void mt_writing(hgobj gobj, const char *path)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    IF_EQ_SET_PRIV(tranger,     gobj_read_pointer_attr)
    END_EQ_SET_PRIV()

    /*
     *  Only an open treedb has a callback to change: before the open (or
     *  when it failed) mt_start reads the attribute when it opens.
     */
    if(strcmp(path, "with_link_events")==0 && gobj_is_running(gobj) && priv->opened) {
        set_treedb_callback(gobj);
    }
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
//     PRIVATE_DATA *priv = gobj_priv_data(gobj);
}

/***************************************************************************
 *      Framework Method start
 ***************************************************************************/
PRIVATE int mt_start(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->tranger) {
        gobj_log_critical(gobj, priv->exit_on_error,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "tranger NULL",
            NULL
        );
    }

    BOOL master = kw_get_bool(gobj, priv->tranger, "master", 0, KW_REQUIRED);

    if(!priv->treedb_schema) {
        if(master) {
            gobj_log_critical(gobj, priv->exit_on_error,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "treedb_schema NULL",
                NULL
            );
        }
    }
    if(empty_string(priv->treedb_name)) {
        gobj_log_critical(gobj, priv->exit_on_error,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "treedb_name name EMPTY",
            NULL
        );
        return -1;
    }

    /*
     *  The store and the schema are not a peer's data, whoever starts this
     *  treedb: its open is a C caller's, outside the window a command of a
     *  peer may have open (C_TREEDB open-treedb, around the seeds of
     *  initial_load below).
     */
    BOOL peer_data = treedb_set_peer_data(FALSE);
    json_t *treedb = treedb_open_db( // Return IS NOT YOURS!
        priv->tranger,
        priv->treedb_name,
        json_incref(priv->treedb_schema),  // owned
        gobj_read_bool_attr(gobj, "impose_c_schema")? "persistent,impose": "persistent"
    );
    treedb_set_peer_data(peer_data);

    /*
     *  The ceiling of the 'file' columns: what one write may cost this
     *  process, and the families the store will ever hold.
     */
    if(treedb) {
        json_t *jn_types = gobj_read_json_attr(gobj, "files_content_types");
        json_t *jn_parsed = 0;
        if(json_is_string(jn_types)) {
            /*
             *  Through `open-treedb` from a CLI the list arrives as its
             *  TEXT. Taken as it was, json_array_size() of a string is 0
             *  and the default list stood in for the configured one, in
             *  silence.
             */
            const char *text = json_string_value(jn_types);
            jn_parsed = anystring2json(text, strlen(text), FALSE);
            if(!json_is_array(jn_parsed)) {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_PARAMETER,
                    "msg",          "%s", "files_content_types must be a list of mime types, default kept",
                    "treedb_name",  "%s", priv->treedb_name,
                    "value",        "%.128s", text,
                    NULL
                );
                JSON_DECREF(jn_parsed)
            } else {
                jn_types = jn_parsed;
            }
        }
        treedb_set_files_limits(
            priv->tranger,
            priv->treedb_name,
            gobj_read_integer_attr(gobj, "files_max_size"),
            json_array_size(jn_types)>0? json_incref(jn_types): NULL
        );
        JSON_DECREF(jn_parsed)
    }

    priv->opened = treedb? TRUE : FALSE;
    if(treedb) {
        set_treedb_callback(gobj);
    }

    /*--------------------------------------------------------------*
     *  Seed and protect the records the configuration declares.
     *
     *  Master only: a non-master treedb is a REPLICA and must not
     *  write. Idempotent, so it runs on every start and an already
     *  seeded store is left alone.
     *--------------------------------------------------------------*/
    if(treedb && master) {
        /*
         *  The seeds of a peer are its data at every start, not only at the
         *  one inside its open-treedb: a pause-yuno + play-yuno applies them
         *  again with no window of anybody's around, and what they get wrong
         *  came back as ERRORs.
         */
        BOOL peer_seeds = gobj_read_bool_attr(gobj, "peer_initial_load");
        BOOL peer_data_ = peer_seeds? treedb_set_peer_data(TRUE) : FALSE;
        apply_initial_load(gobj);
        if(peer_seeds) {
            treedb_set_peer_data(peer_data_);
        }
    }

    return treedb?0:-1;
}

/***************************************************************************
 *      Framework Method stop
 ***************************************************************************/
PRIVATE int mt_stop(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->opened) {
        treedb_close_db(priv->tranger, priv->treedb_name);
        priv->opened = FALSE;
    }

    return 0;
}

/***************************************************************************
 *      Framework Method
 ***************************************************************************/
PRIVATE int mt_trace_on(hgobj gobj, const char *level, json_t *kw)
{
    treedb_set_trace(TRUE);
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *      Framework Method
 ***************************************************************************/
PRIVATE int mt_trace_off(hgobj gobj, const char *level, json_t *kw)
{
    treedb_set_trace(FALSE);
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *      Framework Method
 ***************************************************************************/
PRIVATE json_t *mt_treedbs(
    hgobj gobj,
    json_t *kw,
    hgobj src
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    return treedb_list_treedb(
        priv->tranger,
        kw
    );
}

/***************************************************************************
 *      Framework Method
 ***************************************************************************/
PRIVATE json_t *mt_treedb_topics(
    hgobj gobj,
    const char *treedb_name,
    json_t *options, // "dict" return list of dicts, otherwise return list of strings
    hgobj src
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    return treedb_topics(
        priv->tranger,
        empty_string(treedb_name)?priv->treedb_name:treedb_name,
        options
    );
}

/***************************************************************************
 *      Framework Method
 ***************************************************************************/
PRIVATE json_t *mt_topic_desc(hgobj gobj, const char *topic_name)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!empty_string(topic_name)) {
        /*-----------------------------------*
         *      Check appropriate topic
         *-----------------------------------*/
        if(!treedb_is_treedbs_topic(
            priv->tranger,
            priv->treedb_name,
            topic_name
        )) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "Topic name not found in treedbs",
                "treedb_name",  "%s", priv->treedb_name,
                "topic_name",   "%s", topic_name,
                NULL
            );
            return 0;
        }
        return tranger2_topic_desc(priv->tranger, topic_name);

    } else {
        json_t *topics_list = treedb_topics( //Return a list with topic names of the treedb
            priv->tranger,
            priv->treedb_name,
            0
        );
        json_t *jn_topics_desc = json_object();
        int idx; json_t *jn_topic_name;
        json_array_foreach(topics_list, idx, jn_topic_name) {
            topic_name = json_string_value(jn_topic_name);
            json_object_set_new(
                jn_topics_desc,
                topic_name,
                tranger2_topic_desc(priv->tranger, topic_name)
            );
        }
        json_decref(topics_list);
        return jn_topics_desc;
    }
}

/***************************************************************************
 *      Framework Method
 ***************************************************************************/
PRIVATE json_t *mt_topic_links(
    hgobj gobj,
    const char *treedb_name,
    const char *topic_name,
    json_t *kw,
    hgobj src
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!empty_string(topic_name)) {
        /*-----------------------------------*
         *      Check appropriate topic
         *-----------------------------------*/
        if(!treedb_is_treedbs_topic(
            priv->tranger,
            priv->treedb_name,
            topic_name
        )) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "Topic name not found in treedbs",
                "treedb_name",  "%s", priv->treedb_name,
                "topic_name",   "%s", topic_name,
                NULL
            );
            KW_DECREF(kw)
            return 0;
        }

        KW_DECREF(kw)
        return treedb_get_topic_links(priv->tranger, treedb_name, topic_name);
    }

    // All topics
    json_t *topics = treedb_topics(
        priv->tranger,
        priv->treedb_name,
        0
    );

    json_t *links = json_object();
    int idx; json_t *jn_topic_name;
    json_array_foreach(topics, idx, jn_topic_name) {
        const char *topic_name_ = json_string_value(jn_topic_name);
        json_object_set_new(
            links,
            topic_name_,
            treedb_get_topic_links(priv->tranger, treedb_name, topic_name_)
        );
    }
    JSON_DECREF(topics)
    KW_DECREF(kw)
    return links;
}

/***************************************************************************
 *      Framework Method
 ***************************************************************************/
PRIVATE json_t *mt_topic_hooks(
    hgobj gobj,
    const char *treedb_name,
    const char *topic_name,
    json_t *kw,
    hgobj src
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!empty_string(topic_name)) {
        /*-----------------------------------*
         *      Check appropriate topic
         *-----------------------------------*/
        if(!treedb_is_treedbs_topic(
            priv->tranger,
            priv->treedb_name,
            topic_name
        )) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "Topic name not found in treedbs",
                "treedb_name",  "%s", priv->treedb_name,
                "topic_name",   "%s", topic_name,
                NULL
            );
            KW_DECREF(kw)
            return 0;
        }

        KW_DECREF(kw)
        return treedb_get_topic_hooks(priv->tranger, treedb_name, topic_name);
    }

    // All topics
    json_t *topics = treedb_topics(
        priv->tranger,
        priv->treedb_name,
        0
    );

    json_t *hooks = json_object();
    int idx; json_t *jn_topic_name;
    json_array_foreach(topics, idx, jn_topic_name) {
        const char *topic_name_ = json_string_value(jn_topic_name);
        json_object_set_new(
            hooks,
            topic_name_,
            treedb_get_topic_hooks(priv->tranger, treedb_name, topic_name_)
        );
    }

    JSON_DECREF(topics)
    KW_DECREF(kw)
    return hooks;
}

/***************************************************************************
 *      Framework Method
 ***************************************************************************/
PRIVATE json_t *mt_create_node( // Return is YOURS
    hgobj gobj,
    const char *topic_name,
    json_t *kw,
    json_t *jn_options, // fkey,hook options
    hgobj src
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(gobj_trace_level(gobj) & TRACE_METHODS) {
        trace_machine("🗳 %s %s%s%s: '%s^%s', src: %s",
            gobj_short_name(gobj),
            On_Yellow BIWhite,
            "create_node",
            Color_Off,
            topic_name,
            kw_get_str(gobj, kw, "id", "", 0),
            gobj_short_name(src)
        );
        if(gobj_trace_level(gobj) & (TRACE_EV_KW)) {
            gobj_trace_json_masked(gobj, kw, "method create_node kw");
        }
    }

    /*-----------------------------------*
     *      Check appropriate topic
     *-----------------------------------*/
    if(!treedb_is_treedbs_topic(
        priv->tranger,
        priv->treedb_name,
        topic_name
    )) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Topic name not found in treedbs",
            "treedb_name",  "%s", priv->treedb_name,
            "topic_name",   "%s", topic_name,
            NULL
        );
        JSON_DECREF(jn_options)
        KW_DECREF(kw)
        return 0;
    }

    kw = kw_of_its_own(gobj, kw);   // the treedb takes its binary field

    json_t *node = treedb_create_node( // Return is NOT YOURS
        priv->tranger,
        priv->treedb_name,
        topic_name,
        json_incref(kw) // Don't use kw_incref for tranger
    );
    if(!node) {
        JSON_DECREF(jn_options)
        KW_DECREF(kw)
        return 0;
    }

    KW_DECREF(kw)

    return node_collapsed_view( // Return MUST be decref
        priv->tranger,
        node, // not owned
        jn_options // owned fkey,hook options
    );
}

/***************************************************************************
 *      Framework Method
 ***************************************************************************/
PRIVATE size_t mt_topic_size(
    hgobj gobj,
    const char *topic_name,
    const char *key
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    return treedb_topic_size(priv->tranger, priv->treedb_name, topic_name);
}

/***************************************************************************
 *      Framework Method
 ***************************************************************************/
PRIVATE json_t *mt_update_node( // Return is YOURS
    hgobj gobj,
    const char *topic_name,
    json_t *kw,         // 'id' and pkey2s fields are used to find the node
    json_t *jn_options, // "create" "autolink" "volatil" fkey,hook options
    hgobj src
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    BOOL links_refused = FALSE;
    if(!jn_options) {
        jn_options = json_object();
    }
    kw = kw_of_its_own(gobj, kw);   // the treedb takes its binary field

    BOOL volatil = kw_get_bool(gobj, jn_options, "volatil", 0, KW_WILD_NUMBER);
    BOOL create = kw_get_bool(gobj, jn_options, "create", 0, KW_WILD_NUMBER);
    BOOL create_only = kw_get_bool(gobj, jn_options, "create_only", 0, KW_WILD_NUMBER);
    if(create_only) {
        create = TRUE;
    }
    BOOL autolink = kw_get_bool(gobj, jn_options, "autolink", 0, KW_WILD_NUMBER);

    if(gobj_trace_level(gobj) & TRACE_METHODS) {
        trace_machine("🗳 %s %s%s%s: '%s^%s', src: %s",
            gobj_short_name(gobj),
            On_Yellow BIWhite,
            "update_node",
            Color_Off,
            topic_name,
            kw_get_str(gobj, kw, "id", "", 0),
            gobj_short_name(src)
        );
        if(gobj_trace_level(gobj) & (TRACE_EV_KW)) {
            gobj_trace_json_masked(gobj, kw, "method update_node kw");
        }
    }

    /*-----------------------------------*
     *      Check appropriate topic
     *-----------------------------------*/
    if(!treedb_is_treedbs_topic(
        priv->tranger,
        priv->treedb_name,
        topic_name
    )) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Topic name not found in treedbs",
            "treedb_name",  "%s", priv->treedb_name,
            "topic_name",   "%s", topic_name,
            NULL
        );
        JSON_DECREF(jn_options)
        KW_DECREF(kw)
        return 0;
    }

    /*
     *  Only a `volatil` update lives in memory alone; every other one ends
     *  in an append, and a replica refuses the append. Refused BEFORE
     *  anything moves: the autolink path moves the links in memory first
     *  and saved last, and it answered the node although the save had been
     *  refused (up to 7.25.3). Its real caller is C_AUTHZ
     *  creating a user with a role from EV_IDP_USER_CREATED, an event that
     *  no command-level guard sees.
     */
    if(!volatil && !kw_get_bool(gobj, priv->tranger, "master", 0, KW_REQUIRED)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Cannot write a node on a READ-ONLY replica",
            "treedb_name",  "%s", priv->treedb_name,
            "topic_name",   "%s", topic_name,
            "id",           "%s", kw_get_str(gobj, kw, "id", "", 0),
            NULL
        );
        JSON_DECREF(jn_options)
        KW_DECREF(kw)
        return 0;
    }

    json_t *node = fetch_node(gobj, topic_name, kw);
    if(!node) {
        if(create) {
            node = treedb_create_node( // Return is NOT YOURS
                priv->tranger,
                priv->treedb_name,
                topic_name,
                json_incref(kw) // Don't use kw_incref for tranger
            );
        }
        if(!node) {
            /*
             *  Its own cause: the library logged why before this line. It
             *  logged gobj_log_last_message(), the process-global buffer of
             *  the last ERROR of anybody.
             */
            const char *msg = create?
                "Cannot update node: it does not exist and it cannot be created (see the previous log)" :
                "Cannot update node: it does not exist";
            log_data_fault(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", msg,
                "treedb_name",  "%s", priv->treedb_name,
                "topic_name",   "%s", topic_name,
                "id",           "%s", kw_get_str(gobj, kw, "id", "", 0),
                NULL
            );
            if(!treedb_peer_data()) {
                tranger2_trace_record(priv->tranger, topic_name, kw, msg);
            }
            JSON_DECREF(jn_options)
            KW_DECREF(kw)
            return 0;
        }
    } else {
        /*
         *  `create_only`: a NEW record, and one that exists is refused. The
         *  +New of a table typed an id that was taken, and `create` alone
         *  made that an update -- the existing record overwritten and, with
         *  autolink and empty selects, unlinked, answered "Node update!"
         *  (up to 7.24.1).
         */
        if(create_only) {
            log_data_fault(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "Node already exists",
                "treedb_name",  "%s", priv->treedb_name,
                "topic_name",   "%s", topic_name,
                "id",           "%s", kw_get_str(gobj, node, "id", "", 0),
                NULL
            );
            JSON_DECREF(jn_options)
            KW_DECREF(kw)
            return 0;
        }
        /*
         *  If node exists then it's an update
         */
        create = 0;
    }

    /*
     *  An autolink replaces the links by the ones kw carries; a seed link
     *  kw does not repeat would be dropped. The links a seed is declared
     *  with are as immutable as the seed. A PLAIN update moves the `file`
     *  columns it carries (treedb links them itself), so those are asked
     *  the same question, and only those.
     */
    if(!create && !volatil) {
        char ref[NAME_MAX*3];
        if(seed_link_missing_in_kw(
            gobj, topic_name, node, kw,
            autolink? FALSE: TRUE,
            ref, sizeof(ref)
        )) {
            log_data_fault(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "initial_load: update would drop a seed link",
                "treedb_name",  "%s", priv->treedb_name,
                "topic_name",   "%s", topic_name,
                "id",           "%s", kw_get_str(gobj, node, "id", "", 0),
                "ref",          "%s", ref,
                NULL
            );
            JSON_DECREF(jn_options)
            KW_DECREF(kw)
            return 0;
        }
    }

    if(volatil) {
        set_volatil_values(
            priv->tranger,
            topic_name,
            node,  // NOT owned
            kw, // NOT owned
            TRUE
        );

    } else if(autolink) {
        /*
         *  The fields (not for a node just created from kw), the links kw
         *  names and the save are ONE write: a save that fails takes all of
         *  it back and tells none of its events (7.25.4 made it three calls,
         *  each closed before the save: a failed save left memory with the
         *  fields and the links, and the LINKED told).
         *
         *  A link that cannot be made does not cost the record its save: a
         *  link can be repaired later, a lost record cannot.
         */
        if(!treedb_update_node_and_links( // Return is NOT YOURS
            priv->tranger,
            node,
            json_incref(kw), // Don't use kw_incref for tranger
            create? FALSE: TRUE,
            &links_refused
        )) {
            // Error already logged
            if(create) {
                /*
                 *  The create itself is on disk: said, because the answer
                 *  is a failure all the same.
                 */
                log_data_fault(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_TREEDB,
                    "msg",          "%s", "Node created, but its links cannot be saved (autolink): the node stays without them",
                    "treedb_name",  "%s", priv->treedb_name,
                    "topic_name",   "%s", topic_name,
                    "id",           "%s", kw_get_str(gobj, node, "id", "", 0),
                    NULL
                );
            }
            JSON_DECREF(jn_options)
            KW_DECREF(kw)
            return 0;
        }

    } else if(!create) {
        /*
         *  A refused update used to be answered as a success: the
         *  return was dropped, and the caller got the collapsed view of
         *  a node that had not changed.
         */
        if(!treedb_update_node( // Return is NOT YOURS
            priv->tranger,
            node,
            json_incref(kw), // Don't use kw_incref for tranger
            TRUE
        )) {
            // Error already logged
            JSON_DECREF(jn_options)
            KW_DECREF(kw)
            return 0;
        }
    }

    priv->links_refused = links_refused;

    KW_DECREF(kw)

    return node_collapsed_view( // Return MUST be decref
        priv->tranger,
        node, // not owned
        jn_options // owned fkey,hook options
    );
}

/***************************************************************************
 *      Framework Method
 ***************************************************************************/
PRIVATE int mt_delete_node(
    hgobj gobj,
    const char *topic_name,
    json_t *kw,         // 'id' and pkey2s fields are used to find the node
    json_t *jn_options, // "force" "no_verbose"
    hgobj src
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(gobj_trace_level(gobj) & TRACE_METHODS) {
        trace_machine("🗳 %s %s%s%s: '%s^%s', src: %s",
            gobj_short_name(gobj),
            On_Yellow BIWhite,
            "delete_node",
            Color_Off,
            topic_name,
            kw_get_str(gobj, kw, "id", "", 0),
            gobj_short_name(src)
        );
        if(gobj_trace_level(gobj) & (TRACE_EV_KW)) {
            gobj_trace_json_masked(gobj, kw, "method delete_node kw");
        }
    }

    /*
     *  A replica cannot write, and this is the one question to ask BEFORE
     *  anything moves: the treedb moves the links in memory first and
     *  meets the refused save last, so a direct C caller got -1 over a
     *  replica whose memory said what its disk did not. The commands ask
     *  it already.
     */
    if(!treedb_is_master(gobj)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Cannot delete a node on a READ-ONLY replica",
            "treedb_name",  "%s", priv->treedb_name,
            NULL
        );
        JSON_DECREF(jn_options)
        JSON_DECREF(kw)
        return -1;
    }

    /*-----------------------------------*
     *      Check appropriate topic
     *-----------------------------------*/
    if(!treedb_is_treedbs_topic(
        priv->tranger,
        priv->treedb_name,
        topic_name
    )) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Topic name not found in treedbs",
            "treedb_name",  "%s", priv->treedb_name,
            "topic_name",   "%s", topic_name,
            NULL
        );
        JSON_DECREF(jn_options)
        JSON_DECREF(kw)
        return -1;  // a refusal, like every other one below: 0 read as "deleted"
    }

    const char *id = kw_get_str(gobj, kw, "id", 0, 0);
    if(empty_string(id)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "id required to delete node",
            "treedb_name",  "%s", priv->treedb_name,
            "topic_name",   "%s", topic_name,
            NULL
        );
        JSON_DECREF(kw)
        JSON_DECREF(jn_options)
        return -1;
    }

    json_t *main_node = treedb_get_node( // WARNING Return is NOT YOURS, pure node
        priv->tranger,
        priv->treedb_name,
        topic_name,
        id
    );
    if(!main_node) {
        BOOL no_verbose = kw_get_bool(gobj, jn_options, "no_verbose", 0, KW_WILD_NUMBER);
        if(!no_verbose) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "node not found",
                "treedb_name",  "%s", priv->treedb_name,
                "topic_name",   "%s", topic_name,
                "id",           "%s", id,
                NULL
            );
        }
        JSON_DECREF(kw)
        JSON_DECREF(jn_options)
        return -1;
    }

    /*
     *  Deleting the parent is the one cut of a seed link that never passes
     *  through unlink_nodes: with force, treedb_delete_node() unlinks every
     *  child itself. A node a seed hangs from stays.
     */
    char seed[NAME_MAX*2];
    if(seed_hanging_from(gobj, topic_name, id, seed, sizeof(seed))) {
        log_data_fault(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "initial_load: cannot delete the parent of a seed link",
            "treedb_name",  "%s", priv->treedb_name,
            "topic_name",   "%s", topic_name,
            "id",           "%s", id,
            "seed",         "%s", seed,
            NULL
        );
        JSON_DECREF(kw)
        JSON_DECREF(jn_options)
        return -1;
    }

    /*
     *  An instance named that is not there deletes nothing: left out of the
     *  filter below, the whole key went. A value that is not a string names
     *  no instance, but the one the node itself has (a whole node is given)
     */
    json_t *pkey2s_list = treedb_topic_pkey2s(priv->tranger, topic_name);
    int idx; json_t *jn_pkey2_name;
    json_array_foreach(pkey2s_list, idx, jn_pkey2_name) {
        const char *pkey2_name = json_string_value(jn_pkey2_name);
        if(empty_string(pkey2_name)) {
            continue;   // a topic with `'pkey2s': ''` has none
        }
        json_t *jn_key2 = json_object_get(kw, pkey2_name);
        const char *key2 = json_string_value(jn_key2);
        if(json_absent(jn_key2) || (key2 && empty_string(key2))) {
            continue;   // no instance named
        }
        if(key2? treedb_get_instance(
            priv->tranger,
            priv->treedb_name,
            topic_name,
            pkey2_name,
            id,     // primary key
            key2    // secondary key
        ) != NULL : json_equal(jn_key2, json_object_get(main_node, pkey2_name))) {
            continue;
        }
        if(!kw_get_bool(gobj, jn_options, "no_verbose", 0, KW_WILD_NUMBER)) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "instance of the node not found, nothing deleted",
                "treedb_name",  "%s", priv->treedb_name,
                "topic_name",   "%s", topic_name,
                "id",           "%s", id,
                "pkey2",        "%s", pkey2_name,
                "value",        "%j", jn_key2,
                NULL
            );
        }
        json_decref(pkey2s_list);
        JSON_DECREF(kw)
        JSON_DECREF(jn_options)
        return -1;
    }

    json_t *node = 0;
    int ret = 0;
    json_t *jn_filter = json_object();

    /*
     *  Check if it has secondary keys
     *
     *  The branch below relies on this invariant of tr_treedb: a pkey2
     *  lookup of the PRIMARY's own value answers the primary node itself.
     *  The index keeps one node per (id, key2) and the slot of the
     *  primary's value names the primary: a create does not make a new
     *  instance the primary (and the create that makes the primary takes
     *  the slot of its value), a save re-points the slot of its value but
     *  never a slot the primary holds (and refuses a value changed in
     *  place), a load puts the primary in it.
     *  So `node != main_node` is never the primary's instance, and a
     *  delete that names the primary's value reaches treedb_delete_node()
     *  alone, which takes every instance of the key -- or none, when it is
     *  refused. Would the lookup answer a copy of the primary, its rows
     *  were tombstoned here before a refused delete of the key (7.25.4).
     */
    json_array_foreach(pkey2s_list, idx, jn_pkey2_name) {
        const char *pkey2_name = json_string_value(jn_pkey2_name);
        if(empty_string(pkey2_name)) {
            continue;
        }
        const char *key2 = json_string_value(json_object_get(kw, pkey2_name));
        node = treedb_get_instance( // WARNING Return is NOT YOURS, pure node
            priv->tranger,
            priv->treedb_name,
            topic_name,
            pkey2_name,
            id,     // primary key
            key2    // secondary key
        );
        if(node && node != main_node) {
            json_object_set_new(jn_filter, pkey2_name, json_string(key2));
            ret += treedb_delete_instance(
                priv->tranger,
                node,
                pkey2_name,
                json_incref(jn_options)
            );
        }
    }
    json_decref(pkey2s_list);

    if(kw_match_simple(main_node, jn_filter)) {
        int r = treedb_delete_node(
            priv->tranger,
            main_node,
            json_incref(jn_options)
        );
        ret += r;
    }

    JSON_DECREF(kw)
    JSON_DECREF(jn_options)
    return ret;
}

/***************************************************************************
 *      Framework Method
 ***************************************************************************/
PRIVATE int mt_link_nodes(
    hgobj gobj,
    const char *hook,
    const char *parent_topic_name,
    json_t *parent_record,  // owned
    const char *child_topic_name,
    json_t *child_record,  // owned
    hgobj src
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(gobj_trace_level(gobj) & TRACE_METHODS) {
        trace_machine("🗳 %s %s%s%s: '%s^%s' <- '%s^%s', src: %s",
            gobj_short_name(gobj),
            On_Yellow BIWhite,
            "link_nodes",
            Color_Off,
            parent_topic_name,
            kw_get_str(gobj, parent_record, "id", "", 0),
            child_topic_name,
            kw_get_str(gobj, child_record, "id", "", 0),
            gobj_short_name(src)
        );
        if(gobj_trace_level(gobj) & (TRACE_EV_KW)) {
            gobj_trace_json_masked(gobj, parent_record, "method link_nodes parent");
            gobj_trace_json_masked(gobj, child_record, "method link_nodes child");
        }
    }

    /*
     *  A replica cannot write, and this is the one question to ask BEFORE
     *  anything moves: the treedb moves the links in memory first and
     *  meets the refused save last, so a direct C caller got -1 over a
     *  replica whose memory said what its disk did not. The commands ask
     *  it already.
     */
    if(!treedb_is_master(gobj)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Cannot link nodes on a READ-ONLY replica",
            "treedb_name",  "%s", priv->treedb_name,
            NULL
        );
        JSON_DECREF(parent_record)
        JSON_DECREF(child_record)
        return -1;
    }

    if(refuse_peer_col_name(gobj, "hook", hook)) {
        JSON_DECREF(parent_record)
        JSON_DECREF(child_record)
        return -1;
    }

    /*-----------------------------------*
     *      Check appropriate topic
     *-----------------------------------*/
    if(!treedb_is_treedbs_topic(
        priv->tranger,
        priv->treedb_name,
        parent_topic_name
    )) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Topic name not found in treedbs",
            "treedb_name",  "%s", priv->treedb_name,
            "topic_name",   "%s", parent_topic_name,
            NULL
        );
        JSON_DECREF(parent_record)
        JSON_DECREF(child_record)
        return -1;
    }

    if(!treedb_is_treedbs_topic(
        priv->tranger,
        priv->treedb_name,
        child_topic_name
    )) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Topic name not found in treedbs",
            "treedb_name",  "%s", priv->treedb_name,
            "topic_name",   "%s", child_topic_name,
            NULL
        );
        JSON_DECREF(parent_record)
        JSON_DECREF(child_record)
        return -1;
    }

    /*-------------------------------*
     *      Recover nodes
     *-------------------------------*/
    //const char *parent_topic_name = kw_get_str(parent_record, "__md_treedb__`topic_name", 0, 0);
    //const char *child_topic_name = kw_get_str(child_record, "__md_treedb__`topic_name", 0, 0);

    json_t *parent_node = fetch_node( // WARNING Return is NOT YOURS, pure node
        gobj,
        parent_topic_name,
        parent_record
    );
    if(!parent_node) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "parent node not found",
            NULL
        );
        tranger2_trace_record(priv->tranger, parent_topic_name, parent_record, "parent node not found");
        JSON_DECREF(parent_record)
        JSON_DECREF(child_record)
        return -1;
    }

    json_t *child_node = fetch_node( // WARNING Return is NOT YOURS, pure node
        gobj,
        child_topic_name,
        child_record
    );
    if(!child_node) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "child node not found",
            NULL
        );
        tranger2_trace_record(priv->tranger, child_topic_name, child_record, "child node not found");
        JSON_DECREF(parent_record)
        JSON_DECREF(child_record)
        return -1;
    }

    JSON_DECREF(parent_record)
    JSON_DECREF(child_record)

    /*
     *  A link into a single-valued fkey does not add, it REPLACES: the
     *  fourth way to cut a link a seed is declared with, and the one that
     *  passes through neither unlink_nodes nor update_node nor delete_node.
     */
    char ref[NAME_MAX*3];
    char lost[NAME_MAX*3];
    snprintf(ref, sizeof(ref), "%s^%s^%s",
        parent_topic_name, kw_get_str(gobj, parent_node, "id", "", 0), hook
    );
    const char *child_id = kw_get_str(gobj, child_node, "id", "", 0);
    if(seed_link_overwritten_by(
        gobj, parent_topic_name, hook, child_topic_name, child_node, ref, lost, sizeof(lost)
    )) {
        log_data_fault(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "initial_load: link would overwrite a seed link",
            "treedb_name",  "%s", priv->treedb_name,
            "topic_name",   "%s", child_topic_name,
            "id",           "%s", child_id,
            "ref",          "%s", lost,
            NULL
        );
        return -1;
    }

    return treedb_link_nodes(
        priv->tranger,
        hook,
        parent_node,
        child_node
    );
}

/***************************************************************************
 *      Framework Method
 ***************************************************************************/
PRIVATE int mt_unlink_nodes(
    hgobj gobj,
    const char *hook,
    const char *parent_topic_name,
    json_t *parent_record,  // owned
    const char *child_topic_name,
    json_t *child_record,  // owned
    hgobj src
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(gobj_trace_level(gobj) & TRACE_METHODS) {
        trace_machine("🗳 %s %s%s%s: '%s^%s' <- '%s^%s', src: %s",
            gobj_short_name(gobj),
            On_Yellow BIWhite,
            "unlink_nodes",
            Color_Off,
            parent_topic_name,
            kw_get_str(gobj, parent_record, "id", "", 0),
            child_topic_name,
            kw_get_str(gobj, child_record, "id", "", 0),
            gobj_short_name(src)
        );
        if(gobj_trace_level(gobj) & (TRACE_EV_KW)) {
            gobj_trace_json_masked(gobj, parent_record, "method unlink_nodes parent");
            gobj_trace_json_masked(gobj, child_record, "method unlink_nodes child");
        }
    }

    /*
     *  A replica cannot write, and this is the one question to ask BEFORE
     *  anything moves: the treedb moves the links in memory first and
     *  meets the refused save last, so a direct C caller got -1 over a
     *  replica whose memory said what its disk did not. The commands ask
     *  it already.
     */
    if(!treedb_is_master(gobj)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Cannot unlink nodes on a READ-ONLY replica",
            "treedb_name",  "%s", priv->treedb_name,
            NULL
        );
        JSON_DECREF(parent_record)
        JSON_DECREF(child_record)
        return -1;
    }

    if(refuse_peer_col_name(gobj, "hook", hook)) {
        JSON_DECREF(parent_record)
        JSON_DECREF(child_record)
        return -1;
    }

    /*-----------------------------------*
     *      Check appropriate topic
     *-----------------------------------*/
    if(!treedb_is_treedbs_topic(
        priv->tranger,
        priv->treedb_name,
        parent_topic_name
    )) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Topic name not found in treedbs",
            "treedb_name",  "%s", priv->treedb_name,
            "topic_name",   "%s", parent_topic_name,
            NULL
        );
        JSON_DECREF(parent_record)
        JSON_DECREF(child_record)
        return -1;
    }

    if(!treedb_is_treedbs_topic(
        priv->tranger,
        priv->treedb_name,
        child_topic_name
    )) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Topic name not found in treedbs",
            "treedb_name",  "%s", priv->treedb_name,
            "topic_name",   "%s", child_topic_name,
            NULL
        );
        JSON_DECREF(parent_record)
        JSON_DECREF(child_record)
        return -1;
    }

    /*-------------------------------*
     *      Recover nodes
     *-------------------------------*/
    //const char *parent_topic_name = kw_get_str(parent_record, "__md_treedb__`topic_name", 0, 0);
    //const char *child_topic_name = kw_get_str(child_record, "__md_treedb__`topic_name", 0, 0);

    json_t *parent_node = fetch_node( // WARNING Return is NOT YOURS, pure node
        gobj,
        parent_topic_name,
        parent_record
    );
    if(!parent_node) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "parent node not found",
            NULL
        );
        tranger2_trace_record(priv->tranger, parent_topic_name, parent_record, "parent node not found");
        JSON_DECREF(parent_record)
        JSON_DECREF(child_record)
        return -1;
    }

    json_t *child_node = fetch_node( // WARNING Return is NOT YOURS, pure node
        gobj,
        child_topic_name,
        child_record
    );
    if(!child_node) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "child node not found",
            NULL
        );
        tranger2_trace_record(priv->tranger, child_topic_name, child_record, "child node not found");
        JSON_DECREF(parent_record)
        JSON_DECREF(child_record)
        return -1;
    }

    JSON_DECREF(parent_record)
    JSON_DECREF(child_record)

    /*
     *  The links a seed is declared with are as immutable as the seed.
     */
    char ref[NAME_MAX*3];
    snprintf(ref, sizeof(ref), "%s^%s^%s",
        parent_topic_name, kw_get_str(gobj, parent_node, "id", "", 0), hook
    );
    const char *child_id = kw_get_str(gobj, child_node, "id", "", 0);
    if(seed_declares_link(gobj, child_topic_name, child_id, ref)) {
        log_data_fault(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "initial_load: cannot unlink a seed link",
            "treedb_name",  "%s", priv->treedb_name,
            "topic_name",   "%s", child_topic_name,
            "id",           "%s", child_id,
            "ref",          "%s", ref,
            NULL
        );
        return -1;
    }

    return treedb_unlink_nodes(
        priv->tranger,
        hook,
        parent_node,
        child_node
    );
}

/***************************************************************************
 *      Framework Method
 ***************************************************************************/
PRIVATE json_t *mt_get_node(
    hgobj gobj,
    const char *topic_name,
    json_t *kw,         // 'id' and pkey2s fields are used to find the node
    json_t *jn_options, // fkey,hook options
    hgobj src
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*-----------------------------------*
     *      Check appropriate topic
     *-----------------------------------*/
    if(!treedb_is_treedbs_topic(
        priv->tranger,
        priv->treedb_name,
        topic_name
    )) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Topic name not found in treedbs",
            "treedb_name",  "%s", priv->treedb_name,
            "topic_name",   "%s", topic_name,
            NULL
        );
        JSON_DECREF(jn_options)
        KW_DECREF(kw)
        return 0;
    }

    json_t *node = fetch_node(gobj, topic_name, kw);
    if(!node) {
        // Silence
        JSON_DECREF(jn_options)
        KW_DECREF(kw)
        return 0;
    }

    KW_DECREF(kw)
    return node_collapsed_view( // Return MUST be decref
        priv->tranger, // not owned
        node, // not owned
        jn_options // owned
    );
}

/***************************************************************************
 *      Framework Method
 ***************************************************************************/
PRIVATE json_t *mt_list_nodes(
    hgobj gobj,
    const char *topic_name,
    json_t *jn_filter,
    json_t *jn_options, // "include-instances" fkey,hook options
    hgobj src
)
{
    return list_nodes_views(gobj, topic_name, jn_filter, jn_options, 1, 0, NULL);
}

/***************************************************************************
 *      Framework Method
 ***************************************************************************/
PRIVATE json_t *mt_list_instances(
    hgobj gobj,
    const char *topic_name,
    const char *pkey2,
    json_t *jn_filter,
    json_t *jn_options, // fkey,hook options
    hgobj src
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*-----------------------------------*
     *      Check appropriate topic
     *-----------------------------------*/
    if(!treedb_is_treedbs_topic(
        priv->tranger,
        priv->treedb_name,
        topic_name
    )) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Topic name not found in treedbs",
            "treedb_name",  "%s", priv->treedb_name,
            "topic_name",   "%s", topic_name,
            NULL
        );
        JSON_DECREF(jn_filter);
        JSON_DECREF(jn_options)
        return 0;
    }

    // TODO Filtra la lista con los nodos con permiso para leer

    json_t *iter = treedb_list_instances( // Return MUST be decref
        priv->tranger,
        priv->treedb_name,
        topic_name,
        pkey2,
        json_incref(jn_filter),
        0
    );


    json_t *list = json_array();
    int idx; json_t *node;
    json_array_foreach(iter, idx, node) {
        json_array_append_new(
            list,
            node_collapsed_view(
                priv->tranger,
                node,
                json_incref(jn_options)
            )
        );
    }
    json_decref(iter);

    JSON_DECREF(jn_filter)
    JSON_DECREF(jn_options)
    return list;
}

/***************************************************************************
 *      Framework Method
 ***************************************************************************/
PRIVATE json_t *mt_node_parents(
    hgobj gobj,
    const char *topic_name,
    json_t *kw,         // 'id' and pkey2s fields are used to find the node
    const char *link,   // fkey
    json_t *jn_options, // owned , fkey options
    hgobj src
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    if(!jn_options) {
        jn_options = json_object();     // the options are optional: asked of no dict, every kw_get_bool() logs
    }

    /*-----------------------------------*
     *      Check appropriate topic
     *-----------------------------------*/
    if(!treedb_is_treedbs_topic(
        priv->tranger,
        priv->treedb_name,
        topic_name
    )) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Topic name not found in treedbs",
            "treedb_name",  "%s", priv->treedb_name,
            "topic_name",   "%s", topic_name,
            NULL
        );
        JSON_DECREF(jn_options)
        JSON_DECREF(kw)
        return 0;
    }

    json_t *node = fetch_node(gobj, topic_name, kw);
    if(!node) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Node not found",
            "treedb_name",  "%s", priv->treedb_name,
            "topic_name",   "%s", topic_name,
            "id",           "%.64s", kw_get_str(gobj, kw, "id", "", 0),
            NULL
        );
        JSON_DECREF(jn_options)
        JSON_DECREF(kw)
        return 0;
    }

    /*
     *  Return a list of parent nodes pointed by the link (fkey)
     */
    if(!empty_string(link)) {
        if(refuse_peer_col_name(gobj, "link", link)) {
            JSON_DECREF(jn_options)
            JSON_DECREF(kw)
            return 0;
        }
        if(refuse_peer_col_without_flag(gobj, topic_name, "link", link, "fkey")) {
            JSON_DECREF(jn_options)
            JSON_DECREF(kw)
            return 0;
        }
        JSON_DECREF(kw)
        return treedb_parent_refs( // Return MUST be decref
            priv->tranger,
            link, // must be a fkey field
            node, // not owned
            jn_options
        );
    }

    /*
     *  If no link return all links
     */
    json_t *parents = json_array();
    json_t *links = treedb_get_topic_links(priv->tranger, priv->treedb_name, topic_name);
    int idx; json_t *jn_link;
    json_array_foreach(links, idx, jn_link) {
        json_t *parents_ = treedb_parent_refs( // Return MUST be decref
            priv->tranger,
            json_string_value(jn_link), // must be a fkey field
            node, // not owned
            json_incref(jn_options)
        );
        json_array_extend(parents, parents_);
        JSON_DECREF(parents_);
    }
    JSON_DECREF(links)

    JSON_DECREF(jn_options)
    JSON_DECREF(kw)
    return parents;
}

/***************************************************************************
 *      Framework Method
 ***************************************************************************/
PRIVATE json_t *mt_node_children(
    hgobj gobj,
    const char *topic_name,
    json_t *kw,         // 'id' and pkey2s fields are used to find the node
    const char *hook,
    json_t *jn_filter,  // filter to children tree
    json_t *jn_options, // fkey,hook options, "recursive"
    hgobj src
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    if(!jn_options) {
        jn_options = json_object();     // the options are optional: asked of no dict, every kw_get_bool() logs
    }

    /*-----------------------------------*
     *      Check appropriate topic
     *-----------------------------------*/
    if(!treedb_is_treedbs_topic(
        priv->tranger,
        priv->treedb_name,
        topic_name
    )) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Topic name not found in treedbs",
            "treedb_name",  "%s", priv->treedb_name,
            "topic_name",   "%s", topic_name,
            NULL
        );
        JSON_DECREF(jn_filter);
        JSON_DECREF(jn_options)
        JSON_DECREF(kw)
        return 0;
    }

    json_t *node = fetch_node(gobj, topic_name, kw);
    if(!node) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Node not found",
            "treedb_name",  "%s", priv->treedb_name,
            "topic_name",   "%s", topic_name,
            "id",           "%.64s", kw_get_str(gobj, kw, "id", "", 0),
            NULL
        );
        JSON_DECREF(jn_filter);
        JSON_DECREF(jn_options)
        JSON_DECREF(kw)
        return 0;
    }

    if(refuse_peer_col_name(gobj, "hook", hook) ||
            refuse_peer_col_without_flag(gobj, topic_name, "hook", hook, "hook")) {
        JSON_DECREF(jn_filter);
        JSON_DECREF(jn_options)
        JSON_DECREF(kw)
        return 0;
    }

    /*
     *  Return a list of child nodes of the hook
     */
    json_t *iter = treedb_node_children( // Return MUST be decref
        priv->tranger,
        hook, // must be a hook field
        node, // not owned
        json_incref(jn_filter),
        json_incref(jn_options)
    );

    if(!iter) {
        // Error already logged
        JSON_DECREF(jn_filter);
        JSON_DECREF(jn_options)
        JSON_DECREF(kw)
        return 0;
    }

    json_t *children = json_array();

    int idx; json_t *child;
    json_array_foreach(iter, idx, child) {
        json_array_append_new(
            children,
            node_collapsed_view(
                priv->tranger,
                child,
                json_incref(jn_options)
            )
        );
    }
    json_decref(iter);

    JSON_DECREF(jn_filter);
    JSON_DECREF(jn_options)
    JSON_DECREF(kw)
    return children;
}

/***************************************************************************
 *      Framework Method
 ***************************************************************************/
PRIVATE json_t *mt_topic_jtree(
    hgobj gobj,
    const char *topic_name,
    const char *hook,   // hook to build the hierarchical tree
    const char *rename_hook, // change the hook name in the tree response
    json_t *kw,         // 'id' and pkey2s fields are used to find the root node
    json_t *jn_filter,  // filter to match records
    json_t *jn_options, // fkey,hook options
    hgobj src
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*-----------------------------------*
     *      Check appropriate topic
     *-----------------------------------*/
    if(!treedb_is_treedbs_topic(
        priv->tranger,
        priv->treedb_name,
        topic_name
    )) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Topic name not found in treedbs",
            "treedb_name",  "%s", priv->treedb_name,
            "topic_name",   "%s", topic_name,
            NULL
        );
        JSON_DECREF(jn_filter);
        JSON_DECREF(jn_options)
        JSON_DECREF(kw)
        return 0;
    }

    /*
     *  If root node is not specified then the first with no parent is used
     */
    json_t *node = fetch_node(gobj, topic_name, kw);
    if(!node) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Node not found",
            "treedb_name",  "%s", priv->treedb_name,
            "topic_name",   "%s", topic_name,
            "id",           "%.64s", kw_get_str(gobj, kw, "id", "", 0),
            NULL
        );
        JSON_DECREF(jn_filter);
        JSON_DECREF(jn_options)
        JSON_DECREF(kw)
        return 0;
    }

    if(refuse_peer_col_name(gobj, "hook", hook) ||
            (!empty_string(rename_hook) && refuse_peer_col_name(gobj, "rename_hook", rename_hook)) ||
            refuse_peer_col_without_flag(gobj, topic_name, "hook", hook, "hook")) {
        JSON_DECREF(jn_filter);
        JSON_DECREF(jn_options)
        JSON_DECREF(kw)
        return 0;
    }

    /*
     *  Return a tree of child nodes of the hook
     */
    JSON_DECREF(kw)
    return treedb_node_jtree( // Return MUST be decref
        priv->tranger,
        hook, // must be a hook field
        rename_hook,
        node, // not owned
        jn_filter,
        jn_options
    );
}

/***************************************************************************
 *      Framework Method
 ***************************************************************************/
PRIVATE json_t *mt_node_tree(
    hgobj gobj,
    const char *topic_name,
    json_t *kw,         // 'id' and pkey2s fields are used to find the root node
    json_t *jn_options, // "with_metatada"
    hgobj src
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    if(!jn_options) {
        jn_options = json_object();
    }

    /*-----------------------------------*
     *      Check appropriate topic
     *-----------------------------------*/
    if(!treedb_is_treedbs_topic(
        priv->tranger,
        priv->treedb_name,
        topic_name
    )) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Topic name not found in treedbs",
            "treedb_name",  "%s", priv->treedb_name,
            "topic_name",   "%s", topic_name,
            NULL
        );
        JSON_DECREF(jn_options)
        JSON_DECREF(kw)
        return 0;
    }

    /*
     *  If root node is not specified then the first with no parent is used
     */
    json_t *node = fetch_node(gobj, topic_name, kw);
    if(!node) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Node not found",
            "treedb_name",  "%s", priv->treedb_name,
            "topic_name",   "%s", topic_name,
            "id",           "%.64s", kw_get_str(gobj, kw, "id", "", 0),
            NULL
        );
        JSON_DECREF(jn_options)
        JSON_DECREF(kw)
        return 0;
    }

    /*
     *  Return the duplicated full node
     *  HACK read the option BEFORE releasing it: JSON_DECREF also nulls
     *  the variable, so reading it afterwards asked the option to a NULL
     *  kw — with_metadata never took effect and every call logged.
     */
    BOOL with_metadata = kw_get_bool(gobj, jn_options, "with_metadata", 0, KW_WILD_NUMBER);

    JSON_DECREF(jn_options)
    JSON_DECREF(kw)

    if(with_metadata) {
        json_t *copy = json_deep_copy(node);
        mark_copy_not_pure(copy);
        return copy;
    } else {
        return kw_filter_metadata(gobj, json_incref(node));
    }
}

/***************************************************************************
 *      Framework Method
 ***************************************************************************/
PRIVATE int mt_shoot_snap(
    hgobj gobj,
    const char *name,
    json_t *kw,
    hgobj src
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *description = kw_get_str(gobj, kw, "description", "", 0);
    int ret = treedb_shoot_snap(
        priv->tranger,
        priv->treedb_name,
        name,
        description
    );
    KW_DECREF(kw)
    return ret;
}

/***************************************************************************
 *      Framework Method
 ***************************************************************************/
PRIVATE int mt_activate_snap(
    hgobj gobj,
    const char *tag,
    json_t *kw,
    hgobj src
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    KW_DECREF(kw)

    return treedb_activate_snap(
        priv->tranger,
        priv->treedb_name,
        tag
    );
}

/***************************************************************************
 *      Framework Method
 ***************************************************************************/
PRIVATE json_t *mt_list_snaps(
    hgobj gobj,
    json_t *filter,
    hgobj src
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    return treedb_list_snaps(
        priv->tranger,
        priv->treedb_name,
        filter
    );
}




/***************************************************************************
 *  Can this treedb be WRITTEN?
 *
 *  Only the master of the tranger can. A non-master treedb is a REPLICA: it
 *  follows from disk what the master appends and deletes (tr_treedb.c, "A
 *  REPLICA FOLLOWS ITS MASTER"), so a write here lands in the in-memory
 *  treedb, never reaches the store, and is gone at the next record of its
 *  node, or at the next reload. Worse, it looked like it worked: the write
 *  commands answered success with the node they had just built, and
 *  tranger2_append_record()'s own "NO master" guard is never reached because
 *  a non-master treedb does not attempt the append at all -- so nothing was
 *  logged either. An editor showed a saved row that was already lost.
 ***************************************************************************/
PRIVATE BOOL treedb_is_master(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    return kw_get_bool(gobj, priv->tranger, "master", 0, KW_REQUIRED);
}

/***************************************************************************
 *  The response a write command gives on a replica. Checked BEFORE authz on
 *  purpose: on a replica nobody can write, whoever they are, and answering
 *  -403 would send an operator looking for a permission that would not help.
 ***************************************************************************/
PRIVATE json_t *build_readonly_response(hgobj gobj, json_t *kw)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    return msg_iev_build_response(
        gobj,
        -1,
        json_sprintf("%s: treedb '%s' is READ-ONLY, this yuno is not the master of its tranger",
            gobj_yuno_role_plus_name(),
            priv->treedb_name
        ),
        0,
        0,
        kw  // owned
    );
}

/***************************************************************************
 *  Has the user of the kw `permission` on the node `id` of `topic_name` of
 *  this treedb? NULL (or empty) is "all of them": the whole topic, the
 *  whole treedb. It is what the command acts on, told by the command: up to
 *  7.44.5 the scope of a role was compared with the kw of the client, who
 *  could add to it the keys of another node.
 ***************************************************************************/
PRIVATE BOOL user_may_in(
    hgobj gobj,
    const char *permission,
    const char *treedb_name,    // NULL: this one
    const char *topic_name,
    const char *id,
    json_t *kw,     // NOT owned
    hgobj src
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    return gobj_user_has_authz_on(
        gobj,
        permission,
        json_pack("{s:s, s:s*, s:s*}",
            "treedb_name", empty_string(treedb_name)? priv->treedb_name : treedb_name,
            "topic_name", empty_string(topic_name)? NULL : topic_name,
            "id", empty_string(id)? NULL : id
        ),
        kw,
        src
    );
}

/***************************************************************************
 *  The response of a command the user has no `permission` for, or NULL when
 *  they have it (kw untouched). One permission per command, and every command
 *  that reads or writes the treedb asks for one: only `nodes` and the four
 *  node writes used to, so `node`, `link-nodes`, `import-db`, the snaps...
 *  answered anyone the gate let in.
 ***************************************************************************/
PRIVATE json_t *refuse_without_authz(
    hgobj gobj,
    const char *permission,
    const char *topic_name, // NULL: the whole treedb
    const char *id,         // NULL: the whole topic
    json_t *kw,             // owned only when refused
    hgobj src
)
{
    if(user_may_in(gobj, permission, NULL, topic_name, id, kw, src)) {
        return NULL;
    }
    return msg_iev_build_response(
        gobj,
        -403,
        json_sprintf("No permission to '%s' in service '%s'", permission, gobj_name(gobj)),
        0,
        0,
        kw  // owned
    );
}

/***************************************************************************
 *  The response of a command whose options ask for `show_hidden` without
 *  the permission for it, or NULL (kw untouched). The options of a command
 *  are the PEER's, and `show_hidden` is what turns the null mask of a
 *  column flagged 'hidden' (the credentials of a user) into its value: it
 *  asks `update`, as the write that replaces that value does. Up to 7.33.0
 *  the option was handed to the view as it came, so `read` -- the
 *  permission to list -- read every hidden column. Only the commands ask:
 *  the methods take the option of a C caller as it is (C_AUTHZ checks a
 *  password with it).
 ***************************************************************************/
PRIVATE json_t *refuse_show_hidden_without_authz(
    hgobj gobj,
    json_t *jn_options, // NOT owned
    const char *topic_name,
    const char *id,     // NULL: the whole topic
    json_t *kw,         // owned only when refused
    hgobj src
)
{
    if(!jn_options || !kw_get_bool(gobj, jn_options, "show_hidden", 0, KW_WILD_NUMBER)) {
        return NULL;
    }
    if(user_may_in(gobj, "update", NULL, topic_name, id, kw, src)) {
        return NULL;
    }
    return msg_iev_build_response(
        gobj,
        -403,
        json_sprintf("No permission to '%s' in service '%s': the option 'show_hidden' asks for it",
            "update", gobj_name(gobj)),
        0,
        0,
        kw  // owned
    );
}

/***************************************************************************
 *  The id of a record of a peer, for its permission: a string, or NULL.
 *  Quiet: the record is checked after the permission.
 ***************************************************************************/
PRIVATE const char *id_of_record(json_t *record)
{
    return json_string_value(json_object_get(record, "id"));
}

/***************************************************************************
 *  The topic and the id of a ref of a peer, "topic^id" (a child: the id is
 *  all the rest) or "topic^id^hook" (a parent), for its permission. Quiet:
 *  the ref is checked after the permission. A ref of another shape names
 *  nothing, both empty: the whole treedb.
 ***************************************************************************/
PRIVATE void ends_of_ref(
    const char *ref,
    BOOL is_parent,
    char *topic_name, size_t topic_name_size,
    char *id, size_t id_size
)
{
    *topic_name = 0;
    *id = 0;

    const char *first = strchr(ref, '^');
    if(!first) {
        return;
    }
    size_t topic_len = (size_t)(first - ref);
    size_t id_len = strlen(first + 1);
    if(is_parent) {
        const char *last = strrchr(ref, '^');
        if(last == first || strchr(first + 1, '^') != last) {
            return;
        }
        id_len = (size_t)(last - first - 1);
    }
    if(topic_len == 0 || topic_len >= topic_name_size || id_len == 0 || id_len >= id_size) {
        return;
    }
    snprintf(topic_name, topic_name_size, "%.*s", (int)topic_len, ref);
    snprintf(id, id_size, "%.*s", (int)id_len, first + 1);
}

/***************************************************************************
 *  A link (and an unlink) is an `update` of its two ends. It writes the
 *  child only, but what it gives is the parent's: the role a user gets, the
 *  group a device enters. With the child alone, who may update one node
 *  could hang it from any other.
 ***************************************************************************/
PRIVATE json_t *refuse_link_without_authz(
    hgobj gobj,
    const char *parent_ref,
    const char *child_ref,
    json_t *kw,     // owned only when refused
    hgobj src
)
{
    char topic_name[NAME_MAX];
    char id[RECORD_KEY_VALUE_MAX];

    ends_of_ref(child_ref, FALSE, topic_name, sizeof(topic_name), id, sizeof(id));
    json_t *refused = refuse_without_authz(gobj, "update", topic_name, id, kw, src);
    if(refused) {
        return refused;
    }
    ends_of_ref(parent_ref, TRUE, topic_name, sizeof(topic_name), id, sizeof(id));
    return refuse_without_authz(gobj, "update", topic_name, id, kw, src);
}

/***************************************************************************
 *  A link through an fkey of one value takes the child away from the parent
 *  it hangs from now (treedb: a single-valued fkey does not add, it
 *  replaces). That is an unlink, so it asks what unlink-nodes asks: `update`
 *  of that parent. The response of the refusal, or NULL (kw untouched).
 ***************************************************************************/
PRIVATE json_t *refuse_replace_parent_without_authz(
    hgobj gobj,
    const char *parent_ref,         // the new parent, "topic^id^hook"
    const char *parent_topic_name,
    const char *hook_name,
    const char *child_topic_name,
    const char *child_id,
    json_t *kw,     // owned only when refused
    hgobj src
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *cols = tranger2_dict_topic_desc_cols(priv->tranger, parent_topic_name);
    json_t *hook = json_object_get(json_object_get(cols, hook_name), "hook");
    const char *fkey = json_string_value(json_object_get(hook, child_topic_name));
    json_t *child = treedb_get_node(    // NOT yours
        priv->tranger,
        priv->treedb_name,
        child_topic_name,
        child_id
    );
    const char *cur_ref = fkey? json_string_value(json_object_get(child, fkey)) : NULL;

    json_t *refused = NULL;
    if(!empty_string(cur_ref) && strcmp(cur_ref, parent_ref)!=0) {
        char topic_name[NAME_MAX];
        char id[NAME_MAX];
        ends_of_ref(cur_ref, TRUE, topic_name, sizeof(topic_name), id, sizeof(id));
        if(!user_may_in(gobj, "update", NULL, topic_name, id, kw, src)) {
            refused = msg_iev_build_response(
                gobj,
                -403,
                json_sprintf("No permission to 'update' in service '%s' the parent that '%s^%s' has: this link replaces it",
                    gobj_name(gobj), child_topic_name, child_id),
                0,
                0,
                kw  // owned
            );
        }
    }
    JSON_DECREF(cols)
    return refused;
}

/***************************************************************************
 *  The `options` of a command (NOT yours), or NULL. An option is a boolean
 *  (or a number, or its text): one that is a dict or a list is taken off,
 *  with ONE warning. Each node of the answer reads the options, and up to
 *  7.44.5 each read of such an option was an ERROR with a stack.
 ***************************************************************************/
PRIVATE json_t *options_of_a_command(hgobj gobj, json_t *kw)
{
    json_t *jn_options = kw_get_dict(gobj, kw, "options", 0, 0);
    if(!jn_options) {
        return NULL;
    }
    json_t *jn_wrong = NULL;
    const char *name; json_t *option; void *n;
    json_object_foreach_safe(jn_options, n, name, option) {
        if(json_is_object(option) || json_is_array(option)) {
            if(!jn_wrong) {
                jn_wrong = json_string(name);
            }
            json_object_del(jn_options, name);
        }
    }
    if(jn_wrong) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "An option of a command is a dict or a list: left out",
            "option",       "%.64s", json_string_value(jn_wrong),
            "treedb_name",  "%s", gobj_read_str_attr(gobj, "treedb_name"),
            NULL
        );
        JSON_DECREF(jn_wrong)
    }
    return jn_options;
}

/***************************************************************************
 *  The C_NODE that has the treedb `treedb_name` in its tranger, for
 *  `topics` and `treedb-info`: this one, or the service of that name when
 *  the treedb is of another tranger
 ***************************************************************************/
PRIVATE hgobj gobj_of_treedb(hgobj gobj, const char *treedb_name)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(json_object_get(json_object_get(priv->tranger, "treedbs"), treedb_name)) {
        return gobj;
    }
    hgobj gobj_other = gobj_find_service(treedb_name, FALSE);
    if(gobj_other && gobj_typeof_gclass(gobj_other, C_NODE) && gobj_is_running(gobj_other) &&
            strcmp(gobj_read_str_attr(gobj_other, "treedb_name"), treedb_name)==0) {
        return gobj_other;
    }
    return gobj;
}

/***************************************************************************
 *  Has the user of the kw `read` on the treedb that `topics` and
 *  `treedb-info` ask for? A treedb of the same tranger that is not this one
 *  has its own service: its permission is asked there. With no such service
 *  only the yuno's own code gets it.
 ***************************************************************************/
PRIVATE BOOL user_may_read_treedb(
    hgobj gobj,
    const char *treedb_name,    // empty: this one
    json_t *kw,                 // NOT owned
    hgobj src
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(empty_string(treedb_name) || strcmp(treedb_name, priv->treedb_name)==0 ||
            empty_string(kw_get_str(gobj, kw, "__username__", "", 0))) {
        return user_may_in(gobj, "read", treedb_name, NULL, NULL, kw, src);
    }

    hgobj gobj_other = gobj_find_service(treedb_name, FALSE);
    if(!gobj_other || !gobj_typeof_gclass(gobj_other, C_NODE) ||
            strcmp(gobj_read_str_attr(gobj_other, "treedb_name"), treedb_name)!=0) {
        return FALSE;
    }
    return user_may_in(gobj_other, "read", NULL, NULL, NULL, kw, src);
}

/***************************************************************************
 *  The refs "topic^id^hook" of the value of an fkey column, as the keys of
 *  `refs`: every form that treedb takes (a string, a list of strings or of
 *  {topic_name, id, hook_name}, a dict by ref). Quiet: what is not a ref is
 *  left to treedb, which refuses it.
 ***************************************************************************/
PRIVATE void collect_refs(
    json_t *refs,   // NOT owned
    json_t *value   // NOT owned
)
{
    if(json_is_string(value)) {
        json_object_set_new(refs, json_string_value(value), json_true());

    } else if(json_is_array(value)) {
        size_t idx; json_t *item;
        json_array_foreach(value, idx, item) {
            if(json_is_object(item)) {
                const char *topic_name = json_string_value(json_object_get(item, "topic_name"));
                const char *id = json_string_value(json_object_get(item, "id"));
                const char *hook_name = json_string_value(json_object_get(item, "hook_name"));
                if(topic_name && id && hook_name) {
                    json_t *jn_ref = json_sprintf("%s^%s^%s", topic_name, id, hook_name);
                    if(jn_ref) {
                        json_object_set_new(refs, json_string_value(jn_ref), json_true());
                        JSON_DECREF(jn_ref)
                    }
                }
            } else if(json_is_string(item)) {
                json_object_set_new(refs, json_string_value(item), json_true());
            }
        }

    } else if(json_is_object(value)) {
        const char *ref; json_t *item;
        json_object_foreach(value, ref, item) {
            json_object_set_new(refs, ref, json_true());
        }
    }
}

/***************************************************************************
 *  An update with `autolink` replaces the links of the node by the ones its
 *  record names, so it asks what link-nodes and unlink-nodes ask: `update`
 *  of every parent that it takes or leaves (the node itself is asked by the
 *  caller). The `file` columns are not asked: their parent is the content
 *  of the column, and a plain update moves them too.
 ***************************************************************************/
PRIVATE json_t *refuse_autolink_without_authz(
    hgobj gobj,
    const char *topic_name,
    json_t *record, // NOT owned
    json_t *kw,     // owned only when refused
    hgobj src
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(user_may_in(gobj, "update", NULL, NULL, NULL, kw, src)) {
        return NULL;    // of the whole treedb, no parent to look at
    }

    json_t *node = fetch_node(gobj, topic_name, record);    // NOT yours
    json_t *cols = tranger2_dict_topic_desc_cols(priv->tranger, topic_name);
    json_t *refused = NULL;

    const char *col_name; json_t *col;
    json_object_foreach(cols, col_name, col) {
        json_t *desc_flag = json_object_get(col, "flag");
        if(refused || !kw_has_word(gobj, desc_flag, "fkey", 0) || kw_has_word(gobj, desc_flag, "file", 0)) {
            continue;
        }
        json_t *had = json_object();
        json_t *wanted = json_object();
        collect_refs(had, json_object_get(node, col_name));
        collect_refs(wanted, json_object_get(record, col_name));

        json_t *moved = json_object();
        const char *ref; json_t *item;
        json_object_foreach(had, ref, item) {
            if(!json_object_get(wanted, ref)) {
                json_object_set(moved, ref, item);
            }
        }
        json_object_foreach(wanted, ref, item) {
            if(!json_object_get(had, ref)) {
                json_object_set(moved, ref, item);
            }
        }

        json_object_foreach(moved, ref, item) {
            char parent_topic_name[NAME_MAX];
            char parent_id[NAME_MAX];
            ends_of_ref(ref, TRUE,
                parent_topic_name, sizeof(parent_topic_name),
                parent_id, sizeof(parent_id)
            );
            if(empty_string(parent_topic_name)) {
                continue;   // not a ref, treedb refuses it
            }
            refused = refuse_without_authz(gobj, "update", parent_topic_name, parent_id, kw, src);
            if(refused) {
                break;
            }
        }
        JSON_DECREF(moved)
        JSON_DECREF(had)
        JSON_DECREF(wanted)
    }

    JSON_DECREF(cols)
    return refused;
}

/***************************************************************************
 *  `children` and `jtree` answer the nodes of OTHER topics, the ones their
 *  hook holds: each one asks its `read`, and its `update` with
 *  `show_hidden`. `deep`: the hook of the children too (jtree, and
 *  `recursive`).
 ***************************************************************************/
PRIVATE json_t *refuse_children_without_authz(
    hgobj gobj,
    const char *topic_name,
    const char *hook,
    BOOL deep,
    json_t *jn_options, // NOT owned
    json_t *kw,         // owned only when refused
    hgobj src
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    json_t *refused = NULL;
    json_t *asked = json_object();
    json_t *pending = json_array();
    json_array_append_new(pending, json_string(topic_name));

    for(size_t i=0; !refused && i<json_array_size(pending); i++) {
        if(i > 0 && !deep) {
            break;
        }
        json_t *cols = tranger2_dict_topic_desc_cols(
            priv->tranger, json_string_value(json_array_get(pending, i))
        );
        json_t *child_topics = json_object_get(json_object_get(cols, hook), "hook");
        const char *child_topic; json_t *jn_fkey;
        json_object_foreach(child_topics, child_topic, jn_fkey) {
            if(json_object_get(asked, child_topic)) {
                continue;
            }
            json_object_set_new(asked, child_topic, json_true());
            json_array_append_new(pending, json_string(child_topic));

            refused = refuse_without_authz(gobj, "read", child_topic, NULL, kw, src);
            if(!refused) {
                refused = refuse_show_hidden_without_authz(
                    gobj, jn_options, child_topic, NULL, kw, src
                );
            }
            if(refused) {
                break;
            }
        }
        JSON_DECREF(cols)
    }

    JSON_DECREF(pending)
    JSON_DECREF(asked)
    return refused;
}


            /***************************
             *      Commands
             ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_help(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    KW_INCREF(kw)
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
 *  Take the kw's ONE binary field out of the kw, BEFORE the command or
 *  the action can exit by any door.
 *
 *  A command kw holds a reference of its own: `expand_command()` copies
 *  the caller's keys with kw_update_missing(), which increfs the binary
 *  field, and the caller's kw keeps and releases its own. Extracted here,
 *  the kw names the buffer no more, and its reference is the one this
 *  returns, for whoever the bytes are handed to. An event kw is the same.
 *
 *  Return the buffer (YOURS, one reference) or NULL.
 ***************************************************************************/
PRIVATE gbuffer_t *take_files_gbuffer(hgobj gobj, json_t *kw)
{
    json_t *jn_gbuffer = kw_get_dict_value(gobj, kw, "gbuffer", 0, KW_EXTRACT);
    if(!jn_gbuffer) {
        return NULL;    // No binary field: the ordinary case, not an error
    }
    gbuffer_t *gbuf = (gbuffer_t *)(uintptr_t)json_integer_value(jn_gbuffer);
    JSON_DECREF(jn_gbuffer)
    if(!gbuf) {
        /*
         *  The key is there and names nothing: a peer wrote a `gbuffer` of
         *  its own, or the deserializer did not build one. Said here, or
         *  the only word about it is treedb refusing a manifest that
         *  "carries no bytes", which names the column and never the cause.
         */
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "'gbuffer' in the kw is not a binary field, ignored",
            NULL
        );
        return NULL;
    }
    return gbuf;
}

/***************************************************************************
 *  The bytes of the 'file' columns ride BESIDE the record: in the kw's one
 *  binary field (`gbuffer`, the manifest `__files__` inside the record says
 *  which slice is whose) or as `content64` inside the manifest. The
 *  record's write path (treedb_store_files) consumes them, so hand it the
 *  binary field and who uploads.
 *
 *  Return a record of its OWN (its top level copied, the values shared, a
 *  binary field increfed: kw_twin()),
 *  to be handed owned to gobj_create_node()/gobj_update_node(): `record`
 *  is the kw's own "record" -- held by the kw too -- and the binary field
 *  must not be put where another holder keeps it after the treedb took it
 *  (the treedb takes it from the record it is given, kw_of_its_own()).
 *  NULL (logged, the bytes dropped) when `record` is not an object.
 *
 *  `gbuf` is OWNED from here on, and released exactly once downstream: by
 *  treedb_store_files() when the write reaches it, and otherwise by the
 *  KW_DECREF(kw) that every exit of mt_create_node()/mt_update_node()
 *  ends in -- kw_decref drops the binary field it finds. Never add a
 *  second release beside those: that was the "BAD gbuf_decref()".
 ***************************************************************************/
PRIVATE json_t *hand_files_to_record(hgobj gobj, json_t *kw, json_t *record, gbuffer_t *gbuf)
{
    if(!json_is_object(record)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "record is not an object, the bytes are DROPPED",
            NULL
        );
        GBUFFER_DECREF(gbuf)
        return NULL;
    }
    json_t *own = kw_twin(gobj, record);    // a binary field the record carries is increfed
    if(!own) {
        GBUFFER_DECREF(gbuf)    // Error already logged, the bytes are DROPPED
        return NULL;
    }
    if(gbuf) {
        /*
         *  The kw's door wins over a binary field put in the record itself:
         *  the twin's reference to that one is dropped as it is replaced
         */
        gbuffer_t *in_record = (gbuffer_t *)(uintptr_t)json_integer_value(
            json_object_get(own, "gbuffer")
        );
        GBUFFER_DECREF(in_record)
        json_object_set_new(own, "gbuffer", json_integer((json_int_t)(uintptr_t)gbuf));
    }
    if(json_object_get(own, "__files__")) {
        json_object_set_new(own, "__username__",
            json_string(kw_get_str(gobj, kw, "__username__", "", 0))
        );
    }
    return own;
}

/***************************************************************************
 *  A directory already on this node becomes N assets in __assets__: one
 *  command, no bytes on the wire, and the answer carries path -> id so the
 *  loader can link what it imported. Confined to `import_root`.
 ***************************************************************************/
PRIVATE json_t *cmd_import_assets(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!treedb_is_master(gobj)) {
        return build_readonly_response(gobj, kw);
    }

    const char *permission = "create";
    if(!user_may_in(gobj, permission, NULL, "__assets__", NULL, kw, src)) {
        return msg_iev_build_response(
            gobj,
            -403,
            json_sprintf("No permission to '%s' in service '%s'", permission, gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }

    BOOL dry_run = kw_get_bool(gobj, kw, "dry_run", 0, KW_WILD_NUMBER);
    json_t *stats = treedb_import_files(
        priv->tranger,
        priv->treedb_name,
        gobj_read_str_attr(gobj, "import_root"),
        kw_get_str(gobj, kw, "source_dir", "", 0),
        dry_run,
        kw_get_str(gobj, kw, "__username__", "", 0)
    );
    if(!stats) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: cannot import the files of '%s' (see the log)",
                gobj_yuno_role_plus_name(), kw_get_str(gobj, kw, "source_dir", "", 0)
            ),
            0,
            0,
            kw  // owned
        );
    }

    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: %s %lld files, %lld skipped, %lld failed",
            gobj_yuno_role_plus_name(),
            dry_run? "would import": "imported",
            (long long)kw_get_int(gobj, stats, dry_run? "would_import": "imported", 0, 0),
            (long long)kw_get_int(gobj, stats, "skipped", 0, 0),
            (long long)kw_get_int(gobj, stats, "failed", 0, 0)
        ),
        0,
        stats,
        kw  // owned
    );
}

/***************************************************************************
 *  Never automatic: an asset with no link today can be the asset a
 *  half-finished load links tomorrow, and a snapshot may still remember
 *  a node that linked it. Somebody asks for this.
 ***************************************************************************/
PRIVATE json_t *cmd_gc_assets(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!treedb_is_master(gobj)) {
        return build_readonly_response(gobj, kw);
    }

    const char *permission = "delete";
    if(!user_may_in(gobj, permission, NULL, "__assets__", NULL, kw, src)) {
        return msg_iev_build_response(
            gobj,
            -403,
            json_sprintf("No permission to '%s' in service '%s'", permission, gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  The REPORT, which says everything the gc did: a refusal of the asset
     *  rows (a snap active, what the snapshots hold not readable whole, ...)
     *  still sweeps the blobs no row names, since no link nor snapshot can
     *  lead to them. It answered "gc refused, see the log" of a gc that had
     *  deleted files (see treedb_gc_files2() in tr_treedb.h).
     */
    BOOL dry_run = kw_get_bool(gobj, kw, "dry_run", 0, KW_WILD_NUMBER);
    json_t *report = treedb_gc_files2(priv->tranger, priv->treedb_name, dry_run);
    if(!report) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: gc failed, nothing was taken (see the log)", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    const char *refused = kw_get_str(gobj, report, "refused", 0, 0);
    const char *blobs_refused = kw_get_str(gobj, report, "blobs_refused", 0, 0);
    int assets = (int)json_array_size(kw_get_list(gobj, report, "assets", 0, 0));
    int blobs = (int)json_array_size(kw_get_list(gobj, report, "blobs", 0, 0));
    const char *verb = dry_run? "would delete": "deleted";

    json_t *comment;
    if(refused) {
        comment = json_sprintf("%s: %s; the asset rows are untouched, %s %d blob(s) no row names%s%s",
            gobj_yuno_role_plus_name(), refused, verb, blobs,
            blobs_refused? "; " : "", blobs_refused? blobs_refused : "");
    } else {
        comment = json_sprintf("%s: %s %d orphan asset(s) and %d blob(s) no row names%s%s",
            gobj_yuno_role_plus_name(), verb, assets, blobs,
            blobs_refused? "; " : "", blobs_refused? blobs_refused : "");
    }

    return msg_iev_build_response(
        gobj,
        refused? -1 : 0,
        comment,
        0,
        report,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_create_node(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    /*----------------------------------------*
     *  The kw's ONE binary field, before any exit
     *----------------------------------------*/
    gbuffer_t *gbuf_files = take_files_gbuffer(gobj, kw);

    /*----------------------------------------*
     *  A replica cannot be written
     *----------------------------------------*/
    if(!treedb_is_master(gobj)) {
        GBUFFER_DECREF(gbuf_files)
        return build_readonly_response(gobj, kw);
    }

    const char *topic_name = kw_get_str(gobj, kw, "topic_name", "", 0);
    const char *content64 = kw_get_str(gobj, kw, "content64", "", 0);
    json_t *_jn_options = options_of_a_command(gobj, kw);

    if(empty_string(topic_name)) {
        GBUFFER_DECREF(gbuf_files)
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What topic_name?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    /*----------------------------------------*
     *  Get content
     *  Priority: content64, record
     *----------------------------------------*/
    json_t *jn_content = 0;
    if(!empty_string(content64)) {
        /*
         *  Get content in base64 and decode
         */
        gbuffer_t *gbuf_content = gbuffer_base64_to_binary_from_peer(gobj, content64, strlen(content64));
        if(!gbuf_content) {
            // Invalid base64: gbuffer_base64_to_binary returns NULL; do NOT
            // pass it to gbuffer_cur_rd_pointer (would deref NULL -> crash).
            GBUFFER_DECREF(gbuf_files)
            return msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("%s: Invalid base64 in content64", gobj_yuno_role_plus_name()),
                0,
                0,
                kw  // owned
            );
        }
        /*
         *  The record of a peer, parsed as a peer's json: no "gbuffer" key
         *  (a binary field name) reaches hand_files_to_record()'s kw_twin()
         */
        jn_content = anystring2json_from_peer(
            gobj,
            gbuffer_cur_rd_pointer(gbuf_content),
            gbuffer_leftbytes(gbuf_content),
            src
        );
        GBUFFER_DECREF(gbuf_content);
        if(!jn_content) {
            // Error already logged, as a warning: the bytes are the peer's
            GBUFFER_DECREF(gbuf_files)
            return msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("%s: Can't decode json content64", gobj_yuno_role_plus_name()),
                0,
                0,
                kw  // owned
            );
        }
    }

    if(!jn_content) {
        jn_content = json_incref(kw_get_dict(gobj, kw, "record", 0, 0));  // paired with json_decref()
    } else {
        // To authz
        json_object_set(kw, "record", jn_content);
    }

    if(!jn_content) {
        GBUFFER_DECREF(gbuf_files)
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What record?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    /*----------------------------------------*
     *  Check AUTHZS
     *----------------------------------------*/
    const char *permission = "create";
    if(!user_may_in(gobj, permission, NULL, topic_name, id_of_record(jn_content), kw, src)) {
        json_decref(jn_content);
        GBUFFER_DECREF(gbuf_files)
        return msg_iev_build_response(
            gobj,
            -403,
            json_sprintf("No permission to '%s' in service '%s'", permission, gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }
    json_t *refused_hidden = refuse_show_hidden_without_authz(
        gobj, _jn_options, topic_name, id_of_record(jn_content), kw, src
    );
    if(refused_hidden) {
        json_decref(jn_content);
        GBUFFER_DECREF(gbuf_files)
        return refused_hidden;
    }

    /*
     *  The topic AFTER the permission: a peer without it was told which
     *  topics exist, and could raise warnings at will.
     */
    if(refuse_peer_topic_name(gobj, topic_name)) {
        json_decref(jn_content);
        GBUFFER_DECREF(gbuf_files)
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Topic not found: '%.*s'",
                gobj_yuno_role_plus_name(), utf8_prefix_len(topic_name, 64), topic_name),
            0,
            0,
            kw  // owned
        );
    }

    if(refuse_peer_write_of_snaps(gobj, "create-node", topic_name)) {
        json_decref(jn_content);
        GBUFFER_DECREF(gbuf_files)
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Topic '%s' is written by the snap commands only "
                "(shoot-snap, activate-snap, deactivate-snap, remove-snap)",
                gobj_yuno_role_plus_name(), topic_name),
            0,
            0,
            kw  // owned
        );
    }

    const char *wrong_record = refuse_peer_record(gobj, topic_name, jn_content);
    if(wrong_record) {
        json_decref(jn_content);
        GBUFFER_DECREF(gbuf_files)
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Wrong record: %s",
                gobj_yuno_role_plus_name(), wrong_record),
            0,
            0,
            kw  // owned
        );
    }

    json_t *record = hand_files_to_record(gobj, kw, jn_content, gbuf_files);
    json_decref(jn_content);
    if(!record) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What record?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    BOOL peer_data_ = treedb_set_peer_data(TRUE);   // the record is a peer's
    json_t *node = gobj_create_node(
        gobj,
        topic_name,
        record, // owned
        json_incref(_jn_options),
        src
    );
    treedb_set_peer_data(peer_data_);

    /*
     *  The cause of a refusal is in the log, where the treedb wrote it: the
     *  comment used to be gobj_log_last_message(), the process-global buffer
     *  of the last ERROR of anybody.
     */
    return msg_iev_build_response(gobj,
        node?0:-1,
        node?
            json_sprintf("%s: Node created, '%s' of topic '%s'",
                gobj_yuno_role_plus_name(), kw_get_str(gobj, node, "id", "", 0), topic_name):
            json_sprintf("%s: cannot create the node of topic '%s' (see the log)",
                gobj_yuno_role_plus_name(), topic_name),
        gobj_topic_desc(gobj, topic_name),
        node,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_update_node(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    /*----------------------------------------*
     *  The kw's ONE binary field, before any exit
     *----------------------------------------*/
    gbuffer_t *gbuf_files = take_files_gbuffer(gobj, kw);

    /*----------------------------------------*
     *  A replica cannot be written
     *----------------------------------------*/
    if(!treedb_is_master(gobj)) {
        GBUFFER_DECREF(gbuf_files)
        return build_readonly_response(gobj, kw);
    }

    const char *topic_name = kw_get_str(gobj, kw, "topic_name", "", 0);
    const char *content64 = kw_get_str(gobj, kw, "content64", "", 0);
    json_t *_jn_options = options_of_a_command(gobj, kw);

    if(empty_string(topic_name)) {
        GBUFFER_DECREF(gbuf_files)
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What topic_name?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    /*----------------------------------------*
     *  Get content
     *  Priority: content64, record
     *----------------------------------------*/
    json_t *jn_content = 0;
    if(!empty_string(content64)) {
        /*
         *  Get content in base64 and decode
         */
        gbuffer_t *gbuf_content = gbuffer_base64_to_binary_from_peer(gobj, content64, strlen(content64));
        if(!gbuf_content) {
            // Invalid base64 -> NULL; avoid the NULL deref in gbuffer_cur_rd_pointer.
            GBUFFER_DECREF(gbuf_files)
            return msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("%s: Invalid base64 in content64", gobj_yuno_role_plus_name()),
                0,
                0,
                kw  // owned
            );
        }
        /*
         *  The record of a peer, parsed as a peer's json: no "gbuffer" key
         *  (a binary field name) reaches hand_files_to_record()'s kw_twin()
         */
        jn_content = anystring2json_from_peer(
            gobj,
            gbuffer_cur_rd_pointer(gbuf_content),
            gbuffer_leftbytes(gbuf_content),
            src
        );
        GBUFFER_DECREF(gbuf_content)
        if(!jn_content) {
            // Error already logged, as a warning: the bytes are the peer's
            GBUFFER_DECREF(gbuf_files)
            return msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("%s: Can't decode json content64", gobj_yuno_role_plus_name()),
                0,
                0,
                kw  // owned
            );
        }
    }

    if(!jn_content) {
        jn_content = json_incref(kw_get_dict(gobj, kw, "record", 0, 0));
    } else {
        // To authz
        json_object_set(kw, "record", jn_content);
    }

    if(!jn_content) {
        GBUFFER_DECREF(gbuf_files)
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What record?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    /*----------------------------------------*
     *  Check AUTHZS
     *----------------------------------------*/
    const char *permission = "update";
    if(!user_may_in(gobj, permission, NULL, topic_name, id_of_record(jn_content), kw, src)) {
        json_decref(jn_content);
        GBUFFER_DECREF(gbuf_files)
        return msg_iev_build_response(
            gobj,
            -403,
            json_sprintf("No permission to '%s' in service '%s'", permission, gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  The topic AFTER the permission: a peer without it was told which
     *  topics exist, and could raise warnings at will.
     */
    if(refuse_peer_topic_name(gobj, topic_name)) {
        json_decref(jn_content);
        GBUFFER_DECREF(gbuf_files)
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Topic not found: '%.*s'",
                gobj_yuno_role_plus_name(), utf8_prefix_len(topic_name, 64), topic_name),
            0,
            0,
            kw  // owned
        );
    }

    if(refuse_peer_write_of_snaps(gobj, "update-node", topic_name)) {
        json_decref(jn_content);
        GBUFFER_DECREF(gbuf_files)
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Topic '%s' is written by the snap commands only "
                "(shoot-snap, activate-snap, deactivate-snap, remove-snap)",
                gobj_yuno_role_plus_name(), topic_name),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  With `create` an update is an UPSERT (the SPAs create this way), so a
     *  node that does not exist yet also asks for `create`: it used to be
     *  created under `update` alone. A node that exists does not.
     *  `create_only` creates too (mt_update_node turns it into `create`).
     *  The same lookup the update makes, and a silent one.
     */
    BOOL create = _jn_options && (
        kw_get_bool(gobj, _jn_options, "create", 0, KW_WILD_NUMBER) ||
        kw_get_bool(gobj, _jn_options, "create_only", 0, KW_WILD_NUMBER)
    );
    const char *wrong_record = refuse_peer_record(gobj, topic_name, jn_content);
    if(wrong_record) {
        json_decref(jn_content);
        GBUFFER_DECREF(gbuf_files)
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Wrong record: %s",
                gobj_yuno_role_plus_name(), wrong_record),
            0,
            0,
            kw  // owned
        );
    }
    BOOL is_new = !fetch_node(gobj, topic_name, jn_content);

    /*
     *  A node that does not exist, and no `create`: the peer's data, a
     *  warning and a refusal. mt_update_node logs an ERROR with a stack for
     *  it: for a C caller it is a broken contract.
     */
    if(is_new && !create) {
        PRIVATE_DATA *priv = gobj_priv_data(gobj);
        const char *id = kw_get_str(gobj, jn_content, "id", "", 0);
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "node not found, update refused (no 'create' option)",
            "treedb_name",  "%s", priv->treedb_name,
            "topic_name",   "%s", topic_name,
            "id",           "%.64s", id,
            NULL
        );
        GBUFFER_DECREF(gbuf_files)
        json_t *resp = msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Node not found: '%.*s' of topic '%s'",
                gobj_yuno_role_plus_name(), utf8_prefix_len(id, 64), id, topic_name),
            0,
            0,
            kw  // owned
        );
        json_decref(jn_content);    // after the comment: `id` is its string
        return resp;
    }

    /*
     *  `create_only` on a node that exists: the peer's mistake too, the
     *  ERROR "Node already exists" of mt_update_node is for a C caller.
     */
    if(!is_new && _jn_options &&
            kw_get_bool(gobj, _jn_options, "create_only", 0, KW_WILD_NUMBER)) {
        PRIVATE_DATA *priv = gobj_priv_data(gobj);
        const char *id = kw_get_str(gobj, jn_content, "id", "", 0);
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "node already exists, create_only refused",
            "treedb_name",  "%s", priv->treedb_name,
            "topic_name",   "%s", topic_name,
            "id",           "%.64s", id,
            NULL
        );
        GBUFFER_DECREF(gbuf_files)
        json_t *resp = msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Node already exists: '%.*s' of topic '%s'",
                gobj_yuno_role_plus_name(), utf8_prefix_len(id, 64), id, topic_name),
            0,
            0,
            kw  // owned
        );
        json_decref(jn_content);    // after the comment: `id` is its string
        return resp;
    }

    json_t *refused = NULL;
    if(is_new) {
        refused = refuse_without_authz(gobj, "create", topic_name, id_of_record(jn_content), kw, src);
    }
    if(!refused && _jn_options && kw_get_bool(gobj, _jn_options, "autolink", 0, KW_WILD_NUMBER)) {
        refused = refuse_autolink_without_authz(gobj, topic_name, jn_content, kw, src);
    }
    if(refused) {
        json_decref(jn_content);
        GBUFFER_DECREF(gbuf_files)
        return refused;
    }

    json_t *own_record = hand_files_to_record(gobj, kw, jn_content, gbuf_files);
    json_decref(jn_content);
    if(!own_record) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What record?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  A treedb event this update fires can bring ANOTHER update-node into
     *  this service before this one answers, and its mt_update_node
     *  clears the flag this one reads below. Kept apart across the call.
     */
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    BOOL links_refused_outer = priv->links_refused;
    priv->links_refused = FALSE;
    BOOL peer_data_ = treedb_set_peer_data(TRUE);   // the record is a peer's
    json_t *node = gobj_update_node(
        gobj,
        topic_name,
        own_record, // owned
        json_incref(_jn_options),
        src
    );
    treedb_set_peer_data(peer_data_);
    BOOL links_refused = priv->links_refused;
    priv->links_refused = links_refused_outer;

    /*
     *  The record was saved, but a link it names could not be made and its
     *  links are the ones it had: that is not a plain success. It was
     *  answered "Node update!" (up to 7.24.1), and a form
     *  closed on a parent the operator had not got.
     */
    if(node && links_refused) {
        return msg_iev_build_response(gobj,
            -1,
            json_sprintf(
                "%s: node '%s' saved, but some of its links were NOT changed: a link it names cannot be made, and that column was left as it was (see the log)",
                gobj_yuno_role_plus_name(), kw_get_str(gobj, node, "id", "", 0)
            ),
            gobj_topic_desc(gobj, topic_name),
            node,
            kw  // owned
        );
    }

    if(!node) {
        return msg_iev_build_response(gobj,
            -1,
            json_sprintf("%s: cannot update the node of topic '%s' (see the log)",
                gobj_yuno_role_plus_name(), topic_name),
            0,
            0,
            kw  // owned
        );
    }
    return msg_iev_build_response(gobj,
        0,
        json_sprintf("%s: Node update! '%s' of topic '%s'",
            gobj_yuno_role_plus_name(), kw_get_str(gobj, node, "id", "", 0), topic_name),
        gobj_topic_desc(gobj, topic_name),
        node,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_delete_node(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    /*----------------------------------------*
     *  A replica cannot be written
     *----------------------------------------*/
    if(!treedb_is_master(gobj)) {
        return build_readonly_response(gobj, kw);
    }

    const char *topic_name = kw_get_str(gobj, kw, "topic_name", "", 0);
    json_t *_jn_options = options_of_a_command(gobj, kw);
    json_t *_jn_record = kw_get_dict_value(gobj, kw, "record", 0, 0);

    if(empty_string(topic_name)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What topic_name?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    if(!kw_has_key(_jn_record, "id")) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: field 'id' is required to delete nodes", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    /*----------------------------------------*
     *  Check AUTHZS
     *----------------------------------------*/
    const char *permission = "delete";
    if(!user_may_in(gobj, permission, NULL, topic_name, id_of_record(_jn_record), kw, src)) {
        return msg_iev_build_response(
            gobj,
            -403,
            json_sprintf("No permission to '%s' in service '%s'", permission, gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  The topic AFTER the permission: a peer without it was told which
     *  topics exist, and could raise warnings at will.
     */
    if(refuse_peer_topic_name(gobj, topic_name)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Topic not found: '%.*s'",
                gobj_yuno_role_plus_name(), utf8_prefix_len(topic_name, 64), topic_name),
            0,
            0,
            kw  // owned
        );
    }

    const char *wrong_record = refuse_peer_record(gobj, topic_name, _jn_record);
    if(wrong_record) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Wrong record: %s",
                gobj_yuno_role_plus_name(), wrong_record),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  The row of a snap: delete-node on it is remove-snap by the id of the
     *  snap (remove-snap takes its name), so it asks what remove-snap asks
     *  and refuses what it refuses. With `delete` alone it erased the
     *  rollback points shoot-snap made, the active one too (up to 7.33.0).
     */
    if(strcmp(topic_name, "__snaps__")==0) {
        json_t *refused = refuse_without_authz(gobj, "create", NULL, NULL, kw, src);
        if(refused) {
            return refused;
        }
        PRIVATE_DATA *priv = gobj_priv_data(gobj);
        const char *snap_id = json_string_value(json_object_get(_jn_record, "id"));
        json_t *snap = empty_string(snap_id)? NULL : treedb_get_node(
            priv->tranger, priv->treedb_name, "__snaps__", snap_id
        );
        json_int_t snap_tag = snap? kw_get_int(gobj, snap, "id", 0, KW_WILD_NUMBER) : 0;
        if(snap && (kw_get_bool(gobj, snap, "active", 0, 0) ||
                (snap_tag > 0 && current_snap_tag(priv->tranger, priv->treedb_name) == snap_tag))) {
            return msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("%s: cannot delete snap '%s': it is active, deactivate it first",
                    gobj_yuno_role_plus_name(), kw_get_str(gobj, snap, "name", "", 0)),
                0,
                0,
                kw  // owned
            );
        }
    }

    /*
     *  `ignore_snaps` erases records a snapshot froze: the rollback points
     *  shoot-snap made. Taking them away asks what making them asks.
     */
    if(_jn_options && kw_get_bool(gobj, _jn_options, "ignore_snaps", 0, KW_WILD_NUMBER)) {
        json_t *refused = refuse_without_authz(gobj, "create", NULL, NULL, kw, src);
        if(refused) {
            return refused;
        }
    }

    /*
     *  Get a iter of matched resources.
     */
    json_t *node = gobj_get_node(
        gobj,
        topic_name,
        json_incref(_jn_record),
        0,
        src
    );
    if(!node) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Node not found", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    JSON_INCREF(node);
    BOOL peer_data_ = treedb_set_peer_data(TRUE);   // the record is a peer's
    int deleted = gobj_delete_node(
        gobj,
        topic_name,
        node,
        json_incref(_jn_options),
        src
    );
    treedb_set_peer_data(peer_data_);
    if(deleted < 0) {
        JSON_DECREF(node);
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: cannot delete the node of topic '%s' (see the log)",
                gobj_yuno_role_plus_name(), topic_name),
            0,
            0,
            kw  // owned
        );
    }

    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: Node deleted, '%s' of topic '%s'",
            gobj_yuno_role_plus_name(), kw_get_str(gobj, node, "id", "", 0), topic_name),
        gobj_topic_desc(gobj, topic_name),
        node,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_link_nodes(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    /*----------------------------------------*
     *  A replica cannot be written
     *----------------------------------------*/
    if(!treedb_is_master(gobj)) {
        return build_readonly_response(gobj, kw);
    }

    const char *parent_ref = kw_get_str(gobj, kw, "parent_ref", "", 0);
    const char *child_ref = kw_get_str(gobj, kw, "child_ref", "", 0);
    json_t *refused = refuse_link_without_authz(gobj, parent_ref, child_ref, kw, src);
    if(refused) {
        return refused;
    }

    json_t *_jn_options = options_of_a_command(gobj, kw);

    if(empty_string(parent_ref)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What parent ref?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    if(empty_string(child_ref)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What child ref?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    if(refuse_peer_parent_ref(gobj, parent_ref)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Wrong parent ref (see the log)", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    char parent_topic_name[NAME_MAX];
    char parent_id[NAME_MAX];
    char hook_name[NAME_MAX];
    if(!decode_parent_ref(
        parent_ref,
        parent_topic_name, sizeof(parent_topic_name),
        parent_id, sizeof(parent_id),
        hook_name, sizeof(hook_name)
    )) {
        /*
         *  It's not a fkey.
         *  It's not an error, it happens when it's a hook and fkey field.
         */
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Wrong parent ref", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    char child_topic_name[NAME_MAX];
    char child_id[RECORD_KEY_VALUE_MAX];

    if(!split_child_ref(
        gobj,
        child_ref,
        child_topic_name, sizeof(child_topic_name),
        child_id, sizeof(child_id)
    )) {
        // Error already logged
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Wrong child ref", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    if(refuse_peer_topic_name(gobj, parent_topic_name) ||
            refuse_peer_topic_name(gobj, child_topic_name)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Topic not found", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    if(refuse_peer_col_without_flag(gobj, parent_topic_name, "hook", hook_name, "hook")) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Hook not found: '%.*s'",
                gobj_yuno_role_plus_name(), utf8_prefix_len(hook_name, 64), hook_name),
            0,
            0,
            kw  // owned
        );
    }
    if(refuse_peer_hook_without_child_topic(gobj, parent_topic_name, hook_name, child_topic_name)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Hook '%.*s' does not link topic '%s'",
                gobj_yuno_role_plus_name(), utf8_prefix_len(hook_name, 64), hook_name,
                child_topic_name),
            0,
            0,
            kw  // owned
        );
    }

    json_t *parent_node = gobj_get_node(
        gobj,
        parent_topic_name,
        json_pack("{s:s}", "id", parent_id),
        0,
        src
    );
    if(!parent_node) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Parent not found", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    json_t *child_node = gobj_get_node(
        gobj,
        child_topic_name,
        json_pack("{s:s}", "id", child_id),
        0,
        src
    );
    if(!child_node) {
        JSON_DECREF(parent_node)    // gobj_get_node() handed it over
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Child not found: '%s^%s'",
                gobj_yuno_role_plus_name(), child_topic_name, child_id
            ),
            0,
            0,
            kw  // owned
        );
    }

    refused = refuse_replace_parent_without_authz(
        gobj, parent_ref, parent_topic_name, hook_name, child_topic_name, child_id, kw, src
    );
    if(refused) {
        JSON_DECREF(parent_node)
        JSON_DECREF(child_node)
        return refused;
    }

    BOOL peer_data_ = treedb_set_peer_data(TRUE);   // the refs are a peer's
    int result = gobj_link_nodes(
        gobj,
        hook_name,
        parent_topic_name,
        parent_node,
        child_topic_name,
        child_node,
        src
    );
    treedb_set_peer_data(peer_data_);

    child_node = gobj_get_node(
        gobj,
        child_topic_name,
        json_pack("{s:s}", "id", child_id),
        json_incref(_jn_options),
        src
    );

    return msg_iev_build_response(gobj,
        result,
        result<0?
            json_sprintf("%s: cannot link '%s^%s' to '%s^%s^%s' (see the log)",
                gobj_yuno_role_plus_name(), child_topic_name, child_id,
                parent_topic_name, parent_id, hook_name):
            json_sprintf("%s: Nodes linked, '%s^%s' to '%s^%s^%s'",
                gobj_yuno_role_plus_name(), child_topic_name, child_id,
                parent_topic_name, parent_id, hook_name),
        gobj_topic_desc(gobj, child_topic_name),
        child_node,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_unlink_nodes(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    /*----------------------------------------*
     *  A replica cannot be written
     *----------------------------------------*/
    if(!treedb_is_master(gobj)) {
        return build_readonly_response(gobj, kw);
    }

    const char *parent_ref = kw_get_str(gobj, kw, "parent_ref", "", 0);
    const char *child_ref = kw_get_str(gobj, kw, "child_ref", "", 0);
    json_t *refused = refuse_link_without_authz(gobj, parent_ref, child_ref, kw, src);
    if(refused) {
        return refused;
    }

    json_t *_jn_options = options_of_a_command(gobj, kw);

    if(empty_string(parent_ref)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What parent ref?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    if(empty_string(child_ref)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What child ref?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    if(refuse_peer_parent_ref(gobj, parent_ref)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Wrong parent ref (see the log)", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    char parent_topic_name[NAME_MAX];
    char parent_id[NAME_MAX];
    char hook_name[NAME_MAX];
    if(!decode_parent_ref(
        parent_ref,
        parent_topic_name, sizeof(parent_topic_name),
        parent_id, sizeof(parent_id),
        hook_name, sizeof(hook_name)
    )) {
        /*
         *  It's not a fkey.
         *  It's not an error, it happens when it's a hook and fkey field.
         */
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Wrong parent ref", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    char child_topic_name[NAME_MAX];
    char child_id[RECORD_KEY_VALUE_MAX];

    if(!split_child_ref(
        gobj,
        child_ref,
        child_topic_name, sizeof(child_topic_name),
        child_id, sizeof(child_id)
    )) {
        // Error already logged
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Wrong child ref", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    if(refuse_peer_topic_name(gobj, parent_topic_name) ||
            refuse_peer_topic_name(gobj, child_topic_name)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Topic not found", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    if(refuse_peer_col_without_flag(gobj, parent_topic_name, "hook", hook_name, "hook")) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Hook not found: '%.*s'",
                gobj_yuno_role_plus_name(), utf8_prefix_len(hook_name, 64), hook_name),
            0,
            0,
            kw  // owned
        );
    }
    if(refuse_peer_hook_without_child_topic(gobj, parent_topic_name, hook_name, child_topic_name)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Hook '%.*s' does not link topic '%s'",
                gobj_yuno_role_plus_name(), utf8_prefix_len(hook_name, 64), hook_name,
                child_topic_name),
            0,
            0,
            kw  // owned
        );
    }

    json_t *parent_node = gobj_get_node(
        gobj,
        parent_topic_name,
        json_pack("{s:s}", "id", parent_id),
        0,
        src
    );
    if(!parent_node) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Parent not found", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    json_t *child_node = gobj_get_node(
        gobj,
        child_topic_name,
        json_pack("{s:s}", "id", child_id),
        0,
        src
    );
    if(!child_node) {
        JSON_DECREF(parent_node)    // gobj_get_node() handed it over
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Child not found: '%s^%s'",
                gobj_yuno_role_plus_name(), child_topic_name, child_id
            ),
            0,
            0,
            kw  // owned
        );
    }

    BOOL peer_data_ = treedb_set_peer_data(TRUE);   // the refs are a peer's
    int result = gobj_unlink_nodes(
        gobj,
        hook_name,
        parent_topic_name,
        parent_node,
        child_topic_name,
        child_node,
        src
    );
    treedb_set_peer_data(peer_data_);

    child_node = gobj_get_node(
        gobj,
        child_topic_name,
        json_pack("{s:s}", "id", child_id),
        json_incref(_jn_options),
        src
    );

    return msg_iev_build_response(gobj,
        result,
        result<0?
            json_sprintf("%s: cannot unlink '%s^%s' from '%s^%s^%s' (see the log)",
                gobj_yuno_role_plus_name(), child_topic_name, child_id,
                parent_topic_name, parent_id, hook_name):
            json_sprintf("%s: Nodes unlinked, '%s^%s' from '%s^%s^%s'",
                gobj_yuno_role_plus_name(), child_topic_name, child_id,
                parent_topic_name, parent_id, hook_name),
        gobj_topic_desc(gobj, child_topic_name),
        child_node,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_treedbs(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    json_t *refused = refuse_without_authz(gobj, "read", NULL, NULL, kw, src);
    if(refused) {
        return refused;
    }

    kw_incref(kw);
    json_t *treedbs = gobj_treedbs(gobj, kw, src);

    return msg_iev_build_response(gobj,
        treedbs?0:-1,
        0,
        0,
        treedbs,
        kw  // owned
    );
}

/***************************************************************************
 *  What a client needs to know about this treedb before offering to EDIT it:
 *  its name, whether this yuno is the MASTER of the tranger it sits on, and
 *  how many topics it holds.
 *
 *  `master` is the answer to "can I write here?", and it was not reachable
 *  from the control plane: it is an SDF_RD attr of the tranger, absent from
 *  `services`, from `treedbs` and from the stats, and the only place it
 *  surfaced was the whole `print-tranger` dump -- megabytes to read one
 *  boolean. It is also per TREEDB, not per yuno: the same yuno can be master
 *  of its `treedb_system_schema` and a replica of a data treedb.
 ***************************************************************************/
PRIVATE json_t *cmd_treedb_info(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *treedb_name = kw_get_str(gobj, kw, "treedb_name", "", 0);
    if(!user_may_read_treedb(gobj, treedb_name, kw, src)) {
        return msg_iev_build_response(
            gobj,
            -403,
            json_sprintf("No permission to '%s' in service '%s'", "read", gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }

    if(empty_string(treedb_name)) {
        treedb_name = priv->treedb_name;
    }

    /*
     *  The topics BY NAME, and the schema version the treedb was built with.
     *  The version lives in the treedb's own root inside the tranger
     *  (`treedbs.<name>.__schema_version__`, written by treedb_open_db), and
     *  it is what tells a client whether the schema it is looking at is the
     *  one it knows: a change of cols must bump it, or the persisted
     *  topic_cols masks the new in-memory schema.
     */
    hgobj gobj_db = gobj_of_treedb(gobj, treedb_name);
    PRIVATE_DATA *priv_db = gobj_priv_data(gobj_db);
    if(!json_object_get(json_object_get(priv_db->tranger, "treedbs"), treedb_name)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Treedb '%s' not open", gobj_yuno_role_plus_name(), treedb_name),
            0,
            0,
            kw  // owned
        );
    }
    json_t *topics = gobj_treedb_topics(gobj_db, treedb_name, 0, src);
    json_t *treedb = kw_get_subdict_value(gobj, priv_db->tranger, "treedbs", treedb_name, 0, 0);
    json_int_t schema_version = kw_get_int(gobj, treedb, "__schema_version__", 0, 0);

    json_t *jn_data = json_pack("{s:s, s:b, s:I, s:o}",
        "treedb_name", treedb_name,
        "master", treedb_is_master(gobj_db),
        "schema_version", schema_version,
        "topics", topics?topics:json_array()   // owned
    );

    if(!jn_data) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_JSON,
            "msg",          "%s", "json_pack() FAILED",
            NULL
        );
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: cannot build the treedb info",
                gobj_yuno_role_plus_name()
            ),
            0,
            0,
            kw  // owned
        );
    }

    return msg_iev_build_response(gobj,
        0,
        0,
        0,
        jn_data,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_topics(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *treedb_name = kw_get_str(gobj, kw, "treedb_name", "", 0);
    if(!user_may_read_treedb(gobj, treedb_name, kw, src)) {
        return msg_iev_build_response(
            gobj,
            -403,
            json_sprintf("No permission to '%s' in service '%s'", "read", gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }

    json_t *_jn_options = options_of_a_command(gobj, kw);

    if(empty_string(treedb_name)) {
        treedb_name = priv->treedb_name;
    }
    json_t *topics = gobj_treedb_topics(
        gobj_of_treedb(gobj, treedb_name), treedb_name, json_incref(_jn_options), src
    );

    return msg_iev_build_response(gobj,
        topics?0:-1,
        topics?0:json_sprintf("%s: cannot list the topics of treedb '%s' (see the log)",
            gobj_yuno_role_plus_name(), treedb_name),
        0,
        topics,
        kw  // owned
    );
}

/***************************************************************************
 *  Return a hierarchical tree of the self-link topic
 *  If "webix" option is TRUE return webix style (dict-list),
 *      else list of dict's
 *  __path__ field in all records (id`id`... style)
 *  If root node is not specified then the first with no parent is used
 ***************************************************************************/
PRIVATE json_t *cmd_jtree(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *topic_name = kw_get_str(gobj, kw, "topic_name", "", 0);
    const char *node_id = kw_get_str(gobj, kw, "node_id", "", 0);
    json_t *refused = refuse_without_authz(gobj, "read", topic_name, node_id, kw, src);
    if(refused) {
        return refused;
    }

    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *hook = kw_get_str(gobj, kw, "hook", "", 0);
    const char *rename_hook = kw_get_str(gobj, kw, "rename_hook", "", 0);
    json_t *_jn_filter = kw_get_dict(gobj, kw, "filter", 0, 0);
    json_t *_jn_options = options_of_a_command(gobj, kw);

    if(empty_string(topic_name)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What topic_name?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    if(refuse_peer_topic_name(gobj, topic_name)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Topic not found: '%.*s'",
                gobj_yuno_role_plus_name(), utf8_prefix_len(topic_name, 64), topic_name),
            0,
            0,
            kw  // owned
        );
    }
    if(empty_string(hook)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What hook?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    refused = refuse_show_hidden_without_authz(gobj, _jn_options, topic_name, node_id, kw, src);
    if(refused) {
        return refused;
    }
    refused = refuse_children_without_authz(gobj, topic_name, hook, TRUE, _jn_options, kw, src);
    if(refused) {
        return refused;
    }
    refused = refuse_peer_filter_on_hidden_col(gobj, NULL, _jn_filter, kw);
    if(refused) {
        return refused;
    }
    if(empty_string(node_id)) {
        do {
            // Search the first "fkey" field
            json_t *links = gobj_topic_links(
                gobj,
                priv->treedb_name,
                topic_name,
                0,
                src
            );
            if(json_array_size(links)==0) {
                json_decref(links);
                break;
            }

            const char *link = json_string_value(json_array_get(links, 0));
            // Search the first "root" node (without parents);
            json_t *nodes = gobj_list_nodes(
                gobj,
                topic_name,
                0, // filter
                0, // options
                src
            );
            int idx; json_t *node;
            json_array_foreach(nodes, idx, node) {
                json_t *jn_hook = kw_get_list(gobj, node, link, 0, KW_REQUIRED);
                if(json_array_size(jn_hook)==0) {
                    node_id = kw_get_str(gobj, node, "id", "", KW_REQUIRED);
                    break;
                }
            }
            json_decref(nodes);
            json_decref(links);
        } while(0);

        if(empty_string(node_id)) {
            return msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("%s: What node_id?", gobj_yuno_role_plus_name()),
                0,
                0,
                kw  // owned
            );
        }
    }

    json_t *jtree = gobj_topic_jtree(
        gobj,
        topic_name,
        hook,                       // hook to build the hierarchical tree
        rename_hook,                // change the hook name in the tree response
        json_pack("{s:s}", "id", node_id),
        json_incref(_jn_filter),    // filter to match records
        json_incref(_jn_options),   // "webix", fkey,hook options
        src
    );

    return msg_iev_build_response(gobj,
        jtree?0:-1,
        jtree?0:json_sprintf("%s: cannot build the tree of '%.*s^%.*s' by hook '%.*s' (see the log)",
            gobj_yuno_role_plus_name(),
            utf8_prefix_len(topic_name, 64), topic_name,
            utf8_prefix_len(node_id, 64), node_id,
            utf8_prefix_len(hook, 64), hook),
        0,
        jtree,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_desc(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *topic_name = kw_get_str(gobj, kw, "topic_name", "", 0);
    json_t *refused = refuse_without_authz(gobj, "read", topic_name, NULL, kw, src);
    if(refused) {
        return refused;
    }

    if(strcmp(cmd, "desc")==0) {
        if(empty_string(topic_name)) {
            return msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("%s: What topic_name?", gobj_yuno_role_plus_name()),
                0,
                0,
                kw  // owned
            );
        }
        if(refuse_peer_topic_name(gobj, topic_name)) {
            return msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("%s: Topic not found: '%.*s'",
                    gobj_yuno_role_plus_name(), utf8_prefix_len(topic_name, 64), topic_name),
                0,
                0,
                kw  // owned
            );
        }
    }

    if(strcmp(cmd, "desc")!=0 && !empty_string(topic_name) && refuse_peer_topic_name(gobj, topic_name)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Topic not found: '%.*s'",
                gobj_yuno_role_plus_name(), utf8_prefix_len(topic_name, 64), topic_name),
            0,
            0,
            kw  // owned
        );
    }

    json_t *desc = gobj_topic_desc(gobj, topic_name); // Empty topic_name -> return all

    return msg_iev_build_response(gobj,
        desc?0:-1,
        desc?0:json_sprintf("%s: no desc of topic '%s' (see the log)",
            gobj_yuno_role_plus_name(), topic_name),
        0,
        desc,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t* cmd_system_schema(hgobj gobj, const char* cmd, json_t* kw, hgobj src)
{
    json_t *refused = refuse_without_authz(gobj, "read", NULL, NULL, kw, src);
    if(refused) {
        return refused;
    }

    json_t *jn_schema = treedb_create_system_schema();

    /*
     *  Inform
     */
    return msg_iev_build_response(gobj,
        jn_schema?0:-1,
        jn_schema?0:json_sprintf(
            "%s: cannot parse the treedb meta-schema",
            gobj_yuno_role_plus_name()
        ),
        0,
        jn_schema,
        kw  // owned
    );
}

/***************************************************************************
 *  The schema AS IT IS STORED: the `<treedb>.treedb_schema.json` that sits
 *  beside the topics, read from disk and answered whole.
 *
 *  It is not what `descs` answers. `descs` is the schema the treedb is
 *  USING -- one desc per topic, cols as a LIST, the hooks resolved -- and
 *  the file keys its cols by name, carries the `schema_version` and each
 *  `topic_version`, and is the document somebody editing a schema literal
 *  compares against. Nor is it `priv->treedb_schema`, which is the literal
 *  this yuno was COMPILED with: when the store holds a newer version, that
 *  is the one that won and the one on disk.
 ***************************************************************************/
PRIVATE json_t *cmd_schema_file(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    json_t *refused = refuse_without_authz(gobj, "read", NULL, NULL, kw, src);
    if(refused) {
        return refused;
    }

    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->tranger || empty_string(priv->treedb_name)) {
        return msg_iev_build_response(gobj,
            -1,
            json_sprintf("%s: no treedb open", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    char filename[NAME_MAX];
    snprintf(filename, sizeof(filename), "%s.treedb_schema.json", priv->treedb_name);

    char path[PATH_MAX];
    if(!build_path(path, sizeof(path),
            kw_get_str(gobj, priv->tranger, "directory", "", KW_REQUIRED),
            filename,
            NULL
        )) {
        return msg_iev_build_response(gobj,
            -1,
            json_sprintf("%s: path of the schema file too long", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    if(!file_exists(path, 0)) {
        return msg_iev_build_response(gobj,
            -1,
            json_sprintf("%s: schema file not found: '%s'",
                gobj_yuno_role_plus_name(), path
            ),
            0,
            0,
            kw  // owned
        );
    }

    /*  0 as on_critical_error: a schema file somebody left unparseable is
     *  an answer with a cause, never the end of the yuno.  */
    json_t *jn_schema = load_json_from_file(gobj, path, "", 0);
    if(!jn_schema) {
        return msg_iev_build_response(gobj,
            -1,
            json_sprintf("%s: cannot read the schema file: '%s'",
                gobj_yuno_role_plus_name(), path
            ),
            0,
            0,
            kw  // owned
        );
    }

    return msg_iev_build_response(gobj,
        0,
        0,
        0,
        jn_schema,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_trace(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    /*  The treedb trace is process-wide: it is not a read  */
    json_t *refused = refuse_without_authz(gobj, "update", NULL, NULL, kw, src);
    if(refused) {
        return refused;
    }

    BOOL set = kw_get_bool(gobj, kw, "set", 0, KW_WILD_NUMBER);

    if(set) {
        treedb_set_trace(TRUE);
    } else {
        treedb_set_trace(FALSE);
    }
    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: Set trace %s", gobj_yuno_role_plus_name(), set?"on":"off"),
        0,
        0,
        kw  // owned
    );
}

/***************************************************************************
 *  Which events a link and an unlink publish, changed while the treedb is
 *  open, so a client that follows the graph can ask for the relationship
 *  instead of re-reading the parent: 1 publishes EV_TREEDB_NODE_LINKED /
 *  EV_TREEDB_NODE_UNLINKED, 0 the parent's EV_TREEDB_NODE_UPDATED (what the
 *  v1 SPAs read). It is either/or for every subscriber of the treedb.
 *
 *  Not persistent: the configured with_link_events is back on the next
 *  start.
 ***************************************************************************/
PRIVATE json_t *cmd_set_link_events(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_set = kw_get_dict_value(gobj, kw, "set", 0, 0);
    BOOL show_only = json_absent(jn_set) ||
        (json_is_string(jn_set) && empty_string(json_string_value(jn_set)));

    if(show_only) {
        json_t *refused = refuse_without_authz(gobj, "read", NULL, NULL, kw, src);
        if(refused) {
            return refused;
        }
    } else {
        const char *permission = "update";
        if(!user_may_in(gobj, permission, NULL, NULL, NULL, kw, src)) {
            return msg_iev_build_response(
                gobj,
                -403,
                json_sprintf("No permission to '%s' in service '%s'", permission, gobj_name(gobj)),
                0,
                0,
                kw  // owned
            );
        }

        BOOL set = kw_get_bool(gobj, kw, "set", 0, KW_WILD_NUMBER);
        BOOL was = gobj_read_bool_attr(gobj, "with_link_events");
        gobj_write_bool_attr(gobj, "with_link_events", set);
        if(set != was) {
            gobj_log_info(gobj, 0,
                "function",         "%s", __FUNCTION__,
                "msgset",           "%s", MSGSET_INFO,
                "msg",              "%s", "with_link_events changed",
                "treedb_name",      "%s", priv->treedb_name,
                "with_link_events", "%d", (int)set,
                "username",         "%s", kw_get_str(gobj, kw, "__username__", "", 0),
                NULL
            );
        }
    }

    BOOL with_link_events = gobj_read_bool_attr(gobj, "with_link_events");
    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: with_link_events of treedb '%s' is %s",
            gobj_yuno_role_plus_name(),
            priv->treedb_name,
            with_link_events? "on": "off"
        ),
        0,
        json_pack("{s:s, s:b}",
            "treedb_name", priv->treedb_name,
            "with_link_events", with_link_events
        ),
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_links(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *topic_name = kw_get_str(gobj, kw, "topic_name", "", 0);
    json_t *refused = refuse_without_authz(gobj, "read", topic_name, NULL, kw, src);
    if(refused) {
        return refused;
    }

    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!empty_string(topic_name) && refuse_peer_topic_name(gobj, topic_name)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Topic not found: '%.*s'",
                gobj_yuno_role_plus_name(), utf8_prefix_len(topic_name, 64), topic_name),
            0,
            0,
            kw  // owned
        );
    }
    kw_incref(kw);
    json_t *links = gobj_topic_links(gobj, priv->treedb_name, topic_name, kw, src);

    return msg_iev_build_response(gobj,
        links?0:-1,
        links?0:json_sprintf("%s: cannot list the links of topic '%s' (see the log)",
            gobj_yuno_role_plus_name(), topic_name),
        0,
        links,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_hooks(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *topic_name = kw_get_str(gobj, kw, "topic_name", "", 0);
    json_t *refused = refuse_without_authz(gobj, "read", topic_name, NULL, kw, src);
    if(refused) {
        return refused;
    }

    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!empty_string(topic_name) && refuse_peer_topic_name(gobj, topic_name)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Topic not found: '%.*s'",
                gobj_yuno_role_plus_name(), utf8_prefix_len(topic_name, 64), topic_name),
            0,
            0,
            kw  // owned
        );
    }
    kw_incref(kw);
    json_t *hooks = gobj_topic_hooks(gobj, priv->treedb_name, topic_name, kw, src);

    return msg_iev_build_response(gobj,
        hooks?0:-1,
        hooks?0:json_sprintf("%s: cannot list the hooks of topic '%s' (see the log)",
            gobj_yuno_role_plus_name(), topic_name),
        0,
        hooks,
        kw  // owned
    );

}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_parents(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *topic_name = kw_get_str(gobj, kw, "topic_name", "", 0);
    const char *node_id = kw_get_str(gobj, kw, "node_id", "", 0);
    json_t *refused = refuse_without_authz(gobj, "read", topic_name, node_id, kw, src);
    if(refused) {
        return refused;
    }

    const char *link = kw_get_str(gobj, kw, "link", "", 0);
    json_t *_jn_options = options_of_a_command(gobj, kw);

    if(empty_string(topic_name)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What topic_name?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    if(refuse_peer_topic_name(gobj, topic_name)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Topic not found: '%.*s'",
                gobj_yuno_role_plus_name(), utf8_prefix_len(topic_name, 64), topic_name),
            0,
            0,
            kw  // owned
        );
    }
    if(empty_string(node_id)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What node id?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    json_t *parents = gobj_node_parents( // Return MUST be decref
        gobj,
        topic_name,
        json_pack("{s:s}", "id", node_id),
        link,
        json_incref(_jn_options),
        src
    );

    return msg_iev_build_response(
        gobj,
        parents?0:-1,
        parents?0:json_sprintf("%s: cannot list the parents of '%.*s^%.*s' (see the log)",
            gobj_yuno_role_plus_name(),
            utf8_prefix_len(topic_name, 64), topic_name,
            utf8_prefix_len(node_id, 64), node_id),
        0,
        parents,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_children(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *topic_name = kw_get_str(gobj, kw, "topic_name", "", 0);
    const char *node_id = kw_get_str(gobj, kw, "node_id", "", 0);
    json_t *refused = refuse_without_authz(gobj, "read", topic_name, node_id, kw, src);
    if(refused) {
        return refused;
    }

    const char *hook = kw_get_str(gobj, kw, "hook", "", 0);
    json_t *_jn_filter = kw_get_dict(gobj, kw, "filter", 0, 0);
    json_t *_jn_options = options_of_a_command(gobj, kw);

    if(empty_string(topic_name)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What topic_name?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    if(refuse_peer_topic_name(gobj, topic_name)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Topic not found: '%.*s'",
                gobj_yuno_role_plus_name(), utf8_prefix_len(topic_name, 64), topic_name),
            0,
            0,
            kw  // owned
        );
    }
    if(empty_string(hook)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What hook?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    if(empty_string(node_id)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What node id?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    refused = refuse_show_hidden_without_authz(gobj, _jn_options, topic_name, node_id, kw, src);
    if(refused) {
        return refused;
    }
    BOOL deep = _jn_options && kw_get_bool(gobj, _jn_options, "recursive", 0, KW_WILD_NUMBER);
    refused = refuse_children_without_authz(gobj, topic_name, hook, deep, _jn_options, kw, src);
    if(refused) {
        return refused;
    }
    refused = refuse_peer_filter_on_hidden_col(gobj, NULL, _jn_filter, kw);
    if(refused) {
        return refused;
    }

    json_t *children = gobj_node_children( // Return MUST be decref
        gobj,
        topic_name,
        json_pack("{s:s}", "id", node_id),
        hook,
        json_incref(_jn_filter),
        json_incref(_jn_options),
        src
    );

    return msg_iev_build_response(
        gobj,
        children?0:-1,
        children?0:json_sprintf("%s: cannot list the children of '%.*s^%.*s' by hook '%.*s' (see the log)",
            gobj_yuno_role_plus_name(),
            utf8_prefix_len(topic_name, 64), topic_name,
            utf8_prefix_len(node_id, 64), node_id,
            utf8_prefix_len(hook, 64), hook),
        0,
        children,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_list_nodes(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    const char *topic_name = kw_get_str(gobj, kw, "topic_name", "", 0);
    json_t *_jn_filter = kw_get_dict(gobj, kw, "filter", 0, 0);
    json_t *_jn_options = options_of_a_command(gobj, kw);

    if(empty_string(topic_name)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What topic_name?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    /*----------------------------------------*
     *  Check AUTHZS
     *----------------------------------------*/
    const char *permission = "read";
    if(!user_may_in(gobj, permission, NULL, topic_name, NULL, kw, src)) {
        return msg_iev_build_response(
            gobj,
            -403,
            json_sprintf("No permission to '%s' in service '%s'", permission, gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  The topic AFTER the permission: a peer without it was told which
     *  topics exist, and could raise warnings at will.
     */
    if(refuse_peer_topic_name(gobj, topic_name)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Topic not found: '%.*s'",
                gobj_yuno_role_plus_name(), utf8_prefix_len(topic_name, 64), topic_name),
            0,
            0,
            kw  // owned
        );
    }
    json_t *refused = refuse_show_hidden_without_authz(gobj, _jn_options, topic_name, NULL, kw, src);
    if(refused) {
        return refused;
    }
    refused = refuse_peer_filter_on_hidden_col(gobj, topic_name, _jn_filter, kw);
    if(refused) {
        return refused;
    }

    /*
     *  KW_WILD_NUMBER: these travel as strings through the agent's
     *  command-yuno forwarding, which does not coerce.
     */
    json_int_t from = (json_int_t)kw_get_int(gobj, kw, "from", 0, KW_WILD_NUMBER);
    json_int_t limit = (json_int_t)kw_get_int(gobj, kw, "limit", 0, KW_WILD_NUMBER);
    if(from < 1) {
        from = 1;
    }
    if(limit < 0) {
        limit = 0;
    }

    /*
     *  With a `limit`, only the views of the page are built
     *  (list_nodes_views()); with none, every one, as mt_list_nodes() does
     */
    json_int_t total_rows = 0;
    json_t *nodes = list_nodes_views(
        gobj,
        topic_name,
        json_incref(_jn_filter),
        json_incref(_jn_options),
        from,
        limit,
        &total_rows
    );
    if(!nodes) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: cannot list the nodes of topic '%s' (see the log)",
                gobj_yuno_role_plus_name(), topic_name),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  A PAGE of the matched nodes.
     *
     *  The treedb is already in memory, so walking it is not what costs: what
     *  costs is serializing every node, pushing it through the websocket and
     *  parsing it in a browser. So the cut is made here, on the way out.
     *
     *  Same contract as `list-keys` of C_TRANGER, deliberately: with no
     *  `limit` the answer is the plain list it has always been, so every
     *  client written before this keeps working; asking for a page gets the
     *  same envelope `get-page` uses, so a client pages nodes exactly as it
     *  pages records. `from` is 1-based.
     */
    json_t *jn_result = nodes;

    if(limit > 0) {
        json_int_t pages = total_rows / limit + (total_rows % limit? 1:0);
        if(pages < 1) {
            pages = 1;
        }
        jn_result = json_pack("{s:I, s:I, s:o}",
            "total_rows", total_rows,
            "pages", pages,
            "data", nodes
        );
    }

    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: %d nodes", gobj_yuno_role_plus_name(), (int)total_rows),
        tranger2_list_topic_desc_cols(priv->tranger, topic_name),
        jn_result,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_get_node(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *topic_name = kw_get_str(gobj, kw, "topic_name", "", 0);
    const char *id = kw_get_str(gobj, kw, "node_id", "", 0);
    json_t *refused = refuse_without_authz(gobj, "read", topic_name, id, kw, src);
    if(refused) {
        return refused;
    }

    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *_jn_options = options_of_a_command(gobj, kw);

    if(empty_string(topic_name)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What topic_name?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    if(refuse_peer_topic_name(gobj, topic_name)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Topic not found: '%.*s'",
                gobj_yuno_role_plus_name(), utf8_prefix_len(topic_name, 64), topic_name),
            0,
            0,
            kw  // owned
        );
    }
    if(empty_string(id)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What node id?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    refused = refuse_show_hidden_without_authz(gobj, _jn_options, topic_name, id, kw, src);
    if(refused) {
        return refused;
    }
    json_object_set_new(kw, "id", json_string(id)); // HACK remove 'id' field of ycli/ycommand

    json_t *node = gobj_get_node(
        gobj,
        topic_name,
        kw_incref(kw),
        json_incref(_jn_options),
        src
    );

    return msg_iev_build_response(gobj,
        node?0:-1,
        node?0:json_sprintf("%s: Node not found", gobj_yuno_role_plus_name()),
        node?tranger2_list_topic_desc_cols(priv->tranger, topic_name):0,
        node,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_node_instances(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *topic_name = kw_get_str(gobj, kw, "topic_name", "", 0);
    const char *node_id = kw_get_str(gobj, kw, "node_id", "", 0);
    json_t *refused = refuse_without_authz(gobj, "read", topic_name, node_id, kw, src);
    if(refused) {
        return refused;
    }

    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *pkey2 = kw_get_str(gobj, kw, "pkey2", "", 0);
    json_t *_jn_options = options_of_a_command(gobj, kw);

    if(empty_string(topic_name)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What topic_name?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    if(refuse_peer_topic_name(gobj, topic_name)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Topic not found: '%.*s'",
                gobj_yuno_role_plus_name(), utf8_prefix_len(topic_name, 64), topic_name),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  A pkey2 that is not a SECONDARY index of the topic: "id" named the
     *  primary one, and every field of every node was walked as an
     *  instance, 9 errors per node.
     */
    if(!empty_string(pkey2)) {
        BOOL is_pkey2 = FALSE;
        json_t *topic_pkey2s = treedb_topic_pkey2s(priv->tranger, topic_name);
        int i; json_t *jn_name;
        json_array_foreach(topic_pkey2s, i, jn_name) {
            const char *name = json_string_value(jn_name);
            if(name && strcmp(name, pkey2)==0) {
                is_pkey2 = TRUE;
                break;
            }
        }
        JSON_DECREF(topic_pkey2s)
        if(!is_pkey2) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "not a pkey2 of the topic, refused",
                "treedb_name",  "%s", priv->treedb_name,
                "topic_name",   "%s", topic_name,
                "pkey2",        "%.64s", pkey2,
                NULL
            );
            return msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("%s: Not a pkey2 of topic '%s': '%.*s'",
                    gobj_yuno_role_plus_name(), topic_name, utf8_prefix_len(pkey2, 64), pkey2),
                0,
                0,
                kw  // owned
            );
        }
    }

    refused = refuse_show_hidden_without_authz(gobj, _jn_options, topic_name, node_id, kw, src);
    if(refused) {
        return refused;
    }
    refused = refuse_peer_filter_on_hidden_col(
        gobj, topic_name, kw_get_dict(gobj, kw, "filter", 0, 0), kw
    );
    if(refused) {
        return refused;
    }

    /*
     *  The reference is taken only once the command goes on: taken before
     *  the "What topic_name?" above (7.25.4), it leaked.
     */
    json_t *jn_filter = json_incref(kw_get_dict(gobj, kw, "filter", 0, 0));
    if(!empty_string(node_id)) {
        if(!jn_filter) {
            jn_filter = json_pack("{s:s}", "id", node_id);
        } else {
            json_object_set_new(jn_filter, "id", json_string(node_id));
        }
    }

    json_t *instances = gobj_list_instances(
        gobj,
        topic_name,
        pkey2,
        jn_filter,
        json_incref(_jn_options),
        src
    );

    return msg_iev_build_response(
        gobj,
        instances? 0 : -1,
        instances?
            json_sprintf("%s: %d instances", gobj_yuno_role_plus_name(), (int)json_array_size(instances)):
            json_sprintf("%s: cannot list the instances of '%s^%s' (see the log)",
                gobj_yuno_role_plus_name(), topic_name, node_id),
        instances?tranger2_list_topic_desc_cols(priv->tranger, topic_name):0,
        instances,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_node_pkey2s(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *topic_name = kw_get_str(gobj, kw, "topic_name", "", 0);
    json_t *refused = refuse_without_authz(gobj, "read", topic_name, NULL, kw, src);
    if(refused) {
        return refused;
    }

    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(empty_string(topic_name)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What topic_name?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    if(refuse_peer_topic_name(gobj, topic_name)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Topic not found: '%.*s'",
                gobj_yuno_role_plus_name(), utf8_prefix_len(topic_name, 64), topic_name),
            0,
            0,
            kw  // owned
        );
    }

    json_t *pkey2s = treedb_topic_pkey2s(
        priv->tranger,
        topic_name
    );

    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: %d pkey2s", gobj_yuno_role_plus_name(), (int)json_array_size(pkey2s)),
        0,
        pkey2s,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
/*
 *  Callback for cmd_snap_content's tranger2_open_list walk:
 *  every record matching user_flag=snap_id is dropped into the
 *  json_array carried in the rt's extra dict under "snap_data".
 */
PRIVATE int snap_content_load_cb(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list,
    json_int_t rowid,
    md2_record_ex_t *md_record_ex,
    json_t *jn_record  // owned
)
{
    // tranger2_open_list merges 'extra' into the rt object directly
    // (json_object_update_missing_new), so snap_data is a top-level field.
    json_t *jn_data = json_object_get(list, "snap_data");
    if(!jn_data || !json_is_array(jn_data)) {
        JSON_DECREF(jn_record)
        return 0;
    }
    json_object_set_new(jn_record, "__key__", json_string(key));
    json_object_set_new(jn_record, "__rowid__", json_integer((json_int_t)rowid));
    json_array_append_new(jn_data, jn_record);
    return 0;
}

/*
 *  Callback of the walk of snap-content with no topic_name: one row with
 *  what the record IS and its metadata, not its content. jn_record is NULL
 *  in a topic with no pkey2 (only_md); with one, the key alone does not say
 *  which instance it is, so its pkey2 values go in "instance", joined with
 *  ^. A value that is no string is shown too: the treedb logs it as a fault
 *  of the data and keeps the record.
 */
PRIVATE int snap_row_load_cb(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list,
    json_int_t rowid,
    md2_record_ex_t *md_record_ex,
    json_t *jn_record  // owned
)
{
    json_t *jn_rows = json_object_get(list, "snap_rows");
    if(!jn_rows || !json_is_array(jn_rows)) {
        JSON_DECREF(jn_record)
        return 0;
    }

    json_t *jn_instance = json_string("");
    int idx; json_t *jn_pkey2;
    json_array_foreach(json_object_get(list, "snap_pkey2s"), idx, jn_pkey2) {
        const char *pkey2 = json_string_value(jn_pkey2);
        char *value = jn2string(json_object_get(jn_record, pkey2? pkey2 : ""));
        if(!empty_string(value)) {
            const char *instance = json_string_value(jn_instance);
            json_t *jn_joined = json_sprintf("%s%s%s", instance, *instance? "^" : "", value);
            JSON_DECREF(jn_instance)
            jn_instance = jn_joined? jn_joined : json_string("");
        }
        GBMEM_FREE(value)
    }

    json_t *jn_row = json_pack(
        "{s:s, s:s, s:s, s:I, s:I, s:I, s:I, s:I, s:I, s:i, s:i}",
        "topic_name", json_string_value(json_object_get(topic, "topic_name")),
        "key", key,
        "instance", json_string_value(jn_instance),
        "g_rowid", (json_int_t)md_record_ex->g_rowid,
        "i_rowid", (json_int_t)md_record_ex->rowid,
        "t", (json_int_t)md_record_ex->__t__,
        "tm", (json_int_t)md_record_ex->__tm__,
        "offset", (json_int_t)md_record_ex->__offset__,
        "size", (json_int_t)md_record_ex->__size__,
        "system_flag", (int)md_record_ex->system_flag,
        "user_flag", (int)md_record_ex->user_flag
    );
    JSON_DECREF(jn_instance)
    if(!jn_row) {
        gobj_log_error((hgobj)(uintptr_t)json_integer_value(json_object_get(tranger, "gobj")), 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "A record of the snap cannot be listed: a key that is no utf-8",
            "topic_name",   "%s", kw_get_str(0, topic, "topic_name", "", 0),
            NULL
        );
        JSON_DECREF(jn_record)
        return 0;
    }
    if(json_is_true(json_object_get(list, "snap_with_file"))) {
        char filename[NAME_MAX];
        char path[PATH_MAX];
        tranger2_print_record_filename(
            filename, sizeof(filename), tranger, topic, md_record_ex, FALSE
        );
        const char *topic_dir = json_string_value(json_object_get(topic, "directory"));
        if(!build_path(path, sizeof(path), topic_dir? topic_dir : "", "keys", key, filename, NULL)) {
            *path = 0;  // Error already logged
        }
        json_object_set_new(jn_row, "file", json_string(path));
    }
    json_array_append_new(jn_rows, jn_row);
    JSON_DECREF(jn_record)
    return 0;
}

/***************************************************************************
 *  The columns of the rows of snap_row_load_cb()
 ***************************************************************************/
PRIVATE json_t *snap_rows_schema(BOOL with_file)
{
    static const struct {
        const char *id;
        int fillspace;
    } cols[] = {
        {"topic_name",  16},
        {"key",         32},
        {"instance",    20},
        {"g_rowid",     8},
        {"i_rowid",     8},
        {"t",           11},
        {"tm",          11},
        {"offset",      9},
        {"size",        8},
        {"system_flag", 11},
        {"user_flag",   9},
        {0, 0}
    };

    json_t *jn_schema = json_array();
    for(int i = 0; cols[i].id; i++) {
        json_array_append_new(jn_schema, json_pack("{s:s, s:s, s:i}",
            "id", cols[i].id,
            "header", cols[i].id,
            "fillspace", cols[i].fillspace
        ));
    }
    if(with_file) {
        json_array_append_new(jn_schema, json_pack("{s:s, s:s, s:i}",
            "id", "file",
            "header", "file",
            "fillspace", 120
        ));
    }
    return jn_schema;
}

/***************************************************************************
 *  Walk the records of `topic_name` that the snap tags, newest first per
 *  key, a filter by user_flag=snap_id. -1 (logged) if they cannot be read,
 *  all of them: who asks takes a record that is not answered for one that is
 *  not in the snap (delete-yuno out_of_snap= of the agent deletes it).
 ***************************************************************************/
PRIVATE int walk_snap_of_topic(
    hgobj gobj,
    const char *topic_name,
    json_int_t snap_id,
    BOOL only_md,
    tranger2_load_record_callback_t load_cb,
    json_t *jn_extra    // owned
) {
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *match_cond = json_pack(
        "{s:b, s:I, s:I, s:b, s:I}",
        "backward", 1,
        "user_flag", (json_int_t)snap_id,
        "to_rowid", (json_int_t)-1,   // non-zero → not realtime
        "only_md", only_md,
        "load_record_callback", (json_int_t)(uintptr_t)load_cb
    );

    char rt_id[NAME_MAX];
    snprintf(rt_id, sizeof(rt_id),
        "snap-content-%lld-%s",
        (long long)snap_id, topic_name
    );

    json_t *rt = tranger2_open_list(
        priv->tranger,
        topic_name,
        match_cond,         // owned
        jn_extra,           // owned
        rt_id,
        FALSE,              // rt_by_disk
        gobj_short_name(gobj)
    );
    if(!rt) {
        // Error already logged
        return -1;
    }
    BOOL load_failed = json_is_true(json_object_get(rt, "load_failed"));
    tranger2_close_list(priv->tranger, rt);

    return load_failed? -1 : 0;     // Error already logged
}

PRIVATE json_t *cmd_snap_content(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *topic_name = kw_get_str(gobj, kw, "topic_name", "", 0);
    json_t *refused = refuse_without_authz(gobj, "read", topic_name, NULL, kw, src);
    if(refused) {
        return refused;
    }

    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*
     *  Resolve the snap id. Accept, in priority order:
     *      - snap_id / id : the numeric snap id (1..65534), as listed by `snaps`
     *      - name         : the friendly snap name, resolved against __snaps__
     */
    const char *snap_id_s = kw_get_str(gobj, kw, "snap_id", "", 0);
    if(empty_string(snap_id_s)) {
        snap_id_s = kw_get_str(gobj, kw, "id", "", 0);
    }
    const char *snap_name = kw_get_str(gobj, kw, "name", "", 0);

    json_int_t snap_id = 0;
    if(!empty_string(snap_id_s)) {
        snap_id = strtoll(snap_id_s, NULL, 10);
    } else if(!empty_string(snap_name)) {
        json_t *snaps = gobj_list_snaps(
            gobj,
            json_pack("{s:s}", "name", snap_name),
            src
        );
        json_t *snap0 = json_array_get(snaps, 0);
        if(snap0) {
            snap_id = kw_get_int(gobj, snap0, "id", 0, KW_WILD_NUMBER);
        }
        JSON_DECREF(snaps)
        if(snap_id <= 0) {
            return msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("%s: Snap name not found: '%s'", gobj_yuno_role_plus_name(), snap_name),
                0,
                0,
                kw  // owned
            );
        }
    }
    if(snap_id <= 0 || snap_id > 0xFFFE) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What snap? give snap_id/id (1..65534) or name", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  No topic_name: WHICH records the snap tags, one row per record of
     *  every topic OF THIS TREEDB, with its metadata and not its content.
     *  Drill into one topic by passing topic_name=<topic>. A tranger can
     *  hold other treedbs and plain topics, and a snap id is this treedb's:
     *  the same number tags records of others (every treedb counts its
     *  snaps from 1), and they are not this snap's.
     */
    if(empty_string(topic_name)) {
        BOOL with_file = kw_get_bool(gobj, kw, "with_file", 0, 0);
        json_t *jn_rows = json_array();
        json_t *topics = treedb_topics(priv->tranger, priv->treedb_name, NULL);
        size_t tagged_topics = 0;
        int t_idx; json_t *jn_t_name;
        json_array_foreach(topics, t_idx, jn_t_name) {
            const char *t_name = json_string_value(jn_t_name);
            size_t rows_before = json_array_size(jn_rows);
            json_t *jn_pkey2s = treedb_topic_pkey2s(priv->tranger, t_name);
            json_t *jn_extra = json_pack("{s:O, s:O?, s:b}",
                "snap_rows", jn_rows,
                "snap_pkey2s", jn_pkey2s,
                "snap_with_file", with_file
            );
            BOOL no_pkey2 = TRUE;
            int p_idx; json_t *jn_pkey2;
            json_array_foreach(jn_pkey2s, p_idx, jn_pkey2) {
                if(!empty_string(json_string_value(jn_pkey2))) {
                    no_pkey2 = FALSE;
                }
            }
            JSON_DECREF(jn_pkey2s)
            if(walk_snap_of_topic(gobj, t_name, snap_id, no_pkey2, snap_row_load_cb, jn_extra) < 0) {
                // Error already logged
                json_t *jn_comment = json_sprintf(
                    "%s: cannot read the content of snap %lld in topic '%s' (see the log)",
                    gobj_yuno_role_plus_name(), (long long)snap_id, t_name
                );
                JSON_DECREF(topics)
                JSON_DECREF(jn_rows)
                return msg_iev_build_response(gobj, -1, jn_comment, 0, 0, kw);
            }
            if(json_array_size(jn_rows) > rows_before) {
                tagged_topics++;
            }
        }
        size_t n_topics = json_array_size(topics);
        JSON_DECREF(topics)
        return msg_iev_build_response(
            gobj,
            0,
            json_sprintf(
                "%s: snap %lld spans %zu of %zu topic(s), %zu record(s); "
                "add topic_name=<topic> to see their content",
                gobj_yuno_role_plus_name(), (long long)snap_id,
                tagged_topics, n_topics, json_array_size(jn_rows)
            ),
            snap_rows_schema(with_file),
            jn_rows,
            kw  // owned
        );
    }

    /*
     *  A topic of THIS treedb, as every other command asks: the tranger can
     *  hold topics of other treedbs, and plain ones
     */
    if(!treedb_is_treedbs_topic(priv->tranger, priv->treedb_name, topic_name)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Topic not found in treedb '%s': '%s'",
                gobj_yuno_role_plus_name(), priv->treedb_name, topic_name),
            0,
            0,
            kw  // owned
        );
    }
    json_t *topic = tranger2_topic(priv->tranger, topic_name);
    if(!topic) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Topic not found: '%s'", gobj_yuno_role_plus_name(), topic_name),
            0,
            0,
            kw  // owned
        );
    }

    json_t *jn_data = json_array();
    json_t *jn_extra = json_pack("{s:O}",
        "snap_data", jn_data
    );
    if(walk_snap_of_topic(gobj, topic_name, snap_id, FALSE, snap_content_load_cb, jn_extra) < 0) {
        // Error already logged
        JSON_DECREF(jn_data)
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: cannot read the content of snap %lld in topic '%s' (see the log)",
                gobj_yuno_role_plus_name(), (long long)snap_id, topic_name),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  The records come from the disk as they were written: their hidden
     *  columns are answered as a view answers them, null
     */
    int idx_record; json_t *jn_record;
    json_array_foreach(jn_data, idx_record, jn_record) {
        mask_hidden_cols(gobj, topic_name, jn_record);
    }

    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: snap %lld content for topic '%s' (%zu records)", gobj_yuno_role_plus_name(),
            (long long)snap_id, topic_name, json_array_size(jn_data)),
        tranger2_list_topic_desc_cols(priv->tranger, topic_name),
        jn_data,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_list_snaps(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    json_t *refused = refuse_without_authz(gobj, "read", NULL, NULL, kw, src);
    if(refused) {
        return refused;
    }

    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_data = gobj_list_snaps(
        gobj,
        json_incref(kw),    // a filter: released with JSON_DECREF
        src
    );

    return msg_iev_build_response(gobj,
        0,
        0,
        tranger2_list_topic_desc_cols(priv->tranger, "__snaps__"),
        jn_data,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_shoot_snap(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    /*
     *  A snap is a new row of __snaps__
     */
    if(!treedb_is_master(gobj)) {
        return build_readonly_response(gobj, kw);
    }

    json_t *refused = refuse_without_authz(gobj, "create", NULL, NULL, kw, src);
    if(refused) {
        return refused;
    }

    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *name = kw_get_str(gobj, kw, "name", 0, 0);
    if(empty_string(name)) {
        return msg_iev_build_response(gobj,
            -1,
            json_sprintf(
                "%s: What snap name?", gobj_yuno_role_plus_name()
            ),
            0,
            0,
            kw  // owned
        );
    }
    int ret = gobj_shoot_snap(
        gobj,
        name,
        kw_incref(kw),
        src
    );
    json_t *jn_data = 0;
    if(ret == 0) {
        jn_data = gobj_list_snaps(
            gobj,
            json_pack("{s:s}", "name", name),
            src
        );
    }

    /*
     *  The cause is in the log: the comment used to be read from
     *  gobj_log_last_message(), the process-global buffer of the last ERROR
     *  of anybody.
     */
    return msg_iev_build_response(gobj,
        ret,
        ret==0
            ? json_sprintf("%s: Snap '%s' shot", gobj_yuno_role_plus_name(), name)
            : json_sprintf("%s: cannot shoot snap '%s' (see the log)", gobj_yuno_role_plus_name(),
                name),
        ret==0?tranger2_list_topic_desc_cols(priv->tranger, "__snaps__"):0,
        jn_data,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_activate_snap(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    if(!treedb_is_master(gobj)) {
        return build_readonly_response(gobj, kw);
    }

    json_t *refused = refuse_without_authz(gobj, "update", NULL, NULL, kw, src);
    if(refused) {
        return refused;
    }

    const char *name = kw_get_str(gobj, kw, "name", 0, 0);
    if(empty_string(name)) {
        return msg_iev_build_response(gobj,
            -1,
            json_sprintf(
                "%s: What snap name?", gobj_yuno_role_plus_name()
            ),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  The cause is the command's own. It was read from
     *  gobj_log_last_message(), a process-global buffer that says what the
     *  last ERROR of anybody was: whatever wrote it last is what the answer
     *  named.
     */
    json_t *snaps = gobj_list_snaps(gobj, json_pack("{s:s}", "name", name), src);
    BOOL exists = json_array_size(snaps) > 0 || strcmp(name, "__clear__")==0;
    JSON_DECREF(snaps)
    if(!exists) {
        return msg_iev_build_response(gobj,
            -1,
            json_sprintf("%s: snap not found: '%s'", gobj_yuno_role_plus_name(), name),
            0,
            0,
            kw  // owned
        );
    }

    int ret = gobj_activate_snap(
        gobj,
        name,
        kw_incref(kw),
        src
    );
    /*
     *  The library answers the id of the activated snap (>0): a result, not
     *  the RESULT of the command, which is 0 on success -- ycommand takes
     *  its exit code from it, and a client testing for 0 read a failure.
     */
    return msg_iev_build_response(gobj,
        ret>=0? 0 : ret,
        ret>=0
            ? json_sprintf("%s: Snap activated: '%s'", gobj_yuno_role_plus_name(), name)
            : json_sprintf("%s: cannot activate snap '%s' (see the log)",
                gobj_yuno_role_plus_name(), name),
        0,
        0,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_deactivate_snap(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    if(!treedb_is_master(gobj)) {
        return build_readonly_response(gobj, kw);
    }

    json_t *refused = refuse_without_authz(gobj, "update", NULL, NULL, kw, src);
    if(refused) {
        return refused;
    }

    int ret = gobj_activate_snap(
        gobj,
        "__clear__",
        kw_incref(kw),
        src
    );
    /*
     *  The deactivation is a save of the active snap, and a failed one
     *  leaves it ACTIVE on disk: answered "Snap deactivated", the next start
     *  loaded the snap again.
     */
    return msg_iev_build_response(gobj,
        ret<0? -1 : 0,
        ret<0
            ? json_sprintf("%s: cannot deactivate the snap of treedb '%s', it is still active (see the log)",
                gobj_yuno_role_plus_name(), gobj_read_str_attr(gobj, "treedb_name"))
            : json_sprintf("%s: Snap deactivated, treedb '%s'",
                gobj_yuno_role_plus_name(), gobj_read_str_attr(gobj, "treedb_name")),
        0,
        0,
        kw  // owned
    );
}

/***************************************************************************
 *  The row of __snaps__ goes; the records it tagged stay on disk with their
 *  tag, which nothing honours any more (a snap that is gone holds nothing)
 *  and no new snap inherits (a snap id is never reused). It asks `create`
 *  besides `delete`, as delete-node with ignore_snaps: it erases what
 *  shoot-snap made.
 ***************************************************************************/
PRIVATE json_t *cmd_remove_snap(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    if(!treedb_is_master(gobj)) {
        return build_readonly_response(gobj, kw);
    }

    json_t *refused = refuse_without_authz(gobj, "delete", NULL, NULL, kw, src);
    if(refused) {
        return refused;
    }
    refused = refuse_without_authz(gobj, "create", NULL, NULL, kw, src);
    if(refused) {
        return refused;
    }

    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *name = kw_get_str(gobj, kw, "name", 0, 0);
    if(empty_string(name)) {
        return msg_iev_build_response(gobj,
            -1,
            json_sprintf("%s: What snap name?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    json_t *snaps = gobj_list_snaps(gobj, json_pack("{s:s}", "name", name), src);
    json_t *snap = json_array_get(snaps, 0);
    json_int_t snap_id = snap? kw_get_int(gobj, snap, "id", 0, KW_WILD_NUMBER) : 0;
    BOOL active = snap? kw_get_bool(gobj, snap, "active", 0, 0) : FALSE;
    JSON_DECREF(snaps)
    if(snap_id <= 0) {
        return msg_iev_build_response(gobj,
            -1,
            json_sprintf("%s: snap not found: '%s'", gobj_yuno_role_plus_name(), name),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  What the nodes in memory were loaded from cannot go under them
     */
    if(active || current_snap_tag(priv->tranger, priv->treedb_name) == snap_id) {
        return msg_iev_build_response(gobj,
            -1,
            json_sprintf("%s: cannot remove snap '%s': it is active, deactivate it first",
                gobj_yuno_role_plus_name(), name),
            0,
            0,
            kw  // owned
        );
    }

    char id[32];
    snprintf(id, sizeof(id), "%lld", (long long)snap_id);
    json_t *node = treedb_get_node(priv->tranger, priv->treedb_name, "__snaps__", id);
    int ret = node? treedb_delete_node(priv->tranger, node, 0) : -1;

    return msg_iev_build_response(gobj,
        ret,
        ret==0
            ? json_sprintf("%s: Snap '%s' removed, its records stay on disk",
                gobj_yuno_role_plus_name(), name)
            : json_sprintf("%s: cannot remove snap '%s' (see the log)",
                gobj_yuno_role_plus_name(), name),
        0,
        0,
        kw  // owned
    );
}

/***************************************************************************
 *  Dump the node's internal tranger json, collapsed so the response stays
 *  bounded on huge treedbs, its addresses masked: tranger2_view_json(), as
 *  C_TRANGER's print-tranger. Pass `path` (kw_find_path style, `-delimited,
 *  arrays by numeric index) to lazily drill into one subtree — the contract
 *  C_YUI_JSON's EV_EXPAND_PATH relies on. Here priv->tranger is the tranger
 *  the treedb lives on.
 *
 *  The tranger holds the NODES of its treedbs, with their columns flagged
 *  'hidden' (the credentials of a user): they are answered null, as a view
 *  answers them, wherever the walk meets a node, and a path that names one
 *  answers null too (treedb_view_tranger_json(), as C_TRANGER's). Up to
 *  7.33.0 they came as they are stored.
 ***************************************************************************/
PRIVATE json_t *cmd_print_tranger(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    json_t *refused = refuse_without_authz(gobj, "read", NULL, NULL, kw, src);
    if(refused) {
        return refused;
    }

    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    BOOL expanded = kw_get_bool(gobj, kw, "expanded", 0, KW_WILD_NUMBER);
    int lists_limit = (int)kw_get_int(gobj, kw, "lists_limit", 100, KW_WILD_NUMBER);
    int dicts_limit = (int)kw_get_int(gobj, kw, "dicts_limit", 100, KW_WILD_NUMBER);
    const char *path = kw_get_str(gobj, kw, "path", "", 0);

    /*
     *  No address of the process goes out (up to 7.31.29 a caller with
     *  `read` got them all), and only the part shown is copied: the path
     *  is walked on the tranger itself. A path that is not there is said
     *  by the answer only.
     */
    json_t *shown = treedb_view_tranger_json(
        priv->tranger, path, expanded, lists_limit, dicts_limit
    );
    if(!shown) {
        return msg_iev_build_response(gobj,
            -1,
            json_sprintf("%s: path not found: '%.*s'",
                gobj_yuno_role_plus_name(), utf8_prefix_len(path, 64), path),
            0,
            0,
            kw  // owned
        );
    }

    return msg_iev_build_response(gobj,
        0,
        0,
        0,
        shown,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_export_db(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    json_t *refused = refuse_without_authz(gobj, "read", NULL, NULL, kw, src);
    if(refused) {
        return refused;
    }
    /*
     *  It reads the treedb, and it WRITES a file on the node, under a name
     *  the caller gives, as many times as it is asked: `create` too
     */
    refused = refuse_without_authz(gobj, "create", NULL, NULL, kw, src);
    if(refused) {
        return refused;
    }

    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *filename = kw_get_str(gobj, kw, "filename", "", 0);
    BOOL overwrite = kw_get_bool(gobj, kw, "overwrite", 0, KW_WILD_NUMBER);
    BOOL with_metadata = kw_get_bool(gobj, kw, "with_metadata", 0, KW_WILD_NUMBER);
    BOOL without_rowid = kw_get_bool(gobj, kw, "without_rowid", 0, KW_WILD_NUMBER);

    /*
     *  The export is written under the realm "temp" dir; the caller-supplied
     *  filename must stay a bare name. build_path() keeps ".." inside its
     *  first segment, so it could not escape that dir, but it would quietly
     *  name another file: path separators and ".." are refused and said.
     */
    if(!empty_string(filename) && (strchr(filename, '/') || strstr(filename, ".."))) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Invalid filename: '/' and '..' are not allowed", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    char path[PATH_MAX];
    char name[NAME_MAX];
    char date[100];
    int name_len;

    if(empty_string(filename)) {
        current_timestamp(date, sizeof(date));
        time_t t;
        struct tm *tm;
        time(&t);
        tm = localtime(&t);
        strftime(date, sizeof(date), "%Y-%m-%d", tm);
        /*
         *  An integer, as everywhere else it is read: read as a string an
         *  integer schema_version logged an ERROR with a stack and the whole
         *  schema, and left the version out of the name
         */
        name_len = snprintf(name, sizeof(name), "%s-%lld-%s.trdb.json",
            priv->treedb_name,
            (long long)kw_get_int(gobj, priv->treedb_schema, "schema_version", 0, KW_WILD_NUMBER),
            date
        );
    } else {
        name_len = snprintf(name, sizeof(name), "%s.trdb.json", filename);
    }
    if(name_len < 0 || name_len >= (int)sizeof(name)) {
        /*
         *  A name that does not fit was cut and written all the same: a
         *  file without its ".trdb.json", under a name nobody asked for.
         *  Said by the answer, as the refusal of a '/' above
         */
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Filename too long: with '.trdb.json' it is longer than %d bytes",
                gobj_yuno_role_plus_name(), (int)sizeof(name) - 1),
            0,
            0,
            kw  // owned
        );
    }

    yuneta_realm_file(path, sizeof(path), "temp", "", TRUE);

    json_t *jn_data = json_pack("{s:s, s:s}",
        "path", path,
        "filename", name
    );

    if(!yuneta_realm_file(path, sizeof(path), "temp", name, TRUE)) {
        json_decref(jn_data);
        return msg_iev_build_response(gobj,
            -1,
            json_sprintf("%s: Cannot build the path of '%s'", gobj_yuno_role_plus_name(), name),
            0,
            0,
            kw  // owned
        );
    }

    if(access(path, 0)==0) {
        if(!overwrite) {
            json_decref(jn_data);
            return msg_iev_build_response(gobj,
                -1,
                json_sprintf("%s: File '%s' already exists. Use overwrite option", gobj_yuno_role_plus_name(), name),
                0,
                0,
                kw  // owned
            );
        }
    }

    int ret = export_treedb(gobj, path, with_metadata, without_rowid, src);

    json_t *jn_hidden = hidden_columns(gobj, src);
    BOOL with_hidden = json_object_size(jn_hidden) > 0;
    json_object_set_new(jn_data, "hidden_columns", jn_hidden);

    /*
     *  Inform
     */
    return msg_iev_build_response(gobj,
        ret,
        json_sprintf("%s: Treedb exported %s%s", gobj_yuno_role_plus_name(), ret==0?"ok":"failed",
            (ret==0 && with_hidden)?
                ", without the values of its hidden columns (see hidden_columns)" : ""),
        0,
        jn_data, // owned
        kw  // owned
    );
}

/***************************************************************************
 *  The causes import-db counts its errors by (its `errores`)
 ***************************************************************************/
#define IMPORT_NODE_EXISTS      "node exists"
#define IMPORT_CANNOT_CREATE    "cannot create the node (see the log)"
#define IMPORT_UNKNOWN_TOPIC    "topic not found"
#define IMPORT_SNAPS_TOPIC      "__snaps__ is written by the snap commands only"
#define IMPORT_WRONG_RECORDS    "the records of a topic are not a list"
#define IMPORT_WRONG_RECORD     "wrong record: a json object, with a string id"

PRIVATE void count_import_error(json_t *jn_errores, const char *cause)
{
    json_int_t n = json_integer_value(json_object_get(jn_errores, cause));
    json_object_set_new(jn_errores, cause, json_integer(n + 1));
}

/***************************************************************************
 *  The record that ends an import is named, never shown: it comes from a
 *  peer, and it can carry in clear the value of an 'e2e' column.
 ***************************************************************************/
PRIVATE void trace_import_record(
    hgobj gobj,
    const char *what,
    const char *topic_name,
    const char *id,
    const char *cause
)
{
    gobj_trace_msg(gobj, "import-db %s: %s, topic '%.*s', id '%.*s'",
        what,
        cause,
        utf8_prefix_len(topic_name, NAME_MAX), topic_name,
        utf8_prefix_len(id, NAME_MAX), id
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_import_db(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*----------------------------------------*
     *  A replica cannot be written
     *----------------------------------------*/
    if(!treedb_is_master(gobj)) {
        return build_readonly_response(gobj, kw);
    }

    /*
     *  An import creates nodes and overwrites existing ones
     */
    json_t *refused = refuse_without_authz(gobj, "create", NULL, NULL, kw, src);
    if(!refused) {
        refused = refuse_without_authz(gobj, "update", NULL, NULL, kw, src);
    }
    if(refused) {
        return refused;
    }

    const char *content64 = kw_get_str(gobj, kw, "content64", "", 0);

    int if_resource_exists = 0; // abort by default
    const char *if_resource_exists_ = kw_get_str(gobj, kw, "if-resource-exists", "", 0);

    if(strcasecmp(if_resource_exists_, "skip")==0) {
        if_resource_exists = 1;
    } else if(strcasecmp(if_resource_exists_, "overwrite")==0) {
        if_resource_exists = 2;
    }

    /*------------------------------------------------*
     *  Firstly get content in base64 and decode
     *------------------------------------------------*/
    json_t *jn_db;
    if(empty_string(content64)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What content64?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    gbuffer_t *gbuf_content = gbuffer_base64_to_binary_from_peer(gobj, content64, strlen(content64));
    if(!gbuf_content) {
        // Invalid base64 -> NULL; gbuf2json would deref it (gbuffer_cur_rd_pointer).
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Invalid base64 in content64", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    /*
     *  The content comes from whoever sent the command: a peer. Bytes that
     *  are not json are its doing -- a WARNING naming it, a capped dump, no
     *  stack -- not a broken invariant of ours (an ERROR with a stack and
     *  the whole buffer, which can be megabytes)
     */
    jn_db = gbuf2json_from_peer(
        gobj,
        gbuf_content,  // owned
        src
    );
    if(!jn_db) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Bad json in content64", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    /*-----------------------------*
     *  Load records
     *  If a resource exists
     *      0 abort (default)
     *      1 skip
     *      2 overwrite
     *-----------------------------*/
    int ret = 0;
    int new = 0;
    int overwrite = 0;
    int ignored = 0;
    int failure = 0;
    int abort = 0;
    int link_failure = 0;

    json_t *jn_loaded = json_object();
    json_t *jn_errores = json_object();

    // TODO Chequear permisos

    BOOL peer_data_ = treedb_set_peer_data(TRUE);   // the records are a peer's
    BOOL fin = FALSE;
    const char *topic_name;
    json_t *topic_records;
    json_object_foreach(jn_db, topic_name, topic_records) {
        if(fin) {
            break;
        }
        /*
         *  What the upload names is the peer's data, as in create-node: an
         *  unknown topic, the topic of the snaps (export-db leaves it out),
         *  records that are not a list, a record of a wrong
         *  shape are refused with a WARNING and counted, not read on into
         *  ERRORs of the treedb. In the default mode
         *  (abort) the first one ends the import, as any other failure.
         */
        const char *refused = NULL;
        if(refuse_peer_topic_name(gobj, topic_name)) {
            refused = IMPORT_UNKNOWN_TOPIC;
        } else if(refuse_peer_write_of_snaps(gobj, "import-db", topic_name)) {
            refused = IMPORT_SNAPS_TOPIC;
        } else if(!json_is_array(topic_records)) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "import-db: the records of a topic are not a list, refused",
                "treedb_name",  "%s", priv->treedb_name,
                "topic_name",   "%s", topic_name,
                NULL
            );
            refused = IMPORT_WRONG_RECORDS;
        }
        if(refused) {
            count_import_error(jn_errores, refused);
            failure++;
            if(if_resource_exists == 0) {
                abort++;
                fin = TRUE;
            }
            continue;
        }

        /*  The topic name is a key of the user's content: a KEY here, as
         *  it is read back below, not a path.  */
        json_t *list_records = json_object_get(jn_loaded, topic_name);
        if(!list_records) {
            list_records = json_array();
            if(json_object_set_new(jn_loaded, topic_name, list_records) < 0) {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_INTERNAL,
                    "msg",          "%s", "cannot hold the loaded records of a topic",
                    "topic_name",   "%s", topic_name,
                    NULL
                );
                list_records = NULL;    // the appends below do nothing
            }
        }

        int idx; json_t *record;
        json_array_foreach(topic_records, idx, record) {
            if(fin) {
                break;
            }
            if(refuse_peer_record(gobj, topic_name, record)) {
                count_import_error(jn_errores, IMPORT_WRONG_RECORD);
                failure++;
                if(if_resource_exists == 0) {
                    abort++;
                    fin = TRUE;
                    break;
                }
                continue;
            }
            json_t *node = gobj_create_node( // Return is YOURS
                gobj,
                topic_name,
                json_incref(record),
                0,
                src
            );
            if(node) {
                json_decref(node);
                json_array_append(
                    list_records,
                    record
                );
                new++;
                continue;
            }

            // Refused (logged): counted by cause, never by the global last message
            const char *id = kw_get_str(gobj, record, "id", "", 0);
            BOOL exists = (!empty_string(id) && treedb_get_node(
                priv->tranger, priv->treedb_name, topic_name, id
            ))? TRUE : FALSE;
            count_import_error(jn_errores, exists?
                IMPORT_NODE_EXISTS : IMPORT_CANNOT_CREATE
            );

            if(!exists) {
                failure++;
                if(if_resource_exists == 0) {
                    abort++;
                    fin = TRUE;
                    trace_import_record(gobj, "aborted", topic_name, id, IMPORT_CANNOT_CREATE);
                    break;
                }
            } else if(if_resource_exists==1) {
                // Skip
                ignored++;
            } else if(if_resource_exists==2) {
                // Overwrite: the update of the links phase writes it
                json_array_append(
                    list_records,
                    record
                );
                overwrite++;
            } else {
                // abort
                abort++;
                fin = TRUE;
                trace_import_record(gobj, "aborted", topic_name, id, IMPORT_NODE_EXISTS);
                break;
            }
        }
    }

    /*
     *  Create links.
     *
     *  An update with autolink that saves the record but cannot make a
     *  link it names (a parent that does not exist) answers the node, and
     *  says it only in `links_refused` (see mt_update_node), as
     *  update-node reads it: counted as a success, the import answered
     *  "link failure": 0 and the link was lost. Kept apart across the
     *  call, as update-node does: a treedb event of this update can bring
     *  another update into this service.
     */
    json_object_foreach(jn_loaded, topic_name, topic_records) {
        int idx; json_t *record;
        json_array_foreach(topic_records, idx, record) {
            BOOL links_refused_outer = priv->links_refused;
            priv->links_refused = FALSE;
            json_t *node = gobj_update_node(
                gobj,
                topic_name,
                json_incref(record),
                json_pack("{s:b}", "autolink", 1),
                src
            );
            BOOL links_refused = priv->links_refused;
            priv->links_refused = links_refused_outer;
            if(node && !links_refused) {
                json_decref(node);
            } else {
                link_failure++;
                trace_import_record(gobj, "link failure",
                    topic_name,
                    kw_get_str(gobj, record, "id", "", 0),
                    node? "the record is saved, a link it names cannot be made" :
                        "the record cannot be updated"
                );
                JSON_DECREF(node)
            }
        }
    }
    treedb_set_peer_data(peer_data_);

    json_decref(jn_db);
    json_decref(jn_loaded);

    /*
     *  Inform. An import that stopped half way, or with a record or a link
     *  that failed, is no success: it answered 0 with no comment, so a
     *  script (or ycommand's exit code) read a clean import
     */
    json_t *comment = 0;
    if(abort || failure || link_failure) {
        ret = -1;
        comment = json_sprintf("%s: import-db %s: %d added, %d overwritten, %d ignored, "
            "%d failed, %d link failure(s) (see the log)",
            gobj_yuno_role_plus_name(),
            abort? "ABORTED" : "incomplete",
            new, overwrite, ignored, failure, link_failure);
    } else {
        comment = json_sprintf("%s: import-db: %d added, %d overwritten, %d ignored",
            gobj_yuno_role_plus_name(), new, overwrite, ignored);
    }

    json_t *jn_data = json_pack("{s:i, s:i, s:i, s:i, s:i, s:i, s:o}",
        "abort", abort,
        "added", new,
        "overwrite", overwrite,
        "ignored", ignored,
        "failure", failure,
        "link failure", link_failure,
        "errores", jn_errores
    );

    return msg_iev_build_response(gobj,
        ret,
        comment,
        0,
        jn_data,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
// PRIVATE json_t *cmd_tree(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
// {
//     do {
//         if(!fichajes_roles ||
//                 !(json_str_in_list(fichajes_roles, "admin", FALSE) ||
//                 json_str_in_list(fichajes_roles, "gestor", FALSE))) {
//             jn_comment = json_string("User has not 'admin' or 'gestor' role");
//             result = -1;
//             break;
//         }
//
//         /*
//          *  Get lista departments
//          */
//         const char *department = kw_get_str(gobj, kw, "department", 0, 0);
//         if(!department) {
//             department = "direccion";
//         }
//         json_t *node = gobj_get_node( // Return is NOT YOURS
//             priv->treedb_gest,
//             "gest_departments",
//             json_pack("{s:s}", "id", department),
//             0,
//             src
//         );
//         if(node) {
//             json_t *filter = json_pack("{s:s, s:s, s:s}", // Fields to include
//                 "name", "value", // HACK rename field name->value
//                 "users", "",
//                 "managers", ""
//             );
//             jn_data = webix_new_list_tree(node, "departments", "data", filter, "");
//         } else {
//             result = -1;
//             jn_comment = json_string(gobj_log_last_message());
//         }
//     } while(0);
/*
}*/




            /***************************
             *      Local Methods
             ***************************/




/***************************************************************************
 *  Hand the treedb its callback, with the flags the attributes say.
 *  Called on start and again when with_link_events is written.
 ***************************************************************************/
PRIVATE int set_treedb_callback(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    treedb_callback_flag_t flags = TREEDB_CALLBACK_NO_FLAG;
    if(gobj_read_bool_attr(gobj, "with_link_events")) {
        flags |= TREEDB_CALLBACK_LINK_EVENTS;
    }
    return treedb_set_callback(
        priv->tranger,
        priv->treedb_name,
        treedb_callback,
        gobj,
        flags
    );
}

/***************************************************************************
 *  The nodes of a topic that match the filter, as views: all of them
 *  (`limit` 0, what mt_list_nodes() answers), or those of one page, the
 *  `limit` nodes from the `from`-th (1-based, 1 or more). *total_rows, if
 *  asked, is the count of the nodes matched.
 *
 *  The page is cut BEFORE the views are built: the match walks nodes that
 *  are in memory, and a view (node_collapsed_view()) builds a json per
 *  node, with its hooks and fkeys collapsed. Up to 7.33.0 a page of 50 of
 *  a topic of 8000 nodes built the 8000 views and kept 50.
 *
 *  Return MUST be decref; NULL on error (logged).
 ***************************************************************************/
PRIVATE json_t *list_nodes_views(
    hgobj gobj,
    const char *topic_name,
    json_t *jn_filter,  // owned
    json_t *jn_options, // owned, "include-instances" fkey,hook options
    json_int_t from,
    json_int_t limit,
    json_int_t *total_rows
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    if(!jn_options) {
        jn_options = json_object();
    }

    /*-----------------------------------*
     *      Check appropriate topic
     *-----------------------------------*/
    if(!treedb_is_treedbs_topic(
        priv->tranger,
        priv->treedb_name,
        topic_name
    )) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Topic name not found in treedbs",
            "treedb_name",  "%s", priv->treedb_name,
            "topic_name",   "%s", topic_name,
            NULL
        );
        JSON_DECREF(jn_filter);
        JSON_DECREF(jn_options)
        return 0;
    }

    BOOL include_instances = kw_get_bool(gobj, jn_options, "include-instances", 0, KW_WILD_NUMBER);

    /*
     *  Search in main list
     */
    json_t *iter = treedb_list_nodes(
        priv->tranger,
        priv->treedb_name,
        topic_name,
        json_incref(jn_filter),
        0
    );

    if(json_array_size(iter)==0 && include_instances) {
        /*
         *  Search in instances
         */
        json_decref(iter);
        iter = treedb_list_instances(
            priv->tranger,
            priv->treedb_name,
            topic_name,
            "",
            json_incref(jn_filter),
            0
        );
    }

    json_int_t matched = (json_int_t)json_array_size(iter);
    if(total_rows) {
        *total_rows = matched;
    }
    json_int_t first = 1;
    json_int_t last = matched;
    if(limit > 0) {
        first = from;
        last = (limit > matched || from > matched - limit + 1)? matched : from + limit - 1;
    }

    json_t *list = json_array();
    for(json_int_t i = first; i <= last; i++) {
        json_array_append_new(
            list,
            node_collapsed_view( // TODO añade opción "expand"
                priv->tranger,
                json_array_get(iter, (size_t)(i - 1)),
                json_incref(jn_options)
            )
        );
    }
    json_decref(iter);

    JSON_DECREF(jn_filter)
    JSON_DECREF(jn_options)

    return list;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int treedb_callback(
    void *user_data,
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name,
    const char *operation,  // EV_TREEDB_NODE_CREATED,
                            // EV_TREEDB_NODE_UPDATED,
                            // EV_TREEDB_NODE_DELETED,
                            // EV_TREEDB_NODE_LINKED,
                            // EV_TREEDB_NODE_UNLINKED
    json_t *node            // owned
)
{
    hgobj gobj = user_data;

    json_t *kw;
    if(operation == EV_TREEDB_NODE_LINKED || operation == EV_TREEDB_NODE_UNLINKED) {
        /*
         *  Link/unlink events: node is a kw with relationship info,
         *  no need to collapse
         */
        json_object_set_new(node, "treedb_name", json_string(treedb_name));
        kw = node; // already owned
    } else {
        json_t *collapse_node = node_collapsed_view( // Return MUST be decref
            tranger,
            node, // not owned
            json_pack("{s:b}",
                "list_dict", 1  // HACK always list_dict
            )
        );

        kw = json_pack("{s:s, s:s, s:o}",
            "treedb_name", treedb_name,
            "topic_name", topic_name,
            "node", collapse_node
        );
        json_decref(node);
    }

    if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
        gobj_trace_json_masked(gobj, kw, "🔝🔝 publish_event %s %s", operation, topic_name);
    }

    gobj_publish_event(gobj, operation, kw);
    return 0;
}

/***************************************************************************
 *  Does this fkey value hold the parent ref?
 *
 *  A fkey travels in the three forms treedb stores and a client sends: one
 *  ref, a list of refs, or an object keyed by ref. The stored form is the
 *  one _link_nodes() writes -- the very string the seed declares -- so this
 *  is a comparison and not a resolution.
 ***************************************************************************/
PRIVATE BOOL value_holds_ref(
    json_t *value,      // NOT owned, may be NULL
    const char *ref
)
{
    if(!value) {
        return FALSE;
    }

    switch(json_typeof(value)) { // json_typeof PROTECTED
    case JSON_STRING:
        return strcmp(json_string_value(value), ref)==0? TRUE: FALSE;
    case JSON_ARRAY:
        {
            int idx; json_t *v;
            json_array_foreach(value, idx, v) {
                if(json_is_string(v) && strcmp(json_string_value(v), ref)==0) {
                    return TRUE;
                }
            }
        }
        return FALSE;
    case JSON_OBJECT:
        return json_object_get(value, ref)? TRUE: FALSE;
    default:
        return FALSE;
    }
}

/***************************************************************************
 *  Does this fkey value hold a parent that is not one of `refs`? Asked for a
 *  single-valued column: that parent takes the place of the declared one.
 ***************************************************************************/
PRIVATE BOOL value_holds_another_ref(
    hgobj gobj,
    json_t *value,      // NOT owned, may be NULL
    json_t *refs        // NOT owned, a list of strings
)
{
    if(json_is_array(value)) {
        int idx; json_t *v;
        json_array_foreach(value, idx, v) {
            const char *ref = json_string_value(v);
            if(!ref || (*ref && !json_str_in_list(gobj, refs, ref, FALSE))) {
                return TRUE;
            }
        }
    } else if(json_is_object(value)) {
        const char *ref; json_t *v;
        json_object_foreach(value, ref, v) {
            if(!json_str_in_list(gobj, refs, ref, FALSE)) {
                return TRUE;
            }
        }
    }
    return FALSE;
}

/***************************************************************************
 *  The parent refs a seed declares in one fkey column, as a list.
 ***************************************************************************/
PRIVATE json_t *seed_declared_refs( // Return MUST be decref
    json_t *declared    // NOT owned, the seed's fkey value, may be NULL
)
{
    json_t *refs = json_array();
    if(!declared) {
        return refs;
    }

    switch(json_typeof(declared)) { // json_typeof PROTECTED
    case JSON_STRING:
        json_array_append(refs, declared);
        break;
    case JSON_ARRAY:
        {
            int i; json_t *v;
            json_array_foreach(declared, i, v) {
                if(json_is_string(v)) {
                    json_array_append(refs, v);
                }
            }
        }
        break;
    case JSON_OBJECT:
        {
            const char *k; json_t *v;
            json_object_foreach(declared, k, v) {
                json_array_append_new(refs, json_string(k));
            }
        }
        break;
    default:
        break;
    }
    return refs;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE BOOL is_file_col(hgobj gobj, const char *topic_name, const char *col)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *flag = KWID_GET_BY_KEYS(gobj,
        priv->tranger,
        0,
        "topics", topic_name, "cols", col, "flag"
    );
    if(!flag || !kw_has_word(gobj, flag, "file", 0)) {
        return FALSE;
    }
    return TRUE;
}

PRIVATE BOOL is_fkey_col(hgobj gobj, const char *topic_name, const char *col)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *flag = KWID_GET_BY_KEYS(gobj,
        priv->tranger,
        0,
        "topics", topic_name, "cols", col, "flag"
    );
    if(!flag || !kw_has_word(gobj, flag, "fkey", 0)) {
        return FALSE;
    }
    return TRUE;
}

/***************************************************************************
 *  The record initial_load declares for (topic, id), or NULL.
 ***************************************************************************/
PRIVATE json_t *find_seed_record( // Return is NOT YOURS
    hgobj gobj,
    const char *topic_name,
    const char *id
)
{
    json_t *initial_load = gobj_read_json_attr(gobj, "initial_load");
    json_t *records = json_object_get(initial_load, topic_name);

    int idx; json_t *record;
    json_array_foreach(records, idx, record) {
        /*  Read as a key, with no log: a seed whose id is not a string was
         *  reported by apply_initial_load(), and this runs on every write
         *  of the topic  */
        const char *seed_id = json_string_value(json_object_get(record, "id"));
        if(seed_id && id && strcmp(seed_id, id)==0) {
            return record;
        }
    }
    return NULL;
}

/***************************************************************************
 *  Is `parent_topic^parent_id^hook` a link the seed of (topic, id) declares?
 *
 *  This is what makes a link immutable. Not a flag on the column, which
 *  would freeze that column for every record of the topic; not a bit in
 *  the record's metadata, which has one bit and not a list of refs; but the
 *  declaration itself. A seed record is immutable, and so are the links it
 *  was declared with. The links a person adds to it afterwards are not.
 ***************************************************************************/
PRIVATE BOOL seed_declares_link(
    hgobj gobj,
    const char *topic_name,
    const char *id,
    const char *ref
)
{
    json_t *record = find_seed_record(gobj, topic_name, id);
    if(!record) {
        return FALSE;
    }

    const char *col; json_t *declared;
    json_object_foreach(record, col, declared) {
        if(!is_fkey_col(gobj, topic_name, col)) {
            continue;
        }
        if(value_holds_ref(declared, ref)) {
            return TRUE;
        }
    }
    return FALSE;
}

/***************************************************************************
 *  Which seed link of (topic, id) is NOT in kw's fkey columns?
 *
 *  An autolink update replaces the node's links by the ones kw carries, so
 *  a declared ref that kw does not repeat is a link about to be dropped.
 *  So is one that kw repeats beside another parent, in a STRING column: it
 *  has room for one (see seed_link_overwritten_by()).
 *  Writes the first such ref into bf and returns it, or NULL.
 ***************************************************************************/
PRIVATE const char *seed_link_missing_in_kw(
    hgobj gobj,
    const char *topic_name,
    json_t *node,       // NOT owned, pure node
    json_t *kw,         // NOT owned
    BOOL only_file_cols_in_kw,  // a plain update: only the `file` columns it carries move
    char *bf,
    int bfsize
)
{
    json_t *record = find_seed_record(gobj, topic_name, kw_get_str(gobj, node, "id", "", 0));
    if(!record) {
        return NULL;
    }

    const char *col; json_t *declared;
    json_object_foreach(record, col, declared) {
        if(!is_fkey_col(gobj, topic_name, col)) {
            continue;
        }
        if(only_file_cols_in_kw &&
                (!is_file_col(gobj, topic_name, col) || !json_object_get(kw, col))) {
            continue;
        }
        json_t *refs = seed_declared_refs(declared);
        BOOL replaced = json_is_string(json_object_get(node, col)) &&
            value_holds_another_ref(gobj, json_object_get(kw, col), refs);
        int idx; json_t *v;
        json_array_foreach(refs, idx, v) {
            const char *ref = json_string_value(v);
            if(replaced || !value_holds_ref(json_object_get(kw, col), ref)) {
                snprintf(bf, bfsize, "%s", ref);
                JSON_DECREF(refs)
                return bf;
            }
        }
        JSON_DECREF(refs)
    }
    return NULL;
}

/***************************************************************************
 *  Which seed link of the child would this link OVERWRITE?
 *
 *  A link writes the parent ref into ONE column of the child: the one the
 *  parent's hook maps this child topic to. A list column takes the new ref
 *  beside the ones already there and an object column keys it, but a STRING
 *  column has room for one, and _link_nodes() writes it without looking at
 *  what it replaces. So a link to another parent through a single-valued
 *  fkey is the fourth way to cut a link a seed is declared with -- the one
 *  that passes through neither unlink_nodes nor update_node nor delete_node.
 *
 *  The test is the node's stored value and not the schema type, because
 *  that is what _link_nodes() itself branches on.
 *
 *  Writes the ref that would be lost into bf and returns it, or NULL.
 ***************************************************************************/
PRIVATE const char *seed_link_overwritten_by(
    hgobj gobj,
    const char *parent_topic,
    const char *hook,
    const char *child_topic,
    json_t *child_node, // NOT owned, pure node
    const char *new_ref,
    char *bf,
    int bfsize
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *record = find_seed_record(
        gobj, child_topic, kw_get_str(gobj, child_node, "id", "", 0)
    );
    if(!record) {
        return NULL;
    }

    /*
     *  The child's fkey column, resolved the way _link_nodes() resolves it.
     */
    json_t *hook_desc = KWID_GET_BY_KEYS(gobj,
        priv->tranger,
        0,
        "topics", parent_topic, "cols", hook, "hook"
    );
    if(!hook_desc) {
        return NULL; // Reported by treedb_link_nodes
    }
    const char *col = json_string_value(json_object_get(hook_desc, child_topic));
    if(empty_string(col) || !is_fkey_col(gobj, child_topic, col)) {
        return NULL; // Reported by treedb_link_nodes
    }

    if(!json_is_string(kw_get_dict_value(gobj, child_node, col, 0, 0))) {
        return NULL; // Room for more than one: the link adds, it drops nothing
    }

    json_t *refs = seed_declared_refs(json_object_get(record, col));
    int idx; json_t *v;
    json_array_foreach(refs, idx, v) {
        const char *ref = json_string_value(v);
        if(strcmp(ref, new_ref)==0) {
            continue; // The declared link is the very one being written
        }
        snprintf(bf, bfsize, "%s", ref);
        JSON_DECREF(refs)
        return bf;
    }
    JSON_DECREF(refs)

    return NULL;
}

/***************************************************************************
 *  Does some seed hang from (parent_topic, parent_id)?
 *
 *  Writes the first such seed as "topic^id" into bf and returns it, or
 *  NULL. The seed link lives in the CHILD, but deleting the parent is the
 *  one way to cut it that never passes through unlink_nodes: with force,
 *  treedb_delete_node() unlinks every child itself.
 ***************************************************************************/
PRIVATE const char *seed_hanging_from(
    hgobj gobj,
    const char *parent_topic,
    const char *parent_id,
    char *bf,
    int bfsize
)
{
    json_t *initial_load = gobj_read_json_attr(gobj, "initial_load");

    const char *topic_name; json_t *records;
    json_object_foreach(initial_load, topic_name, records) {
        int idx; json_t *record;
        json_array_foreach(records, idx, record) {
            const char *col; json_t *declared;
            json_object_foreach(record, col, declared) {
                if(!is_fkey_col(gobj, topic_name, col)) {
                    continue;
                }
                json_t *refs = seed_declared_refs(declared);
                int i; json_t *v;
                json_array_foreach(refs, i, v) {
                    char ref_topic[NAME_MAX];
                    char ref_id[NAME_MAX];
                    if(seed_ref_fault(gobj, json_string_value(v), NULL) ||
                        !decode_parent_ref(
                            json_string_value(v),
                            ref_topic, sizeof(ref_topic),
                            ref_id, sizeof(ref_id),
                            0, 0
                        )) {
                        continue; // Reported by apply_initial_load, with no log here
                    }
                    if(strcmp(ref_topic, parent_topic)==0 && strcmp(ref_id, parent_id)==0) {
                        const char *seed_id = json_string_value(json_object_get(record, "id"));
                        snprintf(bf, bfsize, "%s^%s",
                            topic_name, seed_id? seed_id : ""
                        );
                        JSON_DECREF(refs)
                        return bf;
                    }
                }
                JSON_DECREF(refs)
            }
        }
    }
    return NULL;
}

/***************************************************************************
 *  The record kw that the treedb may change: a kw that carries a binary
 *  field and that others hold too becomes a twin of its own (its top
 *  level copied, the binary increfed, kw_twin()), and the kw received is
 *  released. One held by this call alone is changed in place, as always.
 *
 *  treedb_store_files() takes the record's `gbuffer` -- it removes the
 *  key and decrefs the gbuffer once -- because the treedb releases a
 *  record with json_decref(). On a kw shared by kw_incref() (an event's,
 *  held by every layer that published it) the key went from under the
 *  other holders, and their kw_decref() found no gbuffer to release: one
 *  gbuffer leaked per holder. An MQTT CONNECT with a will lost its payload
 *  that way, every time.
 ***************************************************************************/
PRIVATE json_t *kw_of_its_own(hgobj gobj, json_t *kw)
{
    if(!json_object_get(kw, "gbuffer") || kw->refcount <= 1) {
        return kw;  // no binary field, or nobody else holds the kw
    }
    json_t *twin = kw_twin(gobj, kw);
    if(!twin) {
        return kw;  // Error already logged; the kw as it came
    }
    KW_DECREF(kw)
    return twin;
}

/***************************************************************************
 *  The seed record without its fkey columns: the node to create in the
 *  first pass, before any end of a link is known to exist.
 ***************************************************************************/
PRIVATE json_t *seed_record_without_links( // Return MUST be decref
    hgobj gobj,
    const char *topic_name,
    json_t *record      // NOT owned, the declared seed
)
{
    json_t *bare = json_deep_copy(record);

    void *tmp; const char *col; json_t *v;
    json_object_foreach_safe(bare, tmp, col, v) {
        if(is_fkey_col(gobj, topic_name, col)) {
            json_object_del(bare, col);
        }
    }
    return bare;
}

/***************************************************************************
 *  What a parent ref a seed declares must be before anything reads it, a
 *  check that logs nothing: "topic^id^hook", three parts none empty, each
 *  one shorter than NAME_MAX (what decode_parent_ref() copies it into), the
 *  topic a topic of this treedb, and the hook a hook of that topic that
 *  takes `child_topic` (NULL: not asked). NULL when it can be linked, else
 *  why.
 ***************************************************************************/
PRIVATE const char *seed_ref_fault(
    hgobj gobj,
    const char *ref,
    const char *child_topic
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(empty_string(ref)) {
        return "an empty ref";
    }
    const char *first = strchr(ref, '^');
    const char *last = strrchr(ref, '^');
    if(!first || first == last || strchr(first + 1, '^') != last) {
        return "not three parts (topic^id^hook)";
    }
    size_t ln_topic = (size_t)(first - ref);
    size_t ln_id = (size_t)(last - first - 1);
    size_t ln_hook = strlen(last + 1);
    if(ln_topic == 0 || ln_topic >= NAME_MAX || ln_id == 0 || ln_id >= NAME_MAX ||
            ln_hook == 0 || ln_hook >= NAME_MAX) {
        return "a part empty or too long";
    }
    char topic_name[NAME_MAX];
    memcpy(topic_name, ref, ln_topic);
    topic_name[ln_topic] = 0;
    const char *hook = last + 1;
    if(!tranger2_name_is_identifier(topic_name) || !treedb_col_name_is_identifier(hook)) {
        return "a name breaks the name rule";
    }
    if(!treedb_is_treedbs_topic(priv->tranger, priv->treedb_name, topic_name)) {
        return "its topic is not a topic of the treedb";
    }
    if(child_topic) {
        /*  As refuse_peer_hook_without_child_topic() reads it: the cols of
         *  a topic are a dict or a list of them  */
        json_t *child_field = KWID_GET_BY_KEYS(gobj, priv->tranger, 0,
            "topics", topic_name, "cols", hook, "hook", child_topic
        );
        if(!json_is_string(child_field)) {
            return "its hook is not a hook of that topic that links the seed's topic";
        }
    }
    return NULL;
}

/***************************************************************************
 *  Write the links a seed declares and does not have.
 *
 *  Serves both a seed just created, which has none of them yet, and a seed
 *  that was there and lost one: a scope is a LINK, and a link can be cut
 *  from more places than a record can be deleted from. What the guards in
 *  unlink_nodes, update_node and delete_node refuse, this repairs on start.
 *
 *  It links, it never re-writes: an autolink over an existing node replaces
 *  its links by the ones the record names (treedb_replace_links()), which
 *  would drop every link the seed does NOT declare -- the links a person
 *  added on purpose.
 ***************************************************************************/
PRIVATE int write_seed_links(
    hgobj gobj,
    const char *topic_name,
    json_t *record,     // NOT owned, the declared seed
    json_t *node        // NOT owned, pure node
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *col;
    json_t *declared;
    json_object_foreach(record, col, declared) {
        if(!is_fkey_col(gobj, topic_name, col)) {
            continue;
        }

        json_t *refs = seed_declared_refs(declared);
        int idx; json_t *v;
        json_array_foreach(refs, idx, v) {
            const char *ref = json_string_value(v);
            if(value_holds_ref(kw_get_dict_value(gobj, node, col, 0, 0), ref)) {
                continue;
            }

            /*
             *  The ref is asked first, with no log of its own: the ref of a
             *  peer's seed went to decode_parent_ref(), treedb_get_node()
             *  and treedb_link_nodes(), each one an ERROR for what it did
             *  not like, inside the peer's window too
             */
            char parent_topic[NAME_MAX];
            char parent_id[NAME_MAX];
            char hook_name[NAME_MAX];
            const char *why = seed_ref_fault(gobj, ref, topic_name);
            if(why || !decode_parent_ref(
                ref,
                parent_topic, sizeof(parent_topic),
                parent_id, sizeof(parent_id),
                hook_name, sizeof(hook_name)
            )) {
                log_data_fault(gobj, LOG_OPT_TRACE_STACK,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_TREEDB,
                    "msg",          "%s", "initial_load: bad parent ref",
                    "why",          "%s", why? why : "",
                    "treedb_name",  "%s", priv->treedb_name,
                    "topic_name",   "%s", topic_name,
                    "col",          "%s", col,
                    "ref",          "%.128s", ref,
                    NULL
                );
                continue;
            }

            json_t *parent = treedb_get_node(
                priv->tranger,
                priv->treedb_name,
                parent_topic,
                parent_id
            );
            if(!parent) {
                log_data_fault(gobj, LOG_OPT_TRACE_STACK,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_TREEDB,
                    "msg",          "%s", "initial_load: parent of a seed link not found",
                    "hint",         "%s", "a node a seed hangs from must be a seed too: declare it in initial_load",
                    "treedb_name",  "%s", priv->treedb_name,
                    "topic_name",   "%s", topic_name,
                    "ref",          "%s", ref,
                    NULL
                );
                continue;
            }

            if(treedb_link_nodes(priv->tranger, hook_name, parent, node)<0) {
                // Error already logged
                continue;
            }

            gobj_log_info(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "initial_load: seed link written",
                "treedb_name",  "%s", priv->treedb_name,
                "topic_name",   "%s", topic_name,
                "id",           "%s", kw_get_str(gobj, node, "id", "", 0),
                "ref",          "%s", ref,
                NULL
            );
        }

        JSON_DECREF(refs)
    }

    return 0;
}

/***************************************************************************
 *  Create what the configuration declares and make it undeletable.
 *
 *  The records a system cannot come up without -- the root role, the admin
 *  account, the country a scope hangs from -- do not belong in a batch that
 *  somebody remembers to run: a batch writes them once, and the day one is
 *  deleted the system is up, answering, and showing nothing. Declared here
 *  they are re-created on every start and marked immutable, so deleting one
 *  is refused, and so is cutting a link they were declared with.
 *
 *  Two passes, the way treedb_open_db() brings a store up from disk: first
 *  every record, then every link. A link needs both of its ends to exist,
 *  and the seed of a child may well be declared before the seed of its
 *  parent -- the order of the topics in initial_load must not matter.
 *
 *  Idempotent by construction: a record already present is never rewritten,
 *  only its declared links are checked and its immutable mark re-asserted.
 *
 *  The seeds are the data of whoever opened the treedb: what they get wrong
 *  (a topic the treedb has not, a record without id, a ref that names no
 *  parent) is a WARNING inside the window of a peer's data -- C_TREEDB
 *  opens it around an external open-treedb -- and an
 *  ERROR for a C caller.
 ***************************************************************************/
PRIVATE int apply_initial_load(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *initial_load = gobj_read_json_attr(gobj, "initial_load");
    if(json_object_size(initial_load)==0) {
        return 0;
    }

    /*------------------------------------------------*
     *  First pass: the records, without their links
     *------------------------------------------------*/
    const char *topic_name;
    json_t *topic_records;
    json_object_foreach(initial_load, topic_name, topic_records) {
        if(!treedb_is_treedbs_topic(priv->tranger, priv->treedb_name, topic_name)) {
            log_data_fault(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "initial_load: topic not found in treedb",
                "treedb_name",  "%s", priv->treedb_name,
                "topic_name",   "%s", topic_name,
                NULL
            );
            continue;
        }
        if(!json_is_array(topic_records)) {
            log_data_fault(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "initial_load: the seeds of a topic must be a list of records",
                "treedb_name",  "%s", priv->treedb_name,
                "topic_name",   "%s", topic_name,
                NULL
            );
            continue;
        }

        int idx; json_t *record;
        json_array_foreach(topic_records, idx, record) {
            const char *id = json_string_value(json_object_get(record, "id"));
            if(empty_string(id)) {
                log_data_fault(gobj, LOG_OPT_TRACE_STACK,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_TREEDB,
                    "msg",          "%s", "initial_load: record without id",
                    "treedb_name",  "%s", priv->treedb_name,
                    "topic_name",   "%s", topic_name,
                    NULL
                );
                continue;
            }

            json_t *node = treedb_get_node( // Return is NOT YOURS
                priv->tranger,
                priv->treedb_name,
                topic_name,
                id
            );
            if(!node) {
                node = treedb_create_node( // Return is NOT YOURS
                    priv->tranger,
                    priv->treedb_name,
                    topic_name,
                    seed_record_without_links(gobj, topic_name, record)
                );
                if(!node) {
                    // Error already logged
                    continue;
                }

                gobj_log_info(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_TREEDB,
                    "msg",          "%s", "initial_load: seed record created",
                    "treedb_name",  "%s", priv->treedb_name,
                    "topic_name",   "%s", topic_name,
                    "id",           "%s", id,
                    NULL
                );
            }

            if(!kw_get_bool(gobj, node, "__md_treedb__`immutable", 0, 0)) {
                if(treedb_set_node_immutable(priv->tranger, node, TRUE)<0) {
                    // Error already logged
                }
            }
        }
    }

    /*------------------------------------------------*
     *  Second pass: the links, now that both ends
     *  of each one exist
     *------------------------------------------------*/
    json_object_foreach(initial_load, topic_name, topic_records) {
        if(!treedb_is_treedbs_topic(priv->tranger, priv->treedb_name, topic_name)) {
            continue; // Error already logged, first pass
        }

        int idx; json_t *record;
        json_array_foreach(topic_records, idx, record) {
            const char *id = json_string_value(json_object_get(record, "id"));
            if(empty_string(id)) {
                continue; // Error already logged, first pass
            }

            json_t *node = treedb_get_node( // Return is NOT YOURS
                priv->tranger,
                priv->treedb_name,
                topic_name,
                id
            );
            if(!node) {
                continue; // Error already logged, first pass
            }

            write_seed_links(gobj, topic_name, record, node);
        }
    }

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *fetch_node(
    hgobj gobj,
    const char *topic_name,
    json_t *kw  // NOT owned, 'id' and pkey2s fields are used to find the node
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *id = kw_get_str(gobj, kw, "id", 0, 0);
    if(!id) {
        // Silence
        return 0;
    }

    json_t *jn_filter = treedb_topic_pkey2s_filter(
        priv->tranger,
        topic_name,
        kw, // NO owned
        id
    );

    /*
     *  Busca en indice principal
     */
    json_t *node = treedb_get_node(
        priv->tranger,
        priv->treedb_name,
        topic_name,
        id
    );
    if(!node) {
        // Error already logged
        JSON_DECREF(jn_filter);
        return 0;
    }
    if(node && kw_match_simple(node, json_incref(jn_filter))) {
        JSON_DECREF(jn_filter);
        return node;
    }

    json_t *iter_pkey2s = treedb_topic_pkey2s(priv->tranger, topic_name);
    int idx; json_t *jn_pkey2_name;
    json_array_foreach(iter_pkey2s, idx, jn_pkey2_name) {
        const char *pkey2_name = json_string_value(jn_pkey2_name);
        if(empty_string(pkey2_name)) {
            continue;
        }

        // of a peer, and not declared: what is not a string is none, as in the filter
        const char *pkey2_value = json_string_value(json_object_get(kw, pkey2_name));

        node = treedb_get_instance( // WARNING Return is NOT YOURS, pure node
            priv->tranger,
            priv->treedb_name,
            topic_name,
            pkey2_name, // required
            id,         // primary key
            pkey2_value? pkey2_value: ""    // secondary key
        );

        if(node && kw_match_simple(node, json_incref(jn_filter))) {
            break;
        } else {
            node = 0;
        }
    }
    json_decref(iter_pkey2s);

    JSON_DECREF(jn_filter);
    return node;
}

/***************************************************************************
 *  A deep copy of a node -- with the children its hooks hold -- is not the
 *  node of the index, but it carries the node's `pure_node: true`: turn it
 *  off in every __md_treedb__ of the copy, or a pure_node guard (save, link,
 *  delete...) would take the copy for the node. Same rule as
 *  node_collapsed_view() in tr_treedb.
 ***************************************************************************/
PRIVATE void mark_copy_not_pure(json_t *jn)
{
    if(json_is_object(jn)) {
        const char *key; json_t *value;
        json_object_foreach(jn, key, value) {
            if(strcmp(key, "__md_treedb__")==0) {
                if(json_is_object(value)) {
                    json_object_set_new(value, "pure_node", json_false());
                }
                continue;
            }
            mark_copy_not_pure(value);
        }
    } else if(json_is_array(jn)) {
        size_t idx; json_t *value;
        json_array_foreach(jn, idx, value) {
            mark_copy_not_pure(value);
        }
    }
}

/***************************************************************************
 *  A hook, an fkey or a parent ref named by a command is a PEER's data: one
 *  that breaks the name rule is a warning and a refusal here, not the error
 *  with which treedb refuses it. TRUE = refused.
 ***************************************************************************/
PRIVATE BOOL refuse_peer_col_name(
    hgobj gobj,
    const char *what,
    const char *name
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(treedb_col_name_is_identifier(name)) {
        return FALSE;
    }
    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PARAMETER,
        "msg",          "%s", "column name breaks the name rule (empty or '`'), refused",
        "treedb_name",  "%s", priv->treedb_name,
        "what",         "%s", what,
        "name",         "%.64s", name?name:"",
        NULL
    );
    return TRUE;
}

/***************************************************************************
 *  A topic named by a command that is not one of this treedb (unknown, or a
 *  name that breaks the topic rule) is the peer's data: a warning and a
 *  refusal, the same for every command. The methods below
 *  log an ERROR for it: for a C caller it is a broken contract. TRUE =
 *  refused.
 ***************************************************************************/
PRIVATE BOOL refuse_peer_topic_name(
    hgobj gobj,
    const char *topic_name
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(tranger2_name_is_identifier(topic_name) &&
            treedb_is_treedbs_topic(priv->tranger, priv->treedb_name, topic_name)) {
        return FALSE;
    }
    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PARAMETER,
        "msg",          "%s", "topic not found, refused",
        "treedb_name",  "%s", priv->treedb_name,
        "topic_name",   "%.64s", topic_name?topic_name:"",
        NULL
    );
    return TRUE;
}

/***************************************************************************
 *  A row of __snaps__ is not data, it is the state of the treedb: its id
 *  IS the tag the records of the snap carry (the 16 bits of user_flag),
 *  and its `active` says which records the next open loads. The snap
 *  commands write it and keep those rules (shoot-snap, activate-snap,
 *  deactivate-snap, remove-snap); export-db leaves the topic out. A
 *  generic write of it is the peer's data: a warning and a refusal. Up to
 *  7.33.0 create-node, update-node and import-db wrote it as any other
 *  topic, with `create` or `update` alone: a row created `active` whose
 *  tag no record carries left every topic empty at the next start, and a
 *  numeric id past 0xFFFE raised the counter of the ids for good, so every
 *  later shoot-snap ended in the critical "rowid for tag too big".
 *  delete-node on it is remove-snap by id: see cmd_delete_node. A C caller
 *  of the methods is not asked. TRUE = refused.
 ***************************************************************************/
PRIVATE BOOL refuse_peer_write_of_snaps(
    hgobj gobj,
    const char *command,
    const char *topic_name
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(strcmp(topic_name, "__snaps__")!=0) {
        return FALSE;
    }
    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PARAMETER,
        "msg",          "%s", "__snaps__ is written by the snap commands only, refused",
        "treedb_name",  "%s", priv->treedb_name,
        "command",      "%s", command,
        NULL
    );
    return TRUE;
}

/***************************************************************************
 *  A hook or a link (fkey) a command names must be a column of the topic
 *  with that flag: the peer's data, a warning and a refusal before the
 *  treedb logs its ERROR ("hook not found", "not a fkey"). TRUE = refused.
 ***************************************************************************/
PRIVATE BOOL refuse_peer_col_without_flag(
    hgobj gobj,
    const char *topic_name,
    const char *what,
    const char *name,
    const char *flag
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *col_flag = KWID_GET_BY_KEYS(gobj, priv->tranger, 0,
        "topics", topic_name, "cols", name, "flag"
    );
    if(col_flag && kw_has_word(gobj, col_flag, flag, 0)) {
        return FALSE;
    }
    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PARAMETER,
        "msg",          "%s", "not a column of the topic with that flag, refused",
        "treedb_name",  "%s", priv->treedb_name,
        "topic_name",   "%.64s", topic_name? topic_name : "",
        "what",         "%s", what,
        "name",         "%.64s", name? name : "",
        "flag",         "%s", flag,
        NULL
    );
    return TRUE;
}

/***************************************************************************
 *  The hook a link or an unlink names must take the CHILD's topic in its
 *  map ('hook': {'<child topic>': '<child field>'}): the peer's data, a
 *  warning and a refusal before the treedb logs its ERROR ("Topic child not
 *  defined in hook desc links"). TRUE = refused.
 ***************************************************************************/
PRIVATE BOOL refuse_peer_hook_without_child_topic(
    hgobj gobj,
    const char *parent_topic_name,
    const char *hook_name,
    const char *child_topic_name
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *child_field = KWID_GET_BY_KEYS(gobj, priv->tranger, 0,
        "topics", parent_topic_name, "cols", hook_name, "hook", child_topic_name
    );
    if(json_is_string(child_field)) {
        return FALSE;
    }
    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PARAMETER,
        "msg",          "%s", "the hook does not link that topic, refused",
        "treedb_name",  "%s", priv->treedb_name,
        "topic_name",   "%s", parent_topic_name,
        "hook",         "%.64s", hook_name,
        "child_topic",  "%s", child_topic_name,
        NULL
    );
    return TRUE;
}

/***************************************************************************
 *  The record a create, an update or a delete hands over is the peer's: a
 *  dict, and its `id`, when it has one, a string. Anything else was read
 *  further down as a path holding the wrong type -- an ERROR with a stack
 *  and the kw dumped, per read. An absent id --
 *  or a null one, which the readers take as absent -- is left to the treedb:
 *  a uuid, rowid or qualified id is made there. And no string of
 *  it holds a NUL (json_nul_fault(), at any depth): an ievent frame is
 *  decoded with JSON_ALLOW_NUL, and C reads a string up to its NUL -- an id
 *  "dx\u0000evil" was indexed as "dx", which then was "Node already exists",
 *  and an update of "g1" with the id "g1\u0000x" saved that id under the key
 *  "g1". NULL, or why it is refused.
 ***************************************************************************/
PRIVATE const char *refuse_peer_record(
    hgobj gobj,
    const char *topic_name,
    json_t *record
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *why = NULL;
    if(!json_is_object(record)) {
        why = "the record is not a json object";
    } else {
        json_t *jn_id = json_object_get(record, "id");
        if(jn_id && !json_is_string(jn_id) && !json_is_null(jn_id)) {
            why = "the record id is not a string";
        } else {
            why = json_nul_fault(record);
        }
    }
    if(!why) {
        return NULL;
    }
    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PARAMETER,
        "msg",          "%s", "record of a wrong shape, refused",
        "why",          "%s", why,
        "treedb_name",  "%s", priv->treedb_name,
        "topic_name",   "%s", topic_name,
        NULL
    );
    return why;
}

/***************************************************************************
 *  The filter a command hands over is the PEER's, and it matches by
 *  equality: on a column flagged 'hidden' it says what the view masks, a
 *  guess a time. A warning and a refusal, whatever the permissions of the
 *  caller. `topic_name` NULL: the filter of `children` and `jtree`, matched
 *  by kw_match_simple() on each child as the treedb holds it, where a key
 *  is a path and a hook holds the child's own children ("hook`<id>`col"
 *  reads a column of another node, of another topic). Every segment of it
 *  is checked against every topic of this treedb. The response when
 *  refused (kw owned), or NULL.
 ***************************************************************************/
PRIVATE json_t *refuse_peer_filter_on_hidden_col(
    hgobj gobj,
    const char *topic_name,
    json_t *jn_filter,  // NOT owned
    json_t *kw          // owned only when refused
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!jn_filter) {
        return NULL;
    }

    char hidden_topic[NAME_MAX] = "";
    const char *key = NULL;
    if(topic_name) {
        key = treedb_filter_hidden_col(priv->tranger, topic_name, jn_filter, FALSE);
        snprintf(hidden_topic, sizeof(hidden_topic), "%s", topic_name);
    } else {
        json_t *topics = treedb_topics(priv->tranger, priv->treedb_name, NULL);
        int idx; json_t *jn_topic_name;
        json_array_foreach(topics, idx, jn_topic_name) {
            const char *name = json_string_value(jn_topic_name);
            key = treedb_filter_hidden_col(priv->tranger, name, jn_filter, TRUE);
            if(key) {
                snprintf(hidden_topic, sizeof(hidden_topic), "%s", name);
                break;
            }
        }
        JSON_DECREF(topics)
    }
    if(!key) {
        return NULL;
    }

    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PARAMETER,
        "msg",          "%s", "filter on a hidden column, refused",
        "treedb_name",  "%s", priv->treedb_name,
        "topic_name",   "%s", hidden_topic,
        "key",          "%.64s", key,
        NULL
    );
    return msg_iev_build_response(
        gobj,
        -1,
        json_sprintf("%s: The filter reads a hidden column of topic '%s': '%.*s'",
            gobj_yuno_role_plus_name(), hidden_topic, utf8_prefix_len(key, 64), key),
        0,
        0,
        kw  // owned
    );
}

/***************************************************************************
 *  The columns flagged 'hidden' that `record` holds, a record or a view of
 *  a node of `topic_name`, set to null: what node_collapsed_view() answers
 *  for them. A topic the tranger does not hold has none.
 ***************************************************************************/
PRIVATE void mask_hidden_cols(
    hgobj gobj,
    const char *topic_name,
    json_t *record      // NOT owned
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!json_is_object(record) ||
            !json_object_get(json_object_get(priv->tranger, "topics"), topic_name)) {
        return;
    }
    json_t *cols = tranger2_dict_topic_desc_cols(priv->tranger, topic_name);
    const char *col_name; json_t *col;
    json_object_foreach(cols, col_name, col) {
        if(json_object_get(record, col_name) &&
                kw_has_word(gobj, json_object_get(col, "flag"), "hidden", 0)) {
            json_object_set_new(record, col_name, json_null());
        }
    }
    JSON_DECREF(cols)
}

/***************************************************************************
 *  "topic^id^hook": the topic follows the topic rule and the hook the
 *  column rule; the id is data (up to the last '^'). TRUE = refused.
 ***************************************************************************/
PRIVATE BOOL refuse_peer_parent_ref(
    hgobj gobj,
    const char *parent_ref
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *first = strchr(parent_ref, '^');
    const char *last = strrchr(parent_ref, '^');
    BOOL ok = (first && first != last && strchr(first + 1, '^') == last);   // exactly two
    const char *why = ok? "" : "not three parts";

    char topic_name[NAME_MAX];
    if(ok) {
        /*  Three parts, none empty, each one fitting what decode_parent_ref()
         *  copies it into (NAME_MAX): else it logs an ERROR with the whole
         *  ref, a peer's data.  */
        size_t ln_topic = (size_t)(first - parent_ref);
        size_t ln_id = (size_t)(last - first - 1);
        size_t ln_hook = strlen(last + 1);
        ok = ln_topic > 0 && ln_topic < NAME_MAX &&
             ln_id > 0 && ln_id < NAME_MAX &&
             ln_hook > 0 && ln_hook < NAME_MAX;
        if(!ok) {
            why = "a part empty or too long";
        } else {
            memcpy(topic_name, parent_ref, ln_topic);
            topic_name[ln_topic] = 0;
            ok = tranger2_name_is_identifier(topic_name) &&
                 treedb_col_name_is_identifier(last + 1);
            if(!ok) {
                why = "a name breaks the name rule";
            }
        }
    }
    if(ok) {
        return FALSE;
    }
    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PARAMETER,
        "msg",          "%s", "parent ref must be topic^id^hook, with names of the name rule; refused",
        "why",          "%s", why,
        "treedb_name",  "%s", priv->treedb_name,
        "parent_ref",   "%.128s", parent_ref,
        NULL
    );
    return TRUE;
}

/***************************************************************************
 *  The child ref of link-nodes and unlink-nodes, "child_topic_name^child_id":
 *  the topic is up to the FIRST '^' (a topic name has none), and the id is
 *  ALL the rest. A child id is never written into a ref the treedb keeps
 *  (only the child's fkey is, naming its parent), so a topic without hooks
 *  holds ids with '^' or of RECORD_KEY_VALUE_MAX - 1 bytes (an MQTT client
 *  id), and the treedb lists them (`refs`) as "topic^id" as they are.
 *  decode_child_ref() refused such a ref (more than one '^', or an id of
 *  NAME_MAX bytes), so those children could be listed and never linked or
 *  unlinked by name. FALSE (logged) when the topic or the id is empty or
 *  does not fit.
 ***************************************************************************/
PRIVATE BOOL split_child_ref(
    hgobj gobj,
    const char *child_ref,
    char *topic_name, size_t topic_name_size,
    char *id, size_t id_size
)
{
    *topic_name = 0;
    *id = 0;

    const char *sep = child_ref? strchr(child_ref, '^') : NULL;
    size_t topic_len = sep? (size_t)(sep - child_ref) : 0;
    const char *child_id = sep? sep + 1 : "";
    if(!sep || topic_len == 0 || topic_len >= topic_name_size ||
            empty_string(child_id) || strlen(child_id) >= id_size) {
        /*  A command's child_ref is the peer's data: a warning, capped.  */
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Wrong child reference: must be \"child_topic_name^child_id\", neither empty, the id of RECORD_KEY_VALUE_MAX - 1 bytes at most",
            "child_ref",    "%.128s", child_ref? child_ref : "",
            NULL
        );
        return FALSE;
    }

    snprintf(topic_name, topic_name_size, "%.*s", (int)topic_len, child_ref);
    snprintf(id, id_size, "%s", child_id);
    return TRUE;
}

/***************************************************************************
 *  The columns flagged `hidden` of the topics that export-db writes,
 *  {"topic": ["col", ...]}: the export has a null in each one, because its
 *  nodes are views
 ***************************************************************************/
PRIVATE json_t *hidden_columns(hgobj gobj, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_hidden = json_object();
    json_t *topics_list = gobj_treedb_topics(gobj, priv->treedb_name, 0, src);
    int idx; json_t *jn_topic_name;
    json_array_foreach(topics_list, idx, jn_topic_name) {
        const char *topic_name = json_string_value(jn_topic_name);
        json_t *cols = tranger2_dict_topic_desc_cols(priv->tranger, topic_name);
        json_t *jn_cols = json_array();
        const char *col_name; json_t *col;
        json_object_foreach(cols, col_name, col) {
            if(kw_has_word(gobj, json_object_get(col, "flag"), "hidden", 0)) {
                json_array_append_new(jn_cols, json_string(col_name));
            }
        }
        JSON_DECREF(cols)
        if(json_array_size(jn_cols) > 0) {
            json_object_set_new(jn_hidden, topic_name, jn_cols);
        } else {
            JSON_DECREF(jn_cols)
        }
    }
    JSON_DECREF(topics_list)
    return jn_hidden;
}

/***************************************************************************
 *  The export is written in a file of its own beside `path`, that takes its
 *  name when it is whole and in the disk: a failure, or a power cut, leaves
 *  the export that was there. Up to 7.44.5 `overwrite` wrote over it. The
 *  name of that file is one for each yuno and treedb: what a stop in the
 *  middle leaves is written over by the next export.
 ***************************************************************************/
PRIVATE int export_treedb(
    hgobj gobj,
    const char *path,
    BOOL with_metadata,
    BOOL without_rowid,
    hgobj src
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_db = json_object();

    json_t *topics_list = gobj_treedb_topics(
        gobj,
        priv->treedb_name,
        0,
        src
    );
    int idx; json_t *jn_topic_name;
    json_array_foreach(topics_list, idx, jn_topic_name) {
        const char *topic_name = json_string_value(jn_topic_name);
        if(strcmp(topic_name, "__snaps__")==0) {
            continue;
        }
        json_t *nodes = gobj_list_nodes( // Return MUST be decref
            gobj,
            topic_name,
            0,
            json_pack("{s:b, s:b}",
                "with_metadata", with_metadata,
                "without_rowid", without_rowid
            ),
            src
        );
        if(!nodes) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "Cannot export the treedb, a topic cannot be listed",
                "treedb_name",  "%s", priv->treedb_name,
                "topic_name",   "%s", topic_name,
                NULL
            );
            json_decref(topics_list);
            json_decref(jn_db);
            return -1;
        }
        json_object_set_new(jn_db, topic_name, nodes);
    }

    json_decref(topics_list);

    /*
     *  For the user and the group only, as a log: the nodes can hold credentials
     */
    char dir[PATH_MAX];
    char name[NAME_MAX];
    char path_new[PATH_MAX];
    snprintf(dir, sizeof(dir), "%s", path);
    char *slash = strrchr(dir, '/');
    if(slash) {
        *slash = 0;
    }
    int len = snprintf(name, sizeof(name), ".export-db.%s.%s.new",
        gobj_yuno_role_plus_name(), priv->treedb_name
    );
    if(len < 0 || (size_t)len >= sizeof(name)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Cannot export the treedb, the name of its file is too long",
            "treedb_name",  "%s", priv->treedb_name,
            NULL
        );
        json_decref(jn_db);
        return -1;
    }
    if(!build_path(path_new, sizeof(path_new), dir, name, NULL)) {
        json_decref(jn_db);
        return -1;  // Error already logged
    }
    int ret = -1;
    int err = 0;
    unlink(path_new);   // of an export that did not end, or a link that somebody left
    int fd = newfile(path_new, yuneta_rpermission() & ~S_IRWXO, FALSE);    // O_EXCL: it follows no link
    FILE *file = fd < 0? NULL : fdopen(fd, "w");
    if(!file) {
        err = errno;
        if(fd >= 0) {
            close(fd);
            unlink(path_new);
        }
    } else {
        errno = 0;
        if(json_dumpf(jn_db, file, JSON_INDENT(4)) == 0 &&
                fflush(file) == 0 && fsync(fileno(file)) == 0) {
            ret = 0;
        } else {
            err = errno;
        }
        if(fclose(file) != 0 && ret == 0) {
            err = errno;
            ret = -1;
        }
        if(ret == 0 && rename(path_new, path) < 0) {
            err = errno;
            ret = -1;
        }
    }
    if(ret < 0 && file) {
        unlink(path_new);
    }
    json_decref(jn_db);
    if(ret < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot write the export of the treedb",
            "treedb_name",  "%s", priv->treedb_name,
            "path",         "%s", path,
            "errno",        "%d", err,
            "serrno",       "%s", strerror(err),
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
 *  HACK bypass authz control, only internal use
 *
 *  Internal means a gobj of THIS yuno, and the event is not public for that
 *  reason. It was: and C_IEVENT_CLI hands an inter-event from the peer it is
 *  connected to straight to the local service the event names, when that
 *  service declares it public -- so the other end of any outbound session
 *  could write this treedb with no permission asked. gobj_send_event() from
 *  inside the yuno does not look at the flag.
 ***************************************************************************/
PRIVATE int ac_treedb_update_node(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    /*
     *  Get parameters
     */
    const char *topic_name = kw_get_str(gobj, kw, "topic_name", "", 0);
    json_t *record = kw_get_dict(gobj, kw, "record", 0, 0);
    json_t *_jn_options = options_of_a_command(gobj, kw); // "create", "auto-link"

    if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
        gobj_trace_json_masked(gobj, kw, "⏩ treedb_update_node topic %s", topic_name);
    }

    /*
     *  The bytes of the 'file' columns, through the event door too: the
     *  kw's one binary field rides at ITS top level, and the record is a
     *  key inside it, so handed nothing the write path met a manifest
     *  that "carries no bytes".
     */
    gbuffer_t *gbuf_files = take_files_gbuffer(gobj, kw);
    json_t *own_record = NULL;
    if(json_is_object(record)) {
        own_record = hand_files_to_record(gobj, kw, record, gbuf_files);   // NULL: logged
    } else {
        GBUFFER_DECREF(gbuf_files)
        own_record = json_incref(record);
    }

    json_t *node = gobj_update_node( // Return is YOURS
        gobj,
        topic_name,
        own_record,
        json_incref(_jn_options),
        src
    );

    if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
        gobj_trace_json_masked(gobj, node, "⏪ treedb_update_node topic %s", topic_name);
    }

    int ret = node? 0 : -1;   // Error already logged when -1
    json_decref(node);

    KW_DECREF(kw)
    return ret;
}

/***************************************************************************
 *                          FSM
 ***************************************************************************/
/*---------------------------------------------*
 *          Global methods table
 *---------------------------------------------*/
PRIVATE const GMETHODS gmt = {
    .mt_create=         mt_create,
    .mt_destroy=        mt_destroy,
    .mt_start=          mt_start,
    .mt_stop=           mt_stop,
    .mt_writing=        mt_writing,
    .mt_trace_on=       mt_trace_on,
    .mt_trace_off=      mt_trace_off,
    .mt_create_node=    mt_create_node,
    .mt_update_node=    mt_update_node,
    .mt_delete_node=    mt_delete_node,
    .mt_link_nodes=     mt_link_nodes,
    .mt_unlink_nodes=   mt_unlink_nodes,
    .mt_topic_jtree=    mt_topic_jtree,
    .mt_get_node=       mt_get_node,
    .mt_list_nodes=     mt_list_nodes,
    .mt_shoot_snap=     mt_shoot_snap,
    .mt_activate_snap=  mt_activate_snap,
    .mt_list_snaps=     mt_list_snaps,
    .mt_treedbs=        mt_treedbs,
    .mt_treedb_topics=  mt_treedb_topics,
    .mt_topic_desc=     mt_topic_desc,
    .mt_topic_links=    mt_topic_links,
    .mt_topic_hooks=    mt_topic_hooks,
    .mt_node_parents=   mt_node_parents,
    .mt_node_children=  mt_node_children,
    .mt_list_instances= mt_list_instances,
    .mt_node_tree=      mt_node_tree,
    .mt_topic_size=     mt_topic_size,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_NODE);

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
        {EV_TREEDB_UPDATE_NODE,   ac_treedb_update_node,      0},
        {0,0,0}
    };
    states_t states[] = {
        {ST_IDLE,       st_idle},
        {0, 0}
    };

    event_type_t event_types[] = {
        {EV_TREEDB_UPDATE_NODE,     0},     // internal only, see ac_treedb_update_node
        {EV_TREEDB_NODE_CREATED,    EVF_PUBLIC_EVENT|EVF_OUTPUT_EVENT|EVF_NO_WARN_SUBS|EVF_AUTHZ_SUBSCRIBE},
        {EV_TREEDB_NODE_UPDATED,    EVF_PUBLIC_EVENT|EVF_OUTPUT_EVENT|EVF_NO_WARN_SUBS|EVF_AUTHZ_SUBSCRIBE},
        {EV_TREEDB_NODE_DELETED,    EVF_PUBLIC_EVENT|EVF_OUTPUT_EVENT|EVF_NO_WARN_SUBS|EVF_AUTHZ_SUBSCRIBE},
        {EV_TREEDB_NODE_LINKED,     EVF_PUBLIC_EVENT|EVF_OUTPUT_EVENT|EVF_NO_WARN_SUBS|EVF_AUTHZ_SUBSCRIBE},
        {EV_TREEDB_NODE_UNLINKED,   EVF_PUBLIC_EVENT|EVF_OUTPUT_EVENT|EVF_NO_WARN_SUBS|EVF_AUTHZ_SUBSCRIBE},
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
        0,  //lmt,
        attrs_table,
        sizeof(PRIVATE_DATA),
        authz_table,  // authz_table,
        command_table,  // command_table,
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
 *              Public access
 ***************************************************************************/
PUBLIC int register_c_node(void)
{
    return create_gclass(C_NODE);
}
