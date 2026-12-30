/****************************************************************************
 *          test_authz_scoped_permissions.c
 *
 *          The scope of a permission: a role's `parameters` (C_AUTHZ).
 *
 *          A role grants a permission only when the kw of the check carries
 *          what its `parameters` say: each key with its value, or one of its
 *          list of values. An entry of `permissions` may carry its own
 *          `parameters`, which replace the role's for that entry. A role
 *          with no `parameters` grants as it always did.
 *            1. viewer   read-scenarios for s1 only: s1 yes, s2 no, a kw
 *                        with no scenario_id no, another permission no
 *            2. multi    read for s1 and s2 (its entry's list), run for s2
 *                        (the role's scope, the entry has none)
 *            3. reader   read-scenarios with no scope: any scenario, and a
 *                        kw with none
 *            4. denier   run-scenarios for all, denied for s1 by a scoped
 *                        entry: s1 no, s2 yes; a kw with no scenario_id
 *                        no: a scoped deny fails CLOSED, it applies unless
 *                        the kw says a value out of its scope
 *            5. the value is compared as json: the scope "s1" does not
 *               match the integer 1, nor "S1"
 *            6. a scope that is not a dict grants nothing and logs an
 *               error once per check
 *            -  none of 1-5 logs an error: the scope of a grant is checked
 *               only when its own permission is asked
 *            7. a scope may name only the keys the permission declares (the
 *               `items` of its SDATAAUTHZ: what the service builds into the
 *               kw itself): command-agent declares none, so a role scoping it
 *               on scenario_id -- a key the CLIENT could put in the kw --
 *               grants nothing and logs an error
 *            8. outsider  no permission here, a child role with `*` in the
 *                        service `elsewhere`: a `required_services` the
 *                        client puts in the kw of the check does not bring
 *                        the permissions of another service into this one
 *                        (it did up to 7.29.1)
 *            9. kw_scoped, kw_denier  a scope on `kw` of __execute_command__
 *                        (declared, but a json: the request as the client
 *                        sends it, read before its parameters) is not a
 *                        value to scope on: the grant is left out and the
 *                        deny applies to all, with an error. Up to 7.29.1
 *                        the grant held when the client sent exactly that
 *                        kw, and the deny never applied to another one
 *            -  typed_reader, typed_denier, empty_denier, null_denier  a
 *                        scope whose value can be equal to none (the
 *                        integer 1 for a key that is a string, an empty
 *                        list, a null): the grant is left out and the deny
 *                        applies to all, with an error. Before, a deny of
 *                        the first two never applied
 *            -  pair_denier, pair_denier2  such a value beside a key that
 *                        is out of the scope: the deny applies to all too,
 *                        in any order of the keys
 *            -  level_denier, weight_denier  a key that is an integer, or
 *                        a real (2 is 2.0): the deny applies to its value,
 *                        not to another one, and to a check that says the
 *                        key with another type
 *            -  number_denier, text_denier  a `deny` of 1 or "true" in an
 *                        entry of the role: the entry denies, with an
 *                        error. Before, it granted. null_deny  a null is no
 *                        deny
 *           10. what a deny is worth against a grant of the same user, in
 *               the two binaries of this file:
 *                 - test_authz_scoped_permissions, `deny_wins` false (the
 *                   default): the order decides, as up to 7.33.0. star_denier
 *                   (`*`, then a deny of run-scenarios) runs: the `*` was
 *                   weighed first. late_grant (a deny of run-scenarios for
 *                   s1, then a plain grant) runs s1: the last entry of a
 *                   permission stays. two_roles (a role that denies
 *                   run-scenarios and a role that grants it) runs. The deny
 *                   not applied is said in ONE warning, the rest in its
 *                   minute are counted, not said
 *                 - test_authz_scoped_permissions_deny_wins, `deny_wins`
 *                   true: none of the three runs, and no warning. What no
 *                   deny names (read-scenarios of star_denier, s2 of
 *                   late_grant) is granted in both
 *               Cases 1 to 9 answer the same in both.
 *
 *          A real C_AUTHZ service over a temp tranger store, its roles and
 *          users seeded by initial_load. The checks ask the permissions of
 *          this driver (its authz table) as the service `checked`, from a
 *          timer action inside the running loop (see test_command_delete_user.c
 *          for why).
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <stdio.h>
#include <string.h>
#include <yunetas.h>

#ifdef DENY_WINS
#define APP             "test_authz_scoped_permissions_deny_wins"
#define STORE           "/tmp/test_authz_scoped_permissions_deny_wins_store"
#define DENY_WINS_CONFIG "true"
#else
#define APP             "test_authz_scoped_permissions"
#define STORE           "/tmp/test_authz_scoped_permissions_store"
#define DENY_WINS_CONFIG "false"
#endif
#define APP_VERSION     "1.0.0"
#define APP_SUPPORT     "<support@artgins.com>"
#define APP_DOC         "scoped permissions of C_AUTHZ"
#define APP_DATETIME    ""

#define SHADOWED_DENY   "A deny of the user's roles is not applied"

#define MEM_MAX_BLOCK           0
#define MEM_MAX_SYSTEM_MEMORY   0

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE int s_result = 0;   /* accumulated check result, read after entry_point */
PRIVATE int s_errors = 0;   /* logs of priority ERROR and up, see count_errors() */
PRIVATE int s_shadowed = 0; /* warnings of a deny not applied, see count_shadowed() */

GOBJ_DEFINE_GCLASS(C_TEST_SCOPED);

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
            'name': 'checked',                                      \n\
            'gclass': 'C_TEST_SCOPED',                              \n\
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
                'deny_wins': " DENY_WINS_CONFIG ",                  \n\
                'initial_load': {                                   \n\
                    'roles': [                                      \n\
                        {                                           \n\
                            'id': 'viewer',                         \n\
                            'description': 'reads s1',              \n\
                            'realm_id': '*',                        \n\
                            'service': 'checked',                   \n\
                            'permission': 'read-scenarios',         \n\
                            'parameters': {'scenario_id': ['s1']}   \n\
                        },                                          \n\
                        {                                           \n\
                            'id': 'multi',                          \n\
                            'description': 'reads s1+s2, runs s2',  \n\
                            'realm_id': '*',                        \n\
                            'service': 'checked',                   \n\
                            'parameters': {'scenario_id': 's2'},    \n\
                            'permissions': [                        \n\
                                {                                   \n\
                                    'permission': 'read-scenarios', \n\
                                    'parameters': {                 \n\
                                        'scenario_id': ['s1', 's2'] \n\
                                    }                               \n\
                                },                                  \n\
                                {'permission': 'run-scenarios'}     \n\
                            ]                                       \n\
                        },                                          \n\
                        {                                           \n\
                            'id': 'reader',                         \n\
                            'description': 'reads all',             \n\
                            'realm_id': '*',                        \n\
                            'service': 'checked',                   \n\
                            'permission': 'read-scenarios'          \n\
                        },                                          \n\
                        {                                           \n\
                            'id': 'denier',                         \n\
                            'description': 'runs all but s1',       \n\
                            'realm_id': '*',                        \n\
                            'service': 'checked',                   \n\
                            'permission': 'run-scenarios',          \n\
                            'permissions': [                        \n\
                                {                                   \n\
                                    'permission': 'run-scenarios',  \n\
                                    'deny': true,                   \n\
                                    'parameters': {                 \n\
                                        'scenario_id': ['s1']       \n\
                                    }                               \n\
                                }                                   \n\
                            ]                                       \n\
                        },                                          \n\
                        {                                           \n\
                            'id': 'undeclared',                     \n\
                            'description': 'a scope not declared',  \n\
                            'realm_id': '*',                        \n\
                            'service': 'checked',                   \n\
                            'permission': 'command-agent',          \n\
                            'parameters': {'scenario_id': ['s1']}   \n\
                        },                                          \n\
                        {                                           \n\
                            'id': 'outsider',                       \n\
                            'description': 'nothing here; a child elsewhere', \n\
                            'realm_id': '*',                        \n\
                            'service': 'checked'                    \n\
                        },                                          \n\
                        {                                           \n\
                            'id': 'outsider_child',                 \n\
                            'description': 'runs, in another service', \n\
                            'realm_id': '*',                        \n\
                            'service': 'elsewhere',                 \n\
                            'permission': '*',                      \n\
                            'parent_role_id': 'roles^outsider^roles' \n\
                        },                                          \n\
                        {                                           \n\
                            'id': 'kw_scoped',                      \n\
                            'description': 'a scope on the json kw', \n\
                            'realm_id': '*',                        \n\
                            'service': 'checked',                   \n\
                            'permission': '__execute_command__',    \n\
                            'parameters': {'kw': {'id': 'x'}}       \n\
                        },                                          \n\
                        {                                           \n\
                            'id': 'kw_denier',                      \n\
                            'description': 'a deny on the json kw', \n\
                            'realm_id': '*',                        \n\
                            'service': 'checked',                   \n\
                            'permission': '__execute_command__',    \n\
                            'permissions': [                        \n\
                                {                                   \n\
                                    'permission': '__execute_command__', \n\
                                    'deny': true,                   \n\
                                    'parameters': {'kw': {'id': 'x'}} \n\
                                }                                   \n\
                            ]                                       \n\
                        },                                          \n\
                        {                                           \n\
                            'id': 'star_denier',                    \n\
                            'description': 'all but run',           \n\
                            'realm_id': '*',                        \n\
                            'service': 'checked',                   \n\
                            'permission': '*',                      \n\
                            'permissions': [                        \n\
                                {                                   \n\
                                    'permission': 'run-scenarios',  \n\
                                    'deny': true                    \n\
                                }                                   \n\
                            ]                                       \n\
                        },                                          \n\
                        {                                           \n\
                            'id': 'late_grant',                     \n\
                            'description': 'a deny for s1, then a grant', \n\
                            'realm_id': '*',                        \n\
                            'service': 'checked',                   \n\
                            'permissions': [                        \n\
                                {                                   \n\
                                    'permission': 'run-scenarios',  \n\
                                    'deny': true,                   \n\
                                    'parameters': {                 \n\
                                        'scenario_id': ['s1']       \n\
                                    }                               \n\
                                },                                  \n\
                                {'permission': 'run-scenarios'}     \n\
                            ]                                       \n\
                        },                                          \n\
                        {                                           \n\
                            'id': 'no_run',                         \n\
                            'description': 'denies run',            \n\
                            'realm_id': '*',                        \n\
                            'service': 'checked',                   \n\
                            'permission': 'run-scenarios',          \n\
                            'deny': true                            \n\
                        },                                          \n\
                        {                                           \n\
                            'id': 'runner',                         \n\
                            'description': 'runs',                  \n\
                            'realm_id': '*',                        \n\
                            'service': 'checked',                   \n\
                            'permission': 'run-scenarios'           \n\
                        },                                          \n\
                        {                                           \n\
                            'id': 'typed_reader',                   \n\
                            'description': 'a scope of another type',\n\
                            'realm_id': '*',                        \n\
                            'service': 'checked',                   \n\
                            'permissions': [                        \n\
                                {                                   \n\
                                    'permission': 'read-scenarios', \n\
                                    'parameters': {'scenario_id': [1]}\n\
                                }                                   \n\
                            ]                                       \n\
                        },                                          \n\
                        {                                           \n\
                            'id': 'typed_denier',                   \n\
                            'description': 'a deny of another type',\n\
                            'realm_id': '*',                        \n\
                            'service': 'checked',                   \n\
                            'permission': 'run-scenarios',          \n\
                            'permissions': [                        \n\
                                {                                   \n\
                                    'permission': 'run-scenarios',  \n\
                                    'deny': true,                   \n\
                                    'parameters': {'scenario_id': 1}\n\
                                }                                   \n\
                            ]                                       \n\
                        },                                          \n\
                        {                                           \n\
                            'id': 'empty_denier',                   \n\
                            'description': 'a deny of an empty list',\n\
                            'realm_id': '*',                        \n\
                            'service': 'checked',                   \n\
                            'permission': 'run-scenarios',          \n\
                            'permissions': [                        \n\
                                {                                   \n\
                                    'permission': 'run-scenarios',  \n\
                                    'deny': true,                   \n\
                                    'parameters': {'scenario_id': []}\n\
                                }                                   \n\
                            ]                                       \n\
                        },                                          \n\
                        {                                           \n\
                            'id': 'null_denier',                    \n\
                            'description': 'a deny of a null',      \n\
                            'realm_id': '*',                        \n\
                            'service': 'checked',                   \n\
                            'permission': 'run-scenarios',          \n\
                            'permissions': [                        \n\
                                {                                   \n\
                                    'permission': 'run-scenarios',  \n\
                                    'deny': true,                   \n\
                                    'parameters': {'scenario_id': null}\n\
                                }                                   \n\
                            ]                                       \n\
                        },                                          \n\
                        {                                           \n\
                            'id': 'pair_denier',                    \n\
                            'description': 'a deny of a value and of an empty list',\n\
                            'realm_id': '*',                        \n\
                            'service': 'checked',                   \n\
                            'permission': 'pair-scenarios',         \n\
                            'permissions': [                        \n\
                                {                                   \n\
                                    'permission': 'pair-scenarios', \n\
                                    'deny': true,                   \n\
                                    'parameters': {'scenario_id': 's1', 'level': []}\n\
                                }                                   \n\
                            ]                                       \n\
                        },                                          \n\
                        {                                           \n\
                            'id': 'pair_denier2',                   \n\
                            'description': 'the same, the empty list first',\n\
                            'realm_id': '*',                        \n\
                            'service': 'checked',                   \n\
                            'permission': 'pair-scenarios',         \n\
                            'permissions': [                        \n\
                                {                                   \n\
                                    'permission': 'pair-scenarios', \n\
                                    'deny': true,                   \n\
                                    'parameters': {'level': [], 'scenario_id': 's1'}\n\
                                }                                   \n\
                            ]                                       \n\
                        },                                          \n\
                        {                                           \n\
                            'id': 'level_denier',                   \n\
                            'description': 'denies the levels 3',   \n\
                            'realm_id': '*',                        \n\
                            'service': 'checked',                   \n\
                            'permission': 'level-scenarios',        \n\
                            'permissions': [                        \n\
                                {                                   \n\
                                    'permission': 'level-scenarios',\n\
                                    'deny': true,                   \n\
                                    'parameters': {'level': [3]}    \n\
                                }                                   \n\
                            ]                                       \n\
                        },                                          \n\
                        {                                           \n\
                            'id': 'weight_denier',                  \n\
                            'description': 'denies the weight 2',   \n\
                            'realm_id': '*',                        \n\
                            'service': 'checked',                   \n\
                            'permission': 'weigh-scenarios',        \n\
                            'permissions': [                        \n\
                                {                                   \n\
                                    'permission': 'weigh-scenarios',\n\
                                    'deny': true,                   \n\
                                    'parameters': {'weight': 2}     \n\
                                }                                   \n\
                            ]                                       \n\
                        },                                          \n\
                        {                                           \n\
                            'id': 'number_denier',                  \n\
                            'description': 'a deny that is a number',\n\
                            'realm_id': '*',                        \n\
                            'service': 'checked',                   \n\
                            'permission': 'run-scenarios',          \n\
                            'permissions': [                        \n\
                                {                                   \n\
                                    'permission': 'run-scenarios',  \n\
                                    'deny': 1                       \n\
                                }                                   \n\
                            ]                                       \n\
                        },                                          \n\
                        {                                           \n\
                            'id': 'text_denier',                    \n\
                            'description': 'a deny that is a text', \n\
                            'realm_id': '*',                        \n\
                            'service': 'checked',                   \n\
                            'permission': 'run-scenarios',          \n\
                            'permissions': [                        \n\
                                {                                   \n\
                                    'permission': 'run-scenarios',  \n\
                                    'deny': 'true'                  \n\
                                }                                   \n\
                            ]                                       \n\
                        },                                          \n\
                        {                                           \n\
                            'id': 'null_deny',                      \n\
                            'description': 'a deny of null is none',\n\
                            'realm_id': '*',                        \n\
                            'service': 'checked',                   \n\
                            'permission': 'run-scenarios',          \n\
                            'permissions': [                        \n\
                                {                                   \n\
                                    'permission': 'run-scenarios',  \n\
                                    'deny': null                    \n\
                                }                                   \n\
                            ]                                       \n\
                        },                                          \n\
                        {                                           \n\
                            'id': 'broken',                         \n\
                            'description': 'a scope not a dict',    \n\
                            'realm_id': '*',                        \n\
                            'service': 'checked',                   \n\
                            'permissions': [                        \n\
                                {                                   \n\
                                    'permission': 'read-scenarios', \n\
                                    'parameters': ['s1']            \n\
                                }                                   \n\
                            ]                                       \n\
                        }                                           \n\
                    ],                                              \n\
                    'users': [                                      \n\
                        {'id': 'viewer', 'roles': ['roles^viewer^users']}, \n\
                        {'id': 'multi',  'roles': ['roles^multi^users']},  \n\
                        {'id': 'reader', 'roles': ['roles^reader^users']}, \n\
                        {'id': 'denier', 'roles': ['roles^denier^users']}, \n\
                        {'id': 'undeclared', 'roles': ['roles^undeclared^users']}, \n\
                        {'id': 'outsider', 'roles': ['roles^outsider^users']}, \n\
                        {'id': 'kw_scoped', 'roles': ['roles^kw_scoped^users']}, \n\
                        {'id': 'kw_denier', 'roles': ['roles^kw_denier^users']}, \n\
                        {'id': 'star_denier', 'roles': ['roles^star_denier^users']}, \n\
                        {'id': 'late_grant', 'roles': ['roles^late_grant^users']}, \n\
                        {'id': 'two_roles', 'roles': ['roles^no_run^users', 'roles^runner^users']}, \n\
                        {'id': 'typed_reader', 'roles': ['roles^typed_reader^users']}, \n\
                        {'id': 'typed_denier', 'roles': ['roles^typed_denier^users']}, \n\
                        {'id': 'empty_denier', 'roles': ['roles^empty_denier^users']}, \n\
                        {'id': 'null_denier', 'roles': ['roles^null_denier^users']}, \n\
                        {'id': 'pair_denier', 'roles': ['roles^pair_denier^users']}, \n\
                        {'id': 'pair_denier2', 'roles': ['roles^pair_denier2^users']}, \n\
                        {'id': 'level_denier', 'roles': ['roles^level_denier^users']}, \n\
                        {'id': 'weight_denier', 'roles': ['roles^weight_denier^users']}, \n\
                        {'id': 'number_denier', 'roles': ['roles^number_denier^users']}, \n\
                        {'id': 'text_denier', 'roles': ['roles^text_denier^users']}, \n\
                        {'id': 'null_deny', 'roles': ['roles^null_deny^users']}, \n\
                        {'id': 'broken', 'roles': ['roles^broken^users']}  \n\
                    ]                                               \n\
                }                                                   \n\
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
        printf("FAIL %-52s got %d expected %d\n", name, got, expected);
        s_result += -1;
    } else {
        printf("ok   %-52s (%d)\n", name, got);
    }
}

/*
 *  A log handler that only counts: a check reads the difference around one
 *  call, so what the rest of the test logs does not count.
 */
PRIVATE int count_errors(void *h, int priority, const char *bf, size_t len)
{
    s_errors++;
    return 0;
}

/*
 *  Counts the warnings of a deny not applied (`deny_wins` false)
 */
PRIVATE int count_shadowed(void *h, int priority, const char *bf, size_t len)
{
    if(priority == LOG_WARNING && memmem(bf, len, SHADOWED_DENY, strlen(SHADOWED_DENY))) {
        s_shadowed++;
    }
    return 0;
}

/*
 *  Has `username` the permission on this scenario? An empty scenario_id
 *  leaves it out of the kw.
 */
PRIVATE void check_may(
    hgobj gobj,
    const char *username,
    const char *permission,
    const char *scenario_id,
    int expected
)
{
    json_t *kw = json_pack("{s:s}", "__username__", username);
    if(!empty_string(scenario_id)) {
        json_object_set_new(kw, "scenario_id", json_string(scenario_id));
    }
    char name[NAME_MAX];
    snprintf(name, sizeof(name), "%s %s %s", username, permission,
        empty_string(scenario_id)? "(none)" : scenario_id);
    check_int(name, gobj_user_has_authz(gobj, permission, kw, gobj)? 1 : 0, expected);
}

PRIVATE void check_value(
    hgobj gobj,
    const char *username,
    const char *permission,
    const char *key,
    json_t *value,  // owned
    int expected
)
{
    char name[NAME_MAX];
    char *said = json_dumps(value, JSON_ENCODE_ANY);
    snprintf(name, sizeof(name), "%s %s %s=%s", username, permission, key, said? said : "");
    if(said) {
        gbmem_free(said);
    }
    json_t *kw = json_pack("{s:s, s:o}", "__username__", username, key, value);
    check_int(name, gobj_user_has_authz(gobj, permission, kw, gobj)? 1 : 0, expected);
}

PRIVATE void run_checks(hgobj gobj)
{
    int errors_before = s_errors;

    /*  1  */
    check_may(gobj, "viewer", "read-scenarios", "s1", 1);
    check_may(gobj, "viewer", "read-scenarios", "s2", 0);
    check_may(gobj, "viewer", "read-scenarios", "", 0);
    check_may(gobj, "viewer", "run-scenarios", "s1", 0);
    check_may(gobj, "viewer", "command-agent", "s1", 0);

    /*  2  */
    check_may(gobj, "multi", "read-scenarios", "s1", 1);
    check_may(gobj, "multi", "read-scenarios", "s2", 1);
    check_may(gobj, "multi", "read-scenarios", "s3", 0);
    check_may(gobj, "multi", "run-scenarios", "s2", 1);
    check_may(gobj, "multi", "run-scenarios", "s1", 0);

    /*  3  */
    check_may(gobj, "reader", "read-scenarios", "s3", 1);
    check_may(gobj, "reader", "read-scenarios", "", 1);
    check_may(gobj, "reader", "run-scenarios", "s3", 0);

    /*  4  */
    check_may(gobj, "denier", "run-scenarios", "s1", 0);
    check_may(gobj, "denier", "run-scenarios", "s2", 1);
    check_may(gobj, "denier", "run-scenarios", "", 0);   // a deny fails closed

    /*  5  */
    json_t *kw = json_pack("{s:s, s:i}", "__username__", "viewer", "scenario_id", 1);
    check_int("viewer read-scenarios (integer 1)",
        gobj_user_has_authz(gobj, "read-scenarios", kw, gobj)? 1 : 0, 0);
    check_may(gobj, "viewer", "read-scenarios", "S1", 0);

    /*  A good scope logs nothing, also when another permission of its role
     *  is asked (up to 7.27.19 the scope of read-scenarios was weighed
     *  against the keys of command-agent: an ERROR at every check)  */
    check_int("a good scope logs no error, whatever is asked", s_errors - errors_before, 0);

    /*  6  */
    int errors0 = s_errors;
    check_may(gobj, "broken", "read-scenarios", "s1", 0);
    check_int("a scope not a dict logs one error", s_errors - errors0, 1);

    /*  7  */
    errors0 = s_errors;
    check_may(gobj, "undeclared", "command-agent", "s1", 0);
    check_int("a scope on an undeclared key logs one error", s_errors - errors0, 1);

    /*  8  */
    check_may(gobj, "outsider", "run-scenarios", "s2", 0);
    kw = json_pack("{s:s, s:s, s:[s]}",
        "__username__", "outsider",
        "scenario_id", "s2",
        "required_services", "elsewhere"
    );
    check_int("outsider run-scenarios s2, required_services in the kw",
        gobj_user_has_authz(gobj, "run-scenarios", kw, gobj)? 1 : 0, 0);

    /*  9  */
    errors0 = s_errors;
    kw = json_pack("{s:s, s:s, s:{s:s}}",
        "__username__", "kw_scoped",
        "command", "stats",
        "kw", "id", "x"
    );
    check_int("kw_scoped __execute_command__, the kw of its scope",
        gobj_user_has_authz(gobj, "__execute_command__", kw, gobj)? 1 : 0, 0);
    check_int("a scope on the json kw logs one error", s_errors - errors0, 1);

    errors0 = s_errors;
    kw = json_pack("{s:s, s:s, s:{s:s}}",
        "__username__", "kw_denier",
        "command", "stats",
        "kw", "id", "y"
    );
    check_int("kw_denier __execute_command__, a kw out of its deny",
        gobj_user_has_authz(gobj, "__execute_command__", kw, gobj)? 1 : 0, 0);
    check_int("a deny on the json kw logs one error", s_errors - errors0, 1);

    /*  A value that can be equal to none  */
    errors0 = s_errors;
    check_may(gobj, "typed_reader", "read-scenarios", "1", 0);
    check_may(gobj, "typed_denier", "run-scenarios", "1", 0);
    check_may(gobj, "empty_denier", "run-scenarios", "s1", 0);
    check_may(gobj, "null_denier", "run-scenarios", "s1", 0);
    check_int("a scope with a value equal to none logs one error", s_errors - errors0, 4);

    /*  Beside a key whose value is out of the scope, before and after it  */
    errors0 = s_errors;
    check_value(gobj, "pair_denier", "pair-scenarios", "scenario_id", json_string("s2"), 0);
    check_value(gobj, "pair_denier2", "pair-scenarios", "scenario_id", json_string("s2"), 0);
    check_int("and one error, in any order of the keys", s_errors - errors0, 2);

    /*  A key that is not a string  */
    errors0 = s_errors;
    check_value(gobj, "level_denier", "level-scenarios", "level", json_integer(3), 0);
    check_value(gobj, "level_denier", "level-scenarios", "level", json_integer(4), 1);
    check_value(gobj, "level_denier", "level-scenarios", "level", json_string("4"), 0);
    check_value(gobj, "weight_denier", "weigh-scenarios", "weight", json_real(2.0), 0);
    check_value(gobj, "weight_denier", "weigh-scenarios", "weight", json_integer(2), 0);
    check_value(gobj, "weight_denier", "weigh-scenarios", "weight", json_real(2.5), 1);
    check_int("a scope on a number logs no error", s_errors - errors0, 0);

    /*  A `deny` that is not a boolean  */
    errors0 = s_errors;
    check_may(gobj, "number_denier", "run-scenarios", "s1", 0);
    check_may(gobj, "text_denier", "run-scenarios", "s1", 0);
    check_int("a deny that is not a boolean logs one error", s_errors - errors0, 2);
    errors0 = s_errors;
    check_may(gobj, "number_denier", "read-scenarios", "s1", 0);
    check_may(gobj, "null_deny", "run-scenarios", "s1", 1);
    check_int("not when another permission is asked, nor a null", s_errors - errors0, 0);

    /*  1 to 9 name no deny that a grant hides  */
    check_int("no deny not applied in 1 to 9", s_shadowed, 0);

    /*  10  */
#ifdef DENY_WINS
    const int order = 0;    // a deny wins wherever it is
#else
    const int order = 1;    // the order decides: the grant is the one that answers
#endif
    errors0 = s_errors;
    check_may(gobj, "star_denier", "run-scenarios", "s1", order);
    check_int("the deny not applied is said in a warning", s_shadowed, order);
    check_may(gobj, "star_denier", "read-scenarios", "s1", 1);
    check_may(gobj, "late_grant", "run-scenarios", "s1", order);
    check_may(gobj, "late_grant", "run-scenarios", "s2", 1);
    check_may(gobj, "two_roles", "run-scenarios", "s1", order);
    check_may(gobj, "two_roles", "read-scenarios", "s1", 0);
    check_int("one warning for all the denies not applied of its minute", s_shadowed, order);
    check_int("a deny and a grant of one permission log no error", s_errors - errors0, 0);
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

/*  The key this driver builds into the kw of its scenario checks  */
PRIVATE sdata_desc_t pm_authz_scenario[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "scenario_id",  0,              0,          "Scenario the permission is asked for"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_authz_level[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_INTEGER,   "level",        0,              0,          "Level the permission is asked for"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_authz_pair[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "scenario_id",  0,              0,          "Scenario the permission is asked for"),
SDATAPM (DTP_INTEGER,   "level",        0,              0,          "Level the permission is asked for"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_authz_weight[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_REAL,      "weight",       0,              0,          "Weight the permission is asked for"),
SDATA_END()
};

PRIVATE sdata_desc_t authz_table[] = {
/*-AUTHZ-- type---------name----------------flag----alias---items---------------description--*/
SDATAAUTHZ (DTP_SCHEMA, "read-scenarios",   0,      0,      pm_authz_scenario,  "Read scenarios"),
SDATAAUTHZ (DTP_SCHEMA, "run-scenarios",    0,      0,      pm_authz_scenario,  "Run scenarios"),
SDATAAUTHZ (DTP_SCHEMA, "level-scenarios",  0,      0,      pm_authz_level,     "Scenarios of a level"),
SDATAAUTHZ (DTP_SCHEMA, "pair-scenarios",   0,      0,      pm_authz_pair,      "Scenarios of a level, by scenario"),
SDATAAUTHZ (DTP_SCHEMA, "weigh-scenarios",  0,      0,      pm_authz_weight,    "Scenarios of a weight"),
SDATAAUTHZ (DTP_SCHEMA, "command-agent",    0,      0,      0,                  "Command an agent"),
SDATA_END()
};

PRIVATE const GMETHODS gmt = {
    .mt_create = mt_create,
    .mt_start  = mt_start,
    .mt_stop   = mt_stop,
    .mt_play   = mt_play,
    .mt_pause  = mt_pause,
};

PRIVATE int register_c_test_scoped(void)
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
        C_TEST_SCOPED,
        event_types,
        states,
        &gmt,
        0,                          // lmt
        attrs_table,
        sizeof(PRIVATE_DATA),
        authz_table,
        0,                          // command_table
        0,                          // trace_level
        0                           // gclass_flag
    );
    return gc ? 0 : -1;
}

PRIVATE int register_yuno_and_more(void)
{
    return register_c_test_scoped();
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
    gobj_log_register_handler("count_shadowed", 0, count_shadowed, 0);
    gobj_log_add_handler("count_shadowed", "count_shadowed", LOG_OPT_UP_WARNING, 0);

    unsigned long memory_check_list[] = {0, 0};
    set_memory_check_list(memory_check_list);

    helper_quote2doublequote(fixed_config);
    helper_quote2doublequote(variable_config);

    /*  The store must exist before C_AUTHZ autostarts (it checks is_directory).  */
    rmrdir(STORE);
    mkrdir(STORE, 02770);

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

    size_t leaked = get_cur_system_memory();
    check_int("no memory leak", (int)leaked, 0);

    printf("\n%s: %s\n", APP, (s_result == 0 && result == 0) ? "PASS" : "FAIL");
    return (s_result != 0 || result != 0)? -1 : 0;
}
