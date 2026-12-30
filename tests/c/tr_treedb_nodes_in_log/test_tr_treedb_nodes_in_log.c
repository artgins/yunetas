/****************************************************************************
 *          test_tr_treedb_nodes_in_log.c
 *
 *          The log is not encrypted: an ERROR of a treedb or of a msg2db
 *          does not show the record that caused it when its store encrypts,
 *          only its topic and its id. With no encryption it shows it, which
 *          is what a developer needs.
 *
 *          The same faults go through a plain store and through one with
 *          keys. Each record carries a mark in a column, and a log handler
 *          with every level says whether the mark came to the log.
 *
 *          Then the store opens a treedb with an 'e2e' column. The log does
 *          not show a record of its topic, in a plain store either: one that
 *          is refused can have the column in clear. Nor does it show, from
 *          then on, a node that does not say its topic.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <signal.h>
#include <limits.h>

#include <gobj.h>
#include <timeranger2.h>
#include <tr_treedb.h>
#include <tr_msg2db.h>
#include <yev_loop.h>
#include <testing.h>
#include <helpers.h>
#include <kwid.h>

#define APP "test_tr_treedb_nodes_in_log"

/***************************************************************
 *              Constants
 ***************************************************************/
#define DATABASE    "tr_treedb_nodes_in_log"
#define TREEDB      "treedb_notes"
#define TREEDB_E2E  "treedb_secrets"
#define MSG2DB      "msg2db_alarms"
#define KEY_1       "00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff"
#define MARK        "the-text-of-the-record"

/***************************************************************
 *              Prototypes
 ***************************************************************/
PRIVATE void yuno_catch_signals(void);

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE yev_loop_h yev_loop;
PRIVATE char path_root[PATH_MAX];
PRIVATE char path_database[PATH_MAX];

PRIVATE char treedb_schema[]= "\
{                                                                   \n\
    'id': 'treedb_notes',                                           \n\
    'schema_version': '1',                                          \n\
    'topics': [                                                     \n\
        {                                                           \n\
            'id': 'groups',                                         \n\
            'pkey': 'id',                                           \n\
            'system_flag': 'sf_string_key',                         \n\
            'topic_version': '1',                                   \n\
            'cols': {                                               \n\
                'id': {                                             \n\
                    'header': 'Id',                                 \n\
                    'type': 'string',                               \n\
                    'flag': ['persistent','required']               \n\
                },                                                  \n\
                'title': {                                          \n\
                    'header': 'Title',                              \n\
                    'type': 'string',                               \n\
                    'flag': ['persistent','writable']               \n\
                },                                                  \n\
                'groups': {                                         \n\
                    'header': 'Groups',                             \n\
                    'type': 'object',                               \n\
                    'flag': ['hook'],                               \n\
                    'hook': {'groups': 'group_id'}                  \n\
                },                                                  \n\
                'group_id': {                                       \n\
                    'header': 'Group',                              \n\
                    'type': 'string',                               \n\
                    'flag': ['fkey']                                \n\
                }                                                   \n\
            }                                                       \n\
        }                                                           \n\
    ]                                                               \n\
}                                                                   \n\
";

PRIVATE char e2e_schema[]= "\
{                                                                   \n\
    'id': 'treedb_secrets',                                         \n\
    'schema_version': '1',                                          \n\
    'topics': [                                                     \n\
        {                                                           \n\
            'id': 'secrets',                                        \n\
            'pkey': 'id',                                           \n\
            'system_flag': 'sf_string_key',                         \n\
            'topic_version': '1',                                   \n\
            'cols': {                                               \n\
                'id': {                                             \n\
                    'header': 'Id',                                 \n\
                    'type': 'string',                               \n\
                    'flag': ['persistent','required']               \n\
                },                                                  \n\
                'secret': {                                         \n\
                    'header': 'Secret',                             \n\
                    'type': 'string',                               \n\
                    'flag': ['persistent','writable','e2e']         \n\
                }                                                   \n\
            }                                                       \n\
        }                                                           \n\
    ]                                                               \n\
}                                                                   \n\
";

PRIVATE char msg2db_schema[]= "\
{                                                                   \n\
    'id': 'msg2db_alarms',                                          \n\
    'schema_version': '1',                                          \n\
    'topics': [                                                     \n\
        {                                                           \n\
            'topic_name': 'alarms',                                 \n\
            'pkey': 'id',                                           \n\
            'pkey2': 'alarm',                                       \n\
            'tkey': 'tm',                                           \n\
            'system_flag': 'sf_string_key',                         \n\
            'topic_version': '1',                                   \n\
            'cols': {                                               \n\
                'id': {                                             \n\
                    'header': 'Id',                                 \n\
                    'type': 'string',                               \n\
                    'flag': ['persistent','required']               \n\
                },                                                  \n\
                'tm': {                                             \n\
                    'header': 'Time',                               \n\
                    'type': 'integer',                              \n\
                    'flag': ['persistent','required','time']        \n\
                },                                                  \n\
                'alarm': {                                          \n\
                    'header': 'Alarm',                              \n\
                    'type': 'string',                               \n\
                    'flag': ['persistent','required']               \n\
                },                                                  \n\
                'description': {                                    \n\
                    'header': 'Description',                        \n\
                    'type': 'string',                               \n\
                    'flag': ['persistent']                          \n\
                }                                                   \n\
            }                                                       \n\
        }                                                           \n\
    ]                                                               \n\
}                                                                   \n\
";

/*
 *  The logs that show the mark, and the ones that say the record is hidden
 */
PRIVATE int shown_marks;
PRIVATE int hidden_records;
PRIVATE int all_logs;
PRIVATE int look_at_the_log(void *v, int priority, const char *bf, size_t len)
{
    all_logs++;
    if(strstr(bf, MARK)) {
        shown_marks++;
    }
    if(strstr(bf, "the record is not shown")) {
        hidden_records++;
    }
    return 0;
}

PRIVATE json_t *open_store(BOOL with_keys)
{
    json_t *tranger = tranger2_startup(0, json_pack("{s:s, s:s, s:b, s:i}",
        "path", path_root,
        "database", DATABASE,
        "master", 1,
        "on_critical_error", LOG_OPT_TRACE_STACK
    ), yev_loop);
    if(!tranger) {
        return NULL;
    }
    if(with_keys && tranger2_set_keys(tranger,
            json_pack("{s:i, s:{s:s}}", "current", 1, "keys", "1", KEY_1)) < 0) {
        printf("%sERROR%s --> the store did not take its keys\n", On_Red BWhite, Color_Off);
    }
    if(!treedb_open_db(tranger, TREEDB, legalstring2json(treedb_schema, TRUE), 0) ||
            !msg2db_open_db(tranger, MSG2DB, legalstring2json(msg2db_schema, TRUE), 0)) {
        printf("%sERROR%s --> the store did not open\n", On_Red BWhite, Color_Off);
        tranger2_stop(tranger);
        yev_loop_run_once(yev_loop);
        tranger2_shutdown(tranger);
        return NULL;
    }
    return tranger;
}

/*
 *  Close as a yuno does: the store stopped, and one turn of the loop for
 *  what it cancelled
 */
PRIVATE void close_store(json_t *tranger)
{
    msg2db_close_db(tranger, MSG2DB);
    treedb_close_db(tranger, TREEDB);
    tranger2_stop(tranger);
    yev_loop_run_once(yev_loop);
    tranger2_shutdown(tranger);
}

/***************************************************************************
 *  The faults. Each one gives a record with the mark to a call that
 *  refuses it, or that complains of it.
 ***************************************************************************/
PRIVATE void node_without_id(json_t *tranger)
{
    treedb_create_node(tranger, TREEDB, "groups", json_pack("{s:s}", "title", MARK));
}

PRIVATE void not_a_pure_node(json_t *tranger)
{
    json_t *copy = json_deep_copy(treedb_get_node(tranger, TREEDB, "groups", "g1"));
    json_object_set_new(json_object_get(copy, "__md_treedb__"), "pure_node", json_false());
    treedb_save_node(tranger, copy);
    JSON_DECREF(copy)
}

PRIVATE void node_without_metadata(json_t *tranger)
{
    json_t *copy = json_deep_copy(treedb_get_node(tranger, TREEDB, "groups", "g1"));
    json_object_del(copy, "__md_treedb__");
    treedb_save_node(tranger, copy);
    JSON_DECREF(copy)
}

PRIVATE void close_of_an_unknown_msg2db(json_t *tranger)
{
    msg2db_close_db(tranger, "msg2db_unknown");
}

PRIVATE void e2e_node_without_id(json_t *tranger)
{
    treedb_create_node(tranger, TREEDB_E2E, "secrets", json_pack("{s:s}", "secret", MARK));
}

PRIVATE void autolink_without_its_fkey(json_t *tranger)
{
    json_t *node = treedb_get_node(tranger, TREEDB, "groups", "g1");
    treedb_autolink(tranger, node, json_pack("{s:s, s:s}", "id", "g1", "title", MARK), FALSE);
}

PRIVATE void link_with_itself(json_t *tranger)
{
    json_t *node = treedb_get_node(tranger, TREEDB, "groups", "g1");
    treedb_link_nodes(tranger, "groups", node, node);
}

PRIVATE void message_without_id(json_t *tranger)
{
    msg2db_append_message(tranger, MSG2DB, "alarms",
        json_pack("{s:I, s:s, s:s}",
            "tm", (json_int_t)1700000000, "alarm", "a", "description", MARK), "");
}

PRIVATE void message_without_pkey2(json_t *tranger)
{
    msg2db_append_message(tranger, MSG2DB, "alarms",
        json_pack("{s:s, s:I, s:s, s:s}",
            "id", "d1", "tm", (json_int_t)1700000000, "alarm", "", "description", MARK), "");
}

/*
 *  What the log does with the record
 */
typedef enum {
    NOT_TRACED = 0,     // the fault says no record
    SHOWN_IF_PLAIN,     // shown in the plain store, hidden in the encrypted one
    ALWAYS_HIDDEN,      // hidden in both
} in_log_t;

typedef struct {
    const char *what;
    void (*fault)(json_t *tranger);
    in_log_t in_log;
} fault_t;

PRIVATE const fault_t faults[] = {
    {"a node without id",               node_without_id,            SHOWN_IF_PLAIN},
    {"not a pure node",                 not_a_pure_node,            SHOWN_IF_PLAIN},
    {"a node without metadata",         node_without_metadata,      SHOWN_IF_PLAIN},
    {"an autolink without its fkey",    autolink_without_its_fkey,  NOT_TRACED},
    {"a node linked with itself",       link_with_itself,           NOT_TRACED},
    {"a message without id",            message_without_id,         SHOWN_IF_PLAIN},
    {"a message without pkey2",         message_without_pkey2,      SHOWN_IF_PLAIN},
    {"the close of an unknown msg2db",  close_of_an_unknown_msg2db, NOT_TRACED},
};

/*
 *  With a treedb open that has an 'e2e' column
 */
PRIVATE const fault_t faults_with_e2e[] = {
    {"a node of an e2e topic, without id",      e2e_node_without_id,    ALWAYS_HIDDEN},
    {"a node without metadata, e2e in store",   node_without_metadata,  ALWAYS_HIDDEN},
    {"a node without id, e2e in store",         node_without_id,        SHOWN_IF_PLAIN},
};

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int check_the_log(const char *store, const char *what, BOOL encrypted, in_log_t in_log)
{
    int result = 0;
    BOOL shown = (in_log == SHOWN_IF_PLAIN && !encrypted)? TRUE : FALSE;
    BOOL hidden = (in_log == ALWAYS_HIDDEN || (in_log == SHOWN_IF_PLAIN && encrypted))? TRUE : FALSE;
    if(all_logs == 0) {
        printf("%sERROR%s --> %s, %s: nothing was said\n", On_Red BWhite, Color_Off, store, what);
        result += -1;
    }
    if((shown_marks > 0) != shown) {
        printf("%sERROR%s --> %s, %s: the record is %s the log\n",
            On_Red BWhite, Color_Off, store, what, shown_marks > 0? "in" : "not in");
        result += -1;
    }
    if(hidden_records != (hidden? 1 : 0)) {
        printf("%sERROR%s --> %s, %s: hidden records said %d\n",
            On_Red BWhite, Color_Off, store, what, hidden_records);
        result += -1;
    }
    return result;
}

PRIVATE void start_looking(void)
{
    shown_marks = hidden_records = all_logs = 0;
    gobj_log_add_handler("mark", "mark", LOG_OPT_ALL, 0);
}

PRIVATE int make_faults(
    json_t *tranger,
    const char *store,
    BOOL encrypted,
    const fault_t *list,
    size_t n
)
{
    int result = 0;
    for(size_t i = 0; i < n; i++) {
        start_looking();
        list[i].fault(tranger);
        gobj_log_del_handler("mark");
        result += check_the_log(store, list[i].what, encrypted, list[i].in_log);
    }
    return result;
}

PRIVATE int test_store(BOOL encrypted)
{
    int result = 0;
    const char *store = encrypted? "encrypted store" : "plain store";

    set_expected_results(store, NULL, NULL, NULL, 0);
    rmrdir(path_database);
    json_t *tranger = open_store(encrypted);
    if(!tranger) {
        discard_expected_results();
        return -1;
    }
    if(!treedb_create_node(tranger, TREEDB, "groups",
            json_pack("{s:s, s:s, s:s}", "id", "g1", "title", MARK, "group_id", ""))) {
        printf("%sERROR%s --> %s: the node was not made\n", On_Red BWhite, Color_Off, store);
        result += -1;
    }

    result += make_faults(tranger, store, encrypted, faults, ARRAY_SIZE(faults));
    if(!treedb_open_db(tranger, TREEDB_E2E, legalstring2json(e2e_schema, TRUE), 0)) {
        printf("%sERROR%s --> %s: the treedb of the e2e column did not open\n",
            On_Red BWhite, Color_Off, store);
        result += -1;
    } else {
        result += make_faults(tranger, store, encrypted, faults_with_e2e, ARRAY_SIZE(faults_with_e2e));
        treedb_close_db(tranger, TREEDB_E2E);
    }

    /*
     *  A record of the disk that the load of a msg2db does not take: an
     *  empty pkey2, written under it
     */
    md2_record_ex_t md = {0};
    if(tranger2_append_record(tranger, "alarms", 0, 0, &md,
            json_pack("{s:s, s:I, s:s, s:s}",
                "id", "d2", "tm", (json_int_t)1700000000, "alarm", "", "description", MARK)) < 0) {
        result += -1;
    }
    close_store(tranger);
    start_looking();
    tranger = open_store(encrypted);
    gobj_log_del_handler("mark");
    result += check_the_log(store, "a message of the disk without pkey2", encrypted, SHOWN_IF_PLAIN);
    if(tranger) {
        close_store(tranger);
    }
    discard_expected_results();
    rmrdir(path_database);

    return result;
}

/***************************************************************************
 *              Test
 ***************************************************************************/
PRIVATE int do_test(void)
{
    int result = 0;
    build_path(path_root, sizeof(path_root), getenv("HOME"), "tests_yuneta", NULL);
    mkrdir(path_root, 02770);
    build_path(path_database, sizeof(path_database), path_root, DATABASE, NULL);
    helper_quote2doublequote(treedb_schema);
    helper_quote2doublequote(msg2db_schema);
    helper_quote2doublequote(e2e_schema);
    gobj_log_register_handler("mark", 0, look_at_the_log, 0);

    result += test_store(FALSE);
    result += test_store(TRUE);

    return result;
}

/***************************************************************************
 *              Main
 ***************************************************************************/
int main(int argc, char *argv[])
{
    sys_malloc_fn_t malloc_func;
    sys_free_fn_t free_func;

    gbmem_get_json_allocators(
        &malloc_func,
        &free_func
    );

    json_set_alloc_funcs(
        malloc_func,
        free_func
    );

    unsigned long memory_check_list[] = {0, 0};
    set_memory_check_list(memory_check_list);

    init_backtrace_with_backtrace(argv[0]);
    set_show_backtrace_fn(show_backtrace_with_backtrace);

    gobj_start_up(
        argc,
        argv,
        NULL, NULL, NULL, NULL, NULL, NULL
    );

    yuno_catch_signals();

    /*--------------------------------*
     *      Log handlers
     *--------------------------------*/
    gobj_log_add_handler("stdout", "stdout", LOG_OPT_ALL, 0);

    gobj_log_register_handler(
        "testing",
        0,
        capture_log_write,
        0
    );
    gobj_log_add_handler("test_capture", "testing", LOG_OPT_UP_INFO, 0);

    /*--------------------------------*
     *      Event loop
     *--------------------------------*/
    yev_loop_create(
        0,
        2024,
        10,
        NULL,
        &yev_loop
    );

    /*--------------------------------*
     *      Test
     *--------------------------------*/
    int result = do_test();

    yev_loop_stop(yev_loop);
    yev_loop_destroy(yev_loop);

    gobj_end();

    if(get_cur_system_memory() != 0) {
        printf("%sERROR --> %s%s\n", On_Red BWhite, "system memory not free", Color_Off);
        print_track_mem();
        result += -1;
    }

    if(result < 0) {
        printf("<-- %sTEST FAILED%s: %s\n", On_Red BWhite, Color_Off, APP);
    }
    return test_exit_code(result);
}

/***************************************************************************
 *              Signal handlers
 ***************************************************************************/
PRIVATE void quit_sighandler(int sig)
{
    static int xtimes_once = 0;
    xtimes_once++;
    yev_loop_reset_running(yev_loop);
    if(xtimes_once > 1) {
        exit(-1);
    }
}

PUBLIC void yuno_catch_signals(void)
{
    struct sigaction sigIntHandler;

    signal(SIGPIPE, SIG_IGN);
    signal(SIGTERM, SIG_IGN);

    memset(&sigIntHandler, 0, sizeof(sigIntHandler));
    sigIntHandler.sa_handler = quit_sighandler;
    sigemptyset(&sigIntHandler.sa_mask);
    sigIntHandler.sa_flags = SA_NODEFER|SA_RESTART;
    sigaction(SIGALRM, &sigIntHandler, NULL);
    sigaction(SIGQUIT, &sigIntHandler, NULL);
    sigaction(SIGINT, &sigIntHandler, NULL);
}
