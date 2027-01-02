/****************************************************************************
 *          MAIN.C
 *
 *          Test: what a yuno says at its very end reaches its log file: what
 *          its cleaning function logs, and the report of the memory that is
 *          not free (print_track_mem()).
 *
 *          The entry point closes the files of the log handlers AFTER both.
 *          Up to 7.25.4 it closed them before, so a leak was said only in the
 *          console, and a yuno of an agent has none.
 *
 *          This test leaks a block on purpose and reads the file. It does not
 *          use the log capture of the harness: what it keeps is memory, and
 *          it would be in the report.
 *
 *          Copyright (c) 2027, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <yunetas.h>
#include "c_test_log_file_mode.h"

/***************************************************************************
 *                      Names
 ***************************************************************************/
#define APP_NAME        "test_yuno_log_file_mode_" "test2"
#define APP_DOC         "Test: the last thing a yuno says is in its log file"

#define APP_VERSION     "1.0.0"
#define APP_SUPPORT     "<support@artgins.com>"
#define APP_DATETIME    __DATE__ " " __TIME__

#define WORK_DIR        "/tmp/c_yuno_log_file_last"
#define DOMAIN_DIR      "test2"
#define OLD_LOG         WORK_DIR "/" DOMAIN_DIR "/logs/old.log"
#define NEW_LOG         WORK_DIR "/" DOMAIN_DIR "/logs/new.log"

#define FROM_CLEANING   "said by the cleaning function"
#define FROM_AUDIT      "print_track_mem(): system memory not free"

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
        'work_dir': '"WORK_DIR"',                                   \n\
        'domain_dir': '"DOMAIN_DIR"',                               \n\
        'console_log_handlers': {                                   \n\
            'to_new_file': {                                        \n\
                'handler_type': 'file',                             \n\
                'filename_mask': 'new.log'                          \n\
            },                                                      \n\
            'to_own_mode_file': {                                   \n\
                'handler_type': 'file',                             \n\
                'filename_mask': 'own_mode.log',                    \n\
                'rpermission': 436                                  \n\
            },                                                      \n\
            'to_old_file': {                                        \n\
                'handler_type': 'file',                             \n\
                'filename_mask': 'old.log'                          \n\
            }                                                       \n\
        },                                                          \n\
        'daemon_log_handlers': {                                    \n\
        }                                                           \n\
    },                                                              \n\
    'yuno': {                                                       \n\
        'launch_id': 1,                                             \n\
        'autoplay': true,                                           \n\
        'required_services': [],                                    \n\
        'public_services': [],                                      \n\
        'service_descriptor': {                                     \n\
        },                                                          \n\
        'trace_levels': {                                           \n\
        }                                                           \n\
    },                                                              \n\
    'services': [                                                   \n\
        {                                                           \n\
            'name': 'c_test_log_file_mode',                         \n\
            'gclass': 'C_TEST_LOG_FILE_MODE',                       \n\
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
PRIVATE void *leaked = NULL;     // the block that the cleaning function does not free

static int register_yuno_and_more(void)
{
    int result = 0;

    /*--------------------*
     *  Register gclass
     *--------------------*/
    result += register_c_test_log_file_mode();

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

    gobj_log_info(0, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INFO,
        "msg",          "%s", FROM_CLEANING,
        NULL
    );
    leaked = gbmem_malloc(100);
}

/***************************************************************************
 *  How many lines of the file have the text
 ***************************************************************************/
static int lines_with(const char *path, const char *text)
{
    FILE *file = fopen(path, "re");
    if(!file) {
        printf("%sERROR --> %s%s\n", On_Red BWhite, "cannot open " NEW_LOG, Color_Off);
        return -1;
    }
    int count = 0;
    char line[8*1024];
    while(fgets(line, sizeof(line), file)) {
        if(strstr(line, text)) {
            count++;
        }
    }
    fclose(file);
    return count;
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


    /*------------------------------------------------*
     *      To check memory loss
     *------------------------------------------------*/
    unsigned long memory_check_list[] = {0, 0}; // WARNING: the list ended with 0
    set_memory_check_list(memory_check_list);

    /*
     *  The logs of this run are its own, and one of them is there already,
     *  as a version up to 7.33.0 made it: 0664
     */
    rmrdir(WORK_DIR);
    mkrdir(WORK_DIR "/" DOMAIN_DIR "/logs", 02775);
    int fd = open(OLD_LOG, O_CREAT|O_WRONLY|O_CLOEXEC, 0664);
    if(fd < 0 || fchmod(fd, 0664) < 0) {
        printf("%sERROR --> %s%s\n", On_Red BWhite, "cannot make " OLD_LOG, Color_Off);
        result += -1;
    }
    if(fd >= 0) {
        close(fd);
    }

    /*
     *  A poll that never resumes must fail the test, not hang it
     */
    set_auto_kill_time(10);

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

    int ret = yuneta_entry_point(
        argc, argv,
        APP_NAME, APP_VERSION, APP_SUPPORT, APP_DOC, APP_DATETIME,
        fixed_config,
        variable_config,
        register_yuno_and_more,
        cleaning
    );
    if(ret != -1) {
        printf("%sERROR --> %s%s\n", On_Red BWhite,
            "a yuno that ends with memory not free must return -1", Color_Off);
        result += -1;
    }

    if(lines_with(NEW_LOG, FROM_CLEANING) != 1) {
        printf("%sERROR --> %s%s\n", On_Red BWhite,
            "what the cleaning function said is not in the log file", Color_Off);
        result += -1;
    }
#ifdef CONFIG_DEBUG_TRACK_MEMORY
    if(lines_with(NEW_LOG, FROM_AUDIT) != 1 || lines_with(NEW_LOG, "mem-not-free") != 1) {
        printf("%sERROR --> %s%s\n", On_Red BWhite,
            "the report of the memory not free is not in the log file", Color_Off);
        result += -1;
    }
    int errors_expected = 1;
#else
    int errors_expected = 0;
#endif
    if(lines_with(NEW_LOG, "ERROR: ") != errors_expected) {
        printf("%sERROR --> %s%s\n", On_Red BWhite, "the log file has other errors", Color_Off);
        result += -1;
    }

    GBMEM_FREE(leaked)
    rmrdir(WORK_DIR);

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
