/****************************************************************************
 *          test_tr_treedb_e2e.c
 *
 *          The column flag 'e2e': a value that only its end user reads.
 *          The client encrypts it and the treedb keeps the text it is given,
 *          "e2e:1:<key id>:<nonce>:<ciphertext>". The server has no key: it
 *          checks the shape of the value and what the column can be.
 *
 *            1. a schema with an 'e2e' column that is a plain string opens.
 *               A node is created with an encrypted value, and with none;
 *               the value is kept as it is, also after the treedb is closed
 *               and opened again, and an update with another encrypted
 *               value is taken.
 *            2. a plain value in an 'e2e' column is refused, at the create
 *               and at the update, and nothing of it is stored. So are a
 *               value with another shape and a value that is not a string.
 *            3. an 'e2e' column cannot be an fkey, an enum, a time, an
 *               integer, nor have a default: the topic of each of those
 *               schemas is refused and not made, and the cause is said.
 *            4. an 'e2e' column cannot be a pkey2 of its topic: the engine
 *               reads a secondary key, and the client writes another text
 *               at each update. The topic is refused and not made.
 *            5. the flag put on a column that has plain values: they stay
 *               in clear until the client writes them encrypted, and each
 *               open says with one WARNING how many nodes have one.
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
#include <yev_loop.h>
#include <testing.h>
#include <helpers.h>
#include <kwid.h>

#define APP "test_tr_treedb_e2e"

/***************************************************************
 *              Constants
 ***************************************************************/
#define DATABASE        "tr_treedb_e2e"
#define TREEDB          "treedb_e2e"
#define E2E_1   "e2e:1:a1b2c3d4:AAAAAAAAAAAAAAAA:QUJDREVGR0hJSktMTU5PUFFSU1RVVldYWVo="
#define E2E_2   "e2e:1:a1b2c3d4:BBBBBBBBBBBBBBBB:MTIzNDU2Nzg5MDEyMzQ1Njc4OTAxMjM0NTY3OA=="
#define MSG_NOT_E2E "Value of an 'e2e' column is not encrypted by the client (e2e:1:<key id>:<nonce>:<ciphertext>): refused"
#define MSG_BAD_COL "An 'e2e' column is a plain string that the engine never reads"
#define MSG_PLAIN_VALUES "An 'e2e' column has values in clear, written before it got the flag: they stay in clear until the client writes them encrypted"
#define MSG_BAD_PKEY2 "Topic refused: its tkey or a pkey2 is an 'e2e' column"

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
PRIVATE int bad_col_logs = 0;
PRIVATE int bad_pkey2_logs = 0;

/*
 *  The logs that say why an 'e2e' column is refused, counted
 */
PRIVATE int count_bad_cols(void *v, int priority, const char *bf, size_t len)
{
    if(strstr(bf, MSG_BAD_COL)) {
        bad_col_logs++;
    }
    if(strstr(bf, MSG_BAD_PKEY2)) {
        bad_pkey2_logs++;
    }
    return 0;
}

/*
 *  The schema of a treedb with one topic, `notes`, whose column `secret`
 *  has the description `secret_col` (a json text with single quotes), and
 *  whose pkey2s is `pkey2s` ("": none)
 */
PRIVATE json_t *schema_with_pkey2s(const char *secret_col, const char *pkey2s)
{
    char schema[4096];
    snprintf(schema, sizeof(schema), "\
{                                                                   \n\
    'id': 'treedb_e2e',                                             \n\
    'schema_version': '1',                                          \n\
    'topics': [                                                     \n\
        {                                                           \n\
            'id': 'notes',                                          \n\
            'pkey': 'id',                                           \n\
            'pkey2s': '%s',                                         \n\
            'system_flag': 'sf_string_key',                         \n\
            'topic_version': '1',                                   \n\
            'cols': {                                               \n\
                'id': {                                             \n\
                    'header': 'Id',                                 \n\
                    'fillspace': 10,                                \n\
                    'type': 'string',                               \n\
                    'flag': ['persistent','required']               \n\
                },                                                  \n\
                'title': {                                          \n\
                    'header': 'Title',                              \n\
                    'fillspace': 20,                                \n\
                    'type': 'string',                               \n\
                    'flag': ['persistent','writable']               \n\
                },                                                  \n\
                'secret': %s                                        \n\
            }                                                       \n\
        }                                                           \n\
    ]                                                               \n\
}                                                                   \n\
", pkey2s, secret_col);
    helper_quote2doublequote(schema);
    return legalstring2json(schema, TRUE);
}

PRIVATE json_t *schema_with(const char *secret_col)
{
    return schema_with_pkey2s(secret_col, "");
}

#define GOOD_COL "{'header': 'Private notes', 'fillspace': 30, 'type': 'string', 'flag': ['persistent','writable','e2e']}"

PRIVATE json_t *startup(void)
{
    return tranger2_startup(0, json_pack("{s:s, s:s, s:b, s:i}",
        "path", path_root,
        "database", DATABASE,
        "master", 1,
        "on_critical_error", LOG_OPT_TRACE_STACK
    ), yev_loop);
}

PRIVATE int expect_str(const char *what, const char *found, const char *expected)
{
    if(!found || strcmp(found, expected) != 0) {
        printf("%sERROR%s --> %s: [%s], expected [%s]\n",
            On_Red BWhite, Color_Off, what, found? found: "(null)", expected);
        return -1;
    }
    return 0;
}

/*
 *  Close as a yuno does: the store stopped, and one turn of the loop for
 *  what it cancelled
 */
PRIVATE void close_store(json_t *tranger, BOOL opened)
{
    if(opened) {
        treedb_close_db(tranger, TREEDB);
    }
    tranger2_stop(tranger);
    yev_loop_run_once(yev_loop);
    tranger2_shutdown(tranger);
}

/*
 *  The schema with another version, so that it goes over the one on disk
 */
PRIVATE json_t *with_version(json_t *schema, const char *version)
{
    json_object_set_new(schema, "schema_version", json_string(version));
    json_object_set_new(
        json_array_get(json_object_get(schema, "topics"), 0),
        "topic_version",
        json_string(version)
    );
    return schema;
}

/***************************************************************************
 *  1 and 2. Encrypted values are kept; plain values are refused
 ***************************************************************************/
PRIVATE int test_values(void)
{
    int result = 0;

    set_expected_results("1. setup", NULL, NULL, NULL, 0);
    rmrdir(path_database);
    json_t *tranger = startup();
    if(!tranger || !treedb_open_db(tranger, TREEDB, schema_with(GOOD_COL), 0)) {
        printf("%sERROR%s --> the treedb with an e2e column did not open\n", On_Red BWhite, Color_Off);
        return -1;
    }
    discard_expected_results();

    set_expected_results("1. an encrypted value is kept as it is", NULL, NULL, NULL, 1);
    json_t *node = treedb_create_node(tranger, TREEDB, "notes",
        json_pack("{s:s, s:s, s:s}", "id", "n1", "title", "first", "secret", E2E_1));
    result += expect_str("1. the value of the new node", kw_get_str(0, node, "secret", "", 0), E2E_1);
    json_t *empty = treedb_create_node(tranger, TREEDB, "notes",
        json_pack("{s:s, s:s}", "id", "n2", "title", "no secret"));
    result += expect_str("1. a node with no value", kw_get_str(0, empty, "secret", "?", 0), "");
    node = treedb_update_node(tranger, node, json_pack("{s:s}", "secret", E2E_2), TRUE);
    result += expect_str("1. the value after an update", kw_get_str(0, node, "secret", "", 0), E2E_2);
    result += test_json(NULL);

    set_expected_results("2. a plain value is refused",
        json_pack("[{s:s}, {s:s}, {s:s}, {s:s}, {s:s}]",
            "msg", MSG_NOT_E2E,
            "msg", MSG_NOT_E2E,
            "msg", MSG_NOT_E2E,
            "msg", MSG_NOT_E2E,
            "msg", MSG_NOT_E2E
        ), NULL, NULL, 1
    );
    if(treedb_create_node(tranger, TREEDB, "notes",
            json_pack("{s:s, s:s}", "id", "n3", "secret", "my plain secret"))) {
        printf("%sERROR%s --> 2: a node with a plain value was created\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    if(treedb_get_node(tranger, TREEDB, "notes", "n3")) {
        printf("%sERROR%s --> 2: the refused node is in the treedb\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    if(treedb_create_node(tranger, TREEDB, "notes",
            json_pack("{s:s, s:s}", "id", "n4", "secret", "e2e:1:a1b2c3d4:short:QUJD"))) {
        printf("%sERROR%s --> 2: a value with another shape was taken\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    if(treedb_create_node(tranger, TREEDB, "notes",
            json_pack("{s:s, s:s}", "id", "n5", "secret", "e2e:2:a1b2c3d4:AAAAAAAAAAAAAAAA:QUJDREVGR0hJSktMTU5PUFFSU1RVVldYWVo="))) {
        printf("%sERROR%s --> 2: a value of another version was taken\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    if(treedb_create_node(tranger, TREEDB, "notes",
            json_pack("{s:s, s:i}", "id", "n6", "secret", 7))) {
        printf("%sERROR%s --> 2: a value that is not a string was taken\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    node = treedb_get_node(tranger, TREEDB, "notes", "n1");
    treedb_update_node(tranger, node, json_pack("{s:s}", "secret", "plain again"), TRUE);
    node = treedb_get_node(tranger, TREEDB, "notes", "n1");
    result += expect_str("2. the value after a refused update", kw_get_str(0, node, "secret", "", 0), E2E_2);
    result += test_json(NULL);

    set_expected_results("1. the value after the treedb is opened again", NULL, NULL, NULL, 0);
    close_store(tranger, TRUE);
    tranger = startup();
    if(!tranger || !treedb_open_db(tranger, TREEDB, schema_with(GOOD_COL), 0)) {
        printf("%sERROR%s --> the treedb did not open again\n", On_Red BWhite, Color_Off);
        return -1;
    }
    discard_expected_results();
    node = treedb_get_node(tranger, TREEDB, "notes", "n1");
    result += expect_str("1. the value after a reload", kw_get_str(0, node, "secret", "", 0), E2E_2);
    close_store(tranger, TRUE);

    return result;
}

/***************************************************************************
 *  3. What an 'e2e' column cannot be
 ***************************************************************************/
PRIVATE int test_bad_columns(void)
{
    static const char *bad_cols[] = {
        "{'header': 'x', 'fillspace': 10, 'type': 'integer', 'flag': ['persistent','e2e']}",
        "{'header': 'x', 'fillspace': 10, 'type': 'string', 'flag': ['persistent','e2e','enum'], 'enum': ['a','b']}",
        "{'header': 'x', 'fillspace': 10, 'type': 'string', 'flag': ['persistent','e2e','time']}",
        "{'header': 'x', 'fillspace': 10, 'type': 'string', 'flag': ['persistent','e2e'], 'default': 'plain'}",
        "{'header': 'x', 'fillspace': 10, 'type': 'string', 'flag': ['fkey','e2e']}",
        NULL
    };
    int result = 0;

    for(int i = 0; bad_cols[i]; i++) {
        char name[64];
        snprintf(name, sizeof(name), "3. a bad e2e column, %d", i + 1);
        set_expected_results(name, NULL, NULL, NULL, 0);
        rmrdir(path_database);
        json_t *tranger = startup();
        bad_col_logs = 0;
        json_t *treedb = treedb_open_db(tranger, TREEDB, schema_with(bad_cols[i]), 0);
        int seen = bad_col_logs;
        discard_expected_results();
        /*
         *  A topic that is refused is not made, and the treedb opens
         *  without it, as for any other fault of a topic
         */
        char topic_path[PATH_MAX];
        build_path(topic_path, sizeof(topic_path), path_database, "notes", NULL);
        if(is_directory(topic_path)) {
            printf("%sERROR%s --> %s: the topic was made: %s\n", On_Red BWhite, Color_Off, name, bad_cols[i]);
            result += -1;
        }
        if(seen < 1) {
            printf("%sERROR%s --> %s: the cause was not said\n", On_Red BWhite, Color_Off, name);
            result += -1;
        }
        close_store(tranger, treedb != NULL);
    }
    return result;
}

/***************************************************************************
 *  4. An 'e2e' column cannot be a pkey2, nor the tkey
 ***************************************************************************/
PRIVATE int test_e2e_pkey2(void)
{
    int result = 0;
    char topic_path[PATH_MAX];
    build_path(topic_path, sizeof(topic_path), path_database, "notes", NULL);

    /*
     *  The same topic with a pkey2 that is a plain column is made
     */
    set_expected_results("4. a pkey2 that is not e2e", NULL, NULL, NULL, 0);
    rmrdir(path_database);
    json_t *tranger = startup();
    bad_pkey2_logs = 0;
    json_t *treedb = treedb_open_db(tranger, TREEDB, schema_with_pkey2s(GOOD_COL, "title"), 0);
    discard_expected_results();
    if(!treedb || !is_directory(topic_path) || bad_pkey2_logs != 0) {
        printf("%sERROR%s --> 4: a topic with a plain pkey2 was not made\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    close_store(tranger, treedb != NULL);

    set_expected_results("4. a pkey2 that is an e2e column", NULL, NULL, NULL, 0);
    rmrdir(path_database);
    tranger = startup();
    bad_pkey2_logs = 0;
    treedb = treedb_open_db(tranger, TREEDB, schema_with_pkey2s(GOOD_COL, "secret"), 0);
    int seen = bad_pkey2_logs;
    discard_expected_results();
    if(is_directory(topic_path)) {
        printf("%sERROR%s --> 4: the topic with an e2e pkey2 was made\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    if(seen < 1) {
        printf("%sERROR%s --> 4: the cause was not said\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    close_store(tranger, treedb != NULL);

    set_expected_results("4. a tkey that is an e2e column", NULL, NULL, NULL, 0);
    rmrdir(path_database);
    tranger = startup();
    bad_pkey2_logs = 0;
    json_t *schema = schema_with(GOOD_COL);
    json_object_set_new(
        json_array_get(json_object_get(schema, "topics"), 0), "tkey", json_string("secret"));
    treedb = treedb_open_db(tranger, TREEDB, schema, 0);
    seen = bad_pkey2_logs;
    discard_expected_results();
    if(is_directory(topic_path) || seen < 1) {
        printf("%sERROR%s --> 4: the topic with an e2e tkey was made, or its cause not said (%d)\n",
            On_Red BWhite, Color_Off, seen);
        result += -1;
    }
    close_store(tranger, treedb != NULL);

    return result;
}

/***************************************************************************
 *  5. The flag on a column that has plain values: they stay in clear until
 *  the client encrypts them, and each open says how many there are
 ***************************************************************************/
#define PLAIN_COL "{'header': 'Private notes', 'fillspace': 30, 'type': 'string', 'flag': ['persistent','writable']}"

PRIVATE int test_flag_over_plain_values(void)
{
    int result = 0;

    set_expected_results("5. setup", NULL, NULL, NULL, 0);
    rmrdir(path_database);
    json_t *tranger = startup();
    treedb_open_db(tranger, TREEDB, schema_with(PLAIN_COL), 0);
    treedb_create_node(tranger, TREEDB, "notes",
        json_pack("{s:s, s:s, s:s}", "id", "n1", "title", "a", "secret", "in clear 1"));
    treedb_create_node(tranger, TREEDB, "notes",
        json_pack("{s:s, s:s, s:s}", "id", "n2", "title", "b", "secret", "in clear 2"));
    treedb_create_node(tranger, TREEDB, "notes",
        json_pack("{s:s, s:s}", "id", "n3", "title", "empty"));
    close_store(tranger, TRUE);
    discard_expected_results();

    set_expected_results("5. the open says how many values are in clear",
        json_pack("[{s:s}, {s:s}, {s:s, s:s, s:s, s:i}]",
            "msg", "Re-Creating topic_var.json",
            "msg", "Re-Creating topic_cols.json",
            "msg", MSG_PLAIN_VALUES, "topic_name", "notes", "col", "secret", "nodes", 2
        ), NULL, NULL, 1
    );
    tranger = startup();
    treedb_open_db(tranger, TREEDB, with_version(schema_with(GOOD_COL), "2"), 0);
    json_t *node = treedb_get_node(tranger, TREEDB, "notes", "n1");
    result += expect_str("5. the value is as it was", kw_get_str(0, node, "secret", "", 0), "in clear 1");
    node = treedb_update_node(tranger, node, json_pack("{s:s}", "secret", E2E_1), TRUE);
    result += expect_str("5. the client encrypts it", kw_get_str(0, node, "secret", "", 0), E2E_1);
    result += test_json(NULL);

    set_expected_results("5. one value less in clear",
        json_pack("[{s:s, s:i}]", "msg", MSG_PLAIN_VALUES, "nodes", 1), NULL, NULL, 1
    );
    close_store(tranger, TRUE);
    tranger = startup();
    treedb_open_db(tranger, TREEDB, with_version(schema_with(GOOD_COL), "2"), 0);
    node = treedb_get_node(tranger, TREEDB, "notes", "n2");
    node = treedb_update_node(tranger, node, json_pack("{s:s}", "secret", E2E_2), TRUE);
    result += expect_str("5. the last one", kw_get_str(0, node, "secret", "", 0), E2E_2);
    result += test_json(NULL);

    set_expected_results("5. all encrypted: nothing is said", NULL, NULL, NULL, 1);
    close_store(tranger, TRUE);
    tranger = startup();
    treedb_open_db(tranger, TREEDB, with_version(schema_with(GOOD_COL), "2"), 0);
    close_store(tranger, TRUE);
    result += test_json(NULL);

    return result;
}

/***************************************************************************
 *  do_test
 ***************************************************************************/
PRIVATE int do_test(void)
{
    int result = 0;
    build_path(path_root, sizeof(path_root), getenv("HOME"), "tests_yuneta", NULL);
    mkrdir(path_root, 02770);
    build_path(path_database, sizeof(path_database), path_root, DATABASE, NULL);

    gobj_log_register_handler("bad_cols", 0, count_bad_cols, 0);
    gobj_log_add_handler("count_bad_cols", "bad_cols", LOG_OPT_UP_WARNING, 0);

    result += test_values();
    result += test_bad_columns();
    result += test_e2e_pkey2();
    result += test_flag_over_plain_values();

    rmrdir(path_database);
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
