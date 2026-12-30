/****************************************************************************
 *          test_authz_scoped_commands.c
 *
 *          What a scoped permission gives in the commands of the services:
 *          the scope of a role is compared with what the command ACTS ON,
 *          told by the service, never with what the client says.
 *
 *          test_authz_scoped_permissions asks C_AUTHZ with a kw built by
 *          hand. Here the commands are asked, as a user of an entry gate
 *          asks them (`__username__` in the kw), over a real C_AUTHZ with
 *          its users treedb (C_NODE), its tranger (C_TRANGER), and a
 *          C_TREEDB. Up to 7.44.5 each command handed its whole kw to the
 *          check: who may read the user `bob` read `alice` too, with
 *          `id=bob` added to the command.
 *
 *            1. C_NODE: a role on ONE node reads and updates that node, and
 *               no other, whatever keys are added to the command; a role on
 *               a topic gives no command of the whole treedb
 *            2. a link asks `update` of its two ends: the topic `users` alone
 *               does not give a user a role, by link-nodes, by unlink-nodes
 *               or by an update with `autolink`. An autolink that leaves the
 *               links as they are asks nothing of the parents
 *            3. children and jtree ask `read` of the topics they answer
 *            4. C_AUTHZ: the same, in its own commands (create-user with a
 *               role, set-user-pwd, users, roles, user-authzs, add-jwk).
 *               A role replaces the ones of the user, so it asks `update` of
 *               those too (update-user, and has_role for
 *               register-idp-user); and default_role is only for a user
 *               with no record
 *            5. C_TRANGER: a role on a topic reads that topic, by the
 *               handle too, and not the whole tranger
 *            6. C_TREEDB: a role on a treedb does not list them all
 *
 *          And what C_AUTHZ does with the credentials and the keys:
 *            7. the password of create-user is made with the attributes
 *               `hashIterations` and `algorithm` when the command brings none
 *               (their parameters had defaults of their own, so the
 *               attributes were never read)
 *            8. create-user and update-user write no `credentials` that come
 *               in the kw: the ones they make from the password, only
 *            9. a credential that is not base64 matches no password, and
 *               the log says it (it was a crash of the yuno at login)
 *           10. of a user with many credentials, only the first four are
 *               checked, with one ERROR
 *           11. add-jwk that cannot make its key leaves nothing behind
 *           12. a `filter` that is not a dict is refused (it was ignored, and
 *               the command answered the whole list)
 *
 *          And (review of the scoped commands):
 *           13. a link that replaces the parent of a node (an fkey of one
 *               value) asks `update` of the parent that it leaves
 *           14. a deny on a treedb of C_TREEDB holds for its name in any
 *               case, as the command finds it
 *           15. a deny whose scope has something that is not a value applies
 *               to all, and the log says the role
 *           16. `topics` and `treedb-info` of C_NODE of another treedb ask
 *               the service of that treedb
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <stdio.h>
#include <string.h>
#include <yunetas.h>

#define APP             "test_authz_scoped_commands"
#define APP_VERSION     "1.0.0"
#define APP_SUPPORT     "<support@artgins.com>"
#define APP_DOC         "scoped permissions in the commands of the services"
#define APP_DATETIME    ""
#define STORE           "/tmp/test_authz_scoped_commands_store"
#define TREEDBS         "/tmp/test_authz_scoped_commands_treedbs"

#define MEM_MAX_BLOCK           0
#define MEM_MAX_SYSTEM_MEMORY   0

#define REFUSED         -403

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE int s_result = 0;   /* accumulated check result, read after entry_point */
PRIVATE int s_errors = 0;   /* logs of priority ERROR and up, see count_errors() */

GOBJ_DEFINE_GCLASS(C_TEST_SCOPED_COMMANDS);

typedef struct {
    hgobj   timer;
    BOOL    dying;
} PRIVATE_DATA;

/***************************************************************
 *              Config (single quotes -> double at runtime)
 ***************************************************************/
PRIVATE char fixed_config[]= "\
{                                                                   \n\
    'yuno': {                                                       \n\
        'yuno_role': '" APP "',                                     \n\
        'tags': ['test', 'yunetas']                                 \n\
    }                                                               \n\
}                                                                   \n\
";
PRIVATE char variable_config[]= "\
{                                                                   \n\
    'environment': {                                                \n\
        'work_dir': '/tmp',                                         \n\
        'console_log_handlers': {},                                 \n\
        'daemon_log_handlers': {}                                   \n\
    },                                                              \n\
    'yuno': {                                                       \n\
        'autoplay': true,                                           \n\
        'required_services': [],                                    \n\
        'public_services': [],                                      \n\
        'service_descriptor': {},                                   \n\
        'realm_owner': 'test',                                      \n\
        'realm_id':    'test',                                      \n\
        'trace_levels': {}                                          \n\
    },                                                              \n\
    'services': [                                                   \n\
        {                                                           \n\
            'name': 'driver',                                       \n\
            'gclass': 'C_TEST_SCOPED_COMMANDS',                     \n\
            'default_service': true,                                \n\
            'autostart': true,                                      \n\
            'autoplay': true                                        \n\
        },                                                          \n\
        {                                                           \n\
            'name': 'authz',                                        \n\
            'gclass': 'C_AUTHZ',                                    \n\
            'autostart': true,                                      \n\
            'autoplay': true,                                       \n\
            'kw': {                                                 \n\
                'tranger_path': '" STORE "',                        \n\
                'master': true,                                     \n\
                'hashIterations': 1000,                             \n\
                'algorithm': 'sha512',                              \n\
                'initial_load': {                                   \n\
                    'roles': [                                      \n\
                        {                                           \n\
                            'id': 'viewer',                         \n\
                            'description': 'a role to give',        \n\
                            'realm_id': '*',                        \n\
                            'service': 'elsewhere',                 \n\
                            'permissions': [                        \n\
                                {                                   \n\
                                    'permission': 'read'            \n\
                                }                                   \n\
                            ]                                       \n\
                        },                                          \n\
                        {                                           \n\
                            'id': 'admin',                          \n\
                            'description': 'everything',            \n\
                            'realm_id': '*',                        \n\
                            'service': '*',                         \n\
                            'permissions': [                        \n\
                                {                                   \n\
                                    'permission': '*'               \n\
                                }                                   \n\
                            ]                                       \n\
                        },                                          \n\
                        {                                           \n\
                            'id': 'of_bob',                         \n\
                            'description': 'reads and updates the user bob',\n\
                            'realm_id': '*',                        \n\
                            'service': 'treedb_authzs',             \n\
                            'permissions': [                        \n\
                                {                                   \n\
                                    'permission': 'read',           \n\
                                    'parameters': {'topic_name': 'users', 'id': 'bob'}\n\
                                },                                  \n\
                                {                                   \n\
                                    'permission': 'update',         \n\
                                    'parameters': {'topic_name': 'users', 'id': 'bob'}\n\
                                }                                   \n\
                            ]                                       \n\
                        },                                          \n\
                        {                                           \n\
                            'id': 'of_users',                       \n\
                            'description': 'all on the topic users',\n\
                            'realm_id': '*',                        \n\
                            'service': 'treedb_authzs',             \n\
                            'permissions': [                        \n\
                                {                                   \n\
                                    'permission': 'read',           \n\
                                    'parameters': {'topic_name': 'users'}\n\
                                },                                  \n\
                                {                                   \n\
                                    'permission': 'create',         \n\
                                    'parameters': {'topic_name': 'users'}\n\
                                },                                  \n\
                                {                                   \n\
                                    'permission': 'update',         \n\
                                    'parameters': {'topic_name': 'users'}\n\
                                },                                  \n\
                                {                                   \n\
                                    'permission': 'delete',         \n\
                                    'parameters': {'topic_name': 'users'}\n\
                                }                                   \n\
                            ]                                       \n\
                        },                                          \n\
                        {                                           \n\
                            'id': 'gives_viewer',                   \n\
                            'description': 'updates the role viewer',\n\
                            'realm_id': '*',                        \n\
                            'service': 'treedb_authzs',             \n\
                            'permissions': [                        \n\
                                {                                   \n\
                                    'permission': 'update',         \n\
                                    'parameters': {'topic_name': 'roles', 'id': 'viewer'}\n\
                                }                                   \n\
                            ]                                       \n\
                        },                                          \n\
                        {                                           \n\
                            'id': 'of_roles',                       \n\
                            'description': 'reads the topic roles', \n\
                            'realm_id': '*',                        \n\
                            'service': 'treedb_authzs',             \n\
                            'permissions': [                        \n\
                                {                                   \n\
                                    'permission': 'read',           \n\
                                    'parameters': {'topic_name': 'roles'}\n\
                                }                                   \n\
                            ]                                       \n\
                        },                                          \n\
                        {                                           \n\
                            'id': 'records_of_users',               \n\
                            'description': 'reads the records of users',\n\
                            'realm_id': '*',                        \n\
                            'service': 'tranger_authz',             \n\
                            'permissions': [                        \n\
                                {                                   \n\
                                    'permission': 'read',           \n\
                                    'parameters': {'topic_name': 'users'}\n\
                                }                                   \n\
                            ]                                       \n\
                        },                                          \n\
                        {                                           \n\
                            'id': 'parent_a',                       \n\
                            'description': 'has the role child',    \n\
                            'realm_id': '*',                        \n\
                            'service': 'elsewhere',                 \n\
                            'permissions': [{'permission': 'read'}] \n\
                        },                                          \n\
                        {                                           \n\
                            'id': 'parent_b',                       \n\
                            'description': 'gets the role child',   \n\
                            'realm_id': '*',                        \n\
                            'service': 'elsewhere',                 \n\
                            'permissions': [{'permission': 'read'}] \n\
                        },                                          \n\
                        {                                           \n\
                            'id': 'child',                          \n\
                            'description': 'changes its parent',    \n\
                            'realm_id': '*',                        \n\
                            'service': 'elsewhere',                 \n\
                            'permissions': [{'permission': 'read'}] \n\
                        },                                          \n\
                        {                                           \n\
                            'id': 'moves_child',                    \n\
                            'description': 'updates child, parent_b',\n\
                            'realm_id': '*',                        \n\
                            'service': 'treedb_authzs',             \n\
                            'permissions': [                        \n\
                                {                                   \n\
                                    'permission': 'update',         \n\
                                    'parameters': {                 \n\
                                        'topic_name': 'roles',      \n\
                                        'id': ['child', 'parent_b'] \n\
                                    }                               \n\
                                }                                   \n\
                            ]                                       \n\
                        },                                          \n\
                        {                                           \n\
                            'id': 'not_the_two',                    \n\
                            'description': 'all but treedb_two',    \n\
                            'realm_id': '*',                        \n\
                            'service': 'treedbs',                   \n\
                            'permissions': [                        \n\
                                {'permission': 'create-delete'},    \n\
                                {                                   \n\
                                    'permission': 'create-delete',  \n\
                                    'deny': true,                   \n\
                                    'parameters': {'treedb_name': 'treedb_two'}\n\
                                }                                   \n\
                            ]                                       \n\
                        },                                          \n\
                        {                                           \n\
                            'id': 'bad_deny',                       \n\
                            'description': 'a deny with no value',  \n\
                            'realm_id': '*',                        \n\
                            'service': 'treedb_authzs',             \n\
                            'permissions': [                        \n\
                                {'permission': 'read'},             \n\
                                {                                   \n\
                                    'permission': 'read',           \n\
                                    'deny': true,                   \n\
                                    'parameters': {'topic_name': {'not': 'roles'}}\n\
                                }                                   \n\
                            ]                                       \n\
                        },                                          \n\
                        {                                           \n\
                            'id': 'of_one_treedb',                  \n\
                            'description': 'reads one treedb',      \n\
                            'realm_id': '*',                        \n\
                            'service': 'treedbs',                   \n\
                            'permissions': [                        \n\
                                {                                   \n\
                                    'permission': 'read',           \n\
                                    'parameters': {'treedb_name': 'treedb_one'}\n\
                                },                                  \n\
                                {                                   \n\
                                    'permission': 'open-close',     \n\
                                    'parameters': {'treedb_name': 'treedb_one'}\n\
                                }                                   \n\
                            ]                                       \n\
                        }                                           \n\
                    ],                                              \n\
                    'users': [                                      \n\
                        {                                           \n\
                            'id': 'admin',                          \n\
                            'roles': ['roles^admin^users']          \n\
                        },                                          \n\
                        {                                           \n\
                            'id': 'bob_op',                         \n\
                            'roles': ['roles^of_bob^users']         \n\
                        },                                          \n\
                        {                                           \n\
                            'id': 'users_op',                       \n\
                            'roles': ['roles^of_users^users']       \n\
                        },                                          \n\
                        {                                           \n\
                            'id': 'giver',                          \n\
                            'roles': ['roles^of_users^users', 'roles^gives_viewer^users']\n\
                        },                                          \n\
                        {                                           \n\
                            'id': 'roles_op',                       \n\
                            'roles': ['roles^of_roles^users']       \n\
                        },                                          \n\
                        {                                           \n\
                            'id': 'reader',                         \n\
                            'roles': ['roles^of_users^users', 'roles^of_roles^users']\n\
                        },                                          \n\
                        {                                           \n\
                            'id': 'records_op',                     \n\
                            'roles': ['roles^records_of_users^users']\n\
                        },                                          \n\
                        {                                           \n\
                            'id': 'mover',                          \n\
                            'roles': ['roles^moves_child^users']    \n\
                        },                                          \n\
                        {                                           \n\
                            'id': 'not_two_op',                     \n\
                            'roles': ['roles^not_the_two^users']    \n\
                        },                                          \n\
                        {                                           \n\
                            'id': 'bad_deny_op',                    \n\
                            'roles': ['roles^bad_deny^users']       \n\
                        },                                          \n\
                        {                                           \n\
                            'id': 'treedbs_op',                     \n\
                            'roles': ['roles^of_one_treedb^users']  \n\
                        }                                           \n\
                    ]                                               \n\
                }                                                   \n\
            }                                                       \n\
        },                                                          \n\
        {                                                           \n\
            'name': 'treedbs',                                      \n\
            'gclass': 'C_TREEDB',                                   \n\
            'autostart': true,                                      \n\
            'autoplay': true,                                       \n\
            'kw': {                                                 \n\
                'path': '" TREEDBS "',                              \n\
                'master': true                                      \n\
            }                                                       \n\
        }                                                           \n\
    ]                                                               \n\
}                                                                   \n\
";

/***************************************************************
 *              Helpers
 ***************************************************************/
PRIVATE void check_int(const char *name, int got, int expected)
{
    if(got != expected) {
        printf("FAIL %-66s got %d expected %d\n", name, got, expected);
        s_result += -1;
    } else {
        printf("ok   %-66s (%d)\n", name, got);
    }
}

/*
 *  A log handler that only counts: a check reads the difference around one
 *  command, so what the rest of the test logs does not count.
 */
PRIVATE int count_errors(void *h, int priority, const char *bf, size_t len)
{
    s_errors++;
    return 0;
}

/*
 *  The answer of a command of `service` asked by `username`, as an entry gate
 *  hands it: with its `__username__` in the kw.
 */
PRIVATE json_t *ask(
    hgobj gobj,
    const char *service,
    const char *username,
    const char *command,
    json_t *kw  // owned
)
{
    json_object_set_new(kw, "__username__", json_string(username));
    return gobj_command(gobj_find_service(service, TRUE), command, kw, gobj);
}

PRIVATE void check_command(
    hgobj gobj,
    const char *what,
    const char *service,
    const char *username,
    const char *command,
    json_t *kw,  // owned
    int expected
)
{
    json_t *answer = ask(gobj, service, username, command, kw);
    int result = (int)kw_get_int(gobj, answer, "result", -999, 0);
    if(result != expected) {
        printf("     %s -> %d '%s'\n", command, result, kw_get_str(gobj, answer, "comment", "", 0));
    }
    JSON_DECREF(answer)
    char name[NAME_MAX];
    snprintf(name, sizeof(name), "%s: %s, %s", username, command, what);
    check_int(name, result, expected);
}

/*
 *  A user as it is stored, the hidden columns too. The caller owns it.
 */
PRIVATE json_t *stored_user(hgobj gobj, const char *username)
{
    return gobj_get_node(
        gobj_find_service("treedb_authzs", TRUE),
        "users",
        json_pack("{s:s}", "id", username),
        json_pack("{s:b, s:b}", "fkey_only_id", 1, "show_hidden", 1),
        gobj
    );
}

PRIVATE int roles_of(hgobj gobj, const char *username)
{
    json_t *user = stored_user(gobj, username);
    int roles = user? (int)json_array_size(json_object_get(user, "roles")) : -1;
    JSON_DECREF(user)
    return roles;
}

PRIVATE int credentials_of(hgobj gobj, const char *username)
{
    json_t *user = stored_user(gobj, username);
    int credentials = user? (int)json_array_size(json_object_get(user, "credentials")) : -1;
    JSON_DECREF(user)
    return credentials;
}

PRIVATE json_t *user_node(const char *username)
{
    return json_pack("{s:s, s:s}", "topic_name", "users", "node_id", username);
}

PRIVATE json_t *user_update(const char *username, const char *role_ref, BOOL autolink)
{
    json_t *kw = json_pack("{s:s, s:{s:s, s:{s:s}}, s:{s:b}}",
        "topic_name", "users",
        "record",
            "id", username,
            "properties", "note", "x",
        "options",
            "autolink", autolink
    );
    if(role_ref) {
        json_object_set_new(
            json_object_get(kw, "record"),
            "roles",
            empty_string(role_ref)? json_array() : json_pack("[s]", role_ref)
        );
    }
    return kw;
}

PRIVATE json_t *link_of(const char *role, const char *username)
{
    json_t *kw = json_object();
    json_object_set_new(kw, "parent_ref", json_sprintf("roles^%s^users", role));
    json_object_set_new(kw, "child_ref", json_sprintf("users^%s", username));
    return kw;
}

/*
 *  The link of the role `child` under another role: an fkey of one value
 */
PRIVATE json_t *link_of_child(const char *parent)
{
    json_t *kw = json_object();
    json_object_set_new(kw, "parent_ref", json_sprintf("roles^%s^roles", parent));
    json_object_set_new(kw, "child_ref", json_string("roles^child"));
    return kw;
}

PRIVATE int child_hangs_from(hgobj gobj, const char *parent)
{
    json_t *role = gobj_get_node(
        gobj_find_service("treedb_authzs", TRUE),
        "roles",
        json_pack("{s:s}", "id", "child"),
        json_pack("{s:b}", "fkey_only_id", 1),
        gobj
    );
    json_t *jn_parent = json_object_get(role, "parent_role_id");
    if(json_is_array(jn_parent)) {
        jn_parent = json_array_get(jn_parent, 0);
    }
    const char *id = json_string_value(jn_parent);
    int hangs = id && strcmp(id, parent)==0? 1 : 0;
    JSON_DECREF(role)
    return hangs;
}

/*
 *  The kw that opens a treedb with one topic
 */
PRIVATE json_t *small_treedb(const char *treedb_name)
{
    return json_pack("{s:s, s:s, s:{s:s, s:i, s:[{s:s, s:s, s:s, s:i, s:{s:{s:s, s:i, s:s, s:[s,s]}}}]}}",
        "filename_mask", "%Y",
        "treedb_name", treedb_name,
        "treedb_schema",
            "id", treedb_name,
            "schema_version", 1,
            "topics",
                "id", "notes",
                "pkey", "id",
                "system_flag", "sf_string_key",
                "topic_version", 1,
                "cols",
                    "id",
                        "header", "Id",
                        "fillspace", 10,
                        "type", "string",
                        "flag", "persistent", "required"
    );
}

/*
 *  The kw of a command with what a client adds to it: the scope of its role
 */
PRIVATE json_t *with_scope(json_t *kw, const char *topic_name, const char *id)
{
    if(topic_name) {
        json_object_set_new(kw, "topic_name", json_string(topic_name));
    }
    if(id) {
        json_object_set_new(kw, "id", json_string(id));
        json_t *record = json_object_get(kw, "record");
        if(!record) {
            json_object_set_new(kw, "record", json_pack("{s:s}", "id", id));
        }
    }
    return kw;
}

/*
 *  Write the credentials of a user as they are, by the treedb: what no
 *  command writes
 */
PRIVATE void write_credentials(hgobj gobj, const char *username, json_t *credentials) // owned
{
    json_t *node = gobj_update_node(
        gobj_find_service("treedb_authzs", TRUE),
        "users",
        json_pack("{s:s, s:o}", "id", username, "credentials", credentials),
        0,
        gobj
    );
    check_int("the credentials are written", node? 1 : 0, 1);
    JSON_DECREF(node)
}

PRIVATE json_t *bad_credential(void)
{
    return json_pack("{s:s, s:{s:s, s:s}, s:{s:i, s:s}}",
        "type", "password",
        "secretData",
            "value", "*** not base64 ***",
            "salt", "*** not base64 ***",
        "credentialData",
            "hashIterations", 1000,
            "algorithm", "sha256"
    );
}

/*
 *  check-user-pwd says the match in its comment
 */
PRIVATE int password_matches(hgobj gobj, const char *username, const char *password)
{
    json_t *answer = ask(gobj, "authz", "admin", "check-user-pwd",
        json_pack("{s:s, s:s}", "username", username, "password", password)
    );
    int matches = strstr(kw_get_str(gobj, answer, "comment", "", 0), "Yes")? 1 : 0;
    JSON_DECREF(answer)
    return matches;
}

PRIVATE int size_of_list(hgobj gobj, const char *service, const char *command)
{
    json_t *answer = ask(gobj, service, "admin", command, json_object());
    int size = (int)json_array_size(json_object_get(answer, "data"));
    JSON_DECREF(answer)
    return size;
}

/*
 *  May `who` give the role `viewer` to `user`, as register-idp-user asks it
 */
PRIVATE int may_link(hgobj gobj, const char *who, const char *user)
{
    json_t *answer = gobj_local_method(
        gobj_find_service("authz", TRUE),
        "has_role",
        json_pack("{s:s, s:s, s:s}", "role", "viewer", "user", user, "__username__", who),
        gobj
    );
    int may = kw_get_bool(gobj, answer, "may_link", 0, 0)? 1 : 0;
    JSON_DECREF(answer)
    return may;
}

/***************************************************************
 *              The checks
 ***************************************************************/
PRIVATE void check_nodes(hgobj gobj)
{
    const char *db = "treedb_authzs";

    /*  1  */
    check_command(gobj, "its node", db, "bob_op", "node", user_node("bob"), 0);
    check_command(gobj, "another", db, "bob_op", "node", user_node("alice"), REFUSED);
    check_command(gobj, "another, with the scope added", db, "bob_op", "node",
        with_scope(user_node("alice"), NULL, "bob"), REFUSED);
    check_command(gobj, "the topic, with the scope added", db, "bob_op", "nodes",
        with_scope(json_object(), "users", "bob"), REFUSED);
    check_command(gobj, "its node", db, "bob_op", "update-node", user_update("bob", NULL, FALSE), 0);
    check_command(gobj, "another, with the scope added", db, "bob_op", "update-node",
        with_scope(user_update("alice", NULL, FALSE), NULL, "bob"), REFUSED);
    check_command(gobj, "its node, a permission it has not", db, "bob_op", "delete-node",
        json_pack("{s:s, s:{s:s}}", "topic_name", "users", "record", "id", "bob"), REFUSED);

    check_command(gobj, "its topic", db, "users_op", "nodes", with_scope(json_object(), "users", NULL), 0);
    check_command(gobj, "another topic", db, "users_op", "nodes", with_scope(json_object(), "roles", NULL), REFUSED);
    check_command(gobj, "with the scope added", db, "users_op", "print-tranger",
        with_scope(json_object(), "users", NULL), REFUSED);
    check_command(gobj, "with the scope added", db, "users_op", "shoot-snap",
        with_scope(json_pack("{s:s}", "name", "s1"), "users", NULL), REFUSED);
    check_command(gobj, "with the scope added", db, "users_op", "treedb-info",
        with_scope(json_object(), "users", NULL), REFUSED);
    check_command(gobj, "no scope", db, "admin", "print-tranger", json_object(), 0);

    /*  2  */
    check_command(gobj, "a role to its user", db, "users_op", "link-nodes", link_of("admin", "bob"), REFUSED);
    check_command(gobj, "a role to its user, with the scope added", db, "users_op", "link-nodes",
        with_scope(link_of("admin", "bob"), "users", "bob"), REFUSED);
    check_command(gobj, "a role to its user", db, "bob_op", "link-nodes",
        with_scope(link_of("admin", "bob"), "users", "bob"), REFUSED);
    check_command(gobj, "a role out of its scope", db, "giver", "link-nodes", link_of("admin", "bob"), REFUSED);
    check_int("bob has no role", roles_of(gobj, "bob"), 0);
    check_command(gobj, "the role of its scope", db, "giver", "link-nodes", link_of("viewer", "bob"), 0);
    check_int("bob has a role", roles_of(gobj, "bob"), 1);
    check_command(gobj, "the role of its user", db, "users_op", "unlink-nodes", link_of("viewer", "bob"), REFUSED);

    check_command(gobj, "autolink, the same role", db, "users_op", "update-node",
        user_update("bob", "roles^viewer^users", TRUE), 0);
    check_command(gobj, "autolink, another role", db, "users_op", "update-node",
        user_update("bob", "roles^admin^users", TRUE), REFUSED);
    check_command(gobj, "autolink, no role", db, "users_op", "update-node",
        user_update("bob", "", TRUE), REFUSED);
    check_int("bob keeps its role", roles_of(gobj, "bob"), 1);
    check_command(gobj, "autolink, a role out of its scope", db, "giver", "update-node",
        user_update("bob", "roles^admin^users", TRUE), REFUSED);
    check_command(gobj, "autolink, no role", db, "giver", "update-node",
        user_update("bob", "", TRUE), 0);
    check_int("bob has no role", roles_of(gobj, "bob"), 0);
    check_command(gobj, "autolink, the role of its scope", db, "giver", "update-node",
        user_update("bob", "roles^viewer^users", TRUE), 0);
    check_int("bob has a role", roles_of(gobj, "bob"), 1);
    check_command(gobj, "the role of its scope", db, "giver", "unlink-nodes", link_of("viewer", "bob"), 0);
    check_int("bob has no role", roles_of(gobj, "bob"), 0);

    /*  3  */
    json_t *users_of_admin = json_pack("{s:s, s:s, s:s}",
        "topic_name", "roles", "node_id", "admin", "hook", "users");
    json_t *roles_of_admin = json_pack("{s:s, s:s, s:s}",
        "topic_name", "roles", "node_id", "admin", "hook", "roles");
    check_command(gobj, "the users of a role", db, "roles_op", "children",
        json_deep_copy(users_of_admin), REFUSED);
    check_command(gobj, "the users of a role", db, "reader", "children",
        json_deep_copy(users_of_admin), 0);
    check_command(gobj, "the roles of a role", db, "roles_op", "children",
        json_deep_copy(roles_of_admin), 0);
    check_command(gobj, "the users of a role", db, "roles_op", "jtree",
        json_deep_copy(users_of_admin), REFUSED);
    check_command(gobj, "the roles of a role", db, "roles_op", "jtree",
        json_deep_copy(roles_of_admin), 0);
    JSON_DECREF(users_of_admin)
    JSON_DECREF(roles_of_admin)

    /*  13  */
    check_command(gobj, "the first parent", db, "admin", "link-nodes", link_of_child("parent_a"), 0);
    check_command(gobj, "a parent of its scope, the one it leaves is not", db, "mover", "link-nodes",
        link_of_child("parent_b"), REFUSED);
    check_int("the child keeps its parent", child_hangs_from(gobj, "parent_a"), 1);
    check_command(gobj, "another parent", db, "admin", "link-nodes", link_of_child("parent_b"), 0);
    check_int("the child has the other parent", child_hangs_from(gobj, "parent_b"), 1);
    check_command(gobj, "the parent that it has", db, "mover", "link-nodes", link_of_child("parent_b"), 0);

    /*  15  */
    int errors = s_errors;
    check_command(gobj, "a deny with a scope that is no value", db, "bad_deny_op", "nodes",
        with_scope(json_object(), "users", NULL), REFUSED);
    check_int("and the role is said", s_errors > errors? 1 : 0, 1);

    /*  16  */
    check_command(gobj, "its own treedb, by its name", db, "admin", "topics",
        json_pack("{s:s}", "treedb_name", db), 0);
    check_command(gobj, "a treedb of no service", db, "admin", "topics",
        json_pack("{s:s}", "treedb_name", "treedb_none"), REFUSED);
    check_command(gobj, "a treedb of no service", db, "admin", "treedb-info",
        json_pack("{s:s}", "treedb_name", "treedb_none"), REFUSED);
}

PRIVATE void check_users(hgobj gobj)
{
    /*  4  */
    check_command(gobj, "no role", "authz", "users_op", "create-user",
        json_pack("{s:s}", "username", "carol"), 0);
    check_command(gobj, "with a role", "authz", "users_op", "create-user",
        with_scope(json_pack("{s:s, s:s}", "username", "dave", "role", "roles^admin^users"), "users", NULL),
        REFUSED);
    check_int("dave is not created", roles_of(gobj, "dave"), -1);
    check_command(gobj, "a role to its user", "authz", "users_op", "update-user",
        with_scope(json_pack("{s:s, s:s}", "username", "carol", "role", "roles^admin^users"), "users", NULL),
        REFUSED);
    check_command(gobj, "a role out of its scope", "authz", "giver", "update-user",
        json_pack("{s:s, s:s}", "username", "carol", "role", "roles^admin^users"), REFUSED);
    check_int("carol has no role", roles_of(gobj, "carol"), 0);
    check_command(gobj, "the role of its scope", "authz", "giver", "update-user",
        json_pack("{s:s, s:s}", "username", "carol", "role", "roles^viewer^users"), 0);
    check_int("carol has a role", roles_of(gobj, "carol"), 1);

    /*  4b  */
    check_command(gobj, "a role more", "treedb_authzs", "admin", "link-nodes", link_of("admin", "carol"), 0);
    check_int("carol has two roles", roles_of(gobj, "carol"), 2);
    check_command(gobj, "the role of its scope, that replaces another", "authz", "giver", "update-user",
        json_pack("{s:s, s:s}", "username", "carol", "role", "roles^viewer^users"), REFUSED);
    check_int("carol has two roles", roles_of(gobj, "carol"), 2);
    check_int("has_role: giver may not replace the roles of carol", may_link(gobj, "giver", "carol"), 0);
    check_int("has_role: giver may give a role to a new user", may_link(gobj, "giver", "nobody"), 1);
    check_int("has_role: admin may replace the roles of carol", may_link(gobj, "admin", "carol"), 1);

    hgobj authz = gobj_find_service("authz", TRUE);
    gobj_write_str_attr(authz, "default_role", "viewer");
    gobj_send_event(authz, EV_IDP_USER_CREATED, json_pack("{s:s}", "username", "carol"), gobj);
    check_int("default_role: carol keeps her two roles", roles_of(gobj, "carol"), 2);
    gobj_send_event(authz, EV_IDP_USER_CREATED, json_pack("{s:s}", "username", "newcomer"), gobj);
    check_int("default_role: a new user has it", roles_of(gobj, "newcomer"), 1);
    gobj_write_str_attr(authz, "default_role", "");

    check_command(gobj, "a role in the place of two", "authz", "admin", "update-user",
        json_pack("{s:s, s:s}", "username", "carol", "role", "roles^viewer^users"), 0);
    check_int("carol has one role", roles_of(gobj, "carol"), 1);

    check_command(gobj, "another, with the scope added", "authz", "bob_op", "set-user-pwd",
        with_scope(json_pack("{s:s, s:s}", "username", "alice", "password", "x"), "users", "bob"), REFUSED);
    check_int("alice has no password", credentials_of(gobj, "alice"), 0);
    check_command(gobj, "its user", "authz", "bob_op", "set-user-pwd",
        json_pack("{s:s, s:s}", "username", "bob", "password", "x"), 0);
    check_command(gobj, "the list, with the scope added", "authz", "bob_op", "users",
        with_scope(json_object(), "users", "bob"), REFUSED);
    check_command(gobj, "its topic", "authz", "users_op", "users", json_object(), 0);
    check_command(gobj, "with the scope added", "authz", "users_op", "roles",
        with_scope(json_object(), "users", NULL), REFUSED);
    check_command(gobj, "the roles of its user are of another topic", "authz", "bob_op", "user-authzs",
        json_pack("{s:s}", "username", "bob"), REFUSED);
    check_command(gobj, "both topics", "authz", "reader", "user-authzs",
        json_pack("{s:s}", "username", "bob"), 0);
    check_command(gobj, "with the scope added", "authz", "users_op", "add-jwk",
        with_scope(json_pack("{s:s, s:s}", "kid", "https://issuer", "n", "AQAB"), "users", NULL), REFUSED);
    check_command(gobj, "of everybody", "authz", "users_op", "set-max-sessions",
        with_scope(json_pack("{s:i}", "max_sessions", 3), "users", NULL), REFUSED);
    check_command(gobj, "of its user", "authz", "users_op", "set-max-sessions",
        json_pack("{s:s, s:i}", "username", "bob", "max_sessions", 3), 0);
}

PRIVATE void check_records(hgobj gobj)
{
    const char *tranger = "tranger_authz";

    /*  5  */
    check_command(gobj, "its topic", tranger, "records_op", "list-keys",
        with_scope(json_object(), "users", NULL), 0);
    check_command(gobj, "another topic", tranger, "records_op", "list-keys",
        with_scope(json_object(), "roles", NULL), REFUSED);
    check_command(gobj, "with the scope added", tranger, "records_op", "print-tranger",
        with_scope(json_object(), "users", NULL), REFUSED);
    check_command(gobj, "of all, with the scope added", tranger, "records_op", "retention-info",
        with_scope(json_object(), "users", NULL), REFUSED);

    check_command(gobj, "its topic", tranger, "records_op", "open-iterator",
        json_pack("{s:s, s:s, s:s}", "topic_name", "users", "key", "bob", "iterator_id", "it_users"), 0);
    check_command(gobj, "another topic", tranger, "admin", "open-iterator",
        json_pack("{s:s, s:s, s:s}", "topic_name", "roles", "key", "admin", "iterator_id", "it_roles"), 0);
    check_command(gobj, "its topic, by the handle", tranger, "records_op", "get-page",
        json_pack("{s:s, s:i, s:i}", "iterator_id", "it_users", "from_rowid", 1, "limit", 1), 0);
    check_command(gobj, "another topic, by the handle, with the scope added", tranger, "records_op", "get-page",
        with_scope(json_pack("{s:s, s:i, s:i}", "iterator_id", "it_roles", "from_rowid", 1, "limit", 1), "users", NULL),
        REFUSED);
    check_command(gobj, "another topic, by the handle, with the scope added", tranger, "records_op", "close-iterator",
        with_scope(json_pack("{s:s}", "iterator_id", "it_roles"), "users", NULL), REFUSED);
    check_command(gobj, "its topic, by the handle", tranger, "records_op", "close-iterator",
        json_pack("{s:s}", "iterator_id", "it_users"), 0);
    check_command(gobj, "by the handle", tranger, "admin", "close-iterator",
        json_pack("{s:s}", "iterator_id", "it_roles"), 0);

    /*  6  */
    check_command(gobj, "all of them, with the scope added", "treedbs", "treedbs_op", "treedbs",
        json_pack("{s:s}", "treedb_name", "treedb_one"), REFUSED);
    check_command(gobj, "no scope", "treedbs", "admin", "treedbs", json_object(), 0);

    /*  14  */
    const char *names[] = {"treedb_two", "TREEDB_TWO", 0};
    check_command(gobj, "no scope", "treedbs", "admin", "open-treedb", small_treedb("treedb_two"), 0);
    check_command(gobj, "no scope", "treedbs", "admin", "open-treedb", small_treedb("treedb_three"), 0);
    for(int i=0; names[i]; i++) {
        check_command(gobj, names[i], "treedbs", "not_two_op", "delete-topic",
            json_pack("{s:s, s:s, s:b}", "treedb_name", names[i], "topic_name", "notes", "force", 1), REFUSED);
    }
    check_command(gobj, "out of its deny", "treedbs", "not_two_op", "delete-topic",
        json_pack("{s:s, s:s, s:b}", "treedb_name", "treedb_three", "topic_name", "notes", "force", 1), 0);
    check_command(gobj, "no scope", "treedbs", "admin", "close-treedb",
        json_pack("{s:s, s:b}", "treedb_name", "TREEDB_TWO", "force", 1), 0);
    check_command(gobj, "no scope", "treedbs", "admin", "close-treedb",
        json_pack("{s:s, s:b}", "treedb_name", "treedb_three", "force", 1), 0);
}

PRIVATE void check_credentials_and_keys(hgobj gobj)
{
    /*  7  */
    check_command(gobj, "with a password", "authz", "admin", "create-user",
        json_pack("{s:s, s:s}", "username", "erin", "password", "secret"), 0);
    json_t *user = stored_user(gobj, "erin");
    json_t *data = json_object_get(
        json_array_get(json_object_get(user, "credentials"), 0), "credentialData"
    );
    check_int("hashIterations of the attribute",
        (int)json_integer_value(json_object_get(data, "hashIterations")), 1000);
    const char *algorithm = json_string_value(json_object_get(data, "algorithm"));
    check_int("algorithm of the attribute", algorithm && strcmp(algorithm, "sha512")==0? 1 : 0, 1);
    JSON_DECREF(user)
    check_int("the password matches", password_matches(gobj, "erin", "secret"), 1);
    check_int("another does not", password_matches(gobj, "erin", "Secret"), 0);

    /*  8  */
    check_command(gobj, "with credentials in the kw", "authz", "admin", "create-user",
        json_pack("{s:s, s:[o]}", "username", "frank", "credentials", bad_credential()), 0);
    check_int("frank has no credentials", credentials_of(gobj, "frank"), 0);
    check_command(gobj, "with credentials in the kw", "authz", "admin", "update-user",
        json_pack("{s:s, s:[o]}", "username", "frank", "credentials", bad_credential()), 0);
    check_int("frank has no credentials", credentials_of(gobj, "frank"), 0);

    /*  9  */
    write_credentials(gobj, "frank", json_pack("[o]", bad_credential()));
    int errors = s_errors;
    check_int("a credential that is not base64 matches nothing", password_matches(gobj, "frank", "x"), 0);
    check_int("and says it in the log", s_errors > errors? 1 : 0, 1);

    /*  10  */
    user = stored_user(gobj, "erin");
    json_t *good = json_deep_copy(json_array_get(json_object_get(user, "credentials"), 0));
    JSON_DECREF(user)
    json_t *four = json_array();
    for(int i=0; i<3; i++) {
        json_t *other = json_deep_copy(good);
        json_object_set_new(json_object_get(other, "secretData"), "salt", json_string("AAAAAAAAAAAAAAAAAAAAAA=="));
        json_array_append_new(four, other);
    }
    json_t *five = json_deep_copy(four);
    json_array_append_new(five, json_deep_copy(json_array_get(four, 0)));
    json_array_append_new(four, json_deep_copy(good));
    json_array_append_new(five, good);

    write_credentials(gobj, "erin", four);
    errors = s_errors;
    check_int("the fourth credential is checked", password_matches(gobj, "erin", "secret"), 1);
    check_int("and logs no error", s_errors - errors, 0);
    write_credentials(gobj, "erin", five);
    errors = s_errors;
    check_int("the fifth is not", password_matches(gobj, "erin", "secret"), 0);
    check_int("and logs one error", s_errors - errors, 1);

    /*  11  */
    int keys = size_of_list(gobj, "authz", "list-jwk");
    check_command(gobj, "an algorithm that is none", "authz", "admin", "add-jwk",
        json_pack("{s:s, s:s, s:s}", "kid", "https://issuer", "n", "AQAB", "alg", "XX999"), -1);
    check_int("a key that cannot be made leaves nothing", size_of_list(gobj, "authz", "list-jwk"), keys);

    /*  12  */
    check_command(gobj, "a filter that is a list", "authz", "admin", "users",
        json_pack("{s:[s]}", "filter", "bob"), -1);
    check_command(gobj, "a filter that is a list", "treedb_authzs", "admin", "nodes",
        json_pack("{s:s, s:[s]}", "topic_name", "users", "filter", "bob"), -1);
    check_command(gobj, "a filter", "treedb_authzs", "admin", "nodes",
        json_pack("{s:s, s:{s:s}}", "topic_name", "users", "filter", "id", "bob"), 0);
}

PRIVATE void run_checks(hgobj gobj)
{
    check_command(gobj, "", "authz", "admin", "create-user", json_pack("{s:s}", "username", "alice"), 0);
    check_command(gobj, "", "authz", "admin", "create-user", json_pack("{s:s}", "username", "bob"), 0);

    check_nodes(gobj);
    check_users(gobj);
    check_records(gobj);
    check_credentials_and_keys(gobj);
}

/***************************************************************
 *              Framework Methods
 ***************************************************************/
PRIVATE void mt_create(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    priv->timer = gobj_create_pure_child(gobj_name(gobj), C_TIMER, 0, gobj);
}

PRIVATE int mt_start(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    gobj_start(priv->timer);
    return 0;
}

PRIVATE int mt_stop(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    gobj_stop(priv->timer);
    return 0;
}

PRIVATE int mt_play(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    set_timeout(priv->timer, 10);   // fire once, inside the loop
    return 0;
}

PRIVATE int mt_pause(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    clear_timeout(priv->timer);
    return 0;
}

/***************************************************************
 *              Actions
 ***************************************************************/
/*
 *  First fire: run the checks, then arm the death timer. Second fire:
 *  set_yuno_must_die(), from inside the running loop.
 */
PRIVATE int ac_timer(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->dying) {
        JSON_DECREF(kw)
        set_yuno_must_die();
        return 0;
    }

    run_checks(gobj);

    priv->dying = TRUE;
    set_timeout(priv->timer, 10);
    JSON_DECREF(kw)
    return 0;
}

/***************************************************************
 *              GClass registration
 ***************************************************************/
PRIVATE sdata_desc_t attrs_table[] = {
    SDATA_END()
};

PRIVATE const GMETHODS gmt = {
    .mt_create = mt_create,
    .mt_start  = mt_start,
    .mt_stop   = mt_stop,
    .mt_play   = mt_play,
    .mt_pause  = mt_pause,
};

PRIVATE int register_c_test_scoped_commands(void)
{
    ev_action_t st_idle[] = {
        {EV_TIMEOUT, ac_timer, 0},
        {0, 0, 0}
    };
    states_t states[] = {
        {ST_IDLE, st_idle},
        {0, 0}
    };
    event_type_t event_types[] = {
        {EV_TIMEOUT, 0},
        {0, 0}
    };
    hgclass gc = gclass_create(
        C_TEST_SCOPED_COMMANDS,
        event_types,
        states,
        &gmt,
        0,                          // lmt
        attrs_table,
        sizeof(PRIVATE_DATA),
        0,                          // authz_table
        0,                          // command_table
        0,                          // trace_level
        0                           // gclass_flag
    );
    return gc ? 0 : -1;
}

PRIVATE int register_yuno_and_more(void)
{
    return register_c_test_scoped_commands();
}

/***************************************************************************
 *              Main
 ***************************************************************************/
int main(int argc, char *argv[])
{
    glog_init();
    gobj_log_add_handler("stdout", "stdout", LOG_OPT_ALL, 0);
    gobj_log_register_handler("count_errors", 0, count_errors, 0);
    gobj_log_add_handler("count_errors", "count_errors", LOG_OPT_UP_ERROR, 0);

    unsigned long memory_check_list[] = {0, 0};
    set_memory_check_list(memory_check_list);

    helper_quote2doublequote(fixed_config);
    helper_quote2doublequote(variable_config);

    /*  The stores must exist before the services autostart  */
    rmrdir(STORE);
    mkrdir(STORE, 02770);
    rmrdir(TREEDBS);
    mkrdir(TREEDBS, 02770);

    yuneta_setup(
        NULL,                   // persistent_attrs
        command_parser,         // command_parser
        NULL,                   // stats_parser
        NULL,                   // authz_checker: C_AUTHZ's
        NULL,                   // authentication_parser
        MEM_MAX_BLOCK,
        MEM_MAX_SYSTEM_MEMORY
    );

    int result = yuneta_entry_point(
        argc, argv,
        APP, APP_VERSION, APP_SUPPORT, APP_DOC, APP_DATETIME,
        fixed_config,
        variable_config,
        register_yuno_and_more,
        NULL                    // cleaning
    );

    rmrdir(STORE);
    rmrdir(TREEDBS);

    size_t leaked = get_cur_system_memory();
    check_int("no memory leak", (int)leaked, 0);

    printf("\n%s: %s\n", APP, (s_result == 0 && result == 0) ? "PASS" : "FAIL");
    return (s_result != 0 || result != 0)? -1 : 0;
}
