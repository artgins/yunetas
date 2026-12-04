/****************************************************************************
 *          MAIN.C
 *
 *          Test: C_TCP destroyed in the turn of its stop, with a write in
 *          flight: nothing of it is used after; what a stop drops is said
 *          and counted. See c_test9.c.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <yunetas.h>
#include "c_test9.h"

/***************************************************************************
 *                      Names
 ***************************************************************************/
#define APP_NAME        "test_tcp_" "test9"
#define APP_DOC         "Test C_TCP: destroyed with a write in flight"

#define APP_VERSION     "1.0.0"
#define APP_SUPPORT     "<support@artgins.com>"
#define APP_DATETIME    __DATE__ " " __TIME__

#define USE_OWN_SYSTEM_MEMORY   FALSE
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
        'service_descriptor': {                                     \n\
        },                                                          \n\
        'trace_levels': {                                           \n\
        }                                                           \n\
    },                                                              \n\
    'global': {                                                     \n\
    },                                                              \n\
    'services': [                                                   \n\
        {                                                           \n\
            'name': 'c_test9',                                      \n\
            'gclass': 'C_TEST9',                                    \n\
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
    result += register_c_test9();

    /*------------------------------------------------*
     *          Traces
     *------------------------------------------------*/
    gobj_set_gclass_no_trace(gclass_find_by_name(C_TIMER0), "machine", TRUE);
    gobj_set_gclass_no_trace(gclass_find_by_name(C_TIMER), "machine", TRUE);
    gobj_set_global_no_trace("timer_periodic", TRUE);

    /*------------------------------------------------*
     *  Safety: kill the yuno if the stop never ends
     *------------------------------------------------*/
    set_auto_kill_time(10);

    /*------------------------------*
     *  No error: the destroy cancels the write in flight
     *------------------------------*/
    json_t *errors_list = json_array();

    set_expected_results(
        APP_NAME,       // test name
        errors_list,    // errors_list,
        NULL,           // expected, NULL: we want to check only the logs
        NULL,           // ignore_keys
        1               // verbose
    );

    MT_START_TIME(time_measure)

    return result;
}

/***************************************************************************
 *  What a stop drops: ONE INFO per stop, the two writes queued behind the
 *  one in flight, and no TLS output (plain TCP): the client stops twice, the
 *  clisrv once (c_test9.c)
 ***************************************************************************/
#define STOP_DROP_MARK  "tcp data queued at a local stop, dropped"
#define STOP_DROP_MSGS  "\"dropped_msgs\": 2,"
#define STOP_DROP_BYTES "\"dropped_bytes\": 54,"
#define STOP_DROP_TLS   "\"dropped_tls_bytes\": 0 "
#define STOP_DROP_STOPS 3
int stop_drop_lines = 0;
int stop_drop_right = 0;

static int stop_drop_log_write(void *v, int priority, const char *bf, size_t len)
{
    if(!memmem(bf, len, STOP_DROP_MARK, strlen(STOP_DROP_MARK))) {
        return 0;
    }
    stop_drop_lines++;
    if(priority == LOG_INFO &&
            memmem(bf, len, STOP_DROP_MSGS, strlen(STOP_DROP_MSGS)) &&
            memmem(bf, len, STOP_DROP_BYTES, strlen(STOP_DROP_BYTES)) &&
            memmem(bf, len, STOP_DROP_TLS, strlen(STOP_DROP_TLS))) {
        stop_drop_right++;
    }
    return 0;
}

/***************************************************************************
 *  HACK This function is executed on yunetas environment (mem, log, paths)
 *  BEFORE destroying the yuno
 ***************************************************************************/
static void cleaning(void)
{
    MT_INCREMENT_COUNT(time_measure, 1)
    MT_PRINT_TIME(time_measure, APP_NAME)

    result += test_json(NULL);  // NULL: we want to check only the logs

    if(stop_drop_lines != STOP_DROP_STOPS || stop_drop_right != STOP_DROP_STOPS) {
        printf("%sERROR --> %s: lines %d (expected %d), INFO with 2 messages of 54 bytes, no TLS bytes: %d%s\n",
            On_Red BWhite,
            "the stops do not say the write they drop, once per stop",
            stop_drop_lines,
            STOP_DROP_STOPS,
            stop_drop_right,
            Color_Off
        );
        result += -1;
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

    gobj_log_add_handler("stdout", "stdout", LOG_OPT_ALL, 0);

    gobj_log_register_handler(
        "testing",          // handler_name
        0,                  // close_fn
        capture_log_write,  // write_fn
        0                   // fwrite_fn
    );
    gobj_log_add_handler("test_capture", "testing", LOG_OPT_UP_WARNING, 0);

    gobj_log_register_handler(
        "stop_drop",            // handler_name
        0,                      // close_fn
        stop_drop_log_write,    // write_fn
        0                       // fwrite_fn
    );
    gobj_log_add_handler("stop_drop", "stop_drop", LOG_OPT_ALL, 0);

    /*------------------------------------------------*
     *      To check memory loss
     *------------------------------------------------*/
    unsigned long memory_check_list[] = {0, 0}; // WARNING: the list ended with 0
    set_memory_check_list(memory_check_list);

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
