/****************************************************************************
 *          MAIN_TEST.C
 *
 *          Test: program_runner runs an external program as a yuno
 *
 *          Tasks
 *          - A tool refused with other bytes, installed with its own
 *          - Parameters set as text and as json, refused when unknown
 *          - A run that ends by itself, one stopped by a pause (SIGTERM),
 *            one that ignores the SIGTERM (SIGKILL after stop_grace)
 *          - keep_runs, a play with the tool removed, and a run of a
 *            previous life killed at the next start
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <yunetas.h>
#include "c_program_runner.h"
#include "c_test_program_runner.h"

/***************************************************************************
 *                      Names
 ***************************************************************************/
#define APP_NAME        "test_program_runner"
#define APP_DOC         "Test program_runner"

#define APP_VERSION     "1.0.0"
#define APP_SUPPORT     "<support@artgins.com>"
#define APP_DATETIME    __DATE__ " " __TIME__

/***************************************************************************
 *                      Default config
 ***************************************************************************/
#define DEBUG_MEMORY            false
#define MEM_MAX_BLOCK           0       // use default
#define MEM_MAX_SYSTEM_MEMORY   0       // use default

PRIVATE char fixed_config[]= "\
{                                                                   \n\
    'yuno': {                                                       \n\
        'yuno_role': '"APP_NAME"',                                  \n\
        'tags': ['test', 'yunetas']                                 \n\
    }                                                               \n\
}                                                                   \n\
";

/*
 *  The root of the yuno under the tests directory: the store of the
 *  runner goes there, and not to /yuneta/store
 */
PRIVATE char variable_config_fmt[]= "\
{                                                                   \n\
    'environment': {                                                \n\
        'work_dir': '%s',                                           \n\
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
            'name': 'c_test',                                       \n\
            'gclass': 'C_TEST_PROGRAM_RUNNER',                      \n\
            'default_service': true,                                \n\
            'autostart': true,                                      \n\
            'autoplay': false                                       \n\
        }                                                           \n\
    ]                                                               \n\
}                                                                   \n\
";
PRIVATE char variable_config[sizeof(variable_config_fmt) + PATH_MAX];

/***************************************************************************
 *                      Register
 ***************************************************************************/
PRIVATE int result = 0;
PRIVATE time_measure_t time_measure;

const char *test_store = "test_program_runner";
BOOL test_with_keys = FALSE;

static int register_yuno_and_more(void)
{
    /*--------------------*
     *  Register gclass
     *--------------------*/
    register_c_program_runner();
    register_c_test_program_runner();

    // gobj_set_gclass_trace(gclass_find_by_name(C_PROGRAM_RUNNER), "runs", TRUE);
    // gobj_set_gclass_trace(gclass_find_by_name(C_PROGRAM_RUNNER), "output", TRUE);
    // gobj_set_global_trace("machine", TRUE);

    /*------------------------------------------------*
     *  The logs of the test, in order
     *------------------------------------------------*/
    json_t *errors_list = json_pack("[{s:s},{s:s},{s:s},{s:s},{s:s},{s:s},{s:s},{s:s},{s:s},{s:s},{s:s},{s:s},{s:s},{s:s},{s:s},{s:s},{s:s},{s:s},{s:s},{s:s},{s:s},{s:s},{s:s},{s:s},{s:s},{s:s},{s:s},{s:s},{s:s},{s:s},{s:s}]",
        "msg", "Starting yuno",
        "msg", "Playing yuno",
        /*  the store of the tools  */
        "msg", "Creating __timeranger2__.json",
        "msg", "Creating TreeDB schema file",
        "msg", "Creating topic",
        "msg", "Creating topic",
        "msg", "Creating topic",
        "msg", "Creating topic",
        "msg", "Creating topic",
        /*  0. the tool  */
        "msg", "tool installed",
        /*  an argument that starts with '-': the run does not start  */
        "msg", "the run cannot start",
        /*  1. a run that ends by itself  */
        "msg", "run started",
        "msg", "run ended",
        /*  2. a run until a pause  */
        "msg", "run started",
        "msg", "run ended",
        /*  3. a program that writes other bytes, and over output_max_size  */
        "msg", "run started",
        "msg", "the output of the run is over output_max_size: the rest is not kept on disk",
        "msg", "run ended",
        /*  4. a program that leaves a child with its pipes  */
        "msg", "run started",
        "msg", "run ended",
        /*  5. a program that ignores the SIGTERM  */
        "msg", "run started",
        "msg", "the program did not end in stop_grace: its group killed",
        "msg", "run ended",
        /*  6. the archive of the tool changed: a play fails  */
        "msg", test_with_keys?
            "Cannot read the file, it is encrypted and it cannot be decrypted" :
            "The bytes of the file are not the ones of its asset",
        "msg", "the run cannot start",
        /*  7. the tool removed: a play fails  */
        "msg", "tool removed",
        "msg", "the run cannot start",
        /*  8. a run of a previous life  */
        "msg", "a run of a previous life was still alive: its group killed",
        "msg", "Exit to die",
        "msg", "Pausing yuno",
        "msg", "Yuno stopped, gobj end"
    );

    if(geteuid() != 0) {
        /*  0. its archive again, and the one of the store cannot be read  */
        size_t idx; json_t *jn_log;
        json_array_foreach(errors_list, idx, jn_log) {
            if(strcmp(json_string_value(json_object_get(jn_log, "msg")), "tool installed") == 0) {
                json_array_insert_new(errors_list, idx + 1,
                    json_pack("{s:s}", "msg", "Cannot open file")
                );
                break;
            }
        }
    }
    if(test_with_keys) {
        /*  the store is new, and it gets its keys as it starts  */
        json_array_insert_new(errors_list, 3,
            json_pack("{s:s}", "msg", "An SDK older than this cannot open the store from now on")
        );
    }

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
     *  The root, under the tests
     *------------------------------*/
    if(argc > 1 && strcmp(argv[1], "encrypted") == 0) {
        test_with_keys = TRUE;
        test_store = "test_program_runner_encrypted";
        argc = 1;       // it is not an argument of a yuno
        argv[1] = NULL;
    }
    char root[PATH_MAX];
    snprintf(root, sizeof(root), "%s/tests_yuneta/%s/root", getenv("HOME"), test_store);
    snprintf(variable_config, sizeof(variable_config), variable_config_fmt, root);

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

    /*
     *  A step that never ends must fail the test, not hang it
     */
    set_auto_kill_time(90);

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
