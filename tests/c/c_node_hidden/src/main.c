/****************************************************************************
 *          MAIN.C
 *
 *          Main of test_c_node_hidden
 *          Tests that C_NODE answers a hidden column only to who may read it
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <yunetas.h>
#include "c_test_node_hidden.h"

/***************************************************************************
 *                      Names
 ***************************************************************************/
#define APP_NAME        "test_c_node_hidden"
#define APP_DOC         "Test who reads the hidden columns of a C_NODE"

#define APP_VERSION     "1.0.0"
#define APP_SUPPORT     "<support@artgins.com>"
#define APP_DATETIME    __DATE__ " " __TIME__

#define DEBUG_MEMORY            FALSE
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
            'name': 'test_node_hidden',                             \n\
            'gclass': 'C_TEST_NODE_HIDDEN',                         \n\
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

time_measure_t time_measure;

/***************************************************************************
 *  The users of this test and what each one may do. What C_AUTHZ does with
 *  roles, reduced to a table: the name of the permission, or nothing.
 *
 *      reader      read
 *      editor      read, update
 *      creator     read, update, create
 *      keeper      read, delete, create
 *      owner       every permission
 ***************************************************************************/
static BOOL test_authz_checker(hgobj gobj, const char *authz, json_t *kw, hgobj src)
{
    const char *username = kw_get_str(gobj, kw, "__username__", "", 0);
    BOOL allow = FALSE;

    if(strcmp(username, "reader")==0) {
        allow = (strcmp(authz, "read")==0)? TRUE: FALSE;
    } else if(strcmp(username, "editor")==0) {
        allow = (strcmp(authz, "read")==0 || strcmp(authz, "update")==0)? TRUE: FALSE;
    } else if(strcmp(username, "creator")==0) {
        allow = (strcmp(authz, "read")==0 || strcmp(authz, "update")==0 ||
            strcmp(authz, "create")==0)? TRUE: FALSE;
    } else if(strcmp(username, "keeper")==0) {
        allow = (strcmp(authz, "read")==0 || strcmp(authz, "delete")==0 ||
            strcmp(authz, "create")==0)? TRUE: FALSE;
    } else if(strcmp(username, "owner")==0) {
        allow = TRUE;
    }

    KW_DECREF(kw)
    return allow;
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
    result += register_c_test_node_hidden();

    /*------------------------------*
     *  Start test
     *------------------------------*/
    /*  Strict FIFO: every gobj_log_info the run emits, in order. Five
     *  "Creating topic": the schema declares `accounts` and the treedb adds
     *  its own four (__snaps__, __graphs__, __assets__, __icons__). A
     *  refusal of show_hidden logs nothing: it is the -403 of the answer.
     *  A filter on a hidden column is one warning each: 4 filters, to 2
     *  users, in 4 commands; then 5 filters by a path through a hook, to
     *  2 users, in 2 commands (children, jtree). The user without `read`
     *  adds none: its -403 comes before the filter is looked at.  */
    json_t *expected = json_pack("[{s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}]",
        "msg", "Starting yuno",
        "msg", "Creating __timeranger2__.json",
        "msg", "Creating TreeDB schema file",
        "msg", "Creating topic",
        "msg", "Creating topic",
        "msg", "Creating topic",
        "msg", "Creating topic",
        "msg", "Creating topic",
        "msg", "Playing yuno"
    );
    for(int i=0; i<4*2*4 + 5*2*2; i++) {
        json_array_append_new(expected,
            json_pack("{s:s}", "msg", "filter on a hidden column, refused"));
    }
    const char *last[] = {
        "Node already exists",      // import-db with overwrite: the five of the fixture
        "Node already exists",
        "Node already exists",
        "Node already exists",
        "Node already exists",
        "Node already exists",      // and of the file of export-db: them and the one imported
        "Node already exists",
        "Node already exists",
        "Node already exists",
        "Node already exists",
        "Node already exists",
        "All c_node hidden tests PASSED",
        "Exit to die",
        "Exit to die",
        "Pausing yuno",
        "Yuno stopped, gobj end",
        NULL
    };
    for(int i=0; last[i]; i++) {
        json_array_append_new(expected, json_pack("{s:s}", "msg", last[i]));
    }
    set_expected_results(
        APP_NAME,
        expected,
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

    /*------------------------------------------------*
     *          Start yuneta
     *------------------------------------------------*/
    helper_quote2doublequote(fixed_config);
    helper_quote2doublequote(variable_config);
    yuneta_setup(
        NULL,       // persistent_attrs
        NULL,       // command_parser
        NULL,       // stats_parser
        test_authz_checker,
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
