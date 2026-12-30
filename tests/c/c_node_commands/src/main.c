/****************************************************************************
 *          MAIN.C
 *
 *          Main of test_c_node_commands
 *          What the read commands of C_NODE answer
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <yunetas.h>
#include "c_test_node_commands.h"

/***************************************************************************
 *                      Names
 ***************************************************************************/
#define APP_NAME        "test_c_node_commands"
#define APP_DOC         "Test what the C_NODE commands answer"

#define APP_VERSION     "1.0.0"
#define APP_SUPPORT     "<support@artgins.com>"
#define APP_DATETIME    __DATE__ " " __TIME__

#define DEBUG_MEMORY            FALSE
#define MEM_MAX_BLOCK           0
#define MEM_MAX_SYSTEM_MEMORY   0

/***************************************************************************
 *                      Default config
 ***************************************************************************/
PRIVATE char fixed_config[]= "\
{                                                                   \n\
    'yuno': {                                                       \n\
        'yuno_role': '"APP_NAME"',                                  \n\
        'tags': ['test', 'yunetas']                                 \n\
    }                                                               \n\
}                                                                   \n\
";
PRIVATE char variable_config[]= "\
{                                                                   \n\
    'environment': {                                                \n\
        'console_log_handlers': {                                   \n\
        },                                                          \n\
        'daemon_log_handlers': {                                    \n\
        }                                                           \n\
    },                                                              \n\
    'yuno': {                                                       \n\
        'autoplay': true,                                           \n\
        'required_services': [],                                    \n\
        'public_services': [],                                      \n\
        'service_descriptor': {                                     \n\
        },                                                          \n\
        'trace_levels': {                                           \n\
        }                                                           \n\
    },                                                              \n\
    'global': {                                                     \n\
    },                                                              \n\
    'services': [                                                   \n\
        {                                                           \n\
            'name': 'test_node_commands',                           \n\
            'gclass': 'C_TEST_NODE_COMMANDS',                       \n\
            'default_service': true,                                \n\
            'autostart': true,                                      \n\
            'autoplay': false,                                      \n\
            'kw': {                                                 \n\
            },                                                      \n\
            'children': [                                            \n\
            ]                                                       \n\
        }                                                           \n\
    ]                                                               \n\
}                                                                   \n\
";

time_measure_t time_measure;

/***************************************************************************
 *  The commands are SDF_AUTHZ_X: with no checker installed the default one
 *  is C_AUTHZ's, which looks for an authz SERVICE this test yuno does not
 *  run. This test is about what they answer, not about who may ask
 *  (test_c_node_authz is).
 ***************************************************************************/
static BOOL test_authz_checker(hgobj gobj, const char *authz, json_t *kw, hgobj src)
{
    KW_DECREF(kw)
    return TRUE;
}

/***************************************************************************
 *  HACK This function is executed on yunetas environment (mem, log, paths)
 *  BEFORE creating the yuno
 ***************************************************************************/
int result = 0;

static int register_yuno_and_more(void)
{
    int result = 0;

    /*--------------------*
     *  Register gclass
     *--------------------*/
    result += register_c_test_node_commands();

    /*------------------------------*
     *  Start test
     *------------------------------*/
    set_expected_results(
        APP_NAME,
        json_pack("[{s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s, s:s}, {s:s, s:s}, {s:s, s:s}, {s:s, s:s}, {s:s, s:s}, {s:s, s:s}, {s:s, s:s}, {s:s, s:s}, {s:s, s:s}, {s:s, s:s}, {s:s, s:s}, {s:s, s:s}, {s:s, s:s}, {s:s, s:s}, {s:s, s:s}, {s:s, s:s}, {s:s, s:s}, {s:s, s:s}, {s:s, s:s}, {s:s, s:s}, {s:s, s:s}, {s:s, s:s}, {s:s, s:s}, {s:s, s:s}, {s:s, s:s}, {s:s, s:s}, {s:s, s:s}, {s:s, s:s}, {s:s, s:s}, {s:s, s:s}, {s:s, s:s}, {s:s, s:s}, {s:s, s:s}, {s:s, s:s}, {s:s, s:s}, {s:s, s:s}, {s:s, s:s}, {s:s, s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s, s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s, s:s}, {s:s, s:s}, {s:s, s:s}, {s:s, s:s}, {s:s, s:s}, {s:s, s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}]",
            "msg", "Starting yuno",
            "msg", "Creating __timeranger2__.json",
            "msg", "Creating TreeDB schema file",
            "msg", "Creating topic",
            "msg", "Creating topic",
            "msg", "Creating topic",
            "msg", "Creating topic",
            "msg", "Creating topic",
            "msg", "Creating topic",
            "msg", "Creating topic",
            "msg", "Creating topic",            // teams: two hooks, a cycle of them
            "msg", "Playing yuno",
            "msg", "topic not found, refused", "__priority__", "WARNING",               // the refusals of a command
            "msg", "Command parameter of the wrong type", "__priority__", "WARNING",
            "msg", "topic not found, refused", "__priority__", "WARNING",
            "msg", "not a column of the topic with that flag, refused", "__priority__", "WARNING",
            "msg", "column name breaks the name rule (empty or '`'), refused", "__priority__", "WARNING",
            "msg", "parent ref must be topic^id^hook, with names of the name rule; refused", "__priority__", "WARNING",
            "msg", "topic not found, refused", "__priority__", "WARNING",
            "msg", "not a column of the topic with that flag, refused", "__priority__", "WARNING",
            "msg", "the hook does not link that topic, refused", "__priority__", "WARNING",
            "msg", "the hook does not link that topic, refused", "__priority__", "WARNING",
            "msg", "node not found, update refused (no 'create' option)", "__priority__", "WARNING",
            "msg", "record of a wrong shape, refused", "__priority__", "WARNING",
            "msg", "record of a wrong shape, refused", "__priority__", "WARNING",
            "msg", "record of a wrong shape, refused", "__priority__", "WARNING",
            "msg", "data of a peer is not json", "__priority__", "WARNING",     // its bytes masked
            "msg", "data of a peer is not json", "__priority__", "WARNING",
            "msg", "base64 of a peer not decodable, refused", "__priority__", "WARNING",
            "msg", "base64 of a peer not decodable, refused", "__priority__", "WARNING",
            "msg", "base64 of a peer not decodable, refused", "__priority__", "WARNING",
            "msg", "Json of a peer with 'gbuffer' keys, a binary field name: dropped", "__priority__", "WARNING",
            "msg", "Json of a peer with 'gbuffer' keys, a binary field name: dropped", "__priority__", "WARNING",
            "msg", "record of a wrong shape, refused", "__priority__", "WARNING",                // a NUL
            "msg", "record of a wrong shape, refused", "__priority__", "WARNING",
            "msg", "record of a wrong shape, refused", "__priority__", "WARNING",
            "msg", "node already exists, create_only refused", "__priority__", "WARNING",
            "msg", "Cannot link, the link would close a cycle in the hook", "__priority__", "WARNING",
            "msg", "Cannot link self node", "__priority__", "WARNING",
            "msg", "Cannot unlink, the child does not hang from that parent", "__priority__", "WARNING",
            "msg", "Invalid 'id': contains path metacharacters", "__priority__", "WARNING",
            "msg", "record of a wrong shape, refused", "__priority__", "WARNING",       // import-db
            "msg", "record of a wrong shape, refused", "__priority__", "WARNING",
            "msg", "record of a wrong shape, refused", "__priority__", "WARNING",
            "msg", "topic not found, refused", "__priority__", "WARNING",
            "msg", "not a pkey2 of the topic, refused", "__priority__", "WARNING",
            "msg", "not a pkey2 of the topic, refused", "__priority__", "WARNING",
            "msg", "Field required: 'name'", "__priority__", "WARNING",
            "msg", "Field required: 'name'", "__priority__", "ERROR",       // a subscriber's own
            "msg", "An option of a command is a dict or a list: left out", "__priority__", "WARNING",
            "msg", "loading snap_tag 1",                    // the treedb opened again with s1 active
            "msg", "Node already exists",                   // import-db: each node that exists is tried
            "msg", "Node already exists",                   // ...and probe, in two modes
            "msg", "Node already exists",                   // ...and plain, in two modes
            "msg", "Node already exists",
            "msg", "Node already exists",
            "msg", "Node already exists",
            "msg", "Node already exists",
            "msg", "Node already exists",
            "msg", "Node already exists",
            "msg", "Node already exists",
            "msg", "Node already exists",
            "msg", "Node already exists",
            "msg", "Node already exists",
            "msg", "Node already exists",
            "msg", "Node already exists",
            "msg", "Cannot write the export of the treedb", "__priority__", "ERROR",    // export_aside
            "msg", "Creating __timeranger2__.json",         // the tranger of info_of_another_tranger
            "msg", "Creating TreeDB schema file",
            "msg", "Creating topic",
            "msg", "Creating topic",
            "msg", "Creating topic",
            "msg", "Creating topic",
            "msg", "Creating topic",
            "msg", "hgobj NULL or DESTROYED", "__priority__", "ERROR",     // the node API of a NULL gobj
            "msg", "hgobj NULL or DESTROYED", "__priority__", "ERROR",
            "msg", "hgobj NULL or DESTROYED", "__priority__", "ERROR",
            "msg", "hgobj NULL or DESTROYED", "__priority__", "ERROR",
            "msg", "hgobj NULL or DESTROYED", "__priority__", "ERROR",
            "msg", "Topic name not found in treedbs", "__priority__", "ERROR",
            "msg", "All c_node command tests PASSED",
            "msg", "Exit to die",
            "msg", "Exit to die",
            "msg", "Pausing yuno",
            "msg", "Yuno stopped, gobj end"
        ),
        NULL,   // expected
        NULL,   // ignore_keys
        1       // verbose
    );

    MT_START_TIME(time_measure)

    return result;
}

/***************************************************************************
 *  HACK This function is executed on yunetas environment
 *  AFTER the yuno has stopped
 ***************************************************************************/
static void cleaning(void)
{
    MT_INCREMENT_COUNT(time_measure, 1)
    MT_PRINT_TIME(time_measure, APP_NAME)

    result += test_json(NULL);
}

/***************************************************************************
 *                      Main
 ***************************************************************************/
int main(int argc, char *argv[])
{
    /*------------------------------*
     *  Captura salida logger
     *------------------------------*/
    glog_init();

    gobj_log_add_handler("stdout", "stdout", LOG_OPT_ALL, 0);

    gobj_log_register_handler(
        "testing",
        0,
        capture_log_write,
        0
    );
    gobj_log_add_handler("test_capture", "testing", LOG_OPT_UP_INFO, 0);

    /*------------------------------------------------*
     *      To check memory loss
     *------------------------------------------------*/
    unsigned long memory_check_list[] = {0, 0};
    set_memory_check_list(memory_check_list);

    /*------------------------------------------------*
     *          Start yuneta
     *------------------------------------------------*/
    helper_quote2doublequote(fixed_config);
    helper_quote2doublequote(variable_config);
    yuneta_setup(
        NULL,       // persistent_attrs
        NULL,       // command_parser
        NULL,       // stats_parser
        test_authz_checker,
        NULL,       // authentication_parser
        MEM_MAX_BLOCK,
        MEM_MAX_SYSTEM_MEMORY
    );

    result += yuneta_entry_point(
        argc, argv,
        APP_NAME, APP_VERSION, APP_SUPPORT, APP_DOC, APP_DATETIME,
        fixed_config,
        variable_config,
        register_yuno_and_more,
        cleaning
    );

    if(get_cur_system_memory()!=0) {
        printf("%sERROR --> %s%s\n", On_Red BWhite, "system memory not free", Color_Off);
        print_track_mem();
        result += -1;
    }

    if(result<0) {
        printf("<-- %sTEST FAILED%s: %s\n", On_Red BWhite, Color_Off, APP_NAME);
    }
    return test_exit_code(result);
}
