/****************************************************************************
 *          MAIN.C
 *
 *          The protocol gobjs and the gates driven by hand on a fake bottom:
 *          a connection closed inside what its own gobj writes or
 *          publishes. See c_closed_inside.c.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <yunetas.h>
#ifdef CONFIG_MODULE_MBUS
#include <c_prot_mbus_m.h>
#endif
#ifdef CONFIG_MODULE_MODBUS
#include <c_prot_modbus_m.h>
#endif
#include "c_fake_bottom.h"
#include "c_closed_inside.h"

/***************************************************************************
 *                      Names
 ***************************************************************************/
#define APP_NAME        "test_closed_inside"
#define APP_DOC         "A connection closed inside what its own gobj writes or publishes"

#define APP_VERSION     "1.0.0"
#define APP_SUPPORT     "<support@artgins.com>"
#define APP_DATETIME    __DATE__ " " __TIME__

#define MEM_MAX_BLOCK           0
#define MEM_MAX_SYSTEM_MEMORY   0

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
        'work_dir': '/tmp',                                         \n\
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
            'name': 'c_closed_inside',                              \n\
            'gclass': 'C_CLOSED_INSIDE',                            \n\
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
 *  Authz checker: allow everything in the self-contained test
 ***************************************************************************/
PRIVATE BOOL test_authz_checker(hgobj gobj, const char *authz, json_t *kw, hgobj src)
{
    KW_DECREF(kw)
    return TRUE;
}

/***************************************************************************
 *  The authentication of the test: the jwt "refused" is refused
 ***************************************************************************/
PRIVATE json_t *test_authentication_parser(hgobj gobj_service, json_t *kw, hgobj src)
{
    BOOL refused = strcmp(kw_get_str(gobj_service, kw, "jwt", "", 0), "refused")==0;
    KW_DECREF(kw)
    if(refused) {
        return json_pack("{s:i, s:s}",
            "result", -1,
            "comment", "test authentication: refused"
        );
    }
    gobj_write_str_attr(src, "__username__", "tester");
    return json_pack("{s:i, s:s, s:s, s:{s:[]}}",
        "result", 0,
        "comment", "test authentication",
        "username", "tester",
        "services_roles",
            "c_closed_inside"
    );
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
#ifdef CONFIG_MODULE_MBUS
    res += register_c_prot_mbus_m();
#endif
#ifdef CONFIG_MODULE_MODBUS
    res += register_c_prot_modbus_m();
#endif
    res += register_c_fake_bottom();
    res += register_c_closed_inside();

    /*------------------------------------------------*
     *  Suppress noisy traces
     *------------------------------------------------*/
    gobj_set_gclass_no_trace(gclass_find_by_name(C_TIMER0), "machine", TRUE);
    gobj_set_gclass_no_trace(gclass_find_by_name(C_TIMER),  "machine", TRUE);
    gobj_set_global_no_trace("timer_periodic", TRUE);

    /*------------------------------------------------*
     *  Safety: kill the yuno after 20 s if stuck
     *------------------------------------------------*/
    set_auto_kill_time(20);

    /*------------------------------------------------*
     *  The warnings of the cases that have one, in
     *  order: 4, 5, 6, 9, 12, and 9 again. No error:
     *  a timer left running raises one.
     *------------------------------------------------*/
    set_expected_results(
        APP_NAME,
#ifdef CONFIG_MODULE_MBUS
        json_pack("[{s:s,s:s}, {s:s,s:s}, {s:s,s:s}, {s:s,s:s}, {s:s,s:s}, {s:s,s:s}]",
#else
        json_pack("[{s:s,s:s}, {s:s,s:s}, {s:s,s:s}, {s:s,s:s}, {s:s,s:s}]",
#endif
            "__priority__", "WARNING",
                "msg", "HTTP headers larger than their limit, message refused",
            "__priority__", "WARNING",
                "msg", "EV_ON_OPEN_ERROR: cannot open connection",
            "__priority__", "WARNING",
                "msg", "EV_ON_OPEN_ERROR: cannot open connection",
            "__priority__", "WARNING",
                "msg", "👤BFF request rejected",
#ifdef CONFIG_MODULE_MBUS
            "__priority__", "WARNING",
                "msg", "M-Bus operation failed",
#endif
            "__priority__", "WARNING",
                "msg", "👤BFF request rejected"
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
     *      Memory leak check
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
        test_authz_checker, // authz_checker: allow all in self-contained test
        test_authentication_parser,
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
