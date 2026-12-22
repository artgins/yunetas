/****************************************************************************
 *          main_report_ready.c
 *
 *          The report a webstats run publishes (EV_REPORT_READY) when it
 *          keeps the stored day: see c_test_report_ready.c.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <yunetas.h>
#include <c_log_reader.h>
#include <c_webstats.h>
#include "c_test_report_ready.h"

/***************************************************************************
 *                      Names
 ***************************************************************************/
#define APP_NAME        "test_webstats_report_ready"
#define APP_DOC         "The report a webstats run publishes when it keeps the stored day"

#define APP_VERSION     "1.0.0"
#define APP_SUPPORT     "<support@artgins.com>"
#define APP_DATETIME    __DATE__ " " __TIME__

#define USE_OWN_SYSTEM_MEMORY   FALSE
#define MEM_MIN_BLOCK           0       // use default
#define MEM_MAX_BLOCK           0       // use default
#define MEM_SUPERBLOCK          0       // use default
#define MEM_MAX_SYSTEM_MEMORY   0       // use default

#define BASE    "/tmp/test_webstats_report_ready"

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
            'name': 'webstats',                                     \n\
            'gclass': 'C_WEBSTATS',                                 \n\
            'autostart': true,                                      \n\
            'autoplay': true,                                       \n\
            'kw': {                                                 \n\
                'access_log_paths': ['"BASE"/logs/access.log'],     \n\
                'error_log_paths': ['"BASE"/logs/error.log'],       \n\
                'fail2ban_log_path': '',                            \n\
                'whois_enabled': false,                             \n\
                'send_email': false,                                \n\
                'email_to': 'reader@example.com',                   \n\
                'email_service': 'c_test',                          \n\
                'top_n': 4,                                         \n\
                'max_vhosts': 5,                                    \n\
                'max_visitors': 2,                                  \n\
                'internal_networks': ['198.51.100.'],               \n\
                'tranger_path': '"BASE"/store'                      \n\
            }                                                       \n\
        },                                                          \n\
        {                                                           \n\
            'name': 'c_test',                                       \n\
            'gclass': 'C_TEST_REPORT_READY',                        \n\
            'default_service': true,                                \n\
            'autostart': true,                                      \n\
            'autoplay': true,                                       \n\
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
     *  The logs and the store of the test, from scratch
     *--------------------*/
    rmrdir(BASE);
    mkrdir(BASE "/logs", yuneta_xpermission());
    const char *empty_files[] = {"access.log.1", "error.log", "error.log.1", 0};
    for(int i = 0; empty_files[i]; i++) {
        char path[PATH_MAX];
        build_path(path, sizeof(path), BASE, "logs", empty_files[i], NULL);
        FILE *file = fopen(path, "w");
        if(!file) {
            gobj_log_error(0, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot create a log file of the test",
                "path",         "%s", path,
                NULL
            );
            continue;
        }
        fclose(file);
    }

    /*--------------------*
     *  Register gclass
     *--------------------*/
    result += register_c_log_reader();
    result += register_c_webstats();
    result += register_c_test_report_ready();

    /*------------------------------------------------*
     *          Traces
     *------------------------------------------------*/
    gobj_set_gclass_no_trace(gclass_find_by_name(C_TIMER), "machine", TRUE);
    gobj_set_global_no_trace("timer_periodic", TRUE);

    // gobj_set_gclass_trace(gclass_find_by_name(C_WEBSTATS), "report", TRUE);
    // gobj_set_global_trace("machine", TRUE);

    /*------------------------------*
     *  Start test
     *------------------------------*/
    json_t *errors_list = json_pack("[{s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}]",
        "msg", "Starting yuno",
        "msg", "Playing yuno",
        "msg", "Creating __timeranger2__.json",
        "msg", "Creating topic",
        "msg", "Log lines skipped as too long, or repaired as not UTF-8",
        "msg", "First run published the day",
        "msg", "A stored report with a 'gbuffer' key, a binary field name: dropped",
        "msg", "Read nothing for a day already stored with data, keeping the stored one",
        "msg", "Second run published the stored day",
        "msg", "Log rotation STALLED: the server never reopened, it still writes to the rotated file",
        "msg", "list-sources answered the stalled rotation",
        "msg", "The mail of today says that the day is not over",
        "msg", "Today was published and not stored",
        "msg", "Exit to die",
        "msg", "Pausing yuno",
        "msg", "Yuno stopped, gobj end"
    );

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
    gobj_log_add_handler("test_capture", "testing", LOG_OPT_UP_INFO, 0);

    /*------------------------------------------------*
     *      To check memory loss
     *------------------------------------------------*/
    unsigned long memory_check_list[] = {0, 0}; // WARNING: the list ended with 0
    set_memory_check_list(memory_check_list);

    /*------------------------------------------------*
     *      To check
     *------------------------------------------------*/
    // gobj_set_deep_tracing(1);
    set_auto_kill_time(20);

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
