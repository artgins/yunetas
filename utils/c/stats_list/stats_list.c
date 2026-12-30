/****************************************************************************
 *          STATS_LIST.C
 *
 *          List the history of the statistics: the stores that wstats_*()
 *          writes (tr2_stats.h), as the one of the agent. It opens them as a
 *          replica: the yuno that writes goes on.
 *
 *          Copyright (c) 2018 Niyamaka.
 *          Copyright (c) 2024-2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <stdio.h>
#include <time.h>
#include <errno.h>
#include <locale.h>
#include <stdint.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>
#include <sys/resource.h>

#include <yunetas.h>

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define NAME        "stats_list"
#define DOC         "List the history of the statistics of a store."

#define VERSION     YUNETA_VERSION
#define SUPPORT     "<support at artgins.com>"
#define DATETIME    __DATE__ " " __TIME__

/***************************************************************************
 *              Structures
 ***************************************************************************/
/*
 *  Used by main to communicate with parse_opt.
 */
#define MIN_ARGS 0
#define MAX_ARGS 0
struct arguments
{
    char *args[MAX_ARGS+1];     /* positional args */

    char *path;
    char *group;
    int recursive;
    int raw;
    int verbose;
    int limits;

    char *from_t;
    char *to_t;

    char *variable;
    char *metric;
    char *units;
    char *compute;
    char *step;
    char *keys_file;
};

typedef struct {
    struct arguments *arguments;
    json_int_t from_t;
    json_int_t to_t;
    json_int_t step;
    int stores;         // with statistics
    int metrics;        // of the ones asked
    int groups;         // listed
    int failures;
} list_params_t;

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
static error_t parse_opt (int key, char *arg, struct argp_state *state);

/***************************************************************************
 *      Data
 ***************************************************************************/
struct arguments arguments;
int total_counter = 0;
const char *argp_program_version = NAME " " VERSION;
const char *argp_program_bug_address = SUPPORT;

/* Program documentation. */
static char doc[] = DOC "\v"
    "With no GROUP, the metrics and the groups that the store has. If PATH is not a store, "
    "the stores of statistics below it.\n\n"
    "    stats_list -a /yuneta/store/agent/yuneta_agent.trdb/stats_history\n"
    "    stats_list -a <store> -b __node__ --metric=hours --variable='cpu*' --compute=max --from-t=-7d\n";

/* A description of the arguments we accept. */
static char args_doc[] = "";

/*
 *  The options we understand.
 *  See https://www.gnu.org/software/libc/manual/html_node/Argp-Option-Vectors.html
 */
static struct argp_option options[] = {
/*-name-----------------key-----arg-----------------flags---doc-----------------group */
{0,                     0,      0,                  0,      "Database",         2},
{"path",                'a',    "PATH",             0,      "Directory of the store, or of the stores.",2},
{"group",               'b',    "GROUP",            0,      "Group: in the store of the agent, the id of a yuno or __node__ (the machine).",2},
{"recursive",           'r',    0,                  0,      "The values of all the groups, of all the stores below PATH.",2},
{"keys-file",           24,     "FILE",             0,      "Keys of an encrypted store.",2},

{0,                     0,      0,                  0,      "Presentation",     3},
{"raw",                 10,     0,                  0,      "The values in json: what rstats_get_data() returns, one for each group and metric. The names and --limits are always text.",3},
{"verbose",             'l',    0,                  0,      "Verbose: the time in seconds too, and how long it took.",3},

{0,                     0,      0,                  0,      "Search conditions", 4},
{"from-t",              1,      "TIME",             0,      "From time.",       4},
{"to-t",                2,      "TIME",             0,      "To time.",         4},
{"limits",              3,      0,                  0,      "Show the first and the last time of each group, no values.",4},
{"variable",            21,     "VARIABLE",         0,      "Variables, comma separated. One that ends in * is every name that begins so.",4},
{"metric",              22,     "METRIC",           0,      "Metric, by its name: minutes.",4},
{"units",               23,     "UNITS",            0,      "Metric, by its units: SEC, MIN, HOUR or MDAY.",4},

{0,                     0,      0,                  0,      "Computation",      5},
{"compute",             25,     "COMPUTE",          0,      "What is shown of each point: average (default), min, max, sum or last.",5},
{"step",                26,     "SECONDS",          0,      "Seconds of each point: 86400 is a point for each day. Default: a point for each unit.",5},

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
static error_t parse_opt (int key, char *arg, struct argp_state *state)
{
    /*
     *  Get the input argument from argp_parse,
     *  which we know is a pointer to our arguments structure.
     */
    struct arguments *arguments = state->input;

    switch (key) {
    case 'a':
        arguments->path= arg;
        break;
    case 'b':
        arguments->group= arg;
        break;
    case 'r':
        arguments->recursive = 1;
        break;
    case 10:
        arguments->raw = 1;
        break;
    case 'l':
        arguments->verbose = 1;
        break;

    case 1: // from_t
        arguments->from_t = arg;
        break;
    case 2: // to_t
        arguments->to_t = arg;
        break;

    case 3:
        arguments->limits = 1;
        break;

    case 21:
        arguments->variable = arg;
        break;
    case 22:
        arguments->metric = arg;
        break;
    case 23:
        arguments->units = arg;
        break;
    case 24:
        arguments->keys_file = arg;
        break;
    case 25:
        arguments->compute = arg;
        break;
    case 26:
        arguments->step = arg;
        break;

    case ARGP_KEY_ARG:
        if (state->arg_num >= MAX_ARGS) {
            /* Too many arguments. */
            argp_usage (state);
        }
        arguments->args[state->arg_num] = arg;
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
 *  Logs go to stderr: stdout has only the result, json with --raw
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
 *  A line for each value: "<time>  <variable>  <value>"
 ***************************************************************************/
PRIVATE void print_points(json_t *jn_data, BOOL verbose)
{
    size_t idx; json_t *jn_point;
    json_array_foreach(json_object_get(jn_data, "points"), idx, jn_point) {
        json_int_t t = json_integer_value(json_object_get(jn_point, "t"));
        const char *name; json_t *jn_value;
        json_object_foreach(json_object_get(jn_point, "values"), name, jn_value) {
            if(verbose) {
                printf("%"JSON_INTEGER_FORMAT"  ", t);
            }
            printf("%s  %s  ", json_string_value(json_object_get(jn_point, "t2")), name);
            if(json_is_integer(jn_value)) {
                printf("%"JSON_INTEGER_FORMAT"\n", json_integer_value(jn_value));
            } else if(json_is_real(jn_value)) {
                printf("%.15g\n", json_real_value(jn_value));
            } else {
                printf("null\n");    // its record cannot be read
            }
            total_counter++;
        }
    }
}

/***************************************************************************
 *  The values of a group in a metric, or its limits
 ***************************************************************************/
PRIVATE void list_group(
    list_params_t *list_params,
    json_t *tranger,
    json_t *jn_metric,  // NOT owned
    const char *group
)
{
    struct arguments *args = list_params->arguments;
    const char *metric = json_string_value(json_object_get(jn_metric, "id"));

    json_t *jn_limits = rstats_list_limits(0, tranger, metric, group);
    if(!jn_limits) {
        return;     // not in this metric
    }
    list_params->groups++;

    if(args->limits) {
        char from[90];
        char to[90];
        t2timestamp(from, sizeof(from), (time_t)json_integer_value(json_object_get(jn_limits, "from_t")), FALSE);
        t2timestamp(to, sizeof(to), (time_t)json_integer_value(json_object_get(jn_limits, "to_t")), FALSE);
        printf("Group '%s', metric '%s': from %s to %s, %"JSON_INTEGER_FORMAT" records\n",
            group, metric, from, to, json_integer_value(json_object_get(jn_limits, "rows"))
        );
        JSON_DECREF(jn_limits)
        return;
    }
    JSON_DECREF(jn_limits)

    json_t *jn_variables = json_array();
    int size = 0;
    const char **names = split2(args->variable? args->variable : "", ", ", &size);
    for(int i=0; i<size; i++) {
        json_array_append_new(jn_variables, json_string(names[i]));
    }
    split_free2(names);
    json_t *jn_data = rstats_get_data(0, tranger, metric, group, json_pack("{s:o, s:I, s:I, s:s, s:I}",
        "variables", jn_variables,  // owned
        "from_t", list_params->from_t,
        "to_t", list_params->to_t,
        "compute", args->compute? args->compute : "average",
        "step", list_params->step
    ));
    if(!jn_data) {
        list_params->failures++;    // Error already logged
        return;
    }
    if(json_is_true(json_object_get(jn_data, "load_failed"))) {
        fprintf(stderr, "Points are missing in the group '%s', metric '%s': a file cannot be read\n", group, metric);
        list_params->failures++;
    }
    if(args->raw) {
        char *text = json_dumps(jn_data, JSON_INDENT(4));
        printf("%s\n", text? text : "");
        GBMEM_FREE(text)
        total_counter += (int)json_array_size(json_object_get(jn_data, "points"));
    } else {
        printf("Group '%s', metric '%s' (%s), %s\n",
            group,
            metric,
            json_string_value(json_object_get(jn_metric, "units")),
            json_string_value(json_object_get(jn_data, "compute"))
        );
        print_points(jn_data, args->verbose);
        printf("\n");
    }
    JSON_DECREF(jn_data)
}

/***************************************************************************
 *  A store of timeranger2. Not one of statistics: nothing is said.
 ***************************************************************************/
PRIVATE void list_store(list_params_t *list_params, const char *path)
{
    struct arguments *args = list_params->arguments;

    char directory[PATH_MAX];
    snprintf(directory, sizeof(directory), "%s", path);
    char *database = pop_last_segment(directory);
    json_t *tranger = tranger2_startup(0, json_pack("{s:s, s:s, s:b, s:i}",
        "path", directory,
        "database", database? database : "",
        "master", 0,
        "on_critical_error", 0
    ), 0);
    if(!tranger) {
        list_params->failures++;    // Error already logged
        return;
    }
    if(args->keys_file && tranger2_set_keys_from_file(tranger, args->keys_file) < 0) {
        list_params->failures++;    // Error already logged
    }

    json_t *jn_metrics = rstats_list_metrics(0, tranger);
    if(json_array_size(jn_metrics) > 0) {
        list_params->stores++;
        if(!args->raw) {
            printf("Stats store '%s'\n", path);
        }
    }
    BOOL only_names = !args->group && !args->recursive && !args->limits;
    size_t idx; json_t *jn_metric;
    json_array_foreach(jn_metrics, idx, jn_metric) {
        const char *metric = json_string_value(json_object_get(jn_metric, "id"));
        const char *units = json_string_value(json_object_get(jn_metric, "units"));
        if((args->metric && strcmp(args->metric, metric) != 0) ||
                (args->units && strcasecmp(args->units, units) != 0)) {
            continue;
        }
        list_params->metrics++;
        if(args->group) {
            list_group(list_params, tranger, jn_metric, args->group);
            continue;
        }
        if(only_names) {
            printf("  Metric '%s' (%s)\n", metric, units);
        }
        json_t *jn_groups = rstats_list_groups(0, tranger, metric);
        size_t idx_group; json_t *jn_group;
        json_array_foreach(jn_groups, idx_group, jn_group) {
            if(only_names) {
                printf("    Group '%s'\n", json_string_value(jn_group));
                list_params->groups++;
            } else {
                list_group(list_params, tranger, jn_metric, json_string_value(jn_group));
            }
        }
        JSON_DECREF(jn_groups)
    }
    JSON_DECREF(jn_metrics)
    tranger2_shutdown(tranger);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE BOOL list_store_cb(
    hgobj gobj,
    void *user_data,
    wd_found_type type,     // type found
    char *fullpath,         // directory+filename found
    const char *directory,  // directory of found filename
    char *name,             // dname[255]
    int level,              // level of tree where file found
    wd_option opt           // option parameter
)
{
    list_store(user_data, directory);
    return TRUE; // to continue
}

/***************************************************************************
 *  Return 0, or -1 when there is nothing to list or something failed
 ***************************************************************************/
PRIVATE int list_stats(list_params_t *list_params)
{
    struct arguments *args = list_params->arguments;

    if(!is_directory(args->path)) {
        fprintf(stderr, "Path not found: '%s'\n\n", args->path);
        return -1;
    }
    char path[PATH_MAX];
    if(!realpath(args->path, path)) {   // "db" is ./db: a store has its directory and its name
        fprintf(stderr, "Path not found: '%s', %s\n\n", args->path, strerror(errno));
        return -1;
    }
    if(file_exists(path, "__timeranger2__.json")) {
        list_store(list_params, path);
    } else {
        walk_dir_tree(
            0,
            path,
            "^__timeranger2__\\.json$",
            WD_RECURSIVE|WD_MATCH_REGULAR_FILE,
            list_store_cb,
            list_params
        );
    }
    if(list_params->stores == 0) {
        fprintf(stderr, "No store of statistics in '%s'\n\n", path);
        return -1;
    }
    if(list_params->metrics == 0 && (args->metric || args->units)) {
        fprintf(stderr, "Metric not found: '%s'\n\n", args->metric? args->metric : args->units);
        return -1;
    }
    if(list_params->groups == 0 && args->group) {
        fprintf(stderr, "Group not found: '%s'\n\n", args->group);
        return -1;
    }
    return list_params->failures? -1 : 0;
}

/***************************************************************************
 *  A TIME argument, in seconds, read by the rule timeranger2 reads a time
 *  bound with (tranger2_time_of_text()): the text of a JSON integer is
 *  that integer, a text written as another number is refused, another
 *  text is a date, and one that is no date is refused, saying why. Up to
 *  7.29.3 this tool had a reader of its own (all_numbers() + atoll()):
 *  "007" was 7, " 5" and "1,5" dates (the 5th, May 1), "-5" refused as
 *  no date.
 ***************************************************************************/
PRIVATE json_int_t time_of_arg(const char *option, const char *text)
{
    json_int_t value;
    const char *why = NULL;
    if(tranger2_time_of_text(text, FALSE, FALSE, &value, &why) < 0) {
        fprintf(stderr, "TIME of --%s refused, %s: '%s'\n\n", option, why, text);
        exit(-1);
    }
    return value;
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
    MEM_MAX_SYSTEM_MEMORY *= 90LL;  // Coge el 90% de la memoria
    uint64_t MEM_MAX_BLOCK = (MEM_MAX_SYSTEM_MEMORY / sizeof(md2_record_ex_t)) * sizeof(md2_record_ex_t);
    MEM_MAX_BLOCK = MIN(1*1024*1024*1024LL, MEM_MAX_BLOCK);  // 1*G max

    gbmem_setup(
        MEM_MAX_BLOCK,  // max_block, largest memory block
        MEM_MAX_SYSTEM_MEMORY  // max_system_memory, maximum system memory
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

    /*--------------------------------*
     *      Log handlers
     *--------------------------------*/
    gobj_log_register_handler("stderr", 0, stderr_write, stderr_fwrite);
    gobj_log_add_handler("stderr", "stderr", LOG_OPT_UP_WARNING, 0);

    /*----------------------------------*
     *  What is asked
     *----------------------------------*/
    list_params_t list_params;
    memset(&list_params, 0, sizeof(list_params));
    list_params.arguments = &arguments;

    if(arguments.from_t) {
        list_params.from_t = time_of_arg("from-t", arguments.from_t);
    }
    if(arguments.to_t) {
        list_params.to_t = time_of_arg("to-t", arguments.to_t);
    }
    if(arguments.step) {
        char *end = NULL;
        errno = 0;
        long long step = strtoll(arguments.step, &end, 10);
        if(errno != 0 || end == arguments.step || *end || step < 0) {
            fprintf(stderr, "SECONDS of --step refused, not a number of seconds: '%s'\n\n", arguments.step);
            exit(-1);
        }
        list_params.step = (json_int_t)step;
    }
    static const char *computes[] = {"average", "min", "max", "sum", "last", 0};
    if(arguments.compute && !str_in_list(computes, arguments.compute, FALSE)) {
        fprintf(stderr, "COMPUTE is none of average, min, max, sum, last: '%s'\n\n", arguments.compute);
        exit(-1);
    }
    static const char *units[] = {"SEC", "MIN", "HOUR", "MDAY", 0};
    if(arguments.units && !str_in_list(units, arguments.units, TRUE)) {
        fprintf(stderr, "UNITS is none of SEC, MIN, HOUR, MDAY: '%s'\n\n", arguments.units);
        exit(-1);
    }

    /*------------------------*
     *      Do your work
     *------------------------*/
    time_measure_t time_measure;
    MT_START_TIME(time_measure)

    if(empty_string(arguments.path)) {
        fprintf(stderr, "What Statistics path?\n");
        fprintf(stderr, "You must supply --path (-a) option\n\n");
        exit(-1);
    }

    struct rlimit rl;
    if (getrlimit(RLIMIT_NOFILE, &rl) == 0) {
        if(rl.rlim_cur < 200000) {
            rl.rlim_cur = 200000;
            rl.rlim_max = 200000;
            setrlimit(RLIMIT_NOFILE, &rl);
        }
    }

    int ret = list_stats(&list_params);

    /*-------------------------------------*
     *  Print times
     *-------------------------------------*/
    if(arguments.verbose) {
        MT_INCREMENT_COUNT(time_measure, total_counter)
        MT_PRINT_TIME(time_measure, "list stats")
    }

    gobj_end();

    return ret < 0? 1 : 0;
}
