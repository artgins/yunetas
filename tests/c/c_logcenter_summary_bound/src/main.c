/****************************************************************************
 *          MAIN.C
 *
 *          Main of test_logcenter_summary_bound: the summary of
 *          logcenter takes `max_summary_keys` entries and counts the rest
 *          under "(others)", and a record of the msgset "Queue" restarts
 *          the node only with a queue_size
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <yunetas.h>
#include <c_logcenter.h>
#include "c_test_summary_bound.h"

/***************************************************************************
 *                      Names
 ***************************************************************************/
#define APP_NAME        "test_logcenter_summary_bound"
#define APP_DOC         "Test logcenter with a bounded summary and a queue alarm without queue_size"

#define APP_VERSION     "1.0.0"
#define APP_SUPPORT     "<support@artgins.com>"
#define APP_DATETIME    __DATE__ " " __TIME__

#define USE_OWN_SYSTEM_MEMORY   FALSE
#define DEBUG_MEMORY            FALSE
#define MEM_MIN_BLOCK           0       // use default
#define MEM_MAX_BLOCK           0       // use default
#define MEM_SUPERBLOCK          0       // use default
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
        'timeout_periodic': 100,                                    \n\
        'service_descriptor': {                                     \n\
        },                                                          \n\
        'trace_levels': {                                           \n\
        }                                                           \n\
    },                                                              \n\
    'global': {                                                     \n\
    },                                                              \n\
    'services': [                                                   \n\
        {                                                           \n\
            'name': 'logcenter',                                    \n\
            'gclass': 'C_LOGCENTER',                                \n\
            'autostart': true,                                      \n\
            'autoplay': true,                                       \n\
            'kw': {                                                 \n\
                'url': '"LOGCENTER_URL"',                           \n\
                'from': 'test@example.invalid',                     \n\
                'to': 'test@example.invalid',                       \n\
                'log_filename': '',                                 \n\
                'send_summary_disabled': true,                      \n\
                'max_summary_keys': 5,                              \n\
                'restart_on_alarm': true,                           \n\
                'queue_restart_limit': 10000,                       \n\
                'restart_yuneta_command': 'exit 3',                 \n\
                'min_free_disk': 0,                                 \n\
                'min_free_mem': 0                                   \n\
            }                                                       \n\
        },                                                          \n\
        {                                                           \n\
            'name': 'test_summary_bound',                         \n\
            'gclass': 'C_TEST_SUMMARY_BOUND',                     \n\
            'default_service': true,                                \n\
            'autostart': true,                                      \n\
            'autoplay': false,                                      \n\
            'kw': {                                                 \n\
            }                                                       \n\
        }                                                           \n\
    ]                                                               \n\
}                                                                   \n\
";

time_measure_t time_measure;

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
    result += register_c_logcenter();
    result += register_c_test_summary_bound();

    /*------------------------------------------------*
     *          Traces
     *------------------------------------------------*/
    // gobj_set_gclass_trace(gclass_find_by_name(C_LOGCENTER), "debug", TRUE);
    // gobj_set_gobj_trace(0, "machine", TRUE, 0);
    // gobj_set_gobj_trace(0, "liburing", TRUE, 0);

    /*------------------------------*
     *  Start test
     *------------------------------*/
    json_t *errors_list = json_array();
    const char *msgs[] = {
        "Starting yuno",
        "Playing yuno",
        "UDP listening ...",
        "Queue opened: the gate accepts messages",
        "m1",
        "m2",
        "m3",
        "Summary full: the records of a new msgset, msg or detail are counted under (others)",
        "m4",
        "m1",
        "path NOT FOUND x",
        "alarm",
        "The restart yuneta command failed: see its exit code (the shell answers 126/127 for a command not runnable or not found; restart-yuneta answers 1, and says why on its stderr)",
        "record after",
        "TEST: the summary is bounded",
        "n1",
        "record after the reset",
        "TEST: the summary takes entries again after reset-counters",
        "Exit to die",
        "Pausing yuno",
        "Yuno stopped, gobj end",
        NULL
    };
    for(int i=0; msgs[i]; i++) {
        json_array_append_new(errors_list, json_pack("{s:s}", "msg", msgs[i]));
    }
    set_expected_results( // Check that no logs happen
        APP_NAME, // test name
        errors_list,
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
    if(test_json(NULL) < 0) {   //  NULL: we want to check only the logs
        result = -1;
    }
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
        capture_log_write,  // write_fn
        0                   // fwrite_fn
    );
    /*
     *  Without CRITICAL: the priority of the records that are not json,
     *  which the capture cannot match
     */
    gobj_log_add_handler("test_capture", "testing", LOG_OPT_UP_INFO & ~LOG_HND_OPT_CRITICAL, 0);


    /*------------------------------------------------*
     *      To check memory loss
     *------------------------------------------------*/
    unsigned long memory_check_list[] = {0, 0}; // WARNING: the list ended with 0
    set_memory_check_list(memory_check_list);

    /*------------------------------------------------*
     *      To check
     *------------------------------------------------*/
    // gobj_set_deep_tracing(1);
    set_auto_kill_time(20);    // a crash-free hang must not hang the suite

    /*------------------------------------------------*
     *          Start yuneta
     *------------------------------------------------*/
    helper_quote2doublequote(fixed_config);
    helper_quote2doublequote(variable_config);
    yuneta_setup(
        NULL,       // persistent_attrs, default internal dbsimple
        NULL,       // command_parser, default internal command_parser
        NULL,       // stats_parser, default internal stats_parser
        NULL,       // authz_checker, default Monoclass C_AUTHZ
        NULL,       // authentication_parser, default Monoclass C_AUTHZ
        MEM_MAX_BLOCK,
        MEM_MAX_SYSTEM_MEMORY,
        USE_OWN_SYSTEM_MEMORY,
        MEM_MIN_BLOCK,
        MEM_SUPERBLOCK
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
