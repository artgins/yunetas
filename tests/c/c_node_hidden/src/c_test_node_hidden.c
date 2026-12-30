/***********************************************************************
 *          C_TEST_NODE_HIDDEN.C
 *
 *          GClass to test that C_NODE answers a column flagged 'hidden'
 *          only to who may read it
 *
 *          A view of a node answers null for a hidden column (the
 *          `credentials` of a user of treedb_authzs). Up to 7.33.0 that
 *          was all: the options of a command are the peer's, so a caller
 *          with `read` sent `show_hidden` and got the column; a filter on
 *          the column answered by equality what the view masked; and
 *          `snap-content` and `print-tranger` never masked it.
 *
 *          Verified here, with a checker that grants by user name:
 *
 *              - every read answers the hidden columns as null;
 *              - `show_hidden` in the options of node, nodes, instances,
 *                children, jtree and create-node asks `update`: -403
 *                without it (a true, a 1 or a "1"), the columns with it;
 *              - a filter that reads a hidden column (its name, a path
 *                into it, inside a list or a `__filter__`) is refused
 *                with a warning, to every user, in nodes, instances,
 *                children and jtree; a filter on another column works;
 *              - the filter of children and jtree is matched as paths on
 *                the child as the treedb holds it, whose hook holds ITS
 *                children: a path through the hook into the hidden column
 *                of another node ("children`acc09`secret", or the same
 *                as nested dicts) is refused too, with the right guess
 *                and with a wrong one;
 *              - the permission comes first: a user without `read` gets
 *                -403 for all of it, and raises no warning;
 *              - snap-content answers the hidden columns of each record
 *                as null;
 *              - print-tranger answers them as null wherever the walk
 *                shows a node (collapsed or expanded, the whole tranger
 *                too), a path that ends in one answers null, and a path
 *                below one is not found;
 *              - a C caller is not asked: gobj_get_node() with
 *                `show_hidden` answers the column, as C_AUTHZ needs to
 *                check a password;
 *              - treedb_filter_hidden_col() names the key that reads a
 *                hidden column, as columns and as paths;
 *              - the treedb publishes its writes, and no event carries a
 *                hidden value;
 *              - a record that was read comes back whole, with its nulls
 *                (update-node, with and without autolink, and import-db
 *                with `overwrite`): the hidden columns keep their values.
 *                Up to 7.44.5 they were written as null: an export and
 *                its import left every user of a store without password.
 *                An empty value of the type does empty the column, and an
 *                import of a new record takes the null as no value;
 *              - a column that is neither persistent nor writable (`live`)
 *                is the yuno's: what create-node, update-node (its option
 *                `volatil` too) and import-db say of it is left out, and a
 *                C caller writes it. One that is writable (`note`) takes
 *                what they say.
 *
 *              - export-db says the hidden columns it did not write, and its
 *                file, imported over the same treedb, loses nothing.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>

#include "c_test_node_hidden.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define TREEDB_NAME "treedb_hidden_test"
#define SECRET_MARK "s3cr3t"    /*  in every hidden value of the fixture  */

/***************************************************************************
 *              Structures
 ***************************************************************************/

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE json_t *cmd_help(hgobj gobj, const char *cmd, json_t *kw, hgobj src);

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
PRIVATE sdata_desc_t pm_help[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "cmd",          0,              0,          "command about you want help."),
SDATAPM (DTP_INTEGER,   "level",        0,              0,          "level of help"),
SDATA_END()
};

PRIVATE const char *a_help[] = {"h", "?", 0};

PRIVATE sdata_desc_t command_table[] = {
/*-CMD---type-----------name----------------alias-------items-------json_fn---------description--*/
SDATACM (DTP_SCHEMA,    "help",             a_help,     pm_help,    cmd_help,       "Command's help"),
SDATA_END()
};

/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type------------name----------------flag----------------default-----description--*/
SDATA (DTP_POINTER,     "user_data",        0,                  0,          "user data"),
SDATA (DTP_POINTER,     "user_data2",       0,                  0,          "more user data"),
SDATA (DTP_POINTER,     "subscriber",       0,                  0,          "subscriber of output-events. Not a child gobj."),
SDATA_END()
};

/*---------------------------------------------*
 *      GClass trace levels
 *---------------------------------------------*/
enum {
    TRACE_MESSAGES  = 0x0001,
};
PRIVATE const trace_level_t s_user_trace_level[16] = {
{"messages",        "Trace messages"},
{0, 0},
};

/*---------------------------------------------*
 *      GClass authz levels
 *---------------------------------------------*/
PRIVATE sdata_desc_t authz_table[] = {
/*-AUTHZ-- type---------name--------------------flag----alias---items---description--*/
SDATA_END()
};

/*---------------------------------------------*
 *      Private data
 *---------------------------------------------*/
typedef struct _PRIVATE_DATA {
    hgobj gobj_node;
    hgobj timer;
    json_t *tranger;
    int events;     /*  EV_TREEDB_NODE_* received  */
} PRIVATE_DATA;

/***************************************************************************
 *  Schema for the test treedb: accounts that hang from accounts, with two
 *  hidden columns, a string and a blob (as the `credentials` of a user and
 *  the `jwt_payload` of an access of treedb_authzs), and a pkey2, so the
 *  topic has instances
 ***************************************************************************/
PRIVATE char schema_hidden_test[] = "\
{                                                                   \n\
    'topics': [                                                     \n\
        {                                                           \n\
            'topic_name': 'accounts',                               \n\
            'pkey': 'id',                                           \n\
            'pkey2s': 'version',                                    \n\
            'system_flag': 'sf_string_key',                         \n\
            'cols': {                                               \n\
                'id': {                                             \n\
                    'header': 'Id',                                 \n\
                    'fillspace': 20,                                \n\
                    'type': 'string',                               \n\
                    'flag': ['persistent','required']               \n\
                },                                                  \n\
                'name': {                                           \n\
                    'header': 'Name',                               \n\
                    'fillspace': 20,                                \n\
                    'type': 'string',                               \n\
                    'flag': ['persistent','writable']               \n\
                },                                                  \n\
                'version': {                                        \n\
                    'header': 'Version',                            \n\
                    'fillspace': 10,                                \n\
                    'type': 'string',                               \n\
                    'flag': ['persistent','writable']               \n\
                },                                                  \n\
                'secret': {                                         \n\
                    'header': 'Secret',                             \n\
                    'fillspace': 20,                                \n\
                    'type': 'string',                               \n\
                    'flag': ['hidden','persistent','writable']      \n\
                },                                                  \n\
                'payload': {                                        \n\
                    'header': 'Payload',                            \n\
                    'fillspace': 20,                                \n\
                    'type': 'blob',                                 \n\
                    'flag': ['hidden','persistent']                 \n\
                },                                                  \n\
                'live': {                                           \n\
                    'header': 'Live',                               \n\
                    'fillspace': 10,                                \n\
                    'type': 'integer',                              \n\
                    'flag': []                                      \n\
                },                                                  \n\
                'note': {                                           \n\
                    'header': 'Note',                               \n\
                    'fillspace': 10,                                \n\
                    'type': 'string',                               \n\
                    'flag': ['writable']                            \n\
                },                                                  \n\
                'children': {                                       \n\
                    'header': 'Children',                           \n\
                    'fillspace': 10,                                \n\
                    'type': 'object',                               \n\
                    'flag': ['hook'],                               \n\
                    'hook': {                                       \n\
                        'accounts': 'parent_id'                     \n\
                    }                                               \n\
                },                                                  \n\
                'parent_id': {                                      \n\
                    'header': 'Parent',                             \n\
                    'fillspace': 10,                                \n\
                    'type': 'string',                               \n\
                    'flag': ['fkey']                                \n\
                }                                                   \n\
            }                                                       \n\
        }                                                           \n\
    ]                                                               \n\
}                                                                   \n\
";

/***************************************************************************
 *              Framework Method Create
 ***************************************************************************/
PRIVATE void mt_create(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *home = getenv("HOME");
    char path_root[PATH_MAX];
    build_path(path_root, sizeof(path_root), home, "tests_yuneta", NULL);
    mkrdir(path_root, 02770);

    char path_database[PATH_MAX];
    build_path(path_database, sizeof(path_database), path_root, "c_node_hidden", NULL);
    rmrdir(path_database);

    json_t *jn_tranger = json_pack("{s:s, s:s, s:b, s:i}",
        "path", path_root,
        "database", "c_node_hidden",
        "master", 1,
        "on_critical_error", LOG_OPT_TRACE_STACK
    );
    priv->tranger = tranger2_startup(0, jn_tranger, 0);

    helper_quote2doublequote(schema_hidden_test);
    json_t *jn_schema = legalstring2json(schema_hidden_test, TRUE);

    json_t *kw_resource = json_pack("{s:I, s:s, s:o, s:i}",
        "tranger", (json_int_t)(uintptr_t)priv->tranger,
        "treedb_name", TREEDB_NAME,
        "treedb_schema", jn_schema,
        "exit_on_error", LOG_OPT_TRACE_STACK
    );

    priv->gobj_node = gobj_create_pure_child(
        "test_node",
        C_NODE,
        kw_resource,
        gobj
    );

    priv->timer = gobj_create_pure_child(gobj_name(gobj), C_TIMER, 0, gobj);
}

/***************************************************************************
 *              Framework Method Start
 ***************************************************************************/
PRIVATE int mt_start(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_start(priv->gobj_node);
    gobj_start(priv->timer);

    return 0;
}

/***************************************************************************
 *              Framework Method Stop
 ***************************************************************************/
PRIVATE int mt_stop(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    clear_timeout(priv->timer);
    gobj_stop(priv->timer);
    gobj_stop(priv->gobj_node);

    return 0;
}

/***************************************************************************
 *              Framework Method Destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->tranger) {
        // NOTE: treedb is already closed by C_NODE's mt_destroy
        tranger2_shutdown(priv->tranger);
        priv->tranger = NULL;
    }
}

/***************************************************************************
 *              Framework Method Play
 ***************************************************************************/
PRIVATE int mt_play(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    set_timeout(priv->timer, 100);

    return 0;
}

/***************************************************************************
 *  A failed check: one error, which the expected log list does not hold
 ***************************************************************************/
PRIVATE int fail(hgobj gobj, const char *what, const char *user, const char *command, int ret)
{
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INTERNAL,
        "msg",          "%s", "TEST FAIL",
        "what",         "%s", what,
        "user",         "%s", user,
        "command",      "%s", command,
        "result",       "%d", ret,
        NULL
    );
    return -1;
}

/***************************************************************************
 *  Does the answer hold a hidden value of the fixture, anywhere in it?
 ***************************************************************************/
PRIVATE BOOL holds_secret(json_t *resp)
{
    char *s = json_dumps(resp, JSON_COMPACT);
    BOOL holds = (s && strstr(s, SECRET_MARK))? TRUE : FALSE;
    GBMEM_FREE(s)
    return holds;
}

/***************************************************************************
 *  What an answer must be
 ***************************************************************************/
typedef enum {
    MASKED      = 1,    /*  result 0, and no hidden value in it  */
    SHOWN       = 2,    /*  result 0, with a hidden value  */
    FORBIDDEN   = 3,    /*  result -403, and no hidden value in it  */
    REFUSED     = 4,    /*  result -1, and no hidden value in it  */
} answer_t;

/***************************************************************************
 *  Run `command` on the C_NODE as `user` and check its answer. `says`,
 *  when given, must be in the dump of its data. `kw_` is a json with single
 *  quotes.
 ***************************************************************************/
PRIVATE int expect(
    hgobj gobj,
    const char *user,
    const char *command,
    const char *kw_,
    answer_t answer,
    const char *says
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char bf[512];
    snprintf(bf, sizeof(bf), "%s", kw_);
    helper_quote2doublequote(bf);
    json_t *kw = legalstring2json(bf, TRUE);
    json_object_set_new(kw, "__username__", json_string(user));

    json_t *resp = gobj_command(priv->gobj_node, command, kw, gobj);
    int ret = (int)kw_get_int(gobj, resp, "result", -99, 0);
    BOOL secret = holds_secret(resp);
    char *data = json_dumps(json_object_get(resp, "data"), JSON_COMPACT|JSON_ENCODE_ANY);

    int failed = 0;
    switch(answer) {
        case MASKED:
            if(ret != 0 || secret) {
                failed = fail(gobj, "a hidden column was answered, or the command failed",
                    user, command, ret);
            }
            break;
        case SHOWN:
            if(ret != 0 || !secret) {
                failed = fail(gobj, "a user with 'update' did not get the hidden column",
                    user, command, ret);
            }
            break;
        case FORBIDDEN:
            if(ret != -403 || secret) {
                failed = fail(gobj, "show_hidden was not refused with -403",
                    user, command, ret);
            }
            break;
        case REFUSED:
            if(ret != -1 || secret) {
                failed = fail(gobj, "a read of a hidden column was not refused with -1",
                    user, command, ret);
            }
            break;
    }
    if(!failed && says && (!data || !strstr(data, says))) {
        failed = fail(gobj, says, user, command, ret);
    }
    GBMEM_FREE(data)
    JSON_DECREF(resp)
    return failed;
}

/***************************************************************************
 *  What the node holds, as a C caller reads it
 ***************************************************************************/
PRIVATE int expect_node(
    hgobj gobj,
    const char *what,
    const char *id,
    const char *secret,
    const char *email,
    json_int_t live,
    const char *note
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *node = gobj_get_node(priv->gobj_node, "accounts",
        json_pack("{s:s}", "id", id), json_pack("{s:b}", "show_hidden", 1), gobj);
    json_t *payload = json_object_get(node, "payload");
    json_t *jn_email = json_object_get(payload, "email");
    json_t *jn_secret = json_object_get(node, "secret");
    json_t *jn_note = json_object_get(node, "note");
    int failed = 0;
    if(!json_is_string(jn_secret) || strcmp(json_string_value(jn_secret), secret)!=0 ||
            strcmp(json_is_string(jn_email)? json_string_value(jn_email) : "", email)!=0 ||
            json_integer_value(json_object_get(node, "live")) != live ||
            strcmp(json_is_string(jn_note)? json_string_value(jn_note) : "", note)!=0) {
        gobj_trace_json(gobj, node, "%s", what);
        failed = fail(gobj, what, "", id, 0);
    }
    JSON_DECREF(node)
    return failed;
}

/***************************************************************************
 *  The records that a reader got from `nodes`, sent back by import-db
 ***************************************************************************/
PRIVATE int import_what_was_read(hgobj gobj, const char *new_id)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *resp = gobj_command(priv->gobj_node, "nodes",
        json_pack("{s:s, s:s}", "__username__", "reader", "topic_name", "accounts"), gobj);
    json_t *records = json_deep_copy(json_object_get(resp, "data"));
    JSON_DECREF(resp)
    int idx; json_t *record;
    json_array_foreach(records, idx, record) {
        json_object_set_new(record, "live", json_integer(666));
    }
    if(new_id) {
        json_t *new_record = json_deep_copy(json_array_get(records, 0));
        json_object_set_new(new_record, "id", json_string(new_id));
        json_array_append_new(records, new_record);
    }
    json_t *jn_db = json_pack("{s:o}", "accounts", records);
    char *content = json_dumps(jn_db, JSON_COMPACT);
    JSON_DECREF(jn_db)
    gbuffer_t *gbuf_content64 = gbuffer_binary_to_base64(content, strlen(content));
    GBMEM_FREE(content)

    resp = gobj_command(priv->gobj_node, "import-db",
        json_pack("{s:s, s:s, s:s}",
            "__username__", "owner",
            "content64", (char *)gbuffer_cur_rd_pointer(gbuf_content64),
            "if-resource-exists", "overwrite"), gobj);
    GBUFFER_DECREF(gbuf_content64)
    int ret = (int)kw_get_int(gobj, resp, "result", -99, 0);
    int failed = 0;
    if(ret != 0) {
        gobj_trace_json(gobj, resp, "import-db of what was read");
        failed = fail(gobj, "import-db of what was read", "owner", "import-db", ret);
    }
    JSON_DECREF(resp)
    return failed;
}

/***************************************************************************
 *  export-db: what it says, and its file imported over the same treedb
 ***************************************************************************/
PRIVATE int export_and_import(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int result = 0;

    char root[PATH_MAX];
    build_path(root, sizeof(root), getenv("HOME"), "tests_yuneta", NULL);
    char realm[PATH_MAX];
    build_path(realm, sizeof(realm), root, "c_node_hidden_realm", NULL);
    rmrdir(realm);
    register_yuneta_environment(root, "c_node_hidden_realm", 02770, 0660);

    json_t *resp = gobj_command(priv->gobj_node, "export-db",
        json_pack("{s:s, s:s}", "__username__", "owner", "filename", "hidden"), gobj);
    json_t *expected = json_pack("{s:[s,s]}", "accounts", "secret", "payload");
    if(kw_get_int(gobj, resp, "result", -99, 0) != 0 ||
            !strstr(kw_get_str(gobj, resp, "comment", "", 0), "without the values of its hidden columns") ||
            !json_equal(kw_get_dict(gobj, resp, "data`hidden_columns", 0, 0), expected)) {
        gobj_trace_json(gobj, resp, "export-db");
        result += fail(gobj, "export-db does not say its hidden columns", "owner", "export-db", 0);
    }
    JSON_DECREF(expected)
    JSON_DECREF(resp)

    char path[PATH_MAX];
    yuneta_realm_file(path, sizeof(path), "temp", "hidden.trdb.json", FALSE);
    gbuffer_t *gbuf_content64 = gbuffer_file2base64(path);
    if(!gbuf_content64) {
        return result + fail(gobj, "the file of export-db cannot be read", "owner", "export-db", 0);
    }
    resp = gobj_command(priv->gobj_node, "import-db",
        json_pack("{s:s, s:s, s:s}",
            "__username__", "owner",
            "content64", (char *)gbuffer_cur_rd_pointer(gbuf_content64),
            "if-resource-exists", "overwrite"), gobj);
    GBUFFER_DECREF(gbuf_content64)
    if(kw_get_int(gobj, resp, "result", -99, 0) != 0) {
        gobj_trace_json(gobj, resp, "import-db of the file of export-db");
        result += fail(gobj, "import-db of the file of export-db", "owner", "import-db", 0);
    }
    JSON_DECREF(resp)
    rmrdir(realm);
    return result;
}

/***************************************************************************
 *  A null of a hidden column is no value, and a column of the yuno is not
 *  the peer's to write
 ***************************************************************************/
PRIVATE int test_records_that_come_back(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int result = 0;

    /*  The yuno writes its own column: a C caller  */
    json_decref(gobj_update_node(priv->gobj_node, "accounts",
        json_pack("{s:s, s:i}", "id", "acc00", "live", 7), 0, gobj));
    result += expect_node(gobj, "a C caller writes a column of the yuno",
        "acc00", SECRET_MARK "-00", SECRET_MARK "@00", 7, "");

    /*  A record that was read, edited and sent whole  */
    const char *whole =
        "'record':{'id':'acc00', 'name':'Account 00', 'version':'1', 'secret':null, 'payload':null,"
        " 'live':666, 'note':'seen', 'parent_id':''}";
    char kw[512];
    snprintf(kw, sizeof(kw), "{'topic_name':'accounts', %s}", whole);
    result += expect(gobj, "owner", "update-node", kw, MASKED, "acc00");
    result += expect_node(gobj, "update-node of a record that was read",
        "acc00", SECRET_MARK "-00", SECRET_MARK "@00", 7, "seen");

    snprintf(kw, sizeof(kw), "{'topic_name':'accounts', %s, 'options':{'autolink':1}}", whole);
    result += expect(gobj, "owner", "update-node", kw, MASKED, "acc00");
    result += expect_node(gobj, "update-node with autolink of a record that was read",
        "acc00", SECRET_MARK "-00", SECRET_MARK "@00", 7, "seen");

    /*  The option that writes the columns in memory only  */
    result += expect(gobj, "owner", "update-node",
        "{'topic_name':'accounts', 'record':{'id':'acc00', 'live':666, 'note':'told'},"
        " 'options':{'volatil':1}}", MASKED, "acc00");
    result += expect_node(gobj, "update-node with volatil",
        "acc00", SECRET_MARK "-00", SECRET_MARK "@00", 7, "told");

    /*  What export-db writes, imported over the same treedb  */
    result += import_what_was_read(gobj, "acc77");
    result += expect_node(gobj, "import-db of what was read",
        "acc00", SECRET_MARK "-00", SECRET_MARK "@00", 7, "told");
    result += expect_node(gobj, "import-db of what was read, its child",
        "acc01", SECRET_MARK "-01", SECRET_MARK "@01", 0, "");
    json_t *acc01 = treedb_get_node(priv->tranger, TREEDB_NAME, "accounts", "acc01");
    if(strcmp(kw_get_str(gobj, acc01, "secret", "", 0), SECRET_MARK "-01")!=0) {
        result += fail(gobj, "import-db lost a hidden value in the treedb", "", "acc01", 0);
    }

    result += export_and_import(gobj);
    result += expect_node(gobj, "import-db of the file of export-db",
        "acc00", SECRET_MARK "-00", SECRET_MARK "@00", 7, "told");

    /*  A new record: its nulls are no value  */
    result += expect_node(gobj, "import-db of a new record", "acc77", "", "", 0, "told");
    result += expect(gobj, "owner", "create-node",
        "{'topic_name':'accounts', 'record':{'id':'acc78', 'version':'1', 'secret':null, 'live':666}}",
        MASKED, "acc78");
    result += expect_node(gobj, "create-node with a null and a column of the yuno",
        "acc78", "", "", 0, "");

    /*  An empty value does empty the column, a new one replaces it  */
    result += expect(gobj, "owner", "update-node",
        "{'topic_name':'accounts', 'record':{'id':'acc01', 'secret':'', 'payload':{}}}", MASKED, "acc01");
    result += expect_node(gobj, "update-node that empties the hidden columns", "acc01", "", "", 0, "");
    result += expect(gobj, "owner", "update-node",
        "{'topic_name':'accounts', 'record':{'id':'acc01', 'secret':'other'}}", MASKED, "acc01");
    result += expect_node(gobj, "update-node with a new hidden value", "acc01", "other", "", 0, "");

    return result;
}

/***************************************************************************
 *  Run all tests -- called from the timer callback inside the event loop
 ***************************************************************************/
PRIVATE int run_tests(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    int result = 0;

    /*-----------------------------------------------*
     *  Fixture: a parent, its child and the child of
     *  this one, straight to the treedb, each with
     *  its hidden values
     *-----------------------------------------------*/
    treedb_create_node(priv->tranger, TREEDB_NAME, "accounts",
        json_pack("{s:s, s:s, s:s, s:s, s:{s:s}}",
            "id", "acc00", "name", "Account 00", "version", "1",
            "secret", SECRET_MARK "-00",
            "payload", "email", SECRET_MARK "@00"));
    treedb_create_node(priv->tranger, TREEDB_NAME, "accounts",
        json_pack("{s:s, s:s, s:s, s:s, s:{s:s}}",
            "id", "acc01", "name", "Account 01", "version", "1",
            "secret", SECRET_MARK "-01",
            "payload", "email", SECRET_MARK "@01"));
    treedb_link_nodes(priv->tranger, "children",
        treedb_get_node(priv->tranger, TREEDB_NAME, "accounts", "acc00"),
        treedb_get_node(priv->tranger, TREEDB_NAME, "accounts", "acc01"));
    treedb_create_node(priv->tranger, TREEDB_NAME, "accounts",
        json_pack("{s:s, s:s, s:s, s:s, s:{s:s}}",
            "id", "acc09", "name", "Account 09", "version", "1",
            "secret", SECRET_MARK "-09",
            "payload", "email", SECRET_MARK "@09"));
    treedb_link_nodes(priv->tranger, "children",
        treedb_get_node(priv->tranger, TREEDB_NAME, "accounts", "acc01"),
        treedb_get_node(priv->tranger, TREEDB_NAME, "accounts", "acc09"));

    /*-----------------------------------------------*
     *  The reads: plain, and with show_hidden
     *-----------------------------------------------*/
    struct {
        const char *command;
        const char *kw;         /*  %s: the options  */
    } reads[] = {
        {"node",        "{'topic_name':'accounts', 'node_id':'acc00', 'options':%s}"},
        {"nodes",       "{'topic_name':'accounts', 'options':%s}"},
        {"instances",   "{'topic_name':'accounts', 'node_id':'acc00', 'options':%s}"},
        {"children",    "{'topic_name':'accounts', 'node_id':'acc00', 'hook':'children', 'options':%s}"},
        {"jtree",       "{'topic_name':'accounts', 'node_id':'acc00', 'hook':'children', 'options':%s}"},
        {0, 0}
    };
    const char *asks[] = {"{'show_hidden':true}", "{'show_hidden':1}", "{'show_hidden':'1'}", NULL};
    for(int i=0; reads[i].command; i++) {
        char kw[256];
        snprintf(kw, sizeof(kw), reads[i].kw, "{}");
        result += expect(gobj, "reader", reads[i].command, kw, MASKED, "Account 0");
        result += expect(gobj, "owner", reads[i].command, kw, MASKED, "Account 0");
        snprintf(kw, sizeof(kw), reads[i].kw, "{'show_hidden':false}");
        result += expect(gobj, "reader", reads[i].command, kw, MASKED, "Account 0");
        for(int j=0; asks[j]; j++) {
            snprintf(kw, sizeof(kw), reads[i].kw, asks[j]);
            result += expect(gobj, "reader", reads[i].command, kw, FORBIDDEN, NULL);
            result += expect(gobj, "editor", reads[i].command, kw, SHOWN, "Account 0");
        }
    }

    /*-----------------------------------------------*
     *  create-node: `create` alone does not show
     *-----------------------------------------------*/
    result += expect(gobj, "keeper", "create-node",
        "{'topic_name':'accounts', 'record':{'id':'acc02','name':'Account 02','secret':'" SECRET_MARK "-02'},"
        " 'options':{'show_hidden':true}}", FORBIDDEN, NULL);
    if(treedb_get_node(priv->tranger, TREEDB_NAME, "accounts", "acc02")) {
        result += fail(gobj, "a create-node refused for show_hidden created the node", "keeper", "create-node", 0);
    }
    result += expect(gobj, "keeper", "create-node",
        "{'topic_name':'accounts', 'record':{'id':'acc02','name':'Account 02','secret':'" SECRET_MARK "-02'}}",
        MASKED, "Account 02");
    result += expect(gobj, "creator", "create-node",
        "{'topic_name':'accounts', 'record':{'id':'acc03','name':'Account 03','secret':'" SECRET_MARK "-03'},"
        " 'options':{'show_hidden':true}}", SHOWN, "Account 03");
    result += expect(gobj, "editor", "update-node",
        "{'topic_name':'accounts', 'record':{'id':'acc03','name':'Account 03 bis'},"
        " 'options':{'show_hidden':true}}", SHOWN, "Account 03 bis");

    /*-----------------------------------------------*
     *  A filter on a hidden column: refused to all,
     *  one warning each
     *-----------------------------------------------*/
    const char *filters[] = {
        "{'secret':'" SECRET_MARK "-00'}",
        "{'payload':{'email':'" SECRET_MARK "@00'}}",
        "{'name':'Account 00', 'payload`email':'" SECRET_MARK "@00'}",
        "{'__filter__':{'secret':'" SECRET_MARK "-00'}}",
        NULL
    };
    const char *users[] = {"reader", "owner", NULL};
    for(int i=0; filters[i]; i++) {
        for(int u=0; users[u]; u++) {
            char kw[384];
            snprintf(kw, sizeof(kw), "{'topic_name':'accounts', 'filter':%s}", filters[i]);
            result += expect(gobj, users[u], "nodes", kw, REFUSED, NULL);
            snprintf(kw, sizeof(kw), "{'topic_name':'accounts', 'filter':%s}", filters[i]);
            result += expect(gobj, users[u], "instances", kw, REFUSED, NULL);
            snprintf(kw, sizeof(kw),
                "{'topic_name':'accounts', 'node_id':'acc00', 'hook':'children', 'filter':%s}", filters[i]);
            result += expect(gobj, users[u], "children", kw, REFUSED, NULL);
            result += expect(gobj, users[u], "jtree", kw, REFUSED, NULL);
        }
    }
    result += expect(gobj, "reader", "nodes",
        "{'topic_name':'accounts', 'filter':{'name':'Account 01'}}", MASKED, "acc01");
    result += expect(gobj, "reader", "children",
        "{'topic_name':'accounts', 'node_id':'acc00', 'hook':'children', 'filter':{'name':'Account 01'}}",
        MASKED, "acc01");

    /*-----------------------------------------------*
     *  children and jtree match the filter as paths
     *  on acc01 as the treedb holds it, and its hook
     *  holds acc09: the hidden columns of ANOTHER
     *  node. Refused with the right guess and with a
     *  wrong one (accepted, the two answers differ).
     *-----------------------------------------------*/
    const char *hook_filters[] = {
        "{'children`acc09`secret':'" SECRET_MARK "-09'}",
        "{'children`acc09`secret':'wrong'}",
        "{'children':{'acc09':{'secret':'" SECRET_MARK "-09'}}}",
        "{'children':{'acc09':{'payload':{'email':'" SECRET_MARK "@09'}}}}",
        "{'name':'Account 01', '__filter__':{'children':{'acc09':{'secret':'wrong'}}}}",
        NULL
    };
    for(int i=0; hook_filters[i]; i++) {
        for(int u=0; users[u]; u++) {
            char kw[384];
            snprintf(kw, sizeof(kw),
                "{'topic_name':'accounts', 'node_id':'acc00', 'hook':'children', 'filter':%s}",
                hook_filters[i]);
            result += expect(gobj, users[u], "children", kw, REFUSED, NULL);
            result += expect(gobj, users[u], "jtree", kw, REFUSED, NULL);
        }
    }
    result += expect(gobj, "reader", "children",
        "{'topic_name':'accounts', 'node_id':'acc00', 'hook':'children',"
        " 'filter':{'children`acc09`name':'Account 09'}}",
        MASKED, "acc01");

    /*-----------------------------------------------*
     *  The permission first: who may not read gets
     *  -403, and no warning (the expected log has
     *  none for these)
     *-----------------------------------------------*/
    result += expect(gobj, "nobody", "nodes",
        "{'topic_name':'accounts', 'filter':{'secret':'x'}}", FORBIDDEN, NULL);
    result += expect(gobj, "nobody", "instances",
        "{'topic_name':'accounts', 'filter':{'secret':'x'}}", FORBIDDEN, NULL);
    result += expect(gobj, "nobody", "children",
        "{'topic_name':'accounts', 'node_id':'acc00', 'hook':'children', 'filter':{'secret':'x'}}",
        FORBIDDEN, NULL);
    result += expect(gobj, "nobody", "jtree",
        "{'topic_name':'accounts', 'node_id':'acc00', 'hook':'children',"
        " 'filter':{'children`acc09`secret':'x'}}",
        FORBIDDEN, NULL);
    result += expect(gobj, "nobody", "node",
        "{'topic_name':'accounts', 'node_id':'acc00', 'options':{'show_hidden':1}}", FORBIDDEN, NULL);

    /*-----------------------------------------------*
     *  snap-content: the records as written, masked
     *-----------------------------------------------*/
    result += expect(gobj, "owner", "shoot-snap", "{'name':'snap1'}", MASKED, NULL);
    result += expect(gobj, "reader", "snap-content",
        "{'name':'snap1', 'topic_name':'accounts'}", MASKED, "Account 00");
    result += expect(gobj, "owner", "snap-content",
        "{'name':'snap1', 'topic_name':'accounts'}", MASKED, "\"secret\":null");

    /*-----------------------------------------------*
     *  print-tranger: the nodes as the tranger holds
     *  them, masked wherever the walk shows one
     *-----------------------------------------------*/
    #define NODE00 "treedbs`" TREEDB_NAME "`accounts`id`acc00"
    for(int u=0; users[u]; u++) {
        result += expect(gobj, users[u], "print-tranger",
            "{'path':'" NODE00 "'}", MASKED, "\"secret\":null");
        result += expect(gobj, users[u], "print-tranger",
            "{'path':'" NODE00 "'}", MASKED, "\"payload\":null");
        result += expect(gobj, users[u], "print-tranger",
            "{'path':'" NODE00 "', 'expanded':1, 'lists_limit':0, 'dicts_limit':0}", MASKED, "Account 01");
        result += expect(gobj, users[u], "print-tranger",
            "{'path':'treedbs', 'expanded':1, 'lists_limit':0, 'dicts_limit':0}", MASKED, "Account 01");
        result += expect(gobj, users[u], "print-tranger",
            "{'path':'', 'expanded':1, 'lists_limit':0, 'dicts_limit':0}", MASKED, "Account 00");
        result += expect(gobj, users[u], "print-tranger",
            "{'path':'" NODE00 "`secret'}", MASKED, "null");
        result += expect(gobj, users[u], "print-tranger",
            "{'path':'" NODE00 "`payload'}", MASKED, "null");
        result += expect(gobj, users[u], "print-tranger",
            "{'path':'" NODE00 "`payload`email'}", REFUSED, NULL);
        result += expect(gobj, users[u], "print-tranger",
            "{'path':'" NODE00 "`children`acc01`secret'}", MASKED, "null");
        result += expect(gobj, users[u], "print-tranger",
            "{'path':'" NODE00 "`name'}", MASKED, "Account 00");
    }

    /*-----------------------------------------------*
     *  A C caller is not asked: C_AUTHZ reads the
     *  credentials of a user this way
     *-----------------------------------------------*/
    json_t *node = gobj_get_node(priv->gobj_node, "accounts",
        json_pack("{s:s}", "id", "acc00"), json_pack("{s:b}", "show_hidden", 1), gobj);
    if(strcmp(kw_get_str(gobj, node, "secret", "", 0), SECRET_MARK "-00")!=0) {
        result += fail(gobj, "gobj_get_node() with show_hidden did not answer the column", "", "", 0);
    }
    JSON_DECREF(node)
    node = gobj_get_node(priv->gobj_node, "accounts", json_pack("{s:s}", "id", "acc00"), 0, gobj);
    if(!json_is_null(json_object_get(node, "secret")) || holds_secret(node)) {
        result += fail(gobj, "gobj_get_node() answered a hidden column", "", "", 0);
    }
    JSON_DECREF(node)

    /*-----------------------------------------------*
     *  treedb_filter_hidden_col(): the key it names
     *-----------------------------------------------*/
    struct {
        const char *filter;
        const char *key;        /*  as columns  */
        const char *path_key;   /*  as paths  */
    } keys[] = {
        {"{'name':'x', 'id':'acc00'}",              NULL,               NULL},
        {"{'secret_of_another_name':'x'}",          NULL,               NULL},
        {"{'children`acc09`name':'x'}",             NULL,               NULL},
        {"{'name':'x', 'secret':'y'}",              "secret",           "secret"},
        {"{'payload`email':'y'}",                   "payload`email",    "payload`email"},
        {"[{'name':'x'}, {'payload':{'a':1}}]",     "payload",          "payload"},
        {"{'__filter__':{'secret':'y'}}",           "secret",           "secret"},
        {"{'children`acc09`secret':'y'}",           NULL,               "children`acc09`secret"},
        {"{'children':{'acc09':{'secret':'y'}}}",   NULL,               "secret"},
        {"{'children':[{'acc09`payload`email':1}]}", NULL,              "acc09`payload`email"},
        {0, 0, 0}
    };
    for(int i=0; keys[i].filter; i++) {
        char bf[128];
        snprintf(bf, sizeof(bf), "%s", keys[i].filter);
        helper_quote2doublequote(bf);
        json_t *jn_filter = legalstring2json(bf, TRUE);
        for(int paths=0; paths<2; paths++) {
            const char *expected = paths? keys[i].path_key : keys[i].key;
            const char *key = treedb_filter_hidden_col(
                priv->tranger, "accounts", jn_filter, paths? TRUE : FALSE
            );
            if((key && !expected) || (!key && expected) ||
                    (key && strcmp(key, expected)!=0)) {
                result += fail(gobj, keys[i].filter, paths? "paths":"columns",
                    "treedb_filter_hidden_col", 0);
            }
        }
        JSON_DECREF(jn_filter)
    }
    if(treedb_filter_hidden_col(priv->tranger, "no_such_topic", priv->tranger, TRUE) ||
            treedb_filter_hidden_col(priv->tranger, "accounts", NULL, TRUE)) {
        result += fail(gobj, "no topic or no filter reads no column", "", "treedb_filter_hidden_col", 0);
    }
    /*
     *  A filter nested too deep to judge is refused, not let through
     */
    json_t *jn_deep = json_pack("{s:i}", "name", 1);
    for(int i=0; i<40; i++) {
        jn_deep = json_pack("{s:o}", "children", jn_deep);
    }
    const char *deep_key = treedb_filter_hidden_col(priv->tranger, "accounts", jn_deep, TRUE);
    if(!deep_key || deep_key[0]) {
        result += fail(gobj, "a filter nested too deep was not refused", "", "treedb_filter_hidden_col", 0);
    }
    JSON_DECREF(jn_deep)

    /*-----------------------------------------------*
     *  The records that come back
     *-----------------------------------------------*/
    result += test_records_that_come_back(gobj);

    /*-----------------------------------------------*
     *  The writes above were published (each event
     *  is searched for a hidden value as it comes)
     *-----------------------------------------------*/
    if(priv->events == 0) {
        result += fail(gobj, "the treedb published no event: nothing was checked", "", "", 0);
    }

    if(result == 0) {
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "All c_node hidden tests PASSED",
            NULL
        );
    }

    return result;
}

/***************************************************************************
 *  The treedb wrote a node: the parent of a C_NODE has to accept it
 ***************************************************************************/
PRIVATE int ac_node_written(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->events++;

    /*
     *  What the treedb publishes is a view: no hidden value in it
     */
    if(holds_secret(kw)) {
        fail(gobj, "a treedb event carries a hidden column", "", event, 0);
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  EV_TIMEOUT -- runs test logic inside the event loop, then exits
 ***************************************************************************/
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    run_tests(gobj);

    gobj_log_info(gobj, 0,
        "msgset", "%s", MSGSET_INFO,
        "msg", "%s", "Exit to die",
        NULL
    );
    set_yuno_must_die();

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  EV_STOPPED
 ***************************************************************************/
PRIVATE int ac_stopped(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *              Command: help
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
 *              GClass
 ***************************************************************************/
PRIVATE const GMETHODS gmt = {
    .mt_create = mt_create,
    .mt_start = mt_start,
    .mt_stop = mt_stop,
    .mt_play = mt_play,
    .mt_destroy = mt_destroy,
};

GOBJ_DEFINE_GCLASS(C_TEST_NODE_HIDDEN);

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

    ev_action_t st_idle[] = {
        {EV_TIMEOUT,                ac_timeout,         0},
        /*  The C_NODE below us publishes these to its parent whenever the
         *  treedb is written. */
        {EV_TREEDB_NODE_CREATED,    ac_node_written,    0},
        {EV_TREEDB_NODE_UPDATED,    ac_node_written,    0},
        {EV_TREEDB_NODE_DELETED,    ac_node_written,    0},
        {EV_TREEDB_NODE_LINKED,     ac_node_written,    0},
        {EV_TREEDB_NODE_UNLINKED,   ac_node_written,    0},
        {EV_STOPPED,                ac_stopped,         0},
        {0, 0, 0}
    };

    states_t states[] = {
        {ST_IDLE, st_idle},
        {0, 0}
    };

    event_type_t event_types[] = {
        {EV_TIMEOUT,                0},
        {EV_TREEDB_NODE_CREATED,    0},
        {EV_TREEDB_NODE_UPDATED,    0},
        {EV_TREEDB_NODE_DELETED,    0},
        {EV_TREEDB_NODE_LINKED,     0},
        {EV_TREEDB_NODE_UNLINKED,   0},
        {EV_STOPPED,                0},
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
        authz_table,
        command_table,
        s_user_trace_level,
        0   // gcflag_t
    );
    return __gclass__ ? 0 : -1;
}

/***************************************************************************
 *              Registration
 ***************************************************************************/
PUBLIC int register_c_test_node_hidden(void)
{
    return create_gclass(C_TEST_NODE_HIDDEN);
}
