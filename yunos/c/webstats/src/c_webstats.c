/***********************************************************************
 *          c_webstats.c
 *          Webstats GClass.
 *
 *          Daily report of the node's web server logs
 *
 *          The run is: read the files of the day, count what they hold,
 *          write the record, send the mail. One file at a time, each one
 *          read by a C_LOG_READER child.
 *
 *          The day of a line comes from the timestamp the line carries,
 *          never from the file it sits in. So the yuno keeps no read
 *          offset, does not care when logrotate runs, and can rebuild any
 *          day that is still on disk. See README.md, section 4.
 *
 *          The busiest clients are named, not only counted: before the
 *          record is written, their addresses are looked up in the
 *          registries (RDAP) for the country, the organisation and the
 *          network. One address at a time, each lookup by a volatile
 *          C_PROT_HTTP_CL child, and an address looked up in the last
 *          `whois_cache_days` is taken from the stored records instead of
 *          being asked again. See README.md, section 7.3.
 *
 *          Copyright (c) 2026-2027, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <stdio.h>
#include <stdlib.h>
#include <limits.h>
#include <string.h>
#include <strings.h>    /* strcasestr() */
#include <ctype.h>      /* isxdigit() */
#include <time.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <arpa/inet.h>  /* inet_pton() */
#include <net/if.h>
#include <ifaddrs.h>    /* getifaddrs() */
#include <glob.h>
#ifdef __GLIBC__
#include <malloc.h>     /* malloc_trim() */
#endif

#include "c_log_reader.h"
#include "ip_literals.h"
#include "local_day.h"
#include "c_webstats.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define DATE_SIZE           11      // "YYYY-MM-DD" and the zero

#define DEFAULT_ACCESS_LOG      "/yuneta/bin/nginx/logs/access.log"
#define DEFAULT_ERROR_LOG       "/yuneta/bin/nginx/logs/error.log"
#define DEFAULT_FAIL2BAN_LOG    "/var/log/fail2ban.log"

#define MAX_SERVER_ERRORS   500     // 5xx lines kept whole
#define MAX_SAMPLE_LEN      512     // of an error line kept as the sample
#define MAX_KEY_LEN         512     // of a key taken from a line: a path, a referer, an agent
#define CUT_MARK            "\xE2\x80\xA6"  // U+2026, the ellipsis: the end of a key that was cut
#define MAX_QUOTES          16      // more than the widest generation needs
#define MAX_ATTENTION_LOGS  20      // things that need attention told to the log, one record each; the rest in one
#define MAX_ATTENTION_TEXT  1024    // of the text of one of those records
#define MAX_MAILS_WAITING   10      // reports that wait for the email service: one a day, the oldest is lost
#define WHOIS_MAX_REDIRECTS 3       // RIPE sends one hop to the right registry

/*
 *  The bytes the reader reads per turn, and the longest line it takes.
 *  With the default buffers of nginx an access line reaches some 120 KB
 *  (a byte above 126 of the request, the referer or the user agent is
 *  written as 4), and a line skipped as too long is out of the probes,
 *  the clients and the 404. Up to 7.32.13 the longest line was the 64 KB
 *  of C_LOG_READER: one request with padded headers left its scanner out
 *  of the report, and only `too_long` counted it.
 */
#define READ_CHUNK_SIZE     (256*1024)

/*
 *  The bucket edges of the latency histogram, in seconds. A histogram and
 *  not a list of samples: the memory is the same whatever the traffic, and
 *  the buckets of two days add up, so a weekly view costs nothing.
 */
PRIVATE const double latency_edges[] = {
    0.005, 0.01, 0.025, 0.05, 0.1, 0.25, 0.5, 1.0, 2.5, 5.0, 10.0
};
#define LATENCY_BUCKETS (sizeof(latency_edges)/sizeof(latency_edges[0]) + 1)

/*
 *  What counts as a probe when the configuration says nothing. The same set
 *  as the packaged fail2ban filter: no node serves PHP, and none of these
 *  paths exists anywhere.
 *
 *  Deliberately NOT keyed on the status code. A SPA vhost answers 200 to any
 *  path (try_files ... /index.html), which is what made the first version of
 *  that filter blind on both console vhosts.
 */
PRIVATE const char *default_probe_patterns[] = {
    ".php", ".env", "/.git", "/.aws", "/.ssh", "/.svn", "/.hg", "/wp-",
    "/cgi-bin", 0
};

/*
 *  What a browser fetches to draw a page. Asking for one of these, and
 *  getting it, is the honest mark of somebody who rendered the site: a
 *  scanner wearing a browser user agent asks for one URL and leaves.
 */
PRIVATE const char *default_asset_extensions[] = {
    ".js", ".css", 0
};

/*
 *  A crawler that says so. Googlebot renders JavaScript, so without this
 *  the search engines would be counted as visitors.
 *
 *  And a headless browser: a program drives it (a test run, a scraper),
 *  never a person. On 2026-12-02 the QA run of a deploy round was one of
 *  the three visitors of a node, and the only one that drew a whole page.
 *  Only Chromium says so (HeadlessChrome): a headless Firefox sends the
 *  user agent of a Firefox. So the QA drivers of the SDK and of its
 *  applications add the mark "Playwright" to the user agent of the
 *  browser they drive. Up to 7.32.13 their runs with Firefox were
 *  visitors.
 */
PRIVATE const char *default_bot_agents[] = {
    "bot", "Bot", "spider", "Spider", "crawl", "Crawl",
    "Bytespider", "PetalBot", "GPTBot", "ClaudeBot", "facebookexternal",
    "HeadlessChrome", "Playwright", 0
};

/*
 *  The levels of the error log that are no error. Every `nginx -s reload`
 *  writes a [notice] ("signal process started"), whatever the level of the
 *  error_log, and a reload is not a fault. Up to 7.32.13 each one was an
 *  error of the report: on one node, the only errors of a month.
 */
PRIVATE const char *quiet_error_levels[] = {
    "[debug]", "[info]", "[notice]", 0
};

/*
 *  A [warn] that is no error. yuneta-webserver runs nginx as the user of the
 *  agents, and nginx then says, at each start and reload, that it ignores
 *  the `user` of nginx.conf. The directive stays there for a nginx that runs
 *  as root.
 */
PRIVATE const char *expected_warning =
    "the \"user\" directive makes sense only if the master process runs with super-user privileges";

/***************************************************************************
 *              Structures
 ***************************************************************************/
/*
 *  One access line, split. The pointers are into the line itself, so the
 *  struct lives only as long as the line does.
 */
typedef struct {
    const char *client;     size_t client_len;
    const char *path;       size_t path_len;        // the request without its query
    const char *referer;    size_t referer_len;
    const char *agent;      size_t agent_len;
    const char *host;       size_t host_len;        // empty before the $host generation
    json_int_t status;
    json_int_t bytes;
    double request_time;
    BOOL has_request_time;                          // false before the times generation
    int hour;
} ACCESS_LINE;

/*
 *  A row of top_of(), while the top rows are chosen.
 */
typedef struct {
    const char *key;        // the key in the map, which is not changed meanwhile
    json_int_t count;
} TOP_ROW;

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE int start_run(hgobj gobj, const char *date, BOOL send, BOOL partial, BOOL tell);
PRIVATE int start_next_file(hgobj gobj);
PRIVATE int finish_run(hgobj gobj);
PRIVATE int arm_schedule(hgobj gobj);
PRIVATE json_t *build_file_list(hgobj gobj);
PRIVATE json_t *check_log_rotation(hgobj gobj);
PRIVATE const char *access_line_stamp(const char *line);
PRIVATE BOOL access_line_is_of_day(const char *line, const char *date);
PRIVATE BOOL error_line_is_of_day(const char *line, const char *date);
PRIVATE BOOL error_line_is_warn_or_above(const char *line);
PRIVATE int accumulate_fail2ban_line(hgobj gobj, const char *line);
PRIVATE BOOL accumulate_failed_ban(hgobj gobj, const char *line);
PRIVATE void apply_fail2ban(hgobj gobj);
PRIVATE int accumulate_access_line(hgobj gobj, const char *line);
PRIVATE int accumulate_error_line(hgobj gobj, const char *line);
PRIVATE int send_report(hgobj gobj);
PRIVATE void send_mails(hgobj gobj, hgobj gobj_emailsender);
PRIVATE void forget_mails(hgobj gobj);
PRIVATE gbuffer_t *build_html_report(hgobj gobj, json_t *report);
PRIVATE json_t *attention_of(hgobj gobj, json_t *report);
PRIVATE void add_attention(hgobj gobj, json_t *jn_attention, const char *what, const char *name, const char *format, ...) JANSSON_ATTRS((format(printf, 5, 6)));
PRIVATE void add_new_errors(hgobj gobj, json_t *jn_attention, json_t *report);
PRIVATE void tell_attention(hgobj gobj, json_t *report);
PRIVATE const char *html2text(const char *html, char *bf, size_t bfsize);
PRIVATE gbuffer_t *break_tag_lines(gbuffer_t *src);
PRIVATE const char *latency_str(double v, char *bf, size_t bfsize);
PRIVATE const char *human_bytes(json_int_t n, char *bf, size_t bfsize);
PRIVATE int parse_access_line(const char *line, ACCESS_LINE *al);
PRIVATE size_t utf8_char_len(unsigned char c);
PRIVATE BOOL copy_slice(char *bf, size_t bfsize, const char *s, size_t len);
PRIVATE int set_new_key(hgobj gobj, json_t *jn_map, const char *key, json_t *value, const char *map_name);
PRIVATE void add_to_int(hgobj gobj, json_t *jn_dict, const char *key, json_int_t n);
PRIVATE void add_to_item(json_t *jn_list, size_t idx, json_int_t n);
PRIVATE int count_key(hgobj gobj, json_t *jn_map, const char *key, json_int_t cap, const char *map_name);
PRIVATE void count_visitor(hgobj gobj, json_t *jn_vhost, const char *client);
PRIVATE int count_keyn(hgobj gobj, json_t *jn_map, const char *key, size_t len, const char *map_name);
PRIVATE json_t *top_of(json_t *jn_map, int top_n, const char *count_field);
PRIVATE json_t *sorted_strings(json_t *jn_list);
PRIVATE void note_truncated(hgobj gobj, const char *map_name);
PRIVATE void note_cut(hgobj gobj, const char *map_name);
PRIVATE json_t *new_latency(void);
PRIVATE void add_latency(json_t *jn_latency, double seconds);
PRIVATE json_t *latency_percentiles(json_t *jn_latency);
PRIVATE int error_signature(const char *line, char *bf, size_t bfsize);
PRIVATE void close_report(hgobj gobj);
PRIVATE int open_store(hgobj gobj);
PRIVATE int close_store(hgobj gobj);
PRIVATE int store_report(hgobj gobj);
PRIVATE json_t *load_report(hgobj gobj, const char *date);
PRIVATE json_int_t report_activity(hgobj gobj, json_t *report);
PRIVATE int prune_store(hgobj gobj);
PRIVATE void compare_with_history(hgobj gobj);
PRIVATE void count_new_visitors(hgobj gobj);
PRIVATE const char *visitor_key(hgobj gobj, const char *client, char *bf, size_t bfsize);
PRIVATE json_t *headline_of(hgobj gobj, json_t *record);
PRIVATE int complete_run(hgobj gobj);
PRIVATE void drop_run_state(hgobj gobj);
PRIVATE int start_lookups(hgobj gobj);
PRIVATE int open_whois_client(hgobj gobj);
PRIVATE void whois_done(hgobj gobj, json_t *jn_whois);
PRIVATE void whois_failed(hgobj gobj, const char *reason);
PRIVATE void apply_whois(hgobj gobj);
PRIVATE const char *str_or_empty(json_t *jn);
PRIVATE json_t *get_node_addresses(hgobj gobj);
PRIVATE BOOL is_internal_address(hgobj gobj, const char *client);
PRIVATE BOOL is_yuno_agent(const char *agent, size_t len);
PRIVATE BOOL is_local_address(const char *ip);
PRIVATE BOOL is_public_address(const char *ip);

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
PRIVATE json_t *cmd_help(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_authzs(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_analyze_now(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_send_yesterday(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *run_yesterday(hgobj gobj, BOOL send, json_t *kw);
PRIVATE json_t *cmd_send_today(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_report_day(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_get_report(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_list_reports(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_list_sources(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_preview_report(hgobj gobj, const char *cmd, json_t *kw, hgobj src);

PRIVATE sdata_desc_t pm_help[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "cmd",          0,              0,          "command about you want help."),
SDATAPM (DTP_INTEGER,   "level",        0,              0,          "command search level in childs"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_authzs[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "authz",        0,              0,          "permission to search"),
SDATAPM (DTP_STRING,    "service",      0,              0,          "Service where to search the permission. If empty print all service's permissions"),
SDATA_END()
};
/*
 *  The day parameter is NOT called "date".
 *
 *  `command-yuno` hands its WHOLE kw to gobj_list_nodes() as the filter that
 *  picks the yuno, so any parameter named like a field of the yuno record
 *  becomes a filter on that field. The yuno record has a "date" (when it was
 *  created), so `command-yuno id=91 command=report-day date=2026-08-05`
 *  matches no yuno and answers "Yuno not found" -- naming the yuno, never
 *  the parameter. It is the same trap as the documented `id=`, and it is not
 *  limited to `id`.
 *
 *  The handler still reads a plain "date" as a fallback, for a caller that
 *  reaches the gclass directly.
 */
PRIVATE sdata_desc_t pm_report_day[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "report_date",  0,              0,          "Day to report, YYYY-MM-DD"),
SDATAPM (DTP_BOOLEAN,   "send",         0,              0,          "Send the report by email too"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_get_report[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "report_date",  0,              0,          "Day to get, YYYY-MM-DD"),
SDATA_END()
};

PRIVATE const char *a_help[] = {"h", "?", 0};

PRIVATE sdata_desc_t command_table[] = {
/*-CMD---type-----------name----------------alias---------------items-----------json_fn---------description---------- */
SDATACM (DTP_SCHEMA,    "help",             a_help,             pm_help,        cmd_help,       "Command's help"),
SDATACM2 (DTP_SCHEMA,   "authzs",           0,                  0,              pm_authzs,      cmd_authzs,     "Authorization's help"),
SDATACM (DTP_SCHEMA,    "analyze-now",      0,                  0,              cmd_analyze_now, "Build the report of yesterday, now (mailed only if send_email is on)"),
SDATACM (DTP_SCHEMA,    "send-yesterday",   0,                  0,              cmd_send_yesterday, "Build the report of yesterday and mail it, whatever send_email says"),
SDATACM (DTP_SCHEMA,    "send-today",       0,                  0,              cmd_send_today, "Build the report of today, from midnight until now, and mail it, whatever send_email says. It is not stored"),
SDATACM (DTP_SCHEMA,    "report-day",       0,                  pm_report_day,  cmd_report_day, "Rebuild the report of a day still on disk"),
SDATACM (DTP_SCHEMA,    "get-report",       0,                  pm_get_report,  cmd_get_report, "Get a stored report"),
SDATACM (DTP_SCHEMA,    "list-reports",     0,                  0,              cmd_list_reports, "List the days already reported"),
SDATACM (DTP_SCHEMA,    "list-sources",     0,                  0,              cmd_list_sources, "List the log files, and say if they can be read"),
SDATACM (DTP_SCHEMA,    "preview-report",   0,                  pm_get_report,  cmd_preview_report, "The mail body of a stored day, as HTML"),
SDATA_END()
};

/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type--------name----------------flag----------------default-----description---------- */
SDATA (DTP_POINTER, "subscriber",       0,                  0,          "Subscriber of output-events"),
SDATA (DTP_LIST,    "access_log_paths", SDF_RD,             "[]",       "Access logs. The yuno also reads each '<path>.1'. Empty: the nginx tree"),
SDATA (DTP_LIST,    "error_log_paths",  SDF_RD,             "[]",       "Error logs. The yuno also reads each '<path>.1'. Empty: the nginx tree"),
SDATA (DTP_INTEGER, "report_hour",      SDF_WR|SDF_PERSIST, "6",        "Local hour of the daily run"),
SDATA (DTP_INTEGER, "report_minute",    SDF_WR|SDF_PERSIST, "0",        "Local minute of the daily run"),
SDATA (DTP_INTEGER, "next_run",         SDF_RD|SDF_STATS,   "0",        "When the next scheduled run is armed for (epoch seconds)"),
SDATA (DTP_BOOLEAN, "send_email",       SDF_WR|SDF_PERSIST, "true",     "Send the daily report by email"),
SDATA (DTP_STRING,  "email_to",         SDF_WR|SDF_PERSIST, "",         "Destination of the report"),
SDATA (DTP_STRING,  "email_from",       SDF_RD,             "",         "Sender of the report, '(^^__hostname__^^)@domain' names the node. Empty: the default of the email service"),
SDATA (DTP_STRING,  "email_service",    SDF_RD,             "emailsender", "Service that sends the report"),
SDATA (DTP_INTEGER, "top_n",            SDF_WR|SDF_PERSIST, "20",       "Rows per top table"),
SDATA (DTP_INTEGER, "max_distinct_keys",SDF_RD,             "50000",    "Cap of keys per counter map"),
SDATA (DTP_INTEGER, "max_vhosts",       SDF_RD,             "10000",    "Cap of vhost names of a run. The requests of a new name past it are added up in other_vhosts"),
SDATA (DTP_INTEGER, "max_visitors",     SDF_RD,             "5000",     "Cap of the visitors of a run, and of the pairs of a vhost and a visitor. A fetch of a visitor past it adds to visitors.past_cap"),
SDATA (DTP_INTEGER, "rotation_stall_minutes",SDF_WR|SDF_PERSIST,"120",  "A '<path>.1' newer than its '<path>' by more than this says the server never reopened. 0 disables the check"),
SDATA (DTP_LIST,    "probe_patterns",   SDF_RD,             "[]",       "What counts as a probe. Empty: the same set as the fail2ban filter"),
SDATA (DTP_LIST,    "internal_networks",SDF_RD,             "[]",       "Address prefixes of our own, the ones the yuno cannot know (an office): not counted as clients, nor as visitors. The node's own addresses and our yunos need no entry"),
SDATA (DTP_BOOLEAN, "private_is_internal",SDF_RD,           "true",     "A private address (10/8, 172.16/12, 192.168/16, 100.64/10, fc00::/7) is ours. Set it false where the people that use the site are on a private network"),
SDATA (DTP_LIST,    "asset_extensions", SDF_RD,             "[]",       "What a browser fetches to render. Empty: js, css"),
SDATA (DTP_LIST,    "bot_agents",       SDF_RD,             "[]",       "User agent marks of a crawler, a headless browser or a test driver. Empty: the usual set"),
SDATA (DTP_INTEGER, "new_visitor_days", SDF_WR|SDF_PERSIST, "30",       "Days of history that decide whether a visitor is new"),
SDATA (DTP_STRING,  "visitor_salt",     SDF_RD|SDF_SECRET,  "",         "Salt of the visitor fingerprint. Empty: none, see README"),
SDATA (DTP_INTEGER, "keep_days",        SDF_RD,             "400",      "Days of aggregates kept"),
SDATA (DTP_STRING,  "fail2ban_log_path",SDF_RD,             DEFAULT_FAIL2BAN_LOG, "fail2ban's log, to say which clients were banned. The yuno also reads its last rotation. Empty: not read"),
SDATA (DTP_BOOLEAN, "whois_enabled",    SDF_WR|SDF_PERSIST, "true",     "Look up the country and organisation of the top clients"),
SDATA (DTP_STRING,  "rdap_url",         SDF_RD,             "https://rdap.db.ripe.net/ip/", "RDAP service the address is appended to. It redirects to the registry of the address"),
SDATA (DTP_INTEGER, "whois_rows",       SDF_RD,             "10",       "Rows of each top table of clients that are looked up"),
SDATA (DTP_INTEGER, "whois_cache_days", SDF_WR|SDF_PERSIST, "30",       "An answer younger than this is taken from the stored days, not asked again"),
SDATA (DTP_INTEGER, "whois_timeout",    SDF_RD,             "15000",    "Milliseconds a lookup may take, redirects included in each hop"),
SDATA (DTP_STRING,  "tranger_path",     SDF_RD,             "/yuneta/store/webstats", "Where the daily records live"),
SDATA (DTP_STRING,  "tranger_database", SDF_RD,             "webstats", "TimeRanger2 database"),
SDATA (DTP_STRING,  "topic_daily",      SDF_RD,             "daily_stats", "Topic of the daily records"),
SDATA (DTP_STRING,  "keys_file",        SDF_RD,             "",         "Encryption at rest of the daily records: the keys_file of their C_TRANGER, the path of the file with the keys, never the keys. A store that is encrypted and has no keys exits the yuno with code 0. Empty: a plain store"),
SDATA (DTP_POINTER, "user_data",        0,                  0,          "user data"),
SDATA (DTP_POINTER, "user_data2",       0,                  0,          "more user data"),
SDATA_END()
};

/*---------------------------------------------*
 *      GClass trace levels
 *---------------------------------------------*/
enum {
    TRACE_PARSE  = 0x0001,
    TRACE_REPORT = 0x0002,
    TRACE_WHOIS  = 0x0004,
};
PRIVATE const trace_level_t s_user_trace_level[16] = {
{"parse",           "Trace the lines the parser rejected"},
{"report",          "Trace the built report"},
{"whois",           "Trace the RDAP lookups of the top clients"},
{0, 0},
};

/*---------------------------------------------*
 *      GClass authz levels
 *---------------------------------------------*/
PRIVATE sdata_desc_t authz_table[] = {
/*-AUTHZ-- type---------name----------------flag----alias---items---description--*/
SDATA_END()
};

/*---------------------------------------------*
 *              Private data
 *---------------------------------------------*/
typedef struct _PRIVATE_DATA {
    hgobj timer;                    // the daily schedule, seconds are accurate enough
    time_t schedule_slot;           // the report_hour:report_minute the timer is armed for
    char served_day[DATE_SIZE];     // the day the last scheduled run reported: never armed again
    hgobj reader;                   // the file being read, or 0

    json_t *jn_files;               // files left in this run
    json_t *jn_report;              // the record being built

    /*
     *  Counter maps of the run: key -> count. They are kept apart from the
     *  record because the record holds only the top of each one, and the
     *  full map of a day under attack does not belong in a mail.
     */
    json_t *jn_clients;
    json_t *jn_paths;
    json_t *jn_not_found;
    json_t *jn_referrers;
    json_t *jn_agents;
    json_t *jn_probe_clients;
    json_t *jn_probe_patterns;
    json_t *jn_signatures;          // signature -> {count, first, last, sample}
    json_t *jn_vhosts;              // host -> {requests, bytes, status, latency}
    json_t *jn_probe_list;          // the patterns in use
    json_t *jn_asset_list;          // extensions that mean "a page was drawn"
    json_t *jn_bot_list;            // user agent marks of a declared crawler
    json_t *jn_visitors;            // client -> assets it fetched
    json_t *jn_node_addresses;      // the addresses of this node, as keys
    json_t *jn_own_yunos;           // address -> requests of a yuno of ours

    hgobj gobj_tranger;             // the C_TRANGER service
    json_t *tranger;                // its handle, NOT ours
    const char *topic_daily;

    char target_date[DATE_SIZE];    // the day of this run
    BOOL send_when_done;
    BOOL tell_when_done;            // log what needs attention: the run is the daily one

    json_t *jn_mails;               // [{date, email}]: the reports the email service has not taken
    hgobj gobj_waited_emailsender;  // subscribed to it while mails wait: its EV_ON_OPEN sends them

    /*
     *  The lookups of the top clients. One at a time: the address being
     *  looked up is always the first of jn_whois_pending.
     */
    hgobj whois_timer;              // a lookup that never answers, and a client that never stops
    hgobj gobj_http;                // C_PROT_HTTP_CL of the lookup going, or 0
    hgobj gobj_http_tcp;            // its C_TCP, whose EV_STOPPED says it can be destroyed
    json_t *jn_whois;               // address -> answer, cached ones included
    json_t *jn_whois_pending;       // addresses still to look up
    char whois_url[PATH_MAX];       // where the current address is asked, after the redirects
    char whois_resource[PATH_MAX];  // the path of whois_url
    int whois_hops;
    BOOL whois_answered;            // the current request has its answer, or its failure
    BOOL whois_stopping;            // the client was told to stop
    BOOL whois_stopped;             // ... and it did
    json_int_t whois_cached;
    json_int_t whois_looked_up;
    json_int_t whois_failed;

    /*
     *  What fail2ban did on the day, read from its own log.
     */
    json_t *jn_bans;                // client -> {bans, at, jails, ban_number, ban_time}
    json_t *jn_jail_bans;           // jail -> bans of the day
    json_t *jn_failed_bans;         // client -> times that an action of a ban of it failed
    json_t *jn_jail_failed;         // jail -> {action -> times that it failed}
    json_t *jn_fail2ban_error;      // why the live fail2ban log was not read, or NULL
    BOOL fail2ban_read;

    uint64_t cur_kept;              // lines of the target day that the report uses ([warn]+ of an error log)
    uint64_t cur_unparsed;          // lines of the file the parser did not understand
    json_int_t run_too_long;        // lines of the run's files skipped as too long (C_LOG_READER)
    json_int_t run_not_utf8;        // lines of the run's files repaired, not UTF-8 (C_LOG_READER)
    json_int_t run_not_grouped;     // error lines of the run left out of every signature

    int32_t report_hour;
    int32_t report_minute;
    int32_t top_n;
    int32_t max_distinct_keys;
    int32_t max_vhosts;
    int32_t max_visitors;
    json_int_t run_vhost_visitors;  // pairs of a vhost and a visitor of the run, in all the vhosts
    BOOL send_email;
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
    priv->whois_timer = gobj_create_pure_child("whois", C_TIMER, 0, gobj);

    /*
     *  SERVICE subscription model
     */
    hgobj subscriber = (hgobj)gobj_read_pointer_attr(gobj, "subscriber");
    if(subscriber) {
        gobj_subscribe_event(gobj, NULL, NULL, subscriber);
    } else if(gobj_is_pure_child(gobj)) {
        subscriber = gobj_parent(gobj);
        gobj_subscribe_event(gobj, NULL, NULL, subscriber);
    }

    /*
     *  Do copy of heavy used parameters, for quick access.
     *  HACK The writable attributes must be repeated in mt_writing method.
     */
    SET_PRIV(report_hour,           gobj_read_integer_attr)
    SET_PRIV(report_minute,         gobj_read_integer_attr)
    SET_PRIV(top_n,                 gobj_read_integer_attr)
    SET_PRIV(max_distinct_keys,     gobj_read_integer_attr)
    SET_PRIV(max_vhosts,            gobj_read_integer_attr)
    SET_PRIV(max_visitors,          gobj_read_integer_attr)
    SET_PRIV(topic_daily,           gobj_read_str_attr)
    SET_PRIV(send_email,            gobj_read_bool_attr)
}

/***************************************************************************
 *      Framework Method writing
 ***************************************************************************/
PRIVATE void mt_writing(hgobj gobj, const char *path)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    IF_EQ_SET_PRIV(report_hour,         gobj_read_integer_attr)
        arm_schedule(gobj);
    ELIF_EQ_SET_PRIV(report_minute,     gobj_read_integer_attr)
        arm_schedule(gobj);
    ELIF_EQ_SET_PRIV(top_n,             gobj_read_integer_attr)
    ELIF_EQ_SET_PRIV(send_email,        gobj_read_bool_attr)
    END_EQ_SET_PRIV()
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    drop_run_state(gobj);
    JSON_DECREF(priv->jn_whois)
    JSON_DECREF(priv->jn_whois_pending)
    JSON_DECREF(priv->jn_mails)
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
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    clear_timeout(priv->timer);
    clear_timeout(priv->whois_timer);
    if(priv->gobj_http) {
        gobj_stop_tree(priv->gobj_http);
    }

    return 0;
}

/***************************************************************************
 *      Framework Method play
 *
 *  The work starts here and not in mt_start: mt_create builds the children,
 *  mt_play opens what runs.
 ***************************************************************************/
PRIVATE int mt_play(hgobj gobj)
{
    if(open_store(gobj) < 0) {
        /*
         *  Error already logged. The run still goes: a node that cannot
         *  write the history must still send today's mail, and saying so is
         *  more use than staying quiet until somebody fixes the disk.
         */
    }

    prune_store(gobj);      // Error already logged

    arm_schedule(gobj);

    return 0;
}

/***************************************************************************
 *      Framework Method pause
 ***************************************************************************/
PRIVATE int mt_pause(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    clear_timeout(priv->timer);

    if(json_array_size(priv->jn_mails) > 0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SERVICE,
            "msg",          "%s", "Pausing with reports not sent: they are lost",
            "reports",      "%d", (int)json_array_size(priv->jn_mails),
            "oldest",       "%s", kw_get_str(gobj, json_array_get(priv->jn_mails, 0), "date", "", KW_REQUIRED),
            NULL
        );
    }
    forget_mails(gobj);

    close_store(gobj);

    return 0;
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
PRIVATE json_t *cmd_authzs(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    KW_INCREF(kw)
    json_t *jn_resp = gobj_build_authzs_doc(gobj, cmd, kw);
    return msg_iev_build_response(
        gobj,
        0,
        0,
        0,
        jn_resp,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_analyze_now(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    return run_yesterday(gobj, priv->send_email, kw);
}

/***************************************************************************
 *  The report of yesterday, mailed: what the daily run sends at its hour,
 *  asked for again with nothing to type (`report-day` wants the date and
 *  send=1).
 ***************************************************************************/
PRIVATE json_t *cmd_send_yesterday(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    return run_yesterday(gobj, TRUE, kw);
}

/***************************************************************************
 *  The report of today, from midnight until now: mailed, never stored. The
 *  day is not over, and the store holds whole days.
 ***************************************************************************/
PRIVATE json_t *cmd_send_today(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    char date[DATE_SIZE];
    if(day_before_of(gobj, time(NULL), 0, date, sizeof(date)) < 0) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: cannot compute today's date",
                gobj_yuno_role_plus_name()
            ),
            0,
            0,
            kw  // owned
        );
    }

    if(start_run(gobj, date, TRUE, TRUE, FALSE) < 0) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: cannot start a run, one is already running",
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
        json_sprintf("%s: reading the logs of %s until now, the report will be mailed",
            gobj_yuno_role_plus_name(), date
        ),
        0,
        0,
        kw  // owned
    );
}

/***************************************************************************
 *  Build the report of yesterday, and send it when `send`.
 ***************************************************************************/
PRIVATE json_t *run_yesterday(hgobj gobj, BOOL send, json_t *kw)
{
    char date[DATE_SIZE];
    if(yesterday_of(gobj, time(NULL), date, sizeof(date)) < 0) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: cannot compute yesterday's date",
                gobj_yuno_role_plus_name()
            ),
            0,
            0,
            kw  // owned
        );
    }

    if(start_run(gobj, date, send, FALSE, TRUE) < 0) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: cannot start a run, one is already running",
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
        json_sprintf("%s: reading the logs of %s%s",
            gobj_yuno_role_plus_name(), date, send? ", the report will be mailed" : ""
        ),
        0,
        0,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_report_day(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *date = kw_get_str(gobj, kw, "report_date",
        kw_get_str(gobj, kw, "date", "", 0), 0
    );
    BOOL send = kw_get_bool(gobj, kw, "send", 0, KW_WILD_NUMBER);

    if(strlen(date) != DATE_SIZE-1) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: 'report_date' must be YYYY-MM-DD",
                gobj_yuno_role_plus_name()
            ),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  Refuse a day the store will not keep, instead of reading the logs and
     *  writing a record that the pruning of this same run then drops. Doing
     *  the work and throwing it away is worse than saying no: the command
     *  answers "reading the logs", the mail arrives, and get-report then
     *  says the day does not exist.
     */
    json_int_t keep_days = gobj_read_integer_attr(gobj, "keep_days");
    if(keep_days > 0) {
        char oldest[DATE_SIZE];
        if(day_before_of(gobj, time(NULL), (int)keep_days, oldest, sizeof(oldest)) == 0) {
            if(strcmp(date, oldest) < 0) {
                return msg_iev_build_response(
                    gobj,
                    -1,
                    json_sprintf(
                        "%s: '%s' is older than keep_days (%d, oldest kept is %s). "
                        "Raise keep_days to report it.",
                        gobj_yuno_role_plus_name(), date, (int)keep_days, oldest
                    ),
                    0,
                    0,
                    kw  // owned
                );
            }
        }
    }

    if(start_run(gobj, date, send, FALSE, FALSE) < 0) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: cannot start a run, one is already running",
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
        json_sprintf("%s: reading the logs of %s",
            gobj_yuno_role_plus_name(), date
        ),
        0,
        0,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_get_report(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *date = kw_get_str(gobj, kw, "report_date",
        kw_get_str(gobj, kw, "date", "", 0), 0
    );

    json_t *record = load_report(gobj, date);
    if(!record) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: no report stored for '%s'",
                gobj_yuno_role_plus_name(), date
            ),
            0,
            0,
            kw  // owned
        );
    }

    return msg_iev_build_response(
        gobj,
        0,
        0,
        0,
        record,     // owned
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_list_reports(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->tranger) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: the store is not open",
                gobj_yuno_role_plus_name()
            ),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  The keys ARE the dates, and an ISO date sorts the same as it reads.
     */
    json_t *jn_keys = sorted_strings(tranger2_list_keys(priv->tranger, priv->topic_daily));

    return msg_iev_build_response(
        gobj,
        0,
        0,
        0,
        jn_keys,    // owned
        kw  // owned
    );
}

/***************************************************************************
 *  Say whether the web server stopped writing to the file it was rotated to.
 *
 *  A log rotation is two steps: logrotate renames the file, and the server
 *  reopens.  If the second one is lost -- one signal that never arrived --
 *  the server keeps writing down the old descriptor, so `<path>.1` grows
 *  while `<path>` stays as logrotate created it.  Nothing reports this: the
 *  server is serving, logrotate exits 0, and the daily report is still built
 *  because this yuno reads BOTH files.
 *
 *  And it does not heal.  Once `<path>` is empty, `notifempty` skips it, so
 *  the rotation is never attempted again: one lost signal costs the rest of
 *  the life of the node.  It cost eight days on a Rocky 9 test node, found by
 *  someone listing the directory.
 *
 *  The signature is exact and needs no history: after a healthy rotation the
 *  live file is the one being written, so its mtime runs AHEAD of the `.1`.
 *  The other way round means the reopen was lost.  The margin is what keeps
 *  a site with no traffic since the rotation from reading as broken -- there
 *  neither file moves, and neither is meaningfully newer.
 ***************************************************************************/
PRIVATE json_t *check_log_rotation(hgobj gobj)
{
    json_t *jn_stalled = json_array();

    int margin_minutes = (int)gobj_read_integer_attr(gobj, "rotation_stall_minutes");
    if(margin_minutes <= 0) {
        return jn_stalled;  /* the check is off by configuration */
    }
    time_t margin = (time_t)margin_minutes * 60;

    json_t *jn_files = build_file_list(gobj);

    /*
     *  build_file_list() emits the pair in order: the live file, then its
     *  rotated one.  Walking it in twos keeps the pairing in one place.
     */
    size_t total = json_array_size(jn_files);
    for(size_t i = 0; i + 1 < total; i += 2) {
        const char *live = kw_get_str(gobj, json_array_get(jn_files, i), "path", "", 0);
        const char *rotated = kw_get_str(gobj, json_array_get(jn_files, i+1), "path", "", 0);
        const char *kind = kw_get_str(gobj, json_array_get(jn_files, i), "kind", "", 0);

        struct stat st_live, st_rotated;
        if(stat(live, &st_live)!=0 || stat(rotated, &st_rotated)!=0) {
            /*
             *  No pair, nothing to compare.  A missing file is not news
             *  here: it is the tree of the web server this node does not
             *  run, and `list-sources` is where that is answered.
             */
            continue;
        }

        time_t behind = st_rotated.st_mtime - st_live.st_mtime;
        if(behind <= margin) {
            continue;
        }

        json_array_append_new(jn_stalled, json_pack("{s:s, s:s, s:s, s:I, s:I, s:I}",
            "live",             live,
            "rotated",          rotated,
            "kind",             kind,
            "live_mtime",       (json_int_t)st_live.st_mtime,
            "rotated_mtime",    (json_int_t)st_rotated.st_mtime,
            "behind_seconds",   (json_int_t)behind
        ));

        /*
         *  Logged as well as reported: the mail is once a day and the log
         *  is where the node is watched from.  A warning and not an error
         *  -- nothing of ours is broken, the web server has to be told to
         *  reopen.
         */
        gobj_log_warning(gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_INFO,
            "msg",              "%s", "Log rotation STALLED: the server never reopened, it still writes to the rotated file",
            "live",             "%s", live,
            "rotated",          "%s", rotated,
            "behind_seconds",   "%d", (int)behind,
            NULL
        );
    }

    JSON_DECREF(jn_files)
    return jn_stalled;
}

/***************************************************************************
 *  Say which files will be read and whether each one can be read now.
 *
 *  A control that declares itself healthy is not verified: this command is
 *  what turns "the yuno is running" into "the yuno can see the logs".
 ***************************************************************************/
PRIVATE json_t *cmd_list_sources(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    json_t *jn_files = build_file_list(gobj);
    json_t *jn_list = json_array();

    size_t idx;
    json_t *jn_file;
    json_array_foreach(jn_files, idx, jn_file) {
        const char *path = kw_get_str(gobj, jn_file, "path", "", 0);
        BOOL readable = is_regular_file(path) && access(path, R_OK)==0;

        json_array_append_new(jn_list, json_pack("{s:s, s:s, s:b, s:b}",
            "path", path,
            "kind", kw_get_str(gobj, jn_file, "kind", "", 0),
            "readable", readable,
            "missing_ok", kw_get_bool(gobj, jn_file, "missing_ok", 0, 0)
        ));
    }
    JSON_DECREF(jn_files)

    /*
     *  Readable is not the same as healthy.  Every file in the list above
     *  can be readable while the server writes to none of them, which is
     *  what a stalled rotation looks like from here.
     */
    json_t *jn_stalled = check_log_rotation(gobj);
    size_t stalled = json_array_size(jn_stalled);
    json_t *jn_comment = 0;
    if(stalled > 0) {
        json_t *jn_first = json_array_get(jn_stalled, 0);
        jn_comment = json_sprintf(
            "%s: %d stalled log rotation(s). '%s' is %d hours newer than '%s': "
            "the web server never reopened its log, it still writes to the rotated file",
            gobj_yuno_role_plus_name(),
            (int)stalled,
            kw_get_str(gobj, jn_first, "rotated", "", 0),
            (int)(kw_get_int(gobj, jn_first, "behind_seconds", 0, 0)/3600),
            kw_get_str(gobj, jn_first, "live", "", 0)
        );
        json_array_extend(jn_list, jn_stalled);
    }
    JSON_DECREF(jn_stalled)

    return msg_iev_build_response(
        gobj,
        stalled > 0? -1: 0,
        jn_comment,
        0,
        jn_list,
        kw  // owned
    );
}




/***************************************************************************
 *  The mail body of a stored day, without sending anything.
 *
 *  What the operator sees here is byte for byte what the mail carries, so a
 *  change to the report can be looked at before it lands in a mailbox.
 ***************************************************************************/
PRIVATE json_t *cmd_preview_report(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *date = kw_get_str(gobj, kw, "report_date",
        kw_get_str(gobj, kw, "date", "", 0), 0
    );

    json_t *record = load_report(gobj, date);
    if(!record) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: no report stored for '%s'",
                gobj_yuno_role_plus_name(), date
            ),
            0,
            0,
            kw  // owned
        );
    }

    gbuffer_t *gbuf = build_html_report(gobj, record);
    JSON_DECREF(record)
    if(!gbuf) {
        // Error already logged
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: cannot build the report of '%s'",
                gobj_yuno_role_plus_name(), date
            ),
            0,
            0,
            kw  // owned
        );
    }

    json_t *jn_html = json_stringn(gbuffer_cur_rd_pointer(gbuf), gbuffer_leftbytes(gbuf));
    GBUFFER_DECREF(gbuf)
    if(!jn_html) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_JSON,
            "msg",          "%s", "The report is not valid UTF-8",
            "date",         "%s", date,
            NULL
        );
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: the report of '%s' is not valid UTF-8",
                gobj_yuno_role_plus_name(), date
            ),
            0,
            0,
            kw  // owned
        );
    }

    return msg_iev_build_response(
        gobj,
        0,
        0,
        0,
        jn_html,    // owned
        kw  // owned
    );
}




                    /***************************
                     *      Local Methods
                     ***************************/




/***************************************************************************
 *  Arm the schedule for the next report_hour:report_minute.
 *
 *  The wall clock is the right clock here: the report is defined by a local
 *  calendar day, so the run has to follow the calendar, DST included. This
 *  is not a timeout, which would use start_msectimer()/test_msectimer().
 ***************************************************************************/
PRIVATE int arm_schedule(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!gobj_is_playing(gobj)) {
        return 0;
    }

    /*
     *  The next slot whose DAY has not run yet, each one built from its
     *  date and report_hour:report_minute (local_day.c). Up to 7.25.20 the
     *  next day was the normalised tm of today plus one, which after the
     *  spring change kept the 03:xx that mktime() had made of a 02:xx in
     *  the gap; and the slot that had just run could be armed again (a
     *  timer fired before its slot, or the second 02:xx of the autumn
     *  change): the same day ran, and was mailed, twice.
     */
    time_t now = time(NULL);
    time_t next = next_slot_after(gobj, now, priv->report_hour, priv->report_minute, priv->served_day);

    if(next == (time_t)-1) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Cannot compute the next run, check report_hour/report_minute",
            "report_hour",  "%d", priv->report_hour,
            "report_minute","%d", priv->report_minute,
            NULL
        );
        return -1;
    }

    priv->schedule_slot = next;
    gobj_write_integer_attr(gobj, "next_run", (json_int_t)next);
    set_timeout(priv->timer, (json_int_t)(next - now) * 1000);

    return 0;
}

/***************************************************************************
 *  The files of a run: what is configured, plus the '.1' of each one.
 *
 *  With delaycompress the file of the previous day is '<path>.1' and it is
 *  not compressed, so the daily run never needs gzip.
 *
 *  With no path configured, the files are those of Yuneta's nginx, the web
 *  server of every node (/yuneta/bin/nginx/logs/).
 *
 *  Each file says whether it may be missing (`missing_ok`). Every file of
 *  the list must be there, so it is always false.
 ***************************************************************************/
PRIVATE json_t *build_file_list(hgobj gobj)
{
    json_t *jn_files = json_array();

    const char *kinds[] = {"access", "error", 0};
    const char *attrs[] = {"access_log_paths", "error_log_paths", 0};
    const char *defaults[] = {DEFAULT_ACCESS_LOG, DEFAULT_ERROR_LOG, 0};

    for(int i=0; kinds[i]; i++) {
        json_t *jn_paths = gobj_read_json_attr(gobj, attrs[i]);

        json_t *jn_use = json_array();      // [{path, missing_ok}]
        if(json_array_size(jn_paths) > 0) {
            size_t idx;
            json_t *jn_path;
            json_array_foreach(jn_paths, idx, jn_path) {
                const char *path = json_string_value(jn_path);
                if(empty_string(path)) {
                    continue;
                }
                json_array_append_new(jn_use, json_pack("{s:s, s:b}",
                    "path", path,
                    "missing_ok", 0
                ));
            }
        } else {
            json_array_append_new(jn_use, json_pack("{s:s, s:b}",
                "path", defaults[i],
                "missing_ok", 0
            ));
        }

        size_t idx;
        json_t *jn_use_file;
        json_array_foreach(jn_use, idx, jn_use_file) {
            const char *path = kw_get_str(gobj, jn_use_file, "path", "", KW_REQUIRED);
            BOOL missing_ok = kw_get_bool(gobj, jn_use_file, "missing_ok", 0, KW_REQUIRED);
            char rotated[PATH_MAX];
            snprintf(rotated, sizeof(rotated), "%s.1", path);

            json_array_append_new(jn_files, json_pack("{s:s, s:s, s:b}",
                "path", path, "kind", kinds[i], "missing_ok", missing_ok
            ));
            json_array_append_new(jn_files, json_pack("{s:s, s:s, s:b}",
                "path", rotated, "kind", kinds[i], "missing_ok", missing_ok
            ));
        }
        JSON_DECREF(jn_use)
    }

    /*
     *  fail2ban's log, and its last rotation. Debian names it `.1`; RHEL
     *  rotates with a date (`fail2ban.log-20260906`), so there the newest
     *  uncompressed one is taken. The pair is always emitted, the rotated
     *  one under its `.1` name when there is none, so the pairs walked by
     *  check_log_rotation() stay in step.
     */
    const char *f2b = gobj_read_str_attr(gobj, "fail2ban_log_path");
    if(!empty_string(f2b)) {
        char rotated[PATH_MAX];
        snprintf(rotated, sizeof(rotated), "%s.1", f2b);

        if(!is_regular_file(rotated)) {
            char pattern[PATH_MAX];
            snprintf(pattern, sizeof(pattern), "%s-[0-9]*", f2b);
            glob_t gl;
            memset(&gl, 0, sizeof(gl));
            if(glob(pattern, 0, NULL, &gl) == 0) {
                /*
                 *  glob() sorts, and a date suffix sorts as it reads: the
                 *  last uncompressed one is the newest.
                 */
                for(size_t g=0; g<gl.gl_pathc; g++) {
                    const char *candidate = gl.gl_pathv[g];
                    size_t ln = strlen(candidate);
                    if(ln > 3 && strcmp(candidate + ln - 3, ".gz") == 0) {
                        continue;
                    }
                    snprintf(rotated, sizeof(rotated), "%s", candidate);
                }
            }
            globfree(&gl);
        }

        json_array_append_new(jn_files, json_pack("{s:s, s:s, s:b}",
            "path", f2b, "kind", "fail2ban", "missing_ok", 0
        ));
        json_array_append_new(jn_files, json_pack("{s:s, s:s, s:b}",
            "path", rotated, "kind", "fail2ban", "missing_ok", 0
        ));
    }

    return jn_files;
}

/***************************************************************************
 *  The time stamp of an access line, "[05/Aug/2026:00:12:34 +0200]": the
 *  last '[' before the request, which is the first '"' of the line.
 *
 *  Not the first '[' of the line. `$remote_user` comes before the stamp,
 *  and it is the user of a Basic authorization, whatever the visitor
 *  sends: a scanner that sends the user "[" writes `1.2.3.4 - [ [05/Aug/
 *  ...`. Up to 7.32.13 such a line was of no day, and the scanner's lines
 *  were out of the report. The access log escapes a '"' of a field, so the
 *  first one is the request's. A line with no '"' has no request, and its
 *  first '[' is taken.
 ***************************************************************************/
PRIVATE const char *access_line_stamp(const char *line)
{
    const char *q = strchr(line, '"');
    if(!q) {
        return strchr(line, '[');
    }
    for(const char *p = q; p > line; p--) {
        if(p[-1] == '[') {
            return p - 1;
        }
    }
    return NULL;
}

/***************************************************************************
 *  Is this access line of the wanted day?
 *
 *  The stamp is "[05/Aug/2026:00:12:34 +0200]", in the offset the line
 *  carries. Comparing the formatted day is enough and costs no mktime().
 ***************************************************************************/
PRIVATE BOOL access_line_is_of_day(const char *line, const char *date)
{
    static const char *months[] = {
        "Jan","Feb","Mar","Apr","May","Jun","Jul","Aug","Sep","Oct","Nov","Dec"
    };
    static const char *month_num[] = {
        "01","02","03","04","05","06","07","08","09","10","11","12"
    };

    const char *p = access_line_stamp(line);
    if(!p || strlen(p) < 21) {
        return FALSE;
    }
    p++;

    if(p[2] != '/' || p[6] != '/' || p[11] != ':') {
        return FALSE;
    }

    int mon = 0;
    for(; mon<12; mon++) {
        if(memcmp(p+3, months[mon], 3)==0) {
            break;
        }
    }
    if(mon >= 12) {
        return FALSE;
    }

    char stamp[DATE_SIZE];
    snprintf(stamp, sizeof(stamp), "%.4s-%s-%.2s", p+7, month_num[mon], p);

    return strcmp(stamp, date)==0;
}

/***************************************************************************
 *  Is this error line of the wanted day?
 *
 *  The stamp is "2026/08/05 14:23:01 [error] ...", already in order.
 ***************************************************************************/
PRIVATE BOOL error_line_is_of_day(const char *line, const char *date)
{
    if(strlen(line) < 10) {
        return FALSE;
    }
    if(line[4] != '/' || line[7] != '/') {
        return FALSE;
    }

    char stamp[DATE_SIZE];
    snprintf(stamp, sizeof(stamp), "%.4s-%.2s-%.2s", line, line+5, line+8);

    return strcmp(stamp, date)==0;
}

/***************************************************************************
 *  A line of the error log at [warn] or above: an error of the report.
 *  The level follows the stamp: "YYYY/MM/DD HH:MM:SS [level] ". A line
 *  with no level there counts, so that it is shown and not hidden.
 *  The expected_warning does not count.
 ***************************************************************************/
PRIVATE BOOL error_line_is_warn_or_above(const char *line)
{
    if(strlen(line) < 21 || line[19] != ' ' || line[20] != '[') {
        return TRUE;
    }
    for(int i=0; quiet_error_levels[i]; i++) {
        const char *level = quiet_error_levels[i];
        if(strncmp(line + 20, level, strlen(level))==0) {
            return FALSE;
        }
    }
    if(strncmp(line + 20, "[warn] ", 7)==0 && strstr(line, expected_warning)) {
        return FALSE;
    }
    return TRUE;
}

/***************************************************************************
 *  Note that a counter map hit its cap, once per map and per run.
 ***************************************************************************/
PRIVATE void note_truncated(hgobj gobj, const char *map_name)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_truncated = kw_get_list(gobj, priv->jn_report, "truncated", 0, KW_REQUIRED);

    size_t idx;
    json_t *jn_entry;
    json_array_foreach(jn_truncated, idx, jn_entry) {
        if(strcmp(kw_get_str(gobj, jn_entry, "counter", "", 0), map_name)==0) {
            add_to_int(gobj, jn_entry, "dropped", 1);
            return;
        }
    }

    json_array_append_new(jn_truncated, json_pack("{s:s, s:I}",
        "counter", map_name,
        "dropped", (json_int_t)1
    ));
}

/***************************************************************************
 *  Note that a value of a counter was cut to its cap (copy_slice()).
 *  The key itself ends with CUT_MARK, so a table that shows it shows the
 *  cut; this tells how many values of each counter were cut.
 ***************************************************************************/
PRIVATE void note_cut(hgobj gobj, const char *map_name)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_cut_keys = kw_get_list(gobj, priv->jn_report, "cut_keys", 0, KW_REQUIRED);

    size_t idx;
    json_t *jn_entry;
    json_array_foreach(jn_cut_keys, idx, jn_entry) {
        if(strcmp(kw_get_str(gobj, jn_entry, "counter", "", 0), map_name)==0) {
            add_to_int(gobj, jn_entry, "cut", 1);
            return;
        }
    }

    json_array_append_new(jn_cut_keys, json_pack("{s:s, s:I}",
        "counter", map_name,
        "cut", (json_int_t)1
    ));
}

/***************************************************************************
 *  The bytes of the UTF-8 character whose first byte is `c`. A line of a
 *  log reaches here as UTF-8 (C_LOG_READER makes it so), so the first byte
 *  says how many follow.
 ***************************************************************************/
PRIVATE size_t utf8_char_len(unsigned char c)
{
    if(c < 0xC0) {
        return 1;       // ASCII, or a continuation byte, which starts nothing
    }
    if(c < 0xE0) {
        return 2;
    }
    if(c < 0xF0) {
        return 3;
    }
    return 4;
}

/***************************************************************************
 *  Copy a piece of a log line into bf. One that does not fit is cut on a
 *  character boundary and ends with CUT_MARK, all of it in bf. Return TRUE
 *  when it was cut.
 *
 *  A cut in the middle of a character is no UTF-8, and jansson refuses a
 *  key or a string that is no UTF-8. The error log is written without
 *  escaping, so a path there is text in any script.
 *
 *  The size of bf is the cap of what a visitor writes into the record: a
 *  key is kept for the whole run, and the top keys for keep_days.
 ***************************************************************************/
PRIVATE BOOL copy_slice(char *bf, size_t bfsize, const char *s, size_t len)
{
    if(len < bfsize) {
        memcpy(bf, s, len);
        bf[len] = 0;
        return FALSE;
    }

    size_t mark = sizeof(CUT_MARK) - 1;
    size_t keep = (size_t)utf8_prefix_len(s, (int)(bfsize - 1 - mark));
    memcpy(bf, s, keep);
    memcpy(bf + keep, CUT_MARK, mark);
    bf[keep + mark] = 0;

    return TRUE;
}

/***************************************************************************
 *  Put a new key in a map, saying it when jansson refuses it.
 *
 *  json_object_set_new() FREES the value when it refuses the key, so the
 *  caller must not use the value after a failure. Up to 7.32.13 a signature
 *  cut in the middle of a character was refused, and the run went on
 *  writing the freed signature.
 ***************************************************************************/
PRIVATE int set_new_key(hgobj gobj, json_t *jn_map, const char *key, json_t *value, const char *map_name)
{
    if(json_object_set_new(jn_map, key, value) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_JSON,
            "msg",          "%s", "A key of the log refused by jansson, not counted",
            "map",          "%s", map_name,
            "key_len",      "%d", (int)strlen(key),
            NULL
        );
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  Add n to the integer under key, in place, or make it n when there is
 *  none. A line of the log adds to 15 or 20 counters, and a new json
 *  integer for each addition is an allocation and a free of the old one.
 *  The counters of a run belong to nobody else, so they can change in
 *  place.
 ***************************************************************************/
PRIVATE void add_to_int(hgobj gobj, json_t *jn_dict, const char *key, json_int_t n)
{
    json_t *jn = json_object_get(jn_dict, key);
    if(json_is_integer(jn)) {
        json_integer_set(jn, json_integer_value(jn) + n);
        return;
    }
    set_new_key(gobj, jn_dict, key, json_integer(n), key);  // Error already logged
}

/***************************************************************************
 *  Same, for the item idx of a list made with its integers (by_hour, the
 *  buckets of a histogram).
 ***************************************************************************/
PRIVATE void add_to_item(json_t *jn_list, size_t idx, json_int_t n)
{
    json_t *jn = json_array_get(jn_list, idx);
    if(json_is_integer(jn)) {
        json_integer_set(jn, json_integer_value(jn) + n);
        return;
    }
    json_array_set_new(jn_list, idx, json_integer(n));
}

/***************************************************************************
 *  Add one to key. A new key is refused once the map holds `cap` keys
 *  (max_distinct_keys for a counter map): return -1, and -2 when jansson
 *  refuses the key.
 *
 *  A day under attack makes a very large number of distinct paths, and an
 *  unbounded map is how a report generator becomes the incident. Reaching
 *  the cap is written into the record: a cap nobody is told about reads as
 *  full coverage.
 *
 *  The default of max_distinct_keys is 50000. One address that fills the
 *  maps with keys of 512 bytes (paths, referers, agents, signatures with
 *  their sample) took a run to 1.1 GB with 200000 keys, the default up to
 *  7.32.13, and takes it to some 320 MB with 50000. A top of 20 rows needs
 *  nothing near either.
 ***************************************************************************/
PRIVATE int count_key(hgobj gobj, json_t *jn_map, const char *key, json_int_t cap, const char *map_name)
{
    if(empty_string(key)) {
        key = "-";
    }

    json_t *jn_count = json_object_get(jn_map, key);
    if(jn_count) {
        json_integer_set(jn_count, json_integer_value(jn_count)+1);
        return 0;
    }

    if((json_int_t)json_object_size(jn_map) >= cap) {
        note_truncated(gobj, map_name);
        return -1;
    }

    if(set_new_key(gobj, jn_map, key, json_integer(1), map_name) < 0) {
        return -2;      // Error already logged
    }
    return 0;
}

/***************************************************************************
 *  Same, for a key that is a slice of the line and has no terminator.
 *
 *  The key keeps MAX_KEY_LEN bytes at most. A map holds up to
 *  max_distinct_keys keys, and the visitor chooses the path, the referer
 *  and the agent: up to 7.32.13 a key kept 4095 bytes.
 ***************************************************************************/
PRIVATE int count_keyn(hgobj gobj, json_t *jn_map, const char *key, size_t len, const char *map_name)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char bf[MAX_KEY_LEN + 1];

    if(copy_slice(bf, sizeof(bf), key, len)) {
        note_cut(gobj, map_name);
    }

    return count_key(gobj, jn_map, bf, priv->max_distinct_keys, map_name);
}

/***************************************************************************
 *  Count a fetch of a visitor: in the visitors of the run, and in the
 *  visitors of its vhost (jn_vhost, or NULL for a name past max_vhosts).
 *
 *  Both have the cap max_visitors: the visitors of the run, and the pairs
 *  of a vhost and a visitor in all the vhosts. A visitor is a person, and
 *  the busiest day of a node has hundreds. Each one is a fingerprint in
 *  the record, kept for keep_days and read again by the runs of the next
 *  new_visitor_days, and a pair is an address in the map of a vhost. An
 *  address is the visitor's choice (an IPv6 prefix, a botnet), and so is
 *  a Host header: up to 7.32.13 a run kept 200000 visitors, and 200000 in
 *  the map of each of its vhosts.
 *
 *  A fetch past the cap is not kept, and it adds to visitors.past_cap: a
 *  new person past the cap cannot be told from one already counted
 *  without keeping it, so the report says "at least".
 ***************************************************************************/
PRIVATE void count_visitor(hgobj gobj, json_t *jn_vhost, const char *client)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(empty_string(client)) {
        client = "-";       // as count_key() names it
    }

    int ret = count_key(gobj, priv->jn_visitors, client, priv->max_visitors, "visitors");
    if(ret == -1) {
        add_to_int(gobj,
            kw_get_dict(gobj, priv->jn_report, "visitors", 0, KW_REQUIRED), "past_cap", 1
        );
        return;
    }
    if(ret < 0 || !jn_vhost) {
        return;     // Error already logged, or a name past max_vhosts
    }

    json_t *jn_vv = json_object_get(jn_vhost, "__visitors__");
    if(!jn_vv) {
        jn_vv = json_object();
        if(set_new_key(gobj, jn_vhost, "__visitors__", jn_vv, "visitors_by_vhost") < 0) {
            return;     // Error already logged, and the value is freed
        }
    }
    if(json_object_get(jn_vv, client)) {
        add_to_int(gobj, jn_vv, client, 1);
        return;
    }
    if(priv->run_vhost_visitors >= priv->max_visitors) {
        note_truncated(gobj, "visitors_by_vhost");
        return;
    }
    if(set_new_key(gobj, jn_vv, client, json_integer(1), "visitors_by_vhost") == 0) {
        priv->run_vhost_visitors++;
    }
}

/***************************************************************************
 *  The top rows of a map, most seen first: [{"key", "count"}, ...].
 *
 *  The count of a key is its value, or the `count_field` of its value when
 *  the value is an object (a signature, a vhost).
 *
 *  The top_n are chosen in one pass that holds top_n rows. The map of a
 *  day under attack holds max_distinct_keys keys, and up to 7.32.13 a copy
 *  of every key was made and sorted to keep 20 of them. A tie keeps the
 *  key seen first.
 ***************************************************************************/
PRIVATE json_t *top_of(json_t *jn_map, int top_n, const char *count_field)
{
    json_t *jn_top = json_array();

    size_t size = json_object_size(jn_map);
    if(size == 0 || top_n <= 0) {
        return jn_top;
    }

    size_t room = (size_t)top_n < size? (size_t)top_n : size;
    TOP_ROW *rows = gbmem_malloc(room * sizeof(TOP_ROW));
    if(!rows) {
        // Error already logged
        return jn_top;
    }

    size_t n = 0;
    const char *key;
    json_t *jn_value;
    json_object_foreach(jn_map, key, jn_value) {
        json_int_t count = count_field?
            json_integer_value(json_object_get(jn_value, count_field)) :
            json_integer_value(jn_value);

        if(n == room && count <= rows[n-1].count) {
            continue;
        }

        /*
         *  In after every row that counts as much or more. When the rows
         *  are full, the last one gives up its place.
         */
        size_t i = (n < room)? n : n-1;
        while(i > 0 && rows[i-1].count < count) {
            rows[i] = rows[i-1];
            i--;
        }
        rows[i].key = key;
        rows[i].count = count;
        if(n < room) {
            n++;
        }
    }

    for(size_t i=0; i<n; i++) {
        json_array_append_new(jn_top, json_pack("{s:s, s:I}",
            "key", rows[i].key,
            "count", rows[i].count
        ));
    }

    GBMEM_FREE(rows)

    return jn_top;
}

/***************************************************************************
 *  A json array of strings, sorted. jansson has no sort of its own.
 ***************************************************************************/
PRIVATE int cmp_strings(const void *a, const void *b)
{
    const char *sa = json_string_value(*(json_t * const *)a);
    const char *sb = json_string_value(*(json_t * const *)b);

    return strcmp(sa?sa:"", sb?sb:"");
}

PRIVATE json_t *sorted_strings(json_t *jn_list)     // owned
{
    size_t size = json_array_size(jn_list);
    if(size < 2) {
        return jn_list;
    }

    json_t **rows = gbmem_malloc(size * sizeof(json_t *));
    if(!rows) {
        // Error already logged
        return jn_list;
    }

    for(size_t i=0; i<size; i++) {
        rows[i] = json_incref(json_array_get(jn_list, i));
    }

    qsort(rows, size, sizeof(json_t *), cmp_strings);

    json_t *jn_sorted = json_array();
    for(size_t i=0; i<size; i++) {
        json_array_append_new(jn_sorted, rows[i]);
    }

    GBMEM_FREE(rows)
    JSON_DECREF(jn_list)

    return jn_sorted;
}

/***************************************************************************
 *  A latency histogram, empty.
 ***************************************************************************/
PRIVATE json_t *new_latency(void)
{
    json_t *jn_buckets = json_array();
    for(size_t i=0; i<LATENCY_BUCKETS; i++) {
        json_array_append_new(jn_buckets, json_integer(0));
    }

    return json_pack("{s:I, s:f, s:f, s:o}",
        "count", (json_int_t)0,
        "sum", 0.0,
        "max", 0.0,
        "buckets", jn_buckets
    );
}

/***************************************************************************
 *  Add one measure to a histogram.
 ***************************************************************************/
PRIVATE void add_latency(json_t *jn_latency, double seconds)
{
    if(!jn_latency) {
        return;
    }

    size_t bucket = LATENCY_BUCKETS-1;
    for(size_t i=0; i<LATENCY_BUCKETS-1; i++) {
        if(seconds <= latency_edges[i]) {
            bucket = i;
            break;
        }
    }

    add_to_item(json_object_get(jn_latency, "buckets"), bucket, 1);

    json_t *jn_count = json_object_get(jn_latency, "count");
    json_integer_set(jn_count, json_integer_value(jn_count) + 1);

    /*
     *  In place, as the counters (add_to_int()). new_latency() makes the
     *  sum and the max reals: json_real_set() refuses anything else.
     */
    json_t *jn_sum = json_object_get(jn_latency, "sum");
    json_real_set(jn_sum, json_real_value(jn_sum) + seconds);

    json_t *jn_max = json_object_get(jn_latency, "max");
    if(seconds > json_real_value(jn_max)) {
        json_real_set(jn_max, seconds);
    }
}

/***************************************************************************
 *  p50/p95/p99 of a histogram, read off the bucket edges.
 *
 *  The value is the edge of the bucket the percentile falls in, so it is an
 *  upper bound and not an interpolation: saying "p95 is at most 0.5 s" is
 *  true, and a number invented between two edges is not.
 ***************************************************************************/
PRIVATE double percentile_of(json_t *jn_buckets, json_int_t count, int pct)
{
    /*
     *  Ceiling division, and never below one sample. Truncating puts the
     *  p95 of two measures on the first bucket, which reads as a fast day
     *  when one of the two took half a second.
     */
    json_int_t target = (count * pct + 99) / 100;
    if(target < 1) {
        target = 1;
    }

    json_int_t seen = 0;
    for(size_t i=0; i<LATENCY_BUCKETS; i++) {
        seen += json_integer_value(json_array_get(jn_buckets, i));
        if(seen >= target) {
            if(i >= LATENCY_BUCKETS-1) {
                return -1;      // above the last edge, unbounded
            }
            return latency_edges[i];
        }
    }

    return -1;
}

PRIVATE json_t *latency_percentiles(json_t *jn_latency)
{
    json_int_t count = json_integer_value(json_object_get(jn_latency, "count"));
    if(count == 0) {
        return json_object();
    }

    json_t *jn_buckets = json_object_get(jn_latency, "buckets");
    double sum = json_number_value(json_object_get(jn_latency, "sum"));

    return json_pack("{s:f, s:f, s:f, s:f}",
        "avg", sum/(double)count,
        "p50", percentile_of(jn_buckets, count, 50),
        "p95", percentile_of(jn_buckets, count, 95),
        "p99", percentile_of(jn_buckets, count, 99)
    );
}

/***************************************************************************
 *  Split an access line.
 *
 *  The parser is tolerant on purpose: the same file holds lines of three
 *  generations of log_format, and a parser that demands the newest drops
 *  every older line without a word. Each generation only appends, so the
 *  number of quotes says which one a line is:
 *
 *      6  = combined
 *      8  = combined + "$host"
 *      10 = combined + "$host" + $request_time "$upstream_response_time"
 *
 *  Anything else is counted as unparsed and reported per file.
 ***************************************************************************/
PRIVATE int parse_access_line(const char *line, ACCESS_LINE *al)
{
    memset(al, 0, sizeof(*al));
    al->hour = -1;

    /*
     *  The quotes. nginx escapes a quote inside a field as \x22, so a raw
     *  one never appears in the middle of a value.
     */
    const char *q[MAX_QUOTES];
    size_t nq = 0;
    for(const char *p = line; *p; p++) {
        if(*p == '"') {
            if(nq >= MAX_QUOTES) {
                return -1;
            }
            q[nq++] = p;
        }
    }
    if(nq != 6 && nq != 8 && nq != 10) {
        return -1;
    }

    /*
     *  Client: up to the first space.
     */
    const char *sp = strchr(line, ' ');
    if(!sp) {
        return -1;
    }
    al->client = line;
    al->client_len = (size_t)(sp - line);

    /*
     *  Hour, from the stamp the line carries: "[05/Aug/2026:00:12:34 +0200]"
     */
    const char *br = access_line_stamp(line);
    if(br && strlen(br) > 14 && br[12] == ':') {
        al->hour = (br[13]-'0')*10 + (br[14]-'0');
        if(al->hour < 0 || al->hour > 23) {
            al->hour = -1;
        }
    }

    /*
     *  Request: "GET /path?a=b HTTP/1.1". Only the path is kept, cut at the
     *  query, the same way the fail2ban filter bounds it.
     */
    const char *req = q[0]+1;
    size_t req_len = (size_t)(q[1] - req);
    const char *m = memchr(req, ' ', req_len);
    if(m) {
        const char *path = m+1;
        size_t rest = req_len - (size_t)(path - req);
        const char *e = memchr(path, ' ', rest);
        size_t path_len = e? (size_t)(e - path) : rest;
        const char *qm = memchr(path, '?', path_len);
        if(qm) {
            path_len = (size_t)(qm - path);
        }
        al->path = path;
        al->path_len = path_len;
    } else {
        al->path = req;             // a request with no method, keep it whole
        al->path_len = req_len;
    }

    /*
     *  Status and bytes, between the request and the referer.
     */
    const char *p = q[1]+1;
    while(*p == ' ') {
        p++;
    }
    al->status = strtoll(p, (char **)&p, 10);
    while(*p == ' ') {
        p++;
    }
    al->bytes = strtoll(p, (char **)&p, 10);

    al->referer = q[2]+1;
    al->referer_len = (size_t)(q[3] - al->referer);
    al->agent = q[4]+1;
    al->agent_len = (size_t)(q[5] - al->agent);

    if(nq >= 8) {
        al->host = q[6]+1;
        al->host_len = (size_t)(q[7] - al->host);
    }

    if(nq >= 10) {
        const char *t = q[7]+1;
        while(*t == ' ') {
            t++;
        }
        char *end = 0;
        double v = strtod(t, &end);
        if(end != t) {
            al->request_time = v;
            al->has_request_time = TRUE;
        }
    }

    return 0;
}

/***************************************************************************
 *  Percent-decode a path into bf, for matching only.
 *
 *  A scanner writes the probe as `/%2eenv` and `/%2egit/%63onfig`, which is
 *  the same request as `/.env` and `/.git/config` but shares no substring
 *  with them, so a literal match counts it as ordinary traffic. Decoding
 *  once is what the path already means at the HTTP layer; chasing the
 *  encodings from the pattern list instead is a game with no last move
 *  (`%2E`, `%2f`, and the combinations of both).
 *
 *  A malformed escape (a lone `%`, a bad hex digit) is copied verbatim: it
 *  is what the peer asked for. `%00` is copied verbatim too — decoded it
 *  would end the string here and hide the rest of the path from the match.
 ***************************************************************************/
PRIVATE void percent_decode(char *bf, size_t bfsize, const char *s, size_t len)
{
    size_t w = 0;

    for(size_t r = 0; r < len && w + 1 < bfsize; r++) {
        if(s[r] == '%' && r + 2 < len &&
                isxdigit((unsigned char)s[r+1]) && isxdigit((unsigned char)s[r+2])) {
            char hex[3] = {s[r+1], s[r+2], 0};
            int v = (int)strtol(hex, NULL, 16);
            if(v != 0) {
                bf[w++] = (char)v;
                r += 2;
                continue;
            }
        }
        bf[w++] = s[r];
    }

    bf[w] = 0;
}

/***************************************************************************
 *  Add one access line of the target day to the counters.
 ***************************************************************************/
PRIVATE int accumulate_access_line(hgobj gobj, const char *line)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    ACCESS_LINE al;
    if(parse_access_line(line, &al) < 0) {
        priv->cur_unparsed++;
        if(gobj_trace_level(gobj) & TRACE_PARSE) {
            gobj_trace_msg(gobj, "webstats: unparsed access line: %s", line);
        }
        return -1;
    }

    char host[NAME_MAX];
    if(copy_slice(host, sizeof(host), al.host? al.host:"", al.host_len)) {
        note_cut(gobj, "by_vhost");     // no DNS name is that long: an invented Host
    }
    if(empty_string(host)) {
        snprintf(host, sizeof(host), "%s", "-");    // before the $host generation
    }

    /*
     *  Totals
     */
    json_t *jn_totals = kw_get_dict(gobj, priv->jn_report, "totals", 0, KW_REQUIRED);
    add_to_int(gobj, jn_totals, "requests", 1);
    add_to_int(gobj, jn_totals, "bytes", al.bytes);

    char klass[8];
    snprintf(klass, sizeof(klass), "%dxx", (int)(al.status/100));
    add_to_int(gobj, kw_get_dict(gobj, jn_totals, "status", 0, KW_REQUIRED), klass, 1);

    /*
     *  By hour
     */
    if(al.hour >= 0) {
        add_to_item(kw_get_list(gobj, priv->jn_report, "by_hour", 0, KW_REQUIRED), (size_t)al.hour, 1);
    }

    /*
     *  By vhost. This is what $host was added to the format for.
     *
     *  The names of a run are capped by max_vhosts, not by
     *  max_distinct_keys: a name is the Host header, anybody can invent
     *  one, and each one costs a latency histogram. No node serves 10000
     *  real names. A request of a new name past the cap is not dropped:
     *  it adds to other_vhosts, so the figures of the day still add up.
     *  Up to 7.32.13 a run kept up to 200000 names, some 300 MB.
     */
    json_t *jn_vhost = json_object_get(priv->jn_vhosts, host);
    if(!jn_vhost) {
        if((int32_t)json_object_size(priv->jn_vhosts) >= priv->max_vhosts) {
            note_truncated(gobj, "by_vhost");
            json_t *jn_other = kw_get_dict(gobj, priv->jn_report, "other_vhosts", 0, KW_REQUIRED);
            add_to_int(gobj, jn_other, "past_cap", 1);
            add_to_int(gobj, jn_other, "requests", 1);
            add_to_int(gobj, jn_other, "bytes", al.bytes);
            add_to_int(gobj, kw_get_dict(gobj, jn_other, "status", 0, KW_REQUIRED), klass, 1);
        } else {
            jn_vhost = json_pack("{s:I, s:I, s:{}, s:o}",
                "requests", (json_int_t)0,
                "bytes", (json_int_t)0,
                "status",
                "latency", new_latency()
            );
            if(set_new_key(gobj, priv->jn_vhosts, host, jn_vhost, "by_vhost") < 0) {
                jn_vhost = NULL;    // Error already logged, and the value is freed
            }
        }
    }
    if(jn_vhost) {
        add_to_int(gobj, jn_vhost, "requests", 1);
        add_to_int(gobj, jn_vhost, "bytes", al.bytes);
        add_to_int(gobj, kw_get_dict(gobj, jn_vhost, "status", 0, KW_REQUIRED), klass, 1);
        if(al.has_request_time) {
            add_latency(json_object_get(jn_vhost, "latency"), al.request_time);
        }
    }

    if(al.has_request_time) {
        add_latency(kw_get_dict(gobj, priv->jn_report, "latency", 0, KW_REQUIRED),
            al.request_time
        );
    }

    /*
     *  Clients. Ours are left out on purpose: without this the top clients
     *  of a node are the suite talking to itself.
     */
    char client[NAME_MAX];
    if(copy_slice(client, sizeof(client), al.client, al.client_len)) {
        note_cut(gobj, "clients");
    }

    /*
     *  A yuno of ours is known by its user agent, whatever its address: a
     *  fleet needs no list of its nodes. Anybody can write that user agent,
     *  so its requests have a figure of their own in the report.
     */
    BOOL own_yuno = is_yuno_agent(al.agent, al.agent_len);
    if(own_yuno) {
        add_to_int(gobj, kw_get_dict(gobj, priv->jn_report, "own_yunos", 0, KW_REQUIRED), "requests", 1);
        count_key(gobj, priv->jn_own_yunos, client, priv->max_distinct_keys, "own_yunos");
    }

    size_t idx;
    BOOL internal = own_yuno || is_internal_address(gobj, client);
    if(!internal) {
        count_key(gobj, priv->jn_clients, client, priv->max_distinct_keys, "clients");
    }

    /*
     *  A visitor: somebody whose browser asked for a piece of the page and
     *  got it. Everything else that claims to be a browser asks for one URL
     *  and leaves -- on 2026-08-06 there were 1346 addresses wearing a
     *  browser user agent and 71 that ever fetched a script.
     *
     *  A declared crawler is not a visitor even though Googlebot does run
     *  the JavaScript.
     *
     *  Nor one of ours (is_internal_address(), is_yuno_agent()): a node or
     *  a test run, and it is no client either.
     */
    if(!internal && al.status >= 200 && al.status < 300) {
        char agent[512];
        snprintf(agent, sizeof(agent), "%.*s", (int)al.agent_len, al.agent);

        BOOL is_bot = FALSE;
        json_t *jn_mark;
        json_array_foreach(priv->jn_bot_list, idx, jn_mark) {
            const char *mark = json_string_value(jn_mark);
            if(!empty_string(mark) && strstr(agent, mark)) {
                is_bot = TRUE;
                break;
            }
        }

        if(!is_bot) {
            json_t *jn_ext;
            json_array_foreach(priv->jn_asset_list, idx, jn_ext) {
                const char *ext = json_string_value(jn_ext);
                size_t ext_len = ext? strlen(ext):0;
                if(ext_len == 0 || al.path_len < ext_len) {
                    continue;
                }
                if(strncasecmp(al.path + al.path_len - ext_len, ext, ext_len)==0) {
                    count_visitor(gobj, jn_vhost, client);
                    break;
                }
            }
        }
    }

    /*
     *  Tops
     */
    count_keyn(gobj, priv->jn_paths, al.path, al.path_len, "paths");
    if(al.status == 404) {
        count_keyn(gobj, priv->jn_not_found, al.path, al.path_len, "not_found");
    }
    if(al.referer_len > 0 && !(al.referer_len == 1 && al.referer[0] == '-')) {
        count_keyn(gobj, priv->jn_referrers, al.referer, al.referer_len, "referrers");
    }
    count_keyn(gobj, priv->jn_agents, al.agent, al.agent_len, "agents");

    /*
     *  Every 5xx whole, not a counter: the line is what somebody has to read.
     */
    if(al.status >= 500 && al.status < 600) {
        json_t *jn_server_errors = kw_get_list(gobj, priv->jn_report, "server_errors", 0, KW_REQUIRED);
        if(json_array_size(jn_server_errors) < MAX_SERVER_ERRORS) {
            /*
             *  The path is the visitor's, and the record keeps it for
             *  keep_days: up to 7.32.13 it was kept whole.
             */
            char path_5xx[MAX_KEY_LEN + 1];
            if(copy_slice(path_5xx, sizeof(path_5xx), al.path, al.path_len)) {
                note_cut(gobj, "server_errors");
            }
            json_array_append_new(jn_server_errors, json_pack("{s:s, s:s, s:I, s:s, s:i}",
                "host", host,
                "client", client,
                "status", al.status,
                "path", path_5xx,
                "hour", al.hour
            ));
        } else {
            note_truncated(gobj, "server_errors");
        }
    }

    /*
     *  Probes, by what is asked and never by the status code.
     */
    char path[PATH_MAX];
    percent_decode(path, sizeof(path), al.path, al.path_len);

    json_t *jn_pattern;
    json_array_foreach(priv->jn_probe_list, idx, jn_pattern) {
        const char *pattern = json_string_value(jn_pattern);
        if(empty_string(pattern)) {
            continue;
        }
        if(strcasestr(path, pattern)) {
            add_to_int(gobj, kw_get_dict(gobj, priv->jn_report, "probes", 0, KW_REQUIRED), "requests", 1);
            count_key(gobj, priv->jn_probe_patterns, pattern, priv->max_distinct_keys, "probe_patterns");
            count_key(gobj, priv->jn_probe_clients, client, priv->max_distinct_keys, "probe_clients");
            break;
        }
    }

    return 0;
}

/***************************************************************************
 *  The signature of an error line: the message with the parts that change
 *  from one occurrence to the next taken out.
 *
 *  "2026/08/05 14:23:01 [error] 1234#0: *567 connect() failed (111: Connection
 *   refused) while connecting to upstream, client: 1.2.3.4, server: ..."
 *
 *  becomes
 *
 *  "[error] connect() failed (N: Connection refused) while connecting to
 *   upstream"
 ***************************************************************************/
PRIVATE int error_signature(const char *line, char *bf, size_t bfsize)
{
    /*
     *  Drop the stamp: "YYYY/MM/DD HH:MM:SS "
     */
    const char *p = line;
    const char *lb = strchr(p, '[');
    if(lb) {
        p = lb;
    }

    /*
     *  Drop "1234#0: *567 " after the level.
     */
    const char *rb = strchr(p, ']');
    const char *body = rb? rb+1 : p;
    while(*body == ' ') {
        body++;
    }
    const char *star = strstr(body, ": *");
    if(star) {
        body = star + 3;
        while(*body && *body != ' ') {
            body++;         // the connection number
        }
        while(*body == ' ') {
            body++;
        }
    }

    /*
     *  Cut at the variable context. Everything from here names one client,
     *  one request, one upstream.
     */
    size_t body_len = strlen(body);
    const char *cut = strstr(body, ", client: ");
    if(cut) {
        body_len = (size_t)(cut - body);
    }

    /*
     *  The level, then the message with runs of digits folded into N.
     */
    size_t out = 0;
    if(lb && rb && rb > lb) {
        size_t level_len = (size_t)(rb - lb) + 1;
        if(level_len + 2 < bfsize) {
            memcpy(bf, lb, level_len);
            out = level_len;
            bf[out++] = ' ';
        }
    }

    BOOL in_number = FALSE;
    size_t i = 0;
    while(i < body_len && out < bfsize-1) {
        if(body[i] >= '0' && body[i] <= '9') {
            if(!in_number) {
                bf[out++] = 'N';
                in_number = TRUE;
            }
            i++;
            continue;
        }
        in_number = FALSE;

        /*
         *  A character goes in whole or not at all. The error log is not
         *  escaped, so a path in it is text in any script, and a signature
         *  cut inside a character is no UTF-8: jansson refuses it as a key.
         */
        size_t n = utf8_char_len((unsigned char)body[i]);
        if(n > body_len - i) {
            n = body_len - i;
        }
        if(out + n > bfsize-1) {
            break;
        }
        memcpy(bf + out, body + i, n);
        out += n;
        i += n;
    }
    bf[out] = 0;

    if(out == 0) {
        return -1;
    }

    return 0;
}

/***************************************************************************
 *  Add one error line of the target day, grouped by signature.
 *
 *  This half of the report is where the findings were: the Keycloak refusals,
 *  the client_max_body_size of real users, the bind() of an automation that
 *  believes it starts nginx. None of it is in the access log.
 ***************************************************************************/
PRIVATE int accumulate_error_line(hgobj gobj, const char *line)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    add_to_int(gobj, kw_get_dict(gobj, priv->jn_report, "errors", 0, KW_REQUIRED), "total", 1);

    char signature[MAX_SAMPLE_LEN];
    if(error_signature(line, signature, sizeof(signature)) < 0) {
        priv->cur_unparsed++;
        if(gobj_trace_level(gobj) & TRACE_PARSE) {
            gobj_trace_msg(gobj, "webstats: unparsed error line: %s", line);
        }
        return -1;
    }

    /*
     *  The time of the line: "YYYY/MM/DD HH:MM:SS". Taken only when the
     *  bytes have its shape. A request with a newline (%0A) in its path
     *  splits its error line, and the visitor writes the next one: a date,
     *  then any text. Up to 7.32.13 the time was taken from byte 11, inside
     *  a character of that text: no UTF-8, so the signature was not built,
     *  with an ERROR of 512 bytes of the line for each such request.
     */
    char at[9] = "";
    static const char time_shape[] = " NN:NN:NN";
    size_t pos;
    for(pos = 0; pos < sizeof(time_shape) - 1; pos++) {
        char c = line[10 + pos];    // the date (10 bytes) is of the day, so it is there
        if(time_shape[pos] == 'N'? !isdigit((unsigned char)c) : c != time_shape[pos]) {
            break;                  // a short line stops at its end, which is no digit
        }
    }
    if(pos == sizeof(time_shape) - 1) {
        memcpy(at, line + 11, 8);
        at[8] = 0;
    }

    json_t *jn_signature = json_object_get(priv->jn_signatures, signature);
    if(!jn_signature) {
        if((int32_t)json_object_size(priv->jn_signatures) >= priv->max_distinct_keys) {
            note_truncated(gobj, "error_signatures");
            return 0;
        }
        /*
         *  The sample is the head of the line, cut on a character boundary:
         *  cut inside a character it is no UTF-8, and it was left empty up
         *  to 7.32.13.
         */
        jn_signature = json_pack("{s:I, s:s, s:s, s:s%}",
            "count", (json_int_t)0,
            "first", at,
            "last", at,
            "sample", line, (size_t)utf8_prefix_len(line, MAX_SAMPLE_LEN)
        );
        if(!jn_signature) {
            /*
             *  Counted, and said once for the pass (finish_run()): the line
             *  is a visitor's, and a log line for each one is a log that a
             *  visitor writes. Up to 7.32.13 it was an ERROR for each line.
             */
            priv->cur_unparsed++;
            priv->run_not_grouped++;
            if(gobj_trace_level(gobj) & TRACE_PARSE) {
                gobj_trace_msg(gobj, "webstats: error line not grouped: %s", line);
            }
            return -1;
        }
        if(set_new_key(gobj, priv->jn_signatures, signature, jn_signature, "error_signatures") < 0) {
            return -1;      // Error already logged, and the value is freed
        }
    }

    add_to_int(gobj, jn_signature, "count", 1);
    if(!empty_string(at)) {
        json_object_set_new(jn_signature, "last", json_string(at));
    }

    return 0;
}

/***************************************************************************
 *  Open the store: one topic, one record per day, keyed by the date.
 *
 *  The raw lines never come here. The rotated .gz files are the archive for
 *  30 days; what this keeps is the handful of numbers that let a report say
 *  what CHANGED, which is the only thing that makes a daily mail worth
 *  opening.
 ***************************************************************************/
PRIVATE int open_store(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->gobj_tranger) {
        return 0;                   // already open
    }

    const char *path = gobj_read_str_attr(gobj, "tranger_path");
    const char *database = gobj_read_str_attr(gobj, "tranger_database");
    if(empty_string(path) || empty_string(database) || empty_string(priv->topic_daily)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_CONFIGURATION,
            "msg",          "%s", "tranger_path, tranger_database or topic_daily is empty",
            "path",         "%s", path,
            "database",     "%s", database,
            "topic",        "%s", priv->topic_daily,
            NULL
        );
        return -1;
    }

    json_t *kw_tranger = json_pack("{s:s, s:s, s:b, s:I, s:s}",
        "path", path,
        "database", database,
        "master", 1,
        "subscriber", (json_int_t)(uintptr_t)gobj,
        "keys_file", gobj_read_str_attr(gobj, "keys_file")
    );

    char name[NAME_MAX];
    snprintf(name, sizeof(name), "tranger_%s", gobj_name(gobj));
    priv->gobj_tranger = gobj_create_service(name, C_TRANGER, kw_tranger, gobj);
    if(!priv->gobj_tranger) {
        // Error already logged
        return -1;
    }
    gobj_start(priv->gobj_tranger);

    priv->tranger = gobj_read_pointer_attr(priv->gobj_tranger, "tranger");
    if(!priv->tranger) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TRANGER,
            "msg",          "%s", "C_TRANGER gave no tranger handle",
            NULL
        );
        return -1;
    }

    /*
     *  The primary key is the date, so a re-run of a day appends a second
     *  record under the same key and the newest one is the answer. That is
     *  what makes report-day repeatable without a delete first.
     *
     *  tranger2_create_topic is idempotent: with the topic already on disk
     *  it just opens it.
     */
    json_t *topic = tranger2_create_topic(
        priv->tranger,
        priv->topic_daily,
        "date",                 // pkey
        "",                     // tkey, the append time is enough
        0,                      // jn_topic_ext
        sf_string_key,
        0,                      // jn_cols
        0                       // jn_var
    );
    if(!topic) {
        // Error already logged
        return -1;
    }

    return 0;
}

/***************************************************************************
 *  Close the store.
 ***************************************************************************/
PRIVATE int close_store(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->gobj_tranger) {
        return 0;
    }

    gobj_stop(priv->gobj_tranger);
    EXEC_AND_RESET(gobj_destroy, priv->gobj_tranger);
    priv->tranger = 0;

    return 0;
}

/***************************************************************************
 *  Append the record of the run to the topic.
 ***************************************************************************/
PRIVATE int store_report(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->tranger || !priv->jn_report) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TRANGER,
            "msg",          "%s", "No store or no report, the day was not saved",
            "date",         "%s", priv->target_date,
            NULL
        );
        return -1;
    }

    md2_record_ex_t md_record_ex;
    int ret = tranger2_append_record(
        priv->tranger,
        priv->topic_daily,
        0,                      // __t__, now
        0,                      // user_flag
        &md_record_ex,
        json_incref(priv->jn_report)    // owned
    );
    if(ret < 0) {
        // Error already logged
        return -1;
    }

    return 0;
}

/***************************************************************************
 *  What a report saw: its requests plus its errors. 0 is the NO DATA of
 *  the subject line.
 ***************************************************************************/
PRIVATE json_int_t report_activity(hgobj gobj, json_t *report)
{
    return kw_get_int(gobj, json_object_get(report, "totals"), "requests", 0, 0) +
           kw_get_int(gobj, json_object_get(report, "errors"), "total", 0, 0);
}

/***************************************************************************
 *  The stored record of a day, or NULL.
 *
 *  A day reported more than once has more than one record under its key,
 *  and the newest is the answer -- unless it is empty and an older one is
 *  not: a rebuild after the logs rotated away stored NO DATA over a real
 *  day until 7.25.17, and the store being append-only, the real day is
 *  still there to be answered.
 ***************************************************************************/
PRIVATE json_t *load_report(hgobj gobj, const char *date)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->tranger || empty_string(date)) {
        return NULL;
    }

    json_t *iterator = tranger2_open_iterator(
        priv->tranger,
        priv->topic_daily,
        date,
        0,          // match_cond
        NULL,       // load_record_callback
        "",         // iterator_id
        gobj_name(gobj),
        NULL,       // data
        0           // extra
    );
    if(!iterator) {
        return NULL;            // the key does not exist
    }

    /*
     *  Every row of the day is read, newest first, because the answer is
     *  not always the last one: it is the newest row WITH data (see above).
     *  A day has one row per run of it, so the page is small. Rows are
     *  addressed by position from the start: `backward` does not turn
     *  from_rowid into a position from the end, (1, 1, TRUE) is the OLDEST
     *  row -- which is how a day reported twice answered for ever with its
     *  first version before 7.25.17.
     */
    size_t rows = tranger2_iterator_size(iterator);
    json_t *record = NULL;

    if(rows > 0) {
        json_t *page = tranger2_iterator_get_page(
            priv->tranger, iterator, 1, (json_int_t)rows, FALSE
        );
        json_t *data = json_object_get(page, "data");
        size_t n = json_array_size(data);
        for(size_t i = n; i > 0; i--) {
            json_t *r = json_array_get(data, i - 1);
            if(report_activity(gobj, r) > 0) {
                record = json_incref(r);
                break;
            }
        }
        if(!record && n > 0) {
            record = json_incref(json_array_get(data, n - 1));   // all empty: the newest
        }
        JSON_DECREF(page)
    }

    tranger2_close_iterator(priv->tranger, iterator);

    /*
     *  A report is published as the kw of EV_REPORT_READY, and a top-level
     *  "gbuffer" of a kw is taken for a pointer. Webstats never writes one:
     *  a record with it is foreign or tampered, and the key goes.
     */
    if(record && json_object_get(record, "gbuffer")) {
        json_object_del(record, "gbuffer");
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_OPERATIONAL,
            "msg",          "%s", "A stored report with a 'gbuffer' key, a binary field name: dropped",
            "date",         "%s", date,
            NULL
        );
    }

    return record;
}

/***************************************************************************
 *  Drop the days older than keep_days.
 *
 *  Compared as strings: an ISO date sorts the same as it reads, which is
 *  the reason the key has that shape.
 ***************************************************************************/
PRIVATE int prune_store(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->tranger) {
        return -1;              // Error already logged where it was opened
    }

    json_int_t keep_days = gobj_read_integer_attr(gobj, "keep_days");
    if(keep_days <= 0) {
        return 0;               // keeping everything is a valid choice
    }

    char oldest[DATE_SIZE];
    /*
     *  Days on the calendar: time(NULL) - keep_days*86400 is an hour off
     *  across every change of hour, and near midnight that is a day (up
     *  to 7.25.20 the oldest day kept moved by one twice a year).
     */
    if(day_before_of(gobj, time(NULL), (int)keep_days, oldest, sizeof(oldest)) < 0) {
        // Error already logged
        return -1;
    }

    json_t *jn_keys = tranger2_list_keys(priv->tranger, priv->topic_daily);

    int dropped = 0;
    size_t idx;
    json_t *jn_key;
    json_array_foreach(jn_keys, idx, jn_key) {
        const char *key = json_string_value(jn_key);
        if(empty_string(key)) {
            continue;
        }
        if(strcmp(key, oldest) < 0) {
            if(tranger2_delete_key(priv->tranger, priv->topic_daily, key) == 0) {
                dropped++;
            }
            // Error already logged
        }
    }
    JSON_DECREF(jn_keys)

    if(dropped > 0) {
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "Dropped days older than keep_days",
            "dropped",      "%d", dropped,
            "oldest",       "%s", oldest,
            NULL
        );
    }

    return 0;
}

/***************************************************************************
 *  The handful of numbers a reader compares from one day to the next.
 ***************************************************************************/
PRIVATE json_t *headline_of(hgobj gobj, json_t *record)
{
    if(!record) {
        return NULL;
    }

    json_t *totals = json_object_get(record, "totals");
    json_t *status = totals? json_object_get(totals, "status") : NULL;
    json_t *probes = json_object_get(record, "probes");
    json_t *errors = json_object_get(record, "errors");
    json_t *summary = json_object_get(record, "latency_summary");
    json_t *visitors = json_object_get(record, "visitors");

    return json_pack("{s:I, s:I, s:I, s:I, s:I, s:I, s:I, s:I, s:I, s:f}",
        "visitors", kw_get_int(gobj, visitors, "count", 0, 0),
        "new_visitors", kw_get_int(gobj, visitors, "new", 0, 0),
        "requests", kw_get_int(gobj, totals, "requests", 0, 0),
        "bytes", kw_get_int(gobj, totals, "bytes", 0, 0),
        "clients", kw_get_int(gobj, totals, "clients", 0, 0),
        "4xx", kw_get_int(gobj, status, "4xx", 0, 0),
        "5xx", kw_get_int(gobj, status, "5xx", 0, 0),
        "probes", kw_get_int(gobj, probes, "requests", 0, 0),
        "errors", kw_get_int(gobj, errors, "total", 0, 0),
        "p95", summary? json_number_value(json_object_get(summary, "p95")) : 0.0
    );
}

/***************************************************************************
 *  The median of a list of numbers.
 ***************************************************************************/
PRIVATE int cmp_doubles(const void *a, const void *b)
{
    double da = *(const double *)a;
    double db = *(const double *)b;

    if(da < db) {
        return -1;
    }
    if(da > db) {
        return 1;
    }

    return 0;
}

PRIVATE double median_of(double *v, size_t n)
{
    if(n == 0) {
        return 0;
    }

    qsort(v, n, sizeof(double), cmp_doubles);

    if(n % 2) {
        return v[n/2];
    }

    return (v[n/2 - 1] + v[n/2]) / 2.0;
}

/***************************************************************************
 *  Put the previous day and the median of the week beside today's numbers.
 *
 *  This is what the store is FOR. A number with nothing to compare it to
 *  carries no information, and a daily mail of bare totals is one nobody
 *  opens twice.
 *
 *  A day with no history says so instead of comparing against zero, which
 *  would read as "everything doubled" on the first morning.
 ***************************************************************************/
PRIVATE void compare_with_history(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    struct tm tm;
    memset(&tm, 0, sizeof(tm));
    if(!strptime(priv->target_date, "%Y-%m-%d", &tm)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Cannot read back the target date",
            "date",         "%s", priv->target_date,
            NULL
        );
        return;
    }
    tm.tm_hour = 12;                // noon, so a DST day cannot shift the date
    tm.tm_isdst = -1;
    time_t target = mktime(&tm);
    if(target == (time_t)-1) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "mktime() FAILED on the target date",
            "date",         "%s", priv->target_date,
            NULL
        );
        return;
    }

    json_t *jn_changed = json_object();

    /*
     *  A median per headline number, not only for a couple of them. The
     *  first mail printed a bare 0 in the "median 7d" column of bytes,
     *  clients, 4xx, 5xx and probes, which reads as "the median is zero"
     *  and not as "this was never computed".
     */
    static const char *keys[] = {
        "visitors", "new_visitors",
        "requests", "bytes", "clients", "4xx", "5xx", "probes", "errors", 0
    };
    double values[10][7];
    double p95[7];
    size_t n = 0;

    for(int back=1; back<=7; back++) {
        char date[DATE_SIZE];
        if(day_before_of(gobj, target, (int)back, date, sizeof(date)) < 0) {
            continue;               // Error already logged
        }

        json_t *record = load_report(gobj, date);
        if(!record) {
            continue;               // a day with no report is not an error
        }

        json_t *headline = headline_of(gobj, record);
        if(back == 1) {
            json_object_set(jn_changed, "previous", headline);
        }

        for(int k=0; keys[k]; k++) {
            values[k][n] = (double)kw_get_int(gobj, headline, keys[k], 0, 0);
        }
        p95[n] = json_number_value(json_object_get(headline, "p95"));
        n++;

        JSON_DECREF(headline)
        JSON_DECREF(record)
    }

    json_object_set_new(jn_changed, "days_of_history", json_integer((json_int_t)n));

    if(n > 0) {
        json_t *jn_median = json_object();
        for(int k=0; keys[k]; k++) {
            json_object_set_new(jn_median, keys[k],
                json_integer((json_int_t)median_of(values[k], n))
            );
        }
        json_object_set_new(jn_median, "p95", json_real(median_of(p95, n)));
        json_object_set_new(jn_changed, "median_7d", jn_median);
    }

    json_object_set_new(jn_changed, "today", headline_of(gobj, priv->jn_report));

    json_object_set_new(priv->jn_report, "changed", jn_changed);
}

/***************************************************************************
 *  The fingerprint of a visitor.
 *
 *  The store keeps 400 days, and a 400-day list of the addresses of the
 *  people who read the site is not something this yuno should be holding.
 *  A fingerprint compares and counts exactly as well as the address does,
 *  and carries none of it forward.
 *
 *  It is NOT a security measure and does not pretend to be: IPv4 is small
 *  enough to walk the whole space against a plain hash. Set `visitor_salt`
 *  when that matters. Changing the salt makes every earlier day look like
 *  strangers, so it is read once and left alone.
 ***************************************************************************/
PRIVATE const char *visitor_key(hgobj gobj, const char *client, char *bf, size_t bfsize)
{
    const char *salt = gobj_read_str_attr(gobj, "visitor_salt");

    uint64_t h = 1469598103934665603ULL;        // FNV-1a offset basis
    for(const char *p = salt; p && *p; p++) {
        h = (h ^ (unsigned char)*p) * 1099511628211ULL;
    }
    for(const char *p = client; p && *p; p++) {
        h = (h ^ (unsigned char)*p) * 1099511628211ULL;
    }

    snprintf(bf, bfsize, "%012llx", (unsigned long long)(h & 0xffffffffffffULL));

    return bf;
}

/***************************************************************************
 *  How many of today's visitors were not here before.
 *
 *  "New" is measured against the fingerprints of the last
 *  `new_visitor_days` days that are stored. A day that is missing from the
 *  store cannot say anybody was there, so its visitors count as new, and
 *  the record says over how many days the answer was computed.
 ***************************************************************************/
PRIVATE void count_new_visitors(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_visitors_block = kw_get_dict(gobj, priv->jn_report, "visitors", 0, KW_REQUIRED);
    json_t *jn_keys = kw_get_list(gobj, priv->jn_report, "visitor_keys", 0, KW_REQUIRED);

    if(json_array_size(jn_keys) == 0) {
        json_object_set_new(jn_visitors_block, "new", json_integer(0));
        json_object_set_new(jn_visitors_block, "returning", json_integer(0));
        json_object_set_new(jn_visitors_block, "compared_days", json_integer(0));
        return;
    }

    struct tm tm;
    memset(&tm, 0, sizeof(tm));
    if(!strptime(priv->target_date, "%Y-%m-%d", &tm)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Cannot read back the target date",
            "date",         "%s", priv->target_date,
            NULL
        );
        return;
    }
    tm.tm_hour = 12;
    tm.tm_isdst = -1;
    time_t target = mktime(&tm);
    if(target == (time_t)-1) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "mktime() FAILED on the target date",
            "date",         "%s", priv->target_date,
            NULL
        );
        return;
    }

    json_int_t window = gobj_read_integer_attr(gobj, "new_visitor_days");
    if(window <= 0) {
        window = 30;
    }

    json_t *jn_seen = json_object();
    json_int_t compared = 0;

    for(json_int_t back=1; back<=window; back++) {
        char date[DATE_SIZE];
        if(day_before_of(gobj, target, (int)back, date, sizeof(date)) < 0) {
            continue;               // Error already logged
        }

        json_t *record = load_report(gobj, date);
        if(!record) {
            continue;               // a day with no report is not an error
        }
        compared++;

        size_t idx;
        json_t *jn_key;
        json_array_foreach(json_object_get(record, "visitor_keys"), idx, jn_key) {
            const char *key = json_string_value(jn_key);
            if(!empty_string(key)) {
                json_object_set_new(jn_seen, key, json_true());
            }
        }
        JSON_DECREF(record)
    }

    json_int_t fresh = 0;
    size_t idx;
    json_t *jn_key;
    json_array_foreach(jn_keys, idx, jn_key) {
        if(!json_object_get(jn_seen, json_string_value(jn_key))) {
            fresh++;
        }
    }
    JSON_DECREF(jn_seen)

    json_object_set_new(jn_visitors_block, "new", json_integer(fresh));
    json_object_set_new(jn_visitors_block, "returning",
        json_integer((json_int_t)json_array_size(jn_keys) - fresh)
    );
    json_object_set_new(jn_visitors_block, "compared_days", json_integer(compared));
}

/***************************************************************************
 *  Fold the counter maps of the run into the record.
 *
 *  Only the top of each map goes in. The maps themselves are dropped at
 *  the end of the run (complete_run()): what a day of traffic holds does
 *  not belong in a mail, and the rotated files are still there for anyone
 *  who wants the detail.
 ***************************************************************************/
PRIVATE void close_report(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->jn_report) {
        return;
    }

    json_t *jn_totals = kw_get_dict(gobj, priv->jn_report, "totals", 0, KW_REQUIRED);
    json_object_set_new(jn_totals, "clients",
        json_integer((json_int_t)json_object_size(priv->jn_clients))
    );

    /*
     *  Visitors. `full_page` are the ones that fetched enough pieces to
     *  have drawn a whole page, not just one stray script.
     */
    json_int_t full_page = 0;
    const char *vkey;
    json_t *jn_vcount;
    json_object_foreach(priv->jn_visitors, vkey, jn_vcount) {
        if(json_integer_value(jn_vcount) >= 5) {
            full_page++;
        }
    }

    json_t *jn_visitors_block = kw_get_dict(gobj, priv->jn_report, "visitors", 0, KW_REQUIRED);
    json_object_set_new(jn_visitors_block, "count",
        json_integer((json_int_t)json_object_size(priv->jn_visitors))
    );
    json_object_set_new(jn_visitors_block, "full_page", json_integer(full_page));

    json_t *jn_keys = json_array();
    json_object_foreach(priv->jn_visitors, vkey, jn_vcount) {
        char key[32];
        json_array_append_new(jn_keys, json_string(visitor_key(gobj, vkey, key, sizeof(key))));
    }
    json_object_set_new(priv->jn_report, "visitor_keys", sorted_strings(jn_keys));

    /*
     *  Asked at the END of the run, when both files have just been read:
     *  the answer is about the state of the logs right now, not about the
     *  day being reported.
     */
    json_object_set_new(priv->jn_report, "stalled_rotations", check_log_rotation(gobj));

    json_t *jn_top = kw_get_dict(gobj, priv->jn_report, "top", 0, KW_REQUIRED);
    json_object_set_new(jn_top, "paths", top_of(priv->jn_paths, priv->top_n, NULL));
    json_object_set_new(jn_top, "not_found", top_of(priv->jn_not_found, priv->top_n, NULL));
    json_object_set_new(jn_top, "referrers", top_of(priv->jn_referrers, priv->top_n, NULL));
    json_object_set_new(jn_top, "agents", top_of(priv->jn_agents, priv->top_n, NULL));
    json_object_set_new(jn_top, "clients", top_of(priv->jn_clients, priv->top_n, NULL));

    json_t *jn_probes = kw_get_dict(gobj, priv->jn_report, "probes", 0, KW_REQUIRED);
    json_object_set_new(jn_probes, "clients",
        json_integer((json_int_t)json_object_size(priv->jn_probe_clients))
    );
    json_object_set_new(jn_probes, "top_patterns",
        top_of(priv->jn_probe_patterns, priv->top_n, NULL)
    );
    json_object_set_new(jn_probes, "top_clients",
        top_of(priv->jn_probe_clients, priv->top_n, NULL)
    );

    json_t *jn_own_yunos = kw_get_dict(gobj, priv->jn_report, "own_yunos", 0, KW_REQUIRED);
    json_object_set_new(jn_own_yunos, "clients",
        json_integer((json_int_t)json_object_size(priv->jn_own_yunos))
    );
    json_object_set_new(jn_own_yunos, "top_clients",
        top_of(priv->jn_own_yunos, priv->top_n, NULL)
    );

    /*
     *  Per vhost: the busiest top_n, with the percentiles read off each
     *  histogram, and the rest added up in other_vhosts, so the figures of
     *  the day still add up. A name is the Host header, so anybody can
     *  invent one, and the record is kept for keep_days and read again by
     *  every run: up to 7.32.13 it held every name.
     */
    json_t *jn_by_vhost = json_object();
    json_t *jn_ranked = top_of(priv->jn_vhosts, priv->top_n, "requests");
    size_t idx;
    json_t *jn_row;
    json_array_foreach(jn_ranked, idx, jn_row) {
        const char *host = kw_get_str(gobj, jn_row, "key", "", 0);
        json_t *jn_vhost = json_object_get(priv->jn_vhosts, host);
        if(!jn_vhost) {
            continue;
        }
        json_t *jn_latency = json_object_get(jn_vhost, "latency");
        json_object_set_new(jn_vhost, "latency_summary", latency_percentiles(jn_latency));

        json_t *jn_vv = json_object_get(jn_vhost, "__visitors__");
        json_object_set_new(jn_vhost, "visitors",
            json_integer((json_int_t)json_object_size(jn_vv))
        );
        json_object_del(jn_vhost, "__visitors__");      // the set was working state

        json_object_set(jn_by_vhost, host, jn_vhost);
    }
    JSON_DECREF(jn_ranked)

    /*
     *  other_vhosts already holds the requests of the names past
     *  max_vhosts (accumulate_access_line()): the names beyond top_n add
     *  to it.
     */
    json_t *jn_other = kw_get_dict(gobj, priv->jn_report, "other_vhosts", 0, KW_REQUIRED);
    json_t *jn_other_status = kw_get_dict(gobj, jn_other, "status", 0, KW_REQUIRED);
    const char *host;
    json_t *jn_vhost;
    json_object_foreach(priv->jn_vhosts, host, jn_vhost) {
        if(json_object_get(jn_by_vhost, host)) {
            continue;
        }
        add_to_int(gobj, jn_other, "names", 1);
        add_to_int(gobj, jn_other, "requests", json_integer_value(json_object_get(jn_vhost, "requests")));
        add_to_int(gobj, jn_other, "bytes", json_integer_value(json_object_get(jn_vhost, "bytes")));
        const char *klass;
        json_t *jn_count;
        json_object_foreach(json_object_get(jn_vhost, "status"), klass, jn_count) {
            add_to_int(gobj, jn_other_status, klass, json_integer_value(jn_count));
        }
    }
    json_object_set_new(priv->jn_report, "by_vhost", jn_by_vhost);

    json_object_set_new(priv->jn_report, "latency_summary",
        latency_percentiles(kw_get_dict(gobj, priv->jn_report, "latency", 0, KW_REQUIRED))
    );

    /*
     *  Error signatures, most seen first. The sample is one whole line, so
     *  the reader sees the real thing and not only the shape of it.
     */
    jn_ranked = top_of(priv->jn_signatures, priv->top_n, "count");

    json_t *jn_by_signature = json_array();
    json_array_foreach(jn_ranked, idx, jn_row) {
        const char *key = kw_get_str(gobj, jn_row, "key", "", 0);
        json_t *jn_detail = json_object_get(priv->jn_signatures, key);
        if(!jn_detail) {
            continue;
        }
        json_array_append_new(jn_by_signature, json_pack("{s:s, s:I, s:s, s:s, s:s}",
            "signature", key,
            "count", kw_get_int(gobj, jn_detail, "count", 0, 0),
            "first", kw_get_str(gobj, jn_detail, "first", "", 0),
            "last", kw_get_str(gobj, jn_detail, "last", "", 0),
            "sample", kw_get_str(gobj, jn_detail, "sample", "", 0)
        ));
    }
    JSON_DECREF(jn_ranked)

    json_t *jn_errors = kw_get_dict(gobj, priv->jn_report, "errors", 0, KW_REQUIRED);
    json_object_set_new(jn_errors, "distinct",
        json_integer((json_int_t)json_object_size(priv->jn_signatures))
    );
    json_object_set_new(jn_errors, "by_signature", jn_by_signature);
}

/***************************************************************************
 *  A ban that fail2ban counted and did not apply. The `Ban` line is written
 *  before the actions run, so it is there also when the command of an action
 *  fails (`nft` not installed). What says so is an ERROR of the same log,
 *  one for each action that fails:
 *
 *    2026-12-27 03:51:54,618 fail2ban.actions [723]: ERROR   Failed to execute
 *        ban jail 'sshd' action 'nftables' info 'ActionInfo({'ip':
 *        '192.0.2.9', 'family': 'inet4', ...})': Error starting action ...
 *
 *  Return TRUE when the line is one of them.
 ***************************************************************************/
PRIVATE BOOL accumulate_failed_ban(hgobj gobj, const char *line)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *failed = "Failed to execute ban jail '";
    const char *p = strstr(line, " ERROR ");
    if(!p) {
        return FALSE;
    }
    p += strlen(" ERROR ");
    while(*p == ' ') {
        p++;
    }
    if(strncmp(p, failed, strlen(failed)) != 0) {
        return FALSE;   // another error: the ones of the command, a jail that is not there...
    }
    p += strlen(failed);

    const char *middle = "' action '";
    const char *jail_end = strstr(p, middle);
    const char *action_ = jail_end? jail_end + strlen(middle) : NULL;
    const char *action_end = action_? strchr(action_, '\'') : NULL;
    if(!action_end) {
        priv->cur_unparsed++;
        if(gobj_trace_level(gobj) & TRACE_PARSE) {
            gobj_trace_msg(gobj, "webstats: unparsed fail2ban line: %s", line);
        }
        return TRUE;
    }

    char jail[NAME_MAX];
    char action[NAME_MAX];
    copy_slice(jail, sizeof(jail), p, (size_t)(jail_end - p));
    copy_slice(action, sizeof(action), action_, (size_t)(action_end - action_));

    json_t *jn_actions = json_object_get(priv->jn_jail_failed, jail);
    if(!jn_actions) {
        jn_actions = json_object();
        if(set_new_key(gobj, priv->jn_jail_failed, jail, jn_actions, "failed_bans") < 0) {
            return TRUE;    // Error already logged, and the value is freed
        }
    }
    add_to_int(gobj, jn_actions, action, 1);

    /*
     *  The client, for its row. A line with no address is counted all the same.
     */
    const char *key = "'ip': '";
    const char *ip_ = strstr(action_end, key);
    size_t ln = ip_? strcspn(ip_ + strlen(key), "'") : 0;
    char ip[INET6_ADDRSTRLEN + 1];
    if(ln > 0 && ln < sizeof(ip)) {
        copy_slice(ip, sizeof(ip), ip_ + strlen(key), ln);
        if(!json_object_get(priv->jn_failed_bans, ip) &&
                json_object_size(priv->jn_failed_bans) >= (size_t)priv->max_distinct_keys) {
            note_truncated(gobj, "failed_bans");
        } else {
            add_to_int(gobj, priv->jn_failed_bans, ip, 1);
        }
    }

    return TRUE;
}

/***************************************************************************
 *  One line of fail2ban's log of the day. Only the bans count, and the ones
 *  that fail2ban did not apply (accumulate_failed_ban()):
 *
 *    2026-09-21 05:46:26,740 fail2ban.actions  [837]: NOTICE  [yuneta-nginx-probe] Ban 35.205.254.119
 *    2026-09-21 05:46:26,801 fail2ban.observer [837]: NOTICE  [yuneta-nginx-probe] Increase Ban
 *        35.205.254.119 (3 # 4d 00:00:00 -> 2026-09-25 05:46:26)
 *
 *  `Restore Ban` is a ban put back when fail2ban restarts, not a new one,
 *  and `Unban` is the end of one: neither counts. `Increase Ban` is written
 *  by bantime.increment and says which ban of the address this is and how
 *  long it lasts, which is the number that shows a scanner coming back.
 ***************************************************************************/
PRIVATE int accumulate_fail2ban_line(hgobj gobj, const char *line)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(accumulate_failed_ban(gobj, line)) {
        return 0;
    }

    const char *p = strstr(line, " NOTICE ");
    if(!p) {
        return 0;       // INFO and DEBUG lines: what the filters found, not what was banned
    }
    p = strchr(p, '[');
    const char *jail_end = p? strchr(p, ']') : NULL;
    if(!p || !jail_end) {
        return 0;       // a notice of the server, not of a jail
    }

    char jail[NAME_MAX];
    copy_slice(jail, sizeof(jail), p + 1, (size_t)(jail_end - p - 1));

    const char *what = jail_end + 1;
    while(*what == ' ') {
        what++;
    }

    BOOL increase = FALSE;
    if(strncmp(what, "Ban ", 4) == 0) {
        what += 4;
    } else if(strncmp(what, "Increase Ban ", 13) == 0) {
        what += 13;
        increase = TRUE;
    } else {
        return 0;       // Unban, Restore Ban, and the rest
    }

    char ip[INET6_ADDRSTRLEN + 1];
    size_t ln = strcspn(what, " \t\r\n");
    if(ln == 0 || ln >= sizeof(ip)) {
        priv->cur_unparsed++;
        if(gobj_trace_level(gobj) & TRACE_PARSE) {
            gobj_trace_msg(gobj, "webstats: unparsed fail2ban line: %s", line);
        }
        return -1;
    }
    snprintf(ip, sizeof(ip), "%.*s", (int)ln, what);

    json_t *jn_ban = json_object_get(priv->jn_bans, ip);
    if(!jn_ban) {
        if(json_object_size(priv->jn_bans) >= (size_t)priv->max_distinct_keys) {
            note_truncated(gobj, "bans");
            return 0;
        }
        char at[6] = "";
        if(strlen(line) > 16) {
            snprintf(at, sizeof(at), "%.*s", utf8_prefix_len(line + 11, 5), line + 11);
        }
        jn_ban = json_pack("{s:I, s:s, s:[]}",
            "bans", (json_int_t)0,
            "at", at,
            "jails"
        );
        if(set_new_key(gobj, priv->jn_bans, ip, jn_ban, "bans") < 0) {
            return -1;      // Error already logged, and the value is freed
        }
    }

    if(increase) {
        const char *open = strchr(what + ln, '(');
        if(open) {
            char *end = NULL;
            long number = strtol(open + 1, &end, 10);
            if(end && end != open + 1 && number > 0) {
                json_object_set_new(jn_ban, "ban_number", json_integer(number));
            }
            const char *hash = strstr(open, "# ");
            const char *arrow = hash? strstr(hash, " -> ") : NULL;
            if(hash && arrow) {
                json_object_set_new(jn_ban, "ban_time",
                    json_stringn(hash + 2, (size_t)(arrow - hash - 2))
                );
            }
        }
        return 0;
    }

    add_to_int(gobj, jn_ban, "bans", 1);

    json_t *jn_jails = json_object_get(jn_ban, "jails");
    BOOL listed = FALSE;
    size_t idx;
    json_t *jn_jail;
    json_array_foreach(jn_jails, idx, jn_jail) {
        if(strcmp(json_string_value(jn_jail), jail) == 0) {
            listed = TRUE;
            break;
        }
    }
    if(!listed) {
        json_array_append_new(jn_jails, json_string(jail));
    }

    add_to_int(gobj, priv->jn_jail_bans, jail, 1);

    return 0;
}

/***************************************************************************
 *  Say on each row of clients whether fail2ban banned it that day, and in
 *  the record what fail2ban did.
 *
 *  A row says `"banned": false` only when the log WAS read. When it was
 *  not, the rows say nothing and the record says why: "not banned" and
 *  "could not look" must not print the same.
 ***************************************************************************/
PRIVATE void apply_fail2ban(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->jn_report) {
        return;
    }

    if(empty_string(gobj_read_str_attr(gobj, "fail2ban_log_path"))) {
        json_object_set_new(priv->jn_report, "fail2ban", json_pack("{s:b}", "enabled", 0));
        return;
    }

    BOOL read = priv->fail2ban_read && !priv->jn_fail2ban_error;

    json_int_t total = 0;
    const char *jail;
    json_t *jn_count;
    json_object_foreach(priv->jn_jail_bans, jail, jn_count) {
        total += json_integer_value(jn_count);
    }

    json_int_t failed = 0;
    json_t *jn_actions;
    json_object_foreach(priv->jn_jail_failed, jail, jn_actions) {
        const char *action;
        json_object_foreach(jn_actions, action, jn_count) {
            failed += json_integer_value(jn_count);
        }
    }

    json_t *jn_block = json_pack("{s:b, s:b, s:I, s:I, s:O, s:I, s:O}",
        "enabled", 1,
        "read", read,
        "bans", total,
        "banned_clients", (json_int_t)json_object_size(priv->jn_bans),
        "by_jail", priv->jn_jail_bans,
        "failed", failed,
        "failed_by_jail", priv->jn_jail_failed
    );
    if(priv->jn_fail2ban_error) {
        json_object_set(jn_block, "error", priv->jn_fail2ban_error);
    }
    json_object_set_new(priv->jn_report, "fail2ban", jn_block);

    if(!read) {
        return;
    }

    const char *ip;
    json_object_foreach(priv->jn_failed_bans, ip, jn_count) {
        json_t *jn_ban = json_object_get(priv->jn_bans, ip);
        if(jn_ban) {
            json_object_set(jn_ban, "failed", jn_count);
        }
    }

    json_t *jn_tables[] = {
        json_object_get(json_object_get(priv->jn_report, "top"), "clients"),
        json_object_get(json_object_get(priv->jn_report, "probes"), "top_clients"),
        0
    };
    for(int t=0; jn_tables[t]; t++) {
        size_t idx;
        json_t *jn_row;
        json_array_foreach(jn_tables[t], idx, jn_row) {
            json_t *jn_ban = json_object_get(priv->jn_bans,
                str_or_empty(json_object_get(jn_row, "key"))
            );
            if(jn_ban) {
                json_object_set(jn_row, "banned", jn_ban);
            } else {
                json_object_set_new(jn_row, "banned", json_false());
            }
        }
    }
}

/***************************************************************************
 *  The addresses of the interfaces of this node, as the keys of a dict, in
 *  the form inet_ntop() writes. Asked at each run, so a changed address
 *  needs no restart.
 ***************************************************************************/
PRIVATE json_t *get_node_addresses(hgobj gobj)
{
    json_t *jn_addresses = json_object();

    struct ifaddrs *ifaddr;
    if(getifaddrs(&ifaddr) < 0) {
        int err = errno;    // the log may change errno
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "getifaddrs() FAILED, the addresses of the node count as clients",
            "errno",        "%d", err,
            "serrno",       "%s", strerror(err),
            NULL
        );
        return jn_addresses;
    }

    for(struct ifaddrs *ifa = ifaddr; ifa; ifa = ifa->ifa_next) {
        if(!ifa->ifa_addr) {
            continue;       // an interface with no address
        }
        const void *addr = NULL;
        if(ifa->ifa_addr->sa_family == AF_INET) {
            addr = &((struct sockaddr_in *)ifa->ifa_addr)->sin_addr;
        } else if(ifa->ifa_addr->sa_family == AF_INET6) {
            addr = &((struct sockaddr_in6 *)ifa->ifa_addr)->sin6_addr;
        } else {
            continue;       // AF_PACKET: no address of a client
        }
        char ip[INET6_ADDRSTRLEN];
        if(inet_ntop(ifa->ifa_addr->sa_family, addr, ip, sizeof(ip))) {
            json_object_set_new(jn_addresses, ip, json_true());
        }
    }
    freeifaddrs(ifaddr);

    return jn_addresses;
}

/***************************************************************************
 *  Is `client` an address of ours: of this node, loopback or link-local, of
 *  a private network (private_is_internal), or of internal_networks.
 ***************************************************************************/
PRIVATE BOOL is_internal_address(hgobj gobj, const char *client)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(json_object_get(priv->jn_node_addresses, client)) {
        return TRUE;
    }

    if(is_local_address(client)) {
        return TRUE;
    }

    unsigned char a[16];
    BOOL is_address = inet_pton(AF_INET, client, a) == 1 || inet_pton(AF_INET6, client, a) == 1;
    if(is_address && !is_public_address(client) && gobj_read_bool_attr(gobj, "private_is_internal")) {
        return TRUE;
    }

    size_t idx;
    json_t *jn_prefix;
    json_array_foreach(gobj_read_json_attr(gobj, "internal_networks"), idx, jn_prefix) {
        const char *prefix = json_string_value(jn_prefix);
        if(!empty_string(prefix) && strncmp(client, prefix, strlen(prefix))==0) {
            return TRUE;
        }
    }

    return FALSE;
}

/***************************************************************************
 *  Is it the user agent of a yuno: "yuneta-<version>", as C_PROT_HTTP_CL
 *  and C_WEBSOCKET write it.
 ***************************************************************************/
PRIVATE BOOL is_yuno_agent(const char *agent, size_t len)
{
    const char *mark = "yuneta-";
    size_t mark_len = strlen(mark);

    return agent && len > mark_len &&
        strncmp(agent, mark, mark_len) == 0 &&
        isdigit((unsigned char)agent[mark_len]);
}

/***************************************************************************
 *  Loopback or link-local: never a person on another machine.
 ***************************************************************************/
PRIVATE BOOL is_local_address(const char *ip)
{
    unsigned char a[16];

    if(inet_pton(AF_INET, ip, a) == 1) {
        return a[0] == 127 || (a[0] == 169 && a[1] == 254);
    }
    if(inet_pton(AF_INET6, ip, a) == 1) {
        return strcmp(ip, "::1") == 0 || (a[0] == 0xfe && (a[1] & 0xc0) == 0x80);
    }
    return FALSE;
}

/***************************************************************************
 *  Is `ip` an address worth asking the registries about.
 *
 *  A private, loopback or link-local address belongs to no registry. This
 *  is also what keeps the key out of the URL as anything but an address:
 *  the key comes from the log, and the log is written by whoever made the
 *  request.
 ***************************************************************************/
PRIVATE BOOL is_public_address(const char *ip)
{
    unsigned char a[16];

    if(empty_string(ip)) {
        return FALSE;
    }

    if(inet_pton(AF_INET, ip, a) == 1) {
        if(a[0] == 0 || a[0] == 10 || a[0] == 127) {
            return FALSE;
        }
        if(a[0] == 172 && (a[1] & 0xf0) == 16) {
            return FALSE;
        }
        if(a[0] == 192 && a[1] == 168) {
            return FALSE;
        }
        if(a[0] == 169 && a[1] == 254) {
            return FALSE;
        }
        if(a[0] == 100 && (a[1] & 0xc0) == 64) {
            return FALSE;       // carrier-grade NAT
        }
        return TRUE;
    }

    if(inet_pton(AF_INET6, ip, a) == 1) {
        static const unsigned char zero[15] = {0};
        if(memcmp(a, zero, 15) == 0 && (a[15] == 0 || a[15] == 1)) {
            return FALSE;       // unspecified, loopback
        }
        if((a[0] & 0xfe) == 0xfc) {
            return FALSE;       // unique local
        }
        if(a[0] == 0xfe && (a[1] & 0xc0) == 0x80) {
            return FALSE;       // link local
        }
        return TRUE;
    }

    return FALSE;
}

/***************************************************************************
 *  The string value of a json, or "" -- quiet on a missing key or a null,
 *  which RDAP answers use freely.
 ***************************************************************************/
PRIVATE const char *str_or_empty(json_t *jn)
{
    const char *s = json_string_value(jn);
    return s? s : "";
}

/***************************************************************************
 *  The item `name` of the vCard of an RDAP entity: ["fn", {}, "text", "X"]
 ***************************************************************************/
PRIVATE json_t *vcard_item(json_t *jn_entity, const char *name)
{
    json_t *jn_items = json_array_get(json_object_get(jn_entity, "vcardArray"), 1);

    size_t idx;
    json_t *jn_item;
    json_array_foreach(jn_items, idx, jn_item) {
        if(strcmp(str_or_empty(json_array_get(jn_item, 0)), name) == 0) {
            return jn_item;
        }
    }
    return NULL;
}

/***************************************************************************
 *  The entity that owns the network.
 *
 *  RIPE and APNIC list the organisation AND its maintainer objects as
 *  registrant. The organisation (handle ORG-...) is the one that carries the
 *  company name; a maintainer (...-MNT) carries only its own handle again.
 ***************************************************************************/
PRIVATE json_t *registrant_of(json_t *jn_rdap)
{
    json_t *jn_first = NULL;

    size_t idx;
    json_t *jn_entity;
    json_array_foreach(json_object_get(jn_rdap, "entities"), idx, jn_entity) {
        BOOL registrant = FALSE;
        size_t r;
        json_t *jn_role;
        json_array_foreach(json_object_get(jn_entity, "roles"), r, jn_role) {
            if(strcmp(str_or_empty(jn_role), "registrant") == 0) {
                registrant = TRUE;
                break;
            }
        }
        if(!registrant) {
            continue;
        }

        const char *handle = str_or_empty(json_object_get(jn_entity, "handle"));
        if(strncmp(handle, "ORG-", 4) == 0) {
            return jn_entity;
        }
        size_t ln = strlen(handle);
        BOOL maintainer = ln > 4 && strcmp(handle + ln - 4, "-MNT") == 0;
        if(!jn_first && !maintainer) {
            jn_first = jn_entity;
        }
    }

    return jn_first;
}

/***************************************************************************
 *  What the report keeps of an RDAP answer about a network.
 *
 *  The country is the network's own when the registry gives one (RIPE,
 *  APNIC, AFRINIC). ARIN and LACNIC leave it null and put it in the
 *  registrant's address instead: the country field of the structured
 *  address, or else the last line of its label, which ARIN writes as a name
 *  ("United States") and not as a code.
 ***************************************************************************/
PRIVATE json_t *whois_of_rdap(json_t *jn_rdap, const char *source)
{
    /*
     *  The strings of the answer are cut between two characters: one cut
     *  inside a character is no UTF-8, json_pack() refuses it, and up to
     *  7.32.13 the row lost its answer with no word.
     */
    char country[NAME_MAX];
    const char *text = str_or_empty(json_object_get(jn_rdap, "country"));
    snprintf(country, sizeof(country), "%.*s", utf8_prefix_len(text, NAME_MAX-1), text);

    const char *org = "";
    json_t *jn_registrant = registrant_of(jn_rdap);
    if(jn_registrant) {
        org = str_or_empty(json_array_get(vcard_item(jn_registrant, "fn"), 3));

        if(empty_string(country)) {
            json_t *jn_adr = vcard_item(jn_registrant, "adr");
            text = str_or_empty(json_array_get(json_array_get(jn_adr, 3), 6));
            snprintf(country, sizeof(country), "%.*s", utf8_prefix_len(text, NAME_MAX-1), text);
            if(empty_string(country)) {
                const char *label = str_or_empty(
                    json_object_get(json_array_get(jn_adr, 1), "label")
                );
                const char *last = strrchr(label, '\n');
                text = last? last+1 : "";
                snprintf(country, sizeof(country), "%.*s", utf8_prefix_len(text, NAME_MAX-1), text);
            }
        }
    }

    char range[2*NAME_MAX];
    const char *start = str_or_empty(json_object_get(jn_rdap, "startAddress"));
    const char *end = str_or_empty(json_object_get(jn_rdap, "endAddress"));
    if(!empty_string(start) && !empty_string(end)) {
        snprintf(range, sizeof(range), "%.*s - %.*s",
            utf8_prefix_len(start, NAME_MAX-2), start,
            utf8_prefix_len(end, NAME_MAX-2), end
        );
    } else {
        text = str_or_empty(json_object_get(jn_rdap, "handle"));
        snprintf(range, sizeof(range), "%.*s", utf8_prefix_len(text, 2*NAME_MAX-1), text);
    }

    return json_pack("{s:s, s:s, s:s, s:s, s:s, s:I}",
        "country", country,
        "org", org,
        "net", str_or_empty(json_object_get(jn_rdap, "name")),
        "range", range,
        "source", source,
        "looked_up_at", (json_int_t)time(NULL)
    );
}

/***************************************************************************
 *  The addresses to name: the first `whois_rows` of the two tables of
 *  clients, once each, public only. In the order of the tables, so the
 *  busiest are asked first.
 ***************************************************************************/
PRIVATE json_t *whois_candidates(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_int_t rows = gobj_read_integer_attr(gobj, "whois_rows");
    json_t *jn_tables[] = {
        json_object_get(json_object_get(priv->jn_report, "top"), "clients"),
        json_object_get(json_object_get(priv->jn_report, "probes"), "top_clients"),
        0
    };

    json_t *jn_seen = json_object();
    json_t *jn_ips = json_array();
    for(int t=0; jn_tables[t]; t++) {
        size_t idx;
        json_t *jn_row;
        json_array_foreach(jn_tables[t], idx, jn_row) {
            if((json_int_t)idx >= rows) {
                break;
            }
            const char *ip = str_or_empty(json_object_get(jn_row, "key"));
            if(!is_public_address(ip) || json_object_get(jn_seen, ip)) {
                continue;
            }
            json_object_set_new(jn_seen, ip, json_true());
            json_array_append_new(jn_ips, json_string(ip));
        }
    }
    JSON_DECREF(jn_seen)

    return jn_ips;
}

/***************************************************************************
 *  The answers still fresh in the stored days: address -> whois.
 *
 *  The stored records ARE the cache. They already hold the top clients of
 *  every day with what was learned about them, so a second store would only
 *  repeat them. The same day is read too: a day reported again finds its
 *  own first run. The newest answer wins, and a failure is never taken --
 *  it is asked again.
 ***************************************************************************/
PRIVATE json_t *whois_cache_from_history(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_cache = json_object();

    json_int_t days = gobj_read_integer_attr(gobj, "whois_cache_days");
    if(days <= 0) {
        return jn_cache;
    }
    /*
     *  An answer is fresh for `days` calendar days, to the same time of
     *  day: time(NULL) - days*86400 is an hour off across a change of hour.
     */
    json_int_t oldest = (json_int_t)moment_days_before(gobj, time(NULL), (int)days);
    if(oldest < 0) {
        return jn_cache;    // Error already logged
    }

    struct tm tm;
    memset(&tm, 0, sizeof(tm));
    if(!strptime(priv->target_date, "%Y-%m-%d", &tm)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Cannot read back the target date",
            "date",         "%s", priv->target_date,
            NULL
        );
        return jn_cache;
    }
    tm.tm_hour = 12;                // noon, so a DST day cannot shift the date
    tm.tm_isdst = -1;
    time_t target = mktime(&tm);
    if(target == (time_t)-1) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "mktime() FAILED on the target date",
            "date",         "%s", priv->target_date,
            NULL
        );
        return jn_cache;
    }

    for(json_int_t back=0; back<=days; back++) {
        char date[DATE_SIZE];
        if(day_before_of(gobj, target, (int)back, date, sizeof(date)) < 0) {
            continue;               // Error already logged
        }

        json_t *record = load_report(gobj, date);
        if(!record) {
            continue;               // a day with no report is not an error
        }

        json_t *jn_tables[] = {
            json_object_get(json_object_get(record, "top"), "clients"),
            json_object_get(json_object_get(record, "probes"), "top_clients"),
            0
        };
        for(int t=0; jn_tables[t]; t++) {
            size_t idx;
            json_t *jn_row;
            json_array_foreach(jn_tables[t], idx, jn_row) {
                json_t *jn_whois = json_object_get(jn_row, "whois");
                const char *ip = str_or_empty(json_object_get(jn_row, "key"));
                if(!json_is_object(jn_whois) || empty_string(ip)) {
                    continue;
                }
                if(json_object_get(jn_whois, "error")) {
                    continue;
                }
                if(json_integer_value(json_object_get(jn_whois, "looked_up_at")) < oldest) {
                    continue;
                }
                if(!json_object_get(jn_cache, ip)) {
                    json_object_set(jn_cache, ip, jn_whois);
                }
            }
        }
        JSON_DECREF(record)
    }

    return jn_cache;
}

/***************************************************************************
 *  Take what the cache knows and queue the rest.
 *  Return the number of lookups queued: 0 means the run can complete now.
 ***************************************************************************/
PRIVATE int start_lookups(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    JSON_DECREF(priv->jn_whois)
    JSON_DECREF(priv->jn_whois_pending)
    priv->jn_whois = json_object();
    priv->jn_whois_pending = json_array();
    priv->whois_cached = 0;
    priv->whois_looked_up = 0;
    priv->whois_failed = 0;
    priv->whois_url[0] = 0;

    if(!gobj_read_bool_attr(gobj, "whois_enabled")) {
        return 0;
    }

    json_t *jn_ips = whois_candidates(gobj);
    if(json_array_size(jn_ips) == 0) {
        JSON_DECREF(jn_ips)
        return 0;
    }

    json_t *jn_cache = whois_cache_from_history(gobj);

    size_t idx;
    json_t *jn_ip;
    json_array_foreach(jn_ips, idx, jn_ip) {
        const char *ip = json_string_value(jn_ip);
        json_t *jn_cached = json_object_get(jn_cache, ip);
        if(jn_cached) {
            json_object_set(priv->jn_whois, ip, jn_cached);
            priv->whois_cached++;
        } else {
            json_array_append(priv->jn_whois_pending, jn_ip);
        }
    }
    JSON_DECREF(jn_cache)
    JSON_DECREF(jn_ips)

    size_t pending = json_array_size(priv->jn_whois_pending);
    if(pending == 0) {
        return 0;
    }

    gobj_change_state(gobj, ST_LOOKING_UP);
    gobj_post_event(gobj, EV_NEXT_LOOKUP, 0, gobj);

    return (int)pending;
}

/***************************************************************************
 *  A client for whois_url, which is the address to ask for the first
 *  address of the queue: the configured service, or where it redirected.
 ***************************************************************************/
PRIVATE int open_whois_client(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char schema[32], host[NAME_MAX], port[32], path[PATH_MAX], query[PATH_MAX];
    if(parse_url(gobj, priv->whois_url,
            schema, sizeof(schema),
            host, sizeof(host),
            port, sizeof(port),
            path, sizeof(path),
            query, sizeof(query),
            FALSE) < 0) {
        // Error already logged
        return -1;
    }
    if(strcmp(schema, "https") != 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "The RDAP url is not https, refused",
            "url",          "%s", priv->whois_url,
            NULL
        );
        return -1;
    }

    char base[PATH_MAX];
    if(empty_string(port)) {
        snprintf(base, sizeof(base), "%s://%s", schema, host);
    } else {
        snprintf(base, sizeof(base), "%s://%s:%s", schema, host, port);
    }
    int ln = snprintf(priv->whois_resource, sizeof(priv->whois_resource), "%s%s%s",
        empty_string(path)? "/" : path,
        empty_string(query)? "" : "?",
        query
    );
    if(ln < 0 || (size_t)ln >= sizeof(priv->whois_resource)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "The RDAP url is too long",
            "url",          "%s", priv->whois_url,
            NULL
        );
        return -1;
    }

    /*
     *  CHILD: the client publishes EV_ON_OPEN/EV_ON_MESSAGE/EV_ON_CLOSE to
     *  this gobj. Its C_TCP is built here and not by the client, so this
     *  gobj can subscribe to the EV_STOPPED that says the socket is closed
     *  and the pair can be destroyed.
     */
    priv->gobj_http = gobj_create("whois", C_PROT_HTTP_CL,
        json_pack("{s:s}", "url", base),
        gobj
    );
    if(!priv->gobj_http) {
        // Error already logged
        return -1;
    }
    priv->gobj_http_tcp = gobj_create_pure_child("whois", C_TCP,
        json_pack("{s:s, s:O}",
            "url", base,
            "crypto", gobj_read_json_attr(priv->gobj_http, "crypto")    // verify the server
        ),
        priv->gobj_http
    );
    if(!priv->gobj_http_tcp) {
        // Error already logged
        EXEC_AND_RESET(gobj_destroy, priv->gobj_http)
        return -1;
    }
    gobj_set_bottom_gobj(priv->gobj_http, priv->gobj_http_tcp);
    gobj_subscribe_event(priv->gobj_http_tcp, EV_STOPPED, 0, gobj);

    priv->whois_answered = FALSE;
    priv->whois_stopping = FALSE;
    priv->whois_stopped = FALSE;

    if(gobj_trace_level(gobj) & TRACE_WHOIS) {
        gobj_trace_msg(gobj, "webstats: whois %s%s",
            base, priv->whois_resource
        );
    }

    set_timeout(priv->whois_timer, gobj_read_integer_attr(gobj, "whois_timeout"));
    gobj_start(priv->gobj_http);

    return 0;
}

/***************************************************************************
 *  Tell the client to stop, once, out of its own publish stack.
 ***************************************************************************/
PRIVATE void request_whois_stop(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->whois_stopping) {
        return;
    }
    priv->whois_stopping = TRUE;
    gobj_post_event(gobj, EV_LOOKUP_DONE, 0, gobj);
}

/***************************************************************************
 *  The first address of the queue has its answer (owned).
 ***************************************************************************/
PRIVATE void whois_done(hgobj gobj, json_t *jn_whois)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *ip = json_string_value(json_array_get(priv->jn_whois_pending, 0));
    if(ip) {
        json_object_set_new(priv->jn_whois, ip, jn_whois);
        json_array_remove(priv->jn_whois_pending, 0);
    } else {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "An answer with no address waiting for it",
            NULL
        );
        JSON_DECREF(jn_whois)
    }

    priv->whois_url[0] = 0;
    priv->whois_answered = TRUE;
    request_whois_stop(gobj);
}

/***************************************************************************
 *  The first address of the queue gets no answer. The record says so on
 *  its row, and the next run asks again.
 ***************************************************************************/
PRIVATE void whois_failed(hgobj gobj, const char *reason)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->whois_answered) {
        return;
    }

    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_OPERATIONAL,
        "msg",          "%s", "RDAP lookup failed",
        "reason",       "%s", reason,
        "client",       "%s", str_or_empty(json_array_get(priv->jn_whois_pending, 0)),
        "url",          "%s", priv->whois_url,
        NULL
    );

    priv->whois_failed++;
    whois_done(gobj, json_pack("{s:s, s:I}",
        "error", reason,
        "looked_up_at", (json_int_t)time(NULL)
    ));
}

/***************************************************************************
 *  Put the answers on the rows they are about, and say in the record how
 *  they were obtained.
 ***************************************************************************/
PRIVATE void apply_whois(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->jn_report) {
        return;
    }

    BOOL enabled = gobj_read_bool_attr(gobj, "whois_enabled");
    json_object_set_new(priv->jn_report, "whois", json_pack("{s:b, s:I, s:I, s:I}",
        "enabled", enabled,
        "cached", priv->whois_cached,
        "looked_up", priv->whois_looked_up,
        "failed", priv->whois_failed
    ));

    json_t *jn_tables[] = {
        json_object_get(json_object_get(priv->jn_report, "top"), "clients"),
        json_object_get(json_object_get(priv->jn_report, "probes"), "top_clients"),
        0
    };
    for(int t=0; jn_tables[t]; t++) {
        size_t idx;
        json_t *jn_row;
        json_array_foreach(jn_tables[t], idx, jn_row) {
            json_t *jn_whois = json_object_get(priv->jn_whois,
                str_or_empty(json_object_get(jn_row, "key"))
            );
            if(jn_whois) {
                json_object_set(jn_row, "whois", jn_whois);
            }
        }
    }

    JSON_DECREF(priv->jn_whois)
    JSON_DECREF(priv->jn_whois_pending)
}

/***************************************************************************
 *  Start a run for a day. Returns -1 if a run is already going.
 *  `partial`: the day is not over. The report says so and is not stored.
 *  `tell`: log what needs attention in the report (tell_attention()). The
 *  daily run does, and so does yesterday asked by hand. A rebuild of a day
 *  does not: its faults are not of today, and its reader has the report.
 ***************************************************************************/
PRIVATE int start_run(hgobj gobj, const char *date, BOOL send, BOOL partial, BOOL tell)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!gobj_in_this_state(gobj, ST_IDLE)) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_OPERATIONAL,
            "msg",          "%s", "A run is already going",
            "state",        "%s", gobj_current_state(gobj),
            "date",         "%s", date,
            NULL
        );
        return -1;
    }

    drop_run_state(gobj);      // complete_run() leaves nothing: a guard, not a cleanup

    snprintf(priv->target_date, sizeof(priv->target_date), "%s", date);
    priv->send_when_done = send;
    priv->tell_when_done = tell;
    priv->run_too_long = 0;
    priv->run_not_utf8 = 0;
    priv->run_not_grouped = 0;
    priv->run_vhost_visitors = 0;

    /*
     *  The schedule is disarmed while a run goes, and armed again when it
     *  ends: EV_TIMEOUT means "it is the hour" and only ST_IDLE knows what
     *  to do with it. A run that overran into the next day would otherwise
     *  find the event in a state that does not accept it.
     */
    clear_timeout(priv->timer);

    priv->jn_files = build_file_list(gobj);

    priv->jn_report = json_pack("{s:s, s:i, s:s, s:I, s:[], s:[], s:[], s:[], s:[], s:{}}",
        "date", date,
        "version", 6,
        "node", get_hostname(),
        "generated_at", (json_int_t)time(NULL),
        "sources",
        "truncated",
        "cut_keys",
        "stalled_rotations",
        "server_errors",
        "top"
    );
    json_object_set_new(priv->jn_report, "partial", json_boolean(partial));
    json_object_set_new(priv->jn_report, "totals", json_pack("{s:I, s:I, s:I, s:{}}",
        "requests", (json_int_t)0,
        "bytes", (json_int_t)0,
        "clients", (json_int_t)0,
        "status"
    ));
    json_object_set_new(priv->jn_report, "errors", json_pack("{s:I, s:[]}",
        "total", (json_int_t)0,
        "by_signature"
    ));
    json_object_set_new(priv->jn_report, "probes", json_pack("{s:I, s:I, s:[], s:[]}",
        "requests", (json_int_t)0,
        "clients", (json_int_t)0,
        "top_patterns",
        "top_clients"
    ));
    json_object_set_new(priv->jn_report, "own_yunos", json_pack("{s:I, s:I, s:[]}",
        "requests", (json_int_t)0,
        "clients", (json_int_t)0,
        "top_clients"
    ));
    json_object_set_new(priv->jn_report, "visitors", json_pack("{s:I, s:I, s:I, s:I, s:I, s:I}",
        "count", (json_int_t)0,
        "past_cap", (json_int_t)0,
        "full_page", (json_int_t)0,
        "new", (json_int_t)0,
        "returning", (json_int_t)0,
        "compared_days", (json_int_t)0
    ));
    json_object_set_new(priv->jn_report, "visitor_keys", json_array());
    json_object_set_new(priv->jn_report, "latency", new_latency());
    json_object_set_new(priv->jn_report, "by_vhost", json_object());
    json_object_set_new(priv->jn_report, "other_vhosts", json_pack("{s:I, s:I, s:I, s:{}, s:I}",
        "names", (json_int_t)0,
        "requests", (json_int_t)0,
        "bytes", (json_int_t)0,
        "status",
        "past_cap", (json_int_t)0
    ));

    json_t *jn_by_hour = json_array();
    for(int h=0; h<24; h++) {
        json_array_append_new(jn_by_hour, json_integer(0));
    }
    json_object_set_new(priv->jn_report, "by_hour", jn_by_hour);

    /*
     *  The counter maps of the run, empty.
     */
    priv->jn_bans = json_object();
    priv->jn_jail_bans = json_object();
    priv->jn_failed_bans = json_object();
    priv->jn_jail_failed = json_object();
    priv->fail2ban_read = FALSE;

    priv->jn_visitors = json_object();
    priv->jn_node_addresses = get_node_addresses(gobj);
    priv->jn_own_yunos = json_object();
    priv->jn_clients = json_object();
    priv->jn_paths = json_object();
    priv->jn_not_found = json_object();
    priv->jn_referrers = json_object();
    priv->jn_agents = json_object();
    priv->jn_probe_clients = json_object();
    priv->jn_probe_patterns = json_object();
    priv->jn_signatures = json_object();
    priv->jn_vhosts = json_object();

    priv->jn_probe_list = json_array();
    json_t *jn_configured = gobj_read_json_attr(gobj, "probe_patterns");
    if(json_array_size(jn_configured) > 0) {
        json_array_extend(priv->jn_probe_list, jn_configured);
    } else {
        for(int i=0; default_probe_patterns[i]; i++) {
            json_array_append_new(priv->jn_probe_list,
                json_string(default_probe_patterns[i])
            );
        }
    }

    priv->jn_asset_list = json_array();
    jn_configured = gobj_read_json_attr(gobj, "asset_extensions");
    if(json_array_size(jn_configured) > 0) {
        json_array_extend(priv->jn_asset_list, jn_configured);
    } else {
        for(int i=0; default_asset_extensions[i]; i++) {
            json_array_append_new(priv->jn_asset_list,
                json_string(default_asset_extensions[i])
            );
        }
    }

    priv->jn_bot_list = json_array();
    jn_configured = gobj_read_json_attr(gobj, "bot_agents");
    if(json_array_size(jn_configured) > 0) {
        json_array_extend(priv->jn_bot_list, jn_configured);
    } else {
        for(int i=0; default_bot_agents[i]; i++) {
            json_array_append_new(priv->jn_bot_list,
                json_string(default_bot_agents[i])
            );
        }
    }

    gobj_change_state(gobj, ST_READING);

    return start_next_file(gobj);
}

/***************************************************************************
 *  Read the next file of the run, or finish.
 ***************************************************************************/
PRIVATE int start_next_file(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(json_array_size(priv->jn_files) == 0) {
        return finish_run(gobj);
    }

    json_t *jn_file = json_array_get(priv->jn_files, 0);
    const char *path = kw_get_str(gobj, jn_file, "path", "", 0);

    priv->cur_kept = 0;
    priv->cur_unparsed = 0;
    priv->reader = gobj_create("reader", C_LOG_READER, json_pack("{s:s, s:b, s:i, s:i}",
        "path", path,
        "missing_ok", kw_get_bool(gobj, jn_file, "missing_ok", 0, 0),
        "chunk_size", READ_CHUNK_SIZE,
        "max_line_size", READ_CHUNK_SIZE
    ), gobj);
    if(!priv->reader) {
        /*
         *  Error already logged. The file is recorded as unread for the same
         *  reason ac_log_error() records the ones the reader could not open:
         *  a report that drops a source without saying so reads as a report
         *  of everything, and the day it matters nobody can tell the two
         *  apart. The record goes in BEFORE the file leaves the list, while
         *  its path is still there to copy.
         */
        json_t *jn_sources = kw_get_list(gobj, priv->jn_report, "sources", 0, KW_REQUIRED);
        json_array_append_new(jn_sources, json_pack("{s:s, s:s}",
            "file", path,
            "error", "cannot create the reader"
        ));

        /*
         *  The file is NOT dropped here. ac_next_file() owns that, for every
         *  way a file can end, and doing it in both places drops TWO: this
         *  one and the next, which then never appears in the report at all.
         */
        gobj_post_event(gobj, EV_NEXT_FILE, 0, gobj);
        return -1;
    }

    gobj_start(priv->reader);

    return 0;
}

/***************************************************************************
 *  The files are read: close the counters, then name the top clients.
 ***************************************************************************/
PRIVATE int finish_run(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*
     *  Once for the pass, with the counts: a visitor makes both kinds of
     *  line with one request each. Up to 7.32.13 each long line made
     *  three ERRORs and a WARNING, and a line that is not UTF-8 was
     *  dropped with no word. Each file says its own counts in `sources`.
     */
    if(priv->run_too_long > 0 || priv->run_not_utf8 > 0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_OPERATIONAL,
            "msg",          "%s", "Log lines skipped as too long, or repaired as not UTF-8",
            "date",         "%s", priv->target_date,
            "too_long",     "%ld", (long)priv->run_too_long,
            "not_utf8",     "%ld", (long)priv->run_not_utf8,
            NULL
        );
    }
    if(priv->run_not_grouped > 0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_OPERATIONAL,
            "msg",          "%s", "Error lines left out of every signature",
            "date",         "%s", priv->target_date,
            "not_grouped",  "%ld", (long)priv->run_not_grouped,
            NULL
        );
    }

    close_report(gobj);
    apply_fail2ban(gobj);
    count_new_visitors(gobj);
    compare_with_history(gobj);

    if(start_lookups(gobj) > 0) {
        return 0;       // complete_run() runs when the last lookup ends
    }

    return complete_run(gobj);
}

/***************************************************************************
 *  The record is whole: write it, send the mail, arm the schedule.
 ***************************************************************************/
PRIVATE int complete_run(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_change_state(gobj, ST_REPORTING);

    apply_whois(gobj);

    if(gobj_trace_level(gobj) & TRACE_REPORT) {
        gobj_trace_json(gobj, priv->jn_report, "webstats: report of %s", priv->target_date);
    }

    /*
     *  A run that read nothing must not replace a run that read something.
     *
     *  Rebuilding a day whose log has already rotated away reads zero lines,
     *  and storing that would overwrite a good record with an empty one --
     *  silently, because the newest record under a key is the one that
     *  answers. Found by rebuilding 2026-08-05 on the 7th: the day was gone
     *  from disk, the report came back empty, and every visitor of the day
     *  after looked new because the day before had nobody in it.
     *
     *  "Nothing" is what the REPORT says -- no request and no error, the
     *  same test that writes NO DATA in the subject -- and not the lines
     *  kept from every source: the fail2ban and error logs of a day outlive
     *  its access log, so up to 7.25.17 a rebuild of such a day kept some
     *  lines, passed this guard, and stored (and mailed) NO DATA over a day
     *  of 4632 requests.
     *
     *  Kept, the stored report IS the report of this run: it is the one
     *  mailed (whoever rebuilds a day with send=1 wants that day's mail)
     *  and the one published. Up to 7.25.20 the run mailed the stored one
     *  and published the empty one it had read.
     */
    json_int_t got = report_activity(gobj, priv->jn_report);
    BOOL partial = json_is_true(json_object_get(priv->jn_report, "partial"));

    json_t *stored = NULL;
    if(got == 0 && !partial) {
        stored = load_report(gobj, priv->target_date);
        if(stored && report_activity(gobj, stored) > 0) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_OPERATIONAL,
                "msg",          "%s", "Read nothing for a day already stored with data, keeping the stored one",
                "date",         "%s", priv->target_date,
                "stored",       "%ld", (long)report_activity(gobj, stored),
                NULL
            );
        } else {
            JSON_DECREF(stored)
        }
    }

    if(stored) {
        JSON_DECREF(priv->jn_report)
        priv->jn_report = stored;
    } else if(!partial) {
        store_report(gobj);     // Error already logged
        prune_store(gobj);      // Error already logged
    }

    if(priv->tell_when_done) {
        tell_attention(gobj, priv->jn_report);
    }
    if(priv->send_when_done) {
        send_report(gobj);      // Error already logged
    }

    gobj_publish_event(gobj, EV_REPORT_READY, kw_incref(priv->jn_report));

    /*
     *  The record is in the store and in the event: nothing of the run is
     *  read again (ST_IDLE takes only the schedule, and start_run() builds
     *  all of it anew). The maps of a day under attack hold hundreds of
     *  MB, and up to 7.32.13 they stayed reserved until the next run, a
     *  day later.
     *  Freed, they go back to malloc, not to the system: glibc gives back
     *  by itself only free memory at the top of its heap, and the RSS of
     *  the worst day stayed at 243 MB. malloc_trim() gives back every free
     *  page of the heap, once a run: 6 MB, in about 10 ms.
     */
    drop_run_state(gobj);
#ifdef __GLIBC__
    malloc_trim(0);
#endif

    gobj_change_state(gobj, ST_IDLE);

    arm_schedule(gobj);

    return 0;
}

/***************************************************************************
 *  Free what a run builds: its files, its record and its counter maps.
 ***************************************************************************/
PRIVATE void drop_run_state(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    JSON_DECREF(priv->jn_files)
    JSON_DECREF(priv->jn_report)
    JSON_DECREF(priv->jn_clients)
    JSON_DECREF(priv->jn_paths)
    JSON_DECREF(priv->jn_not_found)
    JSON_DECREF(priv->jn_referrers)
    JSON_DECREF(priv->jn_agents)
    JSON_DECREF(priv->jn_probe_clients)
    JSON_DECREF(priv->jn_probe_patterns)
    JSON_DECREF(priv->jn_signatures)
    JSON_DECREF(priv->jn_vhosts)
    JSON_DECREF(priv->jn_probe_list)
    JSON_DECREF(priv->jn_asset_list)
    JSON_DECREF(priv->jn_bot_list)
    JSON_DECREF(priv->jn_visitors)
    JSON_DECREF(priv->jn_node_addresses)
    JSON_DECREF(priv->jn_own_yunos)
    JSON_DECREF(priv->jn_bans)
    JSON_DECREF(priv->jn_jail_bans)
    JSON_DECREF(priv->jn_failed_bans)
    JSON_DECREF(priv->jn_jail_failed)
    JSON_DECREF(priv->jn_fail2ban_error)
}

/***************************************************************************
 *  Put a newline between every pair of adjacent tags.
 *
 *  MANDATORY for a mail body. SMTP allows at most 1000 octets per line
 *  (RFC 5321), and this report is one single line of 40 KB. A relay is
 *  entitled to fold it, and OVH does: it inserts CRLF+space every ~1000
 *  bytes, in the middle of whatever is there. The first mail sent from
 *  a staging node arrived with "&Delta;" split into "& Delta;", a row label reading
 *  "cl ients", a path reading "ac cess.log", and a "<td" cut in half, which
 *  stops being a tag and prints as text in the middle of a table.
 *
 *  Breaking only between '>' and '<' can never split a word: the text of
 *  the report never holds a raw '>' because html_escape() turns it into
 *  &gt;. HTML collapses the whitespace, so nothing renders differently.
 ***************************************************************************/
PRIVATE gbuffer_t *break_tag_lines(gbuffer_t *src)
{
    if(!src) {
        return NULL;
    }

    char *p = gbuffer_cur_rd_pointer(src);
    size_t len = gbuffer_leftbytes(src);

    gbuffer_t *dst = gbuffer_create(len + len/8 + 1024, 16*1024*1024);
    if(!dst) {
        // Error already logged
        return NULL;
    }

    for(size_t i=0; i<len; i++) {
        gbuffer_append(dst, p+i, 1);
        if(p[i] == '>' && i+1 < len && p[i+1] == '<') {
            gbuffer_append(dst, "\n", 1);
        }
    }

    return dst;
}

/***************************************************************************
 *  Escape a string that came out of the log before it goes into HTML.
 *
 *  MANDATORY, not decoration: the path, the referer and the user agent are
 *  written by whoever made the request. A probe that asks for
 *  "/<img src=x onerror=...>" would otherwise arrive as live markup inside
 *  our own mailbox, which is a way of letting the scanned node script the
 *  reader of the report about the scan.
 ***************************************************************************/
PRIVATE const char *html_escape(const char *s, char *bf, size_t bfsize)
{
    size_t out = 0;

    if(!s) {
        s = "";
    }

    for(; *s && out < bfsize-7; s++) {
        switch(*s) {
            case '&':
                out += (size_t)snprintf(bf+out, bfsize-out, "%s", "&amp;");
                break;
            case '<':
                out += (size_t)snprintf(bf+out, bfsize-out, "%s", "&lt;");
                break;
            case '>':
                out += (size_t)snprintf(bf+out, bfsize-out, "%s", "&gt;");
                break;
            case '"':
                out += (size_t)snprintf(bf+out, bfsize-out, "%s", "&quot;");
                break;
            case '\'':
                out += (size_t)snprintf(bf+out, bfsize-out, "%s", "&#39;");
                break;
            default:
                if((unsigned char)*s < 0x20) {
                    bf[out++] = ' ';        // a control byte is not text
                } else {
                    /*
                     *  A character whole or not at all: a body cut inside
                     *  a character is no UTF-8, and up to 7.32.13 such a
                     *  mail was not sent (a signature of quotes, 6 bytes
                     *  each once escaped, reached the end of bf).
                     */
                    size_t n = utf8_char_len((unsigned char)*s);
                    if(strnlen(s, n) < n || out + n > bfsize-7) {
                        bf[out] = 0;
                        return bf;
                    }
                    memcpy(bf + out, s, n);
                    out += n;
                    s += n - 1;
                }
                break;
        }
    }
    bf[out] = 0;

    return bf;
}

/***************************************************************************
 *  "+12%" against a previous value, or an empty string when there is
 *  nothing to compare against.
 ***************************************************************************/
PRIVATE const char *delta_of(json_int_t now, json_int_t before, char *bf, size_t bfsize)
{
    if(before <= 0) {
        snprintf(bf, bfsize, "%s", (now > 0)? "new":"");
        return bf;
    }

    long pct = (long)(((double)now - (double)before) * 100.0 / (double)before);
    snprintf(bf, bfsize, "%+ld%%", pct);

    return bf;
}

/***************************************************************************
 *  A byte count, as somebody reads it.
 *
 *  "145695002" is a number the reader has to count digits on. Powers of
 *  1024, like every other tool that prints sizes.
 ***************************************************************************/
PRIVATE const char *human_bytes(json_int_t n, char *bf, size_t bfsize)
{
    double v = (double)n;

    if(n < 1024) {
        snprintf(bf, bfsize, "%lld B", (long long)n);
    } else if(n < 1024LL*1024) {
        snprintf(bf, bfsize, "%.1f KB", v/1024);
    } else if(n < 1024LL*1024*1024) {
        snprintf(bf, bfsize, "%.1f MB", v/(1024*1024));
    } else {
        snprintf(bf, bfsize, "%.2f GB", v/(1024.0*1024*1024));
    }

    return bf;
}

/***************************************************************************
 *  A percentile, as text.
 *
 *  percentile_of() answers -1 when the value is past the last bucket edge,
 *  which is the honest answer: the histogram knows it is above 10 s and not
 *  by how much. Printed as a number it reads "-1.000", which looks like a
 *  broken field and not like an answer.
 ***************************************************************************/
PRIVATE const char *latency_str(double v, char *bf, size_t bfsize)
{
    if(v < 0) {
        snprintf(bf, bfsize, "%s", "&gt;10s");
    } else {
        snprintf(bf, bfsize, "%.3fs", v);
    }

    return bf;
}

/***************************************************************************
 *  One row of the "what changed" table.
 ***************************************************************************/
PRIVATE void changed_row(
    gbuffer_t *gbuf,
    const char *label,
    json_int_t today,
    json_t *previous,
    json_t *median,
    const char *key,
    BOOL as_bytes
) {
    /*
     *  An absent number prints empty, never 0. A 0 in the median column
     *  reads as a measured zero, which is a different claim.
     */
    json_t *jn_before = previous? json_object_get(previous, key) : NULL;
    json_t *jn_med = median? json_object_get(median, key) : NULL;

    char today_s[32];
    char before_s[32] = "";
    char med_s[32] = "";

    if(as_bytes) {
        human_bytes(today, today_s, sizeof(today_s));
        if(jn_before) {
            human_bytes(json_integer_value(jn_before), before_s, sizeof(before_s));
        }
        if(jn_med) {
            human_bytes(json_integer_value(jn_med), med_s, sizeof(med_s));
        }
    } else {
        snprintf(today_s, sizeof(today_s), "%lld", (long long)today);
        if(jn_before) {
            snprintf(before_s, sizeof(before_s), "%lld", (long long)json_integer_value(jn_before));
        }
        if(jn_med) {
            snprintf(med_s, sizeof(med_s), "%lld", (long long)json_integer_value(jn_med));
        }
    }

    char delta[32];
    delta_of(today, jn_before? json_integer_value(jn_before):0, delta, sizeof(delta));

    gbuffer_printf(gbuf,
        "<tr>"
        "<td style=\"padding:4px 10px;border-bottom:1px solid #eee\">%s</td>"
        "<td style=\"padding:4px 10px;border-bottom:1px solid #eee;text-align:right\"><b>%s</b></td>"
        "<td style=\"padding:4px 10px;border-bottom:1px solid #eee;text-align:right;color:#666\">%s</td>"
        "<td style=\"padding:4px 10px;border-bottom:1px solid #eee;text-align:right;color:#666\">%s</td>"
        "<td style=\"padding:4px 10px;border-bottom:1px solid #eee;text-align:right;color:#666\">%s</td>"
        "</tr>",
        label, today_s, before_s, med_s, delta
    );
}

/***************************************************************************
 *  A table of the top rows of one counter.
 ***************************************************************************/
PRIVATE void top_table(gbuffer_t *gbuf, const char *title, json_t *jn_top, int limit)
{
    if(json_array_size(jn_top) == 0) {
        return;
    }

    /*
     *  A table of clients whose rows were looked up gets two more columns:
     *  the country and the organisation that holds the network.
     */
    BOOL with_whois = FALSE;
    BOOL with_bans = FALSE;
    size_t idx;
    json_t *jn_row;
    json_array_foreach(jn_top, idx, jn_row) {
        if((int)idx >= limit) {
            break;
        }
        if(json_object_get(jn_row, "whois")) {
            with_whois = TRUE;
        }
        if(json_object_get(jn_row, "banned")) {
            with_bans = TRUE;       // set only when fail2ban's log was read
        }
    }

    gbuffer_printf(gbuf,
        "<h3 style=\"font:600 13px sans-serif;margin:18px 0 6px\">%s</h3>"
        "<table style=\"border-collapse:collapse;font:12px monospace\">",
        title
    );

    char bf[2048];
    char bf2[2048];
    char bf3[2048];
    json_array_foreach(jn_top, idx, jn_row) {
        if((int)idx >= limit) {
            break;
        }
        gbuffer_printf(gbuf,
            "<tr>"
            "<td style=\"padding:2px 10px 2px 0;border-bottom:1px solid #f0f0f0\">%s</td>",
            html_escape(json_string_value(json_object_get(jn_row, "key")), bf, sizeof(bf))
        );

        if(with_whois) {
            json_t *jn_whois = json_object_get(jn_row, "whois");
            const char *error = json_string_value(json_object_get(jn_whois, "error"));
            if(!jn_whois) {
                gbuffer_printf(gbuf, "%s",
                    "<td style=\"border-bottom:1px solid #f0f0f0\"></td>"
                    "<td style=\"border-bottom:1px solid #f0f0f0\"></td>"
                );
            } else if(error) {
                gbuffer_printf(gbuf,
                    "<td style=\"border-bottom:1px solid #f0f0f0\"></td>"
                    "<td style=\"padding:2px 10px;border-bottom:1px solid #f0f0f0;"
                    "color:#999;font-family:sans-serif\">lookup failed: %s</td>",
                    html_escape(error, bf, sizeof(bf))
                );
            } else {
                gbuffer_printf(gbuf,
                    "<td style=\"padding:2px 10px;border-bottom:1px solid #f0f0f0\">%s</td>"
                    "<td style=\"padding:2px 10px;border-bottom:1px solid #f0f0f0;"
                    "font-family:sans-serif\">%s "
                    "<span style=\"color:#999\">%s</span></td>",
                    html_escape(json_string_value(json_object_get(jn_whois, "country")), bf, sizeof(bf)),
                    html_escape(json_string_value(json_object_get(jn_whois, "org")), bf2, sizeof(bf2)),
                    html_escape(json_string_value(json_object_get(jn_whois, "net")), bf3, sizeof(bf3))
                );
            }
        }

        gbuffer_printf(gbuf,
            "<td style=\"padding:2px 0;border-bottom:1px solid #f0f0f0;text-align:right\">%lld</td>",
            (long long)json_integer_value(json_object_get(jn_row, "count"))
        );

        if(with_bans) {
            json_t *jn_ban = json_object_get(jn_row, "banned");
            if(json_is_object(jn_ban)) {
                char number[32] = "";
                json_int_t ban_number = json_integer_value(json_object_get(jn_ban, "ban_number"));
                if(ban_number > 0) {
                    snprintf(number, sizeof(number), " #%lld", (long long)ban_number);
                }
                const char *ban_time = json_string_value(json_object_get(jn_ban, "ban_time"));
                gbuffer_printf(gbuf,
                    "<td style=\"padding:2px 0 2px 10px;border-bottom:1px solid #f0f0f0;"
                    "font-family:sans-serif\">banned %s%s%s%s%s%s</td>",
                    html_escape(json_string_value(json_object_get(jn_ban, "at")), bf, sizeof(bf)),
                    number,
                    ban_time? " <span style=\"color:#999\">(" : "",
                    ban_time? html_escape(ban_time, bf2, sizeof(bf2)) : "",
                    ban_time? ")</span>" : "",
                    json_integer_value(json_object_get(jn_ban, "failed")) > 0?
                        ", <b>not applied</b>" : ""
                );
            } else if(jn_ban) {
                gbuffer_printf(gbuf, "%s",
                    "<td style=\"padding:2px 0 2px 10px;border-bottom:1px solid #f0f0f0;"
                    "font-family:sans-serif;color:#999\">not banned</td>"
                );
            } else {
                gbuffer_printf(gbuf, "%s",
                    "<td style=\"border-bottom:1px solid #f0f0f0\"></td>"
                );
            }
        }

        gbuffer_printf(gbuf, "%s", "</tr>");
    }

    gbuffer_printf(gbuf, "%s", "</table>");
}

/***************************************************************************
 *  Add a thing that needs attention: {reason, html}. `what` and the `name`
 *  it happens to ("" if none) make the reason. The format makes the html,
 *  whose variables come through html_escape().
 ***************************************************************************/
PRIVATE void add_attention(
    hgobj gobj,
    json_t *jn_attention,
    const char *what,
    const char *name,
    const char *format,
    ...
)
{
    gbuffer_t *gbuf = gbuffer_create(1024, 64*1024);
    if(!gbuf) {
        // Error already logged
        return;
    }

    va_list ap;
    va_start(ap, format);
    gbuffer_vprintf(gbuf, format, ap);
    va_end(ap);

    json_t *jn_item = json_pack("{s:s+, s:s%}",
        "reason", what, name? name : "",
        "html", (char *)gbuffer_cur_rd_pointer(gbuf), gbuffer_leftbytes(gbuf)
    );
    GBUFFER_DECREF(gbuf)
    if(!jn_item) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_JSON,
            "msg",          "%s", "What needs attention is not valid UTF-8",
            "what",         "%s", what,
            NULL
        );
        return;
    }
    json_array_append_new(jn_attention, jn_item);
}

/***************************************************************************
 *  The error signatures of the day that are not among the previous day's:
 *  each one is the shape of a failure that was not happening yesterday.
 ***************************************************************************/
PRIVATE void add_new_errors(hgobj gobj, json_t *jn_attention, json_t *report)
{
    if(!json_object_get(json_object_get(report, "changed"), "previous")) {
        return;     // no day before to compare with
    }

    char yesterday[DATE_SIZE];
    struct tm tm;
    memset(&tm, 0, sizeof(tm));
    if(!strptime(json_string_value(json_object_get(report, "date")), "%Y-%m-%d", &tm)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "The report has no date",
            NULL
        );
        return;
    }
    tm.tm_hour = 12;
    tm.tm_isdst = -1;
    time_t t = mktime(&tm);
    if(t == (time_t)-1 || day_before_of(gobj, t, 1, yesterday, sizeof(yesterday)) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Cannot compute the day before the report",
            "date",         "%s", json_string_value(json_object_get(report, "date")),
            NULL
        );
        return;
    }

    json_t *prev_record = load_report(gobj, yesterday);
    if(!prev_record) {
        return;     // preview of an old report: the day before is no longer kept
    }

    char bf[2048];
    json_t *prev_sigs = json_object_get(json_object_get(prev_record, "errors"), "by_signature");
    size_t idx;
    json_t *jn_sig;
    json_array_foreach(json_object_get(json_object_get(report, "errors"), "by_signature"), idx, jn_sig) {
        const char *signature = json_string_value(json_object_get(jn_sig, "signature"));
        BOOL seen = FALSE;
        size_t j;
        json_t *jn_prev;
        json_array_foreach(prev_sigs, j, jn_prev) {
            if(strcmp(signature, json_string_value(json_object_get(jn_prev, "signature")))==0) {
                seen = TRUE;
                break;
            }
        }
        if(!seen) {
            add_attention(gobj, jn_attention, "new error: ", signature,
                "New error, not among yesterday's: <code>%s</code> (&times;%lld)",
                html_escape(signature, bf, sizeof(bf)),
                (long long)json_integer_value(json_object_get(jn_sig, "count"))
            );
        }
    }
    JSON_DECREF(prev_record)
}

/***************************************************************************
 *  What needs attention in a report: a list of {reason, html}, empty if
 *  nothing does. `html` is the line of the mail. `reason` says what it is
 *  with no figure in it: the log counts by it, and the same fault has the
 *  same name every day.
 ***************************************************************************/
PRIVATE json_t *attention_of(hgobj gobj, json_t *report)
{
    json_t *jn_attention = json_array();

    json_t *totals = json_object_get(report, "totals");
    json_t *errors = json_object_get(report, "errors");
    json_int_t requests = json_integer_value(json_object_get(totals, "requests"));
    json_int_t s5xx = json_integer_value(json_object_get(json_object_get(totals, "status"), "5xx"));

    char bf[2048];

    if(requests == 0 && json_integer_value(json_object_get(errors, "total")) == 0) {
        add_attention(gobj, jn_attention, "nothing was read for the day", "", "%s",
            "Nothing was read for this day. Either the node served nothing, "
            "or the yuno cannot see the log. Run <code>list-sources</code>."
        );
    }

    if(s5xx > 0) {
        add_attention(gobj, jn_attention, "server errors (5xx)", "",
            "<b>%lld server errors (5xx)</b>, listed in the report.",
            (long long)s5xx
        );
    }

    size_t idx;
    json_t *jn_source;
    json_array_foreach(json_object_get(report, "sources"), idx, jn_source) {
        const char *error = json_string_value(json_object_get(jn_source, "error"));
        if(!empty_string(error)) {
            continue;   // listed under Sources; logged when it had to be there
        }
        json_int_t unparsed = json_integer_value(json_object_get(jn_source, "unparsed"));
        if(unparsed > 0) {
            const char *file = json_string_value(json_object_get(jn_source, "file"));
            add_attention(gobj, jn_attention, "lines not read by the parser: ", file,
                "%lld lines of <code>%s</code> could not be read by the parser.",
                (long long)unparsed,
                html_escape(file, bf, sizeof(bf))
            );
        }
    }

    json_t *jn_entry;
    json_array_foreach(json_object_get(report, "stalled_rotations"), idx, jn_entry) {
        char bf2[512];
        const char *rotated = json_string_value(json_object_get(jn_entry, "rotated"));
        add_attention(gobj, jn_attention, "log rotation stalled: ", rotated,
            "<b>Log rotation stalled</b>: <code>%s</code> is %lld hours newer "
            "than <code>%s</code>. The web server never reopened after the "
            "rotation and still writes to the rotated file; it will not retry "
            "on its own. Send it the reopen signal.",
            html_escape(rotated, bf, sizeof(bf)),
            (long long)(json_integer_value(json_object_get(jn_entry, "behind_seconds"))/3600),
            html_escape(json_string_value(json_object_get(jn_entry, "live")), bf2, sizeof(bf2))
        );
    }

    /*
     *  A jail that bans nobody looks exactly as healthy as one that works:
     *  fail2ban-client answers the same for both. The daily mail is where
     *  the difference shows, so it is said here.
     */
    json_t *jn_f2b = json_object_get(report, "fail2ban");
    if(json_is_true(json_object_get(jn_f2b, "enabled"))) {
        if(!json_is_true(json_object_get(jn_f2b, "read"))) {
            add_attention(gobj, jn_attention, "the log of fail2ban could not be read", "",
                "fail2ban's log could not be read (<code>%s</code>), so this report "
                "cannot say who was banned. On a node that ships it 0600, run "
                "<code>tools/fail2ban/make-fail2ban-log-readable.sh</code>.",
                html_escape(json_string_value(json_object_get(jn_f2b, "error")), bf, sizeof(bf))
            );
        } else {
            json_int_t failed = json_integer_value(json_object_get(jn_f2b, "failed"));
            if(failed > 0) {
                /*
                 *  Each action that failed, with its jail: the action names
                 *  the command that is not there
                 */
                gbuffer_t *gbuf_actions = gbuffer_create(1024, 32*1024);
                if(!gbuf_actions) {
                    // Error already logged
                    return jn_attention;
                }
                const char *sep = "";
                const char *jail;
                json_t *jn_actions;
                json_object_foreach(json_object_get(jn_f2b, "failed_by_jail"), jail, jn_actions) {
                    const char *action;
                    json_t *jn_times;
                    char bf2[512];
                    json_object_foreach(jn_actions, action, jn_times) {
                        gbuffer_printf(gbuf_actions, "%sjail <code>%s</code>, action <code>%s</code>: %lld",
                            sep,
                            html_escape(jail, bf, sizeof(bf)),
                            html_escape(action, bf2, sizeof(bf2)),
                            (long long)json_integer_value(jn_times)
                        );
                        sep = "; ";
                    }
                }
                add_attention(gobj, jn_attention, "fail2ban counted bans that it did not apply", "",
                    "<b>fail2ban counted bans that it did not apply</b>: an action failed %lld times (%.*s"
                    "). fail2ban counts such a ban as made, and the client still connects. The "
                    "cause is in the ERROR lines of its log, usually a command that is not "
                    "installed.",
                    (long long)failed,
                    (int)gbuffer_leftbytes(gbuf_actions), (char *)gbuffer_cur_rd_pointer(gbuf_actions)
                );
                GBUFFER_DECREF(gbuf_actions)
            }

            size_t offenders = 0;
            size_t banned = 0;
            json_t *jn_row;
            json_array_foreach(json_object_get(json_object_get(report, "probes"), "top_clients"), idx, jn_row) {
                if(json_integer_value(json_object_get(jn_row, "count")) < 3) {
                    continue;   // below the jail's maxretry, a ban is not owed
                }
                offenders++;
                if(json_is_object(json_object_get(jn_row, "banned"))) {
                    banned++;
                }
            }
            if(offenders > 0 && banned == 0) {
                add_attention(gobj, jn_attention, "fail2ban banned none of the top offenders", "",
                    "<b>fail2ban banned none of the %lld top offenders</b> that probed "
                    "3 times or more. The jail may be watching nothing: check "
                    "<code>fail2ban-client get yuneta-nginx-probe logpath</code>.",
                    (long long)offenders
                );
            }
        }
    }

    json_array_foreach(json_object_get(report, "truncated"), idx, jn_entry) {
        const char *counter = json_string_value(json_object_get(jn_entry, "counter"));
        add_attention(gobj, jn_attention, "a counter hit its cap: ", counter,
            "The counter <code>%s</code> hit its cap; %lld keys were dropped.",
            html_escape(counter, bf, sizeof(bf)),
            (long long)json_integer_value(json_object_get(jn_entry, "dropped"))
        );
    }

    add_new_errors(gobj, jn_attention, report);

    return jn_attention;
}

/***************************************************************************
 *  The text of a line of the mail: no tags, and the characters that
 *  html_escape() and the lines themselves write as entities. Cut, it ends
 *  in a whole character.
 ***************************************************************************/
PRIVATE const char *html2text(const char *html, char *bf, size_t bfsize)
{
    static const struct {
        const char *entity;
        const char *text;
    } entities[] = {
        {"&amp;",   "&"},
        {"&lt;",    "<"},
        {"&gt;",    ">"},
        {"&quot;",  "\""},
        {"&#39;",   "'"},
        {"&times;", "x"},
        {0, 0}
    };

    size_t out = 0;
    const char *p = html;
    while(*p) {
        if(*p == '<') {
            const char *end = strchr(p, '>');
            if(end) {
                p = end + 1;
                continue;
            }
        }

        const char *piece = p;
        size_t len = utf8_char_len((unsigned char)*p);
        size_t step = len;
        if(*p == '&') {
            for(int i = 0; entities[i].entity; i++) {
                size_t entity_len = strlen(entities[i].entity);
                if(strncmp(p, entities[i].entity, entity_len)==0) {
                    piece = entities[i].text;
                    len = strlen(piece);
                    step = entity_len;
                    break;
                }
            }
        }
        if(out + len > bfsize-1) {
            break;
        }
        memcpy(bf + out, piece, len);
        out += len;
        p += step;
    }
    bf[out] = 0;

    return bf;
}

/***************************************************************************
 *  Log what needs attention, one ERROR for each thing, so that logcenter
 *  has it among the errors of the node: the mail is read by who receives
 *  it, and a node can have no mail. logcenter counts them by `reason`
 *  (summary_details).
 ***************************************************************************/
PRIVATE void tell_attention(hgobj gobj, json_t *report)
{
    json_t *jn_attention = attention_of(gobj, report);
    const char *date = json_string_value(json_object_get(report, "date"));
    size_t size = json_array_size(jn_attention);

    size_t idx;
    json_t *jn_item;
    json_array_foreach(jn_attention, idx, jn_item) {
        if(idx == MAX_ATTENTION_LOGS - 1 && size > MAX_ATTENTION_LOGS) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_OPERATIONAL,
                "msg",          "%s", "Web report needs attention",
                "reason",       "%s", "(others)",
                "text",         "%s", "More things than the log takes: preview-report has them all",
                "others",       "%ld", (long)(size - idx),
                "date",         "%s", date,
                NULL
            );
            break;
        }

        char text[MAX_ATTENTION_TEXT];
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_OPERATIONAL,
            "msg",          "%s", "Web report needs attention",
            "reason",       "%s", json_string_value(json_object_get(jn_item, "reason")),
            "text",         "%s", html2text(
                json_string_value(json_object_get(jn_item, "html")), text, sizeof(text)
            ),
            "date",         "%s", date,
            NULL
        );
    }
    JSON_DECREF(jn_attention)
}

/***************************************************************************
 *  The report as HTML, self contained: no image, no external stylesheet,
 *  styles inline because a mail client throws a <style> block away.
 *
 *  Ordered by what needs a decision, not by what is easy to print. A daily
 *  mail is read by somebody who is busy, and the day it becomes a wall of
 *  numbers is the day it stops being read.
 ***************************************************************************/
PRIVATE gbuffer_t *build_html_report(hgobj gobj, json_t *report)
{
    if(!report) {
        return NULL;
    }

    int priv_top_n = (int)gobj_read_integer_attr(gobj, "top_n");

    gbuffer_t *gbuf = gbuffer_create(32*1024, 8*1024*1024);
    if(!gbuf) {
        // Error already logged
        return NULL;
    }

    json_t *totals = json_object_get(report, "totals");
    json_t *status = json_object_get(totals, "status");
    json_t *errors = json_object_get(report, "errors");
    json_t *probes = json_object_get(report, "probes");
    json_t *changed = json_object_get(report, "changed");
    json_t *previous = changed? json_object_get(changed, "previous") : NULL;
    json_t *median = changed? json_object_get(changed, "median_7d") : NULL;
    json_t *summary = json_object_get(report, "latency_summary");
    json_t *visitors = json_object_get(report, "visitors");

    json_int_t requests = json_integer_value(json_object_get(totals, "requests"));
    json_int_t s5xx = json_integer_value(json_object_get(status, "5xx"));

    char bf[2048];

    gbuffer_printf(gbuf,
        "<div style=\"font:14px sans-serif;color:#222;max-width:820px\">"
        "<h2 style=\"font:600 17px sans-serif;margin:0 0 2px\">%s &middot; %s</h2>"
        "<div style=\"font-size:15px;margin-bottom:2px\">"
        "<b>%s%lld visitors</b><span style=\"color:#380\"> &middot; %lld new</span>"
        "<span style=\"color:#777\"> &middot; %lld of them drew a whole page</span></div>"
        "<div style=\"color:#777;font-size:12px;margin-bottom:14px\">"
        "%lld requests &middot; %lld errors &middot; %lld probes</div>",
        html_escape(json_string_value(json_object_get(report, "node")), bf, sizeof(bf)),
        json_string_value(json_object_get(report, "date")),
        (json_integer_value(json_object_get(visitors, "past_cap")) > 0)? "at least " : "",
        (long long)json_integer_value(json_object_get(visitors, "count")),
        (long long)json_integer_value(json_object_get(visitors, "new")),
        (long long)json_integer_value(json_object_get(visitors, "full_page")),
        (long long)requests,
        (long long)json_integer_value(json_object_get(errors, "total")),
        (long long)json_integer_value(json_object_get(probes, "requests"))
    );

    if(json_is_true(json_object_get(report, "partial"))) {
        char until[16] = "";
        time_t generated_at = (time_t)json_integer_value(json_object_get(report, "generated_at"));
        struct tm tm;
        if(localtime_r(&generated_at, &tm)) {
            strftime(until, sizeof(until), "%H:%M", &tm);
        }
        gbuffer_printf(gbuf,
            "<div style=\"color:#a60;font-size:13px;margin:-10px 0 14px\">"
            "<b>The day is not over</b>: this is from midnight until %s. "
            "The other days it is compared with are whole.</div>",
            until
        );
    }

    json_int_t compared = json_integer_value(json_object_get(visitors, "compared_days"));
    gbuffer_printf(gbuf,
        "<div style=\"color:#999;font-size:11px;margin:-10px 0 14px\">"
        "a visitor is an address that fetched a piece of the page and got it, "
        "and is not a declared crawler. New is against the last %lld stored "
        "days.</div>",
        (long long)compared
    );

    /*-----------------------------------------------*
     *      1. Needs attention
     *-----------------------------------------------*/
    size_t idx;
    json_t *jn_source;
    json_t *jn_f2b = json_object_get(report, "fail2ban");
    json_t *jn_attention = attention_of(gobj, report);
    if(json_array_size(jn_attention) > 0) {
        gbuffer_printf(gbuf, "%s",
            "<h3 style=\"font:600 13px sans-serif;margin:0 0 6px;color:#a00\">Needs attention</h3>"
            "<ul style=\"margin:0 0 16px;padding-left:20px;font-size:13px\">"
        );
        json_t *jn_item;
        json_array_foreach(jn_attention, idx, jn_item) {
            gbuffer_printf(gbuf, "<li>%s</li>", json_string_value(json_object_get(jn_item, "html")));
        }
        gbuffer_printf(gbuf, "%s", "</ul>");
    } else {
        gbuffer_printf(gbuf, "%s",
            "<div style=\"margin:0 0 16px;font-size:13px;color:#380\">"
            "Nothing needs attention.</div>"
        );
    }
    JSON_DECREF(jn_attention)

    /*-----------------------------------------------*
     *      2. What changed
     *-----------------------------------------------*/
    gbuffer_printf(gbuf,
        "<h3 style=\"font:600 13px sans-serif;margin:18px 0 6px\">What changed</h3>"
        "<table style=\"border-collapse:collapse;font:12px sans-serif\">"
        "<tr style=\"color:#777;font-size:11px\">"
        "<th style=\"text-align:left;padding:0 10px\"></th>"
        "<th style=\"text-align:right;padding:0 10px\">today</th>"
        "<th style=\"text-align:right;padding:0 10px\">yesterday</th>"
        "<th style=\"text-align:right;padding:0 10px\">median 7d</th>"
        "<th style=\"text-align:right;padding:0 10px\">&Delta;</th>"
        "</tr>%s", ""
    );

    changed_row(gbuf, "visitors", json_integer_value(json_object_get(visitors, "count")),
        previous, median, "visitors", FALSE);
    changed_row(gbuf, "new visitors", json_integer_value(json_object_get(visitors, "new")),
        previous, median, "new_visitors", FALSE);
    changed_row(gbuf, "requests", requests, previous, median, "requests", FALSE);
    changed_row(gbuf, "bytes", json_integer_value(json_object_get(totals, "bytes")),
        previous, median, "bytes", TRUE);
    changed_row(gbuf, "clients", json_integer_value(json_object_get(totals, "clients")),
        previous, median, "clients", FALSE);
    changed_row(gbuf, "4xx", json_integer_value(json_object_get(status, "4xx")),
        previous, median, "4xx", FALSE);
    changed_row(gbuf, "5xx", s5xx, previous, median, "5xx", FALSE);
    changed_row(gbuf, "probes", json_integer_value(json_object_get(probes, "requests")),
        previous, median, "probes", FALSE);
    changed_row(gbuf, "errors", json_integer_value(json_object_get(errors, "total")),
        previous, median, "errors", FALSE);

    gbuffer_printf(gbuf, "%s", "</table>");

    json_int_t history = changed? json_integer_value(json_object_get(changed, "days_of_history")) : 0;
    if(history == 0) {
        gbuffer_printf(gbuf, "%s",
            "<div style=\"font-size:11px;color:#777;margin-top:4px\">"
            "No earlier day is stored yet, so there is nothing to compare against.</div>"
        );
    }

    if(summary && json_object_size(summary) > 0) {
        /*
         *  Say over how many requests. Only the lines of the newest
         *  log_format carry a time, so on the day the format changed the
         *  latency covered 2034 of 8711 requests -- and a reader who is not
         *  told that reads "p95" as the whole day.
         */
        json_int_t samples = json_integer_value(
            json_object_get(json_object_get(report, "latency"), "count")
        );
        char p50[32], p95[32], p99[32];

        gbuffer_printf(gbuf,
            "<div style=\"font-size:12px;color:#444;margin-top:10px\">"
            "latency: avg %.3fs &middot; p50 %s &middot; p95 %s &middot; p99 %s"
            "<span style=\"color:#777\"> &mdash; over %lld of %lld requests "
            "(%d%%), max %.3fs</span></div>",
            json_number_value(json_object_get(summary, "avg")),
            latency_str(json_number_value(json_object_get(summary, "p50")), p50, sizeof(p50)),
            latency_str(json_number_value(json_object_get(summary, "p95")), p95, sizeof(p95)),
            latency_str(json_number_value(json_object_get(summary, "p99")), p99, sizeof(p99)),
            (long long)samples, (long long)requests,
            requests? (int)((samples*100)/requests) : 0,
            json_number_value(json_object_get(json_object_get(report, "latency"), "max"))
        );
    }

    /*-----------------------------------------------*
     *      3. Traffic
     *-----------------------------------------------*/
    json_t *by_vhost = json_object_get(report, "by_vhost");
    if(json_object_size(by_vhost) > 0) {
        gbuffer_printf(gbuf, "%s",
            "<h3 style=\"font:600 13px sans-serif;margin:18px 0 6px\">By vhost</h3>"
            "<table style=\"border-collapse:collapse;font:12px monospace\">"
            "<tr style=\"color:#777;font-size:11px\">"
            "<th style=\"text-align:left;padding:0 10px 0 0\">host</th>"
            "<th style=\"text-align:right;padding:0 10px\">visitors</th>"
            "<th style=\"text-align:right;padding:0 10px\">requests</th>"
            "<th style=\"text-align:right;padding:0 10px\">2xx</th>"
            "<th style=\"text-align:right;padding:0 10px\">4xx</th>"
            "<th style=\"text-align:right;padding:0 10px\">5xx</th>"
            "<th style=\"text-align:right;padding:0 10px\">bytes</th>"
            "<th style=\"text-align:right;padding:0 0 0 10px\">p95</th>"
            "</tr>"
        );

        /*
         *  Most traffic first, and capped. The names come from the Host
         *  header, so anybody can invent one: the first mail from a node
         *  listed 52 rows in hash order, half of them forged names with one
         *  request each, and the vhosts that matter were scattered among
         *  them.
         */
        json_t *jn_ranked = top_of(by_vhost, priv_top_n, "requests");

        char vp95[32];
        char vbytes[32];
        size_t shown = 0;
        json_int_t shown_requests = 0;
        json_t *jn_rank;
        json_array_foreach(jn_ranked, shown, jn_rank) {
            const char *host = json_string_value(json_object_get(jn_rank, "key"));
            json_t *jn_vhost = json_object_get(by_vhost, host);
            if(!jn_vhost) {
                continue;
            }
            shown_requests += json_integer_value(json_object_get(jn_vhost, "requests"));
            json_t *vstatus = json_object_get(jn_vhost, "status");
            json_t *vsummary = json_object_get(jn_vhost, "latency_summary");
            gbuffer_printf(gbuf,
                "<tr>"
                "<td style=\"padding:2px 10px 2px 0;border-bottom:1px solid #f0f0f0\">%s</td>"
                "<td style=\"padding:2px 10px;border-bottom:1px solid #f0f0f0;text-align:right\"><b>%lld</b></td>"
                "<td style=\"padding:2px 10px;border-bottom:1px solid #f0f0f0;text-align:right\">%lld</td>"
                "<td style=\"padding:2px 10px;border-bottom:1px solid #f0f0f0;text-align:right;color:#380\">%lld</td>"
                "<td style=\"padding:2px 10px;border-bottom:1px solid #f0f0f0;text-align:right\">%lld</td>"
                "<td style=\"padding:2px 10px;border-bottom:1px solid #f0f0f0;text-align:right\">%lld</td>"
                "<td style=\"padding:2px 10px;border-bottom:1px solid #f0f0f0;text-align:right\">%s</td>"
                "<td style=\"padding:2px 0 2px 10px;border-bottom:1px solid #f0f0f0;text-align:right\">%s</td>"
                "</tr>",
                html_escape(host, bf, sizeof(bf)),
                (long long)json_integer_value(json_object_get(jn_vhost, "visitors")),
                (long long)json_integer_value(json_object_get(jn_vhost, "requests")),
                (long long)json_integer_value(json_object_get(vstatus, "2xx")),
                (long long)json_integer_value(json_object_get(vstatus, "4xx")),
                (long long)json_integer_value(json_object_get(vstatus, "5xx")),
                human_bytes(json_integer_value(json_object_get(jn_vhost, "bytes")),
                    vbytes, sizeof(vbytes)),
                latency_str(
                    vsummary? json_number_value(json_object_get(vsummary, "p95")) : 0.0,
                    vp95, sizeof(vp95)
                )
            );
        }
        gbuffer_printf(gbuf, "%s", "</table>");

        /*
         *  The rest: the names of the record that are not shown (a record
         *  of version 3 or older keeps every name), and the ones a newer
         *  record adds up in other_vhosts.
         */
        json_t *jn_other = json_object_get(report, "other_vhosts");
        json_int_t more = (json_int_t)(json_object_size(by_vhost) - json_array_size(jn_ranked)) +
            json_integer_value(json_object_get(jn_other, "names"));
        json_int_t more_requests = json_integer_value(json_object_get(jn_other, "requests")) -
            shown_requests;
        const char *vkey;
        json_t *jn_v;
        json_object_foreach(by_vhost, vkey, jn_v) {
            more_requests += json_integer_value(json_object_get(jn_v, "requests"));
        }
        /*
         *  The names past max_vhosts were not kept, so the number of names
         *  is a floor then: at least one more.
         */
        BOOL past_cap = json_integer_value(json_object_get(jn_other, "past_cap")) > 0;
        if(past_cap) {
            more++;
        }
        if(more > 0) {
            gbuffer_printf(gbuf,
                "<div style=\"font-size:11px;color:#777;margin-top:4px\">"
                "%s%lld more names answered, with %lld requests in all. A name is "
                "the Host header, which anybody can invent.</div>",
                past_cap? "At least " : "",
                (long long)more, (long long)more_requests
            );
        }
        JSON_DECREF(jn_ranked)
    }

    /*
     *  By hour, as a bar of text. A picture would need an image, and an
     *  image in a mail is a request to a server, which this report does not
     *  make.
     */
    json_t *by_hour = json_object_get(report, "by_hour");
    json_int_t peak = 0;
    json_array_foreach(by_hour, idx, jn_source) {
        if(json_integer_value(jn_source) > peak) {
            peak = json_integer_value(jn_source);
        }
    }
    if(peak > 0) {
        gbuffer_printf(gbuf, "%s",
            "<h3 style=\"font:600 13px sans-serif;margin:18px 0 6px\">By hour</h3>"
            "<table style=\"border-collapse:collapse;font:11px monospace\">"
        );
        json_t *jn_hour;
        json_array_foreach(by_hour, idx, jn_hour) {
            json_int_t v = json_integer_value(jn_hour);
            int width = peak? (int)((v * 260) / peak) : 0;
            gbuffer_printf(gbuf,
                "<tr>"
                "<td style=\"padding:1px 8px 1px 0;color:#777\">%02d</td>"
                "<td style=\"padding:1px 0\">"
                "<div style=\"display:inline-block;height:9px;width:%dpx;"
                "background:#4a7;vertical-align:middle\"></div>"
                "<span style=\"color:#666;padding-left:6px\">%lld</span></td>"
                "</tr>",
                (int)idx, width, (long long)v
            );
        }
        gbuffer_printf(gbuf, "%s", "</table>");
    }

    json_t *top = json_object_get(report, "top");
    top_table(gbuf, "Top paths", json_object_get(top, "paths"), 10);
    top_table(gbuf, "Top 404", json_object_get(top, "not_found"), 10);
    top_table(gbuf, "Top clients", json_object_get(top, "clients"), 10);

    json_t *own_yunos = json_object_get(report, "own_yunos");
    json_int_t own_requests = json_integer_value(json_object_get(own_yunos, "requests"));
    if(own_requests > 0) {
        gbuffer_printf(gbuf,
            "<div style=\"color:#777;font-size:12px;margin-top:4px\">"
            "Not in the table: %lld requests of our yunos, from %lld addresses.</div>",
            (long long)own_requests,
            (long long)json_integer_value(json_object_get(own_yunos, "clients"))
        );
    }

    top_table(gbuf, "Top user agents", json_object_get(top, "agents"), 10);
    top_table(gbuf, "Top referrers", json_object_get(top, "referrers"), 10);

    /*-----------------------------------------------*
     *      4. Server errors, whole
     *-----------------------------------------------*/
    json_t *server_errors = json_object_get(report, "server_errors");
    if(json_array_size(server_errors) > 0) {
        gbuffer_printf(gbuf, "%s",
            "<h3 style=\"font:600 13px sans-serif;margin:18px 0 6px;color:#a00\">"
            "Server errors</h3>"
            "<table style=\"border-collapse:collapse;font:12px monospace\">"
        );
        json_t *jn_err;
        json_array_foreach(server_errors, idx, jn_err) {
            gbuffer_printf(gbuf,
                "<tr>"
                "<td style=\"padding:2px 10px 2px 0;border-bottom:1px solid #f0f0f0;color:#777\">%02lld:00</td>"
                "<td style=\"padding:2px 10px;border-bottom:1px solid #f0f0f0\">%lld</td>"
                "<td style=\"padding:2px 10px;border-bottom:1px solid #f0f0f0\">%s</td>"
                "<td style=\"padding:2px 0;border-bottom:1px solid #f0f0f0\">%s</td>"
                "</tr>",
                (long long)json_integer_value(json_object_get(jn_err, "hour")),
                (long long)json_integer_value(json_object_get(jn_err, "status")),
                html_escape(json_string_value(json_object_get(jn_err, "host")), bf, sizeof(bf)),
                html_escape(json_string_value(json_object_get(jn_err, "path")), bf, sizeof(bf))
            );
        }
        gbuffer_printf(gbuf, "%s", "</table>");
    }

    /*-----------------------------------------------*
     *      5. Error log
     *-----------------------------------------------*/
    json_t *by_signature = json_object_get(errors, "by_signature");
    if(json_array_size(by_signature) > 0) {
        gbuffer_printf(gbuf, "%s",
            "<h3 style=\"font:600 13px sans-serif;margin:18px 0 6px\">Error log</h3>"
            "<table style=\"border-collapse:collapse;font:12px monospace;width:100%\">"
        );
        json_t *jn_sig;
        json_array_foreach(by_signature, idx, jn_sig) {
            gbuffer_printf(gbuf,
                "<tr>"
                "<td style=\"padding:4px 10px 4px 0;border-bottom:1px solid #f0f0f0;"
                "text-align:right;vertical-align:top\"><b>%lld</b></td>"
                "<td style=\"padding:4px 0;border-bottom:1px solid #f0f0f0\">%s"
                "<div style=\"color:#777;font-size:11px;padding-top:2px\">%s &rarr; %s</div>"
                "</td></tr>",
                (long long)json_integer_value(json_object_get(jn_sig, "count")),
                html_escape(json_string_value(json_object_get(jn_sig, "signature")), bf, sizeof(bf)),
                json_string_value(json_object_get(jn_sig, "first")),
                json_string_value(json_object_get(jn_sig, "last"))
            );
        }
        gbuffer_printf(gbuf, "%s", "</table>");
    }

    /*-----------------------------------------------*
     *      6. Probes
     *-----------------------------------------------*/
    if(json_integer_value(json_object_get(probes, "requests")) > 0) {
        gbuffer_printf(gbuf,
            "<h3 style=\"font:600 13px sans-serif;margin:18px 0 6px\">Probes</h3>"
            "<div style=\"font-size:12px;color:#444\">%lld requests from %lld clients. "
            "Banning is fail2ban's job, not this yuno's.</div>",
            (long long)json_integer_value(json_object_get(probes, "requests")),
            (long long)json_integer_value(json_object_get(probes, "clients"))
        );
        top_table(gbuf, "By pattern", json_object_get(probes, "top_patterns"), 10);
        top_table(gbuf, "Top offenders", json_object_get(probes, "top_clients"), 10);
    }

    /*-----------------------------------------------*
     *      Sources
     *-----------------------------------------------*/
    gbuffer_printf(gbuf, "%s",
        "<h3 style=\"font:600 13px sans-serif;margin:18px 0 6px\">Sources</h3>"
        "<table style=\"border-collapse:collapse;font:11px monospace;color:#555\">"
    );
    json_array_foreach(json_object_get(report, "sources"), idx, jn_source) {
        const char *error = json_string_value(json_object_get(jn_source, "error"));
        gbuffer_printf(gbuf,
            "<tr><td style=\"padding:1px 10px 1px 0\">%s</td><td style=\"padding:1px 0\">%s</td></tr>",
            html_escape(json_string_value(json_object_get(jn_source, "file")), bf, sizeof(bf)),
            error? "not read":"read"
        );
        if(!error) {
            /*
             *  What the reader did not take as it was, when there is any:
             *  a line too long, skipped, and a line not UTF-8, repaired.
             */
            char skipped[64] = "";
            json_int_t too_long = json_integer_value(json_object_get(jn_source, "too_long"));
            json_int_t not_utf8 = json_integer_value(json_object_get(jn_source, "not_utf8"));
            if(too_long > 0 || not_utf8 > 0) {
                snprintf(skipped, sizeof(skipped), ", %lld too long, %lld not UTF-8",
                    (long long)too_long, (long long)not_utf8
                );
            }
            gbuffer_printf(gbuf,
                "<tr><td></td><td style=\"padding:0 0 3px;color:#888\">"
                "%lld lines, %lld of this day, %lld unparsed%s</td></tr>",
                (long long)json_integer_value(json_object_get(jn_source, "lines")),
                (long long)json_integer_value(json_object_get(jn_source, "kept")),
                (long long)json_integer_value(json_object_get(jn_source, "unparsed")),
                skipped
            );
        }
    }
    gbuffer_printf(gbuf, "%s", "</table>");

    /*
     *  What fail2ban did, from its own log.
     */
    if(json_is_true(json_object_get(jn_f2b, "read"))) {
        gbuffer_printf(gbuf,
            "<div style=\"font:11px monospace;color:#888;margin-top:4px\">"
            "fail2ban: %lld bans of %lld clients",
            (long long)json_integer_value(json_object_get(jn_f2b, "bans")),
            (long long)json_integer_value(json_object_get(jn_f2b, "banned_clients"))
        );
        const char *jail;
        json_t *jn_count;
        const char *sep = " (";
        json_object_foreach(json_object_get(jn_f2b, "by_jail"), jail, jn_count) {
            gbuffer_printf(gbuf, "%s%s %lld",
                sep, html_escape(jail, bf, sizeof(bf)), (long long)json_integer_value(jn_count)
            );
            sep = ", ";
        }
        gbuffer_printf(gbuf, "%s", json_object_size(json_object_get(jn_f2b, "by_jail")) > 0? ")" : "");
        json_int_t failed = json_integer_value(json_object_get(jn_f2b, "failed"));
        if(failed > 0) {
            gbuffer_printf(gbuf, ", an action failed %lld times", (long long)failed);
        }
        gbuffer_printf(gbuf, "%s", "</div>");
    }

    /*
     *  How the clients were named, so a table with no names says why.
     */
    json_t *jn_whois = json_object_get(report, "whois");
    if(json_is_true(json_object_get(jn_whois, "enabled"))) {
        gbuffer_printf(gbuf,
            "<div style=\"font:11px monospace;color:#888;margin-top:4px\">"
            "whois: %lld from the stored days, %lld looked up, %lld failed</div>",
            (long long)json_integer_value(json_object_get(jn_whois, "cached")),
            (long long)json_integer_value(json_object_get(jn_whois, "looked_up")),
            (long long)json_integer_value(json_object_get(jn_whois, "failed"))
        );
    }

    gbuffer_printf(gbuf,
        "<div style=\"color:#999;font-size:11px;margin-top:20px;"
        "border-top:1px solid #eee;padding-top:8px\">"
        "webstats &middot; the whole record is in <code>get-report "
        "report_date=%s</code></div></div>",
        json_string_value(json_object_get(report, "date"))
    );

    gbuffer_t *bracketed = bracket_ip_literals(gbuf);
    GBUFFER_DECREF(gbuf)
    gbuffer_t *wrapped = break_tag_lines(bracketed);
    GBUFFER_DECREF(bracketed)

    return wrapped;
}

/***************************************************************************
 *  Hand the report to the email service. A report that the service does not
 *  take (its link is down) waits, and goes when the link opens.
 *
 *  The body travels as a string and not as a gbuffer: emailsender turns a
 *  gbuffer into the same string anyway, and a string does not touch the kw
 *  auto-decref of the serialized fields.
 ***************************************************************************/
PRIVATE int send_report(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *email_to = gobj_read_str_attr(gobj, "email_to");
    if(empty_string(email_to)) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_CONFIGURATION,
            "msg",          "%s", "No 'email_to', the report was not sent",
            "date",         "%s", priv->target_date,
            NULL
        );
        return -1;
    }

    const char *email_service = gobj_read_str_attr(gobj, "email_service");
    hgobj gobj_emailsender = gobj_find_service(email_service, FALSE);
    if(!gobj_emailsender) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SERVICE,
            "msg",          "%s", "Email service not found, the report was not sent",
            "service",      "%s", email_service,
            "date",         "%s", priv->target_date,
            NULL
        );
        return -1;
    }

    gbuffer_t *gbuf_body = build_html_report(gobj, priv->jn_report);
    if(!gbuf_body) {
        // Error already logged
        return -1;
    }

    json_t *jn_body = json_stringn(
        gbuffer_cur_rd_pointer(gbuf_body),
        gbuffer_leftbytes(gbuf_body)
    );
    GBUFFER_DECREF(gbuf_body)
    if(!jn_body) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_JSON,
            "msg",          "%s", "The report is not valid UTF-8, it was not sent",
            "date",         "%s", priv->target_date,
            NULL
        );
        return -1;
    }

    /*
     *  The subject carries the day's verdict. A subject that is the same
     *  every morning trains the reader to leave it unopened, which is the
     *  end of a daily report.
     */
    json_t *totals = json_object_get(priv->jn_report, "totals");
    json_t *status = json_object_get(totals, "status");
    json_int_t requests = kw_get_int(gobj, totals, "requests", 0, 0);
    json_int_t s5xx = kw_get_int(gobj, status, "5xx", 0, 0);
    json_int_t nerrors = kw_get_int(gobj,
        json_object_get(priv->jn_report, "errors"), "total", 0, 0
    );

    char day[64];
    snprintf(day, sizeof(day), "%s%s", priv->target_date,
        json_is_true(json_object_get(priv->jn_report, "partial"))? " (so far)" : ""
    );

    char subject[NAME_MAX];
    if(requests == 0 && nerrors == 0) {
        /*
         *  Silence is a failure. A run that read nothing still sends, and
         *  says so in the subject: a report generator that goes quiet when
         *  it breaks cannot be told from a quiet day.
         */
        snprintf(subject, sizeof(subject), "%s %s: NO DATA",
            get_hostname(), day
        );
    } else if(s5xx > 0) {
        snprintf(subject, sizeof(subject), "%s %s: %lld 5xx, %lld requests",
            get_hostname(), day, (long long)s5xx, (long long)requests
        );
    } else {
        snprintf(subject, sizeof(subject), "%s %s: %lld requests, %lld errors",
            get_hostname(), day,
            (long long)requests, (long long)nerrors
        );
    }

    json_t *kw_email = json_pack("{s:s, s:s, s:o, s:b}",
        "to", email_to,
        "subject", subject,
        "body", jn_body,        // owned
        "is_html", 1
    );
    /*
     *  The sender names the machine: the config resolves __hostname__ before
     *  the attr is read, so every node reports under its own address.
     */
    const char *email_from = gobj_read_str_attr(gobj, "email_from");
    if(!empty_string(email_from)) {
        json_object_set_new(kw_email, "from", json_string(email_from));
    }

    if(!priv->jn_mails) {
        priv->jn_mails = json_array();
    }
    json_array_append_new(priv->jn_mails, json_pack("{s:s, s:o}",
        "date", priv->target_date,
        "email", kw_email           // owned
    ));
    send_mails(gobj, gobj_emailsender);
    if(json_array_size(priv->jn_mails) == 0) {
        return 0;
    }

    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_SERVICE,
        "msg",          "%s", "The email service does not take the report: it waits for its link",
        "service",      "%s", email_service,
        "date",         "%s", priv->target_date,
        "waiting",      "%d", (int)json_array_size(priv->jn_mails),
        NULL
    );
    if(!priv->gobj_waited_emailsender) {
        if(gobj_subscribe_event(gobj_emailsender, EV_ON_OPEN, NULL, gobj)) {
            priv->gobj_waited_emailsender = gobj_emailsender;
        } // else Error already logged: the next report tries again
    }
    return 0;
}

/***************************************************************************
 *  Send the reports that wait, in order, until one is not taken
 ***************************************************************************/
PRIVATE void send_mails(hgobj gobj, hgobj gobj_emailsender)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    while(json_array_size(priv->jn_mails) > MAX_MAILS_WAITING) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SERVICE,
            "msg",          "%s", "Too many reports wait for the email service: the oldest is lost",
            "date",         "%s", kw_get_str(gobj, json_array_get(priv->jn_mails, 0), "date", "", KW_REQUIRED),
            NULL
        );
        json_array_remove(priv->jn_mails, 0);
    }

    int sent = 0;
    while(json_array_size(priv->jn_mails) > 0) {
        json_t *kw_email = kw_get_dict(
            gobj, json_array_get(priv->jn_mails, 0), "email", 0, KW_REQUIRED
        );
        if(gobj_send_event(
            gobj_emailsender,
            EV_SEND_EMAIL,
            kw_duplicate(gobj, kw_email),
            gobj
        ) < 0) {
            return;     // Error already logged
        }
        json_array_remove(priv->jn_mails, 0);
        sent++;
    }

    if(priv->gobj_waited_emailsender) {
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "Reports that waited for the email service, sent",
            "reports",      "%d", sent,
            NULL
        );
    }
    forget_mails(gobj);
}

/***************************************************************************
 *  No report waits, and nothing is wanted from the email service
 ***************************************************************************/
PRIVATE void forget_mails(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    JSON_DECREF(priv->jn_mails)
    if(priv->gobj_waited_emailsender) {
        gobj_unsubscribe_event(priv->gobj_waited_emailsender, EV_ON_OPEN, NULL, gobj);
        priv->gobj_waited_emailsender = NULL;
    }
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  The schedule fired: report the day before its SLOT, the day that ended
 *  at the report_hour:report_minute it was armed for. Not the day before
 *  the moment it fires: a timer a second early across midnight (report_hour
 *  0) would report the day before that, and one fired late (a suspended
 *  machine) the day after. Up to 7.25.20 it took time(NULL).
 ***************************************************************************/
PRIVATE int ac_schedule(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char date[DATE_SIZE];
    if(yesterday_of(gobj, priv->schedule_slot, date, sizeof(date)) < 0) {
        // Error already logged
        arm_schedule(gobj);     // do not lose the schedule over one bad day
        KW_DECREF(kw)
        return 0;
    }
    snprintf(priv->served_day, sizeof(priv->served_day), "%s", date);

    start_run(gobj, date, priv->send_email, FALSE, TRUE);   // Error already logged

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The link of the email service opened: the reports that wait go
 ***************************************************************************/
PRIVATE int ac_emailsender_open(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->gobj_waited_emailsender && src == priv->gobj_waited_emailsender) {
        send_mails(gobj, src);
    } else {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "source unknown",
            "event",        "%s", event,
            "src",          "%s", gobj_full_name(src),
            NULL
        );
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  A batch of lines. Keep the ones of the target day.
 ***************************************************************************/
PRIVATE int ac_log_lines(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_file = json_array_get(priv->jn_files, 0);
    const char *kind = kw_get_str(gobj, jn_file, "kind", "", 0);
    BOOL is_access = strcmp(kind, "access")==0;
    BOOL is_fail2ban = strcmp(kind, "fail2ban")==0;

    json_t *jn_lines = kw_get_list(gobj, kw, "lines", 0, 0);

    size_t idx;
    json_t *jn_line;
    json_array_foreach(jn_lines, idx, jn_line) {
        const char *line = json_string_value(jn_line);
        if(!line) {
            continue;
        }
        if(is_access) {
            if(access_line_is_of_day(line, priv->target_date)) {
                priv->cur_kept++;
                accumulate_access_line(gobj, line);      // counts its own failures
            }
        } else if(is_fail2ban) {
            if(strncmp(line, priv->target_date, DATE_SIZE-1) == 0) {
                priv->cur_kept++;
                accumulate_fail2ban_line(gobj, line);
            }
        } else {
            if(error_line_is_of_day(line, priv->target_date) &&
                    error_line_is_warn_or_above(line)) {
                priv->cur_kept++;
                accumulate_error_line(gobj, line);       // counts its own failures
            }
        }
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The file is done.
 *
 *  The reader is NOT destroyed here: this action runs inside the reader's
 *  own publish stack. It is destroyed from the deferred action.
 ***************************************************************************/
PRIVATE int ac_log_eof(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_int_t too_long = kw_get_int(gobj, kw, "too_long", 0, 0);
    json_int_t not_utf8 = kw_get_int(gobj, kw, "not_utf8", 0, 0);
    priv->run_too_long += too_long;
    priv->run_not_utf8 += not_utf8;

    json_t *jn_sources = kw_get_list(gobj, priv->jn_report, "sources", 0, KW_REQUIRED);
    json_array_append_new(jn_sources, json_pack("{s:s, s:I, s:I, s:I, s:I, s:I, s:I}",
        "file", kw_get_str(gobj, kw, "path", "", 0),
        "lines", kw_get_int(gobj, kw, "lines", 0, 0),
        "kept", (json_int_t)priv->cur_kept,
        "unparsed", (json_int_t)priv->cur_unparsed,
        "bytes", kw_get_int(gobj, kw, "bytes", 0, 0),
        "too_long", too_long,
        "not_utf8", not_utf8
    ));

    json_t *jn_file = json_array_get(priv->jn_files, 0);
    if(strcmp(kw_get_str(gobj, jn_file, "kind", "", 0), "fail2ban")==0) {
        priv->fail2ban_read = TRUE;
    }

    gobj_post_event(gobj, EV_NEXT_FILE, 0, gobj);

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The file could not be read.
 *
 *  It is recorded and the run goes on. What must never happen is a report
 *  that does not say which of its sources it did not read.
 ***************************************************************************/
PRIVATE int ac_log_error(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_sources = kw_get_list(gobj, priv->jn_report, "sources", 0, KW_REQUIRED);
    json_array_append_new(jn_sources, json_pack("{s:s, s:s}",
        "file", kw_get_str(gobj, kw, "path", "", 0),
        "error", kw_get_str(gobj, kw, "error", "", 0)
    ));

    /*
     *  The live fail2ban log is the one that must be there: its rotation
     *  can be missing on a node that never rotated, the log itself cannot.
     *  Unreadable is the usual reason, on a node that ships it 0600.
     */
    json_t *jn_file = json_array_get(priv->jn_files, 0);
    if(strcmp(kw_get_str(gobj, jn_file, "kind", "", 0), "fail2ban")==0 &&
            strcmp(kw_get_str(gobj, kw, "path", "", 0),
                gobj_read_str_attr(gobj, "fail2ban_log_path"))==0) {
        JSON_DECREF(priv->jn_fail2ban_error)
        priv->jn_fail2ban_error = json_string(kw_get_str(gobj, kw, "error", "", 0));
    }

    gobj_post_event(gobj, EV_NEXT_FILE, 0, gobj);

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Out of the reader's stack: destroy it and take the next file.
 ***************************************************************************/
PRIVATE int ac_next_file(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->reader) {
        gobj_stop(priv->reader);
        gobj_destroy(priv->reader);
        priv->reader = 0;
    }

    if(json_array_size(priv->jn_files) > 0) {
        json_array_remove(priv->jn_files, 0);
    }

    start_next_file(gobj);      // Error already logged

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Out of the client's stack: destroy the last one and ask for the next
 *  address, or complete the run when none is left.
 ***************************************************************************/
PRIVATE int ac_next_lookup(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    clear_timeout(priv->whois_timer);
    if(priv->gobj_http) {
        gobj_destroy(priv->gobj_http);      // its C_TCP goes with it
        priv->gobj_http = 0;
        priv->gobj_http_tcp = 0;
    }

    if(json_array_size(priv->jn_whois_pending) == 0) {
        complete_run(gobj);     // Error already logged
        KW_DECREF(kw)
        return 0;
    }

    if(empty_string(priv->whois_url)) {
        snprintf(priv->whois_url, sizeof(priv->whois_url), "%s%s",
            gobj_read_str_attr(gobj, "rdap_url"),
            json_string_value(json_array_get(priv->jn_whois_pending, 0))
        );
        priv->whois_hops = 0;
    }

    if(open_whois_client(gobj) < 0) {
        /*
         *  Error already logged. The address is marked and the queue goes
         *  on: a report that stops at a lookup it cannot make is worse than
         *  a report with one row unnamed.
         */
        priv->whois_answered = FALSE;
        priv->whois_stopping = TRUE;        // there is no client to stop
        whois_failed(gobj, "cannot create the client");
        gobj_post_event(gobj, EV_NEXT_LOOKUP, 0, gobj);
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Connected: ask.
 ***************************************************************************/
PRIVATE int ac_whois_open(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->gobj_waited_emailsender && src == priv->gobj_waited_emailsender) {
        return ac_emailsender_open(gobj, event, kw, src);
    }

    if(!priv->whois_answered && !priv->whois_stopping) {
        json_t *kw_request = json_pack("{s:s, s:s, s:{s:s}}",
            "method", "GET",
            "resource", priv->whois_resource,
            "headers",
                "Accept", "application/rdap+json"
        );
        gobj_send_event(src, EV_SEND_MESSAGE, kw_request, gobj);
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The answer of the registry, a redirect to the right one, or a refusal.
 ***************************************************************************/
PRIVATE int ac_whois_message(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->whois_answered || priv->whois_stopping) {
        KW_DECREF(kw)
        return 0;       // a late answer of a lookup already closed by its timeout
    }

    int status = (int)kw_get_int(gobj, kw, "response_status_code", 0, 0);

    if(gobj_trace_level(gobj) & TRACE_WHOIS) {
        gobj_trace_msg(gobj, "webstats: whois answer %d from %s", status, priv->whois_url);
    }

    if(status == 301 || status == 302 || status == 303 || status == 307 || status == 308) {
        /*
         *  The service answers for every address by sending the ones that
         *  are not in its registry to the registry that holds them. The
         *  address stays at the head of the queue and is asked again there.
         */
        const char *location = kw_get_str(gobj,
            kw_get_dict(gobj, kw, "headers", 0, 0), "LOCATION", "", 0
        );
        if(empty_string(location)) {
            whois_failed(gobj, "redirect without a location");
        } else if(priv->whois_hops >= WHOIS_MAX_REDIRECTS) {
            whois_failed(gobj, "too many redirects");
        } else {
            snprintf(priv->whois_url, sizeof(priv->whois_url), "%s", location);
            priv->whois_hops++;
            priv->whois_answered = TRUE;
            request_whois_stop(gobj);
        }

    } else if(status == 200) {
        /*
         *  RDAP answers `application/rdap+json`, which the http parser does
         *  not take for json, so the body arrives as a gbuffer. The kw owns
         *  that gbuffer and frees it with the kw: the parse gets its own
         *  reference.
         */
        json_t *jn_rdap = NULL;
        json_t *jn_body = kw_get_dict_value(gobj, kw, "body", 0, 0);
        if(json_is_object(jn_body)) {
            jn_rdap = json_incref(jn_body);
        } else {
            gbuffer_t *gbuf = (gbuffer_t *)(uintptr_t)kw_get_int(gobj, kw, "gbuffer", 0, 0);
            if(gbuf) {
                jn_rdap = gbuf2json_from_peer(gobj, gbuffer_incref(gbuf), src);
            }
        }

        if(!json_is_object(jn_rdap)) {
            JSON_DECREF(jn_rdap)
            whois_failed(gobj, "the answer is not an RDAP object");
        } else {
            char schema[32], host[NAME_MAX];
            if(parse_url(gobj, priv->whois_url,
                    schema, sizeof(schema),
                    host, sizeof(host),
                    0, 0, 0, 0, 0, 0, FALSE) < 0) {
                host[0] = 0;    // Error already logged
            }
            json_t *jn_whois = whois_of_rdap(jn_rdap, host);
            JSON_DECREF(jn_rdap)
            if(!jn_whois) {
                whois_failed(gobj, "the answer cannot be kept");    // a WARNING, peer data
            } else {
                priv->whois_looked_up++;
                whois_done(gobj, jn_whois);
            }
        }

    } else {
        char reason[64];
        snprintf(reason, sizeof(reason), "http status %d", status);
        whois_failed(gobj, reason);
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The connection closed. After an answer it is the stop that was asked
 *  for, or the registry closing after it spoke; before one, the lookup
 *  failed.
 ***************************************************************************/
PRIVATE int ac_whois_close(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->whois_answered && !priv->whois_stopping) {
        whois_failed(gobj, "closed without an answer");
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Out of the client's stack: stop it. It is destroyed once its socket is
 *  closed, which C_TCP says with EV_STOPPED -- or at once, when it had
 *  nothing in flight and is already stopped.
 ***************************************************************************/
PRIVATE int ac_lookup_done(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*
     *  The timer watches the stop now: a client that never says it stopped
     *  must not hold the daily run in this state for ever.
     */
    set_timeout(priv->whois_timer, gobj_read_integer_attr(gobj, "whois_timeout"));

    if(priv->gobj_http) {
        gobj_stop_tree(priv->gobj_http);
    }

    if(!priv->whois_stopped) {
        if(!priv->gobj_http_tcp || gobj_current_state(priv->gobj_http_tcp) == ST_STOPPED) {
            priv->whois_stopped = TRUE;
            gobj_post_event(gobj, EV_NEXT_LOOKUP, 0, gobj);
        }
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The socket of the client is closed.
 ***************************************************************************/
PRIVATE int ac_whois_stopped(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(src != priv->gobj_http_tcp) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "EV_STOPPED from a gobj that is not the client of the lookup",
            "src",          "%s", gobj_short_name(src),
            NULL
        );
        KW_DECREF(kw)
        return 0;
    }

    if(!priv->whois_stopping) {
        /*
         *  The socket stopped with nobody asking: whatever it was, the
         *  lookup is over.
         */
        whois_failed(gobj, "the client stopped");
    }

    if(!priv->whois_stopped) {
        priv->whois_stopped = TRUE;
        gobj_post_event(gobj, EV_NEXT_LOOKUP, 0, gobj);
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The time of a lookup is over: the registry did not answer, or did not
 *  let the connection go.
 *
 *  C_TCP keeps retrying a connection that fails, and says nothing to this
 *  gobj while it does, so this timer is what ends a lookup to a registry
 *  that is down.
 ***************************************************************************/
PRIVATE int ac_whois_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(src != priv->whois_timer) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "EV_TIMEOUT from a timer that is not the one of the lookups",
            "src",          "%s", gobj_short_name(src),
            NULL
        );
        KW_DECREF(kw)
        return 0;
    }

    if(!priv->whois_stopping) {
        whois_failed(gobj, "timeout");

    } else if(!priv->whois_stopped) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "The client of a lookup did not stop, destroyed anyway",
            "url",          "%s", priv->whois_url,
            NULL
        );
        priv->whois_stopped = TRUE;
        gobj_post_event(gobj, EV_NEXT_LOOKUP, 0, gobj);
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *                          FSM
 ***************************************************************************/
/*---------------------------------------------*
 *          Global methods table
 *---------------------------------------------*/
PRIVATE const GMETHODS gmt = {
    .mt_create  = mt_create,
    .mt_destroy = mt_destroy,
    .mt_start   = mt_start,
    .mt_stop    = mt_stop,
    .mt_play    = mt_play,
    .mt_pause   = mt_pause,
    .mt_writing = mt_writing,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_WEBSTATS);

/*------------------------*
 *      States
 *------------------------*/
GOBJ_DEFINE_STATE(ST_READING);
GOBJ_DEFINE_STATE(ST_LOOKING_UP);
GOBJ_DEFINE_STATE(ST_REPORTING);

/*------------------------*
 *      Events
 *------------------------*/
GOBJ_DEFINE_EVENT(EV_REPORT_READY);
GOBJ_DEFINE_EVENT(EV_NEXT_FILE);
GOBJ_DEFINE_EVENT(EV_NEXT_LOOKUP);
GOBJ_DEFINE_EVENT(EV_LOOKUP_DONE);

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
        {EV_TIMEOUT,                ac_schedule,            0},
        {EV_ON_OPEN,                ac_emailsender_open,    0},
        {0,0,0}
    };
    ev_action_t st_reading[] = {
        {EV_LOG_LINES,              ac_log_lines,           0},
        {EV_LOG_EOF,                ac_log_eof,             0},
        {EV_LOG_ERROR,              ac_log_error,           0},
        {EV_NEXT_FILE,              ac_next_file,           0},
        {EV_ON_OPEN,                ac_emailsender_open,    0},
        {0,0,0}
    };
    ev_action_t st_looking_up[] = {
        {EV_NEXT_LOOKUP,            ac_next_lookup,         0},
        {EV_ON_OPEN,                ac_whois_open,          0},
        {EV_ON_MESSAGE,             ac_whois_message,       0},
        {EV_ON_CLOSE,               ac_whois_close,         0},
        {EV_LOOKUP_DONE,            ac_lookup_done,         0},
        {EV_STOPPED,                ac_whois_stopped,       0},
        {EV_TIMEOUT,                ac_whois_timeout,       0},
        {0,0,0}
    };
    ev_action_t st_reporting[] = {
        {EV_ON_OPEN,                ac_emailsender_open,    0},
        {0,0,0}
    };

    states_t states[] = {
        {ST_IDLE,       st_idle},
        {ST_READING,    st_reading},
        {ST_LOOKING_UP, st_looking_up},
        {ST_REPORTING,  st_reporting},
        {0, 0}
    };

    /*------------------------*
     *      Events
     *------------------------*/
    event_type_t event_types[] = {
        {EV_TIMEOUT,                0},
        {EV_NEXT_FILE,              0},
        {EV_LOG_LINES,              0},
        {EV_LOG_EOF,                0},
        {EV_LOG_ERROR,              0},
        {EV_NEXT_LOOKUP,            0},
        {EV_LOOKUP_DONE,            0},
        {EV_ON_OPEN,                0},
        {EV_ON_MESSAGE,             0},
        {EV_ON_CLOSE,               0},
        {EV_STOPPED,                0},
        {EV_REPORT_READY,           EVF_OUTPUT_EVENT|EVF_NO_WARN_SUBS},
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
        0, // local methods
        attrs_table,
        sizeof(PRIVATE_DATA),
        authz_table,
        command_table,
        s_user_trace_level,
        0 // gcflags
    );
    if(!__gclass__) {
        return -1;
    }

    return 0;
}

/***************************************************************************
 *              Public access
 ***************************************************************************/
PUBLIC int register_c_webstats(void)
{
    return create_gclass(C_WEBSTATS);
}
