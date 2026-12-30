/****************************************************************************
 *          MAIN.C
 *
 *          Main of test_c_tcp_start_fails
 *          Tests that a read or an accept of a C_TCP that does not start
 *          (yev_start_event() answers -1) is not left as if it had: see
 *          c_test_tcp_start_fails.c
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <yunetas.h>
#include "c_test_tcp_start_fails.h"

/***************************************************************************
 *                      Names
 ***************************************************************************/
#define APP_NAME        TEST_APP_NAME   // must be the executable's name
#define APP_DOC         "Test a read or an accept of C_TCP that does not start"

#define APP_VERSION     "1.0.0"
#define APP_SUPPORT     "<support@artgins.com>"
#define APP_DATETIME    __DATE__ " " __TIME__

#define MEM_MAX_BLOCK           0
#define MEM_MAX_SYSTEM_MEMORY   0

/*
 *  The legacy method: the server accepts, and takes a free channel.
 *  With TLS (c_test_tcps_start_fails.c), the new method.
 */
#ifdef TEST_TLS_LIBRARY
    #define SERVER_SCHEMA   "tcps"
    #define SERVER_METHOD   ", 'crypto': {'library': '" TEST_TLS_LIBRARY "', 'ssl_certificate': '/yuneta/agent/certs/localhost.crt', 'ssl_certificate_key': '/yuneta/agent/certs/localhost.key'}"
#elif defined(LEGACY_METHOD)
    #define SERVER_SCHEMA   "tcp"
    #define SERVER_METHOD   ", 'child_tree_filter': {'kw': {'__gclass_name__': 'C_CHANNEL', '__disabled__': false, 'connected': false}}"
#else
    #define SERVER_SCHEMA   "tcp"
    #define SERVER_METHOD   ""
#endif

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
        'timeout_periodic': 20,                                     \n\
        'timeout_stats': 0,                                         \n\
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
            'name': 'test_tcp_start_fails',                         \n\
            'gclass': 'C_TEST_TCP_START_FAILS',                     \n\
            'default_service': true,                                \n\
            'autostart': true,                                      \n\
            'autoplay': false                                       \n\
        },                                                          \n\
        {                                                           \n\
            'name': '__side__',                                     \n\
            'gclass': 'C_IOGATE',                                   \n\
            'autostart': false,                                     \n\
            'autoplay': false,                                      \n\
            'children': [                                           \n\
                {                                                   \n\
                    'name': 'server_port',                          \n\
                    'gclass': 'C_TCP_S',                            \n\
                    'kw': {                                         \n\
                        'url': '" SERVER_SCHEMA "://127.0.0.1:" STR(SERVER_PORT) "' " SERVER_METHOD " \n\
                    }                                               \n\
                }                                                   \n\
            ],                                                      \n\
            '[^^children^^]': {                                     \n\
                '__range__': [1,1],                                 \n\
                '__vars__': {                                       \n\
                },                                                  \n\
                '__content__': {                                    \n\
                    'name': 'channel-(^^__range__^^)',              \n\
                    'gclass': 'C_CHANNEL',                          \n\
                    'children': [                                   \n\
                        {                                           \n\
                            'name': 'channel-(^^__range__^^)',      \n\
                            'gclass': 'C_PROT_TCP4H',               \n\
                            'children': [                           \n\
                                {                                   \n\
                                    'gclass': 'C_TCP'               \n\
                                }                                   \n\
                            ]                                       \n\
                        }                                           \n\
                    ]                                               \n\
                }                                                   \n\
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
    result += register_c_test_tcp_start_fails();

    /*------------------------------*
     *  Start test
     *------------------------------*/
    set_expected_results(
        APP_NAME,
        /*  Strict FIFO: every gobj_log_info and above the run emits, in
         *  order. The accept of the start does not start: said by the
         *  server, and one info when the peer is accepted at the retry. A
         *  read does not start at a connection, after a read, and when the
         *  host resumes the reading: said each time, by the C_TCP. The
         *  accept at the end of a connection does not start: the server
         *  again, and its info. The read of the client does not start at
         *  its connection: said by it. With the legacy method a clisrv
         *  has no accept: the four reads only. With TLS, one read in each
         *  of its six cases.  */
#ifdef TEST_TLS_LIBRARY
        json_pack("[{s:s}, {s:s}, "
                  "{s:s,s:s}, {s:s,s:s}, {s:s,s:s}, {s:s,s:s}, {s:s,s:s}, {s:s,s:s}, "
                  "{s:s}, {s:s}, {s:s}, {s:s}]",
            "msg", "Starting yuno",
            "msg", "Playing yuno",
            "msg", "Cannot start the read: the connection is dropped", "__priority__", "ERROR",
            "msg", "Cannot start the read: the connection is dropped", "__priority__", "ERROR",
            "msg", "Cannot start the read: the connection is dropped", "__priority__", "ERROR",
            "msg", "Cannot start the read: the connection is dropped", "__priority__", "ERROR",
            "msg", "Cannot start the read: the connection is dropped", "__priority__", "ERROR",
            "msg", "Cannot start the read: the connection is dropped", "__priority__", "ERROR",
            "msg", "TEST: every start that failed was taken care of",
            "msg", "Exit to die",
            "msg", "Pausing yuno",
            "msg", "Yuno stopped, gobj end"
        ),
#elif defined(LEGACY_METHOD)
        json_pack("[{s:s}, {s:s}, "
                  "{s:s,s:s}, "
                  "{s:s,s:s}, "
                  "{s:s,s:s}, "
                  "{s:s,s:s}, "
                  "{s:s}, {s:s}, {s:s}, {s:s}]",
            "msg", "Starting yuno",
            "msg", "Playing yuno",
            "msg", "Cannot start the read: the connection is dropped", "__priority__", "ERROR",
            "msg", "Cannot start the read: the connection is dropped", "__priority__", "ERROR",
            "msg", "Cannot start the read: the connection is dropped", "__priority__", "ERROR",
            "msg", "Cannot start the read: the connection is dropped", "__priority__", "ERROR",
            "msg", "TEST: every start that failed was taken care of",
            "msg", "Exit to die",
            "msg", "Pausing yuno",
            "msg", "Yuno stopped, gobj end"
        ),
#else
        json_pack("[{s:s}, "
                  "{s:s,s:s,s:i}, {s:s}, {s:s,s:s}, "
                  "{s:s,s:s}, "
                  "{s:s,s:s}, "
                  "{s:s,s:s,s:i}, {s:s,s:s}, "
                  "{s:s,s:s}, "
                  "{s:s,s:s}, "
                  "{s:s}, {s:s}, {s:s}, {s:s}]",
            "msg", "Starting yuno",
            "msg", "Accept failed: not accepting, trying again", "__priority__", "ERROR", "errno", 12,
            "msg", "Playing yuno",  // said after the play of the services
            "msg", "Accepting again after a failed accept", "__priority__", "INFO",
            "msg", "Cannot start the read: the connection is dropped", "__priority__", "ERROR",
            "msg", "Cannot start the read: the connection is dropped", "__priority__", "ERROR",
            "msg", "Accept failed: not accepting, trying again", "__priority__", "ERROR", "errno", 12,
            "msg", "Accepting again after a failed accept", "__priority__", "INFO",
            "msg", "Cannot start the read: the connection is dropped", "__priority__", "ERROR",
            "msg", "Cannot start the read: the connection is dropped", "__priority__", "ERROR",
            "msg", "TEST: every start that failed was taken care of",
            "msg", "Exit to die",
            "msg", "Pausing yuno",
            "msg", "Yuno stopped, gobj end"
        ),
#endif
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
 *  An exit before the end of the test is a failure
 ***************************************************************************/
static void check_reached_end(void)
{
    if(!tcp_start_fails_reached_end) {
        printf("<-- %sTEST FAILED%s: %s, the yuno exited before the end of the test\n",
            On_Red BWhite, Color_Off, APP_NAME);
        fflush(stdout);
        _exit(1);
    }
}

/***************************************************************************
 *                      Main
 ***************************************************************************/
int main(int argc, char *argv[])
{
    atexit(check_reached_end);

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

    set_auto_kill_time(30);    // a crash-free hang must not hang the suite; the test takes ~2.5 s

    /*------------------------------------------------*
     *          Start yuneta
     *------------------------------------------------*/
    helper_quote2doublequote(fixed_config);
    helper_quote2doublequote(variable_config);
    yuneta_setup(
        NULL,       // persistent_attrs
        NULL,       // command_parser
        NULL,       // stats_parser
        NULL,       // authz_checker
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
