/***********************************************************************
 *          C_TEST_FIND_NEW_YUNOS.C
 *
 *          GClass to test the rows of the agent's find-new-yunos
 *
 *          find-new-yunos lists a create-yuno command for every yuno whose
 *          binary or configuration has a newer version than the release it
 *          runs. The old release stays the PRIMARY row until deactivate-snap
 *          promotes the new one, so after a `find-new-yunos create=1` that
 *          was never promoted (a resumed upgrade) the old row still matches:
 *          up to 7.25.4 the preview listed its instance as "would be
 *          created", and create=1 failed on it with "Yuno already exists".
 *
 *          Verified here, on the agent's own treedb schema and the agent's
 *          own source (find_new_yunos.c):
 *
 *              - a yuno whose new release is already registered comes back
 *                with `registered` TRUE;
 *              - a yuno with a newer binary and nothing registered comes
 *                back with `registered` FALSE, as a create-yuno to run;
 *              - a yuno with nothing newer does not come back at all;
 *              - a yuno_multiple row is judged by its own id: another
 *                instance of the same role and name registered at the new
 *                release does not answer for it;
 *              - a new release links children whose fkey already names the
 *                yuno (the configuration it keeps, a binary that inherited
 *                the ref) without the warning "Parent ref already in child
 *                fkey"; a real duplicate link still warns.
 *              - create=1 runs only the rows not registered, and the
 *                preview keeps every row, the registered ones marked
 *                (find_new_yunos_preview());
 *              - a release name that does not fit in NAME_MAX is refused,
 *                not cut (build_yuno_release_name(), create-yuno's).
 *              - what a restart of the node does with a running yuno:
 *                its launch signature (no runtime, no hook, no column
 *                that is no launch input) and the keep / restart / stop
 *                decision (restart_plan.c), against the signature noted
 *                at its launch: an update-config of the version in use
 *                restarts it; and that launch file is exact (a real of
 *                more than 12 digits, a configuration over 256 KB);
 *              - the binary and the configuration at a version are the
 *                instance of THAT version, and none for a version not
 *                installed (find_binary_version(), find_configuration_
 *                version(): create-yuno's and update-binary's).
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>

#include "find_new_yunos.h"
#include "restart_plan.h"
#include "treedb_schema_yuneta_agent.c"
#include "c_test_find_new_yunos.h"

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
} PRIVATE_DATA;

#define TREEDB_NAME "treedb_yuneta_agent"

/***************************************************************************
 *              Framework Method Create
 ***************************************************************************/
PRIVATE void mt_create(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*
     *  A database of its own, wiped on every run.
     */
    const char *home = getenv("HOME");
    char path_root[PATH_MAX];
    build_path(path_root, sizeof(path_root), home, "tests_yuneta", NULL);
    mkrdir(path_root, 02770);

    char path_database[PATH_MAX];
    build_path(path_database, sizeof(path_database), path_root, "c_agent_find_new_yunos", NULL);
    rmrdir(path_database);

    json_t *jn_tranger = json_pack("{s:s, s:s, s:b, s:i}",
        "path", path_root,
        "database", "c_agent_find_new_yunos",
        "master", 1,
        "on_critical_error", LOG_OPT_TRACE_STACK
    );
    priv->tranger = tranger2_startup(0, jn_tranger, 0);

    helper_quote2doublequote(treedb_schema_yuneta_agent);
    json_t *jn_schema = legalstring2json(treedb_schema_yuneta_agent, TRUE);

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

    /*
     *  Fire a one-shot timer to run tests inside the event loop
     */
    set_timeout(priv->timer, 100);

    return 0;
}

/***************************************************************************
 *  Create a node, logging a failure. Returns the node (yours) or NULL.
 ***************************************************************************/
PRIVATE json_t *seed_node(hgobj gobj, const char *topic_name, json_t *kw)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *node = gobj_create_node(
        priv->gobj_node,
        topic_name,
        kw,
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        gobj
    );
    if(!node) {
        gobj_log_error(gobj, 0,
            "function", "%s", __FUNCTION__,
            "msgset", "%s", MSGSET_INTERNAL,
            "msg", "%s", "TEST FAIL: cannot create the fixture node",
            "topic_name", "%s", topic_name,
            NULL
        );
    }
    return node;
}

/***************************************************************************
 *  The instance of `id` at `version` in `topic_name` (yours), or NULL
 *  (logged). As the agent's find_binary_version() and
 *  find_configuration_version() look it up.
 ***************************************************************************/
PRIVATE json_t *find_instance(
    hgobj gobj,
    const char *topic_name,
    const char *id,
    const char *version
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *iter = gobj_list_instances(
        priv->gobj_node,
        topic_name,
        "",
        json_pack("{s:s}", "id", id),
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        gobj
    );
    json_t *found = NULL;
    int idx; json_t *hs;
    json_array_foreach(iter, idx, hs) {
        if(strcmp(kw_get_str(gobj, hs, "version", "", 0), version)==0) {
            found = json_incref(hs);
            break;
        }
    }
    JSON_DECREF(iter)

    if(!found) {
        gobj_log_error(gobj, 0,
            "function", "%s", __FUNCTION__,
            "msgset", "%s", MSGSET_INTERNAL,
            "msg", "%s", "TEST FAIL: fixture instance not found",
            "topic_name", "%s", topic_name,
            "id", "%s", id,
            "version", "%s", version,
            NULL
        );
    }
    return found;
}

/***************************************************************************
 *  A yuno row as create-yuno writes it: the node, then its realm, binary
 *  and configuration links. Returns 0 or -1 (logged).
 *
 *  A second release of a yuno links the SAME child (the configuration it
 *  keeps) or a new instance of it (the new binary, which inherited the
 *  fkeys of the one before) to its new instance: the child's fkey already
 *  names the yuno's id. Up to 7.25.4 that logged "Parent ref already in
 *  child fkey" on every create-yuno of a new release; the strict FIFO of
 *  expected logs catches it coming back.
 ***************************************************************************/
PRIVATE int seed_yuno(
    hgobj gobj,
    json_t *realm,          // not owned
    const char *id,
    const char *yuno_role,
    const char *role_version,
    const char *yuno_name,
    const char *name_version,
    BOOL multiple
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char yuno_release[NAME_MAX];
    if(build_yuno_release_name(
            gobj, yuno_release, sizeof(yuno_release), role_version, name_version)<0) {
        // Error already logged
        return -1;
    }

    json_t *yuno = seed_node(gobj, "yunos", json_pack(
        "{s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:b}",
        "id", id,
        "realm_id", kw_get_str(gobj, realm, "id", "", KW_REQUIRED),
        "yuno_role", yuno_role,
        "yuno_name", yuno_name,
        "yuno_release", yuno_release,
        "role_version", role_version,
        "name_version", name_version,
        "date", "2026/09/24 00:00:00",
        "yuno_multiple", multiple
    ));
    if(!yuno) {
        // Error already logged
        return -1;
    }

    char config_id[NAME_MAX];
    snprintf(config_id, sizeof(config_id), "%s.%s", yuno_role, yuno_name);
    json_t *binary = find_instance(gobj, "binaries", yuno_role, role_version);
    json_t *configuration = find_instance(gobj, "configurations", config_id, name_version);
    if(!binary || !configuration) {
        // Error already logged
        JSON_DECREF(binary)
        JSON_DECREF(configuration)
        JSON_DECREF(yuno)
        return -1;
    }

    int ret = 0;
    if(gobj_link_nodes(
        priv->gobj_node,
        "yunos",
        "realms",
        json_incref(realm),
        "yunos",
        json_incref(yuno),
        gobj
    )<0) {
        gobj_log_error(gobj, 0,
            "function", "%s", __FUNCTION__,
            "msgset", "%s", MSGSET_INTERNAL,
            "msg", "%s", "TEST FAIL: cannot link the yuno to its realm",
            "id", "%s", id,
            NULL
        );
        ret = -1;
    }
    if(gobj_link_nodes(
        priv->gobj_node,
        "binary",
        "yunos",
        json_incref(yuno),
        "binaries",
        binary, // owned
        gobj
    )<0) {
        gobj_log_error(gobj, 0,
            "function", "%s", __FUNCTION__,
            "msgset", "%s", MSGSET_INTERNAL,
            "msg", "%s", "TEST FAIL: cannot link the yuno to its binary",
            "id", "%s", id,
            NULL
        );
        ret = -1;
    }
    if(gobj_link_nodes(
        priv->gobj_node,
        "configurations",
        "yunos",
        yuno,   // owned
        "configurations",
        configuration,  // owned
        gobj
    )<0) {
        gobj_log_error(gobj, 0,
            "function", "%s", __FUNCTION__,
            "msgset", "%s", MSGSET_INTERNAL,
            "msg", "%s", "TEST FAIL: cannot link the yuno to its configuration",
            "id", "%s", id,
            NULL
        );
        ret = -1;
    }
    return ret;
}

/***************************************************************************
 *  The row of `id` in `rows`, or NULL.
 ***************************************************************************/
PRIVATE json_t *find_row(json_t *rows, const char *id)
{
    char prefix[NAME_MAX];
    snprintf(prefix, sizeof(prefix), "create-yuno id=%s ", id);

    int idx; json_t *row;
    json_array_foreach(rows, idx, row) {
        const char *command = json_string_value(json_object_get(row, "command"));
        if(command && strncmp(command, prefix, strlen(prefix))==0) {
            return row;
        }
    }
    return NULL;
}

/***************************************************************************
 *  Check that `id` came back with `registered`, or did not come back at
 *  all when `expected` is -1. Returns 0 or -1 (logged).
 ***************************************************************************/
PRIVATE int check_row(hgobj gobj, json_t *rows, const char *id, int expected, const char *what)
{
    json_t *row = find_row(rows, id);
    if(expected < 0) {
        if(row) {
            gobj_log_error(gobj, 0,
                "function", "%s", __FUNCTION__,
                "msgset", "%s", MSGSET_INTERNAL,
                "msg", "%s", "TEST FAIL: a yuno with nothing newer came back",
                "id", "%s", id,
                "what", "%s", what,
                NULL
            );
            return -1;
        }
        return 0;
    }
    if(!row) {
        gobj_log_error(gobj, 0,
            "function", "%s", __FUNCTION__,
            "msgset", "%s", MSGSET_INTERNAL,
            "msg", "%s", "TEST FAIL: a yuno with a newer release did not come back",
            "id", "%s", id,
            "what", "%s", what,
            NULL
        );
        return -1;
    }
    BOOL registered = json_is_true(json_object_get(row, "registered"));
    if(registered != (expected?TRUE:FALSE)) {
        gobj_log_error(gobj, 0,
            "function", "%s", __FUNCTION__,
            "msgset", "%s", MSGSET_INTERNAL,
            "msg", "%s", "TEST FAIL: wrong `registered`",
            "id", "%s", id,
            "what", "%s", what,
            "expected", "%d", expected,
            "command", "%s", json_string_value(json_object_get(row, "command")),
            NULL
        );
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  Run all tests — called from the timer callback inside the event loop
 ***************************************************************************/
/***************************************************************************
 *  The versions whose releases compare in order (install-binary warns of
 *  any other), and the order of the releases the agent promotes from:
 *  promote_highest_release_yunos() compares the whole yuno_release,
 *  "<binary version>-<config version>", with version_cmp().
 ***************************************************************************/
PRIVATE int check_version_shapes_and_release_order(hgobj gobj)
{
    int result = 0;

    struct {
        const char *version;
        BOOL comparable;
    } shapes[] = {
        {"7.27.11",             TRUE},      // a yuno of the SDK
        {"1.9.1-7.27.11",       TRUE},      // a project yuno, since 7.27.11
        {"1.9.1.0",             TRUE},      // the form before 7.27.11
        {"1.9.1.8",             FALSE},     // compares newer than 1.9.1-7.27.11
        {"1.9.1.00",            FALSE},
        {"1.0-7.27.11",         FALSE},     // two own numbers
        {"1.0.0.1-7.27.11",     FALSE},     // four own numbers
        {"1.9.1-7.27",          FALSE},
        {"1.9.1-7.27.11-2",     FALSE},     // a release, not a version
        {"1.9",                 FALSE},
        {"1.9.1.",              FALSE},
        {"v1.9.1",              FALSE},
        {"",                    FALSE},
    };
    for(size_t i=0; i<ARRAY_SIZE(shapes); i++) {
        if(yuno_version_has_a_comparable_shape(shapes[i].version) != shapes[i].comparable) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "TEST FAIL: the shape of a version",
                "version",      "%s", shapes[i].version,
                "expected",     "%s", shapes[i].comparable? "comparable" : "not comparable",
                NULL
            );
            result += -1;
        }
    }

    struct {
        const char *older_role; const char *older_name;
        const char *newer_role; const char *newer_name;
    } order[] = {
        {"1.9.1.0",         "12",   "1.9.1-7.27.11",    "12"},  // the old form to the new
        {"1.9.1-7.27.11",   "12",   "1.9.1-7.27.12",    "12"},  // the next SDK
        {"1.9.1-7.27.19",   "1",    "1.9.1-7.27.20",    "1"},
        {"1.9.1-7.27.11",   "12",   "1.9.1-7.28.0",     "1"},
        {"1.9.1-7.27.11",   "12",   "1.9.1-8.0.0",      "1"},
        {"1.9.1-7.27.11",   "12",   "1.9.1-7.27.11",    "13"},  // a new config
        {"1.9.1-7.27.11",   "12",   "1.9.1-7.27.12",    "3"},   // the binary first
        {"1.9.1-8.0.0",     "1",    "1.9.2-7.27.11",    "1"},   // its own version first
        {"1.0.0",           "1",    "1.0.0-7.27.11",    "1"},   // an old app version to the new form
        {"7.27.10",         "1",    "7.27.11",          "1"},   // a yuno of the SDK
    };
    for(size_t i=0; i<ARRAY_SIZE(order); i++) {
        char older[NAME_MAX];
        char newer[NAME_MAX];
        if(build_yuno_release_name(gobj, older, sizeof(older),
                order[i].older_role, order[i].older_name)<0 ||
           build_yuno_release_name(gobj, newer, sizeof(newer),
                order[i].newer_role, order[i].newer_name)<0) {
            // Error already logged
            result += -1;
            continue;
        }
        if(!(version_cmp(newer, older) > 0) || !(version_cmp(older, newer) < 0)) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "TEST FAIL: a release does not compare newer",
                "older",        "%s", older,
                "newer",        "%s", newer,
                NULL
            );
            result += -1;
        }
    }

    /*
     *  The release name in the buffer create-yuno builds it in (NAME_MAX):
     *  one that fits exactly, and one a byte longer, which is refused
     *  (logged) instead of cut. Up to 7.25.4 a cut name was stored as the
     *  pkey2, find-new-yunos never found it, and offered that yuno again at
     *  every call.
     */
    char role_version[NAME_MAX];
    char release[NAME_MAX];
    memset(role_version, '1', sizeof(role_version));
    role_version[NAME_MAX - 3] = 0;     // + "-1" + its NUL: NAME_MAX bytes
    if(build_yuno_release_name(gobj, release, sizeof(release), role_version, "1")<0) {
        // Error already logged
        result += -1;
    }
    role_version[NAME_MAX - 3] = '1';
    role_version[NAME_MAX - 2] = 0;     // one byte more
    if(build_yuno_release_name(gobj, release, sizeof(release), role_version, "1") != -1) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST FAIL: a release name longer than NAME_MAX was not refused",
            NULL
        );
        result += -1;
    }

    return result;
}

/***************************************************************************
 *  What create=1 runs, from the rows (find_new_yunos_preview(), as
 *  cmd_find_new_yunos does): only the rows not registered -- a registered
 *  one would answer "Yuno already exists" -- while the preview keeps every
 *  row, the registered ones marked. Returns 0 or -1 (logged).
 ***************************************************************************/
PRIVATE int check_preview_and_commands(hgobj gobj, json_t *rows)
{
    int result = 0;
    static const char *mark = "already registered, pending promotion (deactivate-snap): ";

    json_t *commands = json_array();
    int registered = -1;
    json_t *preview = find_new_yunos_preview(gobj, rows, commands, &registered);

    const char *command_b = json_string_value(json_object_get(find_row(rows, "yuno_b"), "command"));
    const char *command_m2 = json_string_value(json_object_get(find_row(rows, "yuno_m2"), "command"));

    int to_run_b = 0, to_run_m2 = 0, to_run_other = 0;
    int idx; json_t *jn_command;
    json_array_foreach(commands, idx, jn_command) {
        const char *command = json_string_value(jn_command);
        if(command_b && strcmp(command, command_b)==0) {
            to_run_b++;
        } else if(command_m2 && strcmp(command, command_m2)==0) {
            to_run_m2++;
        } else {
            to_run_other++;
        }
    }

    int marked = 0;
    json_array_foreach(preview, idx, jn_command) {
        const char *line = json_string_value(jn_command);
        if(line && strncmp(line, mark, strlen(mark))==0) {
            marked++;
        }
    }

    if(registered != 2 || to_run_b != 1 || to_run_m2 != 1 || to_run_other != 0 ||
            json_array_size(preview) != 4 || marked != 2) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST FAIL: what create=1 runs",
            "registered",   "%d", registered,
            "commands",     "%j", commands,
            "preview",      "%j", preview,
            NULL
        );
        result += -1;
    }

    JSON_DECREF(commands)
    JSON_DECREF(preview)
    return result;
}

/***************************************************************************
 *  The binary and the configuration at a version (find_binary_version(),
 *  find_configuration_version(), what create-yuno and update-binary look
 *  up): the instance of THAT version, NULL for a version not installed --
 *  up to 7.28.9 it was the last instance listed -- and, with no version,
 *  one of them. Returns 0 or -1 (logged).
 ***************************************************************************/
PRIVATE int check_find_versions(hgobj gobj, hgobj gobj_node)
{
    int result = 0;

    struct {
        const char *role; const char *name; const char *version; const char *expected;
    } cases[] = {
        {"role_b", NULL,     "2.0.0", "2.0.0"},     // not the primary (2.1.0)
        {"role_b", NULL,     "2.1.0", "2.1.0"},
        {"role_b", NULL,     "9.9.9", NULL},        // not installed
        {"role_b", NULL,     "",      "*"},         // any
        {"role_x", NULL,     "",      NULL},        // no such binary
        {"role_b", "name_b", "1",     "1"},
        {"role_b", "name_b", "7",     NULL},        // not there
        {"role_b", "name_b", "",      "*"},
    };
    for(size_t i=0; i<ARRAY_SIZE(cases); i++) {
        json_t *hs = cases[i].name?
            find_configuration_version(gobj, gobj_node, cases[i].role, cases[i].name, cases[i].version) :
            find_binary_version(gobj, gobj_node, cases[i].role, cases[i].version);
        const char *version = hs? kw_get_str(gobj, hs, "version", "", 0) : NULL;
        BOOL ok;
        if(!cases[i].expected) {
            ok = hs == NULL;
        } else if(strcmp(cases[i].expected, "*")==0) {
            ok = hs != NULL;
        } else {
            ok = version && strcmp(version, cases[i].expected)==0;
        }
        if(!ok) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "TEST FAIL: the instance at a version",
                "role",         "%s", cases[i].role,
                "name",         "%s", cases[i].name? cases[i].name : "",
                "version",      "%s", cases[i].version,
                "expected",     "%s", cases[i].expected? cases[i].expected : "(none)",
                "found",        "%s", version? version : "(none)",
                NULL
            );
            result += -1;
        }
        JSON_DECREF(hs)
    }
    return result;
}

/***************************************************************************
 *  A failed check, logged. Returns -1.
 ***************************************************************************/
PRIVATE int fail_check(hgobj gobj, const char *what, const char *got)
{
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INTERNAL,
        "msg",          "%s", "TEST FAIL",
        "what",         "%s", what,
        "got",          "%s", got,
        NULL
    );
    return -1;
}

/***************************************************************************
 *  The version of the primary of `id` in `topic_name`, in `bf`.
 ***************************************************************************/
PRIVATE const char *primary_version(
    hgobj gobj,
    hgobj gobj_node,
    const char *topic_name,
    const char *id,
    char *bf,
    size_t bfsize
)
{
    json_t *primary = gobj_get_node(
        gobj_node,
        topic_name,
        json_pack("{s:s}", "id", id),
        json_pack("{s:b}", "only_id", 1),
        gobj
    );
    snprintf(bf, bfsize, "%s", kw_get_str(gobj, primary, "version", "(none)", 0));
    JSON_DECREF(primary)
    return bf;
}

/***************************************************************************
 *  A write of a version, as the four commands do it, then what they call
 *  after it (save_highest_version_last()). Returns 0 or -1 (logged).
 ***************************************************************************/
PRIVATE int write_version(
    hgobj gobj,
    hgobj gobj_node,
    const char *topic_name,
    const char *id,
    const char *version,
    BOOL create,
    int expected,           // what save_highest_version_last() must answer
    const char *expected_bf // the version it must save again
)
{
    json_t *kw = json_pack("{s:s, s:s, s:s}",
        "id", id, "version", version, "date", create? "2026/12/20 00:00:00" : "2026/12/20 00:00:01"
    );
    if(strcmp(topic_name, "binaries")==0) {
        json_object_set_new(kw, "binary", json_string("/bin/true"));
    } else {
        json_object_set_new(kw, "zcontent", json_string("{}"));
    }
    json_t *node = create?
        gobj_create_node(gobj_node, topic_name, kw, json_pack("{s:b}", "only_id", 1), gobj) :
        gobj_update_node(gobj_node, topic_name, kw, json_pack("{s:b}", "only_id", 1), gobj);
    if(!node) {
        return fail_check(gobj, "cannot write the version", version);
    }
    JSON_DECREF(node)

    char bf[NAME_MAX];
    int ret = save_highest_version_last(gobj, gobj_node, topic_name, id, version, bf, sizeof(bf));
    if(ret != expected || strcmp(bf, expected_bf)!=0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST FAIL: save_highest_version_last()",
            "topic_name",   "%s", topic_name,
            "id",           "%s", id,
            "version",      "%s", version,
            "expected",     "%d", expected,
            "answered",     "%d", ret,
            "expected_bf",  "%s", expected_bf,
            "bf",           "%s", bf,
            NULL
        );
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  A public service row, as register_public_services() writes it.
 ***************************************************************************/
PRIVATE int seed_public_service(
    hgobj gobj,
    const char *service,
    const char *realm_id,
    const char *yuno_name,
    int port
)
{
    char url[64];
    snprintf(url, sizeof(url), "ws://127.0.0.1:%d", port);
    json_t *node = seed_node(gobj, "public_services", json_pack("{s:s, s:s, s:s, s:s, s:s, s:i, s:s, s:s}",
        "service", service,
        "realm_id", realm_id,
        "yuno_role", "role_s",
        "yuno_name", yuno_name,
        "ip", "127.0.0.1",
        "port", port,
        "schema", "ws",
        "url", url
    ));
    if(!node) {
        return -1;  // Error already logged
    }
    JSON_DECREF(node)
    return 0;
}

/***************************************************************************
 *  The port of the public service that find_required_service() gives,
 *  or 0 when it gives none.
 ***************************************************************************/
PRIVATE int required_service_port(
    hgobj gobj,
    hgobj gobj_node,
    const char *service,
    const char *realm_id
)
{
    json_t *hs = find_required_service(gobj, gobj_node, service, realm_id);
    int port = hs? (int)kw_get_int(gobj, hs, "port", 0, 0) : 0;
    JSON_DECREF(hs)
    return port;
}

/***************************************************************************
 *  The public services of two realms on one node (7.34.45+):
 *  find_required_service() takes the one of the client's realm first, then
 *  one of the node; choose_service_port() takes the first port of the
 *  realm's range (the agent's when the realm has none) that no public
 *  service of the node has and that no process listens on, and 0 when the
 *  range has none. Returns 0 or -1 (logged).
 ***************************************************************************/
PRIVATE int check_ports_of_two_realms(hgobj gobj, hgobj gobj_node)
{
    int result = 0;

    json_t *realm_a = seed_node(gobj, "realms", json_pack("{s:s, s:s, s:s, s:s, s:s, s:[[i,i]]}",
        "id", "ra.realm", "realm_owner", "ra", "realm_role", "ra", "realm_name", "realm", "realm_env", "test",
        "range_ports", 12100, 12102
    ));
    json_t *realm_b = seed_node(gobj, "realms", json_pack("{s:s, s:s, s:s, s:s, s:s}",
        "id", "rb.realm", "realm_owner", "rb", "realm_role", "rb", "realm_name", "realm", "realm_env", "test"
    ));
    if(!realm_a || !realm_b) {
        JSON_DECREF(realm_a)
        JSON_DECREF(realm_b)
        return -1;  // Error already logged
    }

    result += seed_public_service(gobj, "svc", "ra.realm", "n", 12100);
    result += seed_public_service(gobj, "svc", "rb.realm", "n", 11100);
    result += seed_public_service(gobj, "only_b", "rb.realm", "n", 11101);

    /*  The client's realm first, then the node  */
    struct {
        const char *service; const char *realm_id; int expected;
    } cases[] = {
        {"svc",     "ra.realm", 12100},
        {"svc",     "rb.realm", 11100},
        {"svc.n",   "ra.realm", 12100},
        {"svc.n",   "rb.realm", 11100},
        {"only_b",  "ra.realm", 11101},     // not in ra: the one of the node
        {"nothing", "ra.realm", 0},
    };
    for(size_t i=0; i<ARRAY_SIZE(cases); i++) {
        int port = required_service_port(gobj, gobj_node, cases[i].service, cases[i].realm_id);
        if(port != cases[i].expected) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "TEST FAIL: the required service of a realm",
                "service",      "%s", cases[i].service,
                "realm_id",     "%s", cases[i].realm_id,
                "expected",     "%d", cases[i].expected,
                "port",         "%d", port,
                NULL
            );
            result += -1;
        }
    }

    /*  A process listens on 12101: the realm's range gives 12102  */
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in sin = {0};
    sin.sin_family = AF_INET;
    sin.sin_port = htons(12101);
    sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    if(fd < 0 || bind(fd, (struct sockaddr *)&sin, sizeof(sin)) < 0 || listen(fd, 1) < 0) {
        result += fail_check(gobj, "cannot listen on 127.0.0.1:12101", strerror(errno));
    }

    json_t *jn_agent_range = json_pack("[[i,i]]", 11100, 11199);
    char why[256];
    unsigned port = choose_service_port(gobj, gobj_node, realm_a, jn_agent_range, why, sizeof(why));
    if(port != 12102) {
        char got[16];
        snprintf(got, sizeof(got), "%u", port);
        result += fail_check(gobj, "realm ra: 12100 is a service, 12101 listens: 12102", got);
    }
    port = choose_service_port(gobj, gobj_node, realm_b, jn_agent_range, why, sizeof(why));
    if(port != 11102) {
        char got[16];
        snprintf(got, sizeof(got), "%u", port);
        result += fail_check(gobj, "realm rb, no range: the agent's, after 11100 and 11101", got);
    }

    /*  The range full: 0, with the reason (the ERROR is in the expected logs)  */
    result += seed_public_service(gobj, "svc2", "ra.realm", "n", 12102);
    port = choose_service_port(gobj, gobj_node, realm_a, jn_agent_range, why, sizeof(why));
    if(port != 0 || !strstr(why, "no free port for a public service in the range [[12100,12102]] of realm 'ra.realm'")) {
        result += fail_check(gobj, "realm ra, its range full: 0 and the reason", why);
    }

    if(fd >= 0) {
        close(fd);
    }
    JSON_DECREF(jn_agent_range)
    JSON_DECREF(realm_a)
    JSON_DECREF(realm_b)
    return result;
}

/***************************************************************************
 *  The highest version stays the newest record of its key
 *  (save_highest_version_last(), called by install-binary, update-binary,
 *  create-config and update-config): after a reload it is the primary,
 *  also when an older version was updated or a lower one installed last.
 *  role_k is the control: the same writes with no call, and the reload
 *  makes the version written last the primary.
 *
 *  It reloads the treedb (stop and start of the C_NODE, as restart_nodes()
 *  does), so it runs last. Returns 0 or -1 (logged).
 ***************************************************************************/
PRIVATE int check_highest_version_saved_last(hgobj gobj, hgobj gobj_node)
{
    int result = 0;
    char bf[NAME_MAX];

    /*  Binaries: the highest, a lower install, an update of an older one  */
    result += write_version(gobj, gobj_node, "binaries", "role_h", "5.0.0", TRUE, 0, "");
    result += write_version(gobj, gobj_node, "binaries", "role_h", "5.1.0", TRUE, 0, "");
    result += write_version(gobj, gobj_node, "binaries", "role_h", "4.9.0", TRUE, 1, "5.1.0");
    result += write_version(gobj, gobj_node, "binaries", "role_h", "5.0.0", FALSE, 1, "5.1.0");
    result += write_version(gobj, gobj_node, "binaries", "role_h", "5.1.0", FALSE, 0, "");

    /*  Configurations: numbers, 10 is higher than 9  */
    result += write_version(gobj, gobj_node, "configurations", "role_h.name_h", "9", TRUE, 0, "");
    result += write_version(gobj, gobj_node, "configurations", "role_h.name_h", "10", TRUE, 0, "");
    result += write_version(gobj, gobj_node, "configurations", "role_h.name_h", "9", FALSE, 1, "10");

    /*
     *  A version that does not compare in order is not compared: written
     *  last, it is still the primary of the reload (the limit, pinned).
     */
    result += write_version(gobj, gobj_node, "binaries", "role_n", "1.0.0", TRUE, 0, "");
    result += write_version(gobj, gobj_node, "binaries", "role_n", "1.0.9.8", TRUE, 0, "");
    result += write_version(gobj, gobj_node, "configurations", "role_n.name_n", "1", TRUE, 0, "");
    result += write_version(gobj, gobj_node, "configurations", "role_n.name_n", "x1", TRUE, 0, "");

    /*  The control: the same writes, no call  */
    json_t *k[3] = {
        gobj_create_node(gobj_node, "binaries",
            json_pack("{s:s, s:s, s:s, s:s}", "id", "role_k", "version", "1.0.0",
                "date", "2026/12/20 00:00:00", "binary", "/bin/true"),
            json_pack("{s:b}", "only_id", 1), gobj),
        gobj_create_node(gobj_node, "binaries",
            json_pack("{s:s, s:s, s:s, s:s}", "id", "role_k", "version", "2.0.0",
                "date", "2026/12/20 00:00:00", "binary", "/bin/true"),
            json_pack("{s:b}", "only_id", 1), gobj),
        gobj_update_node(gobj_node, "binaries",
            json_pack("{s:s, s:s, s:s}", "id", "role_k", "version", "1.0.0",
                "date", "2026/12/20 00:00:01"),
            json_pack("{s:b}", "only_id", 1), gobj)
    };
    for(size_t i=0; i<ARRAY_SIZE(k); i++) {
        if(!k[i]) {
            result += fail_check(gobj, "cannot write the control role_k", "");
        }
        JSON_DECREF(k[i])
    }

    /*  At run time nothing moved: the first one created is the primary  */
    primary_version(gobj, gobj_node, "binaries", "role_h", bf, sizeof(bf));
    if(strcmp(bf, "5.0.0")!=0) {
        result += fail_check(gobj, "role_h at run time must stay 5.0.0", bf);
    }

    /*  The reload  */
    gobj_stop(gobj_node);
    gobj_start(gobj_node);

    primary_version(gobj, gobj_node, "binaries", "role_h", bf, sizeof(bf));
    if(strcmp(bf, "5.1.0")!=0) {
        result += fail_check(gobj, "role_h after the reload must be 5.1.0", bf);
    }
    primary_version(gobj, gobj_node, "configurations", "role_h.name_h", bf, sizeof(bf));
    if(strcmp(bf, "10")!=0) {
        result += fail_check(gobj, "role_h.name_h after the reload must be 10", bf);
    }
    primary_version(gobj, gobj_node, "binaries", "role_k", bf, sizeof(bf));
    if(strcmp(bf, "1.0.0")!=0) {
        result += fail_check(gobj, "the control role_k after the reload must be 1.0.0", bf);
    }
    primary_version(gobj, gobj_node, "binaries", "role_n", bf, sizeof(bf));
    if(strcmp(bf, "1.0.9.8")!=0) {
        result += fail_check(gobj, "role_n after the reload must be 1.0.9.8, written last", bf);
    }
    primary_version(gobj, gobj_node, "configurations", "role_n.name_n", bf, sizeof(bf));
    if(strcmp(bf, "x1")!=0) {
        result += fail_check(gobj, "role_n.name_n after the reload must be x1, written last", bf);
    }

    return result;
}

/***************************************************************************
 *  The yuno_b row as restart_nodes() reads it, and its launch signature
 *  now. NULL (logged) when it is not found.
 ***************************************************************************/
PRIVATE json_t *signature_now(hgobj gobj, hgobj gobj_node)
{
    json_t *yuno = gobj_get_node(
        gobj_node,
        "yunos",
        json_pack("{s:s}", "id", "yuno_b"),
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        gobj
    );
    if(!yuno) {
        fail_check(gobj, "restart plan: yuno_b not found", "");
        return NULL;
    }
    json_t *jn_signature = yuno_launch_signature(gobj, gobj_node, yuno);
    JSON_DECREF(yuno)
    return jn_signature;
}

/***************************************************************************
 *  The configuration of yuno_b becomes `zcontent` (owned), the yuno is
 *  launched (its launch noted), and a restart of the node right after
 *  must keep it: the launch file read back is what the treedb holds.
 *  Returns 0 or -1 (logged).
 ***************************************************************************/
PRIVATE int check_launch_kept(
    hgobj gobj,
    hgobj gobj_node,
    const char *bin_path,
    const char *role_plus_name,
    json_t *zcontent,
    const char *what
)
{
    json_t *config = find_configuration_version(gobj, gobj_node, "role_b", "name_b", "1");
    if(!config) {
        JSON_DECREF(zcontent)
        return fail_check(gobj, what, "configuration not found");
    }
    json_object_set_new(config, "zcontent", zcontent);
    json_decref(gobj_update_node(
        gobj_node,
        "configurations",
        config,     // owned
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        gobj
    ));

    if(note_yuno_launch(gobj, gobj_node, "yuno_b", bin_path, role_plus_name)<0) {
        return fail_check(gobj, what, "launch not noted");
    }
    json_t *sig_launched = yuno_launched_signature(gobj, bin_path, role_plus_name);
    json_t *sig_after = signature_now(gobj, gobj_node);
    const char *decision = restart_decision(sig_launched, sig_after);
    int result = 0;
    if(!sig_launched || strcmp(decision, "keep")!=0) {
        result = fail_check(gobj, what, sig_launched? decision : "launch not read back");
    }
    JSON_DECREF(sig_launched)
    JSON_DECREF(sig_after)
    return result;
}

/***************************************************************************
 *  The launch file is what the yuno was launched with, exactly: up to
 *  7.29.2 it was written at the display precision of json2str() (12
 *  digits), so a real with more (a coordinate, 40.416775123456) did not
 *  compare equal and the yuno was restarted at every restart of the node;
 *  and into a gbuffer of 256 KB, so a larger configuration was cut, could
 *  not be read back, and the yuno was always restarted.
 *  Returns 0 or -1 (logged).
 ***************************************************************************/
PRIVATE int check_launch_file_is_exact(
    hgobj gobj,
    hgobj gobj_node,
    const char *bin_path,
    const char *role_plus_name
)
{
    int result = 0;

    result += check_launch_kept(gobj, gobj_node, bin_path, role_plus_name,
        json_pack("{s:{s:f, s:f}}",
            "yuno",
                "latitude", 40.416775123456,
                "factor", 0.1
        ),
        "restart plan: a real of more than 12 digits in the configuration"
    );

    size_t big = 300*1024;
    char *padding = gbmem_malloc(big + 1);
    if(!padding) {
        return fail_check(gobj, "restart plan: a configuration over 256 KB", "no memory");
    }
    memset(padding, 'x', big);
    padding[big] = 0;
    result += check_launch_kept(gobj, gobj_node, bin_path, role_plus_name,
        json_pack("{s:s}", "padding", padding),
        "restart plan: a configuration over 256 KB"
    );
    gbmem_free(padding);

    return result;
}

/***************************************************************************
 *  The signature a restart compares is the one noted at the LAUNCH
 *  (note_yuno_launch(), from run_yuno(), in the yuno's bin/: here a
 *  directory of the test's database), not the treedb of when the
 *  restart begins: an update-config of the version in use waits for the
 *  next launch, so it is already in the treedb on both sides of the reload
 *  and, compared that way (up to 7.29.1), the yuno was kept on its old
 *  configuration. And the saved columns that are no launch input
 *  (must_play, traced, start_priority, the rows linked to its binary and
 *  configuration) change nothing. Returns 0 or -1 (logged).
 ***************************************************************************/
PRIVATE int check_restart_against_the_launch(hgobj gobj, hgobj gobj_node)
{
    int result = 0;

    const char *home = getenv("HOME");
    char bin_path[PATH_MAX];
    build_path(bin_path, sizeof(bin_path), home, "tests_yuneta", "c_agent_find_new_yunos",
        "launch_bin", NULL);
    mkrdir(bin_path, 02770);
    const char *role_plus_name = "role_b^name_b";

    json_t *sig_none = yuno_launched_signature(gobj, bin_path, role_plus_name);
    if(sig_none) {
        result += fail_check(gobj, "restart plan: a launch noted before any launch", "");
    }
    JSON_DECREF(sig_none)

    if(note_yuno_launch(gobj, gobj_node, "yuno_b", bin_path, role_plus_name)<0) {
        return fail_check(gobj, "restart plan: the launch of yuno_b not noted", "");
    }
    json_t *sig_launched = yuno_launched_signature(gobj, bin_path, role_plus_name);
    if(!sig_launched) {
        return fail_check(gobj, "restart plan: the launch of yuno_b not read back", "");
    }

    /*
     *  The rows linked to the binary are a column of it, left out
     */
    json_t *binary = find_binary_version(gobj, gobj_node, "role_b", "2.0.0");
    if(!json_object_get(binary, "yunos") ||
            json_object_get(json_object_get(sig_launched, "binary"), "yunos") ||
            json_object_get(json_object_get(sig_launched, "configuration"), "yunos")) {
        result += fail_check(gobj, "restart plan: the yunos linked to the binary or configuration", "");
    }
    JSON_DECREF(binary)

    /*
     *  Played, traced, moved in the start order: the same launch
     */
    json_t *yuno = gobj_get_node(
        gobj_node,
        "yunos",
        json_pack("{s:s}", "id", "yuno_b"),
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        gobj
    );
    json_t *jn_yuno = json_object_get(sig_launched, "yuno");
    if(!yuno || !json_object_get(yuno, "must_play") || !json_object_get(yuno, "traced") ||
            json_object_get(jn_yuno, "must_play") || json_object_get(jn_yuno, "traced") ||
            json_object_get(jn_yuno, "start_priority")) {
        result += fail_check(gobj, "restart plan: must_play, traced, start_priority", "");
    }
    if(yuno) {
        json_object_set_new(yuno, "must_play", json_boolean(!json_is_true(json_object_get(yuno, "must_play"))));
        json_object_set_new(yuno, "traced", json_boolean(!json_is_true(json_object_get(yuno, "traced"))));
        json_object_set_new(yuno, "start_priority", json_integer(77));
        json_decref(gobj_update_node(
            gobj_node,
            "yunos",
            yuno,   // owned
            json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
            gobj
        ));
    }
    json_t *sig_now = signature_now(gobj, gobj_node);
    if(!sig_now || strcmp(restart_decision(sig_launched, sig_now), "keep")!=0) {
        result += fail_check(gobj, "restart plan: played, traced, start order", "not keep");
    }
    JSON_DECREF(sig_now)

    /*
     *  update-config of the version in use: what the yuno runs is not what
     *  the treedb holds now
     */
    json_t *config = find_configuration_version(gobj, gobj_node, "role_b", "name_b", "1");
    if(!config) {
        JSON_DECREF(sig_launched)
        return fail_check(gobj, "restart plan: the configuration of yuno_b", "not found");
    }
    json_object_set_new(config, "zcontent", json_string("{\"changed\": 1}"));
    json_decref(gobj_update_node(
        gobj_node,
        "configurations",
        config,     // owned
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        gobj
    ));

    json_t *sig_restart_begins = signature_now(gobj, gobj_node);    // what 7.29.1 compared
    json_t *sig_after = signature_now(gobj, gobj_node);
    if(!sig_restart_begins || !sig_after ||
            strcmp(restart_decision(sig_restart_begins, sig_after), "keep")!=0) {
        result += fail_check(gobj, "restart plan: the treedb against itself", "not keep");
    }
    const char *decision = restart_decision(sig_launched, sig_after);
    if(strcmp(decision, "restart")!=0) {
        result += fail_check(gobj, "restart plan: update-config of the version in use", decision);
    }

    /*
     *  Launched again: noted again, and the next restart keeps it
     */
    note_yuno_launch(gobj, gobj_node, "yuno_b", bin_path, role_plus_name);
    json_t *sig_relaunched = yuno_launched_signature(gobj, bin_path, role_plus_name);
    decision = restart_decision(sig_relaunched, sig_after);
    if(strcmp(decision, "keep")!=0) {
        result += fail_check(gobj, "restart plan: relaunched with the new configuration", decision);
    }

    JSON_DECREF(sig_relaunched)
    JSON_DECREF(sig_launched)
    JSON_DECREF(sig_restart_begins)
    JSON_DECREF(sig_after)

    result += check_launch_file_is_exact(gobj, gobj_node, bin_path, role_plus_name);
    return result;
}

/***************************************************************************
 *  What a restart of the node does with a running yuno (restart_plan.c):
 *  its launch signature is what it is launched with, not what it does at
 *  the moment, and the decision keeps it, restarts it or stops it.
 *  Returns 0 or -1 (logged).
 ***************************************************************************/
PRIVATE int check_restart_plan(hgobj gobj, hgobj gobj_node)
{
    int result = 0;

    json_t *yuno = gobj_get_node(
        gobj_node,
        "yunos",
        json_pack("{s:s}", "id", "yuno_b"),
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        gobj
    );
    if(!yuno) {
        return fail_check(gobj, "restart plan: yuno_b not found", "");
    }
    json_t *sig_before = yuno_launch_signature(gobj, gobj_node, yuno);

    /*
     *  What it is launched with, all of it, and no hook (a hook lists the
     *  children: a new yuno in the realm would change every sibling)
     */
    json_t *jn_yuno = json_object_get(sig_before, "yuno");
    json_t *jn_binary = json_object_get(sig_before, "binary");
    json_t *jn_config = json_object_get(sig_before, "configuration");
    json_t *jn_realm = json_object_get(sig_before, "realm");
    if(!json_is_object(jn_yuno) || !json_object_get(jn_yuno, "role_version") ||
            json_object_get(jn_yuno, "binary") || json_object_get(jn_yuno, "configurations") ||
            json_object_get(jn_yuno, "yuno_pid") || json_object_get(jn_yuno, "__md_treedb__")) {
        result += fail_check(gobj, "restart plan: the yuno part of the signature", "");
    }
    if(!json_is_object(jn_binary) ||
            strcmp(json_string_value(json_object_get(jn_binary, "version"))?:"", "2.0.0")!=0) {
        result += fail_check(gobj, "restart plan: the binary of the signature", "");
    }
    if(!json_is_object(jn_config) || !json_object_get(jn_config, "zcontent")) {
        result += fail_check(gobj, "restart plan: the configuration of the signature", "");
    }
    if(!json_is_object(jn_realm) || json_object_get(jn_realm, "yunos")) {
        result += fail_check(gobj, "restart plan: the realm of the signature (no hook)", "");
    }

    /*
     *  Running changes its runtime, not its signature; the runtime is what
     *  a kept yuno gets back after the reload
     */
    json_object_set_new(yuno, "yuno_running", json_true());
    json_object_set_new(yuno, "yuno_pid", json_integer(4242));
    json_t *jn_runtime = yuno_runtime_fields(gobj, gobj_node, yuno);
    if(json_integer_value(json_object_get(jn_runtime, "yuno_pid")) != 4242 ||
            !json_is_true(json_object_get(jn_runtime, "yuno_running")) ||
            json_object_get(jn_runtime, "role_version") ||
            json_object_get(jn_runtime, "binary")) {
        result += fail_check(gobj, "restart plan: the runtime fields", "");
    }
    JSON_DECREF(jn_runtime)
    json_t *sig_running = yuno_launch_signature(gobj, gobj_node, yuno);
    if(!json_equal(sig_before, sig_running)) {
        result += fail_check(gobj, "restart plan: running changed the signature", "");
    }

    /*
     *  The decisions
     */
    json_t *sig_config = json_deep_copy(sig_before);
    json_object_set_new(json_object_get(sig_config, "configuration"), "zcontent", json_string("{\"x\":1}"));
    json_t *sig_disabled = json_deep_copy(sig_config);
    json_object_set_new(json_object_get(sig_disabled, "yuno"), "yuno_disabled", json_true());
    json_t *sig_disabled_same = json_deep_copy(sig_before);
    json_object_set_new(json_object_get(sig_disabled_same, "yuno"), "yuno_disabled", json_true());

    /*
     *  Signatures noted by the agent of another SDK
     */
    json_t *sig_older = json_deep_copy(sig_before);     // its binaries had no `build`, and its yunos a column less
    json_object_del(json_object_get(sig_older, "binary"), "build");
    json_t *sig_newer = json_deep_copy(sig_before);
    json_object_set_new(json_object_get(sig_newer, "yuno"), "a_new_column", json_object());
    json_object_set_new(json_object_get(sig_newer, "realm"), "another_one", json_string(""));
    json_t *sig_newer_set = json_deep_copy(sig_newer);
    json_object_set_new(json_object_get(sig_newer_set, "yuno"), "a_new_column", json_integer(1));
    json_t *sig_7_38 = json_deep_copy(sig_before);      // the one of 7.38.0 noted the `build`
    json_object_set_new(json_object_get(sig_7_38, "binary"), "build",
        json_pack("{s:s}", "sdk_commit", "0123456789ab"));

    struct {
        const char *what; json_t *before; json_t *after; const char *expected;
    } cases[] = {
        {"noted by an agent with no `build`",       sig_older, sig_before, "keep"},
        {"noted by an agent that noted `build`",    sig_7_38, sig_before, "keep"},
        {"a new column with no value",              sig_older, sig_newer, "keep"},
        {"a new column with a value",               sig_older, sig_newer_set, "restart"},
        {"a column that is not there any more",     sig_newer_set, sig_before, "restart"},
        {"the same launch",                 sig_before, sig_running, "keep"},
        {"another configuration",           sig_before, sig_config, "restart"},
        {"changed and disabled now",        sig_before, sig_disabled, "stop"},
        {"no row any more",                 sig_before, NULL, "stop"},
        {"disabled, nothing else changed",  sig_disabled_same, sig_disabled_same, "stop"},
        {"not launched by this agent",      NULL, sig_running, "restart"},
        {"not launched here, disabled",     NULL, sig_disabled_same, "stop"},
    };
    for(size_t i=0; i<ARRAY_SIZE(cases); i++) {
        const char *decision = restart_decision(cases[i].before, cases[i].after);
        if(strcmp(decision, cases[i].expected)!=0) {
            result += fail_check(gobj, cases[i].what, decision);
        }
    }

    /*
     *  What changed, for the log
     */
    json_t *jn_changes = launch_changes(sig_before, sig_config);
    json_t *jn_expected = json_pack("[s]", "configuration.zcontent");
    if(!json_equal(jn_changes, jn_expected)) {
        result += fail_check(gobj, "restart plan: what changed", "configuration.zcontent");
    }
    JSON_DECREF(jn_changes)
    JSON_DECREF(jn_expected)
    if(json_object_get(jn_binary, "build")) {
        result += fail_check(gobj, "restart plan: the `build` of the binary is in the signature", "");
    }
    json_t *sig_services = json_deep_copy(sig_before);
    json_object_set_new(json_object_get(sig_services, "public_services"), "s1",
        json_pack("{s:i}", "port", 1996));
    jn_changes = launch_changes(sig_services, sig_before);
    jn_expected = json_pack("[s]", "public_services.s1");
    if(!json_equal(jn_changes, jn_expected)) {
        result += fail_check(gobj, "restart plan: a public service that is gone", "");
    }
    JSON_DECREF(jn_changes)
    JSON_DECREF(jn_expected)
    JSON_DECREF(sig_services)

    JSON_DECREF(sig_older)
    JSON_DECREF(sig_newer)
    JSON_DECREF(sig_newer_set)
    JSON_DECREF(sig_7_38)
    JSON_DECREF(sig_before)
    JSON_DECREF(sig_running)
    JSON_DECREF(sig_config)
    JSON_DECREF(sig_disabled)
    JSON_DECREF(sig_disabled_same)
    JSON_DECREF(yuno)

    result += check_restart_against_the_launch(gobj, gobj_node);
    return result;
}

PRIVATE int run_tests(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    int result = 0;

    result += check_version_shapes_and_release_order(gobj);

    /*-----------------------------------------------*
     *  Fixture: one realm, the binaries, the configs
     *-----------------------------------------------*/
    json_t *realm = seed_node(gobj, "realms", json_pack("{s:s, s:s, s:s, s:s, s:s}",
        "id", "test.realm",
        "realm_owner", "test",
        "realm_role", "test",
        "realm_name", "realm",
        "realm_env", "test"
    ));
    if(!realm) {
        return -1;
    }

    /*
     *  role_a 1.1.0 is installed later, after yuno_a runs 1.0.0, so it
     *  inherits the fkey of role_a 1.0.0 as install-binary's does.
     */
    struct {
        const char *id;
        const char *version;
    } binaries[] = {
        {"role_a", "1.0.0"},
        {"role_b", "2.0.0"}, {"role_b", "2.1.0"},
        {"role_c", "3.0.0"},
        {"role_m", "4.0.0"}, {"role_m", "4.1.0"},
    };
    for(size_t i=0; i<ARRAY_SIZE(binaries); i++) {
        json_t *node = seed_node(gobj, "binaries", json_pack("{s:s, s:s, s:s, s:s}",
            "id", binaries[i].id,
            "version", binaries[i].version,
            "date", "2026/09/24 00:00:00",
            "binary", "/bin/true"
        ));
        if(!node) {
            result += -1;
        }
        JSON_DECREF(node)
    }

    const char *configs[] = {"role_a.name_a", "role_b.name_b", "role_c.name_c", "role_m.name_m"};
    for(size_t i=0; i<ARRAY_SIZE(configs); i++) {
        json_t *node = seed_node(gobj, "configurations", json_pack("{s:s, s:s, s:s, s:s}",
            "id", configs[i],
            "version", "1",
            "date", "2026/09/24 00:00:00",
            "zcontent", "{}"
        ));
        if(!node) {
            result += -1;
        }
        JSON_DECREF(node)
    }

    /*-----------------------------------------------*
     *  Fixture: the yunos
     *
     *  yuno_a  1.0.0-1, and its 1.1.0-1 already registered by a
     *          create=1 that nothing promoted: the old row is still
     *          the primary.
     *  yuno_b  2.0.0-1, and nothing registered at 2.1.0-1.
     *  yuno_c  3.0.0-1, the only binary: nothing newer.
     *  yuno_m1, yuno_m2   multiple, same role and name, both at
     *          4.0.0-1; only yuno_m1 registered at 4.1.0-1.
     *-----------------------------------------------*/
    result += seed_yuno(gobj, realm, "yuno_a", "role_a", "1.0.0", "name_a", "1", FALSE);
    json_t *binary_a2 = seed_node(gobj, "binaries", json_pack("{s:s, s:s, s:s, s:s}",
        "id", "role_a",
        "version", "1.1.0",
        "date", "2026/09/24 00:00:00",
        "binary", "/bin/true"
    ));
    if(!binary_a2) {
        result += -1;
    }
    JSON_DECREF(binary_a2)
    result += seed_yuno(gobj, realm, "yuno_a", "role_a", "1.1.0", "name_a", "1", FALSE);
    result += seed_yuno(gobj, realm, "yuno_b", "role_b", "2.0.0", "name_b", "1", FALSE);
    result += seed_yuno(gobj, realm, "yuno_c", "role_c", "3.0.0", "name_c", "1", FALSE);
    result += seed_yuno(gobj, realm, "yuno_m1", "role_m", "4.0.0", "name_m", "1", TRUE);
    result += seed_yuno(gobj, realm, "yuno_m2", "role_m", "4.0.0", "name_m", "1", TRUE);
    result += seed_yuno(gobj, realm, "yuno_m1", "role_m", "4.1.0", "name_m", "1", TRUE);
    JSON_DECREF(realm)

    /*
     *  A REAL duplicate still warns: yuno_c linked again to the binary it
     *  already holds. The one "Parent ref already in child fkey" of the
     *  expected logs.
     */
    json_t *yuno_c = gobj_get_node(
        priv->gobj_node,
        "yunos",
        json_pack("{s:s}", "id", "yuno_c"),
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        gobj
    );
    json_t *binary_c = find_instance(gobj, "binaries", "role_c", "3.0.0");
    if(!yuno_c || !binary_c) {
        gobj_log_error(gobj, 0,
            "function", "%s", __FUNCTION__,
            "msgset", "%s", MSGSET_INTERNAL,
            "msg", "%s", "TEST FAIL: yuno_c or its binary not found",
            NULL
        );
        JSON_DECREF(yuno_c)
        JSON_DECREF(binary_c)
        result += -1;
    } else {
        result += gobj_link_nodes(
            priv->gobj_node,
            "binary",
            "yunos",
            yuno_c,     // owned
            "binaries",
            binary_c,   // owned
            gobj
        );
    }

    /*
     *  The fixture reproduces what it claims: the old release of yuno_a is
     *  still the primary one, or there would be nothing to find.
     */
    json_t *primary = gobj_get_node(
        priv->gobj_node,
        "yunos",
        json_pack("{s:s}", "id", "yuno_a"),
        json_pack("{s:b}", "only_id", 1),
        gobj
    );
    const char *primary_release = kw_get_str(gobj, primary, "yuno_release", "", 0);
    if(strcmp(primary_release, "1.0.0-1")!=0) {
        gobj_log_error(gobj, 0,
            "function", "%s", __FUNCTION__,
            "msgset", "%s", MSGSET_INTERNAL,
            "msg", "%s", "TEST FAIL: the fixture does not keep the old release primary",
            "primary_release", "%s", primary_release,
            NULL
        );
        result += -1;
    }
    JSON_DECREF(primary)

    /*-----------------------------------------------*
     *  The rows
     *-----------------------------------------------*/
    json_t *rows = find_new_yunos(gobj, priv->gobj_node, json_object(), FALSE, gobj);

    result += check_row(gobj, rows, "yuno_a", 1, "new release already registered");
    result += check_row(gobj, rows, "yuno_b", 0, "new release not registered");
    result += check_row(gobj, rows, "yuno_c", -1, "nothing newer");
    result += check_row(gobj, rows, "yuno_m1", 1, "multiple, registered");
    result += check_row(gobj, rows, "yuno_m2", 0, "multiple, only its sibling registered");

    json_t *row_b = find_row(rows, "yuno_b");
    const char *command_b = json_string_value(json_object_get(row_b, "command"));
    const char *expected_b =
        "create-yuno id=yuno_b realm_id=test.realm yuno_role=role_b role_version=2.1.0 "
        "yuno_name=name_b name_version=1 ";
    if(!command_b || strncmp(command_b, expected_b, strlen(expected_b))!=0) {
        gobj_log_error(gobj, 0,
            "function", "%s", __FUNCTION__,
            "msgset", "%s", MSGSET_INTERNAL,
            "msg", "%s", "TEST FAIL: wrong create-yuno command",
            "command", "%s", command_b?command_b:"(none)",
            "expected", "%s", expected_b,
            NULL
        );
        result += -1;
    }

    result += check_preview_and_commands(gobj, rows);
    result += check_find_versions(gobj, priv->gobj_node);
    result += check_restart_plan(gobj, priv->gobj_node);
    JSON_DECREF(rows)

    result += check_ports_of_two_realms(gobj, priv->gobj_node);
    result += check_highest_version_saved_last(gobj, priv->gobj_node);  // last: it reloads

    if(result == 0) {
        gobj_log_info(gobj, 0,
            "msgset", "%s", MSGSET_INFO,
            "msg", "%s", "All find-new-yunos tests PASSED",
            NULL
        );
    }

    return result;
}

/***************************************************************************
 *  The treedb wrote a node. Nothing to do here, but the parent of a
 *  C_NODE has to accept them.
 ***************************************************************************/
PRIVATE int ac_node_written(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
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

GOBJ_DEFINE_GCLASS(C_TEST_FIND_NEW_YUNOS);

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
         *  fixture is written. A CHILD's published event must be declared
         *  by its parent. */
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
PUBLIC int register_c_test_find_new_yunos(void)
{
    return create_gclass(C_TEST_FIND_NEW_YUNOS);
}
