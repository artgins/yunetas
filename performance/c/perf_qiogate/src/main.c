/****************************************************************************
 *          MAIN.C
 *
 *          Main of perf_qiogate
 *          Benchmark of a C_QIOGATE: a message queued, sent to its bottom
 *          side and acked (see c_perf_qiogate.c)
 *
 *          Every result is one line of JSON on stdout:
 *            {"bench": "perf_qiogate", "case": "<case>", "seconds": <s>,
 *             "cpu_seconds": <s>, "ops": <messages>, "us_per_op": <us>,
 *             "cpu_us_per_op": <us>, "batch": <n>}
 *          The first line says the version and the build. Another size,
 *          through a config file (small.json is the one ctest runs):
 *            perf_qiogate --config-file=small.json
 *          An ERROR in the log makes it exit -1.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <yunetas.h>
#include <yuneta_version.h>
#include <yuneta_config.h>
#include "c_perf_qiogate.h"
#include "c_perf_qsink.h"

/***************************************************************************
 *                      Names
 ***************************************************************************/
#define APP_NAME        "perf_qiogate"
#define APP_DOC         "Benchmark of C_QIOGATE: a message queued, sent and acked"

#define APP_VERSION     "1.0.0"
#define APP_SUPPORT     "<support@artgins.com>"
#define APP_DATETIME    __DATE__ " " __TIME__

#define USE_OWN_SYSTEM_MEMORY   FALSE
#define DEBUG_MEMORY            FALSE
#define MEM_MIN_BLOCK           0
#define MEM_MAX_BLOCK           0
#define MEM_SUPERBLOCK          0
#define MEM_MAX_SYSTEM_MEMORY   0

/***************************************************************************
 *                      Default config
 ***************************************************************************/
PRIVATE char fixed_config[]= "\
{                                                                   \n\
    'yuno': {                                                       \n\
        'yuno_role': '"APP_NAME"',                                  \n\
        'tags': ['performance', 'yunetas']                          \n\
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
            'name': 'perf_qiogate',                                 \n\
            'gclass': 'C_PERF_QIOGATE',                             \n\
            'default_service': true,                                \n\
            'autostart': true,                                      \n\
            'autoplay': false,                                      \n\
            'kw': {                                                 \n\
            },                                                      \n\
            'children': [                                           \n\
            ]                                                       \n\
        }                                                           \n\
    ]                                                               \n\
}                                                                   \n\
";

/***************************************************************************
 *  The ERRORs of the run
 ***************************************************************************/
PRIVATE int errors_logged = 0;

PRIVATE int counting_log_write(void *h, int priority, const char *bf, size_t len)
{
    if(priority <= LOG_ERR) {
        errors_logged++;
    }
    return 0;
}

/***************************************************************************
 *                      Register
 ***************************************************************************/
static int register_yuno_and_more(void)
{
    int result = 0;

    /*--------------------*
     *  Register gclass
     *--------------------*/
    result += register_c_perf_qiogate();
    result += register_c_perf_qsink();

#ifdef CONFIG_DEBUG_TRACK_MEMORY
    int track_memory = 1;
#else
    int track_memory = 0;
#endif
    printf("{\"bench\": \"%s\", \"yuneta_version\": \"%s\", \"track_memory\": %d}\n",
        APP_NAME, YUNETA_VERSION, track_memory
    );
    fflush(stdout);

    return result;
}

/***************************************************************************
 *                      Main
 ***************************************************************************/
int main(int argc, char *argv[])
{
    glog_init();

    gobj_log_add_handler("stdout", "stdout", LOG_OPT_UP_WARNING, 0);
    gobj_log_register_handler("counting", 0, counting_log_write, 0);
    gobj_log_add_handler("perf_counting", "counting", LOG_OPT_UP_ERROR, 0);

    /*------------------------------------------------*
     *      To check memory loss
     *------------------------------------------------*/
    unsigned long memory_check_list[] = {0, 0};
    set_memory_check_list(memory_check_list);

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
        MEM_MAX_SYSTEM_MEMORY,
        USE_OWN_SYSTEM_MEMORY,
        MEM_MIN_BLOCK,
        MEM_SUPERBLOCK
    );

    int result = yuneta_entry_point(
        argc, argv,
        APP_NAME, APP_VERSION, APP_SUPPORT, APP_DOC, APP_DATETIME,
        fixed_config,
        variable_config,
        register_yuno_and_more,
        NULL
    );

    if(get_cur_system_memory() != 0) {
        printf("{\"bench\": \"%s\", \"error\": \"system memory not free\"}\n", APP_NAME);
        print_track_mem();
        result = -1;
    }
    if(errors_logged > 0) {
        printf("{\"bench\": \"%s\", \"error\": \"%d errors logged\"}\n", APP_NAME, errors_logged);
        result = -1;
    }
    if(result < 0) {
        printf("{\"bench\": \"%s\", \"result\": \"FAILED\"}\n", APP_NAME);
    }
    return test_exit_code(result);
}
