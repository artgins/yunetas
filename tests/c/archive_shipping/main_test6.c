/****************************************************************************
 *          MAIN.C
 *
 *          Test: the promotion of live replicas, and the way back
 *
 *          Tasks
 *          - Three C_TRANGER with a journal, and later the two that were promoted
 *          - Two replica_sender -> one replica_keeper over tcp://127.0.0.1:7914
 *          See c_test6.c
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <yunetas.h>
#include "c_test6.h"
#include "c_archive_sender.h"
#include "c_replica_sender.h"
#include "c_archive_keeper.h"
#include "c_replica_keeper.h"

/***************************************************************************
 *                      Names
 ***************************************************************************/
#define APP_NAME        "test_archive_shipping6"
#define APP_DOC         "Test the promotion of the replicas"

#define APP_VERSION     "1.0.0"
#define APP_SUPPORT     "<support@artgins.com>"
#define APP_DATETIME    __DATE__ " " __TIME__

#define DEBUG_MEMORY            false
#define MEM_MAX_BLOCK           0       // use default
#define MEM_MAX_SYSTEM_MEMORY   0       // use default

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
            'name': 'c_test6',                                      \n\
            'gclass': 'C_TEST6',                                    \n\
            'default_service': true,                                \n\
            'autostart': true,                                      \n\
            'autoplay': false                                       \n\
        },                                                          \n\
        {                                                           \n\
            'name': '__input_side__',                               \n\
            'gclass': 'C_IOGATE',                                   \n\
            'autostart': false,                                     \n\
            'autoplay': false,                                      \n\
            'children': [                                           \n\
                {                                                   \n\
                    'name': 'server_port',                          \n\
                    'gclass': 'C_TCP_S',                            \n\
                    'kw': {                                         \n\
                        'url': 'tcp://127.0.0.1:7914',              \n\
                        'child_tree_filter': {                      \n\
                            'kw': {                                 \n\
                                '__gclass_name__': 'C_CHANNEL',     \n\
                                '__disabled__': false,              \n\
                                'connected': false                  \n\
                            }                                       \n\
                        }                                           \n\
                    }                                               \n\
                }                                                   \n\
            ],                                                      \n\
            '[^^children^^]': {                                     \n\
                '__range__': [1,4],                                 \n\
                '__vars__': {                                       \n\
                },                                                  \n\
                '__content__': {                                    \n\
                    'name': 'input-(^^__range__^^)',                \n\
                    'gclass': 'C_CHANNEL',                          \n\
                    'children': [                                   \n\
                        {                                           \n\
                            'name': 'input-(^^__range__^^)',        \n\
                            'gclass': 'C_PROT_TCP4H',               \n\
                            'children': [                           \n\
                                {                                   \n\
                                    'name': 'input-(^^__range__^^)',\n\
                                    'gclass': 'C_TCP'               \n\
                                }                                   \n\
                            ]                                       \n\
                        }                                           \n\
                    ]                                               \n\
                }                                                   \n\
            }                                                       \n\
        },                                                          \n\
        {                                                           \n\
            'name': '__replica_side__',                             \n\
            'gclass': 'C_IOGATE',                                   \n\
            'autostart': false,                                     \n\
            'autoplay': false,                                      \n\
            'children': [                                           \n\
                {                                                   \n\
                    'name': 'output',                               \n\
                    'gclass': 'C_CHANNEL',                          \n\
                    'children': [                                   \n\
                        {                                           \n\
                            'name': 'output',                       \n\
                            'gclass': 'C_PROT_TCP4H',               \n\
                            'children': [                           \n\
                                {                                   \n\
                                    'name': 'output',               \n\
                                    'gclass': 'C_TCP',              \n\
                                    'kw': {                         \n\
                                        'url': 'tcp://127.0.0.1:7914',\n\
                                        'timeout_between_connections': 100\n\
                                    }                               \n\
                                }                                   \n\
                            ]                                       \n\
                        }                                           \n\
                    ]                                               \n\
                }                                                   \n\
            ]                                                       \n\
        },                                                          \n\
        {                                                           \n\
            'name': '__back_side__',                                  \n\
            'gclass': 'C_IOGATE',                                   \n\
            'autostart': false,                                     \n\
            'autoplay': false,                                      \n\
            'children': [                                           \n\
                {                                                   \n\
                    'name': 'output',                               \n\
                    'gclass': 'C_CHANNEL',                          \n\
                    'children': [                                   \n\
                        {                                           \n\
                            'name': 'output',                       \n\
                            'gclass': 'C_PROT_TCP4H',               \n\
                            'children': [                           \n\
                                {                                   \n\
                                    'name': 'output',               \n\
                                    'gclass': 'C_TCP',              \n\
                                    'kw': {                         \n\
                                        'url': 'tcp://127.0.0.1:7914',\n\
                                        'timeout_between_connections': 100\n\
                                    }                               \n\
                                }                                   \n\
                            ]                                       \n\
                        }                                           \n\
                    ]                                               \n\
                }                                                   \n\
            ]                                                       \n\
        }                                                           \n\
    ]                                                               \n\
}                                                                   \n\
";

time_measure_t time_measure;

/***************************************************************************
 *  The test gives the commands of the services
 ***************************************************************************/
PRIVATE BOOL everything_allowed(hgobj gobj, const char *authz, json_t *kw, hgobj src)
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
    result += register_c_test6();
    result += register_c_archive_sender();
    result += register_c_replica_sender();
    result += register_c_archive_keeper();
    result += register_c_replica_keeper();

    /*------------------------------------------------*
     *          Traces
     *------------------------------------------------*/
    // Avoid timer trace, too much information
    gobj_set_gclass_no_trace(gclass_find_by_name(C_TIMER0), "machine", TRUE);
    gobj_set_gclass_no_trace(gclass_find_by_name(C_TIMER), "machine", TRUE);
    gobj_set_global_no_trace("timer_periodic", TRUE);

    // gobj_set_gclass_trace(gclass_find_by_name(C_REPLICA_SENDER), "frames", TRUE);
    // gobj_set_gclass_trace(gclass_find_by_name(C_REPLICA_KEEPER), "replicas", TRUE);

    // Samples of global traces
    gobj_set_gobj_trace(0, "create_delete", TRUE, 0);
    gobj_set_gobj_trace(0, "start_stop", TRUE, 0);
    // gobj_set_gobj_trace(0, "machine", TRUE, 0);
    // gobj_set_gobj_trace(0, "liburing", TRUE, 0);

    /*------------------------------*
     *  Start test
     *------------------------------*/
    static const char *errors[] = {
        "The replicas are not promoted: nothing changed",
        "A pause cut the promotion of some replicas before it changed anything: ask for it again",
        "A replica cannot go back to its place: its promotion goes on by itself",
        "The promotion of the replicas is cut in the middle: it goes on by itself",
        "Alert: somebody has to look at it",
        "Alert: somebody has to look at it",
        "The replica of a store had more than its store has now: it goes too",
        "The mark of a promoted replica cannot be made: it is tried again",
        "The mark of a promoted replica cannot be made: it is tried again",
        "A promotion that a stop cut cannot go on",
        "The mark of a promoted replica cannot be made: it is tried again",
        "A promotion that a stop cut cannot go on",
        "Alert: somebody has to look at it",
        "A promotion that a stop cut cannot go on",
        "A replica cannot be opened: it is tried again later",
        "A promotion that a stop cut cannot go on",
        "A replica cannot be opened: it is tried again later",
        "A promotion that a stop cut cannot go on",
        "A replica cannot be opened: it is tried again later",
        "Alert: somebody has to look at it",
        "Alert: somebody has to look at it",
        "Alert: somebody has to look at it",
        "A promotion that a stop cut cannot go on",
        "A promotion that a stop cut cannot go on",
        "A replica is not opened: nobody can see if it was promoted",
        "A replica cannot be opened: it is tried again later",
        "A replica is not opened: nobody can see if it was promoted",
        "A replica cannot be opened: it is tried again later",
        "The list of the renames of a promotion cannot be removed",
        "The list of the renames of a promotion cannot be removed",
        "A replica is not opened: nobody can see if it was promoted",
        "The list of the renames of a promotion cannot be removed",
        "A replica is not opened: nobody can see if it was promoted",
        "The replicas are not promoted: nothing changed",
        "A replica is not opened: nobody can see if it was promoted",
        "A replica cannot be opened: it is tried again later",
    };
    json_t *errors_list = json_array();
    for(size_t i = 0; i < ARRAY_SIZE(errors); i++) {
        json_array_append_new(errors_list, json_pack("{s:s}", "msg", errors[i]));
    }
    set_expected_results( // Check that no logs happen
        APP_NAME, // test name
        errors_list, // errors_list,
        NULL,   // expected, NULL: we want to check only the logs
        NULL,   // ignore_keys
        1       // verbose
    );

    MT_START_TIME(time_measure)

    return result;
}

/***************************************************************************
 *  HACK This function is executed on yunetas environment (mem, log, paths)
 *  BEFORE creating the yuno
 ***************************************************************************/
static void cleaning(void)
{
    MT_INCREMENT_COUNT(time_measure, 1)
    MT_PRINT_TIME(time_measure, APP_NAME)

    result += test_json(NULL);  // NULL: we want to check only the logs
}

/***************************************************************************
 *  Some messages depend on the moment
 ***************************************************************************/
int refused_by_promotion = 0;
int refused_by_uuid = 0;

static int capture_what_has_an_order(void *v, int priority, const char *bf, size_t len)
{
    if(strstr(bf, "\"Replica refused\"") && strstr(bf, "\"its promotion is on\"")) {
        refused_by_promotion++;
    }
    if(strstr(bf, "\"Replica refused\"") && strstr(bf, "its node_uuid is too long")) {
        refused_by_uuid++;
    }
    const char *messages[] = {
        "\"tcp data sent while the connection closes, dropped\"",
        "\"Replica refused\"",       // two stores, tried again each second: their order is not one
        "\"The replica of a store cannot go on: it is tried again later\""
    };
    for(size_t i = 0; i < ARRAY_SIZE(messages); i++) {
        if(strstr(bf, messages[i])) {
            return 0;
        }
    }
    return capture_log_write(v, priority, bf, len);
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

    /*
     *  Add all handlers very early
     */
    gobj_log_add_handler("stdout", "stdout", LOG_OPT_ALL, 0);

    gobj_log_register_handler(
        "testing",          // handler_name
        0,                  // close_fn
        capture_what_has_an_order,  // write_fn
        0                   // fwrite_fn
    );
    gobj_log_add_handler("test_capture", "testing", LOG_OPT_UP_WARNING, 0);


    /*------------------------------------------------*
     *      To check memory loss
     *------------------------------------------------*/
    unsigned long memory_check_list[] = {0, 0}; // WARNING: the list ended with 0
    set_memory_check_list(memory_check_list);

    /*
     *  A copy that never ends must fail the test, not hang it
     */
    set_auto_kill_time(180);

    /*------------------------------------------------*
     *          Start yuneta
     *------------------------------------------------*/
    helper_quote2doublequote(fixed_config);
    helper_quote2doublequote(variable_config);
    yuneta_setup(
        NULL,       // persistent_attrs, default internal dbsimple
        NULL,       // command_parser, default internal command_parser
        NULL,       // stats_parser, default internal stats_parser
        everything_allowed, // authz_checker
        NULL,       // authentication_parser, default Monoclass C_AUTHZ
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
