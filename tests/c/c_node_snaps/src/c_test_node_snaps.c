/***********************************************************************
 *          C_TEST_NODE_SNAPS.C
 *
 *          GClass to test that the snaps of a treedb are written by its
 *          snap commands only
 *
 *          A row of __snaps__ is the state of the treedb, not data: its id
 *          is the tag of the records the snap froze (16 bits) and its
 *          `active` says what the next open loads. Up to 7.33.0 the
 *          generic node commands wrote it as any topic: create-node with
 *          `active` true left every topic empty at the next start, a
 *          numeric id past 0xFFFE made every later shoot-snap a critical
 *          error, and delete-node erased a snap, the active one too, with
 *          `delete` alone.
 *
 *          Verified here, with a checker that grants by user name:
 *
 *              - create-node, update-node (plain and with `create`) and
 *                import-db (abort and overwrite) on __snaps__ are refused
 *                with -1 and one warning each, to a user with every
 *                permission, and write nothing;
 *              - the permission comes first: a user without it gets -403
 *                and raises no warning;
 *              - the refused creates did not move the counter of the snap
 *                ids: the next shoot-snap works and gets the next id;
 *              - delete-node on __snaps__ is remove-snap by id: it asks
 *                `create` besides `delete` (-403 with `delete` alone), it
 *                refuses the active snap, and it deletes one that is not;
 *              - the other topics are written as before, a delete of them
 *                with `delete` alone;
 *              - a C caller is not asked: gobj_delete_node() deletes a
 *                snap, as C_TREEDB's tests do with a snapshot of the
 *                schemas;
 *              - a store whose snap ids are spent (an id 65534 written
 *                before this fix): shoot-snap answers -1 with one error,
 *                creates no row and does not raise the counter. It was a
 *                critical error at every shot;
 *              - snap-content whose records are not all read (a file that
 *                fails) answers -1, of one topic and of all of them. It
 *                answered 0 with the records read, and who asked took the
 *                others for records out of the snap.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>

#include "c_test_node_snaps.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define TREEDB_NAME "treedb_snaps_test"

/***************************************************************************
 *              Structures
 ***************************************************************************/

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE BOOL snap_load_fails = FALSE;

json_t *__real_tranger2_open_list(
    json_t *tranger,
    const char *topic_name,
    json_t *match_cond,
    json_t *extra,
    const char *rt_id,
    BOOL rt_by_disk,
    const char *creator
);
json_t *__wrap_tranger2_open_list(
    json_t *tranger,
    const char *topic_name,
    json_t *match_cond,
    json_t *extra,
    const char *rt_id,
    BOOL rt_by_disk,
    const char *creator
);

/*
 *  The walk of the records of a snap says that a file could not be read
 */
json_t *__wrap_tranger2_open_list(
    json_t *tranger,
    const char *topic_name,
    json_t *match_cond,
    json_t *extra,
    const char *rt_id,
    BOOL rt_by_disk,
    const char *creator
)
{
    json_t *rt = __real_tranger2_open_list(
        tranger, topic_name, match_cond, extra, rt_id, rt_by_disk, creator
    );
    if(rt && snap_load_fails && rt_id && strncmp(rt_id, "snap-content-", 13)==0) {
        json_object_set_new(rt, "load_failed", json_true());
    }
    return rt;
}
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
 *  Schema for the test treedb: one plain topic
 ***************************************************************************/
PRIVATE char schema_snaps_test[] = "\
{                                                                   \n\
    'topics': [                                                     \n\
        {                                                           \n\
            'topic_name': 'items',                                  \n\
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
    build_path(path_database, sizeof(path_database), path_root, "c_node_snaps", NULL);
    rmrdir(path_database);

    json_t *jn_tranger = json_pack("{s:s, s:s, s:b, s:i}",
        "path", path_root,
        "database", "c_node_snaps",
        "master", 1,
        "on_critical_error", LOG_OPT_TRACE_STACK
    );
    priv->tranger = tranger2_startup(0, jn_tranger, 0);

    helper_quote2doublequote(schema_snaps_test);
    json_t *jn_schema = legalstring2json(schema_snaps_test, TRUE);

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
 *  What an answer must be
 ***************************************************************************/
typedef enum {
    DONE        = 1,    /*  result 0  */
    FORBIDDEN   = 2,    /*  result -403  */
    REFUSED     = 3,    /*  result -1  */
} answer_t;

/***************************************************************************
 *  Run `command` on the C_NODE as `user` and check its answer. `says`,
 *  when given, must be in the dump of the answer. `kw_` is a json with
 *  single quotes.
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

    char bf[1024];
    snprintf(bf, sizeof(bf), "%s", kw_);
    helper_quote2doublequote(bf);
    json_t *kw = legalstring2json(bf, TRUE);
    json_object_set_new(kw, "__username__", json_string(user));

    json_t *resp = gobj_command(priv->gobj_node, command, kw, gobj);
    int ret = (int)kw_get_int(gobj, resp, "result", -99, 0);
    char *dump = json_dumps(resp, JSON_COMPACT|JSON_ENCODE_ANY);

    int failed = 0;
    switch(answer) {
        case DONE:
            if(ret != 0) {
                failed = fail(gobj, "the command failed", user, command, ret);
            }
            break;
        case FORBIDDEN:
            if(ret != -403) {
                failed = fail(gobj, "the command was not refused with -403", user, command, ret);
            }
            break;
        case REFUSED:
            if(ret != -1) {
                failed = fail(gobj, "the command was not refused with -1", user, command, ret);
            }
            break;
    }
    if(!failed && says && (!dump || !strstr(dump, says))) {
        failed = fail(gobj, says, user, command, ret);
    }
    GBMEM_FREE(dump)
    JSON_DECREF(resp)
    return failed;
}

/***************************************************************************
 *  The row `id` of __snaps__, NOT yours, or NULL
 ***************************************************************************/
PRIVATE json_t *snap_row(hgobj gobj, const char *id)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    return treedb_get_node(priv->tranger, TREEDB_NAME, "__snaps__", id);
}

/***************************************************************************
 *  The rows of __snaps__
 ***************************************************************************/
PRIVATE int snaps_count(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *snaps = treedb_list_snaps(priv->tranger, TREEDB_NAME, 0);
    int count = (int)json_array_size(snaps);
    JSON_DECREF(snaps)
    return count;
}

/***************************************************************************
 *  Run all tests -- called from the timer callback inside the event loop
 ***************************************************************************/
PRIVATE int run_tests(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    int result = 0;

    /*-----------------------------------------------*
     *  Fixture: two items, and a snap of them
     *-----------------------------------------------*/
    treedb_create_node(priv->tranger, TREEDB_NAME, "items",
        json_pack("{s:s, s:s}", "id", "item1", "name", "Item 1"));
    treedb_create_node(priv->tranger, TREEDB_NAME, "items",
        json_pack("{s:s, s:s}", "id", "item2", "name", "Item 2"));
    result += expect(gobj, "owner", "shoot-snap", "{'name':'s1'}", DONE, "Snap 's1' shot");
    if(!snap_row(gobj, "1") || snaps_count(gobj) != 1) {
        result += fail(gobj, "the first snap is not the row '1' of __snaps__", "owner", "shoot-snap", 0);
    }

    /*-----------------------------------------------*
     *  The content of the snap: whole, or refused
     *-----------------------------------------------*/
    result += expect(gobj, "owner", "snap-content", "{'name':'s1','topic_name':'items'}",
        DONE, "(2 records)");
    result += expect(gobj, "owner", "snap-content", "{'name':'s1'}", DONE, "item2");
    snap_load_fails = TRUE;
    result += expect(gobj, "owner", "snap-content", "{'name':'s1','topic_name':'items'}",
        REFUSED, "cannot read the content of snap 1 in topic 'items'");
    result += expect(gobj, "owner", "snap-content", "{'name':'s1'}",
        REFUSED, "cannot read the content of snap 1");
    snap_load_fails = FALSE;

    /*-----------------------------------------------*
     *  The permission first: -403, and no warning
     *-----------------------------------------------*/
    result += expect(gobj, "reader", "create-node",
        "{'topic_name':'__snaps__', 'record':{'id':'4242','name':'x','date':'x','active':true}}",
        FORBIDDEN, NULL);
    result += expect(gobj, "reader", "update-node",
        "{'topic_name':'__snaps__', 'record':{'id':'1','active':true}}",
        FORBIDDEN, NULL);
    result += expect(gobj, "editor", "import-db",
        "{'content64':'eyJfX3NuYXBzX18iOlt7ImlkIjoiODgiLCJuYW1lIjoieiIsImRhdGUiOiJ6IiwiYWN0aXZlIjp0cnVlfV19'}",
        FORBIDDEN, NULL);

    /*-----------------------------------------------*
     *  create-node: an active snap no record is
     *  tagged with, an id past the 16 bits of a
     *  tag, and a row with the next id
     *-----------------------------------------------*/
    const char *only = "written by the snap commands only";
    result += expect(gobj, "creator", "create-node",
        "{'topic_name':'__snaps__', 'record':{'id':'4242','name':'x','date':'x','active':true}}",
        REFUSED, only);
    result += expect(gobj, "owner", "create-node",
        "{'topic_name':'__snaps__', 'record':{'id':'70000','name':'y','date':'y','active':false}}",
        REFUSED, only);
    result += expect(gobj, "owner", "create-node",
        "{'topic_name':'__snaps__', 'record':{'name':'w','date':'w','active':false}}",
        REFUSED, only);
    if(snap_row(gobj, "4242") || snap_row(gobj, "70000") || snaps_count(gobj) != 1) {
        result += fail(gobj, "a refused create-node wrote a row of __snaps__", "", "create-node", 0);
    }

    /*-----------------------------------------------*
     *  update-node: activating by hand, and the
     *  upsert
     *-----------------------------------------------*/
    result += expect(gobj, "editor", "update-node",
        "{'topic_name':'__snaps__', 'record':{'id':'1','active':true}}",
        REFUSED, only);
    result += expect(gobj, "owner", "update-node",
        "{'topic_name':'__snaps__', 'record':{'id':'77','name':'u','date':'u','active':true},"
        " 'options':{'create':true}}",
        REFUSED, only);
    if(snap_row(gobj, "77") || kw_get_bool(gobj, snap_row(gobj, "1"), "active", 0, 0)) {
        result += fail(gobj, "a refused update-node wrote a row of __snaps__", "", "update-node", 0);
    }

    /*-----------------------------------------------*
     *  import-db: {"__snaps__": [{"id": "88", ...,
     *  "active": true}]}, and the same for the id
     *  "1" in overwrite mode
     *-----------------------------------------------*/
    result += expect(gobj, "owner", "import-db",
        "{'content64':'eyJfX3NuYXBzX18iOlt7ImlkIjoiODgiLCJuYW1lIjoieiIsImRhdGUiOiJ6IiwiYWN0aXZlIjp0cnVlfV19'}",
        REFUSED, only);
    result += expect(gobj, "owner", "import-db",
        "{'content64':'eyJfX3NuYXBzX18iOlt7ImlkIjoiMSIsIm5hbWUiOiJzMSIsImRhdGUiOiJ6IiwiYWN0aXZlIjp0cnVlfV19',"
        " 'if-resource-exists':'overwrite'}",
        REFUSED, only);
    if(snap_row(gobj, "88") || kw_get_bool(gobj, snap_row(gobj, "1"), "active", 0, 0) ||
            snaps_count(gobj) != 1) {
        result += fail(gobj, "a refused import-db wrote a row of __snaps__", "", "import-db", 0);
    }

    /*-----------------------------------------------*
     *  Nothing moved the counter of the snap ids:
     *  the next shot works, and it is the snap 2
     *-----------------------------------------------*/
    result += expect(gobj, "owner", "shoot-snap", "{'name':'s2'}", DONE, "Snap 's2' shot");
    if(!snap_row(gobj, "2") || snaps_count(gobj) != 2) {
        result += fail(gobj, "the second snap is not the row '2' of __snaps__", "owner", "shoot-snap", 0);
    }

    /*-----------------------------------------------*
     *  delete-node on __snaps__ is remove-snap by
     *  id: `delete` and `create`, never the active
     *-----------------------------------------------*/
    result += expect(gobj, "deleter", "delete-node",
        "{'topic_name':'__snaps__', 'record':{'id':'2'}}", FORBIDDEN, NULL);
    result += expect(gobj, "owner", "activate-snap", "{'name':'s2'}", DONE, NULL);
    result += expect(gobj, "keeper", "delete-node",
        "{'topic_name':'__snaps__', 'record':{'id':'2'}}", REFUSED, "it is active, deactivate it first");
    if(!snap_row(gobj, "2")) {
        result += fail(gobj, "a refused delete-node deleted a snap", "", "delete-node", 0);
    }
    result += expect(gobj, "owner", "deactivate-snap", "{}", DONE, NULL);
    result += expect(gobj, "keeper", "delete-node",
        "{'topic_name':'__snaps__', 'record':{'id':'2'}}", DONE, "Node deleted");
    if(snap_row(gobj, "2") || snaps_count(gobj) != 1) {
        result += fail(gobj, "delete-node did not delete a snap that is not active", "keeper", "delete-node", 0);
    }

    /*-----------------------------------------------*
     *  The other topics, as before
     *-----------------------------------------------*/
    result += expect(gobj, "creator", "create-node",
        "{'topic_name':'items', 'record':{'id':'item3','name':'Item 3'}}", DONE, "Item 3");
    result += expect(gobj, "editor", "update-node",
        "{'topic_name':'items', 'record':{'id':'item3','name':'Item 3 bis'}}", DONE, "Item 3 bis");
    result += expect(gobj, "deleter", "delete-node",
        "{'topic_name':'items', 'record':{'id':'item3'}}", DONE, "Node deleted");

    /*-----------------------------------------------*
     *  A C caller is not asked
     *-----------------------------------------------*/
    if(gobj_delete_node(priv->gobj_node, "__snaps__",
            json_pack("{s:s}", "id", "1"), 0, gobj) < 0 || snaps_count(gobj) != 0) {
        result += fail(gobj, "a C caller could not delete a snap", "", "gobj_delete_node", 0);
    }

    /*-----------------------------------------------*
     *  A store whose snap ids are spent: no shot,
     *  no row, no critical, and the counter stays
     *-----------------------------------------------*/
    treedb_create_node(priv->tranger, TREEDB_NAME, "__snaps__",
        json_pack("{s:s, s:s, s:s, s:b}", "id", "65534", "name", "old", "date", "old", "active", 0));
    json_int_t counter = kw_get_int(gobj, tranger2_topic(priv->tranger, "__snaps__"), "last_rowid_id", 0, 0);
    result += expect(gobj, "owner", "shoot-snap", "{'name':'s3'}", REFUSED, "cannot shoot snap 's3'");
    if(snaps_count(gobj) != 1 || counter != 2 ||
            kw_get_int(gobj, tranger2_topic(priv->tranger, "__snaps__"), "last_rowid_id", 0, 0) != counter) {
        result += fail(gobj, "a shot with the snap ids spent wrote a row or raised the counter",
            "owner", "shoot-snap", (int)counter);
    }

    /*-----------------------------------------------*
     *  The writes above were published
     *-----------------------------------------------*/
    if(priv->events == 0) {
        result += fail(gobj, "the treedb published no event", "", "", 0);
    }

    if(result == 0) {
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "All c_node snaps tests PASSED",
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

GOBJ_DEFINE_GCLASS(C_TEST_NODE_SNAPS);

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
PUBLIC int register_c_test_node_snaps(void)
{
    return create_gclass(C_TEST_NODE_SNAPS);
}
