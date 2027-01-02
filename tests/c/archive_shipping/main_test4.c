/****************************************************************************
 *          MAIN.C
 *
 *          Test: copy_sender with a keeper that fails, and copy_keeper with a
 *          node that fails. The other side is written by hand, with no link
 *          See c_test4.c
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <unistd.h>
#include <yunetas.h>
#include "c_test4.h"
#include "c_archive_sender.h"
#include "c_copy_sender.h"
#include "c_archive_keeper.h"
#include "c_copy_keeper.h"
#include "c_copy_tester.h"

/***************************************************************************
 *                      Names
 ***************************************************************************/
#define APP_NAME        "test_archive_shipping4"
#define APP_DOC         "Test copy_sender and copy_keeper, with the other side written by hand"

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
        'timeout_loop_blocked': 0,                                  \n\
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
            'name': 'c_test4',                                      \n\
            'gclass': 'C_TEST4',                                    \n\
            'default_service': true,                                \n\
            'autostart': true,                                      \n\
            'autoplay': false                                       \n\
        },                                                          \n\
        {                                                           \n\
            'name': '__copy_side__',                                \n\
            'gclass': 'C_HAND_GATE',                                \n\
            'autostart': false,                                     \n\
            'autoplay': false                                       \n\
        },                                                          \n\
        {                                                           \n\
            'name': '__input_side__',                               \n\
            'gclass': 'C_HAND_GATE',                                \n\
            'autostart': false,                                     \n\
            'autoplay': false                                       \n\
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
    result += register_c_test4();
    result += register_c_hand_gate();
    result += register_c_archive_sender();
    result += register_c_copy_sender();
    result += register_c_archive_keeper();
    result += register_c_copy_keeper();
    result += register_c_copy_tester();

    /*------------------------------------------------*
     *          Traces
     *------------------------------------------------*/
    // Avoid timer trace, too much information
    gobj_set_gclass_no_trace(gclass_find_by_name(C_TIMER0), "machine", TRUE);
    gobj_set_gclass_no_trace(gclass_find_by_name(C_TIMER), "machine", TRUE);
    gobj_set_global_no_trace("timer_periodic", TRUE);

        
    // Samples of global traces
    gobj_set_gobj_trace(0, "create_delete", TRUE, 0);
    gobj_set_gobj_trace(0, "start_stop", TRUE, 0);
    // gobj_set_gobj_trace(0, "machine", TRUE, 0);
    // gobj_set_gobj_trace(0, "liburing", TRUE, 0);

    /*------------------------------*
     *  Start test
     *------------------------------*/
    json_t *errors_list = json_pack("[{s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}]",
        "msg", "A directory of copies is not there: its copies are NOT sent until it is",
        "msg", "A directory of copies of the configuration is not good: its copies are NOT sent",
        "msg", "A directory of copies of the configuration is not good: its copies are NOT sent",
        "msg", "A directory of copies of the configuration is not good: its copies are NOT sent",
        "msg", "A directory of the configuration is not good: it is NOT sent",
        "msg", "Two sources of copies with the same name: the second one is NOT sent. A prefix in copy_directories makes them different",     // files
        "msg", "The name of a store is not good for the keeper: its copies are NOT sent",
        "msg", "Two sources of copies with the same name: the second one is NOT sent. A prefix in copy_directories makes them different",     // db
        "msg", "Alert: somebody has to look at it",     // copy_not_shipped db
        "msg", "Alert: somebody has to look at it",     // copy_not_shipped one.db
        "msg", "Alert: somebody has to look at it",     // copy_not_shipped two.db
        "msg", "Alert: somebody has to look at it",     // copy_not_shipped db
        "msg", "A copy cannot go to the keeper: it is tried again later",     // the keeper does not answer
        "msg", "A copy cannot go to the keeper: it is tried again later",     // the keeper does not know the copies
        "msg", "A copy cannot go to the keeper: it is tried again later",     // the keeper refused it: a long text
        "msg", "A copy cannot go to the keeper: it is tried again later",     // the keeper refused it: no
        "msg", "Alert: somebody has to look at it",     // copy_not_shipped other
        "msg", "Alert: somebody has to look at it",     // copy_not_shipped other
        "msg", "Alert: somebody has to look at it",     // copy_not_shipped files
        "msg", "Alert: somebody has to look at it",     // copy_not_shipped other
        "msg", "A copy cannot go to the keeper: it is tried again later",     // the keeper does not answer
        "msg", "A directory of copies of the configuration is not good: its copies are NOT sent",
        "msg", "A directory of copies of the configuration is not good: its copies are NOT sent",
        "msg", "A directory of copies of the configuration is not good: its copies are NOT sent",
        "msg", "A directory of the configuration is not good: it is NOT sent",
        "msg", "Two sources of copies with the same name: the second one is NOT sent. A prefix in copy_directories makes them different",     // files
        "msg", "The name of a store is not good for the keeper: its copies are NOT sent",
        "msg", "A directory of this keeper was not there, and now it is there and empty. If this is not the first start, is its disk mounted?",
        "msg", "The directories of the batches, of the copies and of the replicas must be different ones: NOTHING received",
        "msg", "The directories of the batches, of the copies and of the replicas must be different ones: NOTHING received",
        "msg", "A directory of this keeper was not there, and now it is there and empty. If this is not the first start, is its disk mounted?",
        "msg", "A directory of this keeper was not there, and now it is there and empty. If this is not the first start, is its disk mounted?",
        "msg", "The directories of the batches, of the copies and of the replicas cannot be one inside another: NOTHING received",
        "msg", "The directories of the batches, of the copies and of the replicas cannot be one inside another: NOTHING received",
        "msg", "copies_directory must be an absolute path: NO copy is kept",
        "msg", "Copy refused",     // the keeper is not playing
        "msg", "Copy refused",     // its name is not <name>/<copy_id>
        "msg", "Copy refused",     // a part of a copy that nobody began
        "msg", "Copy refused",     // its node has too many sources
        "msg", "Alert: somebody has to look at it",     // copies_disk_low n/a
        "msg", "Copy refused",     // no room in the disk of the copies
        "msg", "Alert: somebody has to look at it",     // copies_disk_low n/a
        "msg", "Copy refused",     // its directory cannot be made
        "msg", "Alert: somebody has to look at it",     // copy_damaged n/b/1600
        "msg", "A file of a kept copy is damaged",
        "msg", "A file of a kept copy is damaged",
        "msg", "Alert: somebody has to look at it",     // copy_damaged n/b/1500
        "msg", "Cannot read a directory of the copies",
        "msg", "Cannot read a directory of the copies",
        "msg", "Cannot read a directory of the copies",
        "msg", "Cannot read a directory of the copies",
        "msg", "Cannot read a directory of the copies of a node",
        "msg", "Cannot read a directory of the copies of a node",
        "msg", "Cannot read a directory of the copies of a node",
        "msg", "Cannot read a directory of the copies of a node",
        "msg", "Alert: somebody has to look at it",     // copy_damaged m/c/1600
        "msg", "Cannot read a directory of the copies",
        "msg", "Cannot read a directory of the copies of a node",
        "msg", "Cannot read a directory of the copies of a node",
        "msg", "Cannot read a directory of the copies of a node",       // check-copy
        "msg", "Cannot read a directory of the copies of a node",       // delete-copy
        "msg", "Copy refused"      // another copy with its name is here
    );
    if(geteuid() != 0) {
        /*
         *  Files that this user cannot read: root reads any file
         */
        static const char *not_read[] = {
            "Alert: somebody has to look at it",        // copy_damaged m/c/1600
            "Cannot read a directory of the copies of a node",
            "Cannot read a directory of the copies of a node"
        };
        for(size_t i = 0; i < ARRAY_SIZE(not_read); i++) {
            json_array_insert_new(errors_list, json_array_size(errors_list) - 1, json_pack("{s:s}", "msg", not_read[i]));
        }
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
