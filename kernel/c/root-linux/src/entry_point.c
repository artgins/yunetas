/****************************************************************************
 *          entry_point.c
 *
 *          Entry point for yunos (yuneta daemons).
 *
 *          Copyright (c) 2014-2018 Niyamaka.
 *          Copyright (c) 2024-2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <signal.h>
#include <dirent.h>
#include <unistd.h>
#include <limits.h>
#include <libgen.h>
#include <argp-standalone.h>
#include <pwd.h>
#include <fcntl.h>
#include <sys/auxv.h>

#include <command_parser.h>
#include <stats_parser.h>
#include <helpers.h>
#include <kwid.h>
#include <yev_loop.h>
#include <log_udp_handler.h>
#include <yuneta_version.h>
#include <rotatory.h>

#include "yunetas_register.h"
#include "yunetas_environment.h"
#include "dbsimple.h"
#include "ydaemon.h"
#include "c_authz.h"
#include "c_yuno.h"         // the grandmother
#include "manage_services.h"
#include "entry_point.h"

/***************************************************************************
 *      Constants
 ***************************************************************************/
#define PREFIX_TEST_APP "test_" /* BUG The apps with this prefix don't get the limit of 15 bytes in APP_NAME */

/*
 *  A global trace table holds at most 16 levels, so no invocation can
 *  usefully repeat --global-trace more times than that.
 */
#define MAX_CLI_GLOBAL_TRACES 16

#define KW_GET(__name__, __default__, __func__) \
    __name__ = __func__(0, kw, #__name__, __default__, 0);

/***************************************************************************
 *      Data
 ***************************************************************************/
PRIVATE hgobj __yuno_gobj__ = 0;
PRIVATE char __realm_id__[NAME_MAX] = {0};
PRIVATE char __node_owner__[NAME_MAX] = {0};
PRIVATE char __realm_owner__[NAME_MAX] = {0};
PRIVATE char __realm_role__[NAME_MAX] = {0};
PRIVATE char __realm_name__[NAME_MAX] = {0};
PRIVATE char __realm_env__[NAME_MAX] = {0};
PRIVATE char __yuno_role__[NAME_MAX] = {0};
PRIVATE char __yuno_id__[NAME_MAX] = {0};
PRIVATE char __yuno_name__[NAME_MAX] = {0};
PRIVATE char __yuno_tag__[NAME_MAX] = {0};

PRIVATE char __app_name__[NAME_MAX] = {0};
PRIVATE char __yuno_version__[NAME_MAX] = {0};
PRIVATE char __argp_program_version__[3*NAME_MAX] = {0};   // name, version and build datetime
PRIVATE char __app_doc__[NAME_MAX] = {0};
PRIVATE char __app_datetime__[NAME_MAX] = {0};
PRIVATE char __process_name__[2*NAME_MAX] = {0};


PRIVATE json_t *__jn_config__ = 0;

PRIVATE int __auto_kill_time__ = 0;
PRIVATE BOOL __memory_not_freed__ = FALSE;  // the end audit (print_track_mem) found blocks still busy
PRIVATE const char *__cli_global_traces__[MAX_CLI_GLOBAL_TRACES]; // argv strings, never freed
PRIVATE int __cli_global_traces_count__ = 0;
PRIVATE int __as_daemon__ = 0;

PRIVATE int (*__startup_persistent_attrs_fn__)(void) = 0;
PRIVATE void (*__end_persistent_attrs_fn__)(void) = 0;
PRIVATE int (*__load_persistent_attrs_fn__)(hgobj gobj, json_t *jn_attrs) = db_load_persistent_attrs;
PRIVATE int (*__save_persistent_attrs_fn__)(hgobj gobj, json_t *jn_attrs) = db_save_persistent_attrs;
PRIVATE int (*__remove_persistent_attrs_fn__)(hgobj gobj, json_t *jn_attrs) = db_remove_persistent_attrs;
PRIVATE json_t * (*__list_persistent_attrs_fn__)(hgobj gobj, json_t *jn_attrs) = db_list_persistent_attrs;

PRIVATE json_function_fn __command_parser_fn__ = command_parser;
PRIVATE json_function_fn __stats_parser_fn__ = stats_parser;

PRIVATE authorization_checker_fn __authz_checker_fn__ = authz_checker;
PRIVATE authentication_parser_fn __authentication_parser_fn__ = authentication_parser;

uint64_t MEM_MAX_BLOCK = 16*1024LL*1024LL;         /* largest memory block */
uint64_t MEM_MAX_SYSTEM_MEMORY = 64*1024LL*1024LL; /* maximum core memory */

/***************************************************************************
 *      Structures
 ***************************************************************************/
/* Used by main to communicate with parse_opt. */
struct arguments {
    int start;
    int stop;
    int use_config_file;
    int print_verbose_config;
    int print_final_config;
    int print_role;
    const char *config_json_file;
    const char *parameter_config;
    int verbose_log;
    const char *global_traces[MAX_CLI_GLOBAL_TRACES];
    int global_traces_count;
    const char *pid_file;
};

/***************************************************************************
 *      Prototypes
 ***************************************************************************/
PRIVATE error_t parse_opt(int key, char *arg, struct argp_state *state);
PRIVATE void process(
    const char *process_name,
    const char *work_dir,
    const char *domain_dir,
    void (*cleaning_fn)(void)
);
PRIVATE void reapply_cli_global_traces(void);


/***************************************************************************
 *                      argp setup
 ***************************************************************************/
const char *argp_program_bug_address;                               // Public for argp
const char *argp_program_version = __argp_program_version__;        // Public for argp

/* A description of the arguments we accept. */
PRIVATE char args_doc[] = "[{json config}]";

#define OPT_PID_FILE    1001    // long option only

/* The options we understand. */
PRIVATE struct argp_option options[] = {
{"start",                   'S',    0,      0,  "Start the yuno (as daemon)",   0},
{"stop",                    'K',    0,      0,  "Stop the yuno (as daemon)",    0},
{"pid-file",        OPT_PID_FILE,   "FILE", 0,  "With --start: write the pid of the watcher in FILE (a systemd unit's PIDFile=)", 0},
{"config-file",             'f',    "FILE", 0,  "Load settings from json config file or [files]", 0},
{"print-config",            'p',    0,      0,  "Print the final json config", 0},
{"print-verbose-config",    'P',    0,      0,  "Print verbose json config", 0},
{"print-role",              'r',    0,      0,  "Print the basic yuno's information", 0},
{"version",                 'v',    0,      0,  "Print yuno version", 0},
{"yuneta-version",          'V',    0,      0,  "Print yuneta version", 0},
{"verbose-log",             'l',    "LEVEL",0,  "Log handler options bitmask for stdout (NOT trace levels, see --global-trace)", 0},
{"global-trace",            'g',    "LEVEL",0,  "Enable a global trace level from start up. Repeatable, or comma-separated. Use 'list' to print the available levels", 0},
{0}
};

/* Our argp parser. */
PRIVATE struct argp argp = {
    options,
    parse_opt,
    args_doc,
    __app_doc__,
    0, 0, 0
};

/***************************************************************************
 *      argp parser
 ***************************************************************************/
PRIVATE error_t parse_opt(int key, char *arg, struct argp_state *state)
{
    /*
     *  Get the input argument from argp_parse,
     *  which we know is a pointer to our arguments structure.
     */
    struct arguments *arguments = state->input;

    switch (key) {
    case 'S':
        arguments->start = 1;
        break;
    case 'K':
        arguments->stop = 1;
        break;
    case OPT_PID_FILE:
        arguments->pid_file = arg;
        break;
    case 'v':
        printf("%s\n", argp_program_version);
        exit(0);
    case 'V':
        printf("%s\n", YUNETA_VERSION);
        exit(0);
    case 'f':
        arguments->config_json_file = arg;
        arguments->use_config_file = 1;
        break;
    case 'p':
        arguments->print_final_config = 1;
        break;
    case 'r':
        arguments->print_role = 1;
        break;
    case 'P':
        arguments->print_verbose_config = 1;
        break;
    case 'l':
        if(arg) {
            arguments->verbose_log = atoi(arg);
        }
        break;
    case 'g':
        if(arg) {
            if(arguments->global_traces_count >= MAX_CLI_GLOBAL_TRACES) {
                printf("Too many --global-trace options, max %d\n", MAX_CLI_GLOBAL_TRACES);
                exit(-1);
            }
            arguments->global_traces[arguments->global_traces_count++] = arg;
        }
        break;

    case ARGP_KEY_ARG:
        if (state->arg_num >= 1) {
            /* Too many arguments. */
            argp_usage (state);
        }
        arguments->parameter_config = arg;
        break;

    default:
        return ARGP_ERR_UNKNOWN;
    }
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int set_process_name2(const char *role, const char *name)
{
    if(role && name) {
        snprintf(__process_name__, sizeof(__process_name__), "%s^%s", role, name);
    }
    return 0;
}
PRIVATE const char *get_process_name(void)
{
    return __process_name__;
}

/***************************************************************************
 *  New yuneta setup function.
 ***************************************************************************/
PUBLIC int yuneta_setup(
    const persistent_attrs_t    *persistent_attrs,      // default internal dbsimple
    json_function_fn            command_parser,         // default internal command_parser
    json_function_fn            stats_parser,           // default internal stats_parser
    authorization_checker_fn    authz_checker,          // default Monoclass C_AUTHZ
    authentication_parser_fn    authentication_parser,    // default Monoclass C_AUTHZ
    size_t                      mem_max_block,
    size_t                      mem_max_system_memory
)
{
    if(persistent_attrs) {
        __startup_persistent_attrs_fn__ = persistent_attrs->startup;
        __end_persistent_attrs_fn__ = persistent_attrs->end;
        __load_persistent_attrs_fn__ = persistent_attrs->load;
        __save_persistent_attrs_fn__ = persistent_attrs->save;
        __remove_persistent_attrs_fn__ = persistent_attrs->remove;
        __list_persistent_attrs_fn__ = persistent_attrs->list;
    }

    if(command_parser) {
        __command_parser_fn__ = command_parser;
    }
    if(stats_parser) {
        __stats_parser_fn__ = stats_parser;
    }
    if(authz_checker) {
        __authz_checker_fn__ = authz_checker;
    }
    if(authentication_parser) {
        __authentication_parser_fn__ = authentication_parser;
    }

    if(mem_max_block) {
        MEM_MAX_BLOCK = mem_max_block;
    }
    if(mem_max_system_memory) {
        MEM_MAX_SYSTEM_MEMORY = mem_max_system_memory;
    }

    return 0;
}

/***************************************************************************
 *  The build datetime a yuno is given is __DATE__ " " __TIME__
 *  ("Sep 18 2026 16:13:49", the day space-padded), compiled under TZ=UTC
 *  (tools/cmake/project.cmake). Publish it as ISO 8601 with its zone:
 *  "2026-09-18T16:13:49Z". Anything else is kept as it came.
 ***************************************************************************/
PRIVATE void build_datetime_to_iso(char *bf, size_t bfsize, const char *datetime)
{
    static const char *months[] = {
        "Jan", "Feb", "Mar", "Apr", "May", "Jun",
        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
    };
    char mon[4] = {0};
    int day = 0, year = 0, hh = 0, mm = 0, ss = 0;
    int month = 0;

    if(sscanf(datetime, "%3s %d %d %d:%d:%d", mon, &day, &year, &hh, &mm, &ss) == 6) {
        for(int i = 0; i < 12; i++) {
            if(strcmp(mon, months[i]) == 0) {
                month = i + 1;
                break;
            }
        }
    }
    if(month == 0) {
        snprintf(bf, bfsize, "%s", datetime);
        return;
    }
    snprintf(bf, bfsize, "%04d-%02d-%02dT%02d:%02d:%02dZ", year, month, day, hh, mm, ss);
}

/***************************************************************************
 *                      Main
 ***************************************************************************/
PUBLIC int yuneta_entry_point(int argc, char *argv[],
    const char *APP_NAME,
    const char *APP_VERSION,
    const char *APP_SUPPORT,
    const char *APP_DOC,
    const char *APP_DATETIME,
    const char *fixed_config,
    const char *variable_config,
    int (*register_yuno_and_more)(void), // HACK This function is executed on yunetas environment (mem, log, paths) BEFORE creating the yuno
    void (*cleaning_fn)(void) // HACK This function is executed after free all yuneta resources
) {
    int __print__ = 0;

    /*
     *  The yuno's signals are blocked before anything else, whoever started
     *  it (get_yuno_signal_set()): a --start keeps them so, and one that
     *  comes before the watcher sets its signals waits for it -- a SIGQUIT
     *  is then the stop, and nothing is launched. Since a program a yuno
     *  runs starts with no signal blocked, a yuno that the agent launches
     *  starts so too, and a SIGQUIT in that time ended it with a core dump
     *  (up to 7.29.3 the agent's mask covered it; started by hand or by a
     *  systemd unit it was never covered). Without --start they are given
     *  back once the arguments are read: a foreground process keeps their
     *  defaults until its C_YUNO blocks them.
     */
    sigset_t yuno_signals;
    sigset_t starter_mask;
    BOOL yuno_signals_blocked = TRUE;
    get_yuno_signal_set(&yuno_signals);
    if(sigprocmask(SIG_BLOCK, &yuno_signals, &starter_mask) < 0) {
        print_error(0, "sigprocmask(SIG_BLOCK) FAILED, errno %d %s", errno, strerror(errno));
        yuno_signals_blocked = FALSE;   // nothing to give back
    }

    build_datetime_to_iso(__app_datetime__, sizeof(__app_datetime__), APP_DATETIME);

    snprintf(__argp_program_version__, sizeof(__argp_program_version__),
        "%s %s %s",
        APP_NAME,
        APP_VERSION,
        __app_datetime__
    );
    argp_program_bug_address = APP_SUPPORT;
    strncpy(__yuno_version__, APP_VERSION, sizeof(__yuno_version__)-1);
    strncpy(__app_name__, APP_NAME, sizeof(__app_name__)-1);
    strncpy(__app_doc__, APP_DOC, sizeof(__app_doc__)-1);

    /*------------------------------------------------*
     *  Process name = yuno role
     *  This name is limited to 15 characters.
     *      - 15+null by Linux (longer names are not showed in top)
     *------------------------------------------------*/
    if(strlen(APP_NAME) > 15) {
        if(strncmp(APP_NAME, PREFIX_TEST_APP, strlen(PREFIX_TEST_APP))!=0) {
            print_error(
                PEF_EXIT,
                "role name '%s' TOO LONG!, maximum is 15 characters",
                APP_NAME
            );
        }
    }

    struct passwd *pw = yuneta_getpwuid(getuid());
    const char *username = (pw) ? pw->pw_name : "yuneta";
    if(!is_yuneta_user(username)) {
        print_error(
            PEF_EXIT,
            "To run yunos the user must be 'yuneta' of belong to group 'yuneta'."
            " Current user is '%s'",
            username
        );
    }

    /*------------------------------------------------*
     *  Process name = yuno role
     *------------------------------------------------*/
    const char *process_name = APP_NAME;

#ifndef CONFIG_BUILD_TYPE_RELEASE
    init_backtrace_with_backtrace(argv[0]);
    set_show_backtrace_fn(show_backtrace_with_backtrace);
#endif

    /*------------------------------------------------*
     *          Parse input arguments
     *------------------------------------------------*/
    struct arguments arguments = {0};
    argp_parse(&argp, argc, argv, 0, 0, &arguments);

    if(!arguments.start && yuno_signals_blocked) {
        if(sigprocmask(SIG_SETMASK, &starter_mask, NULL) < 0) {
            print_error(0, "sigprocmask(SIG_SETMASK) FAILED, errno %d %s", errno, strerror(errno));
        }
    }

    if(arguments.stop) {
        return daemon_shutdown(process_name) < 0? 1 : 0;   // Error already printed
    }
    if(arguments.start) {
        __as_daemon__ = 1;
        daemon_set_pid_file(arguments.pid_file);
    } else if(arguments.pid_file) {
        print_error(PEF_EXIT, "--pid-file is the pid of the watcher of a --start: without --start there is none");
    }
    if(arguments.print_verbose_config ||
            arguments.print_final_config ||
            arguments.print_role) {
        __print__ = TRUE;
    }

    /*------------------------------------------------*
     *  Check inherit files
     *------------------------------------------------*/
    if(__as_daemon__) {

        /*
         *  Close all open files (close_fd_range(): close_range(), or the
         *  ones /proc/self/fd lists on a kernel without it, before 5.9).
         *  The loop up to _SC_OPEN_MAX missed an fd inherited above a soft
         *  limit lowered after it was opened, and with the limit the agent's
         *  CLI sets (1048576) it was a million close() calls (up to
         *  7.25.21). Up to 7.29.3 a kernel without close_range() still took
         *  that loop: with LimitNOFILE=infinity (fs.nr_open, 4000000 with
         *  the package's sysctl), four million close() at each start.
         */
        close_fd_range(0, ~0U);

        int fd = open("/dev/null", O_RDWR);
        if(fd != STDIN_FILENO) {
            print_error(0, "open() doesn't return %d", STDIN_FILENO);
        }
        if(dup2(STDIN_FILENO, STDOUT_FILENO) != STDOUT_FILENO) {
            print_error(0, "open() doesn't return %d", STDOUT_FILENO);
        }
        if(dup2(STDIN_FILENO, STDERR_FILENO) != STDERR_FILENO) {
            print_error(0, "open() doesn't return %d", STDERR_FILENO);
        }

        int opened_fds = check_open_fds();
        if(opened_fds > 4) {
            char temp[NAME_MAX];
            snprintf(temp, sizeof(temp), "entry_point %s", APP_NAME);
            print_open_fds(temp);
        }
    }

    /*------------------------------------------------*
     *          Setup memory
     *------------------------------------------------*/
    sys_malloc_fn_t malloc_func;
    sys_free_fn_t free_func;

    gbmem_get_json_allocators(
        &malloc_func,
        &free_func
    );

    json_set_alloc_funcs(
        malloc_func,
        free_func
    );

    /*---------------------------------------------------*
     *      WARNING now all json is gbmem allocated
     *---------------------------------------------------*/
    gbmem_setup(
        MEM_MAX_BLOCK,          // max_block, largest memory block
        MEM_MAX_SYSTEM_MEMORY   // max_system_memory, maximum system memory
    );

    glog_init();
    rotatory_start_up();

    /*------------------------------------------------*
     *          Load json config
     *------------------------------------------------*/
    __jn_config__ = json_config(
        arguments.print_verbose_config,     // WARNING if TRUE will exit(0)
        arguments.print_final_config,       // WARNING if TRUE will exit(0)
        fixed_config,
        variable_config,
        arguments.use_config_file? arguments.config_json_file: 0,
        arguments.parameter_config,
        PEF_EXIT
    );
    if(!__jn_config__) {
        print_error(
            PEF_EXIT,
            "json_config() of '%s' failed",
            APP_NAME
        );
    }

    /*------------------------------------------------*
     *          Load environment config
     *------------------------------------------------*/
    int xpermission = 02775;
    int rpermission = 0664;
    const char *work_dir = 0;           /* by default, total silence */
    const char *domain_dir = 0;         /* by default, total silence */

    json_t *jn_environment = kw_get_dict(0, __jn_config__, "environment", 0, 0);
    if(jn_environment) {
        xpermission = (int)kw_get_int(0, jn_environment, "xpermission", xpermission, 0);
        rpermission = (int)kw_get_int(0, jn_environment, "rpermission", rpermission, 0);
        work_dir = kw_get_str(0, jn_environment, "work_dir", 0, 0);
        domain_dir = kw_get_str(0, jn_environment, "domain_dir", 0, 0);
        register_yuneta_environment(
            work_dir,
            domain_dir,
            xpermission,
            rpermission
        );
        if(__as_daemon__) {
            daemon_set_end_file(kw_get_str(0, jn_environment, "end_file", "", 0)); // Error already printed
        }
    }

    /*------------------------------------------------*
     *  Init ginsfsm and yuneta
     *------------------------------------------------*/
    json_t *jn_global = kw_get_dict(0, __jn_config__, "global", 0, 0);

    persistent_attrs_t persistent_attrs = {
        .startup = __startup_persistent_attrs_fn__,
        .end = __end_persistent_attrs_fn__,
        .load = __load_persistent_attrs_fn__,
        .save = __save_persistent_attrs_fn__,
        .remove = __remove_persistent_attrs_fn__,
        .list = __list_persistent_attrs_fn__,
    };
    int result = gobj_start_up(
        argc,
        argv,
        jn_global,  // Not owned, it's duplicated
        &persistent_attrs,
        __command_parser_fn__,
        __stats_parser_fn__,
        __authz_checker_fn__,
        __authentication_parser_fn__
    );

    /*------------------------------------------------*
     *  Init log handlers
     *------------------------------------------------*/
    if(jn_environment && !__print__) {
        json_t *jn_log_handlers = kw_get_dict(0,
            jn_environment,
            __as_daemon__? "daemon_log_handlers":"console_log_handlers",
            0,
            0
        );
        const char *key;
        json_t *kw;
        json_object_foreach(jn_log_handlers, key, kw) {
            const char *handler_type = kw_get_str(0, kw, "handler_type", "", 0);
            log_handler_opt_t handler_options = LOG_OPT_LOGGER;
            KW_GET(handler_options, handler_options, kw_get_int)
            if(strcmp(handler_type, "stdout")==0) {
                if(arguments.verbose_log) {
                    handler_options = arguments.verbose_log;
                }
                gobj_log_add_handler(key, handler_type, handler_options, 0); // HACK until now: no output

            } else if(strcmp(handler_type, "file")==0) {
                const char *filename_mask = kw_get_str(0, kw, "filename_mask", 0, 0);
                if(!empty_string(filename_mask)) {
                    char temp[PATH_MAX];
                    char *path = yuneta_log_file(temp, sizeof(temp), filename_mask, TRUE);
                    if(path) {
                        size_t bf_size = 0;                     // 0 = default 64K
                        int max_megas_rotatoryfile_size = 0;    // 0 = default 8 Megas
                        int min_free_disk_percentage = 0;       // 0 = default 10

                        KW_GET(bf_size, bf_size, kw_get_int)
                        KW_GET(max_megas_rotatoryfile_size, max_megas_rotatoryfile_size, kw_get_int)
                        KW_GET(min_free_disk_percentage, min_free_disk_percentage, kw_get_int)

                        /*
                         *  A log is read by the user and the group of the
                         *  yuno, not by every user of the machine (up to
                         *  7.33.0 it was 0664, the rpermission of the
                         *  environment). The handler's own `rpermission`
                         *  says another mode.
                         */
                        int log_rpermission = (int)kw_get_int(0,
                            kw,
                            "rpermission",
                            rpermission & ~0007,
                            0
                        );

                        hrotatory_h hr = rotatory_open(
                            path,
                            bf_size,
                            max_megas_rotatoryfile_size,
                            min_free_disk_percentage,
                            xpermission,
                            log_rpermission,
                            TRUE    // exit on failure
                        );
                        gobj_log_add_handler(key, handler_type, handler_options, hr);
                    }
                }

            } else if(strcmp(handler_type, "udp")==0 ||
                    strcmp(handler_type, "upd")==0) { // "upd" is a sintax bug in all versions <= 2.2.5
                const char *url = kw_get_str(0, kw, "url", 0, 0);
                if(!empty_string(url)) {
                    size_t bf_size = 0;                 // 0 = default 64K
                    size_t udp_frame_size = 0;          // 0 = default 1500
                    output_format_t output_format = 0;   // 0 = default OUTPUT_FORMAT_YUNETA
                    const char *bindip = 0;

                    KW_GET(bindip, bindip, kw_get_str)
                    KW_GET(bf_size, bf_size, kw_get_int)
                    KW_GET(udp_frame_size, udp_frame_size, kw_get_int)
                    KW_GET(output_format, output_format, kw_get_int)

                    udpc_t udpc = udpc_open(
                        url,
                        bindip,
                        "",
                        bf_size,
                        udp_frame_size,
                        output_format,
                        TRUE    // exit on failure
                    );
                    if(udpc) {
                        gobj_log_add_handler(key, "udp", handler_options, udpc);
                    }
                }
            }
        }
        jn_environment = 0; // protect, no more use
    }

    /*------------------------------------------------*
     *      Re-read
     *------------------------------------------------*/
    const char *realm_id  = kw_get_str(0, __jn_config__, "environment`realm_id", "", 0);
    const char *realm_owner  = kw_get_str(0, __jn_config__, "environment`realm_owner", "", 0);
    const char *realm_role  = kw_get_str(0, __jn_config__, "environment`realm_role", "", 0);
    const char *realm_name  = kw_get_str(0, __jn_config__, "environment`realm_name", "", 0);
    const char *realm_env  = kw_get_str(0, __jn_config__, "environment`realm_env", "", 0);
    const char *node_owner  = kw_get_str(0, __jn_config__, "environment`node_owner", "", 0);

    /*------------------------------------------------*
     *      Get yuno attributes.
     *------------------------------------------------*/
    json_t *jn_yuno = kw_get_dict(0, __jn_config__, "yuno", 0, 0);
    if(!jn_yuno) {
        print_error(
            PEF_EXIT,
            "'yuno' dict NOT FOUND in json config"
        );
    }

    const char *yuno_role  = kw_get_str(0, jn_yuno, "yuno_role", "", 0);
    const char *yuno_id  = kw_get_str(0, jn_yuno, "yuno_id", "", 0);
    const char *yuno_name  = kw_get_str(0, jn_yuno, "yuno_name", "", 0);
    const char *yuno_tag  = kw_get_str(0, jn_yuno, "yuno_tag", "", 0);
    if(empty_string(yuno_role)) {
        print_error(
            PEF_EXIT,
            "'yuno_role' is EMPTY"
        );
    }
    if(strcmp(yuno_role, APP_NAME)!=0) {
        print_error(
            PEF_EXIT,
            "yuno_role '%s' and process name '%s' MUST MATCH!",
            yuno_role,
            APP_NAME
        );
    }

    snprintf(__node_owner__, sizeof(__node_owner__), "%s", node_owner);
    snprintf(__realm_id__, sizeof(__realm_id__), "%s", realm_id);
    snprintf(__realm_owner__, sizeof(__realm_owner__), "%s", realm_owner);
    snprintf(__realm_role__, sizeof(__realm_role__), "%s", realm_role);
    snprintf(__realm_name__, sizeof(__realm_name__), "%s", realm_name);
    snprintf(__realm_env__, sizeof(__realm_env__), "%s", realm_env);
    snprintf(__yuno_role__, sizeof(__yuno_role__), "%s", yuno_role);
    snprintf(__yuno_id__, sizeof(__yuno_id__), "%s", yuno_id);
    snprintf(__yuno_name__, sizeof(__yuno_name__), "%s", yuno_name);
    snprintf(__yuno_tag__, sizeof(__yuno_tag__), "%s", yuno_tag);

    set_process_name2(__yuno_role__, __yuno_name__);

    /*----------------------------------------------*
     *  Check executable name versus yuno_role
     *  Paranoid!
     *----------------------------------------------*/
    if(1) {
        char *xx = gbmem_strdup(argv[0]);
        if(xx) {
            char *bname = basename(xx);
            char *p = strrchr(bname, '.');
            if(p && (strcmp(p, ".pm")==0 || strcasecmp(p, ".exe")==0)) {
                *p = 0; // delete extensions (VOS and Windows)
            }
            p = strchr(bname, '^');
            if(p) {
                *p = 0; // delete name segment
            }
            if(strcmp(bname, yuno_role)!=0) {
                print_error(
                    PEF_EXIT,
                    "yuno role '%s' and executable name '%s' MUST MATCH!",
                    yuno_role,
                    bname
                );
            }
            gbmem_free(xx);
        }
    }

    /*------------------------------------------------*
     *  Print basic inform
     *------------------------------------------------*/
    if(arguments.print_role) {
        json_t *jn_tags = kw_get_dict_value(0, jn_yuno, "tags", 0, 0);
        json_t *jn_required_services = kw_get_dict_value(0, jn_yuno, "required_services", 0, 0);
        json_t *jn_public_services = kw_get_dict_value(0, jn_yuno, "public_services", 0, 0);
        json_t *jn_service_descriptor = kw_get_dict_value(0, jn_yuno, "service_descriptor", 0, 0);

        /*  SEVEN pairs, seven "s:s": with six, json_pack stopped at the
         *  sixth and dropped yuneta_version without a word.  */
        json_t *jn_basic_info = json_pack("{s:s, s:s, s:s, s:s, s:s, s:s, s:s}",
            "role", __yuno_role__,
            "name", __yuno_name__,
            "alias", __yuno_tag__,
            "version", __yuno_version__,
            "date", __app_datetime__,
            "description", __app_doc__,
            "yuneta_version", YUNETA_VERSION
        );
        if(jn_basic_info) {
            size_t flags = JSON_INDENT(4);
            if(jn_tags) {
                json_object_set(jn_basic_info, "tags", jn_tags);
            } else {
                json_object_set_new(jn_basic_info, "tags", json_array());
            }
            if(jn_required_services) {
                json_object_set(jn_basic_info, "required_services", jn_required_services);
            } else {
                json_object_set_new(jn_basic_info, "required_services", json_array());
            }
            if(jn_public_services) {
                json_object_set(jn_basic_info, "public_services", jn_public_services);
            } else {
                json_object_set_new(jn_basic_info, "public_services", json_array());
            }
            if(jn_service_descriptor) {
                json_object_set(jn_basic_info, "service_descriptor", jn_service_descriptor);
            } else {
                json_object_set_new(jn_basic_info, "service_descriptor", json_array());
            }

            json_object_set_new(jn_basic_info, "build", yuneta_build_facts());

            json_dumpf(jn_basic_info, stdout, flags);
            printf("\n");
            JSON_DECREF(jn_basic_info)
        }
        exit(0);
    }

    /*------------------------------------------------*
     *  Register gclasses
     *------------------------------------------------*/
    result += yunetas_register_c_core();
    if(result < 0) {
        // Core gclass must be perfect
        exit(-1);
    }

    if(register_yuno_and_more) {
        // A refused gclass of the yuno stops it, as a refused one of the core does
        int ret = register_yuno_and_more();
        if(ret < 0) {
            gobj_log_error(0, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "register_yuno_and_more() FAILED: a gclass of the yuno was refused, the yuno exits",
                "result",       "%d", ret,
                NULL
            );
            exit(-1);
        }
        result += ret;
    }

    /*------------------------------------------------------------*
     *  Global traces asked on the command line.
     *
     *  Applied here, after every gclass is registered and after
     *  register_yuno_and_more() has had its say, so the yuno's own
     *  gobj_set_gclass_no_trace() calls keep silencing what they
     *  silence, and so the traces are already live when the first
     *  service starts.  C_YUNO's mt_create then restores the levels
     *  the user persisted, and a persisted scope REPLACES what was
     *  there, these included -- so process() applies them once more
     *  right after the yuno is created: what is asked on the command
     *  line wins.
     *------------------------------------------------------------*/
    for(int i = 0; i < arguments.global_traces_count; i++) {
        int list_size = 0;
        const char **levels = split2(arguments.global_traces[i], ",", &list_size);
        for(int j = 0; j < list_size; j++) {
            if(strcmp(levels[j], "list") == 0) {
                json_t *jn_levels = gobj_repr_global_trace_levels();
                json_t *jn_internals = json_array_get(jn_levels, 0);
                json_t *jn_trace_levels = json_object_get(jn_internals, "trace_levels");
                printf("Available global trace levels:\n");
                const char *name;
                json_t *jn_description;
                json_object_foreach(jn_trace_levels, name, jn_description) {
                    printf("    %-18s %s\n", name, json_string_value(jn_description));
                }
                json_decref(jn_levels);
                split_free2(levels);
                exit(0);
            }
            if(gobj_set_global_trace(levels[j], TRUE) < 0) {
                // Error already logged
                printf("Unknown global trace level '%s', "
                    "use --global-trace=list to see them\n", levels[j]);
                split_free2(levels);
                exit(-1);
            }
        }
        split_free2(levels);
        __cli_global_traces__[__cli_global_traces_count__++] = arguments.global_traces[i];
    }

    /*------------------------------------------------*
     *          Run
     *------------------------------------------------*/
    if(__as_daemon__) {
        daemon_run(
            process,
            get_process_name(),
            work_dir,
            domain_dir,
            cleaning_fn
        );
        return gobj_get_exit_code();

    } else {
        if(__auto_kill_time__) {
            /* kill in x seconds, to debug exit in kdevelop */
            alarm(__auto_kill_time__);
        }
        process(get_process_name(), work_dir, domain_dir, cleaning_fn);
        if(__memory_not_freed__) {
            // The audit logged it: a process run in the foreground (a test) ends with an error
            return -1;
        }
        if(__auto_kill_time__ && alarm(0) == 0) {
            // No alarm is pending: it ended the process, and what a test had to do is not done
            print_error(0, "ended by set_auto_kill_time(), after %d seconds", __auto_kill_time__);
            return -1;
        }
        return result;
    }
}

/***************************************************************************
 *  The global traces of the command line, once more: the yuno's mt_create
 *  has just replaced the global scope with the persisted one, if any.
 *  They were validated at start up, so they cannot fail here.
 ***************************************************************************/
PRIVATE void reapply_cli_global_traces(void)
{
    for(int i = 0; i < __cli_global_traces_count__; i++) {
        int list_size = 0;
        const char **levels = split2(__cli_global_traces__[i], ",", &list_size);
        for(int j = 0; j < list_size; j++) {
            if(gobj_set_global_trace(levels[j], TRUE) < 0) {
                // Error already logged
            }
        }
        split_free2(levels);
    }
}

/***************************************************************************
 *                      Process
 ***************************************************************************/
PRIVATE void process(
    const char *process_name,
    const char *work_dir,
    const char *domain_dir,
    void (*cleaning_fn)(void)
)
{
    gobj_log_info(0,0,
        "msgset",       "%s", MSGSET_STARTUP,
        "msg",          "%s", "Starting yuno",
        "process_name", "%s", process_name,
        "work_dir",     "%s", work_dir,
        "domain_dir",   "%s", domain_dir,
        "node_owner",   "%s", __node_owner__,
        "realm_id",     "%s", __realm_id__,
        "realm_owner",  "%s", __realm_owner__,
        "realm_role",   "%s", __realm_role__,
        "realm_name",   "%s", __realm_name__,
        "realm_env",    "%s", __realm_env__,
        "yuno_role",    "%s", __yuno_role__,
        "id",           "%s", __yuno_id__,
        "yuno_name",    "%s", __yuno_name__,
        "yuno_tag",     "%s", __yuno_tag__,
        "version",      "%s", __yuno_version__,
        "date",         "%s", __app_datetime__,
        "pid",          "%d", getpid(),
        "watcher_pid",  "%d", get_watcher_pid(),
        "description",  "%s", __app_doc__,
        NULL
    );

    rotatory_flush(0);

    /*------------------------------------------------*
     *          Create main process yuno
     *------------------------------------------------*/
    json_t *kw_yuno = json_pack(
        "{s:i, s:i, s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s}",
        "pid",          getpid(),
        "watcher_pid",  get_watcher_pid(),
        "process",      get_process_name(),
        "hostname",     get_hostname(),
        "node_uuid",    node_uuid(),
        "node_owner",   __node_owner__,
        "realm_id",     __realm_id__,
        "realm_owner",  __realm_owner__,
        "realm_role",   __realm_role__,
        "realm_name",   __realm_name__,
        "realm_env",    __realm_env__,
        "yuno_id",      __yuno_id__,
        "yuno_tag",     __yuno_tag__,
        "yuno_role",    __yuno_role__,
        "yuno_name",    __yuno_name__,
        "yuno_version", __yuno_version__
    );

    json_object_update_new(kw_yuno,
        json_pack("{s:s, s:s, s:s, s:s, s:s}",
            "work_dir",     work_dir,
            "domain_dir",   domain_dir,
            "appName",      __app_name__,
            "appDesc",      __app_doc__,
            "appDate",      __app_datetime__
        )
    );
    json_t *jn_yuno = kw_get_dict(0,
        __jn_config__,
        "yuno",
        0,
        0
    );
    json_object_update_missing(kw_yuno, jn_yuno);

    hgobj yuno = __yuno_gobj__ = gobj_create_yuno(__yuno_name__, C_YUNO, kw_yuno);
    if(!yuno) {
        gobj_log_error(0,0,
            "gobj",         "%s", __FILE__,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_RUNTIME,
            "msg",          "%s", "gobj_create_yuno() FAILED",
            "role",         "%s", __yuno_role__,
            NULL
        );
        exit(0); // Exit with 0 to avoid that watcher restart yuno.
    }
    reapply_cli_global_traces();

    /*------------------------------------------------*
     *          Create services
     *------------------------------------------------*/
    json_t *jn_services = kw_get_list(0,
        __jn_config__,
        "services",
        0,
        0
    );
    if(jn_services) {
        size_t index;
        json_t *jn_service_tree;
        json_array_foreach(jn_services, index, jn_service_tree) {
            if(!json_is_object(jn_service_tree)) {
                gobj_log_error(yuno, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_PARAMETER,
                    "msg",          "%s", "service config MUST BE an json object",
                    "index",        "%d", index,
                    NULL
                );
                continue;
            }
            const char *service_name = kw_get_str(0, jn_service_tree, "name", 0, 0);
            if(empty_string(service_name)) {
                gobj_log_error(yuno, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_PARAMETER,
                    "msg",          "%s", "service without name",
                    "index",        "%d", index,
                    NULL
                );
                gobj_trace_json(0, jn_service_tree, "service without name");
                continue;
            }
            json_incref(jn_service_tree);
            if(!gobj_service_factory(service_name, jn_service_tree)) {
                gobj_log_error(yuno, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_INTERNAL,
                    "msg",          "%s", "Cannot create factory service",
                    "service",      "%s", service_name,
                    NULL
                );
            }
        }
    }

    /*------------------------*
     *  Run services and yuno
     *------------------------*/
    run_services();

    /*-----------------------------------*
     *      Run main event loop
     *-----------------------------------*/
    /*
     *  Forever loop. Returning is because someone order to stop with set_yuno_must_die()
     */
    yev_loop_run(yuno_event_loop(), -1);

    /*------------------*
     *  Stop services
     *------------------*/
    stop_services();

    /*---------------------------*
     *      End
     *---------------------------*/
    gobj_end(); // De-initialize the gobj's system, destroy yuno and free resources

    yev_loop_stop(yuno_event_loop());
    // yev_loop_run_once(yuno_event_loop());  // Give an opportunity to close
    yuno_event_destroy();

    json_decref(__jn_config__);
    if(cleaning_fn) {
        cleaning_fn();
    }
    print_track_mem();
    __memory_not_freed__ = get_cur_system_memory() != 0;

    /*
     *  The file log handlers write through the rotatory handles: close
     *  them LAST. Up to 7.25.4 this ran before cleaning_fn() and
     *  print_track_mem(), and what they logged (the leak report among
     *  it) went to freed handles and never reached the log file.
     *  The rotatory memory is system memory, out of the leak count.
     */
    rotatory_end();
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC void set_auto_kill_time(int seconds)
{
    __auto_kill_time__ = seconds;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC BOOL yuneta_is_daemon(void)
{
    return __as_daemon__? TRUE:FALSE;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *yuneta_json_config(void) // It's NOT yours
{
    return __jn_config__;
}

/***************************************************************************
 *  How this binary was built. The text is an object made at its link
 *  (tools/cmake/link_build_facts.cmake); weak, because a binary linked
 *  without project.cmake has none.
 ***************************************************************************/
extern const char yuneta_build_facts_text[] __attribute__((weak));

PUBLIC json_t *yuneta_build_facts(void) // It's yours
{
    if(!yuneta_build_facts_text) {
        return json_object();
    }
    json_t *jn_facts = legalstring2json(yuneta_build_facts_text, TRUE);
    if(!jn_facts) {
        // Error already logged
        return json_object();
    }
    /*
     *  Asked to the process and not to the build: with no interpreter
     *  (ld.so) loaded, it is static
     */
    json_object_set_new(jn_facts, "static", json_boolean(getauxval(AT_BASE) == 0));
    return jn_facts;
}
