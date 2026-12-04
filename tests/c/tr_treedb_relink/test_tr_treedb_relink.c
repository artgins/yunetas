/****************************************************************************
 *          test_tr_treedb_relink.c
 *
 *  Regression coverage for a link into a single-valued (string) fkey.
 *
 *  A new link REPLACES the old one, and _link_nodes() used to write the new
 *  reference while the old parent kept the child in its hook: a phantom.
 *  A delete of that parent without `force` was refused, and with `force` it
 *  "unlinked" the phantom -- _unlink_nodes() emptied the child's string
 *  without checking which parent it named, and saved it -- so after a
 *  reload the child hung from nobody.
 *
 *      1. a second link moves the child out of the old parent's hook
 *      2. an unlink from a parent the child does not hang from is refused
 *      3. the old parent is deleted without force
 *      4. a forced delete of an old parent leaves the child alone
 *      5. after a reload the child hangs from its last parent
 *
 *  And the cycles a link can close (a hook holds the child NODE):
 *
 *      6. a link that would close a cycle in ONE hook is refused
 *      7. a cycle through two hooks is data, and is accepted
 *      8. on a cycle already stored, `jtree` and `children recursive` end,
 *         and the close frees every node (the end-of-test memory check)
 *
 *  And the depth of a hook, which is data too (a link makes a chain one node
 *  longer):
 *
 *      9. on a chain of 4000 nodes, with a stack of 1 MB, `children
 *         recursive` answers the 3999 below the first one and `jtree` a
 *         tree cut at its level 1000, said once, that json_dumps() can
 *         write. Both walks were recursions with no limit: a SIGSEGV here,
 *         and with a stack of 8 MB at some 12000 nodes.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <limits.h>
#include <sys/resource.h>

#include <gobj.h>
#include <kwid.h>
#include <helpers.h>
#include <timeranger2.h>
#include <tr_treedb.h>
#include <testing.h>

#define APP         "test_tr_treedb_relink"
#define DATABASE    "tr_treedb_relink"
#define TREEDB_NAME "treedb_relink"
#define TOPIC_NAME  "departments"
#define HOOK_NAME   "departments"
#define FKEY_NAME   "department_id"

#define CHAIN_NODES         4000    /* c0 <- c1 <- ... <- c3999 */
#define CHAIN_STACK_BYTES   (1024*1024)
#define JTREE_MAX_LEVELS    1000    /* TREEDB_JTREE_MAX_LEVELS of tr_treedb.c */

/***************************************************************
 *              Data
 ***************************************************************/
static char schema_relink[]= "\
{                                                                   \n\
    'id': 'treedb_relink',                                          \n\
    'schema_version': '1',                                          \n\
    'topics': [                                                     \n\
        {                                                           \n\
            'id': 'departments',                                    \n\
            'pkey': 'id',                                           \n\
            'system_flag': 'sf_string_key',                         \n\
            'topic_version': '1',                                   \n\
            'cols': {                                               \n\
                'id': {                                             \n\
                    'header': 'Id',                                 \n\
                    'fillspace': 20,                                \n\
                    'type': 'string',                               \n\
                    'flag': ['persistent', 'required']              \n\
                },                                                  \n\
                'name': {                                           \n\
                    'header': 'Name',                               \n\
                    'fillspace': 20,                                \n\
                    'type': 'string',                               \n\
                    'flag': ['persistent', 'writable']              \n\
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
                'manager': {                                        \n\
                    'header': 'Manager',                            \n\
                    'fillspace': 20,                                \n\
                    'type': 'array',                                \n\
                    'flag': ['fkey']                                \n\
                },                                                  \n\
                'managers': {                                       \n\
                    'header': 'Managers',                           \n\
                    'fillspace': 20,                                \n\
                    'type': 'object',                               \n\
                    'flag': ['hook'],                               \n\
                    'hook': {                                       \n\
                        'departments': 'manager'                    \n\
                    }                                               \n\
                }                                                   \n\
            }                                                       \n\
        }                                                           \n\
    ]                                                               \n\
}                                                                   \n\
";

/*
 *  What the treedb published: an unlink that did not happen must not.
 */
static int unlinked_events = 0;

PRIVATE int count_link_events(
    void *user_data,
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name,
    const char *operation,
    json_t *node    // owned
)
{
    if(operation == EV_TREEDB_NODE_UNLINKED) {
        unlinked_events++;
    }
    JSON_DECREF(node)
    return 0;
}

/***************************************************************
 *              Helpers
 ***************************************************************/
PRIVATE int open_treedb(json_t *tranger)
{
    helper_quote2doublequote(schema_relink);
    json_t *jn_schema = legalstring2json(schema_relink, TRUE);
    if(!jn_schema) {
        printf("%sERROR%s --> cannot decode the schema\n", On_Red BWhite, Color_Off);
        return -1;
    }
    if(!treedb_open_db(tranger, TREEDB_NAME, jn_schema, 0)) {
        printf("%sERROR%s --> cannot open the treedb\n", On_Red BWhite, Color_Off);
        return -1;
    }
    treedb_set_callback(
        tranger,
        TREEDB_NAME,
        count_link_events,
        NULL,
        TREEDB_CALLBACK_LINK_EVENTS
    );
    return 0;
}

PRIVATE json_t *get_dept(json_t *tranger, const char *id)
{
    return treedb_get_node(tranger, TREEDB_NAME, TOPIC_NAME, id);
}

/*
 *  The rowid of the child's last record: a save appends one.
 */
PRIVATE json_int_t rowid_of(json_t *tranger, const char *id)
{
    return kw_get_int(0, get_dept(tranger, id), "__md_treedb__`g_rowid", 0, 0);
}

PRIVATE int create_dept(json_t *tranger, const char *id)
{
    json_t *node = treedb_create_node( // Return is NOT YOURS
        tranger,
        TREEDB_NAME,
        TOPIC_NAME,
        json_pack("{s:s, s:s}", "id", id, "name", id)
    );
    if(!node) {
        printf("%sERROR%s --> cannot create department '%s'\n", On_Red BWhite, Color_Off, id);
        return -1;
    }
    return 0;
}

PRIVATE int link_dept(json_t *tranger, const char *parent_id, const char *child_id)
{
    json_t *parent = get_dept(tranger, parent_id);
    json_t *child = get_dept(tranger, child_id);
    if(!parent || !child || treedb_link_nodes(tranger, HOOK_NAME, parent, child) < 0) {
        printf("%sERROR%s --> cannot link '%s' under '%s'\n",
            On_Red BWhite, Color_Off, child_id, parent_id);
        return -1;
    }
    return 0;
}

/*
 *  Does the hook of `parent_id` hold `child_id`? (the hook is an object)
 */
PRIVATE BOOL hook_holds(json_t *tranger, const char *parent_id, const char *child_id)
{
    json_t *parent = get_dept(tranger, parent_id);
    json_t *hook = json_object_get(parent, HOOK_NAME);
    return json_object_get(hook, child_id)? TRUE : FALSE;
}

PRIVATE int expect_hangs_from(json_t *tranger, const char *child_id, const char *parent_id)
{
    int result = 0;
    char ref[NAME_MAX];
    snprintf(ref, sizeof(ref), "%s^%s^%s", TOPIC_NAME, parent_id, HOOK_NAME);

    json_t *child = get_dept(tranger, child_id);
    const char *cur = kw_get_str(0, child, FKEY_NAME, "", 0);
    if(strcmp(cur, ref) != 0) {
        printf("%sERROR%s --> '%s' refers to '%s', expected '%s'\n",
            On_Red BWhite, Color_Off, child_id, cur, ref);
        result += -1;
    }
    if(!hook_holds(tranger, parent_id, child_id)) {
        printf("%sERROR%s --> the hook of '%s' does not hold '%s'\n",
            On_Red BWhite, Color_Off, parent_id, child_id);
        result += -1;
    }
    return result;
}

PRIVATE int expect_not_held(json_t *tranger, const char *parent_id, const char *child_id)
{
    if(hook_holds(tranger, parent_id, child_id)) {
        printf("%sERROR%s --> the hook of '%s' still holds '%s' (phantom child)\n",
            On_Red BWhite, Color_Off, parent_id, child_id);
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  A chain c0 <- c1 <- ... of CHAIN_NODES nodes in `departments`, written
 *  as raw records (a link walks the chain above the parent, and 4000 links
 *  are 8 million steps), and the two recursive reads of it with a stack of
 *  CHAIN_STACK_BYTES: the limit is asked when the stack grows, so it holds
 *  for the main thread from here on, and it is put back at the end.
 ***************************************************************************/
PRIVATE int test_deep_chain(json_t *tranger)
{
    int result = 0;

    set_expected_results(
        "the recursive walks end on a chain deeper than the stack",
        json_pack("[{s:s}]",
            "msg", "Tree too deep, cut: the nodes of its last level stay leaves"
        ),
        NULL, NULL, 1
    );

    for(int i=0; i<CHAIN_NODES; i++) {
        char id[NAME_MAX];
        char ref[NAME_MAX];
        snprintf(id, sizeof(id), "c%d", i);
        if(i == 0) {
            ref[0] = 0;
        } else {
            snprintf(ref, sizeof(ref), "%s^c%d^%s", TOPIC_NAME, i-1, HOOK_NAME);
        }
        md2_record_ex_t md = {0};
        json_t *jn_record = json_pack("{s:s, s:s, s:s, s:{}, s:[], s:{}}",
            "id", id,
            "name", id,
            "department_id", ref,
            "departments",
            "manager",
            "managers"
        );
        if(tranger2_append_record(tranger, TOPIC_NAME, 0, 0, &md, jn_record) < 0) {
            printf("%sERROR%s --> cannot write the raw record of '%s'\n", On_Red BWhite, Color_Off, id);
            return -1;
        }
    }
    treedb_close_db(tranger, TREEDB_NAME);
    result += open_treedb(tranger);
    if(!hook_holds(tranger, "c3998", "c3999")) {
        printf("%sERROR%s --> the stored chain was not rebuilt\n", On_Red BWhite, Color_Off);
        return -1;
    }

    struct rlimit stack_before;
    struct rlimit stack_small;
    if(getrlimit(RLIMIT_STACK, &stack_before) < 0) {
        printf("%sERROR%s --> getrlimit(RLIMIT_STACK) failed\n", On_Red BWhite, Color_Off);
        return -1;
    }
    stack_small = stack_before;
    stack_small.rlim_cur = CHAIN_STACK_BYTES;
    if(setrlimit(RLIMIT_STACK, &stack_small) < 0) {
        printf("%sERROR%s --> setrlimit(RLIMIT_STACK) failed\n", On_Red BWhite, Color_Off);
        return -1;
    }

    /*
     *  A flat list: every node below c0, each one after its parent
     */
    json_t *children = treedb_node_children(
        tranger, HOOK_NAME, get_dept(tranger, "c0"), 0, json_pack("{s:b}", "recursive", 1)
    );
    if(json_array_size(children) != CHAIN_NODES - 1) {
        printf("%sERROR%s --> recursive children of a chain: %d, expected %d\n",
            On_Red BWhite, Color_Off, (int)json_array_size(children), CHAIN_NODES - 1);
        result += -1;
    }
    if(strcmp(kw_get_str(0, json_array_get(children, 0), "id", "", 0), "c1") != 0 ||
            strcmp(kw_get_str(0, json_array_get(children, CHAIN_NODES - 2), "id", "", 0), "c3999") != 0) {
        printf("%sERROR%s --> recursive children of a chain: not in the order of the chain\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    JSON_DECREF(children)

    /*
     *  A tree: c0 and JTREE_MAX_LEVELS levels below it, the last one with
     *  an empty hook; a json that can be written
     */
    json_t *jtree = treedb_node_jtree(tranger, HOOK_NAME, "", get_dept(tranger, "c0"), 0, 0);
    int levels = 0;
    json_t *jn_level = jtree;
    while(json_array_size(json_object_get(jn_level, HOOK_NAME)) > 0) {
        jn_level = json_array_get(json_object_get(jn_level, HOOK_NAME), 0);
        levels++;
    }
    if(levels != JTREE_MAX_LEVELS) {
        printf("%sERROR%s --> jtree of a chain: %d levels below its root, expected %d\n",
            On_Red BWhite, Color_Off, levels, JTREE_MAX_LEVELS);
        result += -1;
    }
    char *dump = jtree? json_dumps(jtree, JSON_COMPACT) : NULL;
    if(!dump) {
        printf("%sERROR%s --> jtree of a chain: a json that cannot be written\n",
            On_Red BWhite, Color_Off);
        result += -1;
    } else {
        gbmem_free(dump);
    }
    JSON_DECREF(jtree)

    if(setrlimit(RLIMIT_STACK, &stack_before) < 0) {
        printf("%sERROR%s --> cannot put the stack limit back\n", On_Red BWhite, Color_Off);
        result += -1;
    }

    result += test_json(NULL);

    return result;
}

/***************************************************************************
 *  The scenario
 ***************************************************************************/
PRIVATE int test_relink(json_t *tranger)
{
    int result = 0;

    set_expected_results("a second link moves the child", NULL, NULL, NULL, 1);
    result += create_dept(tranger, "p1");
    result += create_dept(tranger, "p2");
    result += create_dept(tranger, "p3");
    result += create_dept(tranger, "ch");
    result += link_dept(tranger, "p1", "ch");
    result += expect_hangs_from(tranger, "ch", "p1");
    result += link_dept(tranger, "p2", "ch");
    result += expect_hangs_from(tranger, "ch", "p2");
    result += expect_not_held(tranger, "p1", "ch");
    result += test_json(NULL);

    /*
     *  Refused: no event, no record. It used to log and go on, publishing
     *  UNLINKED for a link that did not exist and saving the child again.
     */
    set_expected_results(
        "an unlink from a parent the child does not hang from",
        json_pack("[{s:s}]", "msg", "Cannot unlink, the child does not hang from that parent"),
        NULL, NULL, 1
    );
    json_int_t rowid_before = rowid_of(tranger, "ch");
    unlinked_events = 0;
    if(treedb_unlink_nodes(tranger, HOOK_NAME, get_dept(tranger, "p1"), get_dept(tranger, "ch")) == 0) {
        printf("%sERROR%s --> the unlink from 'p1' was not refused\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    if(unlinked_events != 0) {
        printf("%sERROR%s --> %d UNLINKED event(s) for a link that did not exist\n",
            On_Red BWhite, Color_Off, unlinked_events);
        result += -1;
    }
    if(rowid_of(tranger, "ch") != rowid_before) {
        printf("%sERROR%s --> 'ch' was saved by an unlink that did nothing\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    result += expect_hangs_from(tranger, "ch", "p2");
    result += test_json(NULL);

    set_expected_results("the old parent is deleted without force", NULL, NULL, NULL, 1);
    if(treedb_delete_node(tranger, get_dept(tranger, "p1"), 0) < 0) {
        printf("%sERROR%s --> the old parent 'p1' cannot be deleted without force\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    result += expect_hangs_from(tranger, "ch", "p2");
    result += test_json(NULL);

    /*
     *  Move ch to p3, then force-delete p2: before the fix p2 still held ch,
     *  and the forced unlink cleared ch's reference to p3.
     */
    set_expected_results("a forced delete of an old parent leaves the child alone", NULL, NULL, NULL, 1);
    result += link_dept(tranger, "p3", "ch");
    result += expect_not_held(tranger, "p2", "ch");
    if(treedb_delete_node(tranger, get_dept(tranger, "p2"), json_pack("{s:b}", "force", 1)) < 0) {
        printf("%sERROR%s --> cannot force-delete 'p2'\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    result += expect_hangs_from(tranger, "ch", "p3");
    result += test_json(NULL);

    set_expected_results("after a reload the child hangs from its last parent", NULL, NULL, NULL, 1);
    treedb_close_db(tranger, TREEDB_NAME);
    result += open_treedb(tranger);
    result += expect_hangs_from(tranger, "ch", "p3");
    result += test_json(NULL);

    /*
     *  x <- y <- z through `departments`. Hanging x from z, or from y, would
     *  close a cycle in that hook: refused, and nothing moves.
     */
    set_expected_results(
        "a link that closes a cycle in one hook is refused",
        json_pack("[{s:s}, {s:s}]",
            "msg", "Cannot link, the link would close a cycle in the hook",
            "msg", "Cannot link, the link would close a cycle in the hook"
        ),
        NULL, NULL, 1
    );
    result += create_dept(tranger, "x");
    result += create_dept(tranger, "y");
    result += create_dept(tranger, "z");
    result += link_dept(tranger, "x", "y");
    result += link_dept(tranger, "y", "z");
    if(treedb_link_nodes(tranger, HOOK_NAME, get_dept(tranger, "z"), get_dept(tranger, "x")) >= 0) {
        printf("%sERROR%s --> a 3-node cycle was accepted\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    if(treedb_link_nodes(tranger, HOOK_NAME, get_dept(tranger, "y"), get_dept(tranger, "x")) >= 0) {
        printf("%sERROR%s --> a 2-node cycle was accepted\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    if(strcmp(kw_get_str(0, get_dept(tranger, "x"), FKEY_NAME, "", 0), "") != 0) {
        printf("%sERROR%s --> a refused link moved x\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    result += expect_hangs_from(tranger, "z", "y");
    result += test_json(NULL);

    /*
     *  Through TWO hooks a cycle is data, and accepted: z manages x. The
     *  memory check at the end is what says the close frees it.
     */
    set_expected_results("a cycle through two hooks is accepted", NULL, NULL, NULL, 1);
    if(treedb_link_nodes(tranger, "managers", get_dept(tranger, "z"), get_dept(tranger, "x")) < 0) {
        printf("%sERROR%s --> a cycle through two hooks was refused\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    result += test_json(NULL);

    /*
     *  A store that ALREADY holds a cycle in one hook: x's record says it
     *  hangs from z, written as a raw record, the way an old store has it.
     *  The reload rebuilds the cycle; the recursive walks must end.
     */
    set_expected_results(
        "the recursive walks end on a stored cycle",
        json_pack("[{s:s}, {s:s}]",
            "msg", "Cycle in the hook, node not followed again",
            "msg", "Cycle in the hook, node not followed again"
        ),
        NULL, NULL, 1
    );
    {
        md2_record_ex_t md = {0};
        json_t *jn_record = json_pack("{s:s, s:s, s:s, s:{}, s:[s], s:{}}",
            "id", "x",
            "name", "x",
            "department_id", "departments^z^departments",
            "departments",
            "manager", "departments^z^managers",
            "managers"
        );
        if(tranger2_append_record(tranger, TOPIC_NAME, 0, 0, &md, jn_record) < 0) {
            printf("%sERROR%s --> cannot write the raw record\n", On_Red BWhite, Color_Off);
            result += -1;
        }
    }
    treedb_close_db(tranger, TREEDB_NAME);
    result += open_treedb(tranger);
    if(!hook_holds(tranger, "z", "x")) {
        printf("%sERROR%s --> the stored cycle was not rebuilt\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    json_t *jtree = treedb_node_jtree(tranger, HOOK_NAME, "", get_dept(tranger, "x"), 0, 0);
    if(!jtree) {
        printf("%sERROR%s --> jtree over a cycle answered nothing\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    JSON_DECREF(jtree)
    json_t *children = treedb_node_children(
        tranger, HOOK_NAME, get_dept(tranger, "x"), 0, json_pack("{s:b}", "recursive", 1)
    );
    if(json_array_size(children) != 3) {
        printf("%sERROR%s --> recursive children over a cycle: %d, expected 3 (y, z, x)\n",
            On_Red BWhite, Color_Off, (int)json_array_size(children));
        result += -1;
    }
    JSON_DECREF(children)
    result += test_json(NULL);

    return result;
}

/***************************************************************************
 *  do_test
 ***************************************************************************/
PRIVATE int do_test(void)
{
    int result = 0;
    const char *home = getenv("HOME");
    char path_root[PATH_MAX];
    char path_database[PATH_MAX];

    build_path(path_root, sizeof(path_root), home, "tests_yuneta", NULL);
    mkrdir(path_root, 02770);
    build_path(path_database, sizeof(path_database), path_root, DATABASE, NULL);
    rmrdir(path_database);

    set_expected_results(
        "open tranger",
        json_pack("[{s:s}]", "msg", "Creating __timeranger2__.json"),
        NULL, NULL, 1
    );
    json_t *jn_tranger = json_pack("{s:s, s:s, s:b, s:i}",
        "path", path_root,
        "database", DATABASE,
        "master", 1,
        "on_critical_error", LOG_OPT_TRACE_STACK
    );
    json_t *tranger = tranger2_startup(0, jn_tranger, 0);
    result += test_json(NULL);
    if(!tranger) {
        return -1;
    }

    /*
     *  departments + __snaps__ + __graphs__ + __assets__ + __icons__
     */
    set_expected_results(
        "open treedb",
        json_pack("[{s:s}, {s:s}, {s:s}, {s:s}, {s:s}]",
            "msg", "Creating topic",
            "msg", "Creating topic",
            "msg", "Creating topic",
            "msg", "Creating topic",
            "msg", "Creating topic"
        ),
        NULL, NULL, 1
    );
    if(open_treedb(tranger) < 0) {
        tranger2_shutdown(tranger);
        return -1;
    }
    result += test_json(NULL);

    result += test_relink(tranger);
    result += test_deep_chain(tranger);

    set_expected_results("close and shutdown", NULL, NULL, NULL, 1);
    treedb_close_db(tranger, TREEDB_NAME);
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    return result;
}

/***************************************************************************
 *              Main
 ***************************************************************************/
int main(int argc, char *argv[])
{
    sys_malloc_fn_t malloc_func;
    sys_free_fn_t free_func;
    gbmem_get_json_allocators(&malloc_func, &free_func);
    json_set_alloc_funcs(malloc_func, free_func);

    unsigned long memory_check_list[] = {0, 0};
    set_memory_check_list(memory_check_list);

    init_backtrace_with_backtrace(argv[0]);
    set_show_backtrace_fn(show_backtrace_with_backtrace);

    gobj_start_up(argc, argv, NULL, NULL, NULL, NULL, NULL, NULL);

    gobj_log_add_handler("stdout", "stdout", LOG_OPT_ALL, 0);
    gobj_log_register_handler("testing", 0, capture_log_write, 0);
    gobj_log_add_handler("test_capture", "testing", LOG_OPT_UP_INFO, 0);

    int result = raise_open_files_limit();  // the chain of step 9 opens more than 1024 files
    result += do_test();

    gobj_end();

    if(get_cur_system_memory() != 0) {
        printf("%sERROR --> %s%s\n", On_Red BWhite, "system memory not free", Color_Off);
        print_track_mem();
        result += -1;
    }

    if(result < 0) {
        printf("<-- %sTEST FAILED%s: %s\n", On_Red BWhite, Color_Off, APP);
    } else {
        printf("<-- %sTEST OK%s: %s\n", On_Green BWhite, Color_Off, APP);
    }
    return test_exit_code(result);
}
