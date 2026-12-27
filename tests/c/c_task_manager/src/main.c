/****************************************************************************
 *          MAIN.C
 *
 *          Main of test_c_task_manager
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <yunetas.h>
#include "c_test_task_worker.h"
#include "c_test_tasks.h"

/***************************************************************************
 *                      Names
 ***************************************************************************/
#define APP_NAME        "test_c_task_manager"
#define APP_DOC         "Test C_TASK_MANAGER: kinds, steps, turns, after_group, create-tasks, unique_by, questions, stops, failures, the store and the resume"

#define APP_VERSION     "1.0.0"
#define APP_SUPPORT     "<support@artgins.com>"
#define APP_DATETIME    __DATE__ " " __TIME__

#define MEM_MAX_BLOCK           0       // use default
#define MEM_MAX_SYSTEM_MEMORY   0       // use default

#define STORE_PATH      "/tmp/test_c_task_manager"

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
        'timeout_periodic': 100,                                    \n\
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
            'name': 'tasks',                                        \n\
            'gclass': 'C_TASK_MANAGER',                             \n\
            'as_service': true,                                     \n\
            'autostart': true,                                      \n\
            'autoplay': true,                                       \n\
            'kw': {                                                 \n\
                'tranger_path': '" STORE_PATH "',                   \n\
                'kinds': {                                          \n\
                    'steps': {'gobj_jobs': 'test_tasks', 'build_jobs': 'build_jobs', 'worker_gclass': 'C_TEST_TASK_WORKER'},\n\
                    'turns': {'gobj_jobs': 'test_tasks', 'build_jobs': 'build_jobs', 'worker_gclass': 'C_TEST_TASK_WORKER'},\n\
                    'group': {'gobj_jobs': 'test_tasks', 'build_jobs': 'build_jobs', 'worker_gclass': 'C_TEST_TASK_WORKER'},\n\
                    'group_long': {'gobj_jobs': 'test_tasks', 'build_jobs': 'build_jobs', 'worker_gclass': 'C_TEST_TASK_WORKER'},\n\
                    'ask': {'gobj_jobs': 'test_tasks', 'build_jobs': 'build_jobs', 'worker_gclass': 'C_TEST_TASK_WORKER'},\n\
                    'soft': {'gobj_jobs': 'test_tasks', 'build_jobs': 'build_jobs', 'worker_gclass': 'C_TEST_TASK_WORKER'},\n\
                    'solo_turn': {'gobj_jobs': 'test_tasks', 'build_jobs': 'build_jobs', 'worker_gclass': 'C_TEST_TASK_WORKER'},\n\
                    'fail': {'gobj_jobs': 'test_tasks', 'build_jobs': 'build_jobs', 'worker_gclass': 'C_TEST_TASK_WORKER'},\n\
                    'slow': {'gobj_jobs': 'test_tasks', 'build_jobs': 'build_jobs', 'worker_gclass': 'C_TEST_TASK_WORKER'},\n\
                    'bad_build': {'gobj_jobs': 'test_tasks', 'build_jobs': 'stop_build', 'worker_gclass': 'C_TEST_TASK_WORKER'},\n\
                    'unique': {'gobj_jobs': 'test_tasks', 'build_jobs': 'build_jobs', 'worker_gclass': 'C_TEST_TASK_WORKER', 'unique_by': ['node']},\n\
                    'plan': {'gobj_jobs': 'test_tasks', 'build_jobs': 'build_plan', 'worker_gclass': 'C_TEST_TASK_WORKER'},\n\
                    'resume': {'gobj_jobs': 'test_tasks', 'build_jobs': 'build_jobs', 'worker_gclass': 'C_TEST_TASK_WORKER'}\n\
                }                                                   \n\
            }                                                       \n\
        },                                                          \n\
        {                                                           \n\
            'name': 'test_tasks',                                   \n\
            'gclass': 'C_TEST_TASKS',                               \n\
            'default_service': true,                                \n\
            'autostart': true,                                      \n\
            'autoplay': false,                                      \n\
            'kw': {                                                 \n\
            }                                                       \n\
        }                                                           \n\
    ]                                                               \n\
}                                                                   \n\
";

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
    result += register_c_test_task_worker();
    result += register_c_test_tasks();

    /*--------------------------*
     *  Check all gclass' FSM
     *  (the core ones are registered by yuneta_entry_point())
     *--------------------------*/
    json_t *jn_gclasses = gclass_gclass_register();
    int idx; json_t *jn_gclass;
    json_array_foreach(jn_gclasses, idx, jn_gclass) {
        const char *gclass_name = kw_get_str(0, jn_gclass, "gclass", "", KW_REQUIRED);
        hgclass gclass = gclass_find_by_name(gclass_name);
        result += gclass_check_fsm(gclass);
    }
    json_decref(jn_gclasses);

    /*------------------------------------------------*
     *          Traces
     *------------------------------------------------*/
    // Avoid timer trace, too much information
    gobj_set_gclass_no_trace(gclass_find_by_name(C_TIMER0), "machine", TRUE);
    gobj_set_global_no_trace("timer_periodic", TRUE);
    gobj_set_global_no_trace("timer", TRUE);

    // Samples of traces
    // gobj_set_gobj_trace(0, "machine", TRUE, 0);
    // gobj_set_gobj_trace(0, "ev_kw", TRUE, 0);
    // gobj_set_gobj_trace(0, "create_delete", TRUE, 0);

    /*------------------------------*
     *  Start test
     *------------------------------*/
    set_expected_results( // Check that no logs happen
        APP_NAME, // test name
        json_pack("[{s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s},"
                  " {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s},"
                  " {s:s}, {s:s}, {s:s}]", // errors_list
            "msg", "Starting yuno",
            "msg", "Playing yuno",
            "msg", "Creating __timeranger2__.json",     // the store of the tasks, new
            "msg", "Creating topic",
            "msg", "service NOT FOUND",         // add-task-kind from outside: no C_AUTHZ, refused
            "msg", "No gclass authz found",
            "msg", "case A ok",
            "msg", "case B ok",
            "msg", "case C ok",
            "msg", "case D ok",
            "msg", "case E ok",
            "msg", "case F ok",
            "msg", "case G ok",
            "msg", "The kind of a live task is not registered: the task ends failed",
            "msg", "case H ok",
            "msg", "case I ok",
            "msg", "case J ok",
            "msg", "case K ok",
            "msg", "case L ok",
            "msg", "case M ok",
            "msg", "case N ok",
            "msg", "case O ok",
            "msg", "case P ok",
            "msg", "case Q ok",
            "msg", "case R ok",
            "msg", "case S ok",
            "msg", "Exit to die",
            "msg", "Pausing yuno",
            "msg", "Yuno stopped, gobj end"
        ),
        NULL,   // expected, NULL: we want to check only the logs
        NULL,   // ignore_keys
        1       // verbose
    );

    return result;
}

/***************************************************************************
 *  HACK This function is executed on yunetas environment (mem, log, paths)
 *  BEFORE creating the yuno
 ***************************************************************************/
static void cleaning(void)
{
    result += test_json(NULL);  // NULL: we want to check only the logs
}

/***************************************************************************
 *                      Main
 ***************************************************************************/
int main(int argc, char *argv[])
{
    /*------------------------------*
     *  Capture the logger output
     *------------------------------*/
    rmrdir(STORE_PATH);     // the store of a run before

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

    rmrdir(STORE_PATH);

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
