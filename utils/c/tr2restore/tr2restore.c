/****************************************************************************
 *          tr2restore.c
 *
 *          Restore a copy of a timeranger2 store, one made by copy-store or
 *          by copy_at of C_TRANGER (tranger2_open_copy()).
 *
 *          The copy is looked at first, each file of its list, and then its
 *          bytes are copied in a directory that must not exist: the store of
 *          before is moved away by hand, never overwritten. The new
 *          directory has its name only when it is whole and in the disk.
 *
 *          The manifest of the copy goes to stdout, one json document; what
 *          happens and the logs go to stderr.
 *          Exit code: 0 done (with --check, the copy is good), 1 not.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <stdio.h>
#include <stdarg.h>
#include <limits.h>
#include <argp-standalone.h>
#include <time.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>

#include <gobj.h>
#include <helpers.h>
#include <kwid.h>
#include <timeranger2.h>

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define NAME        "tr2restore"
#define DOC         "Restore a copy of a timeranger2 store (copy-store of C_TRANGER) in " \
                    "DIRECTORY, that must not exist. COPY is <copy_directory>/<database>/<copy_id>. " \
                    "With --check, only look that the copy is good."

#define VERSION     YUNETA_VERSION
#define SUPPORT     "<support at artgins.com>"
#define DATETIME    __DATE__ " " __TIME__

#define EXIT_ERROR  1

/***************************************************************************
 *              Structures
 ***************************************************************************/
/*
 *  Used by main to communicate with parse_opt.
 */
#define MIN_ARGS 1
#define MAX_ARGS 2
struct arguments {
    char *args[MAX_ARGS+1];     /* positional args */
    int check;
};

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE void yuno_catch_signals(void);
static error_t parse_opt (int key, char *arg, struct argp_state *state);

/***************************************************************************
 *      Data
 ***************************************************************************/
const char *argp_program_version = NAME " " VERSION;
const char *argp_program_bug_address = SUPPORT;

/* Program documentation. */
static char doc[] = DOC;

/* A description of the arguments we accept. */
static char args_doc[] = "COPY DIRECTORY\n--check COPY";

/*
 *  The options we understand.
 *  See https://www.gnu.org/software/libc/manual/html_node/Argp-Option-Vectors.html
 */
static struct argp_option options[] = {
/*-name-----------------key-----arg-----------------flags---doc-----------------group */
{"check",               'c',    0,                  0,      "Look that every file of the copy is there and is not shorter than its list says. Nothing is written.", 1},
{0}
};

/* Our argp parser. */
static struct argp argp = {
    options,
    parse_opt,
    args_doc,
    doc,
    0,
    0,
    0
};

/***************************************************************************
 *  Parse a single option
 ***************************************************************************/
static error_t parse_opt(int key, char *arg, struct argp_state *state)
{
    /*
     *  Get the input argument from argp_parse,
     *  which we know is a pointer to our arguments structure.
     */
    struct arguments *arguments_ = state->input;

    switch (key) {
    case 'c':
        arguments_->check = 1;
        break;

    case ARGP_KEY_ARG:
        if (state->arg_num >= MAX_ARGS) {
            /* Too many arguments_. */
            argp_usage (state);
        }
        arguments_->args[state->arg_num] = arg;
        break;

    case ARGP_KEY_END:
        if (state->arg_num != (arguments_->check? 1: 2)) {
            /* COPY and DIRECTORY, or --check and COPY */
            argp_usage (state);
        }
        break;

    default:
        return ARGP_ERR_UNKNOWN;
    }
    return 0;
}

/***************************************************************************
 *  Logs go to stderr: stdout carries only the json result
 ***************************************************************************/
PRIVATE int stderr_write(void *h, int priority, const char *bf, size_t len)
{
    if(len > 0) {
        fwrite(bf, 1, len, stderr);
        fputc('\n', stderr);
    }
    return 0;
}

PRIVATE int stderr_fwrite(void *h, int priority, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    return 0;
}

/***************************************************************************
 *  What the copy is, for the person that restores it
 ***************************************************************************/
PRIVATE void say_copy(json_t *jn_manifest)
{
    char date[90] = "";
    time_t t = (time_t)kw_get_int(0, jn_manifest, "t", 0, 0);
    struct tm tm;
    if(gmtime_r(&t, &tm)) {
        strftime(date, sizeof(date), "%Y-%m-%dT%H:%M:%SZ", &tm);
    }
    const char *min_read_version = kw_get_str(0, jn_manifest, "min_read_version", "", 0);
    fprintf(stderr, "%s: a good copy of the store '%s' as it was at %s: %lld files, %lld bytes\n",
        NAME,
        kw_get_str(0, jn_manifest, "database", "", 0),
        date,
        (long long)kw_get_int(0, jn_manifest, "files", 0, 0),
        (long long)kw_get_int(0, jn_manifest, "bytes", 0, 0)
    );
    if(kw_get_bool(0, jn_manifest, "encrypted", 0, 0)) {
        fprintf(stderr, "%s: the store is encrypted: its keys are NOT in the copy\n", NAME);
    }
    if(!empty_string(min_read_version)) {
        fprintf(stderr, "%s: only a yuno of the SDK %s or of a later one can read it\n", NAME, min_read_version);
    }
}

/***************************************************************************
 *                      Main
 ***************************************************************************/
int main(int argc, char *argv[])
{
    struct arguments arguments;

    /*
     *  Default values
     */
    memset(&arguments, 0, sizeof(arguments));

    /*
     *  Parse arguments
     */
    argp_parse(&argp, argc, argv, 0, 0, &arguments);

    /*----------------------------------*
     *      Startup gobj system
     *----------------------------------*/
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

#ifndef CONFIG_BUILD_TYPE_RELEASE
    init_backtrace_with_backtrace(argv[0]);
    set_show_backtrace_fn(show_backtrace_with_backtrace);
#endif

    uint64_t MEM_MAX_SYSTEM_MEMORY = free_ram_in_kb() * 1024LL;
    MEM_MAX_SYSTEM_MEMORY /= 100LL;
    MEM_MAX_SYSTEM_MEMORY *= 90LL;  // 90% of the free memory: the list of the directories of a store of many keys

    gbmem_setup(
        MEM_MAX_SYSTEM_MEMORY,  // max_block, largest memory block
        MEM_MAX_SYSTEM_MEMORY   // max_system_memory, maximum system memory
    );
    gobj_start_up(
        argc,
        argv,
        NULL, // jn_global_settings
        NULL, // persistent_attrs
        NULL, // global_command_parser
        NULL, // global_stats_parser
        NULL, // global_authz_checker
        NULL  // global_authentication_parser
    );

    yuno_catch_signals();

    /*--------------------------------*
     *      Log handlers
     *--------------------------------*/
    gobj_log_register_handler("stderr", 0, stderr_write, stderr_fwrite);
    gobj_log_add_handler("stderr", "stderr", LOG_OPT_UP_WARNING, 0);

    /*
     *  First the whole copy, so a bad one writes nothing
     */
    int exit_code = EXIT_ERROR;
    json_t *jn_manifest = tranger2_restore_copy(0, arguments.args[0], NULL);
    if(jn_manifest) {
        say_copy(jn_manifest);
        if(!arguments.check) {
            JSON_DECREF(jn_manifest)
            jn_manifest = tranger2_restore_copy(0, arguments.args[0], arguments.args[1]);
        }
    }
    if(jn_manifest) {
        exit_code = 0;
        if(!arguments.check) {
            fprintf(stderr, "%s: restored in '%s'\n", NAME, arguments.args[1]);
        }
        char *s = json_dumps(jn_manifest, JSON_INDENT(4));
        if(s) {
            printf("%s\n", s);
            GBMEM_FREE(s)
        }
        JSON_DECREF(jn_manifest)
    } else {
        // Error already logged
        fprintf(stderr, "%s: %s\n", NAME, arguments.check?
            "the copy is not good": "NOT restored, there is no new directory");
    }

    gobj_end();

    return exit_code;
}

/***************************************************************************
 *      Signal handlers
 ***************************************************************************/
PRIVATE void quit_sighandler(int sig)
{
    exit(EXIT_ERROR);
}

PRIVATE void yuno_catch_signals(void)
{
    struct sigaction sigIntHandler;

    signal(SIGPIPE, SIG_IGN);

    memset(&sigIntHandler, 0, sizeof(sigIntHandler));
    sigIntHandler.sa_handler = quit_sighandler;
    sigemptyset(&sigIntHandler.sa_mask);
    sigIntHandler.sa_flags = SA_NODEFER|SA_RESTART;
    sigaction(SIGQUIT, &sigIntHandler, NULL);
    sigaction(SIGINT, &sigIntHandler, NULL);    // ctrl+c
    sigaction(SIGTERM, &sigIntHandler, NULL);
}
