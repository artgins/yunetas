/****************************************************************************
 *          MAIN_YCOMMAND.C
 *          ycommand main
 *
 *          Yuneta Statistics
 *
 *          Copyright (c) 2016 Niyamaka.
 *          Copyright (c) 2025-2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <unistd.h>

#include <argp-standalone.h>
#include <yunetas.h>
#include <c_editline.h>
#include "c_ycommand.h"

/***************************************************************************
 *              Structures
 ***************************************************************************/
/*
 *  Used by main to communicate with parse_opt.
 */
#define MIN_ARGS 0
#define MAX_ARGS 128
struct arguments
{
    char *args[MAX_ARGS+1];     /* positional args */
    int arg_count;              /* number of positional args collected */

    int print_role;
    char *url;
    char *client_id;
    char *yuno_role;
    char *yuno_name;
    char *yuno_service;
    char *command;
    int wait;

    char *issuer;
    char *token_endpoint;
    char *end_session_endpoint;
    char *user_id;
    char *user_passw;
    char *jwt;
    char *jwt_env;
    char *editor;

    int ssl_use_system_ca;
    char *ssl_trusted_certificate;
    char *ssl_server_name;
    int ssl_allow_insecure_client;

    int verbose;                /* verbose */
    int print;
    int print_version;
    int print_yuneta_version;
    int interactive;
    int print_with_metadata;
};

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
static error_t parse_opt (int key, char *arg, struct argp_state *state);

/***************************************************************************
 *                      Names
 ***************************************************************************/
#define APP_NAME        "ycommand"
#define APP_DOC         "Yuneta Command"

#define APP_VERSION     YUNETA_VERSION
#define APP_DATETIME    __DATE__ " " __TIME__
#define APP_SUPPORT     "<support at artgins.com>"

#define USE_OWN_SYSTEM_MEMORY   FALSE
#define MEM_MIN_BLOCK           512
#define MEM_MAX_BLOCK           (1*1024*1024*1024L)     // 1*G
#define MEM_SUPERBLOCK          (1*1024*1024*1024L)     // 1*G
#define MEM_MAX_SYSTEM_MEMORY   (16*1024*1024*1024L)    // 16*G

/***************************************************************************
 *                      Default config
 ***************************************************************************/
PRIVATE char fixed_config[]= "\
{                                                                   \n\
    'environment': {                                                \n\
        'realm_owner': 'agent',                                     \n\
        'work_dir': '/yuneta',                                      \n\
        'domain_dir': 'realms/agent/ycommand'                       \n\
    },                                                              \n\
    'yuno': {                                                       \n\
        'yuno_role': 'ycommand',                                    \n\
        'tags': ['yuneta', 'core']                                  \n\
    }                                                               \n\
}                                                                   \n\
";
PRIVATE char variable_config[]= "\
{                                                                   \n\
    'environment': {                                                \n\
        'console_log_handlers': {                                   \n\
            'to_stdout': {                                          \n\
                'handler_type': 'stdout',                           \n\
                'handler_options': %d       #^^ 7                   \n\
            },                                                      \n\
            'to_udp': {                                             \n\
                'handler_type': 'udp',                              \n\
                'url': 'udp://127.0.0.1:1992',                      \n\
                'handler_options': 255                              \n\
            },                                                      \n\
            'to_file': {                                            \n\
                'handler_type': 'file',                             \n\
                'filename_mask': 'ycommand-W.log',                  \n\
                'handler_options': 255                              \n\
            }                                                       \n\
        }                                                           \n\
    },                                                              \n\
    'yuno': {                                                       \n\
        'trace_levels': {                                           \n\
            'C_TCP': ['connections'],                               \n\
            'C_TCP_S': ['listen', 'not-accepted', 'accepted']       \n\
        }                                                           \n\
    },                                                              \n\
    'global': {                                                     \n\
    },                                                              \n\
    'services': [                                                   \n\
        {                                                           \n\
            'name': 'ycommand',                                     \n\
            'gclass': 'C_YCOMMAND',                                 \n\
            'default_service': true,                                \n\
            'autostart': true,                                      \n\
            'autoplay': false                                       \n\
        }                                                           \n\
    ]                                                               \n\
}                                                                   \n\
";

/***************************************************************************
 *      Data
 ***************************************************************************/
struct arguments arguments;

// Set by yuneta_entry_point()
// const char *argp_program_version = APP_NAME " " APP_VERSION;
// const char *argp_program_bug_address = APP_SUPPORT;

/* Program documentation. */
static char doc[] = APP_DOC;

/* A description of the arguments we accept. */
static char args_doc[] = "[COMMAND ...]";

/*
 *  The options we understand.
 *  See https://www.gnu.org/software/libc/manual/html_node/Argp-Option-Vectors.html
 */
static struct argp_option options[] = {
/*-name-------------key-----arg---------flags---doc-----------------group */
{0,                 0,      0,          0,      "Remote Service keys", 10},
{"command",         'c',    "COMMAND",  0,      "Command.", 10},
{"interactive",     'i',    0,          0,      "Interactive.", 10},
{"wait",            'w',    "SECONDS",  0,      "Wait until exit, default 1.", 10},

{0,                 0,      0,          0,      "OAuth2 / OIDC keys", 20},
{"issuer",          'I',    "ISSUER",   0,      "OIDC issuer URL (e.g. https://auth.example.com/realms/foo/). Triggers discovery", 20},
{"token-endpoint",  'T',    "URL",      0,      "Explicit OAuth2 token endpoint URL. Skips discovery when set together with --end-session-endpoint", 20},
{"end-session-endpoint", 'E', "URL",    0,      "Explicit OIDC end_session endpoint URL. Skips discovery when set together with --token-endpoint", 20},
{"client-id",       'Z',    "CLIENT_ID",0,      "OAuth2 client_id (Keycloak/Auth0/Azure AD/...)", 20},
{"user_id",         'x',    "USER_ID",  0,      "OAuth2 User Id (to get now a jwt)", 20},
{"user_passw",      'X',    "USER_PASSW",0,     "OAuth2 User Password (to get now a jwt)", 20},
{"jwt",             'j',    "JWT",      0,      "Jwt (previously got it). Every local user reads the command line of a process (`ps`) until ycommand has parsed it: prefer --jwt-env", 21},
{"jwt-env",         0x805,  "VARIABLE", 0,      "Name of the environment variable that holds the jwt (previously got it), e.g. --jwt-env=YUNETA_OAUTH_JWT. Only this user reads the environment of a process", 21},

{0,                 0,      0,          0,      "Connection keys", 30},
{"url",             'u',    "URL",      0,      "Url to connect (default 'ws://127.0.0.1:1991').", 30},
{"yuno_role",       'O',    "ROLE",     0,      "Remote yuno role. Default: 'yuneta_agent'", 30},
{"yuno_name",       'o',    "NAME",     0,      "Remote yuno name. Default: ''", 30},
{"yuno_service",    'S',    "SERVICE",  0,      "Remote yuno service. Default: '__default_service__'", 30}, // TODO chequea todos, estaba solo como 'service'

{0,                 0,      0,          0,      "TLS / crypto keys (used only for wss:// / https:// connections)", 40},
{"ssl-use-system-ca",       0x801, "BOOL", OPTION_ARG_OPTIONAL, "Validate the server certificate against the OS CA store. Default: 1 (enabled). Pass --ssl-use-system-ca=0 to disable.", 40},
{"ssl-trusted-certificate", 0x802, "FILE", 0, "PEM file (or dir) of trusted CA(s) to validate the server certificate (private CA).", 40},
{"ssl-server-name",         0x804, "NAME", 0, "Name to check the server certificate against (used for SNI too). Default: the host of the url. Give it when the pinned certificate carries a name of its own, as the agent's does.", 40},
{"ssl-allow-insecure-client", 0x803, 0,    0, "Connect WITHOUT validating the server certificate (MITM risk). Off by default.", 40},

{0,                 0,      0,          0,      "Local keys.", 50},
{"print",           'p',    0,          0,      "Print configuration.", 50},
{"print-role",      'r',    0,          0,      "print the basic yuno's information", 0},
{"verbose",         'l',    "LEVEL",    0,      "Verbose level.", 50},
{"version",         'v',    0,          0,      "Print version.", 50},
{"yuneta-version",  'V',    0,          0,      "Print yuneta version", 50},
{"with-metadata",   'm',    0,          0,      "Print with metadata", 50},
{"editor",          'e',    "EDITOR",   0,      "Editor command used by read-file / edit-yuno-config / view-yuno-config (default: vim). Pass --editor=cat (or any non-interactive command) to make the read auto-dump to stdout from a TTY; auto-dump already kicks in when stdout is NOT a TTY (script, pipe).", 50},
{0}
};

/* Our argp parser. */
static struct argp argp = {
    options,
    parse_opt,
    args_doc,
    doc,
    0,0,0
};

/***************************************************************************
 *  Parse a single option
 ***************************************************************************/
static error_t parse_opt (int key, char *arg, struct argp_state *state)
{
    /*
     *  Get the input argument from argp_parse,
     *  which we know is a pointer to our arguments structure.
     */
    struct arguments *arguments = state->input;

    switch (key) {
    case 'I':
        arguments->issuer = arg;
        break;
    case 'T':
        arguments->token_endpoint = arg;
        break;
    case 'E':
        arguments->end_session_endpoint = arg;
        break;

    case 'x':
        arguments->user_id = arg;
        break;
    case 'X':
        arguments->user_passw = arg;
        break;
    case 'j':
        arguments->jwt = arg;
        break;
    case 0x805:
        arguments->jwt_env = arg;
        break;
    case 'e':
        arguments->editor = arg;
        break;

    case 'u':
        arguments->url = arg;
        break;

    case 'c':
        arguments->command = arg;
        break;
    case 'i':
        arguments->interactive = 1;
        break;
    case 'w':
        if(arg) {
            arguments->wait = atoi(arg);
        }
        break;

    case 'Z':
        arguments->client_id = arg;
        break;
    case 'O':
        arguments->yuno_role = arg;
        break;
    case 'o':
        arguments->yuno_name = arg;
        break;

    case 'S':
        arguments->yuno_service = arg;
        break;

    case 0x801:
        arguments->ssl_use_system_ca = arg? atoi(arg) : 1;
        break;
    case 0x802:
        arguments->ssl_trusted_certificate = arg;
        break;
    case 0x803:
        arguments->ssl_allow_insecure_client = 1;
        break;
    case 0x804:
        arguments->ssl_server_name = arg;
        break;

    case 'v':
        arguments->print_version = 1;
        break;

    case 'V':
        arguments->print_yuneta_version = 1;
        break;

    case 'l':
        if(arg) {
            arguments->verbose = atoi(arg);
        }
        break;

    case 'm':
        arguments->print_with_metadata = 1;
        break;
    case 'r':
        arguments->print_role = 1;
        break;
    case 'p':
        arguments->print = 1;
        break;

    case ARGP_KEY_ARG:
        if (arguments->arg_count >= MAX_ARGS) {
            /* Too many arguments. */
            argp_usage (state);
        }
        arguments->args[arguments->arg_count++] = arg;
        break;

    case ARGP_KEY_END:
        if (state->arg_num < MIN_ARGS) {
            /* Not enough arguments. */
            argp_usage (state);
        }
        break;

    default:
        return ARGP_ERR_UNKNOWN;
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
    result += register_c_ycommand();
    result += register_c_editline();

    /*------------------------------------------------*
     *          Traces
     *------------------------------------------------*/
    // Avoid timer trace, too much information
    gobj_set_gclass_no_trace(gclass_find_by_name(C_TIMER0), "machine", TRUE);
    gobj_set_gclass_no_trace(gclass_find_by_name(C_TIMER), "machine", TRUE);
    gobj_set_global_no_trace("timer_periodic", TRUE);

    if(arguments.verbose > 0) {
        gobj_set_gclass_trace(gclass_find_by_name(C_IEVENT_SRV), "ievents2", TRUE);
        gobj_set_gclass_trace(gclass_find_by_name(C_IEVENT_CLI), "ievents2", TRUE);
    }
    if(arguments.verbose > 1) {
        gobj_set_gobj_trace(0, "machine", TRUE, 0);
        gobj_set_gobj_trace(0, "start_stop", TRUE, 0);
    }
    if(arguments.verbose > 2) {
        gobj_set_gobj_trace(0, "subscriptions", TRUE, 0);
        gobj_set_gobj_trace(0, "create_delete", TRUE, 0);
    }
    if(arguments.verbose > 3) {
        gobj_set_gclass_trace(gclass_find_by_name(C_TCP), "traffic", TRUE);
        gobj_set_gobj_trace(0, "ev_kw", TRUE, 0);
    }

    // Samples of traces
    // gobj_set_gclass_trace(gclass_find_by_name(C_IEVENT_SRV), "identity-card", TRUE);
    // gobj_set_gclass_trace(gclass_find_by_name(C_IEVENT_CLI), "identity-card", TRUE);

    // gobj_set_gclass_trace(gclass_find_by_name(C_TCP), "traffic", TRUE);

    // Global traces
    // gobj_set_global_trace("create_delete", TRUE);
    // gobj_set_global_trace("machine", TRUE);
    // gobj_set_global_trace("create_delete2", TRUE);
    // gobj_set_global_trace("subscriptions", TRUE);
    // gobj_set_global_trace("start_stop", TRUE);
    // gobj_set_global_trace("liburing", TRUE);
    // gobj_set_global_trace("ev_kw", TRUE);
    // gobj_set_global_trace("authzs", TRUE);
    // gobj_set_global_trace("states", TRUE);
    // gobj_set_global_trace("gbuffers", TRUE);
    // gobj_set_global_trace("timer_periodic", TRUE);
    // gobj_set_global_trace("timer", TRUE);
    // gobj_set_global_trace("liburing_timer", TRUE);

    return result;
}

/***************************************************************************
 *                      Main
 ***************************************************************************/
int main(int argc, char *argv[])
{
    /*
     *  Default values
     */
    memset(&arguments, 0, sizeof(arguments));
    arguments.url = "ws://127.0.0.1:1991";
    arguments.command = "";
    arguments.client_id = "";
    arguments.yuno_role = "yuneta_agent";
    arguments.yuno_name = "";
    arguments.yuno_service = "__default_service__";
    arguments.issuer = "";
    arguments.token_endpoint = "";
    arguments.end_session_endpoint = "";
    arguments.user_id = "";
    arguments.user_passw = "";
    arguments.jwt = "";
    arguments.jwt_env = "";
    arguments.editor = "vim";
    arguments.ssl_use_system_ca = 1;
    arguments.ssl_trusted_certificate = "";
    arguments.ssl_server_name = "";
    arguments.ssl_allow_insecure_client = 0;
    arguments.wait = 1;

    /*
     *  Save args
     */
    char argv0[512];
    char *argvs[]= {argv0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    memset(argv0, 0, sizeof(argv0));
    strncpy(argv0, argv[0], sizeof(argv0)-1);
    int idx = 1;

    /*
     *  Parse arguments
     */
    argp_parse (&argp, argc, argv, 0, 0, &arguments);

    /*
     *  --jwt-env: the jwt comes in the environment variable named, which
     *  only this user can read (/proc/<pid>/environ), and not in the
     *  arguments, which every local user can (/proc/<pid>/cmdline). It is
     *  taken out of the environment at once: not left in environ, nor
     *  inherited by the editor. A variable asked for and not set is an
     *  error: ycommand does not go on without the jwt it was told to use.
     */
    char *jwt_of_env = NULL;    // libc: gbmem is not set up yet
    if(*arguments.jwt_env) {
        if(*arguments.jwt) {
            fprintf(stderr, "%s: --jwt and --jwt-env given, only one of them\n", APP_NAME);
            exit(-1);
        }
        char *value = getenv(arguments.jwt_env);
        if(!value || !*value) {
            fprintf(stderr, "%s: --jwt-env: the environment variable '%s' is not set, or is empty\n",
                APP_NAME, arguments.jwt_env);
            exit(-1);
        }
        jwt_of_env = strdup(value);
        if(!jwt_of_env) {
            fprintf(stderr, "%s: no memory for the jwt\n", APP_NAME);
            exit(-1);
        }
        memset(value, 0, strlen(value));
        unsetenv(arguments.jwt_env);
        arguments.jwt = jwt_of_env;
    }

    /*
     *  If -c/--command was not given but positional arguments were,
     *  join them with spaces as the command (ycommand [OPTION...] <cmd> <args...>).
     *  Raw libc malloc here is fine: the parse happens before gbmem is
     *  initialised (main.c runs before yuneta_setup()) and existing code
     *  in this file follows the same convention — see the kw_utility dump below.
     */
    if(arguments.arg_count > 0 && (!arguments.command || !*arguments.command)) {
        size_t total = 1;
        for(int i = 0; i < arguments.arg_count; i++) {
            total += strlen(arguments.args[i]) + 1;
        }
        char *joined = malloc(total);
        if(!joined) {
            printf("Out of memory while building command line\n");
            exit(-1);
        }
        joined[0] = 0;
        for(int i = 0; i < arguments.arg_count; i++) {
            if(i > 0) {
                strcat(joined, " ");
            }
            strcat(joined, arguments.args[i]);
        }
        arguments.command = joined;
    }

    /*
     *  Check arguments
     */
    if(arguments.print_version) {
        printf("%s %s\n", APP_NAME, APP_VERSION);
        exit(0);
    }
    if(arguments.print_yuneta_version) {
        printf("%s\n", YUNETA_VERSION);
        exit(0);
    }

    /*
     *  Put configuration
     */
    char *param = NULL;     // in argvs while the yuno runs, freed when it ends
    {
        /*
         *  The command goes in base64: json_config() and the creation of the
         *  service replace the (^^variables^^) of a configuration, and the ones
         *  of a command are for who receives it.
         *  It is text of a json later: what is not utf-8 is refused here.
         */
        json_t *jn_command = json_string(arguments.command);
        if(!jn_command) {
            printf("The command is not utf-8 text\n");
            exit(-1);
        }
        json_decref(jn_command);
        gbuffer_t *gbuf_command64 = gbuffer_binary_to_base64(arguments.command, strlen(arguments.command));
        if(!gbuf_command64) {
            exit(-1);   // Error already logged
        }

        json_t *kw_utility = json_pack(
            "{s:{s:b, s:s, s:i, s:i, s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:b, s:b, s:s, s:s, s:b}}",
            "global",
            "C_YCOMMAND.verbose", arguments.verbose,
            "C_YCOMMAND.command64", (char *)gbuffer_cur_rd_pointer(gbuf_command64),
            "C_YCOMMAND.interactive", arguments.interactive,
            "C_YCOMMAND.wait", arguments.wait,
            "C_YCOMMAND.issuer", arguments.issuer,
            "C_YCOMMAND.token_endpoint", arguments.token_endpoint,
            "C_YCOMMAND.end_session_endpoint", arguments.end_session_endpoint,
            "C_YCOMMAND.user_id", arguments.user_id,
            "C_YCOMMAND.user_passw", arguments.user_passw,
            "C_YCOMMAND.jwt", arguments.jwt,
            "C_YCOMMAND.editor", arguments.editor,
            "C_YCOMMAND.url", arguments.url,
            "C_YCOMMAND.client_id", arguments.client_id,
            "C_YCOMMAND.yuno_role", arguments.yuno_role,
            "C_YCOMMAND.yuno_name", arguments.yuno_name,
            "C_YCOMMAND.yuno_service", arguments.yuno_service,
            "C_YCOMMAND.print_with_metadata", arguments.print_with_metadata,
            "C_YCOMMAND.ssl_use_system_ca", arguments.ssl_use_system_ca,
            "C_YCOMMAND.ssl_trusted_certificate", arguments.ssl_trusted_certificate,
            "C_YCOMMAND.ssl_server_name", arguments.ssl_server_name,
            "C_YCOMMAND.ssl_allow_insecure_client", arguments.ssl_allow_insecure_client
        );

        gbuffer_decref(gbuf_command64);

        char *param1_ = json_dumps(kw_utility, JSON_COMPACT);
        json_decref(kw_utility);    // here: jansson still allocates with libc
        if(!param1_) {
            printf("Some parameter is wrong\n");
            exit(-1);
        }
        int len = (int)strlen(param1_) + 3;
        param = malloc(len);
        if(!param) {
            printf("No memory for the parameters\n");
            exit(-1);
        }
        memset(param, 0, len);
        snprintf(param, len, "%s", param1_);
        free(param1_);
        argvs[idx++] = param;
    }

    /*
     *  A jwt or a password given as an argument (-j, -X) is on the command
     *  line of this process, which every local user reads while it runs
     *  (`ps`, /proc/<pid>/cmdline): written over from here on. They were
     *  readable until now: --jwt-env gives the jwt with no such moment.
     */
    if(*arguments.jwt) {
        memset(arguments.jwt, 'x', strlen(arguments.jwt));
    }
    if(*arguments.user_passw) {
        memset(arguments.user_passw, 'x', strlen(arguments.user_passw));
    }
    free(jwt_of_env);

    if(arguments.print) {
        argvs[idx++] = "-P";
    }
    if(arguments.print_role) {
        argvs[idx++] = "--print-role";
    }

    /*------------------------------------------------*
     *      To check memory loss
     *------------------------------------------------*/
    unsigned long memory_check_list[] = {0, 0}; // WARNING: the list ended with 0
    set_memory_check_list(memory_check_list);

    /*------------------------------------------------*
     *          Start yuneta
     *------------------------------------------------*/
    int log_handler_options = -1;
    if(arguments.verbose == 0) {
        log_handler_options = 7;
    }

    static char my_variable_config[16*1024];
    snprintf(my_variable_config, sizeof(my_variable_config), variable_config, log_handler_options);

    helper_quote2doublequote(fixed_config);
    helper_quote2doublequote(my_variable_config);
    yuneta_setup(
        NULL,       // persistent_attrs, default internal dbsimple
        NULL,       // command_parser, default internal command_parser
        NULL,       // stats_parser, default internal stats_parser
        NULL,       // authz_checker, default Monoclass C_AUTHZ
        NULL,       // authentication_parser, default Monoclass C_AUTHZ
        MEM_MAX_BLOCK,
        MEM_MAX_SYSTEM_MEMORY,
        USE_OWN_SYSTEM_MEMORY,
        MEM_MIN_BLOCK,
        MEM_SUPERBLOCK
    );
    int ret = yuneta_entry_point(
        idx, argvs,
        APP_NAME, APP_VERSION, APP_SUPPORT, APP_DOC, APP_DATETIME,
        fixed_config,
        my_variable_config,
        register_yuno_and_more,
        NULL
    );
    free(param);
    return ret;
}
