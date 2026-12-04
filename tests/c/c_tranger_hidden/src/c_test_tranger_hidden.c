/***********************************************************************
 *          C_TEST_TRANGER_HIDDEN.C
 *
 *          GClass to test that C_TRANGER never answers a column flagged
 *          'hidden'
 *
 *          The tranger of a treedb is a service of the yuno too
 *          (`tranger_authz` of C_AUTHZ, `tranger_<treedb>` of C_TREEDB),
 *          and its topics are the nodes of the treedb as they are stored.
 *          C_NODE answers a hidden column (the `credentials` of a user)
 *          as null to who has `read`; up to 7.33.0 `read` on the C_TRANGER
 *          of the same store read it whole, with every command that
 *          answers records.
 *
 *          The topology of C_AUTHZ: a C_TRANGER, and a C_NODE on its
 *          tranger. Verified here, with a checker that grants by user
 *          name, as a peer (`__username__`) and as C code:
 *
 *              - open-list with return_data answers the hidden columns of
 *                each record as null, and `fields` picks the null (the
 *                column, and a path into it);
 *              - a live list keeps the masked records (get-list-data),
 *                and its pushes (EV_TRANGER_RECORD_ADDED) carry them;
 *              - get-page of an iterator of one key, of every key (rkey)
 *                and backward answers them as null;
 *              - the feed of open-rt (EV_TRANGER_RECORD_ADDED) carries
 *                them as null, for a node created and for one updated;
 *              - print-tranger answers them as null wherever it shows a
 *                node of the treedb (the whole tranger too, with the open
 *                list in it), a path that ends in one answers null, and a
 *                path below one is not found;
 *              - the mask is a copy: the other realtime lists of the
 *                topic, which share the appended record, get it whole;
 *                after all of it the treedb still holds the values, and
 *                a C caller of the treedb reads them;
 *              - the columns are the topic's: a topic with a column
 *                flagged 'hidden' that belongs to no treedb is masked
 *                too, and a column NAMED as a hidden one in a topic with
 *                no columns is answered as it is;
 *              - a user without `read` gets -403;
 *              - treedb_mask_hidden_cols() answers the record itself when
 *                there is nothing to hide, and a copy when there is.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>

#include "c_test_tranger_hidden.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define TREEDB_NAME "treedb_hidden_test"
#define SECRET_MARK "s3cr3t"    /*  in every hidden value of the fixture  */
#define PLAIN_MARK  "pl41n"     /*  in a value that no topic hides  */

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
    hgobj gobj_tranger;
    hgobj gobj_node;
    hgobj timer;
    json_t *tranger;
    int node_events;    /*  EV_TREEDB_NODE_* received  */
    int feed_events;    /*  EV_TRANGER_RECORD_ADDED received  */
    int feed_named;     /*  ...that carry the name of an account  */
    int raw_records;    /*  appended records a list of the tranger itself got  */
    int raw_whole;      /*  ...that hold their hidden values  */
} PRIVATE_DATA;

/***************************************************************************
 *  Schema for the test treedb: accounts that hang from accounts, with two
 *  hidden columns, a string and a blob (as the `credentials` of a user and
 *  the `jwt_payload` of an access of treedb_authzs)
 ***************************************************************************/
PRIVATE char schema_hidden_test[] = "\
{                                                                   \n\
    'topics': [                                                     \n\
        {                                                           \n\
            'topic_name': 'accounts',                               \n\
            'pkey': 'id',                                           \n\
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
    build_path(path_database, sizeof(path_database), path_root, "c_tranger_hidden", NULL);
    rmrdir(path_database);

    /*
     *  As C_AUTHZ makes its store: the C_TRANGER, and the C_NODE on its
     *  tranger
     */
    json_t *kw_tranger = json_pack("{s:s, s:s, s:s, s:b, s:i}",
        "path", path_root,
        "database", "c_tranger_hidden",
        "filename_mask", "%Y",
        "master", 1,
        "on_critical_error", LOG_OPT_TRACE_STACK
    );
    priv->gobj_tranger = gobj_create_pure_child(
        "tranger_hidden_test",
        C_TRANGER,
        kw_tranger,
        gobj
    );
    priv->tranger = gobj_read_pointer_attr(priv->gobj_tranger, "tranger");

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

    gobj_start(priv->gobj_tranger);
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
    gobj_stop(priv->gobj_tranger);

    return 0;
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
 *  Does the json hold a hidden value of the fixture, anywhere in it?
 ***************************************************************************/
PRIVATE BOOL holds(json_t *jn, const char *mark)
{
    char *s = json_dumps(jn, JSON_COMPACT|JSON_ENCODE_ANY);
    BOOL found = (s && strstr(s, mark))? TRUE : FALSE;
    GBMEM_FREE(s)
    return found;
}

/***************************************************************************
 *  What an answer must be
 ***************************************************************************/
typedef enum {
    MASKED      = 1,    /*  result 0, and no hidden value in it  */
    FORBIDDEN   = 2,    /*  result -403, and no hidden value in it  */
    NOT_FOUND   = 3,    /*  result -1, and no hidden value in it  */
} answer_t;

/***************************************************************************
 *  Run `command` on the C_TRANGER as `user` ("": C code, no
 *  `__username__`) and check its answer. `says`, when given, must be in
 *  the dump of its data. `kw_` is a json with single quotes.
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
    if(!empty_string(user)) {
        json_object_set_new(kw, "__username__", json_string(user));
    }

    json_t *resp = gobj_command(priv->gobj_tranger, command, kw, gobj);
    int ret = (int)kw_get_int(gobj, resp, "result", -99, 0);
    BOOL secret = holds(resp, SECRET_MARK);
    char *data = json_dumps(json_object_get(resp, "data"), JSON_COMPACT|JSON_ENCODE_ANY);

    int failed = 0;
    switch(answer) {
        case MASKED:
            if(ret != 0 || secret) {
                failed = fail(gobj, "a hidden column was answered, or the command failed",
                    user, command, ret);
            }
            break;
        case FORBIDDEN:
            if(ret != -403 || secret) {
                failed = fail(gobj, "a read without 'read' was not refused with -403",
                    user, command, ret);
            }
            break;
        case NOT_FOUND:
            if(ret != -1 || secret) {
                failed = fail(gobj, "a path below a hidden column was not refused with -1",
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
 *  The hidden values the treedb holds for an account are the ones written:
 *  a mask never reaches the node
 ***************************************************************************/
PRIVATE int node_keeps_its_secret(hgobj gobj, const char *id, const char *secret)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *node = treedb_get_node(priv->tranger, TREEDB_NAME, "accounts", id);
    const char *held = json_string_value(json_object_get(node, "secret"));
    if(!held || strcmp(held, secret)!=0 || !holds(json_object_get(node, "payload"), SECRET_MARK)) {
        return fail(gobj, "the treedb lost a hidden value: a mask reached the node", id, "", 0);
    }
    return 0;
}

/***************************************************************************
 *  A realtime list of the tranger itself, as C code of the yuno opens
 *  them (the treedb has one per topic): an appended record is ONE json for
 *  every list of the topic, so a mask made on it instead of on a copy
 *  reaches this one too
 ***************************************************************************/
PRIVATE int raw_record_callback(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list,
    json_int_t rowid,
    md2_record_ex_t *md_record_ex,
    json_t *jn_record   // owned
)
{
    hgobj gobj = (hgobj)(uintptr_t)json_integer_value(json_object_get(list, "test_gobj"));
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->raw_records++;
    if(holds(json_object_get(jn_record, "secret"), SECRET_MARK)) {
        priv->raw_whole++;
    }

    JSON_DECREF(jn_record)
    return 0;
}

/***************************************************************************
 *  Run all tests -- called from the timer callback inside the event loop
 ***************************************************************************/
PRIVATE int run_tests(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    int result = 0;

    /*-----------------------------------------------*
     *  Fixture: a parent and its child, straight to
     *  the treedb, each with its hidden values; a
     *  topic with no columns and a column named as
     *  a hidden one; and a topic of no treedb with
     *  a column flagged 'hidden'
     *-----------------------------------------------*/
    treedb_create_node(priv->tranger, TREEDB_NAME, "accounts",
        json_pack("{s:s, s:s, s:s, s:{s:s}}",
            "id", "acc00", "name", "Account 00",
            "secret", SECRET_MARK "-00",
            "payload", "email", SECRET_MARK "@00"));
    treedb_create_node(priv->tranger, TREEDB_NAME, "accounts",
        json_pack("{s:s, s:s, s:s, s:{s:s}}",
            "id", "acc01", "name", "Account 01",
            "secret", SECRET_MARK "-01",
            "payload", "email", SECRET_MARK "@01"));
    treedb_link_nodes(priv->tranger, "children",
        treedb_get_node(priv->tranger, TREEDB_NAME, "accounts", "acc00"),
        treedb_get_node(priv->tranger, TREEDB_NAME, "accounts", "acc01"));

    if(!tranger2_create_topic(priv->tranger, "notes", "id", "", NULL, sf_string_key, NULL, NULL) ||
            !tranger2_create_topic(priv->tranger, "vault", "id", "", NULL, sf_string_key,
                json_pack("{s:{s:s, s:[s]}, s:{s:s, s:[s]}, s:{s:s, s:[s,s]}}",
                    "id", "type", "string", "flag", "persistent",
                    "label", "type", "string", "flag", "persistent",
                    "pin", "type", "string", "flag", "persistent", "hidden"),
                NULL)) {
        return fail(gobj, "cannot create the plain topics of the fixture", "", "", 0);
    }
    md2_record_ex_t md_record;
    if(tranger2_append_record(priv->tranger, "notes", 0, 0, &md_record,
            json_pack("{s:s, s:s}", "id", "n1", "secret", PLAIN_MARK "-note")) < 0 ||
        tranger2_append_record(priv->tranger, "vault", 0, 0, &md_record,
            json_pack("{s:s, s:s, s:s}", "id", "v1", "label", "Vault 1", "pin", SECRET_MARK "-pin")) < 0) {
        return fail(gobj, "cannot append the plain records of the fixture", "", "", 0);
    }

    /*-----------------------------------------------*
     *  The permission comes first
     *-----------------------------------------------*/
    result += expect(gobj, "nobody", "open-list",
        "{'list_id':'no', 'topic_name':'accounts', 'return_data':1}", FORBIDDEN, NULL);
    result += expect(gobj, "nobody", "print-tranger", "{'expanded':1}", FORBIDDEN, NULL);

    /*-----------------------------------------------*
     *  One-shot lists, as a peer with `read`, as a
     *  peer with everything, and as C code
     *-----------------------------------------------*/
    const char *users[] = {"reader", "owner", "", NULL};
    for(int i=0; users[i]; i++) {
        const char *user = users[i];
        result += expect(gobj, user, "open-list",
            "{'list_id':'one', 'topic_name':'accounts', 'return_data':1}", MASKED, "Account 01");
        result += expect(gobj, user, "open-list",
            "{'list_id':'one', 'topic_name':'accounts', 'return_data':1}", MASKED, "\"secret\":null");
        result += expect(gobj, user, "open-list",
            "{'list_id':'one', 'topic_name':'accounts', 'key':'acc00', 'return_data':1}",
            MASKED, "\"payload\":null");
        result += expect(gobj, user, "open-list",
            "{'list_id':'one', 'topic_name':'accounts', 'return_data':1, 'backward':1}",
            MASKED, "Account 00");
        result += expect(gobj, user, "open-list",
            "{'list_id':'one', 'topic_name':'accounts', 'rkey':'^acc', 'return_data':1}",
            MASKED, "Account 00");
        /*  `fields` reads paths: the column, and a path into it  */
        result += expect(gobj, user, "open-list",
            "{'list_id':'one', 'topic_name':'accounts', 'return_data':1, 'fields':'id,secret'}",
            MASKED, "\"secret\":null");
        result += expect(gobj, user, "open-list",
            "{'list_id':'one', 'topic_name':'accounts', 'return_data':1, 'fields':'id,payload`email'}",
            MASKED, "acc00");
        result += expect(gobj, user, "open-list",
            "{'list_id':'one', 'topic_name':'accounts', 'return_data':1, 'fields':'id,payload'}",
            MASKED, "\"payload\":null");

        /*  A topic of no treedb with a column flagged 'hidden'  */
        result += expect(gobj, user, "open-list",
            "{'list_id':'one', 'topic_name':'vault', 'return_data':1}", MASKED, "Vault 1");
        result += expect(gobj, user, "open-list",
            "{'list_id':'one', 'topic_name':'vault', 'return_data':1}", MASKED, "\"pin\":null");

        /*  A topic with no columns hides none, whatever its keys are named  */
        result += expect(gobj, user, "open-list",
            "{'list_id':'one', 'topic_name':'notes', 'return_data':1}", MASKED, PLAIN_MARK "-note");
    }

    /*-----------------------------------------------*
     *  Iterators and their pages
     *-----------------------------------------------*/
    for(int i=0; users[i]; i++) {
        const char *user = users[i];
        result += expect(gobj, user, "open-iterator",
            "{'iterator_id':'it1', 'topic_name':'accounts', 'key':'acc00'}", MASKED, NULL);
        result += expect(gobj, user, "get-page",
            "{'iterator_id':'it1', 'from_rowid':1, 'limit':10}", MASKED, "Account 00");
        result += expect(gobj, user, "get-page",
            "{'iterator_id':'it1', 'from_rowid':1, 'limit':10}", MASKED, "\"secret\":null");
        result += expect(gobj, user, "get-page",
            "{'iterator_id':'it1', 'from_rowid':1, 'limit':10, 'backward':1}", MASKED, "Account 00");
        result += expect(gobj, user, "close-iterator", "{'iterator_id':'it1'}", MASKED, NULL);

        result += expect(gobj, user, "open-iterator",
            "{'iterator_id':'itall', 'topic_name':'accounts', 'rkey':'.*'}", MASKED, NULL);
        result += expect(gobj, user, "get-page",
            "{'iterator_id':'itall', 'from_rowid':1, 'limit':10}", MASKED, "Account 01");
        result += expect(gobj, user, "get-page",
            "{'iterator_id':'itall', 'from_rowid':1, 'limit':10}", MASKED, "\"payload\":null");
        result += expect(gobj, user, "get-page",
            "{'iterator_id':'itall', 'from_rowid':1, 'limit':10, 'backward':1}", MASKED, "Account 00");
        result += expect(gobj, user, "close-iterator", "{'iterator_id':'itall'}", MASKED, NULL);

        result += expect(gobj, user, "open-iterator",
            "{'iterator_id':'itv', 'topic_name':'vault', 'key':'v1'}", MASKED, NULL);
        result += expect(gobj, user, "get-page",
            "{'iterator_id':'itv', 'from_rowid':1, 'limit':10}", MASKED, "\"pin\":null");
        result += expect(gobj, user, "close-iterator", "{'iterator_id':'itv'}", MASKED, NULL);
    }

    /*-----------------------------------------------*
     *  A live list and a feed, then two writes of
     *  the treedb: an update and a create. Each is
     *  pushed twice (the list, the feed), and each
     *  push is searched as it comes
     *  (ac_record_added)
     *-----------------------------------------------*/
    json_t *raw_before = tranger2_open_rt_mem(priv->tranger, "accounts", "", NULL,
        raw_record_callback, "raw_before", "",
        json_pack("{s:I}", "test_gobj", (json_int_t)(uintptr_t)gobj));
    result += expect(gobj, "reader", "open-list",
        "{'list_id':'live', 'topic_name':'accounts'}", MASKED, NULL);
    result += expect(gobj, "reader", "get-list-data",
        "{'list_id':'live'}", MASKED, "Account 01");
    result += expect(gobj, "reader", "open-rt",
        "{'rt_id':'feed', 'topic_name':'accounts'}", MASKED, NULL);
    json_t *raw_after = tranger2_open_rt_mem(priv->tranger, "accounts", "", NULL,
        raw_record_callback, "raw_after", "",
        json_pack("{s:I}", "test_gobj", (json_int_t)(uintptr_t)gobj));
    if(!raw_before || !raw_after) {
        result += fail(gobj, "cannot open the lists of the tranger itself", "", "", 0);
    }

    json_decref(gobj_update_node(priv->gobj_node, "accounts",
        json_pack("{s:s, s:s, s:s}", "id", "acc00", "name", "Account 00 bis", "secret", SECRET_MARK "-00b"),
        0, gobj));
    json_decref(gobj_create_node(priv->gobj_node, "accounts",
        json_pack("{s:s, s:s, s:s, s:{s:s}}",
            "id", "acc02", "name", "Account 02",
            "secret", SECRET_MARK "-02",
            "payload", "email", SECRET_MARK "@02"),
        0, gobj));

    if(priv->feed_events != 4 || priv->feed_named != 4) {
        result += fail(gobj, "the two writes were not pushed twice each, with their names",
            "", EV_TRANGER_RECORD_ADDED, priv->feed_events);
    }
    if(priv->raw_records != 4 || priv->raw_whole != 4) {
        result += fail(gobj, "a mask reached the record the other lists of the topic share",
            "", "tranger2_open_rt_mem", priv->raw_whole);
    }
    tranger2_close_rt_mem(priv->tranger, raw_before);
    tranger2_close_rt_mem(priv->tranger, raw_after);
    result += expect(gobj, "reader", "get-list-data",
        "{'list_id':'live'}", MASKED, "Account 00 bis");
    result += expect(gobj, "reader", "get-list-data",
        "{'list_id':'live'}", MASKED, "Account 02");

    /*-----------------------------------------------*
     *  print-tranger, with the live list in it
     *-----------------------------------------------*/
    const char *node_path = "treedbs`" TREEDB_NAME "`accounts`id`acc00";
    for(int i=0; users[i]; i++) {
        const char *user = users[i];
        char kw[256];
        snprintf(kw, sizeof(kw), "{'path':'%s'}", node_path);
        result += expect(gobj, user, "print-tranger", kw, MASKED, "Account 00 bis");
        snprintf(kw, sizeof(kw), "{'path':'%s', 'expanded':1, 'lists_limit':0, 'dicts_limit':0}", node_path);
        result += expect(gobj, user, "print-tranger", kw, MASKED, "Account 01");
        result += expect(gobj, user, "print-tranger", kw, MASKED, "\"secret\":null");
        result += expect(gobj, user, "print-tranger",
            "{'path':'treedbs', 'expanded':1, 'lists_limit':0, 'dicts_limit':0}", MASKED, "Account 02");
        result += expect(gobj, user, "print-tranger",
            "{'expanded':1, 'lists_limit':0, 'dicts_limit':0}", MASKED, "Account 02");
        result += expect(gobj, user, "print-tranger",
            "{'path':'topics`accounts', 'expanded':1, 'lists_limit':0, 'dicts_limit':0}", MASKED, "Account 02");
        snprintf(kw, sizeof(kw), "{'path':'%s`secret'}", node_path);
        result += expect(gobj, user, "print-tranger", kw, MASKED, "null");
        snprintf(kw, sizeof(kw), "{'path':'%s`payload'}", node_path);
        result += expect(gobj, user, "print-tranger", kw, MASKED, "null");
        snprintf(kw, sizeof(kw), "{'path':'%s`payload`email'}", node_path);
        result += expect(gobj, user, "print-tranger", kw, NOT_FOUND, NULL);
        snprintf(kw, sizeof(kw), "{'path':'%s`children`acc01`secret'}", node_path);
        result += expect(gobj, user, "print-tranger", kw, MASKED, "null");
        snprintf(kw, sizeof(kw), "{'path':'%s`name'}", node_path);
        result += expect(gobj, user, "print-tranger", kw, MASKED, "Account 00 bis");
    }

    result += expect(gobj, "reader", "close-rt", "{'rt_id':'feed'}", MASKED, NULL);
    result += expect(gobj, "reader", "close-list", "{'list_id':'live'}", MASKED, NULL);

    /*-----------------------------------------------*
     *  The masks were copies: the treedb holds its
     *  values, and its C callers read them
     *-----------------------------------------------*/
    result += node_keeps_its_secret(gobj, "acc00", SECRET_MARK "-00b");
    result += node_keeps_its_secret(gobj, "acc01", SECRET_MARK "-01");
    result += node_keeps_its_secret(gobj, "acc02", SECRET_MARK "-02");
    json_t *node = gobj_get_node(priv->gobj_node, "accounts",
        json_pack("{s:s}", "id", "acc02"), json_pack("{s:b}", "show_hidden", 1), gobj);
    if(!holds(node, SECRET_MARK "-02")) {
        result += fail(gobj, "a C caller of the treedb did not get the hidden column", "", "gobj_get_node", 0);
    }
    JSON_DECREF(node)

    /*-----------------------------------------------*
     *  treedb_mask_hidden_cols()
     *-----------------------------------------------*/
    json_t *record = json_pack("{s:s, s:s, s:s}", "id", "x", "name", "X", "secret", SECRET_MARK);
    json_t *shown = treedb_mask_hidden_cols(priv->tranger, "accounts", json_incref(record));
    if(shown == record || !json_is_null(json_object_get(shown, "secret")) ||
            strcmp(json_string_value(json_object_get(shown, "name")), "X")!=0 ||
            !holds(record, SECRET_MARK)) {
        result += fail(gobj, "a record with a hidden column is answered as a masked copy", "", "treedb_mask_hidden_cols", 0);
    }
    JSON_DECREF(shown)
    JSON_DECREF(record)

    struct {
        const char *topic_name;
        const char *record;
    } same[] = {
        {"accounts",        "{'id':'x', 'name':'X'}"},              /*  holds no hidden column  */
        {"accounts",        "{'id':'x', 'secret':null}"},           /*  already null  */
        {"accounts",        "['secret']"},                          /*  no record  */
        {"notes",           "{'id':'x', 'secret':'" PLAIN_MARK "'}"},   /*  a topic with no columns  */
        {"no_such_topic",   "{'id':'x', 'secret':'" PLAIN_MARK "'}"},   /*  a topic that is not open  */
        {"",                "{'id':'x', 'secret':'" PLAIN_MARK "'}"},
        {0, 0}
    };
    for(int i=0; same[i].topic_name; i++) {
        char bf[128];
        snprintf(bf, sizeof(bf), "%s", same[i].record);
        helper_quote2doublequote(bf);
        record = legalstring2json(bf, TRUE);
        shown = treedb_mask_hidden_cols(priv->tranger, same[i].topic_name, json_incref(record));
        if(shown != record) {
            result += fail(gobj, same[i].record, same[i].topic_name, "treedb_mask_hidden_cols", 0);
        }
        JSON_DECREF(shown)
        JSON_DECREF(record)
    }

    /*-----------------------------------------------*
     *  The treedb published its writes too
     *-----------------------------------------------*/
    if(priv->node_events == 0) {
        result += fail(gobj, "the treedb published no event", "", "", 0);
    }

    if(result == 0) {
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "All c_tranger hidden tests PASSED",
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

    priv->node_events++;
    if(holds(kw, SECRET_MARK)) {
        fail(gobj, "a treedb event carries a hidden column", "", event, 0);
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  A push of the C_TRANGER: of the live list, or of the feed
 ***************************************************************************/
PRIVATE int ac_record_added(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->feed_events++;
    if(holds(kw, SECRET_MARK)) {
        fail(gobj, "a push of the tranger carries a hidden column",
            kw_get_str(gobj, kw, "rt_id", "", 0), event, 0);
    }
    json_t *record = json_object_get(kw, "record");
    if(holds(json_object_get(record, "name"), "Account 0") &&
            json_is_null(json_object_get(record, "secret"))) {
        priv->feed_named++;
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
};

GOBJ_DEFINE_GCLASS(C_TEST_TRANGER_HIDDEN);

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
        /*  The C_NODE and the C_TRANGER below us publish these to their
         *  parent. */
        {EV_TREEDB_NODE_CREATED,    ac_node_written,    0},
        {EV_TREEDB_NODE_UPDATED,    ac_node_written,    0},
        {EV_TREEDB_NODE_DELETED,    ac_node_written,    0},
        {EV_TREEDB_NODE_LINKED,     ac_node_written,    0},
        {EV_TREEDB_NODE_UNLINKED,   ac_node_written,    0},
        {EV_TRANGER_RECORD_ADDED,   ac_record_added,    0},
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
        {EV_TRANGER_RECORD_ADDED,   0},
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
PUBLIC int register_c_test_tranger_hidden(void)
{
    return create_gclass(C_TEST_TRANGER_HIDDEN);
}
