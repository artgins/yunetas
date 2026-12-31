/***********************************************************************
 *          C_TEST_LINK_EVENTS.C
 *
 *          GClass to test EV_TREEDB_NODE_LINKED/UNLINKED at c_node level
 *
 *          Verifies that with C_NODE's `with_link_events` attribute (on by
 *          default, the C_NODE here is created without it),
 *          link/unlink operations publish EV_TREEDB_NODE_LINKED and
 *          EV_TREEDB_NODE_UNLINKED events through the GObj event system,
 *          and that an update-node with autolink moves only the links
 *          that change and saves the record even when a link fails.
 *
 *          And import-db / export-db: an import counts its errors by cause,
 *          a link it cannot make is a `link failure`, an import that
 *          aborts or fails answers -1; export-db names its file with the
 *          integer schema_version; a content that is not json is the
 *          peer's, a warning that names it. snap-content reads only the
 *          topics of its treedb. delete-node of a key with pkey2 instances
 *          (its own treedb, reopened): a lookup of the primary's value is
 *          the primary, a refused delete leaves every instance.
 *
 *          Copyright (c) 2024-2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>
#include <sys/stat.h>

#include "c_test_link_events.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/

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
SDATA (DTP_STRING,      "peername",         SDF_RD,             "test-peer", "the peer a command comes from, as a transport says it: import-db names it when its content is not json"),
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

    int linked_count;
    int unlinked_count;
    int created_count;
    int updated_count;
    int deleted_count;

    char last_linked_hook[64];
    char last_linked_parent_topic[64];
    char last_linked_child_topic[64];
    char last_linked_parent_id[64];
    char last_linked_child_id[64];

    char last_unlinked_hook[64];
    char last_unlinked_parent_id[64];
    char last_unlinked_child_id[64];
} PRIVATE_DATA;

/***************************************************************************
 *  Schema for test treedb — minimal: departments + users
 ***************************************************************************/
PRIVATE char schema_link_test[] = "\
{                                                                   \n\
    'schema_version': 1,                                            \n\
    'topics': [                                                     \n\
        {                                                           \n\
            'topic_name': 'users',                                  \n\
            'pkey': 'id',                                           \n\
            'system_flag': 'sf_string_key',                         \n\
            'cols': {                                               \n\
                'id': {                                             \n\
                    'header': 'Id',                                 \n\
                    'fillspace': 20,                                \n\
                    'type': 'string',                               \n\
                    'flag': ['persistent','required']               \n\
                },                                                  \n\
                'username': {                                       \n\
                    'header': 'User Name',                          \n\
                    'fillspace': 20,                                \n\
                    'type': 'string',                               \n\
                    'flag': ['persistent','required']               \n\
                },                                                  \n\
                'departments': {                                    \n\
                    'header': 'Department',                         \n\
                    'fillspace': 20,                                \n\
                    'type': 'array',                                \n\
                    'flag': ['fkey']                                \n\
                }                                                   \n\
            }                                                       \n\
        },                                                          \n\
        {                                                           \n\
            'topic_name': 'departments',                            \n\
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
                    'flag': ['persistent','required']               \n\
                },                                                  \n\
                'department_id': {                                  \n\
                    'header': 'Top Department',                     \n\
                    'fillspace': 20,                                \n\
                    'type': 'string',                               \n\
                    'flag': ['fkey']                                \n\
                },                                                  \n\
                'departments': {                                    \n\
                    'header': 'Departments',                        \n\
                    'fillspace': 20,                                \n\
                    'type': 'object',                               \n\
                    'flag': ['hook'],                               \n\
                    'hook': {                                       \n\
                        'departments': 'department_id'              \n\
                    }                                               \n\
                },                                                  \n\
                'users': {                                          \n\
                    'header': 'Users',                              \n\
                    'fillspace': 20,                                \n\
                    'type': 'array',                                \n\
                    'flag': ['hook'],                               \n\
                    'hook': {                                       \n\
                        'users': 'departments'                      \n\
                    }                                               \n\
                }                                                   \n\
            }                                                       \n\
        }                                                           \n\
    ]                                                               \n\
}                                                                   \n\
";

/***************************************************************************
 *  Schema for the delete-node of a key with instances (test 21): parents
 *  with a pkey2 ("version") and a list hook, kids with the fkey
 ***************************************************************************/
#define PKEY2_DATABASE  "c_node_link_events_pkey2"
#define PKEY2_TREEDB    "treedb_pkey2_test"

PRIVATE char schema_pkey2_test[] = "\
{                                                                   \n\
    'schema_version': 1,                                            \n\
    'topics': [                                                     \n\
        {                                                           \n\
            'topic_name': 'parents',                                \n\
            'pkey': 'id',                                           \n\
            'pkey2s': 'version',                                    \n\
            'system_flag': 'sf_string_key',                         \n\
            'cols': {                                               \n\
                'id': {                                             \n\
                    'header': 'Id',                                 \n\
                    'type': 'string',                               \n\
                    'flag': ['persistent','required']               \n\
                },                                                  \n\
                'version': {                                        \n\
                    'header': 'Version',                            \n\
                    'type': 'string',                               \n\
                    'flag': ['persistent','required']               \n\
                },                                                  \n\
                'kids': {                                           \n\
                    'header': 'Kids',                               \n\
                    'type': 'array',                                \n\
                    'flag': ['hook'],                               \n\
                    'hook': {                                       \n\
                        'kids': 'parent'                            \n\
                    }                                               \n\
                }                                                   \n\
            }                                                       \n\
        },                                                          \n\
        {                                                           \n\
            'topic_name': 'kids',                                   \n\
            'pkey': 'id',                                           \n\
            'system_flag': 'sf_string_key',                         \n\
            'cols': {                                               \n\
                'id': {                                             \n\
                    'header': 'Id',                                 \n\
                    'type': 'string',                               \n\
                    'flag': ['persistent','required']               \n\
                },                                                  \n\
                'parent': {                                         \n\
                    'header': 'Parent',                             \n\
                    'type': 'string',                               \n\
                    'flag': ['fkey']                                \n\
                }                                                   \n\
            }                                                       \n\
        },                                                          \n\
        {                                                           \n\
            'topic_name': 'builds',                                 \n\
            'pkey': 'id',                                           \n\
            'pkey2s': ['release', 'build'],                         \n\
            'system_flag': 'sf_string_key',                         \n\
            'cols': {                                               \n\
                'id': {                                             \n\
                    'header': 'Id',                                 \n\
                    'type': 'string',                               \n\
                    'flag': ['persistent','required']               \n\
                },                                                  \n\
                'release': {                                        \n\
                    'header': 'Release',                            \n\
                    'type': 'string',                               \n\
                    'flag': ['persistent','required']               \n\
                },                                                  \n\
                'build': {                                          \n\
                    'header': 'Build',                              \n\
                    'type': 'string',                               \n\
                    'flag': ['persistent','required']               \n\
                }                                                   \n\
            }                                                       \n\
        }                                                           \n\
    ]                                                               \n\
}                                                                   \n\
";

/***************************************************************************
 *              Framework Methods
 ***************************************************************************/
PRIVATE void mt_create(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*
     *  Prepare paths
     */
    const char *home = getenv("HOME");
    char path_root[PATH_MAX];
    build_path(path_root, sizeof(path_root), home, "tests_yuneta", NULL);
    mkrdir(path_root, 02770);

    char path_database[PATH_MAX];
    build_path(path_database, sizeof(path_database), path_root, "c_node_link_events", NULL);
    rmrdir(path_database);

    /*
     *  Start tranger
     */
    json_t *jn_tranger = json_pack("{s:s, s:s, s:b, s:i}",
        "path", path_root,
        "database", "c_node_link_events",
        "master", 1,
        "on_critical_error", LOG_OPT_TRACE_STACK
    );
    priv->tranger = tranger2_startup(0, jn_tranger, 0);

    /*
     *  Create C_NODE child WITHOUT with_link_events: it is on by default
     */
    helper_quote2doublequote(schema_link_test);
    json_t *jn_schema = legalstring2json(schema_link_test, TRUE);

    json_t *kw_resource = json_pack("{s:I, s:s, s:o, s:i}",
        "tranger", (json_int_t)(uintptr_t)priv->tranger,
        "treedb_name", "treedb_link_test",
        "treedb_schema", jn_schema,
        "exit_on_error", LOG_OPT_TRACE_STACK
    );

    priv->gobj_node = gobj_create_pure_child(
        "test_node",
        C_NODE,
        kw_resource,
        gobj
    );

    /*
     *  Create a timer to trigger tests from within the event loop
     */
    priv->timer = gobj_create_pure_child(gobj_name(gobj), C_TIMER, 0, gobj);
}

PRIVATE int mt_start(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_start(priv->gobj_node);
    gobj_start(priv->timer);

    return 0;
}

PRIVATE int mt_stop(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    clear_timeout(priv->timer);
    gobj_stop(priv->gobj_node);

    return 0;
}

PRIVATE int mt_play(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*
     *  Fire a one-shot timer to run tests inside the event loop
     */
    set_timeout(priv->timer, 100);

    return 0;
}

/***************************************************************************
 *  Reset the event counters
 ***************************************************************************/
PRIVATE void reset_counters(PRIVATE_DATA *priv)
{
    priv->linked_count = 0;
    priv->unlinked_count = 0;
    priv->created_count = 0;
    priv->updated_count = 0;
    priv->deleted_count = 0;
}

/***************************************************************************
 *  Log a failure when an event counter is not what the test expects
 ***************************************************************************/
PRIVATE int expect_count(
    hgobj gobj,
    const char *test,
    const char *counter,
    int expected,
    int got
)
{
    if(got == expected) {
        return 0;
    }
    gobj_log_error(gobj, 0,
        "function", "%s", __FUNCTION__,
        "msgset", "%s", MSGSET_INTERNAL,
        "msg", "%s", "TEST FAIL: wrong event count",
        "test", "%s", test,
        "counter", "%s", counter,
        "expected", "%d", expected,
        "got", "%d", got,
        NULL
    );
    return -1;
}

/***************************************************************************
 *  update-node of alice with autolink, the way a client sends it
 ***************************************************************************/
PRIVATE json_t *update_alice_with_autolink( // Return is YOURS
    hgobj gobj,
    const char *username,
    json_t *departments     // owned
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    return gobj_update_node(
        priv->gobj_node,
        "users",
        json_pack("{s:s, s:s, s:o}",
            "id", "alice",
            "username", username,
            "departments", departments
        ),
        json_pack("{s:b}", "autolink", 1),
        gobj
    );
}

/***************************************************************************
 *  The record is saved ONCE and the link that did not change is still there
 ***************************************************************************/
PRIVATE int expect_alice_saved(
    hgobj gobj,
    const char *test,
    json_t *alice,          // NOT owned, pure node
    const char *username,
    const char *kept_ref,
    json_int_t g_rowid
)
{
    int ret = 0;

    if(strcmp(kw_get_str(gobj, alice, "username", "", 0), username) != 0) {
        gobj_log_error(gobj, 0,
            "function", "%s", __FUNCTION__,
            "msgset", "%s", MSGSET_INTERNAL,
            "msg", "%s", "TEST FAIL: the record was not updated",
            "test", "%s", test,
            "expected", "%s", username,
            "got", "%s", kw_get_str(gobj, alice, "username", "", 0),
            NULL
        );
        ret += -1;
    }
    if(kw_get_int(gobj, alice, "__md_treedb__`g_rowid", 0, 0) != g_rowid) {
        gobj_log_error(gobj, 0,
            "function", "%s", __FUNCTION__,
            "msgset", "%s", MSGSET_INTERNAL,
            "msg", "%s", "TEST FAIL: the record was not saved once",
            "test", "%s", test,
            "expected", "%d", (int)g_rowid,
            "got", "%d", (int)kw_get_int(gobj, alice, "__md_treedb__`g_rowid", 0, 0),
            NULL
        );
        ret += -1;
    }
    if(!json_str_in_list(gobj, kw_get_dict_value(gobj, alice, "departments", 0, 0), kept_ref, FALSE)) {
        gobj_log_error(gobj, 0,
            "function", "%s", __FUNCTION__,
            "msgset", "%s", MSGSET_INTERNAL,
            "msg", "%s", "TEST FAIL: a link that did not change was lost",
            "test", "%s", test,
            "ref", "%s", kept_ref,
            NULL
        );
        ret += -1;
    }

    return ret;
}

/***************************************************************************
 *  Run all tests — called from timer callback inside the event loop
 ***************************************************************************/
/***************************************************************************
 *  Test 21 helpers: a tranger and a C_NODE of their own, over a database
 *  that is closed and opened again: a load from DISK
 ***************************************************************************/
PRIVATE json_t *pkey2_tranger_start(void)
{
    char path_root[PATH_MAX];
    build_path(path_root, sizeof(path_root), getenv("HOME"), "tests_yuneta", NULL);
    json_t *jn_tranger = json_pack("{s:s, s:s, s:b, s:i}",
        "path", path_root,
        "database", PKEY2_DATABASE,
        "master", 1,
        "on_critical_error", LOG_OPT_TRACE_STACK
    );
    return tranger2_startup(0, jn_tranger, 0);
}

PRIVATE json_t *pkey2_reopen(hgobj gobj_node, json_t *tranger)
{
    gobj_stop(gobj_node);   // closes the treedb
    tranger2_shutdown(tranger);
    tranger = pkey2_tranger_start();
    gobj_write_pointer_attr(gobj_node, "tranger", tranger);
    gobj_start(gobj_node);
    return tranger;
}

PRIVATE int pkey2_check(hgobj gobj, BOOL ok, const char *what)
{
    if(!ok) {
        gobj_log_error(gobj, 0,
            "function", "%s", __FUNCTION__,
            "msgset", "%s", MSGSET_INTERNAL,
            "msg", "%s", "TEST FAIL: delete-node of a key with instances",
            "what", "%s", what,
            NULL
        );
        return -1;
    }
    return 0;
}

PRIVATE BOOL pkey2_kids_holds(json_t *parent, json_t *kid)
{
    size_t idx; json_t *v;
    json_array_foreach(json_object_get(parent, "kids"), idx, v) {
        if(v == kid) {
            return TRUE;
        }
    }
    return FALSE;
}

/***************************************************************************
 *  Test 21: C_NODE's delete-node of a key with instances.
 *
 *  mt_delete_node() deletes the instances the kw names that are not the
 *  primary, then the primary (treedb_delete_node(), every instance of the
 *  key). It relies on a pkey2 lookup of the PRIMARY's value answering the
 *  primary node itself. Up to 7.25.4 it did not after a load (it answered a
 *  copy): a delete-node {id, version of the primary}, without force, of a
 *  key with a child, tombstoned the rows of the primary's version and then
 *  was refused -- after the next open the key was back at an older version
 *  and its links were gone.
 *
 *  P/v1, then P/v2 (in memory the primary stays P/v1), kid a hangs from P.
 *  Before and after a reopen (where P/v2, the newest row, is the primary)
 *  the lookup of the primary's value answers the primary; delete-node
 *  {P, v2} without force is refused and, after a reopen, both instances
 *  and the link are there. delete-node {P, v1}, an instance that is not the
 *  primary, deletes that instance alone.
 *
 *  A delete that names an instance that is not there deletes nothing. Up to
 *  7.44.5 it deleted the whole key.
 ***************************************************************************/
PRIVATE int snap_answer(hgobj gobj, hgobj gobj_node, const char *command, const char *name)
{
    json_t *jn_resp = gobj_command(gobj_node, command, json_pack("{s:s}", "name", name), gobj);
    int result = (int)kw_get_int(gobj, jn_resp, "result", -1, 0);
    JSON_DECREF(jn_resp)
    return result;
}

PRIVATE int test_delete_node_of_primary_instance(hgobj gobj)
{
    int result = 0;

    char path_root[PATH_MAX];
    char path_database[PATH_MAX];
    build_path(path_root, sizeof(path_root), getenv("HOME"), "tests_yuneta", NULL);
    build_path(path_database, sizeof(path_database), path_root, PKEY2_DATABASE, NULL);
    rmrdir(path_database);

    json_t *tranger = pkey2_tranger_start();
    helper_quote2doublequote(schema_pkey2_test);
    hgobj gobj_node = gobj_create_pure_child(
        "test_node_pkey2",
        C_NODE,
        json_pack("{s:I, s:s, s:o, s:i}",
            "tranger", (json_int_t)(uintptr_t)tranger,
            "treedb_name", PKEY2_TREEDB,
            "treedb_schema", legalstring2json(schema_pkey2_test, TRUE),
            "exit_on_error", LOG_OPT_TRACE_STACK
        ),
        gobj
    );
    gobj_start(gobj_node);

    json_t *p1 = treedb_create_node(tranger, PKEY2_TREEDB, "parents",
        json_pack("{s:s, s:s}", "id", "P", "version", "v1"));
    json_t *p2 = treedb_create_node(tranger, PKEY2_TREEDB, "parents",
        json_pack("{s:s, s:s}", "id", "P", "version", "v2"));
    json_t *a = treedb_create_node(tranger, PKEY2_TREEDB, "kids",
        json_pack("{s:s}", "id", "a"));
    result += pkey2_check(gobj, p1 && p2 && a, "the nodes were not created");
    json_t *P = treedb_get_node(tranger, PKEY2_TREEDB, "parents", "P");
    result += pkey2_check(gobj, P == p1, "a new instance P/v2 became the primary in memory");
    result += pkey2_check(gobj,
        treedb_get_instance(tranger, PKEY2_TREEDB, "parents", "version", "P", "v1") == P,
        "after the creates the lookup of P/v1 is not the primary"
    );
    result += pkey2_check(gobj,
        a && P && treedb_link_nodes(tranger, "kids", P, a) == 0,
        "cannot link P <- a"
    );

    /*
     *  Reopen: P/v2 wrote the newest row, it is the primary
     */
    tranger = pkey2_reopen(gobj_node, tranger);
    P = treedb_get_node(tranger, PKEY2_TREEDB, "parents", "P");
    result += pkey2_check(gobj,
        P && strcmp(kw_get_str(gobj, P, "version", "", 0), "v2") == 0,
        "after the reopen P/v2 is not the primary"
    );
    result += pkey2_check(gobj,
        treedb_get_instance(tranger, PKEY2_TREEDB, "parents", "version", "P", "v2") == P,
        "after the reopen the lookup of P/v2 is not the primary"
    );
    json_t *i1 = treedb_get_instance(tranger, PKEY2_TREEDB, "parents", "version", "P", "v1");
    result += pkey2_check(gobj, i1 && i1 != P, "after the reopen P/v1 is not an instance of its own");
    a = treedb_get_node(tranger, PKEY2_TREEDB, "kids", "a");
    result += pkey2_check(gobj, pkey2_kids_holds(P, a), "after the reopen P does not hold a");

    /*
     *  delete-node {P, v2}, without force, P holds a: refused, nothing goes
     */
    result += pkey2_check(gobj,
        gobj_delete_node(gobj_node, "parents",
            json_pack("{s:s, s:s}", "id", "P", "version", "v2"),
            json_object(),
            gobj
        ) < 0,
        "delete-node {P, v2} WITHOUT force went, with a hanging from P"
    );

    tranger = pkey2_reopen(gobj_node, tranger);
    P = treedb_get_node(tranger, PKEY2_TREEDB, "parents", "P");
    result += pkey2_check(gobj,
        P && strcmp(kw_get_str(gobj, P, "version", "", 0), "v2") == 0,
        "after a refused delete P is not at its version v2"
    );
    result += pkey2_check(gobj,
        treedb_get_instance(tranger, PKEY2_TREEDB, "parents", "version", "P", "v1") != NULL,
        "after a refused delete the instance P/v1 is gone"
    );
    a = treedb_get_node(tranger, PKEY2_TREEDB, "kids", "a");
    result += pkey2_check(gobj, pkey2_kids_holds(P, a), "after a refused delete P does not hold a");

    /*
     *  delete-node {P, v1}: the instance that is not the primary, alone
     */
    result += pkey2_check(gobj,
        gobj_delete_node(gobj_node, "parents",
            json_pack("{s:s, s:s}", "id", "P", "version", "v1"),
            json_object(),
            gobj
        ) == 0,
        "delete-node {P, v1} of the instance that is not the primary failed"
    );
    tranger = pkey2_reopen(gobj_node, tranger);
    P = treedb_get_node(tranger, PKEY2_TREEDB, "parents", "P");
    result += pkey2_check(gobj,
        treedb_get_instance(tranger, PKEY2_TREEDB, "parents", "version", "P", "v1") == NULL,
        "after delete-node {P, v1} the instance P/v1 is there"
    );
    result += pkey2_check(gobj,
        P && strcmp(kw_get_str(gobj, P, "version", "", 0), "v2") == 0,
        "after delete-node {P, v1} P/v2 is gone"
    );
    a = treedb_get_node(tranger, PKEY2_TREEDB, "kids", "a");
    result += pkey2_check(gobj, pkey2_kids_holds(P, a), "after delete-node {P, v1} P does not hold a");

    /*
     *  snap-content with no topic_name: "instance" is the value of the
     *  topic's pkey2s, whatever they are named: none, one, or two joined.
     *  A value that is no string is shown: the treedb says it is a fault
     *  of the data and does not refuse it, so it is written here on the
     *  topic, and a row with it empty would hide the record to look at.
     */
    result += pkey2_check(gobj,
        treedb_create_node(tranger, PKEY2_TREEDB, "builds",
            json_pack("{s:s, s:s, s:s}", "id", "M", "release", "r1", "build", "b1")) != NULL,
        "the node M of two pkey2s was not created"
    );
    json_t *jn_resp = gobj_command(gobj_node, "shoot-snap", json_pack("{s:s}", "name", "rows"), gobj);
    JSON_DECREF(jn_resp)
    json_t *jn_snaps = gobj_list_snaps(gobj_node, json_pack("{s:s}", "name", "rows"), gobj);
    json_int_t snap_id = kw_get_int(gobj, json_array_get(jn_snaps, 0), "id", 0, KW_WILD_NUMBER);
    JSON_DECREF(jn_snaps)
    md2_record_ex_t md = {0};
    result += pkey2_check(gobj,
        snap_id > 0 && tranger2_append_record(tranger, "builds", 0, (uint16_t)snap_id, &md,
            json_pack("{s:s, s:s, s:i}", "id", "N", "release", "r2", "build", 7)) >= 0,
        "the record N with a number in a pkey2 was not written"
    );
    jn_resp = gobj_command(gobj_node, "snap-content", json_pack("{s:s}", "name", "rows"), gobj);
    const char *instance_a = 0;
    const char *instance_p = 0;
    const char *instance_m = 0;
    const char *instance_n = 0;
    int idx; json_t *row;
    json_array_foreach(kw_get_list(gobj, jn_resp, "data", 0, 0), idx, row) {
        const char *key = kw_get_str(gobj, row, "key", "", 0);
        const char *instance = kw_get_str(gobj, row, "instance", "", 0);
        if(strcmp(key, "a")==0) {
            instance_a = instance;
        } else if(strcmp(key, "P")==0) {
            instance_p = instance;
        } else if(strcmp(key, "M")==0) {
            instance_m = instance;
        } else if(strcmp(key, "N")==0) {
            instance_n = instance;
        }
    }
    result += pkey2_check(gobj, instance_a && !*instance_a, "a topic with no pkey2 has an instance");
    result += pkey2_check(gobj, instance_p && strcmp(instance_p, "v2")==0, "the instance of one pkey2");
    result += pkey2_check(gobj, instance_m && strcmp(instance_m, "r1^b1")==0, "the instance of two pkey2s");
    result += pkey2_check(gobj, instance_n && strcmp(instance_n, "r2^7")==0,
        "the instance with a number in a pkey2"
    );
    result += pkey2_check(gobj,
        !json_object_get(json_array_get(kw_get_list(gobj, jn_resp, "data", 0, 0), 0), "file"),
        "a row has the file without with_file"
    );
    JSON_DECREF(jn_resp)

    /*
     *  with_file: the file of each record, the one that holds its bytes
     */
    jn_resp = gobj_command(gobj_node, "snap-content",
        json_pack("{s:s, s:b}", "name", "rows", "with_file", 1), gobj
    );
    BOOL files_ok = json_array_size(kw_get_list(gobj, jn_resp, "data", 0, 0)) > 0;
    json_array_foreach(kw_get_list(gobj, jn_resp, "data", 0, 0), idx, row) {
        const char *file = kw_get_str(gobj, row, "file", "", 0);
        struct stat st;
        if(stat(file, &st) != 0 ||
                (uint64_t)st.st_size < (uint64_t)kw_get_int(gobj, row, "offset", 0, 0) +
                    (uint64_t)kw_get_int(gobj, row, "size", 0, 0)) {
            files_ok = FALSE;
        }
    }
    result += pkey2_check(gobj, files_ok, "with_file does not name the file of each record");
    JSON_DECREF(jn_resp)

    /*
     *  remove-snap: refused while active; what the snap held can go; its
     *  id is not handed out again, and that lasts after a reopen
     */
    result += pkey2_check(gobj,
        snap_answer(gobj, gobj_node, "activate-snap", "rows") == 0,
        "activate-snap failed"
    );
    result += pkey2_check(gobj,
        snap_answer(gobj, gobj_node, "remove-snap", "rows") < 0,
        "remove-snap removed the active snap"
    );
    jn_resp = gobj_command(gobj_node, "deactivate-snap", json_object(), gobj);
    JSON_DECREF(jn_resp)
    json_t *M = treedb_get_node(tranger, PKEY2_TREEDB, "builds", "M");
    result += pkey2_check(gobj,
        M && gobj_delete_node(gobj_node, "builds",
            json_pack("{s:s}", "id", "M"), json_object(), gobj) < 0,
        "the snap did not hold M"
    );
    result += pkey2_check(gobj,
        snap_answer(gobj, gobj_node, "remove-snap", "no_such_snap") < 0,
        "remove-snap of a snap that does not exist"
    );
    result += pkey2_check(gobj,
        snap_answer(gobj, gobj_node, "remove-snap", "rows") == 0,
        "remove-snap failed"
    );
    jn_snaps = gobj_list_snaps(gobj_node, json_pack("{s:s}", "name", "rows"), gobj);
    result += pkey2_check(gobj, json_array_size(jn_snaps) == 0, "the removed snap is listed");
    JSON_DECREF(jn_snaps)

    /*
     *  An instance that is not there, by its only name or by one of two
     */
    result += pkey2_check(gobj,
        gobj_delete_node(gobj_node, "builds",
            json_pack("{s:s, s:s}", "id", "M", "release", "r9"), json_object(), gobj) < 0,
        "delete-node of an instance that is not there went"
    );
    result += pkey2_check(gobj,
        gobj_delete_node(gobj_node, "builds",
            json_pack("{s:s, s:s, s:s}", "id", "M", "release", "r1", "build", "b9"), json_object(), gobj) < 0,
        "delete-node with one of its two instances not there went"
    );
    result += pkey2_check(gobj,
        gobj_delete_node(gobj_node, "builds",
            json_pack("{s:s, s:i}", "id", "M", "release", 9), json_object(), gobj) < 0,
        "delete-node of an instance named with a number went"
    );
    result += pkey2_check(gobj,
        treedb_get_node(tranger, PKEY2_TREEDB, "builds", "M") != NULL,
        "the delete of an instance that is not there deleted the node"
    );
    result += pkey2_check(gobj,
        gobj_delete_node(gobj_node, "builds",
            json_pack("{s:s}", "id", "M"), json_object(), gobj) == 0,
        "a removed snap still holds M"
    );

    tranger = pkey2_reopen(gobj_node, tranger);
    jn_snaps = gobj_list_snaps(gobj_node, json_pack("{s:s}", "name", "rows"), gobj);
    result += pkey2_check(gobj, json_array_size(jn_snaps) == 0, "the removed snap is back after a reopen");
    JSON_DECREF(jn_snaps)
    result += pkey2_check(gobj,
        snap_answer(gobj, gobj_node, "shoot-snap", "after_rows") == 0,
        "the shot after remove-snap failed"
    );
    jn_snaps = gobj_list_snaps(gobj_node, json_pack("{s:s}", "name", "after_rows"), gobj);
    result += pkey2_check(gobj,
        kw_get_int(gobj, json_array_get(jn_snaps, 0), "id", 0, KW_WILD_NUMBER) > snap_id,
        "a new snap took the id of the removed one"
    );
    JSON_DECREF(jn_snaps)

    gobj_stop(gobj_node);
    gobj_destroy(gobj_node);
    tranger2_shutdown(tranger);

    return result;
}

PRIVATE int run_tests(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    int result = 0;
    const char *treedb_name = "treedb_link_test";

    /*
     *  C_NODE is started, treedb is open, callback is set with LINK_EVENTS.
     *  Events are published via gobj_publish_event → arrive at parent (us).
     */

    /*-----------------------------------------------*
     *  Test 1: Create nodes (no link events yet)
     *-----------------------------------------------*/
    json_t *dept1 = treedb_create_node(
        priv->tranger, treedb_name, "departments",
        json_pack("{s:s, s:s}", "id", "engineering", "name", "Engineering")
    );
    json_t *dept2 = treedb_create_node(
        priv->tranger, treedb_name, "departments",
        json_pack("{s:s, s:s}", "id", "research", "name", "Research")
    );
    json_t *user1 = treedb_create_node(
        priv->tranger, treedb_name, "users",
        json_pack("{s:s, s:s}", "id", "alice", "username", "alice_w")
    );

    /*
     *  Reset counters after creates (creates fire EV_TREEDB_NODE_CREATED)
     */
    priv->linked_count = 0;
    priv->unlinked_count = 0;
    priv->created_count = 0;
    priv->updated_count = 0;
    priv->deleted_count = 0;

    /*-----------------------------------------------*
     *  Test 2: Link dept1 -> departments -> dept2
     *  Should fire EV_TREEDB_NODE_LINKED
     *-----------------------------------------------*/
    treedb_link_nodes(priv->tranger, "departments", dept1, dept2);

    if(priv->linked_count != 1) {
        gobj_log_error(gobj, 0,
            "function", "%s", __FUNCTION__,
            "msgset", "%s", MSGSET_INTERNAL,
            "msg", "%s", "TEST FAIL: link dept->dept expected 1 linked event",
            "got", "%d", priv->linked_count,
            NULL
        );
        result += -1;
    }
    if(strcmp(priv->last_linked_hook, "departments") != 0) {
        gobj_log_error(gobj, 0,
            "function", "%s", __FUNCTION__,
            "msgset", "%s", MSGSET_INTERNAL,
            "msg", "%s", "TEST FAIL: wrong hook_name in linked event",
            "expected", "%s", "departments",
            "got", "%s", priv->last_linked_hook,
            NULL
        );
        result += -1;
    }
    if(strcmp(priv->last_linked_parent_id, "engineering") != 0 ||
       strcmp(priv->last_linked_child_id, "research") != 0) {
        gobj_log_error(gobj, 0,
            "function", "%s", __FUNCTION__,
            "msgset", "%s", MSGSET_INTERNAL,
            "msg", "%s", "TEST FAIL: wrong parent_id/child_id in linked event",
            "parent_id", "%s", priv->last_linked_parent_id,
            "child_id", "%s", priv->last_linked_child_id,
            NULL
        );
        result += -1;
    }

    /*-----------------------------------------------*
     *  Test 3: Unlink dept1 -/-> dept2
     *  Should fire EV_TREEDB_NODE_UNLINKED
     *-----------------------------------------------*/
    priv->linked_count = 0;
    priv->unlinked_count = 0;

    treedb_unlink_nodes(priv->tranger, "departments", dept1, dept2);

    if(priv->unlinked_count != 1) {
        gobj_log_error(gobj, 0,
            "function", "%s", __FUNCTION__,
            "msgset", "%s", MSGSET_INTERNAL,
            "msg", "%s", "TEST FAIL: unlink expected 1 unlinked event",
            "got", "%d", priv->unlinked_count,
            NULL
        );
        result += -1;
    }
    if(strcmp(priv->last_unlinked_parent_id, "engineering") != 0 ||
       strcmp(priv->last_unlinked_child_id, "research") != 0) {
        gobj_log_error(gobj, 0,
            "function", "%s", __FUNCTION__,
            "msgset", "%s", MSGSET_INTERNAL,
            "msg", "%s", "TEST FAIL: wrong ids in unlinked event",
            "parent_id", "%s", priv->last_unlinked_parent_id,
            "child_id", "%s", priv->last_unlinked_child_id,
            NULL
        );
        result += -1;
    }

    /*-----------------------------------------------*
     *  Test 4: Cross-topic link (dept -> users -> user)
     *-----------------------------------------------*/
    priv->linked_count = 0;
    priv->unlinked_count = 0;

    treedb_link_nodes(priv->tranger, "users", dept1, user1);

    if(priv->linked_count != 1) {
        gobj_log_error(gobj, 0,
            "function", "%s", __FUNCTION__,
            "msgset", "%s", MSGSET_INTERNAL,
            "msg", "%s", "TEST FAIL: cross-topic link expected 1 linked event",
            "got", "%d", priv->linked_count,
            NULL
        );
        result += -1;
    }
    if(strcmp(priv->last_linked_parent_topic, "departments") != 0 ||
       strcmp(priv->last_linked_child_topic, "users") != 0) {
        gobj_log_error(gobj, 0,
            "function", "%s", __FUNCTION__,
            "msgset", "%s", MSGSET_INTERNAL,
            "msg", "%s", "TEST FAIL: wrong topic names in cross-topic link event",
            "parent_topic", "%s", priv->last_linked_parent_topic,
            "child_topic", "%s", priv->last_linked_child_topic,
            NULL
        );
        result += -1;
    }

    /*-----------------------------------------------*
     *  Test 5: Link events replace UPDATED for the
     *  _link_nodes callback, but treedb_save_node
     *  still fires UPDATED for the saved child node.
     *  Verify that LINKED events are used instead of
     *  UPDATED for the link operation itself.
     *-----------------------------------------------*/
    /* updated_count > 0 is expected from save_node callbacks */

    /*-----------------------------------------------*
     *  Test 6: update-node with autolink repeating
     *  the links the node has: no link event at all,
     *  only the UPDATED of the one save
     *-----------------------------------------------*/
    json_int_t g_rowid = kw_get_int(gobj, user1, "__md_treedb__`g_rowid", 0, 0);
    reset_counters(priv);

    json_t *jn_node = update_alice_with_autolink(gobj, "alice_b",
        json_pack("[s]", "departments^engineering^users")
    );
    if(!jn_node) {
        gobj_log_error(gobj, 0,
            "function", "%s", __FUNCTION__,
            "msgset", "%s", MSGSET_INTERNAL,
            "msg", "%s", "TEST FAIL: update-node with the same links answered NULL",
            NULL
        );
        result += -1;
    }
    JSON_DECREF(jn_node)

    result += expect_count(gobj, "same links", "linked", 0, priv->linked_count);
    result += expect_count(gobj, "same links", "unlinked", 0, priv->unlinked_count);
    result += expect_count(gobj, "same links", "updated", 1, priv->updated_count);
    result += expect_alice_saved(gobj, "same links", user1,
        "alice_b", "departments^engineering^users", g_rowid + 1
    );

    /*-----------------------------------------------*
     *  Test 7: update-node with autolink moving the
     *  link: ONE unlink and ONE link
     *-----------------------------------------------*/
    g_rowid = kw_get_int(gobj, user1, "__md_treedb__`g_rowid", 0, 0);
    reset_counters(priv);

    jn_node = update_alice_with_autolink(gobj, "alice_c",
        json_pack("[s]", "departments^research^users")
    );
    JSON_DECREF(jn_node)

    result += expect_count(gobj, "moved link", "linked", 1, priv->linked_count);
    result += expect_count(gobj, "moved link", "unlinked", 1, priv->unlinked_count);
    result += expect_count(gobj, "moved link", "updated", 1, priv->updated_count);
    if(strcmp(priv->last_unlinked_parent_id, "engineering") != 0 ||
       strcmp(priv->last_linked_parent_id, "research") != 0) {
        gobj_log_error(gobj, 0,
            "function", "%s", __FUNCTION__,
            "msgset", "%s", MSGSET_INTERNAL,
            "msg", "%s", "TEST FAIL: moved link, wrong parents in the events",
            "unlinked", "%s", priv->last_unlinked_parent_id,
            "linked", "%s", priv->last_linked_parent_id,
            NULL
        );
        result += -1;
    }
    result += expect_alice_saved(gobj, "moved link", user1,
        "alice_c", "departments^research^users", g_rowid + 1
    );

    /*-----------------------------------------------*
     *  Test 8: a link that cannot be made (its parent
     *  does not exist) does not cost the record its
     *  save, nor the links that did not change
     *-----------------------------------------------*/
    g_rowid = kw_get_int(gobj, user1, "__md_treedb__`g_rowid", 0, 0);
    reset_counters(priv);

    jn_node = update_alice_with_autolink(gobj, "alice_d",
        json_pack("[s, s]", "departments^research^users", "departments^ghost^users")
    );
    if(!jn_node) {
        gobj_log_error(gobj, 0,
            "function", "%s", __FUNCTION__,
            "msgset", "%s", MSGSET_INTERNAL,
            "msg", "%s", "TEST FAIL: update-node with a missing parent answered NULL",
            NULL
        );
        result += -1;
    }
    JSON_DECREF(jn_node)

    result += expect_count(gobj, "missing parent", "linked", 0, priv->linked_count);
    result += expect_count(gobj, "missing parent", "unlinked", 0, priv->unlinked_count);
    result += expect_alice_saved(gobj, "missing parent", user1,
        "alice_d", "departments^research^users", g_rowid + 1
    );

    /*-----------------------------------------------*
     *  Test 9: a ref whose hook links into ANOTHER
     *  column is refused, and the record is saved
     *-----------------------------------------------*/
    g_rowid = kw_get_int(gobj, user1, "__md_treedb__`g_rowid", 0, 0);
    reset_counters(priv);

    jn_node = update_alice_with_autolink(gobj, "alice_e",
        json_pack("[s, s]", "departments^research^users", "departments^engineering^departments")
    );
    JSON_DECREF(jn_node)

    result += expect_count(gobj, "wrong column", "linked", 0, priv->linked_count);
    result += expect_count(gobj, "wrong column", "unlinked", 0, priv->unlinked_count);
    result += expect_alice_saved(gobj, "wrong column", user1,
        "alice_e", "departments^research^users", g_rowid + 1
    );

    /*-----------------------------------------------*
     *  Test 8b: the ONLY parent replaced by one that
     *  cannot be linked. Up to 7.24.1
     *  the old link was undone first and the new one
     *  failed after: alice ended orphaned on disk,
     *  UNLINKED published, no LINKED. A column is now
     *  replaced whole or not at all.
     *-----------------------------------------------*/
    g_rowid = kw_get_int(gobj, user1, "__md_treedb__`g_rowid", 0, 0);
    reset_counters(priv);

    jn_node = update_alice_with_autolink(gobj, "alice_f",
        json_pack("[s]", "departments^ghost^users")
    );
    JSON_DECREF(jn_node)

    result += expect_count(gobj, "refused parent", "linked", 0, priv->linked_count);
    result += expect_count(gobj, "refused parent", "unlinked", 0, priv->unlinked_count);
    result += expect_alice_saved(gobj, "refused parent", user1,
        "alice_f", "departments^research^users", g_rowid + 1
    );

    /*-----------------------------------------------*
     *  Test 8c: the same through the COMMAND, which
     *  answered "Node update!" -- the record is saved,
     *  the links are not what was asked: -1
     *-----------------------------------------------*/
    {
        json_t *jn_answer = gobj_command(priv->gobj_node, "update-node",
            json_pack("{s:s, s:{s:s, s:s, s:[s]}, s:{s:b}}",
                "topic_name", "users",
                "record",
                    "id", "alice",
                    "username", "alice_g",
                    "departments", "departments^ghost^users",
                "options",
                    "autolink", 1
            ),
            gobj
        );
        if(kw_get_int(gobj, jn_answer, "result", 0, 0) >= 0) {
            gobj_log_error(gobj, 0,
                "function", "%s", __FUNCTION__,
                "msgset", "%s", MSGSET_INTERNAL,
                "msg", "%s", "TEST FAIL: update-node with a refused link answered success",
                NULL
            );
            result += -1;
        }
        JSON_DECREF(jn_answer)
    }

    /*-----------------------------------------------*
     *  Test 8d: `create_only` refuses an id that
     *  exists. Up to 7.24.1 +New
     *  with a taken id was an update: the record
     *  overwritten and, with autolink, unlinked.
     *-----------------------------------------------*/
    {
        g_rowid = kw_get_int(gobj, user1, "__md_treedb__`g_rowid", 0, 0);
        reset_counters(priv);
        json_t *jn_answer = gobj_command(priv->gobj_node, "update-node",
            json_pack("{s:s, s:{s:s, s:s, s:[]}, s:{s:b, s:b}}",
                "topic_name", "users",
                "record",
                    "id", "alice",
                    "username", "someone_else",
                    "departments",
                "options",
                    "create_only", 1,
                    "autolink", 1
            ),
            gobj
        );
        if(kw_get_int(gobj, jn_answer, "result", 0, 0) >= 0) {
            gobj_log_error(gobj, 0,
                "function", "%s", __FUNCTION__,
                "msgset", "%s", MSGSET_INTERNAL,
                "msg", "%s", "TEST FAIL: create_only on an existing id answered success",
                NULL
            );
            result += -1;
        }
        JSON_DECREF(jn_answer)
        result += expect_count(gobj, "create_only", "unlinked", 0, priv->unlinked_count);
        result += expect_alice_saved(gobj, "create_only", user1,
            "alice_g", "departments^research^users", g_rowid
        );
    }

    /*-----------------------------------------------*
     *  Test 10: set-link-events switches the events
     *  of a link at run time: off, a link publishes
     *  the parent's UPDATED; on again, the unlink
     *  publishes UNLINKED
     *-----------------------------------------------*/
    json_t *jn_resp = gobj_command(priv->gobj_node, "set-link-events",
        json_pack("{s:s}", "set", "0"),
        gobj
    );
    if(kw_get_bool(gobj, jn_resp, "data`with_link_events", 1, 0)) {
        gobj_log_error(gobj, 0,
            "function", "%s", __FUNCTION__,
            "msgset", "%s", MSGSET_INTERNAL,
            "msg", "%s", "TEST FAIL: set-link-events set=0 did not answer off",
            NULL
        );
        result += -1;
    }
    JSON_DECREF(jn_resp)
    reset_counters(priv);

    treedb_link_nodes(priv->tranger, "users", dept1, user1);

    result += expect_count(gobj, "link events off", "linked", 0, priv->linked_count);
    result += expect_count(gobj, "link events off", "updated", 2, priv->updated_count);

    jn_resp = gobj_command(priv->gobj_node, "set-link-events",
        json_pack("{s:s}", "set", "1"),
        gobj
    );
    if(!kw_get_bool(gobj, jn_resp, "data`with_link_events", 0, 0)) {
        gobj_log_error(gobj, 0,
            "function", "%s", __FUNCTION__,
            "msgset", "%s", MSGSET_INTERNAL,
            "msg", "%s", "TEST FAIL: set-link-events set=1 did not answer on",
            NULL
        );
        result += -1;
    }
    JSON_DECREF(jn_resp)
    reset_counters(priv);

    treedb_unlink_nodes(priv->tranger, "users", dept1, user1);

    result += expect_count(gobj, "link events on again", "unlinked", 1, priv->unlinked_count);
    result += expect_count(gobj, "link events on again", "updated", 1, priv->updated_count);

    /*-----------------------------------------------*
     *  Test 11: `links` / `hooks` with no topic answer
     *  one key per topic. The loop keyed every topic
     *  by the EMPTY topic_name it was asked for, so
     *  the answer was {"": <the last topic's>}.
     *-----------------------------------------------*/
    {
        const char *what[] = {"links", "hooks"};
        for(int i = 0; i < 2; i++) {
            json_t *jn_all = (i == 0)?
                gobj_topic_links(priv->gobj_node, treedb_name, "", 0, gobj):
                gobj_topic_hooks(priv->gobj_node, treedb_name, "", 0, gobj);
            if(!json_object_get(jn_all, "users") ||
                    !json_object_get(jn_all, "departments") ||
                    json_object_get(jn_all, "")) {
                gobj_log_error(gobj, 0,
                    "function", "%s", __FUNCTION__,
                    "msgset", "%s", MSGSET_INTERNAL,
                    "msg", "%s", "TEST FAIL: all-topics answer not keyed by topic",
                    "what", "%s", what[i],
                    "got", "%j", jn_all,
                    NULL
                );
                result += -1;
            }
            JSON_DECREF(jn_all)
        }
    }

    /*-----------------------------------------------*
     *  Test 12: delete_node on a topic that does not
     *  exist is a refusal (-1), like every other one.
     *  It answered 0, which callers read as "deleted".
     *-----------------------------------------------*/
    if(gobj_delete_node(
            priv->gobj_node,
            "no_such_topic",
            json_pack("{s:s}", "id", "x"),
            0,
            gobj) >= 0) {
        gobj_log_error(gobj, 0,
            "function", "%s", __FUNCTION__,
            "msgset", "%s", MSGSET_INTERNAL,
            "msg", "%s", "TEST FAIL: delete_node on a missing topic answered success",
            NULL
        );
        result += -1;
    }

    /*-----------------------------------------------*
     *  Test 13: the update-node COMMAND without
     *  `options`, the form the docs use with ycommand.
     *  Up to 7.24.1 it asked the
     *  NULL options for `create` and logged "kw must be
     *  list or dict" with a stack on every call; the
     *  expected log list of this test has no room for it.
     *-----------------------------------------------*/
    jn_resp = gobj_command(priv->gobj_node, "update-node",
        json_pack("{s:s, s:{s:s, s:s}}",
            "topic_name", "users",
            "record",
                "id", "alice",
                "username", "alice_w"
        ),
        gobj
    );
    if(kw_get_int(gobj, jn_resp, "result", -1, 0) < 0) {
        gobj_log_error(gobj, 0,
            "function", "%s", __FUNCTION__,
            "msgset", "%s", MSGSET_INTERNAL,
            "msg", "%s", "TEST FAIL: update-node without options was refused",
            "comment", "%s", kw_get_str(gobj, jn_resp, "comment", "", 0),
            NULL
        );
        result += -1;
    }
    JSON_DECREF(jn_resp)

    /*-----------------------------------------------*
     *  Test 14: import-db counts its errors by their
     *  CAUSE. It keyed them on gobj_log_last_message(),
     *  the process-global buffer of the last error, so
     *  each refused create got its own key (the message
     *  names the id), and a failure logged below ERROR
     *  was counted under an older, unrelated message.
     *  Two nodes that exist, one new, `skip`.
     *-----------------------------------------------*/
    {
        json_t *jn_db = json_pack("{s:[{s:s}], s:[{s:s, s:s}, {s:s, s:s, s:[]}]}",
            "departments",
                "id", "engineering",
            "users",
                "id", "alice", "username", "alice_imported",
                "id", "zoe_imported", "username", "zoe", "departments"
        );
        char *s_db = json_dumps(jn_db, JSON_COMPACT);
        gbuffer_t *gbuf_b64 = gbuffer_binary_to_base64(s_db, strlen(s_db));
        jn_resp = gobj_command(priv->gobj_node, "import-db",
            json_pack("{s:s, s:s}",
                "content64", gbuffer_cur_rd_pointer(gbuf_b64),
                "if-resource-exists", "skip"
            ),
            gobj
        );
        GBUFFER_DECREF(gbuf_b64)
        gbmem_free(s_db);
        JSON_DECREF(jn_db)

        json_t *errores = kw_get_dict(gobj, jn_resp, "data`errores", 0, 0);
        json_t *expected = json_pack("{s:i}", "node exists", 2);
        if(!json_equal(errores, expected) ||
                kw_get_int(gobj, jn_resp, "data`added", -1, 0) != 1 ||
                kw_get_int(gobj, jn_resp, "data`ignored", -1, 0) != 2 ||
                kw_get_int(gobj, jn_resp, "data`failure", -1, 0) != 0 ||
                !treedb_get_node(priv->tranger, treedb_name, "users", "zoe_imported")) {
            gobj_log_error(gobj, 0,
                "function", "%s", __FUNCTION__,
                "msgset", "%s", MSGSET_INTERNAL,
                "msg", "%s", "TEST FAIL: import-db does not count its errors by cause",
                "expected", "%j", expected,
                "got", "%j", jn_resp,
                NULL
            );
            result += -1;
        }
        JSON_DECREF(expected)
        JSON_DECREF(jn_resp)
    }

    /*-----------------------------------------------*
     *  Test 15: import-db counts a link it cannot make.
     *  The record names a parent that does not exist:
     *  it is created without the link, and the answer
     *  says "link failure": 1 and result -1. The update
     *  with autolink saves the record and answers the
     *  node, saying the refused link only in
     *  `links_refused`: import-db counted it a success
     *  and answered 0 with no comment (up to 7.25.4 and
     *  after).
     *-----------------------------------------------*/
    {
        json_t *jn_db = json_pack("{s:[{s:s, s:s, s:[s]}]}",
            "users",
                "id", "dangling_user", "username", "d",
                "departments", "departments^no_such_dept^users"
        );
        char *s_db = json_dumps(jn_db, JSON_COMPACT);
        gbuffer_t *gbuf_b64 = gbuffer_binary_to_base64(s_db, strlen(s_db));
        jn_resp = gobj_command(priv->gobj_node, "import-db",
            json_pack("{s:s, s:s}",
                "content64", gbuffer_cur_rd_pointer(gbuf_b64),
                "if-resource-exists", "skip"
            ),
            gobj
        );
        GBUFFER_DECREF(gbuf_b64)
        gbmem_free(s_db);
        JSON_DECREF(jn_db)

        json_t *node = treedb_get_node(priv->tranger, treedb_name, "users", "dangling_user");
        if(kw_get_int(gobj, jn_resp, "result", 0, 0) != -1 ||
                kw_get_int(gobj, jn_resp, "data`link failure", -1, 0) != 1 ||
                kw_get_int(gobj, jn_resp, "data`added", -1, 0) != 1 ||
                !strstr(kw_get_str(gobj, jn_resp, "comment", "", 0), "1 link failure") ||
                !node || json_array_size(json_object_get(node, "departments")) != 0) {
            gobj_log_error(gobj, 0,
                "function", "%s", __FUNCTION__,
                "msgset", "%s", MSGSET_INTERNAL,
                "msg", "%s", "TEST FAIL: import-db did not count a link it could not make",
                "got", "%j", jn_resp,
                NULL
            );
            result += -1;
        }
        JSON_DECREF(jn_resp)
    }

    /*-----------------------------------------------*
     *  Test 16: an import that ABORTS (the default mode,
     *  a record that exists) answers -1 and says so. It
     *  answered 0 with no comment: only data`abort told.
     *-----------------------------------------------*/
    {
        json_t *jn_db = json_pack("{s:[{s:s, s:s}]}",
            "users",
                "id", "alice", "username", "alice_again"
        );
        char *s_db = json_dumps(jn_db, JSON_COMPACT);
        gbuffer_t *gbuf_b64 = gbuffer_binary_to_base64(s_db, strlen(s_db));
        jn_resp = gobj_command(priv->gobj_node, "import-db",
            json_pack("{s:s}",
                "content64", gbuffer_cur_rd_pointer(gbuf_b64)
            ),
            gobj
        );
        GBUFFER_DECREF(gbuf_b64)
        gbmem_free(s_db);
        JSON_DECREF(jn_db)

        if(kw_get_int(gobj, jn_resp, "result", 0, 0) != -1 ||
                kw_get_int(gobj, jn_resp, "data`abort", -1, 0) != 1 ||
                !strstr(kw_get_str(gobj, jn_resp, "comment", "", 0), "ABORTED")) {
            gobj_log_error(gobj, 0,
                "function", "%s", __FUNCTION__,
                "msgset", "%s", MSGSET_INTERNAL,
                "msg", "%s", "TEST FAIL: an import-db that aborted answered a success",
                "got", "%j", jn_resp,
                NULL
            );
            result += -1;
        }
        JSON_DECREF(jn_resp)
    }

    /*-----------------------------------------------*
     *  Test 17: export-db with no filename names the
     *  file with the schema_version, an INTEGER. It was
     *  read as a string: an ERROR with a stack, and the
     *  version left out of the name.
     *-----------------------------------------------*/
    {
        char root[PATH_MAX];
        build_path(root, sizeof(root), getenv("HOME"), "tests_yuneta", NULL);
        char realm[PATH_MAX];
        build_path(realm, sizeof(realm), root, "c_node_link_events_realm", NULL);
        rmrdir(realm);
        register_yuneta_environment(root, "c_node_link_events_realm", 02770, 0660);

        jn_resp = gobj_command(priv->gobj_node, "export-db", json_object(), gobj);
        const char *filename = kw_get_str(gobj, jn_resp, "data`filename", "", 0);
        const char *suffix = ".trdb.json";
        if(kw_get_int(gobj, jn_resp, "result", -1, 0) != 0 ||
                strncmp(filename, "treedb_link_test-1-", strlen("treedb_link_test-1-"))!=0 ||
                strlen(filename) < strlen(suffix) ||
                strcmp(filename + strlen(filename) - strlen(suffix), suffix)!=0) {
            gobj_log_error(gobj, 0,
                "function", "%s", __FUNCTION__,
                "msgset", "%s", MSGSET_INTERNAL,
                "msg", "%s", "TEST FAIL: export-db did not name the file with the schema_version",
                "got", "%j", jn_resp,
                NULL
            );
            result += -1;
        }
        JSON_DECREF(jn_resp)
        register_yuneta_environment(NULL, NULL, 02775, 0664);
        rmrdir(realm);
    }

    /*-----------------------------------------------*
     *  Test 18: link-nodes / unlink-nodes name a child
     *  whose id holds '^', or is RECORD_KEY_VALUE_MAX - 1
     *  bytes long: legal in a topic without hooks
     *  (`users`), and listed by the treedb as "users^<id>".
     *  The child ref is split at its FIRST '^'. Both were
     *  refused ("Wrong child ref"): decode_child_ref()
     *  wants one '^' and an id shorter than NAME_MAX.
     *-----------------------------------------------*/
    {
        char long_id[RECORD_KEY_VALUE_MAX];
        memset(long_id, 'x', sizeof(long_id) - 1);
        long_id[sizeof(long_id) - 1] = 0;
        const char *ids[] = {"caret^user", long_id, NULL};
        for(int i = 0; ids[i]; i++) {
            json_t *created = treedb_create_node(priv->tranger, treedb_name, "users",
                json_pack("{s:s, s:s}", "id", ids[i], "username", "odd id"));
            char child_ref[RECORD_KEY_VALUE_MAX + NAME_MAX];
            snprintf(child_ref, sizeof(child_ref), "users^%s", ids[i]);

            for(int unlink = 0; unlink < 2; unlink++) {
                jn_resp = gobj_command(priv->gobj_node, unlink? "unlink-nodes" : "link-nodes",
                    json_pack("{s:s, s:s}",
                        "parent_ref", "departments^engineering^users",
                        "child_ref", child_ref
                    ),
                    gobj
                );
                json_t *node = treedb_get_node(priv->tranger, treedb_name, "users", ids[i]);
                size_t links = json_array_size(json_object_get(node, "departments"));
                if(!created || kw_get_int(gobj, jn_resp, "result", -1, 0) != 0 ||
                        links != (unlink? 0 : 1)) {
                    gobj_log_error(gobj, 0,
                        "function", "%s", __FUNCTION__,
                        "msgset", "%s", MSGSET_INTERNAL,
                        "msg", "%s", "TEST FAIL: a child whose id holds '^' or is long cannot be (un)linked by name",
                        "child_ref", "%s", child_ref,
                        "unlink", "%d", unlink,
                        "links", "%d", (int)links,
                        "got", "%j", jn_resp,
                        NULL
                    );
                    result += -1;
                }
                JSON_DECREF(jn_resp)
            }
        }
    }

    /*-----------------------------------------------*
     *  Test 19: import-db with a content64 that is not
     *  json. The json came from a PEER: a WARNING
     *  naming it (`peername`, read from the command's
     *  src), MSGSET_PROTOCOL, no stack, and -1. It was
     *  parsed as json of our own: an ERROR with a stack
     *  and the whole buffer, naming no peer (up to
     *  7.25.4 and after). The log line is in the
     *  expected list of main.c.
     *-----------------------------------------------*/
    {
        const char *not_json = "{\"users\": [{\"id\": ";
        gbuffer_t *gbuf_b64 = gbuffer_binary_to_base64(not_json, strlen(not_json));
        jn_resp = gobj_command(priv->gobj_node, "import-db",
            json_pack("{s:s}",
                "content64", gbuffer_cur_rd_pointer(gbuf_b64)
            ),
            gobj
        );
        GBUFFER_DECREF(gbuf_b64)
        if(kw_get_int(gobj, jn_resp, "result", 0, 0) != -1 ||
                !strstr(kw_get_str(gobj, jn_resp, "comment", "", 0), "Bad json in content64")) {
            gobj_log_error(gobj, 0,
                "function", "%s", __FUNCTION__,
                "msgset", "%s", MSGSET_INTERNAL,
                "msg", "%s", "TEST FAIL: import-db of a content that is not json did not answer -1",
                "got", "%j", jn_resp,
                NULL
            );
            result += -1;
        }
        JSON_DECREF(jn_resp)
    }

    /*-----------------------------------------------*
     *  Test 20: snap-content reads only the topics of
     *  ITS treedb. A plain topic of the same tranger
     *  holds a record tagged with the number of a snap
     *  (7): asked by name it is refused, and the
     *  whole answer (no topic_name) does not list it. Both
     *  read it (up to 7.25.4 and after): the command
     *  did not ask treedb_is_treedbs_topic(), as every
     *  other one of C_NODE does. With no topic_name it
     *  is one row per record the snap tags, its key and
     *  metadata and not its content; with a topic_name
     *  the content.
     *-----------------------------------------------*/
    {
        md2_record_ex_t md = {0};
        if(!tranger2_create_topic(priv->tranger, "not_of_the_treedb", "id", "", NULL,
                sf_string_key, json_pack("{s:s}", "id", ""), 0) ||
                tranger2_append_record(priv->tranger, "not_of_the_treedb", 0, 7, &md,
                    json_pack("{s:s}", "id", "outsider")) < 0) {
            gobj_log_error(gobj, 0,
                "function", "%s", __FUNCTION__,
                "msgset", "%s", MSGSET_INTERNAL,
                "msg", "%s", "TEST FAIL: the plain topic could not be made",
                NULL
            );
            result += -1;
        }

        jn_resp = gobj_command(priv->gobj_node, "snap-content",
            json_pack("{s:s, s:s}", "snap_id", "7", "topic_name", "not_of_the_treedb"),
            gobj
        );
        if(kw_get_int(gobj, jn_resp, "result", 0, 0) != -1 ||
                json_array_size(kw_get_list(gobj, jn_resp, "data", 0, 0)) > 0) {
            gobj_log_error(gobj, 0,
                "function", "%s", __FUNCTION__,
                "msgset", "%s", MSGSET_INTERNAL,
                "msg", "%s", "TEST FAIL: snap-content read a topic that is not of its treedb",
                "got", "%j", jn_resp,
                NULL
            );
            result += -1;
        }
        JSON_DECREF(jn_resp)

        jn_resp = gobj_command(priv->gobj_node, "snap-content",
            json_pack("{s:s}", "snap_id", "7"),
            gobj
        );
        BOOL listed = FALSE;
        int idx; json_t *row;
        json_array_foreach(kw_get_list(gobj, jn_resp, "data", 0, 0), idx, row) {
            if(strcmp(kw_get_str(gobj, row, "topic_name", "", 0), "not_of_the_treedb")==0) {
                listed = TRUE;
            }
        }
        if(kw_get_int(gobj, jn_resp, "result", -1, 0) != 0 || listed) {
            gobj_log_error(gobj, 0,
                "function", "%s", __FUNCTION__,
                "msgset", "%s", MSGSET_INTERNAL,
                "msg", "%s", "TEST FAIL: the overview of snap-content listed a topic that is not of its treedb",
                "got", "%j", jn_resp,
                NULL
            );
            result += -1;
        }
        JSON_DECREF(jn_resp)

        json_t *jn_shot = gobj_command(priv->gobj_node, "shoot-snap",
            json_pack("{s:s}", "name", "all_topics"), gobj
        );
        JSON_DECREF(jn_shot)
        jn_resp = gobj_command(priv->gobj_node, "snap-content",
            json_pack("{s:s}", "name", "all_topics"), gobj
        );
        BOOL rows_ok = json_array_size(kw_get_list(gobj, jn_resp, "data", 0, 0)) > 0;
        json_array_foreach(kw_get_list(gobj, jn_resp, "data", 0, 0), idx, row) {
            if(empty_string(kw_get_str(gobj, row, "topic_name", "", 0)) ||
                    empty_string(kw_get_str(gobj, row, "key", "", 0)) ||
                    !json_object_get(row, "g_rowid") ||
                    json_object_get(row, "__md_tranger__")) {
                rows_ok = FALSE;
            }
        }
        if(kw_get_int(gobj, jn_resp, "result", -1, 0) != 0 || !rows_ok) {
            gobj_log_error(gobj, 0,
                "function", "%s", __FUNCTION__,
                "msgset", "%s", MSGSET_INTERNAL,
                "msg", "%s", "TEST FAIL: snap-content with no topic_name did not give one row per record",
                "got", "%j", jn_resp,
                NULL
            );
            result += -1;
        }
        JSON_DECREF(jn_resp)

        jn_resp = gobj_command(priv->gobj_node, "snap-content",
            json_pack("{s:s, s:s}", "name", "all_topics", "topic_name", "departments"), gobj
        );
        json_t *jn_first = json_array_get(kw_get_list(gobj, jn_resp, "data", 0, 0), 0);
        if(!jn_first || !json_object_get(jn_first, "name")) {
            gobj_log_error(gobj, 0,
                "function", "%s", __FUNCTION__,
                "msgset", "%s", MSGSET_INTERNAL,
                "msg", "%s", "TEST FAIL: snap-content of a topic did not give the content",
                "got", "%j", jn_resp,
                NULL
            );
            result += -1;
        }
        JSON_DECREF(jn_resp)
    }

    /*-----------------------------------------------*
     *  Test 21: delete-node of a key with instances
     *-----------------------------------------------*/
    result += test_delete_node_of_primary_instance(gobj);

    if(result == 0) {
        gobj_log_info(gobj, 0,
            "msgset", "%s", MSGSET_INFO,
            "msg", "%s", "All c_node link event tests PASSED",
            NULL
        );
    }

    return result;
}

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
 *              Action callbacks
 ***************************************************************************/

/***************************************************************************
 *  EV_TREEDB_NODE_LINKED
 ***************************************************************************/
PRIVATE int ac_node_linked(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    priv->linked_count++;

    const char *hook = kw_get_str(gobj, kw, "hook_name", "", 0);
    const char *pt = kw_get_str(gobj, kw, "parent_topic_name", "", 0);
    const char *ct = kw_get_str(gobj, kw, "child_topic_name", "", 0);
    const char *pid = kw_get_str(gobj, kw, "parent_id", "", 0);
    const char *cid = kw_get_str(gobj, kw, "child_id", "", 0);

    snprintf(priv->last_linked_hook, sizeof(priv->last_linked_hook), "%s", hook);
    snprintf(priv->last_linked_parent_topic, sizeof(priv->last_linked_parent_topic), "%s", pt);
    snprintf(priv->last_linked_child_topic, sizeof(priv->last_linked_child_topic), "%s", ct);
    snprintf(priv->last_linked_parent_id, sizeof(priv->last_linked_parent_id), "%s", pid);
    snprintf(priv->last_linked_child_id, sizeof(priv->last_linked_child_id), "%s", cid);

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  EV_TREEDB_NODE_UNLINKED
 ***************************************************************************/
PRIVATE int ac_node_unlinked(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    priv->unlinked_count++;

    const char *hook = kw_get_str(gobj, kw, "hook_name", "", 0);
    const char *pid = kw_get_str(gobj, kw, "parent_id", "", 0);
    const char *cid = kw_get_str(gobj, kw, "child_id", "", 0);

    snprintf(priv->last_unlinked_hook, sizeof(priv->last_unlinked_hook), "%s", hook);
    snprintf(priv->last_unlinked_parent_id, sizeof(priv->last_unlinked_parent_id), "%s", pid);
    snprintf(priv->last_unlinked_child_id, sizeof(priv->last_unlinked_child_id), "%s", cid);

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  EV_TREEDB_NODE_CREATED
 ***************************************************************************/
PRIVATE int ac_node_created(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    priv->created_count++;
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  EV_TREEDB_NODE_UPDATED
 ***************************************************************************/
PRIVATE int ac_node_updated(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    priv->updated_count++;
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  EV_TREEDB_NODE_DELETED
 ***************************************************************************/
PRIVATE int ac_node_deleted(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    priv->deleted_count++;
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  EV_TIMEOUT — runs test logic inside the event loop, then exits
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

GOBJ_DEFINE_GCLASS(C_TEST_LINK_EVENTS);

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
        {EV_TREEDB_NODE_LINKED,     ac_node_linked,     0},
        {EV_TREEDB_NODE_UNLINKED,   ac_node_unlinked,   0},
        {EV_TREEDB_NODE_CREATED,    ac_node_created,    0},
        {EV_TREEDB_NODE_UPDATED,    ac_node_updated,    0},
        {EV_TREEDB_NODE_DELETED,    ac_node_deleted,    0},
        {EV_STOPPED,                ac_stopped,         0},
        {0, 0, 0}
    };

    states_t states[] = {
        {ST_IDLE, st_idle},
        {0, 0}
    };

    event_type_t event_types[] = {
        {EV_TIMEOUT,                0},
        {EV_TREEDB_NODE_LINKED,     EVF_PUBLIC_EVENT|EVF_NO_WARN_SUBS},
        {EV_TREEDB_NODE_UNLINKED,   EVF_PUBLIC_EVENT|EVF_NO_WARN_SUBS},
        {EV_TREEDB_NODE_CREATED,    EVF_PUBLIC_EVENT|EVF_NO_WARN_SUBS},
        {EV_TREEDB_NODE_UPDATED,    EVF_PUBLIC_EVENT|EVF_NO_WARN_SUBS},
        {EV_TREEDB_NODE_DELETED,    EVF_PUBLIC_EVENT|EVF_NO_WARN_SUBS},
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
PUBLIC int register_c_test_link_events(void)
{
    return create_gclass(C_TEST_LINK_EVENTS);
}
