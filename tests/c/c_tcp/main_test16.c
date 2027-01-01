/****************************************************************************
 *          MAIN.C
 *
 *          Test: C_TCP, a client whose host does not resolve says it with
 *          one WARNING while it lasts, and connects when the host resolves.
 *          See c_test16.c.
 *
 *          Copyright (c) 2027, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <errno.h>
#include <string.h>
#include <yunetas.h>
#include "c_test16.h"

/***************************************************************************
 *                      Names
 ***************************************************************************/
#define APP_NAME        "test_tcp_" "test16"
#define APP_DOC         "Test C_TCP: a client whose host does not resolve"

#define APP_VERSION     "1.0.0"
#define APP_SUPPORT     "<support@artgins.com>"
#define APP_DATETIME    __DATE__ " " __TIME__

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
            'name': 'c_test16',                                      \n\
            'gclass': 'C_TEST16',                                    \n\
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
    result += register_c_test16();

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
     *  Each host that does not resolve is said once, although many lookups
     *  fail. The only ERROR is the failure of this machine.
     *------------------------------*/
    json_t *errors_list = json_pack(
        "[{s:s}, {s:s, s:s, s:s}, {s:s}, {s:s, s:s, s:s}, {s:s, s:s, s:s}, {s:s, s:s, s:s}, {s:s},"
        " {s:s, s:s, s:s}, {s:s, s:s, s:s, s:s}, {s:s}, {s:s}, {s:s}, {s:s}]",
        "msg", "Starting yuno",
        "msg", "Cannot resolve the host to connect",
        "__priority__", "WARNING",
        "host", HOST_THAT_DOES_NOT_RESOLVE,
        "msg", "Playing yuno",
        "msg", "Cannot resolve the host to connect",
        "__priority__", "WARNING",
        "host", HOST_THAT_RESOLVES_LATER,
        "msg", "getaddrinfo() FAILED",
        "__priority__", "ERROR",
        "strerror", strerror(ENFILE),
        "msg", "The host to connect resolves now",
        "__priority__", "INFO",
        "host", HOST_THAT_RESOLVES_LATER,
        "msg", "TEST: connected when the host resolves",
        "msg", "Cannot resolve the host to connect",
        "__priority__", "WARNING",
        "host", HOST_THAT_DOES_NOT_RESOLVE,
        "msg", "The host to connect is another one, and it resolves",
        "__priority__", "INFO",
        "host", "127.0.0.1",
        "unresolved_url", "tcp://" HOST_THAT_DOES_NOT_RESOLVE ":4000",
        "msg", "TEST: connected when the host resolves",
        "msg", "Exit to die",
        "msg", "Pausing yuno",
        "msg", "Yuno stopped, gobj end"
    );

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
 *  HACK This function is executed on yunetas environment (mem, log, paths)
 *  BEFORE destroying the yuno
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
