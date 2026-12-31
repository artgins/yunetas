/****************************************************************************
 *          MAIN_BROKER_NO_DB.C
 *
 *          C_MQTT_BROKER with mqtt_persistent_db false: refused at
 *          start-up with one critical log, and the broker does not play.
 *          See c_broker_no_db.c.
 *
 *          With the argument "not_open", mqtt_persistent_db is true and the
 *          database cannot be opened (there is a file in the place of its
 *          directory): one critical log too, and the same broker that does
 *          not play. Up to 7.45.0 it played without its database.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <fcntl.h>
#include <string.h>
#include <unistd.h>
#include <yunetas.h>
#include "test_work_dir.h"
#include <c_mqtt_broker.h>
#include <c_prot_mqtt2.h>
#include "c_broker_no_db.h"

/***************************************************************************
 *                      Names
 ***************************************************************************/
#define APP_NAME        "test_mqtt_" "broker_no_db"
#define APP_DOC         "C_MQTT_BROKER with mqtt_persistent_db false"

#define APP_VERSION     "1.0.0"
#define APP_SUPPORT     "<support@artgins.com>"
#define APP_DATETIME    __DATE__ " " __TIME__

#define MEM_MAX_BLOCK           0
#define MEM_MAX_SYSTEM_MEMORY   0

#define WORK_DIR        "@WORK_DIR@"   // placeholder: the dir of this run (test_work_dir.c)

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
        'work_dir': '"WORK_DIR"',                                   \n\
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
        'realm_owner': 'test',                                      \n\
        'realm_id':    'test',                                      \n\
        'trace_levels': {                                           \n\
        }                                                           \n\
    },                                                              \n\
    'services': [                                                   \n\
        {                                                           \n\
            'name': 'mqtt_broker',                                  \n\
            'gclass': 'C_MQTT_BROKER',                              \n\
            'default_service': false,                               \n\
            'autostart': true,                                      \n\
            'autoplay': true,                                       \n\
            'kw': {                                                 \n\
                'mqtt_persistent_db': false,                        \n\
                'on_critical_error': 0                              \n\
            }                                                       \n\
        },                                                          \n\
        {                                                           \n\
            'name': 'c_broker_no_db',                               \n\
            'gclass': 'C_BROKER_NO_DB',                             \n\
            'default_service': true,                                \n\
            'autostart': true,                                      \n\
            'autoplay': false,                                      \n\
            'kw': {                                                 \n\
            }                                                       \n\
        }                                                           \n\
    ]                                                               \n\
}                                                                   \n\
";
PRIVATE char variable_config_run[sizeof(variable_config) + PATH_MAX]; // WORK_DIR replaced by the dir of this run

/***************************************************************************
 *  Authz checker: allow everything in the self-contained test
 ***************************************************************************/
PRIVATE BOOL test_authz_checker(hgobj gobj, const char *authz, json_t *kw, hgobj src)
{
    KW_DECREF(kw)
    return TRUE;
}

PRIVATE BOOL not_open = FALSE;      // the argument "not_open"

/***************************************************************************
 *  A file in the place of the directory of the database
 ***************************************************************************/
PRIVATE int block_the_database(void)
{
    char dir[PATH_MAX];
    char path[PATH_MAX];
    build_path(dir, sizeof(dir), test_work_dir(), "store", APP_NAME, NULL);
    build_path(path, sizeof(path), dir, "treedb_mqtt_broker", NULL);
    if(mkrdir(dir, 02770) < 0) {
        return -1;  // Error already logged
    }
    int fd = open(path, O_CREAT|O_WRONLY, 0660);
    if(fd < 0) {
        gobj_log_error(0, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "TEST: cannot make the file",
            "path",         "%s", path,
            NULL
        );
        return -1;
    }
    close(fd);
    return 0;
}

time_measure_t time_measure;

/***************************************************************************
 *  HACK: runs on yunetas environment BEFORE creating the yuno
 ***************************************************************************/
int result = 0;

static int register_yuno_and_more(void)
{
    int res = 0;

    /*--------------------*
     *  Register gclasses
     *--------------------*/
    res += register_c_mqtt_broker();
    res += register_c_prot_mqtt2();
    res += register_c_broker_no_db();

    /*------------------------------------------------*
     *  Suppress noisy traces
     *------------------------------------------------*/
    gobj_set_gclass_no_trace(gclass_find_by_name(C_TIMER0), "machine", TRUE);
    gobj_set_gclass_no_trace(gclass_find_by_name(C_TIMER),  "machine", TRUE);
    gobj_set_global_no_trace("timer_periodic", TRUE);

    /*------------------------------------------------*
     *  Safety: kill the yuno after 10 s if stuck
     *------------------------------------------------*/
    set_auto_kill_time(10);

    /*------------------------------*
     *  Capture only errors
     *------------------------------*/
    if(not_open) {
        res += block_the_database();
    }
    set_expected_results(
        APP_NAME,
        not_open? json_pack("[{s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}]",
            // This yuno has no service authz and no __input_side__
            "msg", "service NOT FOUND",
            "msg", "publisher NULL",
            "msg", "service NOT FOUND",
            // The tranger of the database
            "msg", "Not a directory: the path exists and is not a directory",
            "msg", "Cannot create directory",
            "msg", "Cannot load json, file not exist",
            "msg", "Cannot create __timeranger2__.json",
            "msg", "tranger client NULL",
            "msg", APP_NAME ": cannot open treedb 'treedb_mqtt_broker': its tranger could not be created (see the log)",
            "msg", "The database of the broker cannot be opened: the broker does not play"
        ) : json_pack("[{s:s}]",
            "msg", "mqtt_persistent_db false is not supported: the broker keeps its clients, sessions and retained messages in its treedb"
        ),
        NULL,           // no JSON comparison
        NULL,           // no ignore_keys
        TRUE            // verbose
    );

    MT_START_TIME(time_measure)

    return res;
}

/***************************************************************************
 *  HACK: runs on yunetas environment BEFORE destroying the yuno
 ***************************************************************************/
static void cleaning(void)
{
    MT_INCREMENT_COUNT(time_measure, 1)
    MT_PRINT_TIME(time_measure, APP_NAME)

    result += test_json(NULL);  // check captured error log
}

/***************************************************************************
 *                      Main
 ***************************************************************************/
int main(int argc, char *argv[])
{
    /*  The argument is of the test, not of its yuno  */
    not_open = argc > 1 && strcmp(argv[1], "not_open") == 0;
    argc = 1;

    /*------------------------------*
     *  Init logger
     *------------------------------*/
    glog_init();

    gobj_log_add_handler("stdout", "stdout", LOG_OPT_ALL, 0);

    /*
     *  Capture WARNING+ logs for test verification.
     *  Any unexpected error log will fail the test.
     */
    gobj_log_register_handler(
        "testing",          // handler_name
        0,                  // close_fn
        capture_log_write,  // write_fn
        0                   // fwrite_fn
    );
    gobj_log_add_handler("test_capture", "testing", LOG_OPT_UP_WARNING, 0);

    /*------------------------------------------------*
     *  Fresh work_dir every run
     *------------------------------------------------*/
    if(!test_work_dir_create("test_mqtt_broker_no_db")) {
        return -1;  // Error already said
    }
    if(test_work_dir_config(variable_config_run, sizeof(variable_config_run), variable_config, WORK_DIR) < 0) {
        test_work_dir_remove();
        return -1;  // Error already said
    }

    /*------------------------------------------------*
     *      Memory leak check
     *------------------------------------------------*/
    unsigned long memory_check_list[] = {0, 0};
    set_memory_check_list(memory_check_list);

    /*------------------------------------------------*
     *          Start yuneta
     *------------------------------------------------*/
    if(not_open) {
        char *value = strstr(variable_config_run, "'mqtt_persistent_db': false");
        memcpy(value + strlen("'mqtt_persistent_db': "), "true ", strlen("true "));
    }
    helper_quote2doublequote(fixed_config);
    helper_quote2doublequote(variable_config_run);
    yuneta_setup(
        NULL,       // persistent_attrs
        NULL,       // command_parser
        NULL,       // stats_parser
        test_authz_checker, // authz_checker: allow all in self-contained test
        NULL,       // authentication_parser
        MEM_MAX_BLOCK,
        MEM_MAX_SYSTEM_MEMORY
    );

    result += yuneta_entry_point(
        argc, argv,
        APP_NAME, APP_VERSION, APP_SUPPORT, APP_DOC, APP_DATETIME,
        fixed_config,
        variable_config_run,
        register_yuno_and_more,
        cleaning
    );

    test_work_dir_remove();

    if(get_cur_system_memory() != 0) {
        printf("%sERROR --> %s%s\n", On_Red BWhite, "system memory not free", Color_Off);
        print_track_mem();
        result += -1;
    }

    if(result < 0) {
        printf("<-- %sTEST FAILED%s: %s\n", On_Red BWhite, Color_Off, APP_NAME);
    }
    return test_exit_code(result);
}
