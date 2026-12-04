/****************************************************************************
 *          MAIN.C
 *
 *          Main of test_logcenter_refused_records: the records of a peer
 *          that logcenter refuses (too short, an invalid priority, a body
 *          that is not json, a field of another type) are said with ONE
 *          WARNING per cause
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <yunetas.h>
#include <c_logcenter.h>
#include "c_test_refused_records.h"

/***************************************************************************
 *                      Names
 ***************************************************************************/
#define APP_NAME        "test_logcenter_refused_records"
#define APP_DOC         "Test logcenter with records too short, with a bad priority, not json or with a bad field"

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
                'min_free_disk': 0,                                 \n\
                'min_free_mem': 0                                   \n\
            }                                                       \n\
        },                                                          \n\
        {                                                           \n\
            'name': 'test_refused_records',                         \n\
            'gclass': 'C_TEST_REFUSED_RECORDS',                     \n\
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
    result += register_c_test_refused_records();

    /*------------------------------------------------*
     *          Traces
     *------------------------------------------------*/
    // gobj_set_gclass_trace(gclass_find_by_name(C_LOGCENTER), "debug", TRUE);
    // gobj_set_gobj_trace(0, "machine", TRUE, 0);
    // gobj_set_gobj_trace(0, "liburing", TRUE, 0);

    /*------------------------------*
     *  Start test
     *------------------------------*/
    set_expected_results( // Check that no logs happen
        APP_NAME, // test name
        json_pack("[{s:s},{s:s},{s:s},{s:s},"
                "{s:s, s:s, s:s, s:i, s:i, s:i},"
                "{s:s, s:s, s:s, s:i, s:i},"
                "{s:s, s:s, s:s, s:i, s:i},"
                "{s:s},"
                "{s:s, s:s, s:s, s:i, s:i},"
                "{s:s},{s:s},"
                "{s:s},{s:s},{s:s},{s:s},{s:s}]", // errors_list
            "msg", "Starting yuno",
            "msg", "Playing yuno",
            "msg", "UDP listening ...",
            "msg", "record before",

            "msg", "Log record too short, not written",
            "__priority__", "WARNING",
            "msgset", "Protocol",
            "priority_byte", -1,
            "len", 0,
            "records", 1,

            "msg", "Log record with an invalid priority, not written",
            "__priority__", "WARNING",
            "msgset", "Protocol",
            "priority_byte", 32,
            "records", 1,

            "msg", "Log record is not json, not in the summary",
            "__priority__", "WARNING",
            "msgset", "Protocol",
            "priority_byte", 50,
            "records", 1,

            "msg", "typed 1",

            "msg", "Log record with a field of the wrong type",
            "__priority__", "WARNING",
            "msgset", "Protocol",
            "priority_byte", 52,
            "records", 1,

            "msg", "path NOT FOUND typed 2",
            "msg", "typed 3",

            "msg", "record after",
            "msg", "TEST: logcenter counted the records it files and said each refusal once",
            "msg", "Exit to die",
            "msg", "Pausing yuno",
            "msg", "Yuno stopped, gobj end"
        ),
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
