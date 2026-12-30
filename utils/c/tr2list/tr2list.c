/****************************************************************************
 *          tr2list.c
 *
 *          List messages of tranger database
 *
 *          Copyright (c) 2024-2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <stdio.h>
#include <argp-standalone.h>
#include <time.h>
#include <signal.h>
#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>
#include <sys/resource.h>

#include <gobj.h>
#include <testing.h>
#include <helpers.h>
#include <kwid.h>
#include <timeranger2.h>
#include <yev_loop.h>

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define APP         "tr2list"
#define DOC \
    "List messages of TimeRanger2 database." \
    "\v" /* argp: everything after \v appears AFTER the options block */ \
    "TIME values are read as timeranger2 reads a time bound, by ONE rule\n" \
    "(tranger2_time_of_text()): the text of a JSON integer,\n" \
    "-?(0|[1-9][0-9]*), is taken as it is in the topic's own unit (seconds,\n" \
    "or milliseconds for t on an sf_t_ms topic and for tm on an sf_tm_ms\n" \
    "one; a negative one counts back from the key's last record:\n" \
    "--from-t=-86400 is its last day). A text written as another number is\n" \
    "refused, never read as a date: blanks around it (' 5'), leading zeros\n" \
    "('007'), a '+', decimals, an exponent, a decimal comma ('10.5', '1E5',\n" \
    "'1,5'), or digits in groups ('5 5'); so is a text with a comma between\n" \
    "digits ('1,5 days ago') or digit words in a row ('5 5 ago'), but day\n" \
    "month year ('01 10 2026'). Any other text is a date parsed\n" \
    "by approxidate() (grammar in helpers.h) and taken to that unit, topic\n" \
    "by topic (an end bound takes its whole second). A text that is no date\n" \
    "is refused. '' is no bound.\n" \
    "Accepted forms:\n" \
    "  units    : seconds, minutes, hours, days, weeks, months, years\n" \
    "             with a count and optional 'ago'\n" \
    "             examples: '1.day', '3 hours', '2 weeks ago', '-1d'\n" \
    "  short    : 1s, 1m, 1h, 1d, 1w, 1M, 1y -- also 1sec, 1mi/1min,\n" \
    "             1hr, 1mo, 1wk, 1yr. Lowercase 'm' = minute, uppercase\n" \
    "             'M' = month (other unit letters case-insensitive).\n" \
    "  specials : now, yesterday, noon, midnight, tea, AM, PM, never\n" \
    "             number-words zero..ten, 'last <weekday>'\n" \
    "  absolute : '2026-05-11', 'May 11', weekday names, etc.\n" \
    "Use --dry-run to verify the resolved timestamp before searching."

#define VERSION     YUNETA_VERSION
#define SUPPORT     "<support at artgins.com>"
#define DATETIME    __DATE__ " " __TIME__

/***************************************************************************
 *              Structures
 ***************************************************************************/

/***************************************************************************
 *              Arguments
 ***************************************************************************/
#define MIN_ARGS 1
#define MAX_ARGS 1
struct arguments {
    char *args[MAX_ARGS+1];     /* positional args */

    char *path;
    int recursive;
    char *mode;
    char *fields;
    int print_local_time;
    int verbose;
    int show_md2;

    char *from_t;
    char *to_t;

    char *from_rowid;
    char *to_rowid;

    char *user_flag_mask_set;
    char *user_flag_mask_notset;

    char *system_flag_mask_set;
    char *system_flag_mask_notset;

    char *key;
    char *notkey;

    char *from_tm;
    char *to_tm;

    char *rkey;
    char *filter;

    int list_databases;

    int dry_run;
    int follow;
    char *key_file;
    char *groups_dir;
};

const char *argp_program_version = APP " " VERSION;
const char *argp_program_bug_address = SUPPORT;

/* Program documentation. */
static char doc[] = DOC;

/* A description of the arguments we accept. */
static char args_doc[] = "PATH";

/*
 *  The options we understand.
 *  See https://www.gnu.org/software/libc/manual/html_node/Argp-Option-Vectors.html
 */
static struct argp_option options[] = {
/*-name-----------------key-----arg-----------------flags---doc-----------------group */
{0,                     0,      0,                  0,      "Database",         2},
{"recursive",           'r',    0,                  0,      "List recursively.",  2},
{"print-local-time",    't',    0,                  0,      "Print in local time", 2},

{0,                     0,      0,                  0,      "Presentation",     3},
{"verbose",             'l',    "LEVEL",            0,      "Verbose level (empty=total, 0=metadata, 1=metadata, 2=metadata+path, 3=metadata+record)", 3},
{"mode",                'm',    "MODE",             0,      "Mode: form or table", 3},
{"fields",              'f',    "FIELDS",           0,      "Print only this fields", 3},
{"show_md2",            'd',    0,                  0,      "Show __md_tranger__ in records", 3},

{0,                     0,      0,                  0,      "Search conditions", 4},
{"from-t",              1,      "TIME",             0,      "From time.",       4},
{"to-t",                2,      "TIME",             0,      "To time.",         4},
{"from-rowid",          4,      "TIME",             0,      "From rowid.",      5},
{"to-rowid",            5,      "TIME",             0,      "To rowid.",        5},

{"user-flag-set",       9,      "MASK",             0,      "Mask of User Flag set.",   6},
{"user-flag-not-set",   10,     "MASK",             0,      "Mask of User Flag not set.",6},

{"system-flag-set",     13,     "MASK",             0,      "Mask of System Flag set.",   7},
{"system-flag-not-set", 14,     "MASK",             0,      "Mask of System Flag not set.",7},

{"key",                 15,     "KEY",              0,      "Key.",             9},
{"not-key",             16,     "KEY",              0,      "Not key.",         9},

{"from-tm",             17,     "TIME",             0,      "From msg time.",       10},
{"to-tm",               18,     "TIME",             0,      "To msg time.",         10},

{"rkey",                19,     "RKEY",             0,      "Regular expression of Key.", 11},
{"filter",              20,     "FILTER",           0,      "Filter of fields in json dict string", 11},

{0,                     0,      0,                  0,      "Print", 12},
{"list-databases",      21,     0,                  0,      "List databases.",  12},

{0,                     0,      0,                  0,      "Modes", 13},
{"dry-run",             'n',    0,                  0,      "Show resolved search parameters and exit (no search).", 13},
{"follow",              'F',    0,                  0,      "Keep listening for new records until Ctrl+C (tail -f style). Cannot be combined with --recursive.", 13},

{0,                     0,      0,                  0,      "Encryption", 30},
{"key-file",            400,    "FILE",             0,      "File with the keys of an encrypted store (json, mode 0600, see tranger2_set_keys()). Without it the encrypted records are not read.", 30},
{"groups-dir",          401,    "DIR",              0,      "Directory with the files of keys of the groups of an encrypted store (<group>.keys, of its owner alone, see tranger2_set_groups_dir()). It needs --key-file. Without it the records of the groups are not read.", 30},

{0}
};

static error_t parse_opt(int key, char *arg, struct argp_state *state)
{
    /*
     *  Get the input argument from argp_parse,
     *  which we know is a pointer to our arguments structure.
     */
    struct arguments *arguments_ = state->input;

    switch (key) {
    case 'r':
        arguments_->recursive = 1;
        break;
    case 'l':
        if(arg) {
            arguments_->verbose = atoi(arg);
        }
        break;
    case 't':
        arguments_->print_local_time = 1;
        break;
    case 'm':
        arguments_->mode = arg;
        break;
    case 'f':
        arguments_->fields = arg;
        break;
    case 'd':
        arguments_->show_md2 = 1;
        break;

    case 1: // from_t
        arguments_->from_t = arg;
        break;
    case 2: // to_t
        arguments_->to_t = arg;
        break;

    case 4: // from_rowid
        arguments_->from_rowid = arg;
        break;
    case 5: // to_rowid
        arguments_->to_rowid = arg;
        break;

    case 9:
        arguments_->user_flag_mask_set = arg;
        break;
    case 10:
        arguments_->user_flag_mask_notset = arg;
        break;

    case 13:
        arguments_->system_flag_mask_set = arg;
        break;
    case 14:
        arguments_->system_flag_mask_notset = arg;
        break;

    case 15:
        arguments_->key = arg;
        break;
    case 16:
        arguments_->notkey = arg;
        break;

    case 17: // from_tm
        arguments_->from_tm = arg;
        break;
    case 18: // to_tm
        arguments_->to_tm = arg;
        break;

    case 19: // rkey
        arguments_->rkey = arg;
        break;

    case 20: // filter
        arguments_->filter= arg;
        break;

    case 21:
        arguments_->list_databases = 1;
        break;

    case 'n':
        arguments_->dry_run = 1;
        break;
    case 'F':
        arguments_->follow = 1;
        break;

    case 400:
        arguments_->key_file = arg;
        break;

    case 401:
        arguments_->groups_dir = arg;
        break;

    case ARGP_KEY_ARG:
        if (state->arg_num >= MAX_ARGS) {
            /* Too many arguments_. */
            argp_usage (state);
        }
        arguments_->args[state->arg_num] = arg;
        break;

    case ARGP_KEY_END:
        if (state->arg_num < MIN_ARGS) {
            /* Not enough arguments_. */
            argp_usage (state);
        }
        break;

    default:
        return ARGP_ERR_UNKNOWN;
    }
    return 0;
}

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
struct arguments arguments;

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE void yuno_catch_signals(void);
PRIVATE int list_topics(const char *path);
PRIVATE int list_messages(const char *path, const char *database, const char *topic);
PRIVATE int search_topics(const char *path, const char *topic_filter);
PRIVATE int search_by_databases(const char *path, const char *topic_filter);
PRIVATE int search_by_paths(const char *input_path, const char *topic_filter);

/***************************************************************************
 *      Data
 ***************************************************************************/
yev_loop_h yev_loop;
int time2exit = 10;
int total_counter = 0;
int partial_counter = 0;
int lists_refused = 0;  // topics whose list was refused: the exit code is 1
json_t *match_cond = 0;

int verbose = 0;
BOOL table_mode = FALSE;

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE BOOL list_db_cb(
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
    char *p = strrchr(fullpath, '/');
    if(p) {
        *p = 0;
    }
    char topic_path[PATH_MAX];
    snprintf(topic_path, sizeof(topic_path), "%s", fullpath);
    printf("TimeRanger ==> '%s'\n", fullpath);
    list_topics(topic_path);

    return TRUE; // to continue
}

PRIVATE int list_databases(const char *path)
{
    walk_dir_tree(
        0,
        path,
        "__timeranger2__.json",
        WD_RECURSIVE|WD_MATCH_REGULAR_FILE,
        list_db_cb,
        0
    );
    printf("\n");
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE BOOL list_topic_cb(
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
    const char *p = strrchr(directory, '/');
    if(p) {
        printf("        %s\n", p+1);
    } else {
        printf("        %s\n", directory);
    }
    return TRUE; // to continue
}

PRIVATE int list_topics(const char *path)
{
    printf("    Topics:\n");
    walk_dir_tree(
        0,
        path,
        "topic_desc.json",
        WD_RECURSIVE|WD_MATCH_REGULAR_FILE,
        list_topic_cb,
        0
    );
    printf("\n");
    return 0;
}

/***************************************************************************
 *  A new json with the values of `paths` in the record, each under its
 *  path. A record read from disk is a json, not a kw: a top-level
 *  "gbuffer" in it is data. Trimmed as a kw (kw_clone_by_path), its
 *  decref took the integer for a gbuffer and the tool crashed.
 ***************************************************************************/
PRIVATE json_t *fields_of_record(
    json_t *jn_record,  // NOT owned
    const char **paths
)
{
    json_t *jn_fields = json_object();
    for(int i = 0; paths && paths[i]; i++) {
        json_t *jn_value = kw_get_dict_value(0, jn_record, paths[i], 0, 0);
        if(jn_value) {
            json_object_set(jn_fields, paths[i], jn_value);
        }
    }
    return jn_fields;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int load_record_callback(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list, // iterator or rt_list/rt_disk id, don't own
    json_int_t rowid,
    md2_record_ex_t *md_record,
    json_t *jn_record  // must be owned
)
{
    static BOOL first_time = TRUE;
    hgobj gobj = (hgobj)kw_get_int(0, tranger, "gobj", 0, KW_REQUIRED);

    total_counter++;
    partial_counter++;
    char title[1024];

    tranger2_print_md1_record(title, sizeof(title), key, rowid, md_record, arguments.print_local_time);

    if(verbose < 0) {
        JSON_DECREF(jn_record)
        return 0;
    }
    if(verbose == 0) {
        tranger2_print_md0_record(title, sizeof(title), key, rowid, md_record, arguments.print_local_time);
        printf("%s\n", title);
        JSON_DECREF(jn_record)
        return 0;
    }
    if(verbose == 1) {
        printf("%s\n", title);
        JSON_DECREF(jn_record)
        return 0;
    }
    if(verbose == 2) {
        tranger2_print_md2_record(title, sizeof(title), tranger, topic, key, rowid, md_record, arguments.print_local_time);
        printf("%s\n", title);
        JSON_DECREF(jn_record)
        return 0;
    }

    /*
     *  Here is verbose 3
     */
    if(!arguments.show_md2) {
        json_object_del(jn_record, "__md_tranger__");
    }

    if(kw_has_key(match_cond, "filter")) {
        json_t *fields2match = kw_get_dict(gobj, match_cond, "filter", 0, KW_REQUIRED);
        // A filter written by hand names PATHS ("a`b" = field b inside a)
        size_t nkeys = json_object_size(fields2match);
        const char **paths = GBMEM_MALLOC((nkeys + 1) * sizeof(char *));
        size_t np = 0;
        const char *fkey;
        json_t *fval;
        json_object_foreach(fields2match, fkey, fval) {
            paths[np++] = fkey;
        }
        paths[np] = NULL;
        json_t *record1 = fields_of_record(jn_record, paths);
        GBMEM_FREE(paths);
        if(!json_equal(
            record1,        // NOT owned
            fields2match    // NOT owned
        )) {
            total_counter--;
            partial_counter--;
            JSON_DECREF(record1)
            JSON_DECREF(jn_record)
            return 0;
        }
        JSON_DECREF(record1);
    }

    if(table_mode) {
        if(!empty_string(arguments.fields)) {
            tranger2_print_md0_record(
                title,
                sizeof(title),
                key,
                rowid,
                md_record,
                arguments.print_local_time
            );
            const char ** keys = 0;
            keys = split2(arguments.fields, ", ", 0);
            if(keys && keys[0]) {
                json_t *jn_record_with_fields = fields_of_record(jn_record, keys);
                JSON_DECREF(jn_record)
                jn_record = jn_record_with_fields;
            }
            split_free2(keys);

        }
        if(json_object_size(jn_record)>0) {
            const char *key;
            json_t *jn_value;
            int len;
            int col;
            if(first_time) {
                first_time = FALSE;
                col = 0;
                json_object_foreach(jn_record, key, jn_value) {
                    len = (int)strlen(key);
                    if(col == 0) {
                        printf("%*.*s", len, len, key);
                    } else {
                        printf(" %*.*s", len, len, key);
                    }
                    col++;
                }
                printf("\n");
                col = 0;
                json_object_foreach(jn_record, key, jn_value) {
                    len = strlen(key);
                    if(col == 0) {
                        printf("%*.*s", len, len, "=======================================");
                    } else {
                        printf(" %*.*s", len, len, "=======================================");
                    }
                    col++;
                }
                printf("\n");
            }
            col = 0;

            printf("%s ", title);
            json_object_foreach(jn_record, key, jn_value) {
                char *s = json2uglystr(jn_value);
                if(col == 0) {
                    printf("%s", s);
                } else {
                    printf(" %s", s);
                }
                GBMEM_FREE(s);
                col++;
            }
            printf("\n");
        }

    } else {
        print_json(title, jn_record);
    }

    JSON_DECREF(jn_record)

    return 0;
}

/***************************************************************************
 *  Open a tranger database at path/database, open the given topic,
 *  and list its records according to match_cond.
 ***************************************************************************/
PRIVATE int list_messages(const char *path, const char *database, const char *topic)
{
    /*-------------------------------*
     *      Startup TimeRanger
     *-------------------------------*/
    json_t *jn_tranger = json_pack("{s:s, s:s}",
        "path", path,
        "database", database
    );

    json_t *tranger = tranger2_startup(0, jn_tranger, arguments.follow? yev_loop : 0);
    if(!tranger) {
        fprintf(stderr, "Can't startup tranger %s/%s\n\n", path, database);
        exit(-1);
    }
    if(arguments.key_file) {
        if(tranger2_set_keys_from_file(tranger, arguments.key_file) < 0) {
            fprintf(stderr, "Can't load the keys of the store from %s\n\n", arguments.key_file);
            exit(-1);
        }
    }
    if(arguments.groups_dir) {
        if(tranger2_set_groups_dir(tranger, arguments.groups_dir, FALSE) < 0) {
            fprintf(stderr, "Can't use the keys of the groups of %s (it needs --key-file too)\n\n", arguments.groups_dir);
            exit(-1);
        }
    }

    /*-------------------------------*
     *  Open topic
     *-------------------------------*/
    json_t *jn_topic = tranger2_open_topic(
        tranger,
        topic,
        FALSE
    );
    if(!jn_topic) {
        fprintf(stderr, "Can't open topic %s\n\n", topic);
        exit(-1);
    }
    printf("Topic ===> '%s'\n", kw_get_str(0, jn_topic, "directory", "", KW_REQUIRED));
    int ret = 0;

    /*
     *  The time bounds are TEXT: the tranger reads them at the open, in the
     *  unit of their axis in THIS topic (a recursive listing crosses topics
     *  of different units). Up to 7.27.4 a date stayed in seconds, and on a
     *  topic in milliseconds it selected nothing, or everything.
     */
    json_t *topic_cond = json_deep_copy(match_cond);

    json_object_set_new(
        topic_cond,
        "load_record_callback",
        json_integer((json_int_t)(uintptr_t)load_record_callback)
    );

    if(arguments.follow) {
        /*
         *  Follow mode: dump matching history then keep listening for new appends.
         *  Use rt_by_disk because tr2list is a non-master reader — the writing yuno
         *  (master) monitors /disks/{rt_id}/ and notifies us of new records.
         */
        char rt_id[64];
        snprintf(rt_id, sizeof(rt_id), "tr2list^%d", (int)getpid());

        gobj_log_set_last_message("%s", "");   // the cause printed is this list's
        json_t *rt = tranger2_open_list(
            tranger,
            topic,
            json_incref(topic_cond), // owned
            NULL,           // extra
            rt_id,          // rt_id
            TRUE,           // rt_by_disk
            "tr2list"       // creator
        );
        if(!rt) {
            const char *cause = gobj_log_last_message();
            fprintf(stderr, "Cannot follow %s/%s: %s\n",
                database, topic, empty_string(cause)? "see the log" : cause);
            lists_refused++;
            ret = -1;
        } else {
            fprintf(stderr,
                "Following %s/%s (rt_id=%s)... Ctrl+C to stop.\n",
                database, topic, rt_id
            );
            yev_loop_run(yev_loop, -1);
            tranger2_close_list(tranger, rt);
        }

    } else if(arguments.key) {
        json_t *rt = tranger2_open_iterator(
            tranger,
            topic,
            arguments.key,
            json_incref(topic_cond), // owned
            load_record_callback,
            NULL,   // rt_id
            NULL,   // creator
            NULL,   // data
            NULL    // extra
        );
        tranger2_close_iterator(tranger, rt);

    } else {
        gobj_log_set_last_message("%s", "");   // the cause printed is this list's
        json_t *rt = tranger2_open_list(
            tranger,
            topic,
            json_incref(topic_cond), // owned
            NULL,   // extra
            NULL,   // rt_id
            FALSE,  // rt_by_disk
            NULL    // creator
        );
        if(!rt) {
            const char *cause = gobj_log_last_message();
            fprintf(stderr, "Cannot list %s/%s: %s\n",
                database, topic, empty_string(cause)? "see the log" : cause);
            lists_refused++;
            ret = -1;
        } else {
            tranger2_close_list(tranger, rt);
        }
    }

    JSON_DECREF(topic_cond)

    /*-------------------------------*
     *  Free resources
     *-------------------------------*/
    tranger2_close_topic(tranger, topic);
    tranger2_shutdown(tranger);

    return ret;
}

/***************************************************************************
 *  Non-recursive: validate that the user-supplied path points to a
 *  valid topic directory, parse it into path/database/topic components,
 *  and list the messages.
 ***************************************************************************/
PRIVATE int list_topic_messages(const char *input_path)
{
    if(!file_exists(input_path, "topic_desc.json")) {
        if(!is_directory(input_path)) {
            fprintf(stderr, "Path not found: '%s'\n\n", input_path);
            exit(-1);
        }
        fprintf(stderr, "What Topic? Found:\n\n");
        list_databases(input_path);
        exit(-1);
    }

    /*
     *  Valid topic found — split path into path/database/topic components
     */
    char path_buf[PATH_MAX];
    snprintf(path_buf, sizeof(path_buf), "%s", input_path);

    const char *topic = pop_last_segment(path_buf);
    const char *database = pop_last_segment(path_buf);

    return list_messages(path_buf, database, topic);
}

/***************************************************************************
 *  Callback for walk_dir_tree: called for each topic_desc.json found.
 *  Extracts path/database/topic from fullpath and lists messages.
 ***************************************************************************/
PRIVATE BOOL list_recursive_topic_cb(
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
    partial_counter = 0;

    // fullpath is: .../path/database/topic/topic_desc.json
    pop_last_segment(fullpath);  // remove "topic_desc.json"
    const char *topic = pop_last_segment(fullpath);
    const char *database = pop_last_segment(fullpath);
    const char *path = fullpath;

    list_messages(path, database, topic);

    if(partial_counter > 0) {
        printf("====> %s %s: %d records\n\n",
            database,
            topic,
            partial_counter
        );
    }

    return TRUE; // to continue
}

PRIVATE int list_recursive_topics(const char *path)
{
    walk_dir_tree(
        0,
        path,
        "topic_desc.json",
        WD_RECURSIVE|WD_MATCH_REGULAR_FILE,
        list_recursive_topic_cb,
        0
    );

    return 0;
}

/***************************************************************************
 *  Callback for walk_dir_tree: called for each topic_desc.json found
 *  during a search. Uses user_data as topic filter.
 ***************************************************************************/
PRIVATE BOOL search_topic_cb(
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
    const char *topic_filter = (const char *)user_data;
    partial_counter = 0;

    // fullpath is: .../path/database/topic/topic_desc.json
    pop_last_segment(fullpath);  // remove "topic_desc.json"
    const char *topic = pop_last_segment(fullpath);
    const char *database = pop_last_segment(fullpath);
    const char *path = fullpath;

    if(empty_string(topic_filter) || strcmp(topic, topic_filter) == 0) {
        list_messages(path, database, topic);
        if(partial_counter > 0) {
            printf("====> %s %s: %d records\n\n",
                database,
                topic,
                partial_counter
            );
        }
    }

    return TRUE; // to continue
}

PRIVATE int search_topics(const char *path, const char *topic_filter)
{
    walk_dir_tree(
        0,
        path,
        "topic_desc.json",
        WD_RECURSIVE|WD_MATCH_REGULAR_FILE,
        search_topic_cb,
        (void *)topic_filter
    );
    return 0;
}

PRIVATE BOOL search_by_databases_cb(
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
    const char *topic_filter = (const char *)user_data;
    search_topics(directory, topic_filter);

    return TRUE; // to continue
}

PRIVATE int search_by_databases(const char *path, const char *topic_filter)
{
    walk_dir_tree(
        0,
        path,
        "__timeranger2__.json",
        WD_RECURSIVE|WD_MATCH_REGULAR_FILE,
        search_by_databases_cb,
        (void *)topic_filter
    );
    return 0;
}

PRIVATE BOOL search_by_paths_cb(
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
    const char *topic_filter = (const char *)user_data;
    search_by_databases(fullpath, topic_filter);

    return TRUE; // to continue
}

PRIVATE int search_by_paths(const char *input_path, const char *topic_filter)
{
    char path_buf[PATH_MAX];
    snprintf(path_buf, sizeof(path_buf), "%s", input_path);

    const char *database = pop_last_segment(path_buf);

    walk_dir_tree(
        0,
        path_buf,
        database,
        WD_MATCH_DIRECTORY,
        search_by_paths_cb,
        (void *)topic_filter
    );
    return 0;
}

/***************************************************************************
 *  Recursive entry point: determine what the user-supplied path points to
 *  (tranger database, topic, or search root) and dispatch accordingly.
 ***************************************************************************/
PRIVATE int list_recursive_topic_messages(const char *input_path)
{
    char path_buf[PATH_MAX];
    snprintf(path_buf, sizeof(path_buf), "%s", input_path);

    if(!file_exists(path_buf, "__timeranger2__.json")) {
        if(file_exists(path_buf, "topic_desc.json")) {
            // User gave a topic-level path
            const char *topic = pop_last_segment(path_buf);
            const char *database = pop_last_segment(path_buf);
            return list_messages(path_buf, database, topic);
        }

        // Search for databases under this path
        search_by_paths(path_buf, NULL);
        exit(-1);
    }

    // Path is a tranger database directory — list all topics recursively
    return list_recursive_topics(path_buf);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void delete_right_slash(char *s)
{
    int l;
    char c;

    /*---------------------------------*
     *  Elimina blancos a la derecha
     *---------------------------------*/
    l = (int)strlen(s);
    if(l==0)
        return;
    while(--l>=0) {
        c= *(s+l);
        if(c==' ' || c=='\t' || c=='\n' || c=='\r' || c=='/')
            *(s+l)='\0';
        else
            break;
    }
}

/***************************************************************************
 *  A TIME argument, read by the rule timeranger2 reads a time bound with
 *  (tranger2_time_of_text()), and passed to it as TEXT: the tranger reads
 *  it again at the open, in the unit of the axis of each topic. A text it
 *  refuses is refused here, saying why. Up to 7.29.3 this tool had a
 *  reader of its own: "007" was 7, and "10.5" and "1,5" were dates (May
 *  10, May 1), in silence.
 ***************************************************************************/
PRIVATE json_t *time_bound_of_arg(const char *option, const char *text, BOOL is_end)
{
    json_int_t value;
    const char *why = NULL;
    if(tranger2_time_of_text(text, TRUE, is_end, &value, &why) < 0) {
        fprintf(stderr, "TIME of --%s refused, %s: '%s'\n\n", option, why, text);
        exit(-1);
    }
    return json_string(text);
}

/***************************************************************************
 *  A ROWID argument: an integer, negative from the end (-10, the last 10)
 ***************************************************************************/
PRIVATE json_t *rowid_of_arg(const char *option, const char *text)
{
    const char *digits = (*text == '-')? text + 1: text;
    char *end = NULL;
    errno = 0;
    long long value = strtoll(text, &end, 10);
    if(*digits < '0' || *digits > '9' || *end || errno) {
        fprintf(stderr, "ROWID of --%s refused, it is not an integer: '%s'\n\n", option, text);
        exit(-1);
    }
    return json_integer((json_int_t)value);
}

/***************************************************************************
 *  A MASK argument: 16 bits, in decimal or in hexadecimal (0x20). Up to
 *  7.44.5 the hexadecimal one was read as 0, and nothing was filtered.
 ***************************************************************************/
PRIVATE json_t *mask_of_arg(const char *option, const char *text)
{
    int base = (text[0] == '0' && (text[1] == 'x' || text[1] == 'X'))? 16: 10;
    char *end = NULL;
    errno = 0;
    unsigned long value = strtoul(text, &end, base);
    if(*text < '0' || *text > '9' || *end || errno || value > UINT16_MAX) {
        fprintf(stderr, "MASK of --%s refused, it is not a number from 0 to 0xFFFF: '%s'\n\n", option, text);
        exit(-1);
    }
    return json_integer((json_int_t)value);
}

/***************************************************************************
 *                      Main
 ***************************************************************************/
int main(int argc, char *argv[])
{
    /*---------------------------------*
     *      Arguments
     *---------------------------------*/
    memset(&arguments, 0, sizeof(arguments));
    /*
     *  Default values
     */
    arguments.verbose = -1;

    /*
     *  Parse arguments
     */
    argp_parse(&argp, argc, argv, 0, 0, &arguments);
    arguments.path = arguments.args[0];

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

    yuno_catch_signals();

    /*--------------------------------*
     *      Log handlers
     *--------------------------------*/
    gobj_log_add_handler("stdout", "stdout", LOG_OPT_UP_WARNING, 0);

    /*----------------------------------*
     *  Match conditions from Arguments
     *----------------------------------*/
    match_cond = json_object();

    if(arguments.from_t) {
        json_object_set_new(match_cond, "from_t", time_bound_of_arg("from-t", arguments.from_t, FALSE));
    }
    if(arguments.to_t) {
        json_object_set_new(match_cond, "to_t", time_bound_of_arg("to-t", arguments.to_t, TRUE));
    }
    if(arguments.from_tm) {
        json_object_set_new(match_cond, "from_tm", time_bound_of_arg("from-tm", arguments.from_tm, FALSE));
    }
    if(arguments.to_tm) {
        json_object_set_new(match_cond, "to_tm", time_bound_of_arg("to-tm", arguments.to_tm, TRUE));
    }

    if(arguments.from_rowid) {
        json_object_set_new(match_cond, "from_rowid", rowid_of_arg("from-rowid", arguments.from_rowid));
    }
    if(arguments.to_rowid) {
        json_object_set_new(match_cond, "to_rowid", rowid_of_arg("to-rowid", arguments.to_rowid));
    }

    if(arguments.user_flag_mask_set) {
        json_object_set_new(
            match_cond,
            "user_flag_mask_set",
            mask_of_arg("user-flag-set", arguments.user_flag_mask_set)
        );
    }
    if(arguments.user_flag_mask_notset) {
        json_object_set_new(
            match_cond,
            "user_flag_mask_notset",
            mask_of_arg("user-flag-not-set", arguments.user_flag_mask_notset)
        );
    }
    if(arguments.system_flag_mask_set) {
        json_object_set_new(
            match_cond,
            "system_flag_mask_set",
            mask_of_arg("system-flag-set", arguments.system_flag_mask_set)
        );
    }
    if(arguments.system_flag_mask_notset) {
        json_object_set_new(
            match_cond,
            "system_flag_mask_notset",
            mask_of_arg("system-flag-not-set", arguments.system_flag_mask_notset)
        );
    }
    if(arguments.key) {
        json_object_set_new(
            match_cond,
            "key",
            json_string(arguments.key)
        );
    }
    if(arguments.notkey) {
        json_object_set_new(
            match_cond,
            "notkey",
            json_string(arguments.notkey)
        );
    }
    if(arguments.rkey) {
        json_object_set_new(
            match_cond,
            "rkey",
            json_string(arguments.rkey)
        );
    }
    if(arguments.filter) {
        json_object_set_new(
            match_cond,
            "filter",
            legalstring2json(arguments.filter, TRUE)
        );
    }

    verbose = arguments.verbose;
    if(!empty_string(arguments.mode) || !empty_string(arguments.fields)) {
        verbose = 3;
        table_mode = TRUE;
    }
    if(kw_has_key(match_cond, "filter")) {
        verbose = 3;
    }

    if(verbose < 3) {
        json_object_set_new(match_cond, "only_md", json_true());
    }

    char path[PATH_MAX];
    delete_right_slash(arguments.path);
    if(arguments.path[0] != '/' && arguments.path[0] != '.') {
        snprintf(path, sizeof(path), "./%s", arguments.path);
    } else {
        snprintf(path, sizeof(path), "%s", arguments.path);
    }
    arguments.path = path;

    /*----------------------------------*
     *  Validate mode combinations
     *----------------------------------*/
    if(arguments.follow && arguments.recursive) {
        fprintf(stderr,
            "--follow cannot be combined with --recursive "
            "(follow needs a single topic).\n\n"
        );
        exit(-1);
    }
    if(arguments.follow && arguments.list_databases) {
        fprintf(stderr, "--follow cannot be combined with --list-databases.\n\n");
        exit(-1);
    }

    /*----------------------------------*
     *  --dry-run: show what would be searched and exit
     *----------------------------------*/
    if(arguments.dry_run) {
        json_t *summary = json_pack("{s:s, s:b, s:b, s:b, s:i, s:s, s:s, s:b, s:O}",
            "path",             arguments.path,
            "recursive",        arguments.recursive ? 1 : 0,
            "list_databases",   arguments.list_databases ? 1 : 0,
            "follow",           arguments.follow ? 1 : 0,
            "verbose",          verbose,
            "mode",             arguments.mode ? arguments.mode : "",
            "fields",           arguments.fields ? arguments.fields : "",
            "show_md2",         arguments.show_md2 ? 1 : 0,
            "match_cond",       match_cond
        );
        print_json("tr2list --dry-run", summary);
        json_decref(summary);

        /*
         *  Human-readable rendering of any time conditions present. They
         *  are text, read here as the tranger reads them (in seconds: each
         *  topic takes a date to its own unit when it is listed). The
         *  text of an integer is taken verbatim and may carry ms
         *  resolution, so flag anything implausibly large as milliseconds.
         */
        const char *time_keys[] = {"from_t", "to_t", "from_tm", "to_tm", NULL};
        BOOL header_printed = FALSE;
        for(int i = 0; time_keys[i]; i++) {
            json_t *v = json_object_get(match_cond, time_keys[i]);
            if(!v) {
                continue;
            }
            if(!header_printed) {
                printf("\nTime parameters (%s):\n",
                    arguments.print_local_time ? "local time" : "UTC"
                );
                header_printed = TRUE;
            }
            const char *text = json_string_value(v);
            json_int_t value = 0;
            tranger2_time_of_text(text, FALSE, FALSE, &value, NULL);  // read already: time_bound_of_arg()
            if(empty_string(text)) {
                printf("  %-8s = ''  ->  no bound\n", time_keys[i]);
                continue;
            }
            long long raw = (long long)value;
            if(raw < 0) {
                printf("  %-8s = %lld  ->  relative to the last record of each key\n",
                    time_keys[i], raw
                );
                continue;
            }
            long long seconds = raw;
            const char *unit = "s";
            if(raw >= 100000000000LL) {  /* >= 1e11 → milliseconds */
                seconds = raw / 1000;
                unit = "ms";
            }
            char buf[64];
            t2timestamp(buf, sizeof(buf), (time_t)seconds, arguments.print_local_time);
            char relbuf[64];
            show_date_relative((timestamp_t)seconds, relbuf, sizeof(relbuf));
            printf("  %-8s = %lld (%s)  ->  %s   (%s)\n",
                time_keys[i], raw, unit, buf, relbuf
            );
        }
        if(header_printed) {
            printf("\n");
        }

        json_decref(match_cond);
        gobj_end();
        return 0;
    }

    /*------------------------*
     *      Do your work
     *------------------------*/
    time_measure_t time_measure;
    MT_START_TIME(time_measure)

    if(empty_string(arguments.path)) {
        fprintf(stderr, "What TimeRanger path?\n");
        fprintf(stderr, "You must supply --path option\n\n");
        exit(-1);
    }

    struct rlimit rl;
    // Get current limit
    if (getrlimit(RLIMIT_NOFILE, &rl) == 0) {
        if(rl.rlim_cur < 200000) {
            // Set new limit
            rl.rlim_cur = 200000;  // Set soft limit
            rl.rlim_max = 200000;  // Set hard limit
            setrlimit(RLIMIT_NOFILE, &rl);
        }
    }

    /*--------------------------------*
     *  Create the event loop
     *--------------------------------*/
    yev_loop_create(
        NULL,
        2024,
        10,
        NULL,
        &yev_loop
    );

    int ret = 0;
    if(arguments.list_databases) {
        list_databases(arguments.path);
    } else if(arguments.recursive) {
        list_recursive_topic_messages(arguments.path);
    } else {
        ret = list_topic_messages(arguments.path);
    }

    json_decref(match_cond);
    if(lists_refused > 0) {
        ret = -1;   // with -r too, where each topic is listed in a callback
    }

    yev_loop_stop(yev_loop);
    yev_loop_destroy(yev_loop);

    /*-------------------------------------*
     *  Print times
     *-------------------------------------*/
    MT_INCREMENT_COUNT(time_measure, total_counter)
    MT_PRINT_TIME(time_measure, "list records")

    gobj_end();

    return ret < 0? 1 : gobj_get_exit_code();
}

/***************************************************************************
 *      Signal handlers
 ***************************************************************************/
PRIVATE void quit_sighandler(int sig)
{
    static int times = 0;
    times++;
    yev_loop_reset_running(yev_loop);
    if(times > 1) {
        exit(-1);
    }
}

PUBLIC void yuno_catch_signals(void)
{
    struct sigaction sigIntHandler;

    signal(SIGPIPE, SIG_IGN);

    memset(&sigIntHandler, 0, sizeof(sigIntHandler));
    sigIntHandler.sa_handler = quit_sighandler;
    sigemptyset(&sigIntHandler.sa_mask);
    sigIntHandler.sa_flags = SA_NODEFER|SA_RESTART;
    sigaction(SIGALRM, &sigIntHandler, NULL);   // to debug in kdevelop
    sigaction(SIGQUIT, &sigIntHandler, NULL);
    sigaction(SIGINT, &sigIntHandler, NULL);    // ctrl+c
    // A foreground tool must honour SIGTERM: it is what kill(1) and
    // timeout(1) send, and timeout never escalates to SIGKILL on its own.
    sigaction(SIGTERM, &sigIntHandler, NULL);

    if(!arguments.follow) {
        alarm(time2exit);
    }
}
