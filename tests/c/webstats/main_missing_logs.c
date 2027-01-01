/****************************************************************************
 *          main_missing_logs.c
 *
 *          Which missing log files webstats reports: the default files of
 *          the nginx tree, and `missing_ok` of the reader. See
 *          c_test_missing_logs.c.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <yunetas.h>
#include <c_log_reader.h>
#include <c_webstats.h>
#include "c_test_missing_logs.h"

/***************************************************************************
 *                      Names
 ***************************************************************************/
#define APP_NAME        "test_webstats_missing_logs"
#define APP_DOC         "Which missing log files webstats reports"

#define APP_VERSION     "1.0.0"
#define APP_SUPPORT     "<support@artgins.com>"
#define APP_DATETIME    __DATE__ " " __TIME__

#define MEM_MAX_BLOCK           0       // use default
#define MEM_MAX_SYSTEM_MEMORY   0       // use default

#define BASE    "/tmp/test_webstats_missing_logs"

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
                'fail2ban_log_path': '',                            \n\
                'rotation_stall_minutes': 0,                        \n\
                'whois_enabled': false,                             \n\
                'send_email': false,                                \n\
                'tranger_path': '"BASE"/store'                      \n\
            }                                                       \n\
        },                                                          \n\
        {                                                           \n\
            'name': 'c_test',                                       \n\
            'gclass': 'C_TEST_MISSING_LOGS',                        \n\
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
     *  The store of the test, from scratch. No path of the logs is
     *  configured: webstats takes the files of the nginx tree. The 'logs'
     *  directory has no log: a link, a fifo and a directory, which the
     *  readers of the test must not read.
     *--------------------*/
    rmrdir(BASE);
    mkrdir(BASE "/logs", yuneta_xpermission());
    mkrdir(BASE "/logs/directory.log", yuneta_xpermission());
    if(symlink("/etc/passwd", BASE "/logs/link.log") < 0 || mkfifo(BASE "/logs/fifo.log", 0600) < 0) {
        printf("ERROR --> cannot make the link and the fifo: %s\n", strerror(errno));
        result += -1;
    }

    /*--------------------*
     *  Register gclass
     *--------------------*/
    result += register_c_log_reader();
    result += register_c_webstats();
    result += register_c_test_missing_logs();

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
    json_t *errors_list = json_pack("[{s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s, s:s, s:s}, {s:s}, "
            "{s:s, s:s, s:s}, {s:s}, {s:s, s:s, s:s}, {s:s}, {s:s, s:s, s:s}, {s:s}, {s:s}, {s:s}, {s:s}]",
        "msg", "Starting yuno",
        "msg", "Playing yuno",
        "msg", "Creating __timeranger2__.json",
        "msg", "Creating topic",
        "msg", "no path configured: the four files of the nginx tree, each one required",
        "msg", "missing_ok: the missing file is published, not logged",
        "msg", "Cannot open log file", "__priority__", "WARNING", "path", BASE "/logs/missing.log",
        "msg", "no missing_ok: the missing file is published and logged",
        "msg", "Cannot open log file", "__priority__", "WARNING", "path", BASE "/logs/link.log",
        "msg", "a symbolic link is not followed: published and logged",
        "msg", "Cannot read log file: it is not a plain file", "__priority__", "WARNING", "path", BASE "/logs/fifo.log",
        "msg", "a fifo is not waited for: published and logged",
        "msg", "Cannot read log file: it is not a plain file", "__priority__", "WARNING", "path", BASE "/logs/directory.log",
        "msg", "a directory is not read: published and logged",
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
