/***********************************************************************
 *          C_LOGCENTER.C
 *          Logcenter GClass.
 *
 *          Log Center
 *
 *          Copyright (c) 2016 Niyamaka.
 *          Copyright (c) 2026-2027, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>
#include <inttypes.h>
#include <stdio.h>
#include <unistd.h>
#include <errno.h>
#include <ctype.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/statvfs.h>
#include <limits.h>

#include <c_gss_udp_s.h>
#include "c_logcenter.h"


/***************************************************************************
 *              Constants
 ***************************************************************************/
#define MAX_ROTATORYFILE_SIZE   "600"      /* multiply by 1024L*1024L */
#define ROTATORY_BUFFER_SIZE    "10"       /* multiply by 1024L*1024L */
#define MIN_FREE_DISK           "20"       /* % percent */
#define MIN_FREE_MEM            "20"       /* % percent */
#define REFUSED_WARN_MSEC       60000      /* at most one warning of each refusal cause in this time */
#define LOST_WARN_MSEC          60000      /* at most one warning of lost records in this time */
#define MAX_SENDERS             1000       /* senders whose sequence is followed: over it the first one is forgotten */
#define MAX_LATE_RECORDS        100        /* a record this far behind the last one of its sender came late; farther, it is of another process */
#define MAX_LOST_RECORDS        1000000    /* a jump in a sequence longer than this is not a loss: it is of another process */
#define SUMMARY_OTHERS          "(others)" /* the entry of the summary that counts what max_summary_keys leaves out */
#define MAX_SUMMARY_DETAILS     2000       /* entries of the summary with who, when and an example; the next ones are only counted */
#define MAX_DETAIL_YUNOS        20         /* yunos named in one of them; the others count under SUMMARY_OTHERS */
#define MAX_DETAIL_EXAMPLE      1024       /* bytes of the record kept as the example of one of them */
#define MAX_DETAIL_NAME         256        /* bytes of a msg or of its detail in the details and in EV_LOG_ERRORS */
#define MAX_DETAIL_WHO          128        /* the same, of a yuno or of a msgset */
#define MAX_EMAIL_DETAILS       100        /* details of the summary that goes by email */
#define MAX_TOLD_ERRORS         100        /* rows of an EV_LOG_ERRORS; the records of more rows go in its `more` */
#define MIN_LOG_ERRORS_PERIOD   1000       /* milliseconds */
#define MIN_TIMEOUT_RESTART_YUNETA  (60*60)     /* seconds between two restarts of yuneta */
#define MIN_QUEUE_RESTART_LIMIT     10000       /* records in a queue for a restart of yuneta */
#define MAX_OWN_RECORDS         100        /* own warnings and errors that wait for the next tick to go in the summary */
#define SEARCH_MAXCOUNT         1000       /* records of a search with no maxcount */
#define MEM_ALERT_PERIOD        60000      /* milliseconds between two readings of the memory for its alert */
#define OWN_RECORDS_HANDLER     "own_records"   /* log handler, and its type (16 bytes at most) */
#define TAIL_DEFER_MAX          10000      /* a tail of up to these records parses only the ones it answers */
#define MAX_SUMMARIES_WAITING   10         /* summary emails that wait for the emailsender: one a day, the oldest is lost */
#define TAIL_SLACK(lines)       (16 + (lines)/8) /* blocks kept beyond the records asked, for the ones that are not json */

/***************************************************************************
 *              Structures
 ***************************************************************************/
typedef struct {
    DL_ITEM_FIELDS
    const char *host;
    const char *app;
    hrotatory_h hrot;
} rot_item;

typedef struct {    // the text of a summary email, see post_summary()
    DL_ITEM_FIELDS
    gbuffer_t *gbuf;
} summary_to_send_t;

typedef enum {  // why a record of a peer is refused, see note_refused_record()
    REFUSED_TOO_SHORT = 0,
    REFUSED_BAD_PRIORITY,
    REFUSED_NOT_JSON,
    REFUSED_BAD_FIELD,
    REFUSED_CAUSES
} refused_cause_t;

typedef struct {    // the last records of a tail, as text, see tail_records()
    char **blocks;
    uint32_t size;
    uint32_t first;     // the oldest
    uint32_t count;
    BOOL dropped;       // an older record left the ring
    BOOL failed;        // a record could not be kept
} tail_ring_t;

typedef struct {    // the records that a search or a tail answers; an empty field asks nothing
    const char *text;       // in some of its string values
    const char *yuno;       // role^name, or the role alone
    const char *msgset;
    char level[16];         // the priority it is written with in the file
    char since[20];         // "2026-12-30T10:00:00", in the time of the node, as the records say it
    char until[20];
} log_filter_t;

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE int cb_newfile(void *user_data, const char *old_filename, const char *new_filename);
PRIVATE json_t *make_summary(hgobj gobj, BOOL show_internal_errors);
PRIVATE json_t *list_details(hgobj gobj, BOOL with_example);
PRIVATE json_t *make_summary_for_email(hgobj gobj);
PRIVATE const char *level_name(int priority);
PRIVATE int read_told_priority(hgobj gobj);
PRIVATE int read_log_filter(hgobj gobj, json_t *kw, log_filter_t *filter, json_t **jn_comment);
PRIVATE void flush_own_records(hgobj gobj);
PRIVATE int write_own_record(void *h, int priority, const char *bf, size_t len);
PRIVATE int send_summary(hgobj gobj, gbuffer_t *gbuf);
PRIVATE void post_summary(hgobj gobj, gbuffer_t *gbuf);
PRIVATE int not_below(hgobj gobj, const char *attribute, int minimum, BOOL say);
PRIVATE void forget_summaries(hgobj gobj);
PRIVATE json_t *summary_of_priority(hgobj gobj, int priority);
PRIVATE int do_log_stats(hgobj gobj, int priority, json_t *kw, const char *record, BOOL *bad_field);
PRIVATE const char *summary_key(hgobj gobj, json_t *dict, const char *key);
PRIVATE void note_refused_record(
    hgobj gobj,
    refused_cause_t cause,
    int first_byte,
    const char *peername,
    int len
);
PRIVATE void follow_sequence(hgobj gobj, const char *peername, uint32_t sequence);
PRIVATE void run_restart_yuneta_command(hgobj gobj);
PRIVATE int reset_counters(hgobj gobj);
PRIVATE int truncate_data_log_file(hgobj gobj);
PRIVATE json_t *search_log_message(
    hgobj gobj,
    const log_filter_t *filter,
    uint32_t maxcount,
    json_t **jn_comment
);
PRIVATE json_t *tail_log_message(
    hgobj gobj,
    const log_filter_t *filter,
    uint32_t lines,
    json_t **jn_comment
);
PRIVATE BOOL is_record_start(const char *line);
PRIVATE FILE *open_log_file_to_read(hgobj gobj, json_t **jn_comment);
GOBJ_DECLARE_EVENT(EV_SEND_SUMMARIES);      // defined with the machine, below

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
#define MAX_PRIORITY_COUNTER 12
PRIVATE uint64_t priority_counter[MAX_PRIORITY_COUNTER];


PRIVATE json_t *cmd_help(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_display_summary(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_display_summary_examples(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_send_summary(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_enable_send_summary(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_disable_send_summary(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_reset_counters(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_search(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_tail(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_restart_yuneta(hgobj gobj, const char *cmd, json_t *kw, hgobj src);

PRIVATE sdata_desc_t pm_display_summary[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_BOOLEAN,   "details",      0,              0,          "Add 'Details': each warning, error, alert and critical with its yunos and its first and last time"),
SDATAPM (DTP_BOOLEAN,   "previous",     0,              0,          "The summary of the previous log file, kept when this one began. A restart of logcenter loses it"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_display_summary_examples[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_BOOLEAN,   "previous",     0,              0,          "The ones of the previous log file"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_reset_counters[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_BOOLEAN,   "keep_file",    0,              0,          "Do not empty the log file. By default the command empties it"),
SDATA_END()
};
/*
 *  The filters are log_* because command-yuno looks for the yuno with its
 *  whole kw: a parameter with the name of a column of the yuno is a filter
 */
PRIVATE sdata_desc_t pm_search[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "text",         0,              0,          "Text to search. Optional with a filter"),
SDATAPM (DTP_STRING,    "maxcount",     0,              0,          "Max count of items to search, from the beginning of the file. Default: 1000. -1: all"),
SDATAPM (DTP_STRING,    "log_level",    0,              0,          "Filter: only this level (ALERT, CRITICAL, ERROR, WARNING, INFO, DEBUG...)"),
SDATAPM (DTP_STRING,    "log_yuno",     0,              0,          "Filter: only this yuno, role^name or role"),
SDATAPM (DTP_STRING,    "log_msgset",   0,              0,          "Filter: only this msgset"),
SDATAPM (DTP_STRING,    "since",        0,              0,          "Filter: from this time (2026-12-30T10:00:00, '2 hours ago')"),
SDATAPM (DTP_STRING,    "until",        0,              0,          "Filter: up to this time"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_tail[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "lines",        0,              0,          "Lines to output. Default: 100. They are looked for in the last 16 MB of the file"),
SDATAPM (DTP_STRING,    "log_level",    0,              0,          "Filter: only this level (ALERT, CRITICAL, ERROR, WARNING, INFO, DEBUG...)"),
SDATAPM (DTP_STRING,    "log_yuno",     0,              0,          "Filter: only this yuno, role^name or role"),
SDATAPM (DTP_STRING,    "log_msgset",   0,              0,          "Filter: only this msgset"),
SDATAPM (DTP_STRING,    "since",        0,              0,          "Filter: from this time (2026-12-30T10:00:00, '2 hours ago')"),
SDATAPM (DTP_STRING,    "until",        0,              0,          "Filter: up to this time"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_restart_yuneta[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_BOOLEAN,   "enable",       0,              0,          "Set 1 to enable restart yuneta on queue alarm"),
SDATAPM (DTP_INTEGER,   "timeout_restart_yuneta",       0,          0, "Timeout between restarts in seconds"),
SDATAPM (DTP_INTEGER,   "queue_restart_limit",          0,          0, "Restart yuneta only if queue size is greater than 'queue_restart_limit'"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_help[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "cmd",          0,              0,          "command about you want help."),
SDATAPM (DTP_INTEGER,   "level",        0,              0,          "command search level in childs"),
SDATA_END()
};

PRIVATE const char *a_help[] = {"h", "?", 0};

PRIVATE sdata_desc_t command_table[] = {
/*-CMD---type-----------name----------------alias---------------items-----------json_fn---------description---------- */
SDATACM (DTP_SCHEMA,    "help",             a_help,             pm_help,        cmd_help,       "Command's help"),

/*-CMD2---type----------name----------------flag----------------alias---------------items-----------json_fn---------description---------- */
SDATACM2 (DTP_SCHEMA,   "",                 0,                  0,                  0,              0,              "\nSummary\n-------"),
SDATACM (DTP_SCHEMA,    "display-summary",  0,                  pm_display_summary, cmd_display_summary, "Display the summary report."),
SDATACM (DTP_SCHEMA,    "display-summary-examples", 0,          pm_display_summary_examples, cmd_display_summary_examples, "The details of the summary, each with the first record of it, whole: as search and tail, for who can read the logs."),
SDATACM (DTP_SCHEMA,    "send-summary",     0,                  0,              cmd_send_summary, "Send by email the summary report. The answer is -1 if the emailsender does not take it."),
SDATACM (DTP_SCHEMA,    "enable-send-summary", 0,               0,          cmd_enable_send_summary, "Enable send by email the summary report."),
SDATACM (DTP_SCHEMA,    "disable-send-summary", 0,              0,          cmd_disable_send_summary, "Disable send by email the summary report."),
SDATACM (DTP_SCHEMA,    "reset-counters",   0,                  pm_reset_counters, cmd_reset_counters, "Reset counters, and empty the log file (see keep_file)."),

SDATACM2 (DTP_SCHEMA,   "",                 0,                  0,                  0,              0,              "\nLogs\n----"),
SDATACM (DTP_SCHEMA,    "search",           0,                  pm_search,      cmd_search,     "Search in log messages."),
SDATACM (DTP_SCHEMA,    "tail",             0,                  pm_tail,        cmd_tail,       "output the last part of log messages."),

SDATACM2 (DTP_SCHEMA,   "",                 0,                  0,                  0,              0,              "\nNode\n----"),
SDATACM (DTP_SCHEMA,    "restart-yuneta-on-queue-alarm",        0,              pm_restart_yuneta, cmd_restart_yuneta,       "Enable or disable restart-yuneta on queue alarm"),
SDATA_END()
};


/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type------------name--------------------flag------------------------default---------description---------- */
SDATA (DTP_STRING,      "url",                  SDF_RD|SDF_REQUIRED, "udp://127.0.0.1:1992", "url of udp server"),
SDATA (DTP_STRING,      "from",                 SDF_WR|SDF_PERSIST|SDF_REQUIRED, "", "from email field"),
SDATA (DTP_STRING,      "to",                   SDF_WR|SDF_PERSIST|SDF_REQUIRED, "", "to email field"),
SDATA (DTP_STRING,      "subject",              SDF_WR|SDF_PERSIST|SDF_REQUIRED, "Log Center Summary", "Subject of the emails, after the name of the node: '<hostname>: <subject>'"),
SDATA (DTP_STRING,      "log_filename",         SDF_WR, "W.log", "Log filename. Available mask: DD/MM/CCYY-W-ZZZ"),
SDATA (DTP_INTEGER,     "rpermission",          SDF_RD, "0", "Mode of the log file, set in the config only. 0: the rpermission of the environment without the bits of the other users (0660): the file holds the logs of every yuno of the node, and is read by the user and the group of the yuno. Another mode in decimal: 436 is 0664, what the file was up to 7.33.0. A file already there loses the bits this mode does not give when it is opened; none is added"),
SDATA (DTP_INTEGER,     "max_rotatoryfile_size",SDF_WR|SDF_PERSIST|SDF_REQUIRED, MAX_ROTATORYFILE_SIZE, "Maximum log files size (in Megas)"),
SDATA (DTP_INTEGER,     "rotatory_bf_size",     SDF_WR|SDF_PERSIST|SDF_REQUIRED, ROTATORY_BUFFER_SIZE, "Buffer size of rotatory (in Megas)"),
SDATA (DTP_INTEGER,     "min_free_disk",        SDF_WR|SDF_PERSIST|SDF_REQUIRED, MIN_FREE_DISK, "Minimun free percent disk"),
SDATA (DTP_INTEGER,     "min_free_mem",         SDF_WR|SDF_PERSIST|SDF_REQUIRED, MIN_FREE_MEM, "Minimun free percent memory"),

SDATA (DTP_BOOLEAN,     "restart_on_alarm",     SDF_PERSIST|SDF_WR,         FALSE, "If true the logcenter will execute 'restart_yuneta_command' after receive a queue alarm. Next restart will not execute until 'timeout_restart_yuneta' has pass"),
SDATA (DTP_STRING,      "restart_yuneta_command", SDF_RD,                   "if [ -x /yuneta/bin/restart-yuneta ]; then /yuneta/bin/restart-yuneta -s; else /yuneta/bin/yshutdown -s; sleep 1; /yuneta/agent/yuneta_agent --start --config-file=/yuneta/agent/yuneta_agent.json; fi", "Restart yuneta command, run with sh -c: set in the config only (up to 7.25.21 write-attr could set it, and persist it). The default restarts the agent in its systemd unit where there is one (restart-yuneta); up to 7.25.22 it started it with --start, outside the unit"),
SDATA (DTP_INTEGER,     "timeout_restart_yuneta",SDF_PERSIST|SDF_WR,        "3600", "Timeout between restarts in seconds, 3600 at least. 0: no restart"),
SDATA (DTP_INTEGER,     "queue_restart_limit",  SDF_PERSIST|SDF_WR,         0, "Restart yuneta when queue size is greater, 10000 at least. 0: no restart"),

SDATA (DTP_BOOLEAN,     "send_summary_disabled",SDF_PERSIST|SDF_WR,         0, "No email with the summary of each day. The email of a disk or a memory that is low goes all the same, if there is a `to`"),
SDATA (DTP_INTEGER,     "max_summary_keys",     SDF_WR,                     "5000", "Entries (a msgset, a msg, a detail of a msg) the summary takes between two resets of the counters; what comes with another one is counted under '(others)', and it is said with one WARNING. 0: no bound, the default up to 7.44.5"),
SDATA (DTP_DICT,        "summary_details",      SDF_WR,                     "{\"path NOT FOUND\": \"path\", \"path MUST BE\": \"path\", \"GClass Attribute NOT FOUND\": \"attr\", \"Publish event WITHOUT subscribers\": \"event\", \"Web report needs attention\": \"reason\"}", "The messages that the summary counts by a field of the record: {beginning of the msg: field}. A value here replaces the whole default"),
SDATA (DTP_STRING,      "log_errors_level",     SDF_WR,                     "warning", "What EV_LOG_ERRORS tells: 'warning' (warnings, errors, alerts and criticals) or 'error' (the same with no warnings)"),
SDATA (DTP_INTEGER,     "log_errors_period",    SDF_WR,                     "10000", "Milliseconds between two EV_LOG_ERRORS, 1000 at least: what comes meanwhile goes grouped in the next one"),
SDATA (DTP_INTEGER,     "mem_alert_percent",    SDF_WR,                     "5",    "An alert mem_low while the available memory of the node is below it, until 2 points above it. 0: no alert"),
SDATA (DTP_INTEGER,     "timeout",              SDF_RD,                     "1000", "Timeout"),
SDATA_END()
};

/*---------------------------------------------*
 *      GClass trace levels
 *---------------------------------------------*/
enum {
    TRACE_DEBUG = 0x0001,
};
PRIVATE const trace_level_t s_user_trace_level[16] = {
{"debug",        "Trace debug"},
{0, 0},
};


/*---------------------------------------------*
 *              Private data
 *---------------------------------------------*/
typedef struct _PRIVATE_DATA {
    int32_t timeout;
    hrotatory_h global_rotatory;
    const char *log_filename;

    hgobj timer;
    hgobj gobj_gss_udp_s;

    json_t *global_alerts;
    json_t *global_criticals;
    json_t *global_errors;
    json_t *global_warnings;
    json_t *global_infos;

    time_t warn_free_disk;
    time_t warn_free_mem;
    int last_disk_free_percent;
    int last_mem_free_percent;

    BOOL restart_on_alarm;
    uint32_t timeout_restart_yuneta;
    uint32_t queue_restart_limit;
    time_t t_restart;

    uint64_t t_refused_warn[REFUSED_CAUSES];        // msectimer of the next warning of each cause, 0 none said yet
    uint64_t refused_since_warn[REFUSED_CAUSES];    // records refused for each cause since its last warning

    json_t *senders;                // {last, lost} of each sender, by its peername: see follow_sequence()
    uint64_t lost_records;          // sent and never received, since the counters were reset
    uint64_t lost_since_warn;       // the same, since the last warning
    uint64_t t_lost_warn;           // msectimer of the next warning, 0 none said yet

    dl_list_t dl_summaries;         // of summary_to_send_t, the oldest first: not sent yet
    BOOL summaries_posted;          // EV_SEND_SUMMARIES is on its way
    hgobj gobj_waited_emailsender;  // subscribed to it while summaries wait: its EV_ON_OPEN sends them

    json_int_t summary_keys;        // entries the summary took since the counters were reset
    BOOL summary_full_said;         // the WARNING of a full summary was said, since that reset
    time_t since;                   // the counters count from here
    json_t *details;                // of the warnings and worse, by their names: see note_details()
    json_t *previous_summary;       // of the previous log file, with its details; NULL: none yet

    json_t *own_records;            // {priority, record} of the own logs that no summary counted yet
    BOOL writing_peer_record;       // the record being written is not of this yuno

    json_t *summary_details;        // the attribute, not owned
    int told_priority;              // EV_LOG_ERRORS tells this one and the worse ones (log_errors_level)
    json_t *errors_to_tell;         // the rows of the next EV_LOG_ERRORS, by their names
    json_int_t errors_not_listed;   // records with no room for their row in it
    uint64_t t_tell_errors;         // msectimer of the next one, 0 none told yet

    uint64_t t_mem_alert;           // msectimer of the next reading of the memory
    BOOL mem_alert_said;
} PRIVATE_DATA;





            /******************************
             *      Framework Methods
             ******************************/




/***************************************************************************
 *      Framework Method create
 ***************************************************************************/
PRIVATE void mt_create(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->timer = gobj_create_pure_child(gobj_name(gobj), C_TIMER, 0, gobj);
    json_t *kw_gss_udps = json_pack("{s:s}",
        "url", gobj_read_str_attr(gobj, "url")
    );
    priv->gobj_gss_udp_s = gobj_create(gobj_name(gobj), C_GSS_UDP_S, kw_gss_udps, gobj);

    /*
     *  Do copy of heavy used parameters, for quick access.
     *  HACK The writable attributes must be repeated in mt_writing method.
     */
    SET_PRIV(timeout,                   gobj_read_integer_attr)
    SET_PRIV(restart_on_alarm,          gobj_read_bool_attr)
    SET_PRIV(log_filename,              gobj_read_str_attr)
    SET_PRIV(summary_details,           gobj_read_json_attr)
    priv->told_priority = read_told_priority(gobj);

    priv->since = time(NULL);
    priv->details = json_object();
    priv->own_records = json_array();
    priv->errors_to_tell = json_object();
    priv->global_alerts = json_object();
    priv->global_criticals = json_object();
    priv->global_errors = json_object();
    priv->global_warnings = json_object();
    priv->global_infos = json_object();
    priv->senders = json_object();
    dl_init(&priv->dl_summaries, gobj);

    priv->warn_free_disk = start_sectimer(10);
    priv->warn_free_mem = start_sectimer(10);

    // the values of the configuration came by mt_writing(), which said the low ones
    priv->timeout_restart_yuneta = not_below(gobj, "timeout_restart_yuneta", MIN_TIMEOUT_RESTART_YUNETA, FALSE);
    priv->queue_restart_limit = not_below(gobj, "queue_restart_limit", MIN_QUEUE_RESTART_LIMIT, FALSE);
}

/***************************************************************************
 *      Framework Method writing
 ***************************************************************************/
PRIVATE void mt_writing(hgobj gobj, const char *path)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    IF_EQ_SET_PRIV(timeout,                     gobj_read_integer_attr)
    ELIF_EQ_SET_PRIV(timeout_restart_yuneta,    gobj_read_integer_attr)
        priv->timeout_restart_yuneta = not_below(gobj, path, MIN_TIMEOUT_RESTART_YUNETA, TRUE);
        if(priv->timeout_restart_yuneta == 0) {
            priv->t_restart = 0;
        }
    ELIF_EQ_SET_PRIV(queue_restart_limit,       gobj_read_integer_attr)
        priv->queue_restart_limit = not_below(gobj, path, MIN_QUEUE_RESTART_LIMIT, TRUE);
    ELIF_EQ_SET_PRIV(restart_on_alarm,          gobj_read_bool_attr)
        if(priv->restart_on_alarm == 0) {
            priv->t_restart = 0;
        }
    ELIF_EQ_SET_PRIV(summary_details,           gobj_read_json_attr)
    END_EQ_SET_PRIV()

    if(strcmp(path, "log_errors_level")==0) {
        priv->told_priority = read_told_priority(gobj);
    }
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    json_decref(priv->global_alerts);
    json_decref(priv->global_criticals);
    json_decref(priv->global_errors);
    json_decref(priv->global_warnings);
    json_decref(priv->global_infos);
    json_decref(priv->senders);
    JSON_DECREF(priv->details)
    JSON_DECREF(priv->previous_summary)
    JSON_DECREF(priv->own_records)
    JSON_DECREF(priv->errors_to_tell)
}

/***************************************************************************
 *      Framework Method start
 ***************************************************************************/
PRIVATE int mt_start(hgobj gobj)
{
    return 0;
}

/***************************************************************************
 *      Framework Method stop
 ***************************************************************************/
PRIVATE int mt_stop(hgobj gobj)
{
    return 0;
}

/***************************************************************************
 *      Framework Method play
 *  Yuneta rule:
 *  If service has mt_play then start only the service gobj.
 *      (Let mt_play be responsible to start their tree)
 *  If service has not mt_play then start the tree with gobj_start_tree().
 ***************************************************************************/
PRIVATE int mt_play(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_start(priv->timer);

    if(!empty_string(priv->log_filename)) {
        char destination[PATH_MAX];
        yuneta_realm_file(
            destination,
            sizeof(destination),
            "logs",
            priv->log_filename,
            TRUE
        );
        /*
         *  The file holds the records of every yuno of the node: it is of
         *  the user and the group of the yuno, as the log files of each
         *  yuno are (entry_point.c), not of every user of the machine. Up
         *  to 7.33.0 it was made with the rpermission of the environment,
         *  0664. The attribute `rpermission` says another mode.
         */
        int log_rpermission = (int)gobj_read_integer_attr(gobj, "rpermission");
        if(log_rpermission <= 0) {
            log_rpermission = yuneta_rpermission();
            if(log_rpermission <= 0) {
                log_rpermission = 0664; // what rotatory_open() takes for 0
            }
            log_rpermission &= ~0007;
        }
        priv->global_rotatory = rotatory_open(
            destination,
            gobj_read_integer_attr(gobj, "rotatory_bf_size") * 1024L*1024L,
            gobj_read_integer_attr(gobj, "max_rotatoryfile_size"),
            gobj_read_integer_attr(gobj, "min_free_disk"),
            yuneta_xpermission(),   // permission for directories and executable files. 0 = default 02775
            log_rpermission,        // permission of the log file. Default 0660
            FALSE
        );
        if(priv->global_rotatory) {
            gobj_log_info(gobj, 0,
                "msgset",       "%s", MSGSET_INFO,
                "msg",          "%s", "Open global rotatory",
                "path",         "%s", destination,
                NULL
            );
            rotatory_subscribe2newfile(
                priv->global_rotatory,
                cb_newfile,
                gobj
            );
            gobj_log_add_handler("logcenter", "file", LOG_OPT_ALL, priv->global_rotatory);
            gobj_log_del_handler("to_file");
        }
    }
    // After the handler of the file: an own record that begins a new file counts in that one
    gobj_log_add_handler(OWN_RECORDS_HANDLER, OWN_RECORDS_HANDLER, LOG_OPT_UP_WARNING, gobj);

    set_timeout_periodic(priv->timer, priv->timeout);
    if(priv->gobj_gss_udp_s) {
        gobj_start(priv->gobj_gss_udp_s);
    }

    return 0;
}

/***************************************************************************
 *      Framework Method pause
 ***************************************************************************/
PRIVATE int mt_pause(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(dl_size(&priv->dl_summaries) > 0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SERVICE,
            "msg",          "%s", "Pausing with summary emails not sent: they are lost",
            "summaries",    "%d", (int)dl_size(&priv->dl_summaries),
            NULL
        );
    }
    gobj_log_del_handler("logcenter");
    gobj_log_del_handler(OWN_RECORDS_HANDLER);
    forget_summaries(gobj);

    clear_timeout(priv->timer);
    if(priv->gobj_gss_udp_s) {
        gobj_stop(priv->gobj_gss_udp_s);
    }

    return 0;
}

/***************************************************************************
 *      Framework Method stats
 ***************************************************************************/
PRIVATE json_t *mt_stats(hgobj gobj, const char *stats, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(stats && strcmp(stats, "__reset__")==0) {
        reset_counters(gobj);
        truncate_data_log_file(gobj);
    }

    json_t *jn_stats = json_pack("{s:I, s:I, s:I, s:I, s:I, s:I, s:I, s:I, s:I}",
        "Alert",    (json_int_t)priority_counter[LOG_ALERT],
        "Critical", (json_int_t)priority_counter[LOG_CRIT],
        "Error",    (json_int_t)priority_counter[LOG_ERR],
        "Warning",  (json_int_t)priority_counter[LOG_WARNING],
        "Info",     (json_int_t)priority_counter[LOG_INFO],
        "Debug",    (json_int_t)priority_counter[LOG_DEBUG],
        "Audit",    (json_int_t)priority_counter[LOG_AUDIT],
        "Monitor",  (json_int_t)priority_counter[LOG_MONITOR],
        "Lost",     (json_int_t)priv->lost_records
    );

    // append_yuno_metadata(gobj, jn_stats, stats); ???

    return msg_iev_build_response(
        gobj,
        0,
        0,
        0,
        jn_stats,
        kw  // owned
    );
}




            /***************************
             *      Commands
             ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_help(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    KW_INCREF(kw);
    json_t *jn_resp = gobj_build_cmds_doc(gobj, kw);
    return msg_iev_build_response(
        gobj,
        0,
        jn_resp,
        0,
        0,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *no_previous_summary(hgobj gobj, json_t *kw)
{
    return msg_iev_build_response(
        gobj,
        -1,
        json_sprintf("%s: No previous summary: the log file did not change since logcenter started",
            gobj_yuno_role_plus_name()
        ),
        0,
        0,
        kw  // owned
    );
}

/***************************************************************************
 *  No example in its details: a record can hold what its reader must not
 *  see (a role can have this command and not `search`)
 ***************************************************************************/
PRIVATE json_t *cmd_display_summary(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    BOOL details = kw_get_bool(gobj, kw, "details", 0, 0);
    json_t *jn_summary;
    if(kw_get_bool(gobj, kw, "previous", 0, 0)) {
        if(!priv->previous_summary) {
            return no_previous_summary(gobj, kw);
        }
        jn_summary = json_copy(priv->previous_summary);
        json_object_del(jn_summary, "Details");
        if(details) {
            json_t *jn_rows = json_array();
            size_t idx; json_t *jn_row;
            json_array_foreach(json_object_get(priv->previous_summary, "Details"), idx, jn_row) {
                jn_row = json_copy(jn_row);
                json_object_del(jn_row, "example");
                json_array_append_new(jn_rows, jn_row);
            }
            json_object_set_new(jn_summary, "Details", jn_rows);
        }
    } else {
        jn_summary = make_summary(gobj, TRUE);
        if(details) {
            json_object_set_new(jn_summary, "Details", list_details(gobj, FALSE));
        }
    }
    return msg_iev_build_response(
        gobj,
        0,
        0,
        0,
        jn_summary,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_display_summary_examples(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_examples;
    if(kw_get_bool(gobj, kw, "previous", 0, 0)) {
        if(!priv->previous_summary) {
            return no_previous_summary(gobj, kw);
        }
        jn_examples = json_incref(json_object_get(priv->previous_summary, "Details"));
    } else {
        jn_examples = list_details(gobj, TRUE);
    }
    return msg_iev_build_response(
        gobj,
        0,
        0,
        0,
        json_pack("{s:o}", "Details", jn_examples),
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_send_summary(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    char fecha[90];
    current_timestamp(fecha, sizeof(fecha));

    json_t *jn_summary = make_summary_for_email(gobj);
    gbuffer_t *gbuf_summary = gbuffer_create(
        32*1024,
        MIN(1*1024*1024L, gbmem_get_maximum_block())
    );
    gbuffer_printf(gbuf_summary, "From %s (%s, %s)\nat %s, \n\n",
        get_hostname(),
        node_uuid(),
        YUNETA_VERSION,
        fecha
    );
    json2gbuf(gbuf_summary, jn_summary, JSON_INDENT(4));
    gbuffer_printf(gbuf_summary, "\r\n");
    if(send_summary(gobj, gbuf_summary) < 0) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf(
                "%s: Summary report NOT sent: the emailsender does not take it. Is it connected?",
                gobj_yuno_role_plus_name()
            ),
            0,
            0,
            kw  // owned
        );
    }

    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf(
            "%s: Summary report given to the emailsender, to %s",
            gobj_yuno_role_plus_name(),
            gobj_read_str_attr(gobj, "to")
        ),
        0,
        0,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_enable_send_summary(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    gobj_write_bool_attr(gobj, "send_summary_disabled", FALSE);
    gobj_save_persistent_attrs(gobj, json_string("send_summary_disabled"));

    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: Send summary enabled", gobj_yuno_role_plus_name()),
        0,
        0,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_disable_send_summary(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    gobj_write_bool_attr(gobj, "send_summary_disabled", TRUE);
    gobj_save_persistent_attrs(gobj, json_string("send_summary_disabled"));

    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: Send summary disabled", gobj_yuno_role_plus_name()),
        0,
        0,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_reset_counters(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    BOOL keep_file = kw_get_bool(gobj, kw, "keep_file", 0, 0);
    reset_counters(gobj);
    if(!keep_file) {
        truncate_data_log_file(gobj);
    }
    return cmd_display_summary(gobj, "", kw, src);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_search(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *maxcount_ = kw_get_str(gobj, kw, "maxcount", "", 0);
    uint32_t maxcount = atoi(maxcount_);    // -1: all
    if(maxcount <= 0) {
        maxcount = SEARCH_MAXCOUNT;
    }
    json_t *jn_comment = 0;
    log_filter_t filter;
    if(read_log_filter(gobj, kw, &filter, &jn_comment) < 0) {
        return msg_iev_build_response(
            gobj,
            -1,
            jn_comment,
            0,
            0,
            kw  // owned
        );
    }
    if(empty_string(filter.text) && empty_string(filter.yuno) && empty_string(filter.msgset) &&
            empty_string(filter.level) && empty_string(filter.since) && empty_string(filter.until)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What text?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    json_t *jn_log_msg = search_log_message(gobj, &filter, maxcount, &jn_comment);
    if(json_array_size(jn_log_msg) >= maxcount) {
        jn_comment = json_sprintf(
            "%s: the first %lu records: the file can have more, use another maxcount (-1: all) or more filters",
            gobj_yuno_role_plus_name(),
            (unsigned long)maxcount
        );
    }
    return msg_iev_build_response(
        gobj,
        jn_log_msg? 0:-1,
        jn_comment,     // the cause, when the log file cannot be read
        0,
        jn_log_msg,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_tail(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *lines_ = kw_get_str(gobj, kw, "lines", "", 0);
    uint32_t lines = atoi(lines_);
    if(lines <= 0) {
        lines = 100;
    }
    json_t *jn_comment = 0;
    log_filter_t filter;
    if(read_log_filter(gobj, kw, &filter, &jn_comment) < 0) {
        return msg_iev_build_response(
            gobj,
            -1,
            jn_comment,
            0,
            0,
            kw  // owned
        );
    }
    json_t *jn_log_msg = tail_log_message(gobj, &filter, lines, &jn_comment);
    return msg_iev_build_response(
        gobj,
        jn_log_msg? 0:-1,
        jn_comment,     // the cause, when the log file cannot be read
        0,
        jn_log_msg,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_restart_yuneta(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    int enable = kw_get_int(gobj, kw, "enable", -1, KW_WILD_NUMBER);
    int timeout_restart_yuneta = kw_get_int(gobj, kw, "timeout_restart_yuneta", -1, KW_WILD_NUMBER);
    int queue_restart_limit = kw_get_int(gobj, kw, "queue_restart_limit", -1, KW_WILD_NUMBER);

    if(enable == -1) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What enable?.\nNow enable restart_yuneta_on_queue_alarm: %s, timeout_restart_yuneta: %d seconds, queue_restart_limit: %d",
                gobj_yuno_role_plus_name(),
                priv->restart_on_alarm?"YES":"NO",
                priv->timeout_restart_yuneta,
                priv->queue_restart_limit
            ),
            0,
            0,
            kw  // owned
        );
    }

    if(timeout_restart_yuneta != -1) {
        if(timeout_restart_yuneta < MIN_TIMEOUT_RESTART_YUNETA) {
            return msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("%s: timeout_restart_yuneta must be >= 3600 (1 hour).\nNow enable restart_yuneta_on_queue_alarm: %s, timeout_restart_yuneta: %d seconds, queue_restart_limit: %d",
                    gobj_yuno_role_plus_name(),
                    priv->restart_on_alarm?"YES":"NO",
                    priv->timeout_restart_yuneta,
                    priv->queue_restart_limit
                ),
                0,
                0,
                kw  // owned
            );
        }
    }

    if(queue_restart_limit != -1) {
        if(queue_restart_limit < MIN_QUEUE_RESTART_LIMIT) {
            return msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("%s: queue_restart_limit must be >= 10000 records.\nNow enable restart_yuneta_on_queue_alarm: %s, timeout_restart_yuneta: %d seconds, queue_restart_limit: %d",
                    gobj_yuno_role_plus_name(),
                    priv->restart_on_alarm?"YES":"NO",
                    priv->timeout_restart_yuneta,
                    priv->queue_restart_limit
                ),
                0,
                0,
                kw  // owned
            );
        }
    }

    gobj_write_bool_attr(gobj, "restart_on_alarm", enable?TRUE:FALSE);
    gobj_save_persistent_attrs(gobj, json_string("restart_on_alarm"));

    if(timeout_restart_yuneta != -1) {
        gobj_write_integer_attr(gobj, "timeout_restart_yuneta", timeout_restart_yuneta);
        gobj_save_persistent_attrs(gobj, json_string("timeout_restart_yuneta"));
    }

    if(queue_restart_limit != -1) {
        gobj_write_integer_attr(gobj, "queue_restart_limit", queue_restart_limit);
        gobj_save_persistent_attrs(gobj, json_string("queue_restart_limit"));
    }

    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: Enable restart_yuneta_on_queue_alarm: %s, timeout_restart_yuneta: %d seconds, queue_restart_limit: %d",
             gobj_yuno_role_plus_name(),
             enable?"YES":"NO",
             priv->timeout_restart_yuneta,
             priv->queue_restart_limit
        ),
        0,
        0,
        kw  // owned
    );
}




            /***************************
             *      Local Methods
             ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int truncate_data_log_file(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    if(priv->global_rotatory) {
        rotatory_truncate(priv->global_rotatory);
    }
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int reset_counters(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    memset(priority_counter, 0, sizeof(priority_counter));
    priv->since = time(NULL);

    /*
     *  New dicts, not cleared ones: previous_summary has these
     */
    JSON_DECREF(priv->global_alerts)
    JSON_DECREF(priv->global_criticals)
    JSON_DECREF(priv->global_errors)
    JSON_DECREF(priv->global_warnings)
    JSON_DECREF(priv->global_infos)
    priv->global_alerts = json_object();
    priv->global_criticals = json_object();
    priv->global_errors = json_object();
    priv->global_warnings = json_object();
    priv->global_infos = json_object();
    json_object_clear(priv->details);
    json_array_clear(priv->own_records);    // counted before

    priv->summary_keys = 0;
    priv->summary_full_said = FALSE;
    priv->lost_records = 0;
    const char *peername; json_t *jn_sender;
    json_object_foreach(priv->senders, peername, jn_sender) {
        json_object_set_new(jn_sender, "lost", json_integer(0));
    }

    return 0;
}

/***************************************************************************
 *  Return -1 if the emailsender does not take the email: C_IEVENT_CLI drops
 *  an event with no session. 0 says that it took it, not that it arrived.
 ***************************************************************************/
PRIVATE int send_email(
    hgobj gobj,
    const char *from,
    const char *to,
    const char *subject,
    gbuffer_t *gbuf)    // owned
{
    hgobj gobj_emailsender = gobj_find_service("emailsender", FALSE);
    if(!gobj_emailsender) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SERVICE,
            "msg",          "%s", "Service 'emailsender' not found",
            NULL
        );
        GBUFFER_DECREF(gbuf)
        return -1;
    }
    json_t *kw_email = json_object();
    json_object_set_new(kw_email, "from", json_string(from));
    json_object_set_new(kw_email, "to", json_string(to));
    json_object_set_new(kw_email, "subject", json_string(subject));
    json_object_set_new(kw_email,
        "gbuffer",
        json_integer((json_int_t)(uintptr_t)gbuf)
    );

    return gobj_send_event(gobj_emailsender, EV_SEND_EMAIL, kw_email, gobj);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int send_summary(hgobj gobj, gbuffer_t *gbuf)   // gbuf owned
{
    char subject[HOST_NAME_MAX + 256];
    snprintf(subject, sizeof(subject), "%s: %s", get_hostname(), gobj_read_str_attr(gobj, "subject"));
    return send_email(gobj,
        gobj_read_str_attr(gobj, "from"),
        gobj_read_str_attr(gobj, "to"),
        subject,
        gbuf
    );
}

/***************************************************************************
 *  The summary of a new log file is made inside the write of a record
 *  (cb_newfile()). When the record is a log of this yuno, glogger drops any
 *  other log made there, and the failure of the email was silent. So it is
 *  sent from an event, out of that write.
 ***************************************************************************/
PRIVATE void post_summary(hgobj gobj, gbuffer_t *gbuf)  // gbuf owned
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    summary_to_send_t *summary = gbmem_malloc(sizeof(summary_to_send_t));
    if(!summary) {
        // Error already logged
        GBUFFER_DECREF(gbuf)
        return;
    }
    summary->gbuf = gbuf;
    dl_add(&priv->dl_summaries, summary);

    if(!priv->summaries_posted) {
        if(gobj_post_event(gobj, EV_SEND_SUMMARIES, json_object(), gobj) == 0) {
            priv->summaries_posted = TRUE;
        }
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void free_summary(void *summary_)
{
    summary_to_send_t *summary = summary_;
    GBUFFER_DECREF(summary->gbuf)
    gbmem_free(summary);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void forget_summaries(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    dl_flush(&priv->dl_summaries, free_summary);
    if(priv->gobj_waited_emailsender) {
        gobj_unsubscribe_event(priv->gobj_waited_emailsender, EV_ON_OPEN, NULL, gobj);
        priv->gobj_waited_emailsender = NULL;
    }
}

/***************************************************************************
 *  Send the summaries, the oldest first. The ones that the emailsender does
 *  not take wait for its link.
 ***************************************************************************/
PRIVATE void send_summaries(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    int lost = 0;
    while(dl_size(&priv->dl_summaries) > MAX_SUMMARIES_WAITING) {
        dl_delete(&priv->dl_summaries, dl_first(&priv->dl_summaries), free_summary);
        lost++;
    }
    if(lost > 0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SERVICE,
            "msg",          "%s", "Too many summary emails wait for the emailsender: the oldest are lost",
            "lost",         "%d", lost,
            "summaries",    "%d", (int)dl_size(&priv->dl_summaries),
            NULL
        );
    }

    int sent = 0;
    summary_to_send_t *summary;
    while((summary = dl_first(&priv->dl_summaries))) {
        gbuffer_reset_rd(summary->gbuf);
        if(send_summary(gobj, gbuffer_incref(summary->gbuf)) < 0) {
            break;
        }
        dl_delete(&priv->dl_summaries, summary, free_summary);
        sent++;
    }

    if(dl_size(&priv->dl_summaries) == 0) {
        if(priv->gobj_waited_emailsender) {
            gobj_log_info(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INFO,
                "msg",          "%s", "Summary emails that waited for the emailsender, sent",
                "summaries",    "%d", sent,
                NULL
            );
            forget_summaries(gobj);
        }
        return;
    }

    if(priv->gobj_waited_emailsender) {
        return; // It was said when they began to wait
    }

    hgobj gobj_emailsender = gobj_find_service("emailsender", FALSE);
    if(!gobj_emailsender) {
        // Error already logged: there is no link to wait for
        forget_summaries(gobj);
        return;
    }
    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_SERVICE,
        "msg",          "%s", "The emailsender does not take the summary email: it waits for its link",
        "summaries",    "%d", (int)dl_size(&priv->dl_summaries),
        NULL
    );
    if(gobj_subscribe_event(gobj_emailsender, EV_ON_OPEN, NULL, gobj)) {
        priv->gobj_waited_emailsender = gobj_emailsender;
    } // else Error already logged: the next summary tries again
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *make_summary(hgobj gobj, BOOL show_internal_errors)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    json_t *jn_summary = json_object();

    flush_own_records(gobj);

    json_t *jn_global_stats = json_pack("{s:I, s:I, s:I, s:I, s:I, s:I, s:I, s:I, s:I}",
        "Alert",    (json_int_t)priority_counter[LOG_ALERT],
        "Critical", (json_int_t)priority_counter[LOG_CRIT],
        "Error",    (json_int_t)priority_counter[LOG_ERR],
        "Warning",  (json_int_t)priority_counter[LOG_WARNING],
        "Info",     (json_int_t)priority_counter[LOG_INFO],
        "Debug",    (json_int_t)priority_counter[LOG_DEBUG],
        "Audit",    (json_int_t)priority_counter[LOG_AUDIT],
        "Monitor",  (json_int_t)priority_counter[LOG_MONITOR],
        "Lost",     (json_int_t)priv->lost_records
    );
    json_object_set_new(jn_summary, "Global Counters", jn_global_stats);
    char since[90];
    json_object_set_new(jn_summary, "Since", json_string(t2timestamp(since, sizeof(since), priv->since, TRUE)));
    json_object_set_new(jn_summary, "Node Owner", json_string(gobj_yuno_node_owner()));

    if(show_internal_errors) { // THE same but in different order
        if(priority_counter[LOG_INFO]) {
            json_object_set(jn_summary, "Global Infos", priv->global_infos);
        }
        if(priority_counter[LOG_WARNING]) {
            json_object_set(jn_summary, "Global Warnings", priv->global_warnings);
        }
        if(priority_counter[LOG_ERR]) {
            json_object_set(jn_summary, "Global Errors", priv->global_errors);
        }
        if(priority_counter[LOG_ALERT]) {
            json_object_set(jn_summary, "Global Alerts", priv->global_alerts);
        }
        if(priority_counter[LOG_CRIT]) {
            json_object_set(jn_summary, "Global Criticals", priv->global_criticals);
        }
    } else {
        if(priority_counter[LOG_CRIT]) {
            json_object_set(jn_summary, "Global Criticals", priv->global_criticals);
        }
        if(priority_counter[LOG_ALERT]) {
            json_object_set(jn_summary, "Global Alerts", priv->global_alerts);
        }
        if(priority_counter[LOG_ERR]) {
            json_object_set(jn_summary, "Global Errors", priv->global_errors);
        }
        if(priority_counter[LOG_WARNING]) {
            json_object_set(jn_summary, "Global Warnings", priv->global_warnings);
        }
        if(priority_counter[LOG_INFO]) {
            json_object_set(jn_summary, "Global Infos", priv->global_infos);
        }
    }


    return jn_summary;
}

/***************************************************************************
 *  The details of the summary, the worst level first, each as
 *      {level, msgset, msg, detail, count, first, last, yunos: {name: count}, example}
 *  The example is the first record, as json, or as text if it was cut.
 ***************************************************************************/
PRIVATE json_t *list_details(hgobj gobj, BOOL with_example)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_list = json_array();
    for(int priority = LOG_ALERT; priority <= LOG_WARNING; priority++) {
        const char *level = level_name(priority);
        const char *key; json_t *jn_entry;
        json_object_foreach(priv->details, key, jn_entry) {
            if(strcmp(level, json_string_value(json_object_get(jn_entry, "level")))!=0) {
                continue;
            }
            char first[90];
            char last[90];
            t2timestamp(first, sizeof(first), json_integer_value(json_object_get(jn_entry, "first_t")), TRUE);
            t2timestamp(last, sizeof(last), json_integer_value(json_object_get(jn_entry, "last_t")), TRUE);
            json_t *jn_row = json_pack("{s:s, s:O, s:O, s:O, s:I, s:s, s:s, s:o}",
                "level", level,
                "msgset", json_object_get(jn_entry, "msgset"),
                "msg", json_object_get(jn_entry, "msg"),
                "detail", json_object_get(jn_entry, "detail"),
                "count", json_integer_value(json_object_get(jn_entry, "count")),
                "first", first,
                "last", last,
                "yunos", json_deep_copy(json_object_get(jn_entry, "yunos"))     // its counters go on
            );
            json_t *jn_example = json_object_get(jn_entry, "example");
            if(with_example && jn_example) {
                json_t *jn_record = json_loads(json_string_value(jn_example), JSON_DECODE_ANY|JSON_ALLOW_NUL, NULL);
                json_object_set_new(jn_row, "example", jn_record? jn_record : json_incref(jn_example));
            }
            json_array_append_new(jn_list, jn_row);
        }
    }
    return jn_list;
}

/***************************************************************************
 *  The summary with its first details, with no example: a record can hold
 *  what is not for an email. `display-summary-examples` shows it.
 ***************************************************************************/
PRIVATE json_t *make_summary_for_email(hgobj gobj)
{
    json_t *jn_summary = make_summary(gobj, FALSE);
    json_t *jn_details = list_details(gobj, FALSE);
    size_t all = json_array_size(jn_details);
    while(json_array_size(jn_details) > MAX_EMAIL_DETAILS) {
        json_array_remove(jn_details, json_array_size(jn_details) - 1);
    }
    if(all > 0) {
        json_object_set(jn_summary, "Details", jn_details);
    }
    if(all > MAX_EMAIL_DETAILS) {
        json_object_set_new(jn_summary, "Details not shown", json_integer((json_int_t)(all - MAX_EMAIL_DETAILS)));
    }
    JSON_DECREF(jn_details)
    return jn_summary;
}

/***************************************************************************
 *  The counters are of one log file: `reset` begins the ones of a new file,
 *  with the summary disabled too. The old ones stay as the previous summary:
 *  who reads the summary each few hours sees what came after its last look.
 *  With no `reset` it is the email of a disk or a memory that is low: the
 *  summary disabled does not stop it (up to 7.48.1 it did).
 ***************************************************************************/
PRIVATE int send_report_email(hgobj gobj, BOOL reset)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(reset) {
        char until[90];
        json_t *jn_previous = make_summary(gobj, TRUE);
        json_object_set_new(jn_previous, "Until", json_string(t2timestamp(until, sizeof(until), time(NULL), TRUE)));
        json_object_set_new(jn_previous, "Details", list_details(gobj, TRUE));
        JSON_DECREF(priv->previous_summary)
        priv->previous_summary = jn_previous;
    }

    if(gobj_read_bool_attr(gobj, "send_summary_disabled") &&
            (reset || empty_string(gobj_read_str_attr(gobj, "to")))) {
        if(reset) {
            reset_counters(gobj);
        }
        return 0;
    }

    /*
     *  Day changed, report errors
     */
    char fecha[90];
    current_timestamp(fecha, sizeof(fecha));

    json_t *jn_summary = make_summary_for_email(gobj);
    gbuffer_t *gbuf_summary = gbuffer_create(
        32*1024,
        MIN(1*1024*1024L, gbmem_get_maximum_block())
    );
    gbuffer_printf(gbuf_summary, "From %s (%s, %s)\nat %s, Logcenter Summary:\n\n",
        get_hostname(),
        node_uuid(),
        YUNETA_VERSION,
        fecha
    );
    json2gbuf(gbuf_summary, jn_summary, JSON_INDENT(4));
    gbuffer_printf(gbuf_summary, "\n\n");

    /*
     *  Reset counters
     */
    if(reset) {
        reset_counters(gobj);
    }

    /*
     *  Send summary
     */
    post_summary(gobj, gbuf_summary);

    return 0;
}

/***************************************************************************
 *  old_filename can be null
 ***************************************************************************/
PRIVATE int cb_newfile(void *user_data, const char *old_filename, const char *new_filename)
{
    hgobj gobj = user_data;
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!empty_string(old_filename)) {
        BOOL writing_peer_record = priv->writing_peer_record;
        priv->writing_peer_record = FALSE;  // what is logged here is of this yuno
        send_report_email(gobj, TRUE);
        priv->writing_peer_record = writing_peer_record;
    }
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int write2logs(hgobj gobj, int priority, gbuffer_t *gbuf)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char *bf = gbuffer_cur_rd_pointer(gbuf);
    priv->writing_peer_record = TRUE;
    _log_bf(priority, 0, bf, strlen(bf));
    priv->writing_peer_record = FALSE;
    return 0;
}

/***************************************************************************
 *  Log handler: a warning, or worse, of this yuno. Its records go straight
 *  to the file, not by the UDP port, and up to 7.44.5 no counter had them.
 *  glogger drops what is logged inside a write, so the summary takes the
 *  record later (flush_own_records()).
 ***************************************************************************/
PRIVATE int write_own_record(void *h, int priority, const char *bf, size_t len)
{
    hgobj gobj = h;
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->writing_peer_record || priority < 0 || priority >= MAX_PRIORITY_COUNTER) {
        return 0;
    }
    priority_counter[priority]++;
    if(json_array_size(priv->own_records) < MAX_OWN_RECORDS) {
        json_array_append_new(priv->own_records, json_pack("{s:i, s:o}",
            "priority", priority,
            "record", json_stringn(bf, len)
        ));
    }
    return 0;
}

/***************************************************************************
 *  The own records that wait, in the summary
 ***************************************************************************/
PRIVATE void flush_own_records(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(json_array_size(priv->own_records) == 0) {
        return;
    }
    json_t *jn_records = priv->own_records;
    priv->own_records = json_array();   // what is logged below waits in this one
    size_t idx; json_t *jn_own;
    json_array_foreach(jn_records, idx, jn_own) {
        const char *record = json_string_value(json_object_get(jn_own, "record"));
        json_t *jn_record = json_loads(record, JSON_DECODE_ANY|JSON_ALLOW_NUL, NULL);
        if(jn_record) {     // a trace is not json: only counted
            do_log_stats(gobj, (int)json_integer_value(json_object_get(jn_own, "priority")), jn_record, record, NULL);
            JSON_DECREF(jn_record)
        }
    }
    JSON_DECREF(jn_records)
}

/***************************************************************************
 *  A record of a peer that is refused, by its cause:
 *      REFUSED_TOO_SHORT       less than 17 bytes (priority, sequence, crc):
 *                              written to no log, counted in no stat;
 *      REFUSED_BAD_PRIORITY    its first byte is not '0'..'9'
 *                              (LOG_EMERG..LOG_MONITOR): the same;
 *      REFUSED_NOT_JSON        its priority is one of the summary, its body
 *                              starts with '{' and is not json: written and
 *                              counted by its priority, but not in the
 *                              summary;
 *      REFUSED_BAD_FIELD       a field the summary reads has another type
 *                              than its own (see do_log_stats()): written
 *                              and counted by its priority, and in the
 *                              summary only as far as its fields allow.
 *  Any process that reaches the UDP port sends as many as it wants, so each
 *  cause is said on its transition: the first one is a WARNING, then at
 *  most one each REFUSED_WARN_MSEC, with the records since the last one
 *  (`records`, this one included). `first_byte` is -1 for an empty frame,
 *  `len` the whole frame, as it arrived.
 ***************************************************************************/
PRIVATE void note_refused_record(
    hgobj gobj,
    refused_cause_t cause,
    int first_byte,
    const char *peername,
    int len
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    const char *msg = "";

    switch(cause) {
        case REFUSED_TOO_SHORT:
            msg = "Log record too short, not written";
            break;
        case REFUSED_BAD_PRIORITY:
            msg = "Log record with an invalid priority, not written";
            break;
        case REFUSED_NOT_JSON:
            msg = "Log record is not json, not in the summary";
            break;
        case REFUSED_BAD_FIELD:
            msg = "Log record with a field of the wrong type";
            break;
        default:
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "refusal cause UNKNOWN",
                "cause",        "%d", (int)cause,
                NULL
            );
            return;
    }

    priv->refused_since_warn[cause]++;

    if(priv->t_refused_warn[cause] != 0 && !test_msectimer(priv->t_refused_warn[cause])) {
        return; // counted, said at the next warning
    }

    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PROTOCOL,
        "msg",          "%s", msg,
        "peername",     "%s", peername?peername:"",
        "priority_byte", "%d", first_byte,
        "len",          "%d", len,
        "records",      "%ld", (long)priv->refused_since_warn[cause],
        "next_warning_in_ms", "%d", REFUSED_WARN_MSEC,
        NULL
    );
    priv->refused_since_warn[cause] = 0;
    priv->t_refused_warn[cause] = start_msectimer(REFUSED_WARN_MSEC);
}

/***************************************************************************
 *  Count the records that a sender sent and that never arrived: an UDP
 *  datagram is lost with nothing said, when the queue of the socket is full
 *  above all. Each sender numbers its own records from 0
 *  (log_udp_handler.c), so a jump in its sequence is what is missing. The
 *  records before the first one seen of a sender are not known.
 *
 *  A record behind the last one of its sender came late, and it was counted
 *  as lost: it is taken out of what THAT sender lost, never of another. The
 *  sequence 0, one far behind and one too far ahead are of another process
 *  with the same port: it is followed from there.
 *
 *  Said as a refused record is: the first loss, then at most one WARNING
 *  each LOST_WARN_MSEC, with the records lost since the last one.
 ***************************************************************************/
PRIVATE void follow_sequence(hgobj gobj, const char *peername, uint32_t sequence)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(empty_string(peername)) {
        return; // no sender to follow
    }

    json_t *jn_sender = json_object_get(priv->senders, peername);
    if(!jn_sender) {
        if(json_object_size(priv->senders) >= MAX_SENDERS) {
            json_object_del(
                priv->senders,
                json_object_iter_key(json_object_iter(priv->senders))
            );
        }
        json_object_set_new(
            priv->senders,
            peername,
            json_pack("{s:I, s:I}", "last", (json_int_t)sequence, "lost", (json_int_t)0)
        );
        return;
    }

    json_t *jn_last = json_object_get(jn_sender, "last");
    json_t *jn_lost = json_object_get(jn_sender, "lost");
    json_int_t last = json_integer_value(jn_last);
    json_int_t lost = json_integer_value(jn_lost);
    json_int_t jump = (json_int_t)sequence - last;

    if(sequence == 0 || jump < -MAX_LATE_RECORDS || jump > MAX_LOST_RECORDS) {
        json_integer_set(jn_last, sequence);
        json_integer_set(jn_lost, 0);
    } else if(jump > 0) {
        json_integer_set(jn_last, sequence);
        json_integer_set(jn_lost, lost + jump - 1);
        priv->lost_records += (uint64_t)(jump - 1);
        priv->lost_since_warn += (uint64_t)(jump - 1);
    } else if(lost > 0) {
        json_integer_set(jn_lost, lost - 1);
        priv->lost_records--;
        if(priv->lost_since_warn > 0) {
            priv->lost_since_warn--;
        }
    }

    if(priv->lost_since_warn == 0) {
        return;
    }
    if(priv->t_lost_warn != 0 && !test_msectimer(priv->t_lost_warn)) {
        return; // counted, said at the next warning
    }

    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PROTOCOL,
        "msg",          "%s", "Log records lost on their way to logcenter",
        "peername",     "%s", peername,
        "sequence",     "%lu", (unsigned long)sequence,
        "last_sequence", "%lu", (unsigned long)last,
        "records",      "%lu", (unsigned long)priv->lost_since_warn,
        "next_warning_in_ms", "%d", LOST_WARN_MSEC,
        NULL
    );
    priv->lost_since_warn = 0;
    priv->t_lost_warn = start_msectimer(LOST_WARN_MSEC);
}

/***************************************************************************
 *  The stats dict of `key` inside `dict`, created when missing. A key, not
 *  a path: the names come from the log records peers send.
 ***************************************************************************/
PRIVATE json_t *stats_subdict(hgobj gobj, json_t *dict, const char *key)
{
    json_t *sub = json_object_get(dict, key);
    if(json_is_object(sub)) {
        return sub;
    }
    sub = json_object();
    if(json_object_set_new(dict, key, sub) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "cannot add a stats dict",
            "key",          "%s", key,
            NULL
        );
        return NULL;
    }
    return sub;
}

/***************************************************************************
 *  The key that counts `key` in `dict`, a dict of the summary: itself when
 *  the dict has it or the summary takes one entry more, SUMMARY_OTHERS when
 *  the summary is full (`max_summary_keys`, 0: never). The names come in
 *  the records of the peers, any process that reaches the UDP port: with
 *  no bound, a peer that sends a new msg in each record makes the summary
 *  grow until the memory of the yuno ends (up to 7.33.0). An entry of
 *  SUMMARY_OTHERS is not counted: there is one per dict at most. Said
 *  with ONE WARNING, until the counters are reset.
 ***************************************************************************/
PRIVATE const char *summary_key(hgobj gobj, json_t *dict, const char *key)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(json_object_get(dict, key)) {
        return key;
    }
    json_int_t max_summary_keys = gobj_read_integer_attr(gobj, "max_summary_keys");
    if(max_summary_keys <= 0 || priv->summary_keys < max_summary_keys) {
        priv->summary_keys++;
        return key;
    }
    if(!priv->summary_full_said) {
        priv->summary_full_said = TRUE;
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", "Summary full: the records of a new msgset, msg or detail are counted under (others)",
            "max_summary_keys", "%lld", (long long)max_summary_keys,
            NULL
        );
    }
    return SUMMARY_OTHERS;
}

/***************************************************************************
 *  One more of `key` in `dict`.
 ***************************************************************************/
PRIVATE void stats_count(json_t *dict, const char *key)
{
    json_int_t counter = json_integer_value(json_object_get(dict, key));
    json_object_set_new(dict, key, json_integer(counter + 1));
}

/***************************************************************************
 *  The dict of the summary that counts the records of a priority, NULL for
 *  a priority that is not in the summary. The ONE list of them: it also
 *  decides whether a record is parsed at all.
 ***************************************************************************/
PRIVATE json_t *summary_of_priority(hgobj gobj, int priority)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    switch(priority) {
        case LOG_ALERT:
            return priv->global_alerts;
        case LOG_CRIT:
            return priv->global_criticals;
        case LOG_ERR:
            return priv->global_errors;
        case LOG_WARNING:
            return priv->global_warnings;
        case LOG_INFO:
            return priv->global_infos;
        default:
            return NULL;
    }
}

/***************************************************************************
 *  A field of a record that must be a string, read by KEY: its text, NULL
 *  when it is absent or null. Of another type it is NULL too and
 *  `*bad_field` is set. Not kw_get_str(): for another type it logs an ERROR
 *  with a stack and the whole record, and the record is a peer's.
 ***************************************************************************/
PRIVATE const char *record_str(json_t *jn_record, const char *key, BOOL *bad_field)
{
    json_t *jn_value = json_object_get(jn_record, key);
    if(json_is_string(jn_value)) {
        return json_string_value(jn_value);
    }
    if(jn_value && !json_is_null(jn_value) && bad_field) {
        *bad_field = TRUE;
    }
    return NULL;
}

/***************************************************************************
 *  A level by the name that the log file gives it
 ***************************************************************************/
PRIVATE const char *level_name(int priority)
{
    switch(priority) {
        case LOG_ALERT:
            return "ALERT";
        case LOG_CRIT:
            return "CRITICAL";
        case LOG_ERR:
            return "ERROR";
        case LOG_WARNING:
            return "WARNING";
        default:
            return "";
    }
}

/***************************************************************************
 *  The levels of EV_LOG_ERRORS: this priority and the worse ones
 ***************************************************************************/
PRIVATE int read_told_priority(hgobj gobj)
{
    const char *level = gobj_read_str_attr(gobj, "log_errors_level");
    if(level && strcasecmp(level, "error")==0) {
        return LOG_ERR;
    }
    if(!level || strcasecmp(level, "warning")!=0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_CONFIGURATION,
            "msg",          "%s", "log_errors_level is not 'warning' nor 'error': 'warning' used",
            "log_errors_level", "%s", level? level : "",
            NULL
        );
    }
    return LOG_WARNING;
}

/***************************************************************************
 *  The field of the record that says which one of the same msg it is
 *  (attribute summary_details), NULL if the msg has none
 ***************************************************************************/
PRIVATE const char *detail_of_record(
    hgobj gobj,
    const char *msg,
    json_t *jn_record,
    char *bf,       // for a number
    size_t bfsize,
    BOOL *bad_field
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *beginning; json_t *jn_field;
    json_object_foreach(priv->summary_details, beginning, jn_field) {
        const char *field = json_string_value(jn_field);
        if(empty_string(beginning) || empty_string(field) ||
                strncmp(msg, beginning, strlen(beginning))!=0) {
            continue;
        }
        json_t *jn_value = json_object_get(jn_record, field);
        if(json_is_integer(jn_value)) {
            snprintf(bf, bfsize, "%lld", (long long)json_integer_value(jn_value));
            return bf;
        }
        return record_str(jn_record, field, bad_field);
    }
    return NULL;
}

/***************************************************************************
 *  A name of a record, cut to its buffer
 ***************************************************************************/
PRIVATE void cut_name(char *bf, size_t bfsize, const char *name)
{
    int len = utf8_prefix_len(name, (int)bfsize - 1);
    memcpy(bf, name? name : "", (size_t)len);
    bf[len] = 0;
}

/***************************************************************************
 *  Who, when and an example of a warning or worse: in the details of the
 *  summary, one entry by its level and names, and in the rows of the next
 *  EV_LOG_ERRORS, one for each yuno. Both are bounded: the names are of the
 *  peers, any process that reaches the UDP port.
 ***************************************************************************/
PRIVATE void note_details(
    hgobj gobj,
    int priority,
    const char *msgset,
    const char *msg,
    const char *detail,
    const char *yuno,
    const char *record  // NULL: no example
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priority > LOG_WARNING) {
        return;
    }
    char yuno_[MAX_DETAIL_WHO];
    char msgset_[MAX_DETAIL_WHO];
    char msg_[MAX_DETAIL_NAME];
    char detail_[MAX_DETAIL_NAME];
    cut_name(yuno_, sizeof(yuno_), yuno);
    cut_name(msgset_, sizeof(msgset_), msgset);
    cut_name(msg_, sizeof(msg_), msg);
    cut_name(detail_, sizeof(detail_), detail);

    char row_key[2*MAX_DETAIL_WHO + 2*MAX_DETAIL_NAME + 32];
    snprintf(row_key, sizeof(row_key), "%s\n%d\n%s\n%s\n%s", yuno_, priority, msgset_, msg_, detail_);
    const char *entry_key = row_key + strlen(yuno_) + 1;    // the same with no yuno

    json_int_t now = (json_int_t)time(NULL);
    json_t *jn_entry = json_object_get(priv->details, entry_key);
    if(!jn_entry && json_object_size(priv->details) < MAX_SUMMARY_DETAILS) {
        jn_entry = json_pack("{s:s, s:s, s:s, s:s, s:I, s:I, s:I, s:{}}",
            "level", level_name(priority),
            "msgset", msgset_,
            "msg", msg_,
            "detail", detail_,
            "count", (json_int_t)0,
            "first_t", now,
            "last_t", now,
            "yunos"
        );
        if(record) {
            json_object_set_new(jn_entry, "example",
                json_stringn(record, (size_t)utf8_prefix_len(record, MAX_DETAIL_EXAMPLE))
            );
        }
        json_object_set_new(priv->details, entry_key, jn_entry);
    }
    if(jn_entry) {
        stats_count(jn_entry, "count");
        json_object_set_new(jn_entry, "last_t", json_integer(now));
        json_t *jn_yunos = json_object_get(jn_entry, "yunos");
        BOOL named = json_object_get(jn_yunos, yuno_) || json_object_size(jn_yunos) < MAX_DETAIL_YUNOS;
        stats_count(jn_yunos, named? yuno_ : SUMMARY_OTHERS);
    }

    if(priority > priv->told_priority) {
        return;
    }
    json_t *jn_row = json_object_get(priv->errors_to_tell, row_key);
    if(!jn_row && json_object_size(priv->errors_to_tell) >= MAX_TOLD_ERRORS) {
        priv->errors_not_listed++;
        return;
    }
    if(!jn_row) {
        jn_row = json_pack("{s:s, s:s, s:s, s:s, s:s, s:I, s:I, s:I}",
            "yuno", yuno_,
            "level", level_name(priority),
            "msgset", msgset_,
            "msg", msg_,
            "detail", detail_,
            "count", (json_int_t)0,
            "first_t", now,
            "last_t", now
        );
        json_object_set_new(priv->errors_to_tell, row_key, jn_row);
    }
    stats_count(jn_row, "count");
    json_object_set_new(jn_row, "last_t", json_integer(now));
}

/***************************************************************************
 *  Publish the warnings and errors since the last time, grouped: the first
 *  one in the next tick, what comes after it one log_errors_period later
 ***************************************************************************/
PRIVATE void tell_errors(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(json_object_size(priv->errors_to_tell) == 0) {
        return;
    }
    if(priv->t_tell_errors != 0 && !test_msectimer(priv->t_tell_errors)) {
        return;
    }
    json_t *jn_errors = json_array();
    const char *row_key; json_t *jn_row;
    json_object_foreach(priv->errors_to_tell, row_key, jn_row) {
        json_array_append(jn_errors, jn_row);
    }
    json_t *kw_errors = json_pack("{s:o, s:I}",
        "errors", jn_errors,
        "more", priv->errors_not_listed
    );
    json_object_clear(priv->errors_to_tell);
    priv->errors_not_listed = 0;
    json_int_t period = gobj_read_integer_attr(gobj, "log_errors_period");
    priv->t_tell_errors = start_msectimer(MAX(period, MIN_LOG_ERRORS_PERIOD));

    gobj_publish_event(gobj, EV_LOG_ERRORS, kw_errors);
}

/***************************************************************************
 *  Save log
 *  `bad_field` (may be NULL) is set when a field read here has another
 *  type than its own: msgset, msg, the detail of a msg (summary_details),
 *  process or queue_size. Nothing is logged here for it: the caller knows
 *  whose record it is.
 ***************************************************************************/
PRIVATE int do_log_stats(
    hgobj gobj,
    int priority,
    json_t *kw,
    const char *record, // its text, NULL if it has none
    BOOL *bad_field
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    json_t *jn_dict = summary_of_priority(gobj, priority);
    if(!jn_dict) {
        return -1;
    }
    const char *msgset = record_str(kw, "msgset", bad_field);
    const char *msg = record_str(kw, "msg", bad_field);
    if(!msgset || !msg) {
        return -1;
    }

    /*
     *  Every name below comes from the log record a peer sent: each is a
     *  KEY of the stats, never a path. Read as paths, an empty msgset or one
     *  holding the path delimiter left the stats dict NULL (an orphan per
     *  record), and the counters were read by path but written by key.
     */
    json_t *jn_set = stats_subdict(gobj, jn_dict, summary_key(gobj, jn_dict, msgset));
    if(!jn_set) {
        return -1;  // Error already logged
    }

    char number[32];
    const char *detail = detail_of_record(gobj, msg, kw, number, sizeof(number), bad_field);

    /*
     *  A msg counted with a detail is a dict of details; one counted
     *  without, an integer. The same msg can come both ways: the integer
     *  becomes the "" entry of the dict, and a msg with no detail counts
     *  under "" once it is a dict. Before, each way overwrote the other,
     *  and the counters per detail were lost.
     */
    const char *msg_key = summary_key(gobj, jn_set, msg);
    json_t *jn_msg = json_object_get(jn_set, msg_key);
    if(!empty_string(detail) || json_is_object(jn_msg)) {
        if(jn_msg && !json_is_object(jn_msg)) {
            json_int_t without_detail = json_integer_value(jn_msg);
            json_t *jn_details = json_object();
            json_object_set_new(jn_details, "", json_integer(without_detail));
            json_object_set_new(jn_set, msg_key, jn_details);
        }
        json_t *jn_level1 = stats_subdict(gobj, jn_set, msg_key);
        if(!jn_level1) {
            return -1;  // Error already logged
        }
        stats_count(jn_level1, empty_string(detail)? "" : summary_key(gobj, jn_level1, detail));
    } else {
        stats_count(jn_set, msg_key);
    }
    note_details(gobj, priority, msgset, msg, detail, record_str(kw, "process", bad_field), record);

    if(strcmp(msgset, MSGSET_QUEUE)==0) {
        json_t *jn_queue_size = json_object_get(kw, "queue_size");
        /*
         *  A record without queue_size, or with one that is no number,
         *  restarts nothing. Up to 7.33.0 it counted as 10000, the lowest
         *  queue_restart_limit the command takes: with that limit, every
         *  record of the msgset restarted the node, the INFO "Queue opened"
         *  of a gate that starts too.
         */
        json_int_t queue_size = -1;
        if(json_is_integer(jn_queue_size)) {
            queue_size = json_integer_value(jn_queue_size);
        } else if(json_is_real(jn_queue_size)) {
            double real_size = json_real_value(jn_queue_size);  // a peer's: any value
            if(real_size >= 9.2e18) {
                queue_size = LLONG_MAX;   // json_int_t is a long long
            } else if(real_size >= 0) {
                queue_size = (json_int_t)real_size;
            }
        } else if(jn_queue_size && bad_field) {
            *bad_field = TRUE;
        }
        if(priv->restart_on_alarm && priv->queue_restart_limit > 0 && queue_size >= priv->queue_restart_limit) {
            if(priv->timeout_restart_yuneta) {
                if(priv->t_restart == 0) {
                    priv->t_restart = start_sectimer(priv->timeout_restart_yuneta);
                    run_restart_yuneta_command(gobj);
                } else {
                    if(test_sectimer(priv->t_restart)) {
                        priv->t_restart = start_sectimer(priv->timeout_restart_yuneta);
                        run_restart_yuneta_command(gobj);
                    }
                }
            }
        }
    }

    return 0;
}

/***************************************************************************
 *  Run restart_yuneta_command, and say how it ended when it did not
 *  succeed: restart-yuneta refuses (sudo does not allow the restart of the
 *  agent's unit) or fails (systemctl) with exit 1 and a line on its stderr,
 *  which goes nowhere a yuno reads; the shell answers 126/127 for a
 *  command it cannot run. Any other code is the command's own: the text
 *  names no cause it cannot know. Up to 7.25.22 only a system() that
 *  could not run was said. It waits for the command, as always: under the
 *  units that is the agent's restart (its stop and start, bounded by their
 *  timeouts), and the refusal of sudo is said at once.
 ***************************************************************************/
PRIVATE void run_restart_yuneta_command(hgobj gobj)
{
    const char *restart_yuneta_command = gobj_read_str_attr(gobj, "restart_yuneta_command");
    if(empty_string(restart_yuneta_command)) {
        /*
         *  system(NULL) asks whether a shell exists, and answers 1: it was
         *  read as "killed by signal 1"
         */
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_CONFIGURATION,
            "msg",          "%s", "No restart yuneta command configured: yuneta not restarted",
            NULL
        );
        return;
    }
    /*
     *  run_process2() and not system(): the command starts with no signal
     *  blocked (system() gives it the yuno's mask, the signals the yuno
     *  keeps for its signalfd), and SIGQUIT is not set to SIG_IGN while it
     *  runs (that throws away a stop that is pending)
     */
    char *const argv[] = {"sh", "-c", (char *)restart_yuneta_command, NULL};
    int ret = run_process2("/bin/sh", argv);
    if(ret < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "The restart yuneta command could not be run: yuneta not restarted",
            "command",      "%s", restart_yuneta_command,
            NULL
        );
        return;
    }
    if(WIFSIGNALED(ret)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "The restart yuneta command was killed by a signal",
            "command",      "%s", restart_yuneta_command,
            "signal",       "%d", WTERMSIG(ret),
            NULL
        );
        return;
    }
    if(WIFEXITED(ret) && WEXITSTATUS(ret) != 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "The restart yuneta command failed: see its exit code (the shell answers 126/127 for a command not runnable or not found; restart-yuneta answers 1, and says why on its stderr)",
            "command",      "%s", restart_yuneta_command,
            "exit_code",    "%d", WEXITSTATUS(ret),
            NULL
        );
    }
}

/***************************************************************************
 *  Search text in some value of dict
 ***************************************************************************/
PRIVATE BOOL text_in_dict(json_t *jn_dict, const char *text)
{
    json_t *jn_value;
    const char *key;
    json_object_foreach(jn_dict, key, jn_value) {
        if(json_is_string(jn_value)) {
            const char *text_ = json_string_value(jn_value);
            if(!empty_string(text_)) {
                if(strstr(text_, text)) {
                    return TRUE;
                }
            }
        }
    }
    return FALSE;
}

/***************************************************************************
 *  The value of an attribute of the restart of yuneta that the command of
 *  restart-yuneta-on-queue-alarm checks, and a write-attr or a configuration
 *  do not: below its minimum, the minimum. 0 stays: no restart.
 ***************************************************************************/
PRIVATE int not_below(hgobj gobj, const char *attribute, int minimum, BOOL say)
{
    json_int_t value = gobj_read_integer_attr(gobj, attribute);
    if(value <= 0) {
        return 0;
    }
    if(value < minimum) {
        if(say) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "An attribute of the restart of yuneta is below its minimum: the minimum is used",
                "attribute",    "%s", attribute,
                "value",        "%ld", (long)value,
                "minimum",      "%d", minimum,
                NULL
            );
        }
        return minimum;
    }
    return (int)MIN(value, INT_MAX);
}

/***************************************************************************
 *  Record framing on disk: rotatory_write() (rotatory.c) writes every log
 *  record as "<PRIORITY>: <payload>\n", where <PRIORITY> is one of the
 *  priority_names. That prefix at column 0 is the ONLY record delimiter that
 *  survives on disk — the UDP wire '\0' terminator is dropped at write time,
 *  JSON payloads may be pretty-printed across several physical lines, and
 *  braces / newlines occur INSIDE the JSON. So a record starts at a line that
 *  begins with a known priority prefix.
 ***************************************************************************/
PRIVATE const char *log_priority_prefixes[] = {
    // Keep in sync with priority_names[] in kernel/c/gobj-c/src/rotatory.c
    "EMERG: ", "ALERT: ", "CRITICAL: ", "ERROR: ", "WARNING: ",
    "NOTICE: ", "INFO: ", "DEBUG: ", "MONITOR: ",   // an audit record has no prefix
    0
};

PRIVATE BOOL is_record_start(const char *line)
{
    for(int i=0; log_priority_prefixes[i]; i++) {
        const char *pfx = log_priority_prefixes[i];
        if(strncmp(line, pfx, strlen(pfx))==0) {
            return TRUE;
        }
    }
    return FALSE;
}

/***************************************************************************
 *  A time of the filter, as the records write it: "2026-12-30T10:00:00"
 ***************************************************************************/
PRIVATE int read_filter_time(
    hgobj gobj,
    json_t *kw,
    const char *key,
    char *bf,
    size_t bfsize,
    json_t **jn_comment
)
{
    const char *date = kw_get_str(gobj, kw, key, "", 0);
    *bf = 0;
    if(empty_string(date)) {
        return 0;
    }
    int bad_date = 0;
    time_t t = (time_t)approxidate_careful(date, &bad_date);
    struct tm tm;
    if(bad_date || !localtime_r(&t, &tm)) {
        *jn_comment = json_sprintf("%s: What %s? It is not a date: '%s'", gobj_yuno_role_plus_name(), key, date);
        return -1;
    }
    strftime(bf, bfsize, "%Y-%m-%dT%H:%M:%S", &tm);
    return 0;
}

/***************************************************************************
 *  The filter of a search or a tail. Its strings are of kw.
 *  Return -1 with the cause in `jn_comment`
 ***************************************************************************/
PRIVATE int read_log_filter(hgobj gobj, json_t *kw, log_filter_t *filter, json_t **jn_comment)
{
    memset(filter, 0, sizeof(*filter));
    filter->text = kw_get_str(gobj, kw, "text", "", 0);
    filter->yuno = kw_get_str(gobj, kw, "log_yuno", "", 0);
    filter->msgset = kw_get_str(gobj, kw, "log_msgset", "", 0);

    const char *level = kw_get_str(gobj, kw, "log_level", "", 0);
    if(!empty_string(level)) {
        char prefix[sizeof(filter->level) + 2];
        snprintf(filter->level, sizeof(filter->level), "%s", level);
        for(char *p = filter->level; *p; p++) {
            *p = (char)toupper((unsigned char)*p);
        }
        snprintf(prefix, sizeof(prefix), "%s: ", filter->level);
        if(!is_record_start(prefix)) {
            *jn_comment = json_sprintf(
                "%s: What log_level? It is not a level: '%s' (ALERT, CRITICAL, ERROR, WARNING, INFO, DEBUG...)",
                gobj_yuno_role_plus_name(), level
            );
            return -1;
        }
    }
    if(read_filter_time(gobj, kw, "since", filter->since, sizeof(filter->since), jn_comment) < 0 ||
            read_filter_time(gobj, kw, "until", filter->until, sizeof(filter->until), jn_comment) < 0) {
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  Is this time of a record in the filter? The two are of the same clock,
 *  with the same digits, so their order is the one of their texts
 ***************************************************************************/
PRIVATE BOOL time_in_filter(const char *timestamp, const log_filter_t *filter)
{
    if(!empty_string(filter->since) && strncmp(timestamp, filter->since, strlen(filter->since)) < 0) {
        return FALSE;
    }
    if(!empty_string(filter->until) && strncmp(timestamp, filter->until, strlen(filter->until)) > 0) {
        return FALSE;
    }
    return TRUE;
}

/***************************************************************************
 *  Can this block be a record of the filter? Asked before it is parsed.
 *  In a block with no backslash every string is written as it is read (the
 *  escapes of json all begin with one), so a value with the text means a
 *  block with the text: a block with neither is not one.
 ***************************************************************************/
PRIVATE BOOL block_may_match(
    const char *block,
    const char *start,  // the first '{' of the block
    const log_filter_t *filter
)
{
    size_t len = strlen(filter->level);
    if(len > 0 && (strncmp(block, filter->level, len)!=0 || block[len] != ':')) {
        return FALSE;
    }

    const char *first_field = start + 1;
    while(isspace((unsigned char)*first_field)) {
        first_field++;
    }
    const char *mark = "\"timestamp\": \"";
    if(strncmp(first_field, mark, strlen(mark))==0 && !time_in_filter(first_field + strlen(mark), filter)) {
        return FALSE;
    }

    if((empty_string(filter->text) || strstr(start, filter->text)) &&
            (empty_string(filter->yuno) || strstr(start, filter->yuno)) &&
            (empty_string(filter->msgset) || strstr(start, filter->msgset))) {
        return TRUE;
    }
    return strchr(start, '\\')? TRUE : FALSE;
}

/***************************************************************************
 *  Is this record of the filter? Its level is in its block, not in it.
 ***************************************************************************/
PRIVATE BOOL record_matches(json_t *jn_record, const log_filter_t *filter)
{
    if(!empty_string(filter->text) && !text_in_dict(jn_record, filter->text)) {
        return FALSE;
    }
    if(!empty_string(filter->yuno)) {
        const char *yuno = record_str(jn_record, "process", NULL);
        size_t len = strlen(filter->yuno);
        if(!yuno || strncmp(yuno, filter->yuno, len)!=0 || (yuno[len] != 0 && yuno[len] != '^')) {
            return FALSE;
        }
    }
    if(!empty_string(filter->msgset)) {
        const char *msgset = record_str(jn_record, "msgset", NULL);
        if(!msgset || strcmp(msgset, filter->msgset)!=0) {
            return FALSE;
        }
    }
    if(!empty_string(filter->since) || !empty_string(filter->until)) {
        const char *timestamp = record_str(jn_record, "timestamp", NULL);
        if(!timestamp || !time_in_filter(timestamp, filter)) {
            return FALSE;
        }
    }
    return TRUE;
}

/***************************************************************************
 *  Collect one accumulated record block. The JSON payload starts at the first
 *  '{' (the "<PRIORITY>: " prefix and any plain-text record without a '{' —
 *  e.g. a stack-trace line — are skipped, as the old splitter did).
 *      tail         : keep only the last `maxcount` records of the filter.
 *      ring != NULL : tail too, keep the last records as text, not parsed.
 *      else         : search, collect the records of the filter; stop at
 *                     `maxcount` (sets *fin).
 *  A truncated/corrupt block fails legalstring2json and is silently skipped —
 *  it NEVER aborts.
 ***************************************************************************/
PRIVATE void collect_record(
    hgobj gobj,
    const char *block,
    json_t *jn_list,
    uint32_t maxcount,
    const log_filter_t *filter,
    BOOL tail,
    int *currcount,
    BOOL *fin,
    tail_ring_t *ring
)
{
    const char *start = block? strchr(block, '{') : 0;
    if(!start || !block_may_match(block, start, filter)) {
        return;
    }
    if(ring) {
        char *copy = gbmem_strdup(start);
        if(!copy) {
            // Error already logged
            ring->failed = TRUE;
            return;
        }
        if(ring->count == ring->size) {
            GBMEM_FREE(ring->blocks[ring->first])
            ring->blocks[ring->first] = copy;
            ring->first = (ring->first + 1) % ring->size;
            ring->dropped = TRUE;
        } else {
            ring->blocks[(ring->first + ring->count) % ring->size] = copy;
            ring->count++;
        }
        return;
    }
    json_t *jn_dict = legalstring2json(start, FALSE);
    if(!jn_dict) {
        // Truncated or corrupt record: skip it, never abort.
        return;
    }
    if(!record_matches(jn_dict, filter)) {
        json_decref(jn_dict);
    } else if(tail) {
        if(json_array_size(jn_list) >= maxcount) {
            json_array_remove(jn_list, 0);
        }
        json_array_append_new(jn_list, jn_dict);
    } else {
        json_array_append_new(jn_list, jn_dict);
        (*currcount)++;
        if((uint32_t)(*currcount) >= maxcount) {
            *fin = TRUE;
        }
    }
}

/***************************************************************************
 *  Extrae el json del fichero, fill a list of dicts.
 *
 *  Records are split on the "<PRIORITY>: " line prefix (see is_record_start),
 *  NOT by brace-counting: a truncated UDP datagram leaves a '{' with no
 *  matching '}', and the old brace-counting splitter then grew its buffer
 *  until it overflowed the maximum block and abort()ed — taking the whole
 *  daemon down on a read-only search. Now a corrupt/truncated record just
 *  fails to parse and is skipped, bounded by the next record's prefix.
 ***************************************************************************/
PRIVATE json_t *extrae_json(
    hgobj gobj,
    FILE *file,
    uint32_t maxcount,
    json_t *jn_list,
    const log_filter_t *filter,
    BOOL tail,
    tail_ring_t *ring
)
{
    int currcount = 0;
    BOOL fin = FALSE;
    gbuffer_t *line = gbuffer_create(4*1024, gbmem_get_maximum_block());
    gbuffer_t *record = gbuffer_create(4*1024, gbmem_get_maximum_block());

    #define READ_BLOCK_SIZE     (64*1024)
    #define TAIL_WINDOW_SIZE    (16*1024*1024)   // tail reads only the last window
    char *readbuf = gbmem_malloc(READ_BLOCK_SIZE);

    /*
     *  A tail only needs the last records: seek to the last window instead of
     *  scanning a possibly huge (hundreds of MB) log, then drop the leading
     *  partial line so we start on a record boundary. A search must scan the
     *  whole file from the start.
     */
    if(tail) {
        if(fseek(file, 0, SEEK_END)==0) {
            long filesize = ftell(file);
            if(filesize > TAIL_WINDOW_SIZE) {
                fseek(file, filesize - TAIL_WINDOW_SIZE, SEEK_SET);
                int c;
                while((c=fgetc(file))!=EOF && c!='\n') {
                    ; // drop the partial first line
                }
            } else {
                fseek(file, 0, SEEK_SET);
            }
        }
    }

    /*
     *  Read in blocks and split lines with memchr — far faster than fgetc()
     *  per byte on a multi-hundred-MB log. `line` accumulates one physical line
     *  (it may span block boundaries); `record` accumulates a full record
     *  (possibly multi-line) until the next "<PRIORITY>: " prefix.
     */
    size_t n;
    while(!fin && readbuf && (n=fread(readbuf, 1, READ_BLOCK_SIZE, file))>0) {
        size_t i = 0;
        while(i < n && !fin) {
            char *base = readbuf + i;
            char *nl = memchr(base, '\n', n - i);
            size_t seglen = nl? (size_t)(nl - base) : (n - i);
            if(seglen > 0 && gbuffer_append(line, base, (int)seglen)<=0) {
                // Single line bigger than the max block: drop it, keep scanning.
                gbuffer_clear(line);
            }
            if(!nl) {
                break;   // line continues in the next block
            }

            /*
             *  Complete physical line in `line` (newline stripped).
             */
            char *line_str = gbuffer_cur_rd_pointer(line);
            int linelen = (int)gbuffer_leftbytes(line);
            if(is_record_start(line_str)) {
                // A new record begins: flush the one accumulated so far.
                collect_record(gobj, gbuffer_cur_rd_pointer(record), jn_list,
                    maxcount, filter, tail, &currcount, &fin, ring);
                gbuffer_clear(record);
            }
            /*
             *  Append this line (with its newline) to the current record. On
             *  overflow — a runaway region with no recognizable next prefix —
             *  drop the record and resync instead of aborting.
             */
            if((linelen > 0 && gbuffer_append(record, line_str, linelen)<=0) ||
                    gbuffer_append(record, "\n", 1)<=0) {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_INTERNAL,
                    "msg",          "%s", "log record too big, skipping",
                    NULL
                );
                gbuffer_clear(record);
            }
            gbuffer_clear(line);
            i += seglen + 1;   // past the '\n'
        }
    }

    /*
     *  Last record. A trailing partial line (file not ending in '\n') is left
     *  in `line`; fold it into `record` before the final flush.
     */
    if(!fin) {
        if(gbuffer_leftbytes(line) > 0) {
            char *line_str = gbuffer_cur_rd_pointer(line);
            if(is_record_start(line_str)) {
                collect_record(gobj, gbuffer_cur_rd_pointer(record), jn_list,
                    maxcount, filter, tail, &currcount, &fin, ring);
                gbuffer_clear(record);
            }
            gbuffer_append(record, line_str, (int)gbuffer_leftbytes(line));
        }
        collect_record(gobj, gbuffer_cur_rd_pointer(record), jn_list,
            maxcount, filter, tail, &currcount, &fin, ring);
    }

    if(readbuf) {
        gbmem_free(readbuf);
    }
    gbuffer_decref(line);
    gbuffer_decref(record);

    return jn_list;
}

/***************************************************************************
 *  The last `lines` records of the filter in the file. Only the records it answers are
 *  parsed: the scan keeps the last blocks as text, and they are parsed at
 *  the end, from the newest back, until `lines` of them are json. Up to
 *  7.33.0 every record of the window was parsed, to keep the last ones.
 *  A block that is not json is not a record (a datagram that came cut, the
 *  last one when the file ends in the middle of a write), so the ring holds
 *  TAIL_SLACK() blocks more than asked. If the answer comes short even so,
 *  and older blocks left the ring, the file is read again parsing every
 *  record, as before.
 ***************************************************************************/
PRIVATE json_t *tail_records(
    hgobj gobj,
    FILE *file,
    const log_filter_t *filter,
    uint32_t lines,
    json_t *jn_list
)
{
    if(lines > 0 && lines <= TAIL_DEFER_MAX) {
        tail_ring_t ring = {0};
        ring.blocks = gbmem_malloc((lines + TAIL_SLACK(lines)) * sizeof(char *));
        json_t **records = gbmem_malloc(lines * sizeof(json_t *));
        if(ring.blocks && records) {
            ring.size = lines + TAIL_SLACK(lines);
            extrae_json(gobj, file, lines, jn_list, filter, TRUE, &ring);

            uint32_t found = 0;
            for(uint32_t i=ring.count; i>0 && found<lines && !ring.failed; i--) {
                char *block = ring.blocks[(ring.first + i - 1) % ring.size];
                json_t *jn_dict = legalstring2json(block, FALSE);
                if(jn_dict && record_matches(jn_dict, filter)) {
                    records[found++] = jn_dict;
                } else {
                    JSON_DECREF(jn_dict)
                }
            }
            for(uint32_t i=0; i<ring.count; i++) {
                GBMEM_FREE(ring.blocks[(ring.first + i) % ring.size])
            }

            BOOL complete = !ring.failed && (found == lines || !ring.dropped);
            for(uint32_t i=found; i>0; i--) {
                if(complete) {
                    json_array_append_new(jn_list, records[i-1]);
                } else {
                    json_decref(records[i-1]);
                }
            }
            GBMEM_FREE(ring.blocks)
            GBMEM_FREE(records)
            if(complete) {
                return jn_list;
            }
        } else {
            // Error already logged
            GBMEM_FREE(ring.blocks)
            GBMEM_FREE(records)
        }
    }

    return extrae_json(gobj, file, lines, jn_list, filter, TRUE, 0);
}

/***************************************************************************
 *  The log file, open to read it. If it cannot be read: NULL, and the
 *  cause in `jn_comment`, for the answer of the command. Up to 7.33.0 the
 *  cause was set as keys of the LIST of records, which takes none, and
 *  `search` and `tail` answered an empty list with result 0: as if no
 *  record matched.
 ***************************************************************************/
PRIVATE FILE *open_log_file_to_read(hgobj gobj, json_t **jn_comment)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *path = rotatory_path(priv->global_rotatory);
    if(empty_string(path)) {
        // No log file: none configured (log_filename), or it could not be opened (logged then)
        *jn_comment = json_sprintf("%s: No log file", gobj_yuno_role_plus_name());
        return NULL;
    }

    rotatory_flush(priv->global_rotatory);  // the last records too: the yuno flushes each timeout_flush

    FILE *file = fopen(path, "r");
    if(!file) {
        int error = errno;
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot open log file",
            "path",         "%s", path,
            "errno",        "%d", error,
            "serrno",       "%s", strerror(error),
            NULL
        );
        *jn_comment = json_sprintf("%s: Cannot open log file '%s': %s",
            gobj_yuno_role_plus_name(),
            path,
            strerror(error)
        );
        return NULL;
    }
    return file;
}

/***************************************************************************
 *  Search the records of the filter in the log file
 *  Return the list of records, or NULL (the cause in `jn_comment`)
 ***************************************************************************/
PRIVATE json_t *search_log_message(
    hgobj gobj,
    const log_filter_t *filter,
    uint32_t maxcount,
    json_t **jn_comment
)
{
    FILE *file = open_log_file_to_read(gobj, jn_comment);
    if(!file) {
        // Error already logged
        return NULL;
    }

    json_t *jn_logmsgs = json_array();
    extrae_json(gobj, file, maxcount, jn_logmsgs, filter, FALSE, 0);

    fclose(file);
    return jn_logmsgs;
}

/***************************************************************************
 *  Tail last lines of log file
 *  Return the list of records, or NULL (the cause in `jn_comment`)
 ***************************************************************************/
PRIVATE json_t *tail_log_message(
    hgobj gobj,
    const log_filter_t *filter,
    uint32_t lines,
    json_t **jn_comment
)
{
    FILE *file = open_log_file_to_read(gobj, jn_comment);
    if(!file) {
        // Error already logged
        return NULL;
    }

    json_t *jn_logmsgs = json_array();
    tail_records(gobj, file, filter, lines, jn_logmsgs);

    fclose(file);
    return jn_logmsgs;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int send_warn_free_disk(hgobj gobj, int percent, int minimun)
{
    char bf[256];

    snprintf(bf, sizeof(bf), "Free disk (~%d%%) is TOO LOW (<%d%%)", percent, minimun);

    json_t *jn_value = json_pack("{s:s, s:s, s:s, s:s, s:s, s:i}",
        "process",      gobj_yuno_role_plus_name(),
        "gobj",         gobj_full_name(gobj),
        "function",     __FUNCTION__,
        "msgset",       MSGSET_SYSTEM,
        "msg",          bf,
        "len",          percent
    );

    int priority = LOG_ALERT;
    priority_counter[priority]++;
    do_log_stats(gobj, priority, jn_value, NULL, NULL);
    json_decref(jn_value);
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int send_warn_free_mem(hgobj gobj, int percent)
{
    char bf[256];

    snprintf(bf, sizeof(bf), "Free mem (~%d%%) is TOO LOW", percent);

    json_t *jn_value = json_pack("{s:s, s:s, s:s, s:s, s:s, s:i}",
        "process",      gobj_yuno_role_plus_name(),
        "gobj",         gobj_full_name(gobj),
        "function",     __FUNCTION__,
        "msgset",       MSGSET_SYSTEM,
        "msg",          bf,
        "len",          percent
    );

    int priority = LOG_ALERT;
    priority_counter[priority]++;
    do_log_stats(gobj, priority, jn_value, NULL, NULL);
    json_decref(jn_value);
    return 0;
}


/***************************************************************************
 *  The alert of a node with little memory, on its transitions (list-alerts
 *  of the agent). It is over 2 points above the limit, so a memory that
 *  moves around it is said once. The disk has its own in each yuno
 *  (disk_low, C_YUNO).
 ***************************************************************************/
PRIVATE void say_mem_low(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->t_mem_alert != 0 && !test_msectimer(priv->t_mem_alert)) {
        return;
    }
    priv->t_mem_alert = start_msectimer(MEM_ALERT_PERIOD);

    unsigned long total = total_ram_in_kb();
    if(total == 0) {
        return; // Error already logged
    }
    json_int_t limit = gobj_read_integer_attr(gobj, "mem_alert_percent");
    json_int_t percent = (json_int_t)((free_ram_in_kb() * 100)/total);
    BOOL low = limit > 0 && percent < (priv->mem_alert_said? limit + 2 : limit);
    if(low == priv->mem_alert_said) {
        return;
    }
    priv->mem_alert_said = low;
    gobj_send_event(gobj_yuno(), EV_YUNO_ALERT, json_pack("{s:b, s:s, s:o}",
        "alert", low,
        "why", "mem_low",
        "detail", json_sprintf("less than %d%% of the memory of the node is available, of %lu MB",
            (int)limit,
            total/1024
        )
    ), gobj);
}




            /***************************
             *      Actions
             ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_on_open(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->gobj_waited_emailsender && src == priv->gobj_waited_emailsender) {
        send_summaries(gobj);
    }

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_on_close(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_on_message(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    gbuffer_t *gbuf = (gbuffer_t *)(uintptr_t)kw_get_int(gobj, kw, "gbuffer", 0, 0);

    //     gobj_trace_dump_gbuf(gobj, "monitor-input", gbuf);

    /*---------------------------------------*
     *  Get priority, sequence and crc
     *---------------------------------------*/
    char ssequence[20]={0}, scrc[20]={0};

    unsigned char *bf = gbuffer_cur_rd_pointer(gbuf);
    int len = (int)gbuffer_leftbytes(gbuf);
    if(len < 17) {
        note_refused_record(gobj, REFUSED_TOO_SHORT, len>0? bf[0]:-1, gbuffer_getlabel(gbuf), len);
        KW_DECREF(kw);
        return -1;
    }

    uint32_t crc = 0;
    for(int i=0; i<len-8; i++) {
        unsigned char xx = bf[i];
        uint32_t x = (uint32_t)xx;
        crc  += x;
    }
    snprintf(
        scrc,
        sizeof(scrc),
        "%08"PRIX32,
        crc
    );
    char *pcrc = (char *)bf + len - 8;
    if(strcmp(pcrc, scrc)!=0) {
        if(gobj_trace_level(gobj) & TRACE_DEBUG) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_JSON,
                "msg",          "%s", "BAD crc",
                "my-crc",       "%s", scrc,
                "his-crc",      "%s", pcrc,
                "bf",           "%s", bf,
                "len",          "%d", len,
                NULL
            );
            gobj_trace_dump_full_gbuf(gobj, gbuf, "crc bad");
        }
        //KW_DECREF(kw);
        //return -1;
    }

    gbuffer_set_wr(gbuf, len-8);

    char *spriority = gbuffer_get(gbuf, 1);
    char *p = gbuffer_get(gbuf, 8);
    if(p) {
        memmove(ssequence, p, 8);
        if(strspn(ssequence, "0123456789ABCDEF") == 8) {    // else not a record of a yuno
            follow_sequence(gobj, gbuffer_getlabel(gbuf), (uint32_t)strtoul(ssequence, NULL, 16));
        }
    }

    /*---------------------------------------*
     *  Save msg in log
     *---------------------------------------*/
    int priority = (unsigned char)*spriority - '0';
    if(priority < 0 || priority > LOG_MONITOR) {
        /*
         *  No stat counts it and must_ignore() keeps it from every log
         *  handler: nothing below is for it.
         */
        note_refused_record(gobj, REFUSED_BAD_PRIORITY, (unsigned char)*spriority, gbuffer_getlabel(gbuf), len);
        KW_DECREF(kw);
        return 0;
    }
    write2logs(
        gobj,
        priority,
        gbuf // not owned
    );
    priority_counter[priority]++;   // after: the record that begins a new file counts in that one

    /*---------------------------------------*
     *  Convert gbuf msg in json summary
     *---------------------------------------*/
    bf = gbuffer_cur_rd_pointer(gbuf);
    if(*bf == '{' && summary_of_priority(gobj, priority)) {
        /*
         *  Not gbuf2json_from_peer(): it says each failure, and here there
         *  is no channel to close on the peer that sends them. Parsed as it
         *  does. Its "gbuffer" keys need no drop: this json is read by key
         *  and released as a json, it is never a kw.
         */
        json_t *jn_value = json_loads((const char *)bf, JSON_DECODE_ANY|JSON_ALLOW_NUL, NULL);
        if(!jn_value) {
            note_refused_record(gobj, REFUSED_NOT_JSON, (unsigned char)*spriority, gbuffer_getlabel(gbuf), len);
        } else {
            BOOL bad_field = FALSE;
            do_log_stats(gobj, priority, jn_value, (const char *)bf, &bad_field);
            json_decref(jn_value);
            if(bad_field) {
                note_refused_record(gobj, REFUSED_BAD_FIELD, (unsigned char)*spriority, gbuffer_getlabel(gbuf), len);
            }
        }
    }

    KW_DECREF(kw);  // gbuf is owned here
    return 0;

}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    BOOL send_report = FALSE;

    const char *work_dir = yuneta_root_dir();
    if(test_sectimer(priv->warn_free_disk)) {
        if(!empty_string(work_dir)) {
            int min_free_disk = (int)gobj_read_integer_attr(gobj, "min_free_disk");
            struct statvfs st;
            if(statvfs(work_dir, &st) == 0) {
                int free_percent = (int)((st.f_bavail * 100)/st.f_blocks);

                if(free_percent <= min_free_disk) {
                    if(priv->last_disk_free_percent != free_percent || 1) { // TODO review
                        send_warn_free_disk(gobj, free_percent, min_free_disk);
                        priv->last_disk_free_percent = free_percent;
                        send_report = TRUE;
                    }
                }
            }
        }
        priv->warn_free_disk = start_sectimer(60*60*24);
    }

    if(test_sectimer(priv->warn_free_mem)) {
        int min_free_mem = (int)gobj_read_integer_attr(gobj, "min_free_mem");
        unsigned long total_memory = total_ram_in_kb();
        unsigned long free_memory = free_ram_in_kb();
        int mem_free_percent = (int)((free_memory * 100)/total_memory);
        if(mem_free_percent <= min_free_mem) {
            send_warn_free_mem(gobj, mem_free_percent);
            priv->last_mem_free_percent = mem_free_percent;
            send_report = TRUE;
        }
        priv->warn_free_mem = start_sectimer(60*60*24);
    }

    if(send_report) {
        send_report_email(gobj, FALSE);
    }

    say_mem_low(gobj);
    flush_own_records(gobj);
    tell_errors(gobj);

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  Summaries to send, posted by post_summary()
 ***************************************************************************/
PRIVATE int ac_send_summaries(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->summaries_posted = FALSE;
    send_summaries(gobj);

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  Child stopped
 ***************************************************************************/
PRIVATE int ac_stopped(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *                          FSM
 ***************************************************************************/
/*---------------------------------------------*
 *          Global methods table
 *---------------------------------------------*/
PRIVATE const GMETHODS gmt = {
    .mt_create      = mt_create,
    .mt_destroy     = mt_destroy,
    .mt_start       = mt_start,
    .mt_stop        = mt_stop,
    .mt_play        = mt_play,
    .mt_pause       = mt_pause,
    .mt_writing     = mt_writing,
    .mt_stats       = mt_stats
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_LOGCENTER);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/
GOBJ_DEFINE_EVENT(EV_SEND_SUMMARIES);

/***************************************************************************
 *          Create the GClass
 ***************************************************************************/
PRIVATE int create_gclass(gclass_name_t gclass_name)
{
    static hgclass __gclass__ = 0;
    if(__gclass__) {
        gobj_log_error(0, 0,
            "function", "%s", __FUNCTION__,
            "msgset",   "%s", MSGSET_INTERNAL,
            "msg",      "%s", "GClass ALREADY created",
            "gclass",   "%s", gclass_name,
            NULL
        );
        return -1;
    }

    /*------------------------*
     *      States
     *------------------------*/
    ev_action_t st_idle[] = {
        {EV_ON_MESSAGE,         ac_on_message,  0},
        {EV_ON_OPEN,            ac_on_open,     0},
        {EV_ON_CLOSE,           ac_on_close,    0},
        {EV_SEND_SUMMARIES,     ac_send_summaries, 0},
        {EV_TIMEOUT_PERIODIC,   ac_timeout,     0},
        {EV_STOPPED,            ac_stopped,     0},
        {0,0,0}
    };

    states_t states[] = {
        {ST_IDLE, st_idle},
        {0, 0}
    };

    /*------------------------*
     *      Events
     *------------------------*/
    event_type_t event_types[] = {
        {EV_ON_MESSAGE,         0},
        {EV_ON_OPEN,            0},
        {EV_ON_CLOSE,           0},
        {EV_SEND_SUMMARIES,     0},
        {EV_TIMEOUT_PERIODIC,   0},
        {EV_STOPPED,            0},
        {EV_LOG_ERRORS,         EVF_PUBLIC_EVENT|EVF_OUTPUT_EVENT|EVF_NO_WARN_SUBS},
        {NULL, 0}
    };

    /*----------------------------------------*
     *          Register GClass
     *----------------------------------------*/
    __gclass__ = gclass_create(
        gclass_name,
        event_types,
        states,
        &gmt,
        0,  // lmt
        attrs_table,
        sizeof(PRIVATE_DATA),
        0,  // acl
        command_table,
        s_user_trace_level,
        0   // gcflag
    );
    if(!__gclass__) {
        return -1;
    }

    return 0;
}

/***************************************************************************
 *              Public access
 ***************************************************************************/
PUBLIC int register_c_logcenter(void)
{
    if(gobj_log_register_handler(OWN_RECORDS_HANDLER, 0, write_own_record, 0) < 0) {
        gobj_log_error(0, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "No room for the log handler of logcenter: its own errors will not be in the summary",
            NULL
        );
    }
    return create_gclass(C_LOGCENTER);
}
