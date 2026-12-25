/***********************************************************************
 *          C_AGENT.C
 *          Agent GClass.
 *
 *          Yuneta Agent, the first authority of realms and yunos in a host
 *
 *          Copyright (c) 2016 Niyamaka.
 *          Copyright (c) 2025-2026, ArtGins.
 *          All Rights Reserved.
***********************************************************************/
#include <time.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <grp.h>
#include <errno.h>
#include <unistd.h>
#include <limits.h>
#include <pwd.h>
#include <signal.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/file.h>
#include <dirent.h>
#include <ctype.h>

#include <c_pty.h>
#include "c_agent.h"
#include "agent_treedb.h"
#include "audit_record.h"
#include "dir_listing.h"
#include "file_content.h"
#include "find_new_yunos.h"
#include "node_certs.h"
#include "node_alerts.h"
#include "node_ports.h"
#include "webserver.h"
#include "node_sample.h"
#include "restart_plan.h"
#include "store_path.h"
#include "watch_request.h"
#include "yuno_config_file.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define SDATA_GET_ID(hs)  kw_get_str(gobj, (hs), "id", "", KW_REQUIRED)
#define SDATA_GET_STR(hs, field)  kw_get_str(gobj, (hs), (field), "", KW_REQUIRED)
#define SDATA_GET_INT(hs, field)  kw_get_int(gobj, (hs), (field), 0, KW_REQUIRED)
#define SDATA_GET_BOOL(hs, field)  kw_get_bool(gobj, (hs), (field), 0, KW_REQUIRED)
#define SDATA_GET_ITER(hs, field)  kw_get_list(gobj, (hs), (field), 0, KW_REQUIRED)
#define SDATA_GET_JSON(hs, field)  kw_get_dict_value(gobj, (hs), (field), 0, KW_REQUIRED)

#define SDATA_SET_STR(hs, key, value) json_object_set_new((hs), (key), json_string(value))
#define SDATA_SET_INT(hs, key, value) json_object_set_new((hs), (key), json_integer(value))
#define SDATA_SET_BOOL(hs, key, value) json_object_set_new((hs), (key), value?json_true():json_false())
#define SDATA_SET_JSON(hs, key, value) json_object_set((hs), (key), value)
#define SDATA_SET_JSON_NEW(hs, key, value) json_object_set_new((hs), (key), value)

#define AUDIT_TTY_BURST_SECONDS 60  // console writes: one record per burst, see audit_tty_command()
#define MAX_FAILED_YUNOS_NAMED  50  // the answer of kill-yuno names these, and counts the rest
#define ANSWER_DROP_LOG_INTERVAL_MS (10*1000)   // one WARNING of each kind of answer dropped per interval
#define SDK_VERSION_MAX         32  // the text of a version of the SDK
#define YUNO_STATUS_TEXT_MAX    512 // a text of the status of a yuno (busy_detail, ...), kept capped
#define ANSWER_NAME_SHOWN       129 // a requester's name of an answer, as a log shows it: masked, capped
#define CERT_SYNC_EXIT_BUSY     75  // copy-certs.sh: another run holds its lock, nothing copied (EX_TEMPFAIL)
#define CERT_SYNC_BUSY_WARN_TICKS 3 // ticks in a row with the lock taken before ONE WARNING (45 min at 900 s)

/*
 *  restart-agent22: agent22's binary, its unit, the pid file its worker
 *  writes (in or out of the unit), and the lock a build-package job holds
 *  while it runs (that job replaces both agents on disk)
 */
#define AGENT22_BINARY          "/yuneta/agent/yuneta_agent22"
#define AGENT22_ROLE            "yuneta_agent22"
#define AGENT22_UNIT            "yuneta_agent22.service"
#define AGENT22_PID_FILE        "/yuneta/realms/agent/yuneta_agent22.pid"
#define BUILD_PACKAGE_LOCK      "/yuneta/agent/build-package/lock"


/***************************************************************************
 *              Structures
 ***************************************************************************/
/*
 *  Answers that come to the agent and go nowhere: what a peer sent, logged
 *  with a brake (log_answer_dropped())
 */
typedef enum {
    ANSWER_DROP_NOT_FROM_LINK,  // names a requester of a link, and did not come from a link
    ANSWER_DROP_NOT_FROM_YUNO,  // a reading or a publication of a yuno, not from that yuno
    ANSWER_DROP_NO_REQUESTER,   // its requester is no channel of the agent, nor a link
    ANSWER_DROP_NO_ROUTE_BACK,  // no hop under the agent's own: no route back to its requester
    ANSWER_DROP_ACK_NOT_FROM_YUNO,  // an ack of play / pause, not from a yuno's channel
    ANSWER_DROP_TTY_NOT_FROM_CONSOLE,   // an event of a console (EV_TTY_*), not from a console
    ANSWER_DROP_REQUEST_NOT_BY_COMMAND, // a request of the agent (EV_READ_FILE...) not by its command
    ANSWER_DROP_KINDS
} answer_drop_kind_t;

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE const char *sequence_name(hgobj gobj);
PRIVATE const char *last_failure_cause(void);
PRIVATE int delete_node_of_a_command(
    hgobj gobj,
    const char *topic_name,
    json_t *kw,
    json_t *jn_options,
    hgobj src
);
PRIVATE void add_failed_yuno_to_list(gbuffer_t *gbuf, int n_failed, const char *id, const char *cause);
PRIVATE void close_failed_yunos_list(gbuffer_t *gbuf, int n_failed);
PRIVATE int is_yuneta_agent(pid_t pid);
PRIVATE void remove_pid_file(void);
PRIVATE long agent22_unit_pid(hgobj gobj);
PRIVATE BOOL agent22_runs(void);
PRIVATE int build_package_lock_held(hgobj gobj);
PRIVATE int restart_agent22_unit(hgobj gobj);
PRIVATE json_t *yuno_basic_information(hgobj gobj, const char *cmd);
PRIVATE uint64_t long_reference(void);

PRIVATE char *yuneta_repos_yuno_dir(
    char *bf,
    int bfsize,
    json_t *jn_tags,  // not owned
    const char *yuno_role,
    const char *yuno_version,
    BOOL create
);
PRIVATE char *yuneta_repos_yuno_file(
    char* bf_,
    int bfsize,
    json_t* jn_tags, // not owned
    const char* yuno_role,
    const char* yuno_version,
    const char *filename,
    BOOL create
);
PRIVATE BOOL is_safe_binary_name(hgobj gobj, const char *what, const char *name);
PRIVATE char *store_key_path(
    hgobj gobj,
    const char *name,
    const char *group,
    char *bf,
    size_t bfsize,
    json_t **why
);
PRIVATE char *binary_version_dir(
    hgobj gobj,
    char *bf,
    int bfsize,
    json_t *jn_tags, // not owned
    const char *role,
    const char *version
);
PRIVATE json_t *get_yuno_realm(hgobj gobj, json_t *yuno);
PRIVATE char * build_yuno_private_domain(hgobj gobj, json_t *yuno, char *bf, int bfsize);
PRIVATE int remove_saved_attrs_of_yuno(hgobj gobj, json_t *yuno);
PRIVATE int build_role_plus_name(hgobj gobj, char *bf, int bf_len, json_t *yuno);
PRIVATE int build_role_plus_id(hgobj gobj, char *bf, int bf_len, json_t *yuno);
PRIVATE char * build_yuno_bin_path(hgobj gobj, json_t *yuno, char *bf, int bfsize, BOOL create_dir);
PRIVATE int remove_temp_config_files_of_yunos(hgobj gobj);
PRIVATE int refresh_leaf_roles(hgobj gobj);
PRIVATE char * build_yuno_log_path(hgobj gobj, json_t *yuno, char *bf, int bfsize, BOOL create_dir);
PRIVATE void sort_yunos_by_start_priority(hgobj gobj, json_t *iter, BOOL ascending);
PRIVATE int run_yuno(
    hgobj gobj,
    json_t *yuno,
    hgobj src
);
PRIVATE BOOL is_launching(hgobj gobj, const char *yuno_id);
PRIVATE void note_yuno_open(
    hgobj gobj,
    const char *yuno_id,
    pid_t pid,
    json_int_t launch_id,
    BOOL launched_by_agent,
    const char *yuno_release,
    const char *yuno_startdate
);
PRIVATE json_t *find_living_yuno_pids(hgobj gobj, json_t *yuno);
PRIVATE json_t *get_yuno_config(hgobj gobj, json_t *yuno, BOOL quiet);
PRIVATE BOOL yuno_lives_unregistered(hgobj gobj, json_t *yuno);
PRIVATE BOOL is_yuno_process(json_t *jn_pids, pid_t pid);
PRIVATE void send_stop_before_kill(json_t *jn_pids);
PRIVATE const char *highest_release(hgobj gobj, json_t *instances, const char *primary_release);
PRIVATE BOOL yuno_is_busy(hgobj gobj, const char *yuno_id);
PRIVATE void add_busy_yuno(hgobj gobj, json_t *jn_busy, json_t *yuno);
PRIVATE json_t *status_text(json_t *kw, const char *key);
PRIVATE json_t *status_alerts(json_t *kw);
PRIVATE void alerts_from_status(hgobj gobj, const char *yuno_id, const char *yuno, json_t *jn_status);
PRIVATE void end_alerts_of_yuno(hgobj gobj, const char *yuno_id);
PRIVATE void yuno_is_down(hgobj gobj, json_t *yuno, BOOL down);
PRIVATE void retry_alerts_email(hgobj gobj, json_t *yuno);
PRIVATE void end_alerts_of_gone_yunos(hgobj gobj);
PRIVATE void arm_alerts_email(hgobj gobj);
PRIVATE void send_alerts_email(hgobj gobj);
PRIVATE void alerts_email_answer(hgobj gobj, const char *yuno_id, BOOL queued, const char *comment);
PRIVATE json_t *busy_yunos_of(hgobj gobj, json_t *iter, BOOL app);
PRIVATE json_t *busy_yunos_to_restart(hgobj gobj, BOOL all, BOOL to_snap);
PRIVATE json_t *busy_yunos_response(hgobj gobj, const char *cmd, json_t *jn_busy, json_t *kw);
PRIVATE void keep_min_sdk(hgobj gobj, const char *yuno_id, const char *min_sdk_version);
PRIVATE json_t *refuse_snap_of_older_sdk(hgobj gobj, const char *cmd, json_t *kw);
PRIVATE json_int_t orderly_stop_timeout(hgobj gobj);
PRIVATE void watch_orderly_stop(hgobj gobj, json_t *yuno, json_t *jn_pids);
PRIVATE void orderly_stop_deadline(hgobj gobj);
PRIVATE void kill_refused_card_pid(hgobj gobj, json_t *yuno, const char *yuno_id, pid_t pid);
PRIVATE json_t *signal_unconnected_yunos(hgobj gobj, json_t *kw_filter, BOOL app, int signal2kill, int *not_signalled, hgobj src);
PRIVATE void kill_yuno_unregistered(hgobj gobj, json_t *yuno, json_t *jn_killed);
PRIVATE void restart_wait_tick(hgobj gobj);
PRIVATE int read_process_stat(hgobj gobj, pid_t pid, char *state, pid_t *ppid, uint64_t *start_time);
PRIVATE BOOL process_is_gone(hgobj gobj, pid_t pid, uint64_t start_time);
PRIVATE void restart_spare_tick(hgobj gobj);
PRIVATE BOOL launch_spared_yuno(hgobj gobj, const char *yuno_id, json_t *jn_pids);
PRIVATE void forget_spared_yuno(hgobj gobj, const char *yuno_id);
PRIVATE void hold_restarted_yuno(hgobj gobj, const char *yuno_id, BOOL only_waited, const char *why);
PRIVATE void unhold_restarted_yuno(hgobj gobj, const char *yuno_id, const char *why);
PRIVATE void launch_enabled_yuno(hgobj gobj, json_t *yuno, BOOL spare_the_living);
PRIVATE int kill_yuno(
    hgobj gobj,
    json_t *yuno
);
PRIVATE int play_yuno(
    hgobj gobj,
    json_t *yuno,
    json_t *kw,
    hgobj src
);
PRIVATE int pause_yuno(
    hgobj gobj,
    json_t *yuno,
    json_t *kw,
    hgobj src
);
PRIVATE json_t *global_trace_levels_asked(const char *level);
PRIVATE int send_global_trace_to_yuno(
    hgobj gobj,
    hgobj channel_gobj,
    const char *level,
    BOOL set,
    json_t *kw
);
PRIVATE int trace_on_yuno(
    hgobj gobj,
    json_t *yuno,
    json_t *kw,
    json_t *jn_levels,
    hgobj src
);
PRIVATE int trace_off_yuno(
    hgobj gobj,
    json_t *yuno,
    json_t *kw,
    hgobj src
);
PRIVATE json_t *unreached_yunos_response(
    hgobj gobj,
    const char *what,
    json_t *jn_unreached,
    int sent,
    json_t *kw
);
PRIVATE void join_yuno_ids(json_t *jn_ids, char *bf, size_t bfsize);
PRIVATE json_t *trace_yunos_response(
    hgobj gobj,
    const char *cmd,
    json_t *jn_unreached,
    int sent,
    json_t *jn_data,
    json_t *kw
);
PRIVATE int command_to_yuno(
    hgobj gobj,
    json_t *yuno,
    const char* command,
    json_t* kw,
    hgobj src
);
PRIVATE int stats_to_yuno(
    hgobj gobj, json_t *yuno, const char* stats, json_t* kw, hgobj src
);
PRIVATE int authzs_to_yuno(
    hgobj gobj, json_t *yuno, json_t* kw, hgobj src
);
PRIVATE int audit_command_cb(const char *command, json_t *kw, void *user_data);
PRIVATE void write_audit_records(hgobj gobj, json_t *jn_records);
PRIVATE int audit_newfile_cb(void *user_data, const char *old_filename, const char *new_filename);
PRIVATE int remove_old_audit_files(hgobj gobj);

PRIVATE int build_release_name(
    hgobj gobj, char *bf, int bfsize, json_t *hs_binary, json_t *hs_config
);

PRIVATE int register_public_services(
    hgobj gobj,
    json_t *yuno, // not owned
    json_t *hs_binary, // not owned
    json_t *hs_realm // not owned
);
PRIVATE int restart_nodes(hgobj gobj, BOOL all);
PRIVATE void note_killed(hgobj gobj, json_t *jn_killed, const char *yuno_id, json_t *jn_pids);

PRIVATE int add_console_in_input_gate(hgobj gobj, const char *name, hgobj src);
PRIVATE int add_console_route(
    hgobj gobj,
    const char *name,
    json_t *jn_console,
    hgobj src,
    json_t *kw
);
PRIVATE int delete_console(hgobj gobj, const char *name, hgobj gate_gone);
PRIVATE int delete_consoles_on_disconnection(hgobj gobj, hgobj gobj_channel);
PRIVATE const char *console_route_name(hgobj src, char *bf, size_t bfsize);
PRIVATE hgobj console_route_gate(hgobj gobj, json_t *jn_route);
PRIVATE void send_tty_close_to_requester(hgobj gobj, const char *name, json_t *kw, hgobj src);
PRIVATE BOOL console_route_of_its_session(json_t *jn_route, hgobj gate);
PRIVATE BOOL console_gate_listening(hgobj gate);
PRIVATE BOOL console_route_listening(
    hgobj gobj,
    const char *name,
    json_t *jn_route,
    hgobj gate,
    gobj_event_t event
);
PRIVATE int send_console_event(
    hgobj gobj,
    gobj_event_t event,
    json_t *jn_data,
    json_t *jn_route,
    hgobj gate
);
PRIVATE int remove_console_route(
    hgobj gobj,
    const char *name,
    json_t *jn_console,
    const char *route_name,
    hgobj gate,
    BOOL tell
);
PRIVATE hgobj console_route_transport(hgobj gate);
PRIVATE void console_hold_pause(
    hgobj gobj,
    const char *name,
    json_t *jn_route,
    hgobj transport,
    hgobj gobj_console
);
PRIVATE void console_release_pause(hgobj gobj, json_t *jn_route, hgobj transport);
PRIVATE void console_update_pause(hgobj gobj, const char *name, json_t *jn_console);
PRIVATE void console_arm_pause_timer(hgobj gobj);
PRIVATE int console_pause_deadline(hgobj gobj);
PRIVATE BOOL console_route_freezes_others(
    hgobj gobj,
    json_t *jn_console,
    const char *route_name
);
PRIVATE void console_review_freezes(hgobj gobj, json_t *jn_console);
PRIVATE BOOL requester_is_listening(hgobj gobj, hgobj requester, gobj_event_t event);
PRIVATE json_int_t requester_session(hgobj gobj, hgobj src);
PRIVATE json_t *take_run_requester(hgobj gobj, json_t *yuno, json_int_t launch_id, BOOL for_play);
PRIVATE hgobj answer_requester(
    hgobj gobj,
    gobj_event_t event,
    const char *dst_service,
    json_t *kw,
    hgobj src,
    BOOL *for_agent
);
PRIVATE BOOL answer_is_of_its_yuno(hgobj gobj, gobj_event_t event, json_t *jn_md, json_t *kw);
PRIVATE const char *ack_yuno_id(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src);
PRIVATE BOOL tty_event_from_console(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src);
PRIVATE BOOL request_from_command(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src);
PRIVATE void log_answer_dropped(
    hgobj gobj,
    answer_drop_kind_t kind,
    const char *msg,
    gobj_event_t event,
    const char *name_key,
    const char *name,
    json_t *kw,
    hgobj src
);
PRIVATE int watch_rearm_timer(hgobj gobj);
PRIVATE int watch_tick(hgobj gobj, const char *only_route);
PRIVATE void watch_node_readings(hgobj gobj, const char *only_route, json_t *jn_pids);
PRIVATE int publications_arm(hgobj gobj, json_t *yuno, const char *yuno_id, json_t *jn_services);
PRIVATE BOOL publication_is_on(hgobj gobj, const char *yuno_id, const char *service);
PRIVATE int publications_stop(hgobj gobj, const char *yuno_id);
PRIVATE int publication_answer(hgobj gobj, json_t *jn_publish_md, json_t *kw);
PRIVATE int publication_ask(hgobj gobj, json_t *yuno, const char *yuno_id, const char *service, json_int_t pid, BOOL stop);
GOBJ_DECLARE_EVENT(EV_WATCH_READING);
GOBJ_DECLARE_EVENT(EV_CLOSE_CONSOLE);
GOBJ_DECLARE_EVENT(EV_HASH_BINARY);
PRIVATE int watch_answer(hgobj gobj, json_t *jn_watch_md, json_t *kw);
PRIVATE int delete_watch_of_channel(hgobj gobj, hgobj channel_gobj);
PRIVATE int get_last_public_port(hgobj gobj);

/***************************************************************************
 *              Resources
 ***************************************************************************/


/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
PRIVATE int atexit_registered = 0; /* Register atexit just 1 time. */
PRIVATE const char *pidfile = "/yuneta/realms/agent/yuneta_agent.pid";

// Let insecure connection
PRIVATE char agent_filter_chain_config[]= "\
{                                           \n\
    'services': [                           \n\
        {                                   \n\
            'name': 'agent_client',         \n\
            'gclass': 'C_IEVENT_CLI',       \n\
            'as_service': true,             \n\
            'autostart': true,              \n\
            'kw': {                         \n\
                'remote_yuno_name': '',                 \n\
                'remote_yuno_role': 'yuneta_agent',           \n\
                'remote_yuno_service': 'agent',         \n\
                'extra_info': {                             \n\
                    'realm_id': '%s',                       \n\
                    'yuno_id': '%s'                         \n\
                }                                           \n\
            },                                          \n\
            'children': [                               \n\
                {                                       \n\
                    'name': 'agent_client',             \n\
                    'gclass': 'C_IOGATE',               \n\
                    'kw': {                             \n\
                    },                                  \n\
                    'children': [                           \n\
                        {                                   \n\
                            'name': 'agent_client',         \n\
                            'gclass': 'C_CHANNEL',          \n\
                            'kw': {                         \n\
                            },                              \n\
                            'children': [                   \n\
                                {                           \n\
                                    'name': 'agent_client',     \n\
                                    'gclass': 'C_WEBSOCKET',    \n\
                                    'children': [                           \n\
                                        {                                   \n\
                                            'name': 'agent_client',         \n\
                                            'gclass': 'C_TCP',              \n\
                                            'kw': {                         \n\
                                                'url':'ws://127.0.0.1:1991' \n\
                                            }                               \n\
                                        }                                   \n\
                                    ]                                       \n\
                                }    \n\
                            ]    \n\
                        }    \n\
                    ]    \n\
                }    \n\
            ]    \n\
        }    \n\
    ]    \n\
}    \n\
";

PRIVATE json_t *cmd_help(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_authzs(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_list_consoles(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_open_console(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_close_console(hgobj gobj, const char *cmd, json_t *kw, hgobj src);

PRIVATE json_t *cmd_run_yuno(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_kill_yuno(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_play_yuno(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_pause_yuno(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_enable_yuno(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_disable_yuno(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_trace_on_yuno(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_trace_off_yuno(hgobj gobj, const char *cmd, json_t *kw, hgobj src);

PRIVATE json_t *cmd_dir_yuneta(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_dir_realms(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_dir_logs(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_dir_local_data(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_dir_repos(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_dir_store(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_replicate_node(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_replicate_binaries(hgobj gobj, const char *cmd, json_t *kw, hgobj src);

PRIVATE json_t *cmd_list_public_services(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_update_public_service(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_delete_public_service(hgobj gobj, const char *cmd, json_t *kw, hgobj src);

PRIVATE json_t *cmd_list_realms(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_check_realm(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_create_realm(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_update_realm(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_delete_realm(hgobj gobj, const char *cmd, json_t *kw, hgobj src);

PRIVATE json_t *cmd_list_binaries(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_install_binary(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_update_binary(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_delete_binary(hgobj gobj, const char *cmd, json_t *kw, hgobj src);

PRIVATE json_t *cmd_list_configs(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_create_config(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_update_config(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_delete_config(hgobj gobj, const char *cmd, json_t *kw, hgobj src);

PRIVATE json_t *cmd_top_yunos(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_check_yunos(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_list_alerts(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_list_yunos(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_find_new_yunos(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_create_yuno(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_delete_yuno(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_set_tag(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_set_multiple(hgobj gobj, const char *cmd, json_t *kw, hgobj src);

PRIVATE json_t *cmd_command_yuno(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_stats_yuno(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_watch_yuno_stats(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_crash_yuno(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_check_store(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_check_store_status(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_delete_store(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_authzs_yuno(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_command_agent(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_stats_agent(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_set_graceful_kill(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_set_qkill(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_check_json(hgobj gobj, const char *cmd, json_t *kw, hgobj src);

PRIVATE json_t *cmd_snap_content(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_list_snaps(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_shoot_snap(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_activate_snap(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_deactivate_snap(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_remove_snap(hgobj gobj, const char *cmd, json_t *kw, hgobj src);

PRIVATE json_t *cmd_realms_instances(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_yunos_instances(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_binaries_instances(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_check_binaries(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_check_binaries_status(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE void end_check_binaries(hgobj gobj, const char *state);
PRIVATE json_t *cmd_configs_instances(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_public_services_instances(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_list_listening_ports(hgobj gobj, const char *cmd, json_t *kw, hgobj src);

PRIVATE json_t *cmd_ping(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_uuid(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_restart_agent22(hgobj gobj, const char *cmd, json_t *kw, hgobj src);

PRIVATE json_t *cmd_cert_sync_now(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_cert_sync_status(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_info_certs(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *build_certs_inventory(hgobj gobj, json_int_t warn_days, json_t *jn_unread);
PRIVATE json_t *read_webserver_confs(hgobj gobj, json_t *jn_unread);
PRIVATE json_t *cmd_webserver_status(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_list_webserver_confs(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_test_webserver(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_reload_webserver(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_read_webserver_conf(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_write_webserver_conf(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_delete_webserver_conf(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_restore_webserver_conf(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_confirm_webserver_conf(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_list_webserver_backups(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_certbot_status(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_list_certbot_certs(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_issue_cert(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_renew_certs(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_delete_cert(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_install_cert(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_list_store_keys(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_create_store_key(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_rotate_store_key(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_delete_store_key(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_node_wrap_key(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_export_store_key(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_import_store_key(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_certs_job_status(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_set_certbot_account(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_set_certbot_credentials(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_upload_gui(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_rollback_gui(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_delete_gui(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_list_guis(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE int webserver_revert_pending(hgobj gobj, const char *why);

PRIVATE int cert_sync_tick(hgobj gobj);
PRIVATE int cert_sync_arm_timer(hgobj gobj);
PRIVATE int cert_sync_broadcast_reload(hgobj gobj);
PRIVATE int webserver_paths(hgobj gobj, char *conf_dir, size_t conf_dir_size, char *pid_file, size_t pid_file_size);
PRIVATE int reload_webserver_if_ours(hgobj gobj, const char *why);

PRIVATE sdata_desc_t pm_help[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "cmd",          0,              0,          "command about you want help"),
SDATAPM (DTP_INTEGER,   "level",        0,              0,          "command search level in childs"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_check_binaries[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "id",           0,              0,          "Check only the binaries of this role"),
SDATAPM (DTP_STRING,    "version",      0,              0,          "Check only the binaries of this version"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_list_binaries[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "id",           0,              0,          "Id"),
SDATAPM (DTP_STRING,    "version",      0,              0,          "Version"),
SDATAPM (DTP_STRING,    "tags",         0,              0,          "tags"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_list_configs[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "id",           0,              0,          "Id"),
SDATAPM (DTP_STRING,    "name",         0,              0,          "Name"),
SDATAPM (DTP_STRING,    "version",      0,              0,          "Version"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_list_realms[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "id",           0,              0,          "Id"),
SDATAPM (DTP_STRING,    "realm_owner",  0,              0,          "Realm Owner"),
SDATAPM (DTP_STRING,    "realm_role",   0,              0,          "Realm Role"),
SDATAPM (DTP_STRING,    "realm_name",   0,              0,          "Realm Name"),
SDATAPM (DTP_STRING,    "realm_env",    0,              0,          "Environment"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_check_realm[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "id",           0,              0,          "Id"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_create_realm[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "id",           0,              0,          "Id"),
SDATAPM (DTP_STRING,    "realm_owner",  0,              0,          "Realm Owner"),
SDATAPM (DTP_STRING,    "realm_role",   0,              0,          "Realm Role"),
SDATAPM (DTP_STRING,    "realm_name",   0,              0,          "Realm Name"),
SDATAPM (DTP_STRING,    "realm_env",    0,              0,          "Environment"),
SDATAPM (DTP_STRING,    "bind_ip",      0,              0,          "Ip to be bind by the Realm services"),
SDATAPM (DTP_JSON,      "range_ports",  0,              0,          "Ports of the public services of the realm: [[first, last], port, ...]. Without it, the agent's range_ports"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_update_realm[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "id",           0,              0,          "Id (required)"),
SDATAPM (DTP_STRING,    "bind_ip",      0,              0,          "Ip to be bind by the Realm"),
SDATAPM (DTP_JSON,      "range_ports",  0,              0,          "Ports of the public services of the realm: [[first, last], port, ...]; [] to use the agent's range_ports"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_del_realm[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "id",           0,              0,          "Id (required)"),
SDATAPM (DTP_STRING,    "version",      0,              0,          "realm version"),
SDATAPM (DTP_BOOLEAN,   "force",        0,              0,          "Force delete"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_public_services[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "id",           0,              0,          "Id"),
SDATAPM (DTP_STRING,    "service",      0,              0,          "Service"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_webserver_conf_name[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "name",         0,              0,          "nginx.conf or conf.d/<name>.conf"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_write_webserver_conf[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "name",         0,              0,          "nginx.conf or conf.d/<name>.conf"),
SDATAPM (DTP_STRING,    "content64",    0,              0,          "The new file, in base64"),
SDATAPM (DTP_STRING,    "sha256",       0,              0,          "The sha256 of the file as it was read (read-webserver-conf), empty for a new file: a file changed since then is not written"),
SDATAPM (DTP_INTEGER,   "confirm_within",0,             "0",        "Seconds to confirm the change (confirm-webserver-conf), or it is put back. 0: no confirmation"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_delete_webserver_conf[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "name",         0,              0,          "conf.d/<name>.conf"),
SDATAPM (DTP_STRING,    "sha256",       0,              0,          "The sha256 of the file as it was read: a file changed since then is not deleted"),
SDATAPM (DTP_INTEGER,   "confirm_within",0,             "0",        "Seconds to confirm the change (confirm-webserver-conf), or it is put back. 0: no confirmation"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_restore_webserver_conf[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "name",         0,              0,          "nginx.conf or conf.d/<name>.conf"),
SDATAPM (DTP_STRING,    "backup",       0,              0,          "The backup to put back (list-webserver-backups)"),
SDATAPM (DTP_STRING,    "sha256",       0,              0,          "The sha256 of the file as it is now, empty when it is not there"),
SDATAPM (DTP_INTEGER,   "confirm_within",0,             "0",        "Seconds to confirm the change (confirm-webserver-conf), or it is put back. 0: no confirmation"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_issue_cert[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "cert_name",    0,              0,          "The name of the certificate in certbot and in the store"),
SDATAPM (DTP_STRING,    "domains",      0,              0,          "Its domains, separated by blanks or commas (*.example.com for a wildcard, dns only)"),
SDATAPM (DTP_STRING,    "challenge",    0,              "dns",      "dns (the plugin of set-certbot-credentials) or webroot (/var/lib/yuneta/acme-webroot, root's, served by each vhost at /.well-known/acme-challenge/)"),
SDATAPM (DTP_BOOLEAN,   "staging",      0,              0,          "The staging server of Let's Encrypt (a certificate no browser trusts)"),
SDATAPM (DTP_BOOLEAN,   "dry_run",      0,              0,          "A test: nothing is saved"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_renew_certs[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "cert_name",    0,              0,          "One certificate, or empty for all that are due"),
SDATAPM (DTP_BOOLEAN,   "dry_run",      0,              0,          "A test of every renewal: nothing is saved"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_delete_cert[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "name",         0,              0,          "The name of the certificate (info-certs, store node)"),
SDATAPM (DTP_BOOLEAN,   "force",        0,              0,          "Delete it although something uses it (used_by of info-certs)"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_store_key[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "name",         0,              0,          "The name of the keys: the file <store_keys_dir>/<name>.keys, of [A-Za-z0-9._-]"),
SDATAPM (DTP_STRING,    "group",        0,              0,          "The keys of a group of the store <name>, not those of the store: the file <store_keys_dir>/<name>.groups/<group>.keys. A group is named as the store names it (with the group \"{key}\" of a topic it is a key: AA:BB:CC:01, user@example.com): the name of a file, with no '/' and not starting with '.'"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_export_store_key[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "name",         0,              0,          "The name of the keys (list-store-keys)"),
SDATAPM (DTP_STRING,    "group",        0,              0,          "The keys of a group of the store <name>, not those of the store"),
SDATAPM (DTP_JSON,      "recipient",    0,              0,          "The public key of who gets the keys, as node-wrap-key of its node answers it: {\"alg\": \"X25519MLKEM768\", \"public\": \"<base64>\"}"),
SDATAPM (DTP_STRING,    "fingerprint",  0,              0,          "The fingerprint of that public key, as node-wrap-key says it ON THE NODE OF THE RECIPIENT. Read it there by a way you trust (its console), not by the channel the public key came by: a public key changed on its way would get the keys, and its fingerprint is not this one. The keys are wrapped only for the public key of this fingerprint"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_import_store_key[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "name",         0,              0,          "The name of the keys to make. A name that exists is refused"),
SDATAPM (DTP_STRING,    "group",        0,              0,          "The keys of a group of the store <name>, not those of the store"),
SDATAPM (DTP_JSON,      "wrapped",      0,              0,          "The wrapped keys, as export-store-key answered them for the public key of THIS node: {\"wrap\": 1, \"alg\", \"kem\", \"nonce\", \"data\"}"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_list_store_keys[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "name",         0,              0,          "List the keys of the groups of the store <name> (<store_keys_dir>/<name>.groups), not the keys of the stores"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_delete_store_key[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "name",         0,              0,          "The name of the keys (list-store-keys)"),
SDATAPM (DTP_STRING,    "group",        0,              0,          "The keys of a group of the store <name>, not those of the store"),
SDATAPM (DTP_BOOLEAN,   "force",        0,              0,          "Required: yes, every record encrypted with these keys is lost for good"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_install_cert[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "name",         0,              0,          "The name in the store: <name>.crt, private/<name>.key, <name>.chain"),
SDATAPM (DTP_STRING,    "crt64",        0,              0,          "The certificate (PEM, the fullchain) in base64"),
SDATAPM (DTP_STRING,    "key64",        SDF_SECRET,     0,          "Its private key (PEM) in base64"),
SDATAPM (DTP_STRING,    "chain64",      0,              0,          "Its chain (PEM) in base64, optional"),
SDATAPM (DTP_BOOLEAN,   "replace",      0,              0,          "Replace a certificate of that name"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_certs_job_status[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_INTEGER,   "lines",        0,              "40",       "Lines of the journal of the jobs (1-1000)"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_set_certbot_account[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "email",        0,              0,          "The email of the account of certbot"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_set_certbot_credentials[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "plugin",       0,              0,          "The dns plugin of certbot: dns-ovh, dns-cloudflare, dns-route53, dns-digitalocean, dns-google, dns-rfc2136"),
SDATAPM (DTP_STRING,    "content64",    SDF_SECRET,     0,          "Its credentials file (the .ini of the plugin) in base64"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_upload_gui[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "fqdn",         0,              0,          "The vhost: the bundle goes to <gui_dir>/<fqdn>"),
SDATAPM (DTP_STRING,    "sha256",       0,              0,          "The sha256 of the whole tar.gz"),
SDATAPM (DTP_INTEGER,   "size",         0,              0,          "The size of the whole tar.gz"),
SDATAPM (DTP_INTEGER,   "offset",       0,              "0",        "Where this part goes: 0 for the first, the size sent so far for the next"),
SDATAPM (DTP_STRING,    "content64",    0,              0,          "This part of the tar.gz, in base64 (the whole file for a single part)"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_gui_fqdn[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "fqdn",         0,              0,          "The vhost (<gui_dir>/<fqdn>)"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_delete_gui[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "fqdn",         0,              0,          "The vhost (<gui_dir>/<fqdn>)"),
SDATAPM (DTP_BOOLEAN,   "force",        0,              0,          "Delete it although a vhost of the web server serves it (root or alias)"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_info_certs[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_INTEGER,   "warn_days",    0,              "21",       "A certificate with fewer days left is said expiring (certbot renews at 30)"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_list_listening_ports[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "id",           0,              0,          "Yuno id"),
SDATAPM (DTP_STRING,    "realm_id",     0,              0,          "Realm id"),
SDATAPM (DTP_STRING,    "yuno_role",    0,              0,          "Yuno role"),
SDATAPM (DTP_STRING,    "yuno_name",    0,              0,          "Yuno name"),
SDATAPM (DTP_BOOLEAN,   "all",          0,              0,          "Also the listening sockets of the node that no yuno holds"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_authzs[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "authz",        0,              0,          "permission to search"),
SDATAPM (DTP_STRING,    "service",      0,              0,          "Service where to search the permission. If empty print all service's permissions"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_command_agent[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "command",      0,              0,          "Command to be executed in agent"),
SDATAPM (DTP_STRING,    "service",      0,              0,          "Service of agent where execute the command"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_stats_agent[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "stats",        0,              0,          "Statistic to be executed in agent"),
SDATAPM (DTP_STRING,    "service",      0,              0,          "Service of agent where execute the statistic"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_running_keys[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "id",           0,              0,          "Id of yuno"),
SDATAPM (DTP_STRING,    "realm_id",     0,              0,          "Realm Id"),
SDATAPM (DTP_STRING,    "yuno_role",    0,              0,          "Yuno Role"),
SDATAPM (DTP_STRING,    "yuno_name",    0,              0,          "Yuno Name"),
SDATAPM (DTP_STRING,    "yuno_release", 0,              0,          "Yuno Release"),
SDATAPM (DTP_STRING,    "yuno_tag",     0,              0,          "Yuno Tag"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_run_yuno[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "id",           0,              0,          "Id of yuno"),
SDATAPM (DTP_STRING,    "realm_id",     0,              0,          "Realm Id"),
SDATAPM (DTP_STRING,    "yuno_role",    0,              0,          "Yuno Role"),
SDATAPM (DTP_STRING,    "yuno_name",    0,              0,          "Yuno Name"),
SDATAPM (DTP_STRING,    "yuno_release", 0,              0,          "Yuno Release"),
SDATAPM (DTP_STRING,    "yuno_tag",     0,              0,          "Yuno Tag"),
SDATAPM (DTP_BOOLEAN,   "play",         0,              "1",        "Auto-play on connect (set play=0 to only launch; issue play-yuno later)"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_kill_yuno[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "id",           0,              0,          "Id of yuno"),
SDATAPM (DTP_STRING,    "realm_id",     0,              0,          "Realm Id"),
SDATAPM (DTP_STRING,    "yuno_role",    0,              0,          "Yuno Role"),
SDATAPM (DTP_STRING,    "yuno_name",    0,              0,          "Yuno Name"),
SDATAPM (DTP_STRING,    "yuno_release", 0,              0,          "Yuno Release"),
SDATAPM (DTP_STRING,    "yuno_tag",     0,              0,          "Yuno Tag"),
SDATAPM (DTP_BOOLEAN,   "app",          0,              0,          "Kill app yunos (id>=1000)"),
SDATAPM (DTP_BOOLEAN,   "force",        0,              0,          "kill with SIGKILL instead of SIGQUIT"),
SDATAPM (DTP_BOOLEAN,   "ignore_busy",  0,              "0",        "Kill also a yuno that says it is busy (busy of check-yunos). Without it nothing is killed when one of the yunos matched is busy"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_list_yunos[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "id",           0,              0,          "Id"),
SDATAPM (DTP_STRING,    "realm_id",     0,              0,          "Realm Id"),
SDATAPM (DTP_STRING,    "yuno_role",    0,              0,          "Yuno role"),
SDATAPM (DTP_STRING,    "yuno_name",    0,              0,          "Yuno name"),
SDATAPM (DTP_STRING,    "yuno_release", 0,              0,          "Yuno Release"),
SDATAPM (DTP_STRING,    "yuno_tag",     0,              0,          "Yuno Tag"),
SDATAPM (DTP_BOOLEAN,   "yuno_running", 0,              0,          "True if yuno is running"),
SDATAPM (DTP_BOOLEAN,   "yuno_playing", 0,              0,          "True if yuno is playing"),
SDATAPM (DTP_BOOLEAN,   "yuno_disabled",0,              0,          "True if yuno is disabled"),
SDATAPM (DTP_BOOLEAN,   "must_play",    0,              0,          "True if yuno must play"),
SDATAPM (DTP_STRING,    "role_version", 0,              0,          "Role version"),
SDATAPM (DTP_STRING,    "name_version", 0,              0,          "Name version"),
SDATAPM (DTP_BOOLEAN,   "traced",       0,              0,          "True if yuno is tracing"),
SDATAPM (DTP_BOOLEAN,   "yuno_multiple",0,              0,          "True if yuno can have multiple instances with same name"),
SDATAPM (DTP_BOOLEAN,   "global",       0,              0,          "Yuno with public service (False: bind to 127.0.0.1, True: bind to realm ip)"),
SDATAPM (DTP_BOOLEAN,   "webix",        0,              0,          "List in webix format [{id,value}]"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_check_yunos[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "realm_id",     0,              0,          "Check only the yunos of this realm"),
SDATAPM (DTP_INTEGER,   "since",        0,              "0",        "Count the opens and the restarts after this time (epoch). 0: since the last launch by the agent"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_play_yuno[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "id",           0,              0,          "Id of yuno"),
SDATAPM (DTP_STRING,    "realm_id",     0,              0,          "Realm Id"),
SDATAPM (DTP_STRING,    "yuno_role",    0,              0,          "Yuno Role"),
SDATAPM (DTP_STRING,    "yuno_name",    0,              0,          "Yuno Name"),
SDATAPM (DTP_STRING,    "yuno_release", 0,              0,          "Yuno Release"),
SDATAPM (DTP_STRING,    "yuno_tag",     0,              0,          "Yuno Tag"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_pause_yuno[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "id",           0,              0,          "Id of yuno"),
SDATAPM (DTP_STRING,    "realm_id",     0,              0,          "Realm Id"),
SDATAPM (DTP_STRING,    "yuno_role",    0,              0,          "Yuno Role"),
SDATAPM (DTP_STRING,    "yuno_name",    0,              0,          "Yuno Name"),
SDATAPM (DTP_STRING,    "yuno_release", 0,              0,          "Yuno Release"),
SDATAPM (DTP_STRING,    "yuno_tag",     0,              0,          "Yuno Tag"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_enable_yuno[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "id",           0,              0,          "Id of yuno"),
SDATAPM (DTP_STRING,    "realm_id",     0,              0,          "Realm Id"),
SDATAPM (DTP_STRING,    "yuno_role",    0,              0,          "Yuno Role"),
SDATAPM (DTP_STRING,    "yuno_name",    0,              0,          "Yuno Name"),
SDATAPM (DTP_STRING,    "yuno_release", 0,              0,          "Yuno Release"),
SDATAPM (DTP_STRING,    "yuno_tag",     0,              0,          "Yuno Tag"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_disable_yuno[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "id",           0,              0,          "Id of yuno"),
SDATAPM (DTP_STRING,    "realm_id",     0,              0,          "Realm Id"),
SDATAPM (DTP_STRING,    "yuno_role",    0,              0,          "Yuno Role"),
SDATAPM (DTP_STRING,    "yuno_name",    0,              0,          "Yuno Name"),
SDATAPM (DTP_STRING,    "yuno_release", 0,              0,          "Yuno Release"),
SDATAPM (DTP_STRING,    "yuno_tag",     0,              0,          "Yuno Tag"),
SDATAPM (DTP_BOOLEAN,   "ignore_busy",  0,              "0",        "Disable also a yuno that says it is busy (busy of check-yunos). Without it nothing changes when one of them is busy, and they are answered in data"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_trace_on_yuno[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "level",        0,              0,          "Global trace level(s) to set in the yuno, comma separated (machine, ev_kw, ...); without it, the list"),
SDATAPM (DTP_STRING,    "id",           0,              0,          "Id of yuno"),
SDATAPM (DTP_STRING,    "realm_id",     0,              0,          "Realm Id"),
SDATAPM (DTP_STRING,    "yuno_role",    0,              0,          "Yuno Role"),
SDATAPM (DTP_STRING,    "yuno_name",    0,              0,          "Yuno Name"),
SDATAPM (DTP_STRING,    "yuno_release", 0,              0,          "Yuno Release"),
SDATAPM (DTP_STRING,    "yuno_tag",     0,              0,          "Yuno Tag"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_trace_off_yuno[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "id",           0,              0,          "Id of yuno"),
SDATAPM (DTP_STRING,    "realm_id",     0,              0,          "Realm Id"),
SDATAPM (DTP_STRING,    "yuno_role",    0,              0,          "Yuno Role"),
SDATAPM (DTP_STRING,    "yuno_name",    0,              0,          "Yuno Name"),
SDATAPM (DTP_STRING,    "yuno_release", 0,              0,          "Yuno Release"),
SDATAPM (DTP_STRING,    "yuno_tag",     0,              0,          "Yuno Tag"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_authz_command_yuno[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "service",      0,              0,          "Service of the yuno that gets the command"),
SDATAPM (DTP_STRING,    "command",      0,              0,          "Name of the inner command (the first word of its line)"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_command_yuno[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "id",           0,              0,          "Id of yuno"),
SDATAPM (DTP_STRING,    "command",      0,              0,          "Command to be executed in matched yunos"),
SDATAPM (DTP_STRING,    "service",      0,              0,          "Service of yuno where execute the command"),
SDATAPM (DTP_STRING,    "realm_id",     0,              0,          "Realm Id"),
SDATAPM (DTP_STRING,    "yuno_role",    0,              0,          "Yuno Role"),
SDATAPM (DTP_STRING,    "yuno_name",    0,              0,          "Yuno Name"),
SDATAPM (DTP_STRING,    "yuno_release", 0,              0,          "Yuno Release"),
SDATAPM (DTP_STRING,    "yuno_tag",     0,              0,          "Yuno Tag"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_stats_yuno[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "id",           0,              0,          "Id of yuno"),
SDATAPM (DTP_STRING,    "stats",        0,              0,          "Statistic to be executed in matched yunos"),
SDATAPM (DTP_STRING,    "service",      0,              0,          "Target service (default: matched yuno_role; pass `__yuno__` to query the top C_YUNO attrs)"),
SDATAPM (DTP_STRING,    "realm_id",     0,              0,          "Realm Id"),
SDATAPM (DTP_STRING,    "yuno_role",    0,              0,          "Yuno Role"),
SDATAPM (DTP_STRING,    "yuno_name",    0,              0,          "Yuno Name"),
SDATAPM (DTP_STRING,    "yuno_release", 0,              0,          "Yuno Release"),
SDATAPM (DTP_STRING,    "yuno_tag",     0,              0,          "Yuno Tag"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_watch_yuno_stats[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "ids",          0,              "",         "Yuno ids to watch, comma separated. `id:service` reads that service's counters instead of the one named as the role"),
SDATAPM (DTP_INTEGER,   "period",       0,              "2000",     "Milliseconds between two readings (never under watch_min_period)"),
SDATAPM (DTP_BOOLEAN,   "stop",         0,              "0",        "Stop the watch of this requester"),
SDATAPM (DTP_BOOLEAN,   "node",         0,              "0",        "Also a reading of the machine (kind node) and one of the process of each watched yuno that runs (kind proc), each period"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_crash_yuno[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "id",           0,              "",         "Id of the yuno"),
SDATAPM (DTP_STRING,    "signal",       0,              "SEGV",     "SEGV (a crash), KILL (what the OOM killer sends) or ABRT (an abort)"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_check_store[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "path",         0,              "",         "Directory of a timeranger2 topic in /yuneta/store: relative to it, or absolute"),
SDATAPM (DTP_INTEGER,   "expected",     0,              "0",        "Distinct sequences the test sent, all keys together (0: not checked)"),
SDATAPM (DTP_STRING,    "seq_field",    0,              "seq",      "Field with the sequence number"),
SDATAPM (DTP_STRING,    "seq_scope",    0,              "key",      "key: one sequence per key; topic: one for the whole topic"),
SDATAPM (DTP_STRING,    "rkey",         0,              "",         "Check only the keys matching this regular expression (POSIX extended)"),
SDATAPM (DTP_INTEGER,   "list_max",     0,              "5",        "Examples listed per defect"),
SDATAPM (DTP_STRING,    "store_key",    0,              "",         "Name of the keys of an encrypted store (see list-store-keys). Without it the check of an encrypted topic ends in ERROR"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_check_store_status[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "job",          0,              "",         "Job of check-store (empty: the last one)"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_delete_store[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "path",         0,              "",         "Directory to delete, in /yuneta/store: relative to it, or absolute"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_authzs_yuno[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "id",           0,              0,          "Id of yuno"),
SDATAPM (DTP_STRING,    "authz",        0,              0,          "permission to search"),
SDATAPM (DTP_STRING,    "service",      0,              0,          "Service of yuno where search the permission"),
SDATAPM (DTP_STRING,    "realm_id",     0,              0,          "Realm Id"),
SDATAPM (DTP_STRING,    "yuno_role",    0,              0,          "Yuno Role"),
SDATAPM (DTP_STRING,    "yuno_name",    0,              0,          "Yuno Name"),
SDATAPM (DTP_STRING,    "yuno_release", 0,              0,          "Yuno Release"),
SDATAPM (DTP_STRING,    "yuno_tag",     0,              0,          "Yuno Tag"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_set_tag[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "id",           0,              0,          "Id of yuno"),
SDATAPM (DTP_STRING,    "tag",          0,              0,          "New Yuno Tag"),
SDATAPM (DTP_STRING,    "realm_id",     0,              0,          "Realm Id"),
SDATAPM (DTP_STRING,    "yuno_role",    0,              0,          "Yuno Role"),
SDATAPM (DTP_STRING,    "yuno_name",    0,              0,          "Yuno Name"),
SDATAPM (DTP_STRING,    "yuno_release", 0,              0,          "Yuno Release"),
SDATAPM (DTP_STRING,    "yuno_tag",     0,              0,          "Yuno Tag"),
SDATAPM (DTP_BOOLEAN,   "yuno_running", 0,              0,          "Yuno running"),
SDATAPM (DTP_BOOLEAN,   "yuno_disabled",0,              0,          "Yuno disabled"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_set_multiple[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "id",           0,              0,          "Id of yuno"),
SDATAPM (DTP_BOOLEAN,   "yuno_multiple",0,              0,          "New multiple set"),
SDATAPM (DTP_STRING,    "realm_id",     0,              0,          "Realm Id"),
SDATAPM (DTP_STRING,    "yuno_role",    0,              0,          "Yuno Role"),
SDATAPM (DTP_STRING,    "yuno_name",    0,              0,          "Yuno Name"),
SDATAPM (DTP_STRING,    "yuno_release", 0,              0,          "Yuno Release"),
SDATAPM (DTP_STRING,    "yuno_tag",     0,              0,          "Yuno Tag"),
SDATAPM (DTP_BOOLEAN,   "yuno_running", 0,              0,          "Yuno running"),
SDATAPM (DTP_BOOLEAN,   "yuno_disabled",0,              0,          "Yuno disabled"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_write_tty[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "name",         0,              0,          "Name of console"),
SDATAPM (DTP_STRING,    "content64",    SDF_SECRET,     0,          "Content64 data to write to tty: keystrokes, a typed password among them"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_read_json[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "filename",      0,              0,         "Filename to read"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_read_file[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "filename",      0,              0,         "Filename to read"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_read_binary_file[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "filename",      0,              0,         "Filename to read"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_dir[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "subdirectory", 0,              0,          "Subdirectory wanted"),
SDATAPM (DTP_STRING,    "match",        0,              0,          "Pattern to match"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_logs[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "id",           0,              0,          "Id of yuno"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_local_data[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "id",           0,              0,          "Id of yuno"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_replicate_node[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "id",           0,              0,          "Id"),
SDATAPM (DTP_STRING,    "realm_id",     0,              0,          "Realm Id"),
SDATAPM (DTP_STRING,    "url",          0,              0,          "Url of node where replicate/upgrade"),
SDATAPM (DTP_STRING,    "filename",     0,              0,          "Filename where save replicate/upgrade"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_replicate_binaries[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "id",           0,              0,          "Binary role you want replicate"),
SDATAPM (DTP_STRING,    "url",          0,              0,          "Url of node where replicate binaries"),
SDATAPM (DTP_STRING,    "filename",     0,              0,          "Filename where save the replicate"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_update_service[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_JSON,      "__filter__",   0,              0,          "Filter to match records"),
SDATAPM (DTP_STRING,    "id",           0,              0,          "Id (required)"),
SDATAPM (DTP_STRING,    "version",      0,              0,          "binary version"),
SDATAPM (DTP_STRING,    "ip",           0,              0,          "Ip assigned"),
SDATAPM (DTP_INTEGER,   "port",         0,              0,          "Port assigned"),
SDATAPM (DTP_STRING,    "url",          0,              0,          "Url assigned"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_del_service[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "id",           0,              0,          "Id (required)"),
SDATAPM (DTP_STRING,    "version",      0,              0,          "service version"),
SDATAPM (DTP_BOOLEAN,   "force",        0,              0,          "Force delete"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_install_binary[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "id",           0,              0,          "Id"),
SDATAPM (DTP_STRING,    "content64",    0,              0,          "yuno binary content in base64. Use content64=$$(role) or content64=full-path"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_update_binary[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "id",           0,              0,          "Id"),
SDATAPM (DTP_STRING,    "content64",    0,              0,          "yuno binary content in base64. Use content64=$$(role) or content64=full-path"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_delete_binary[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "id",           0,              0,          "Id (required)"),
SDATAPM (DTP_STRING,    "version",      0,              0,          "Binary version: that version alone; none, or the primary's, deletes every version"),
SDATAPM (DTP_BOOLEAN,   "force",        0,              0,          "Force delete: in use, or tagged by a snap"),
SDATAPM (DTP_BOOLEAN,   "record_only",  0,              0,          "Delete the record only, its files stay: the way to remove a record with an unsafe name"),
SDATA_END()
};


PRIVATE sdata_desc_t pm_create_config[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "id",           0,              0,          "Id"),
SDATAPM (DTP_STRING,    "content64",    SDF_SECRET,     0,          "Content in base64: a configuration, its credentials among it"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_edit_config[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "id",           0,              0,          "Id"),
SDATAPM (DTP_STRING,    "version",      0,              0,          "configuration version"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_view_config[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "id",           0,              0,          "Id"),
SDATAPM (DTP_STRING,    "version",      0,              0,          "configuration version"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_update_config[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "id",           0,              0,          "Id"),
SDATAPM (DTP_STRING,    "version",      0,              0,          "configuration version"),
SDATAPM (DTP_STRING,    "content64",    SDF_SECRET,     0,          "Content in base64: a configuration, its credentials among it"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_delete_config[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "id",           0,              0,          "Id (required)"),
SDATAPM (DTP_STRING,    "version",      0,              0,          "Config version: that version alone; none, or the primary's, deletes every version"),
SDATAPM (DTP_BOOLEAN,   "force",        0,              0,          "Force delete"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_find_new_yunos[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_BOOLEAN,   "create",       0,              0,          "Create new found yunos"),
SDATAPM (DTP_BOOLEAN,   "force",        0,              0,          "Take a release that does NOT move forward"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_create_yuno[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "id",           0,              0,          "Id"),

SDATAPM (DTP_STRING,    "realm_id",     0,              0,          "Realm id"),
SDATAPM (DTP_STRING,    "yuno_role",    0,              0,          "Yuno role"),
SDATAPM (DTP_STRING,    "role_version", 0,              0,          "Role version"),
SDATAPM (DTP_STRING,    "yuno_name",    0,              0,          "Yuno name"),
SDATAPM (DTP_STRING,    "name_version", 0,              0,          "Name version"),
SDATAPM (DTP_STRING,    "yuno_tag",     0,              0,          "Yuno Tag"),

SDATAPM (DTP_BOOLEAN,   "yuno_disabled",0,              0,          "True if yuno is disabled"),
SDATAPM (DTP_BOOLEAN,   "must_play",    0,              0,          "True if yuno must play"),
SDATAPM (DTP_BOOLEAN,   "yuno_multiple",0,              0,          "True if yuno can have multiple instances with same name"),
SDATAPM (DTP_BOOLEAN,   "global",       0,              0,          "Yuno with public service (False: bind to 127.0.0.1, True: bind to realm ip)"),
SDATAPM (DTP_INTEGER,   "start_priority",0,             0,          "Launch tier (0..9, ascending); inherited on version bump"),
SDATAPM (DTP_INTEGER,   "sched_priority",0,             0,          "sched_setscheduler priority (applied only when cpu_core > 0)"),
SDATAPM (DTP_INTEGER,   "cpu_core",     0,              0,          "CPU core to pin to (0 = no pinning)"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_delete_yuno[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "id",           0,              0,          "Id (required)"),
SDATAPM (DTP_STRING,    "realm_id",     0,              0,          "Realm id"),
SDATAPM (DTP_STRING,    "yuno_role",    0,              0,          "Yuno role"),
SDATAPM (DTP_STRING,    "role_version", 0,              0,          "Role version"),
SDATAPM (DTP_STRING,    "yuno_name",    0,              0,          "Yuno name"),
SDATAPM (DTP_STRING,    "name_version", 0,              0,          "Name version"),
SDATAPM (DTP_STRING,    "yuno_tag",     0,              0,          "Yuno Tag"),
SDATAPM (DTP_STRING,    "yuno_release", 0,              0,          "Yuno release; if given, delete that exact release (not with whole)"),
SDATAPM (DTP_BOOLEAN,   "whole",        0,              0,          "Delete the WHOLE yuno and all of its releases (not with yuno_release)"),
SDATAPM (DTP_BOOLEAN,   "force",        0,              0,          "Force delete (bypass the snap-tag guard; does NOT imply whole)"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_check_json[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_INTEGER, "max_refcount",   0,              "0",        "Also report the jsons held more than this many times (0: only the corrupted ones)"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_snap_content[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "snap_id",      0,              0,          "Snap id (numeric, as listed by `snaps`)"),
SDATAPM (DTP_STRING,    "id",           0,              0,          "Snap id (alias of snap_id)"),
SDATAPM (DTP_STRING,    "name",         0,              0,          "Snap name (resolved to its id)"),
SDATAPM (DTP_STRING,    "topic_name",   0,              0,          "Topic name (optional: omit to list which records of every topic the snap tags, without their content)"),
SDATAPM (DTP_BOOLEAN,   "with_file",    0,              0,          "Without topic_name: add the file of each record"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_remove_snap[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "name",         0,              0,          "Snap name"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_shoot_snap[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "name",         0,              0,          "Snap name"),
SDATAPM (DTP_STRING,    "description",  0,              0,          "Snap description"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_activate_snap[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "name",         0,              0,          "Snap name"),
SDATAPM (DTP_BOOLEAN,   "all",          0,              "0",        "Restart every yuno, not only the ones whose launch changes"),
SDATAPM (DTP_BOOLEAN,   "ignore_busy",  0,              "0",        "Go on also when a yuno of the node says it is busy (busy of check-yunos). Without it nothing changes then"),
SDATAPM (DTP_BOOLEAN,   "ignore_min_sdk",0,             "0",        "Go on also when the snap would start a yuno with a binary of an SDK that cannot open its stores (min_sdk_version of check-yunos). Without it nothing changes then"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_deactivate_snap[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_BOOLEAN,   "all",          0,              "0",        "Restart every yuno, not only the ones whose launch changes"),
SDATAPM (DTP_BOOLEAN,   "ignore_busy",  0,              "0",        "Restart also a yuno that says it is busy (busy of check-yunos). Without it nothing changes when a yuno to restart is busy"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_open_console[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "name",         0,              "",         "Name of console"),
SDATAPM (DTP_STRING,    "process",      0,              "bash",     "Process to execute"),
SDATAPM (DTP_STRING,    "cwd",          0,              0,          "Current work directory"),
SDATAPM (DTP_INTEGER,   "cx",           0,              "80",       "Columns"),
SDATAPM (DTP_INTEGER,   "cy",           0,              "24",       "Rows"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_close_console[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "name",         0,              "",         "Name of console"),
SDATA_END()
};

PRIVATE const char *a_help[] = {"h", "?", 0};
PRIVATE const char *a_edit_config[] = {"EV_EDIT_CONFIG", 0};
PRIVATE const char *a_view_config[] = {"EV_VIEW_CONFIG", 0};
PRIVATE const char *a_edit_yuno_config[] = {"EV_EDIT_YUNO_CONFIG", 0};
PRIVATE const char *a_view_yuno_config[] = {"EV_VIEW_YUNO_CONFIG", 0};
PRIVATE const char *a_read_json[] = {"EV_READ_JSON", 0};
PRIVATE const char *a_read_file[] = {"EV_READ_FILE", 0};
PRIVATE const char *a_read_binary_file[] = {"EV_READ_BINARY_FILE", 0};
PRIVATE const char *a_read_running_keys[] = {"EV_READ_RUNNING_KEYS", 0};
PRIVATE const char *a_read_running_bin[] = {"EV_READ_RUNNING_BIN", 0};
PRIVATE const char *a_write_tty[] = {"EV_WRITE_TTY", 0};

PRIVATE const char *a_top_yunos[] = {"t", 0};

PRIVATE const char *a_create_config[] = {"install-config", 0};

PRIVATE const char *a_list_yunos[] = {"1", 0};
PRIVATE const char *a_list_binaries[] = {"2", 0};
PRIVATE const char *a_list_configs[] = {"3", 0};
PRIVATE const char *a_list_realms[] = {"4", 0};
PRIVATE const char *a_list_public_services[] = {"5", 0};

PRIVATE const char *a_yunos_instances[] = {"11", 0};
PRIVATE const char *a_binaries_instances[] = {"22", 0};
PRIVATE const char *a_configs_instances[] = {"33", 0};
PRIVATE const char *a_realms_instances[] = {"44", 0};
PRIVATE const char *a_public_services_instances[] = {"55", 0};
PRIVATE const char *a_uuid[] = {"uuid", 0};

PRIVATE sdata_desc_t command_table[] = {
/*-CMD2--type-----------name----------------flag----------------alias---------------items-----------json_fn---------description---------- */
SDATACM2 (DTP_SCHEMA,   "help",             SDF_AUTHZ_X,        a_help,             pm_help,        cmd_help,       "Command's help"),
SDATACM2 (DTP_SCHEMA,   "authzs",           SDF_WILD_CMD|SDF_AUTHZ_X,       0,                  pm_authzs,      cmd_authzs,     "Authorization's help"),

SDATACM2 (DTP_SCHEMA,   "",                 0,                  0,                  0,              0,              "\nAgent\n-----"),
SDATACM2 (DTP_SCHEMA,   "command-agent",    SDF_WILD_CMD|SDF_AUTHZ_X,       0,                  pm_command_agent,cmd_command_agent,"Command to agent. WARNING: parameter's keys are not checked"),
SDATACM2 (DTP_SCHEMA,   "stats-agent",      SDF_WILD_CMD|SDF_AUTHZ_X,       0,                  pm_stats_agent, cmd_stats_agent, "Get statistics of agent"),
SDATACM2 (DTP_SCHEMA,   "set-graceful-kill",SDF_AUTHZ_X,        0,                  0,              cmd_set_graceful_kill, "Set kill mode = graceful (SIGQUIT, yuno shuts down itself)"),
SDATACM2 (DTP_SCHEMA,   "set-quick-kill",   SDF_AUTHZ_X,        0,                  0,              cmd_set_qkill,  "Kill yunos with SIGKILL, quick kill"),
SDATACM2 (DTP_SCHEMA,   "ping",             SDF_AUTHZ_X,        0,                  0,   cmd_ping,       "Ping command"),
SDATACM2 (DTP_SCHEMA,   "node-uuid",        SDF_AUTHZ_X,        a_uuid,             0,   cmd_uuid,       "Get uuid of node"),
SDATACM2 (DTP_SCHEMA,   "check-json",       SDF_AUTHZ_X,        0,                  pm_check_json,  cmd_check_json, "Check json refcounts"),
SDATACM2 (DTP_SCHEMA,   "restart-agent22",  SDF_AUTHZ_X,        0,                  0,              cmd_restart_agent22, "Restart agent22 in its systemd unit (yuneta_agent22.service) with the binary on disk (/yuneta/agent/yuneta_agent22), or start it when it does not run. Nothing is uploaded: on a node that builds from source the build puts the new agent22 there. Refused while a build-package job runs, when the binary on disk is not an agent22, and when agent22 runs outside its unit. It answers before agent22 is back"),

SDATACM2 (DTP_SCHEMA,   "",                 0,                  0,                  0,              0,              "\nCertificates\n------------"),
SDATACM2 (DTP_SCHEMA,   "cert-sync-now",    SDF_AUTHZ_X,        0,                  0,              cmd_cert_sync_now,"Run cert auto-sync immediately (copy letsencrypt + reload every yuno)"),
SDATACM2 (DTP_SCHEMA,   "cert-sync-status", SDF_AUTHZ_X,        0,                  0,              cmd_cert_sync_status,"Show cert auto-sync state (last check, last action, failures)"),
SDATACM2 (DTP_SCHEMA,   "list-certbot-certs",SDF_AUTHZ_X,       0,                  0,              cmd_list_certbot_certs,"The certificates of certbot on this node (read by /usr/libexec/yuneta/node-certs): name, challenge, dates, and whether the store has the same copy"),
SDATACM2 (DTP_SCHEMA,   "certbot-status",   SDF_AUTHZ_X,        0,                  0,              cmd_certbot_status,"certbot on this node: its version, the account, the dns plugin, whether its credentials are there"),
SDATACM2 (DTP_SCHEMA,   "issue-cert",       SDF_AUTHZ_X,        0,                  pm_issue_cert,  cmd_issue_cert, "A new certificate of Let's Encrypt, by certbot as root in a transient unit (node-certs); then copied to the store. The answer comes at once: certs-job-status says how it went"),
SDATACM2 (DTP_SCHEMA,   "renew-certs",      SDF_AUTHZ_X,        0,                  pm_renew_certs, cmd_renew_certs,"certbot renew (one or all), as root in a transient unit. dry_run=1 tests every renewal. certs-job-status says how it went"),
SDATACM2 (DTP_SCHEMA,   "delete-cert",      SDF_AUTHZ_X,        0,                  pm_delete_cert, cmd_delete_cert,"Delete a certificate of the store, and its lineage of certbot when it has one. Refused while something uses it (used_by), unless force=1"),
SDATACM2 (DTP_SCHEMA,   "install-cert",     SDF_AUTHZ_X,        0,                  pm_install_cert,cmd_install_cert,"Put in the store a certificate of another CA (not of certbot) with its key, checked to be its pair, and reload what uses the store"),
SDATACM2 (DTP_SCHEMA,   "certs-job-status", SDF_AUTHZ_X,        0,                  pm_certs_job_status,cmd_certs_job_status,"How the last job of issue-cert, renew-certs or delete-cert went: its result and the journal of its unit"),
SDATACM2 (DTP_SCHEMA,   "set-certbot-account",SDF_AUTHZ_X,      0,                  pm_set_certbot_account,cmd_set_certbot_account,"The email of the account of certbot for issue-cert"),
SDATACM2 (DTP_SCHEMA,   "set-certbot-credentials",SDF_AUTHZ_X,  0,                  pm_set_certbot_credentials,cmd_set_certbot_credentials,"The credentials of the dns plugin, kept by root (/etc/yuneta/certbot/<plugin>.ini, 0600). The lineages that read them from another file are pointed there, and an identical copy in the store goes"),
SDATACM2 (DTP_SCHEMA,   "info-certs",       SDF_AUTHZ_X,        0,                  pm_info_certs,  cmd_info_certs, "The certificates of the node (cert_sync_store_dir and agent_certs_dir): dates, status, key, chain, and the yunos whose configuration names them"),

SDATACM2 (DTP_SCHEMA,   "",                 0,                  0,                  0,              0,              "\nStore keys\n----------"),
SDATACM2 (DTP_SCHEMA,   "list-store-keys",  SDF_AUTHZ_X,        0,                  pm_list_store_keys, cmd_list_store_keys,"The keys of the encrypted stores of the node (store_keys_dir): for each file its name, its path (the keys_file of a C_TRANGER), its key versions and the current one, and how many groups of the store have keys (name=<store> lists them). Never a key"),
SDATACM2 (DTP_SCHEMA,   "create-store-key", SDF_AUTHZ_X,        0,                  pm_store_key,   cmd_create_store_key,"Make the keys of an encrypted store: a new file <name>.keys with one random key, mode 0600. A name that exists is refused. Put its path in the keys_file of the tranger of the yuno. A lost file is lost data: keep a copy of it away from the backup of the store"),
SDATACM2 (DTP_SCHEMA,   "rotate-store-key", SDF_AUTHZ_X,        0,                  pm_store_key,   cmd_rotate_store_key,"Add a key version to the keys <name>, the new current one. The old versions stay, to read the old records. Then reload-keys in the tranger of each yuno of the store: the replicas first, the master last"),
SDATACM2 (DTP_SCHEMA,   "delete-store-key", SDF_AUTHZ_X,        0,                  pm_delete_store_key, cmd_delete_store_key,"Delete the keys <name>. Every record encrypted with them is lost for good, in the store and in each copy of it. The keys of the groups of the store are not deleted: the answer says how many are left, delete each one with group=. force=1 is required"),
SDATACM2 (DTP_SCHEMA,   "node-wrap-key",    SDF_AUTHZ_X,        0,                  0,              cmd_node_wrap_key,"The public key of this node for the wraps of keys (X25519MLKEM768, post-quantum) and its fingerprint, made at the first call. The public key is not a secret: give it to the node that exports keys for this one (export-store-key recipient=). Its fingerprint goes by a way you trust (read it here, on the console of this node): it is what says that the public key that arrived is this one"),
SDATACM2 (DTP_SCHEMA,   "export-store-key", SDF_AUTHZ_X,        0,                  pm_export_store_key, cmd_export_store_key,"Wrap the keys <name> (or those of its group) for the public key of a recipient, checked against its fingerprint: only the private key of the recipient opens the answer, which has no key in clear. The answer says the fingerprint of the keys (keys_fingerprint): import-store-key must answer the same one. For a replica on another node, or a safe copy"),
SDATACM2 (DTP_SCHEMA,   "import-store-key", SDF_AUTHZ_X,        0,                  pm_import_store_key, cmd_import_store_key,"Open keys that export-store-key of another node wrapped for the public key of THIS node (node-wrap-key), and make the keys <name> with them. A name that exists is refused. Anybody with the public key of this node can wrap keys for it: compare the fingerprint this command answers with the keys_fingerprint that export-store-key answered"),

SDATACM2 (DTP_SCHEMA,   "",                 0,                  0,                  0,              0,              "\nWeb server\n----------"),
SDATACM2 (DTP_SCHEMA,   "webserver-status", SDF_AUTHZ_X,        0,                  0,              cmd_webserver_status,"The web server of the node (nginx of webserver_dir): its version, its unit, and its master process: pid, the user it runs as, its start, its workers"),
SDATACM2 (DTP_SCHEMA,   "list-webserver-confs",SDF_AUTHZ_X,     0,                  0,              cmd_list_webserver_confs,"The configuration files of the web server (nginx.conf and conf.d/*.conf): size, mtime, sha256, and their server names, listens, certificates and roots"),
SDATACM2 (DTP_SCHEMA,   "test-webserver",   SDF_AUTHZ_X,        0,                  0,              cmd_test_webserver,"nginx -t of the configuration of the web server, as the user of the agents (" "/usr/libexec/yuneta/yuneta-webserver test-conf)"),
SDATACM2 (DTP_SCHEMA,   "reload-webserver", SDF_AUTHZ_X,        0,                  0,              cmd_reload_webserver,"Test the configuration of the web server and reload it (SIGHUP). Only when nginx runs as the user of the agents"),
SDATACM2 (DTP_SCHEMA,   "read-webserver-conf",SDF_AUTHZ_X,      0,                  pm_webserver_conf_name,cmd_read_webserver_conf,"A configuration file of the web server, in base64 (content64), with its sha256 to write it back"),
SDATACM2 (DTP_SCHEMA,   "write-webserver-conf",SDF_AUTHZ_X,     0,                  pm_write_webserver_conf,cmd_write_webserver_conf,"Write a configuration file of the web server: tested in a copy (nginx -t as the user of the agents), the old one kept in conf-backups/, then reloaded. Only when nginx runs as the user of the agents"),
SDATACM2 (DTP_SCHEMA,   "delete-webserver-conf",SDF_AUTHZ_X,    0,                  pm_delete_webserver_conf,cmd_delete_webserver_conf,"Delete a conf.d/<name>.conf of the web server: tested in a copy, kept in conf-backups/, then reloaded"),
SDATACM2 (DTP_SCHEMA,   "restore-webserver-conf",SDF_AUTHZ_X,   0,                  pm_restore_webserver_conf,cmd_restore_webserver_conf,"Put back a backup of a configuration file of the web server: tested in a copy, the current one kept, then reloaded"),
SDATACM2 (DTP_SCHEMA,   "confirm-webserver-conf",SDF_AUTHZ_X,   0,                  0,              cmd_confirm_webserver_conf,"Confirm the change of the web server that waits for it (confirm_within): it stays"),
SDATACM2 (DTP_SCHEMA,   "list-webserver-backups",SDF_AUTHZ_X,   0,                  pm_webserver_conf_name,cmd_list_webserver_backups,"The backups of the configuration files of the web server (conf-backups/), newest first, of one file (name) or of all"),

SDATACM2 (DTP_SCHEMA,   "list-guis",        SDF_AUTHZ_X,        0,                  0,              cmd_list_guis,  "The SPAs of the node (<gui_dir>/<fqdn>): their mtime, their previous versions, an upload in progress, the vhosts of the web server that serve them"),
SDATACM2 (DTP_SCHEMA,   "upload-gui",       SDF_AUTHZ_X,        0,                  pm_upload_gui,  cmd_upload_gui, "Publish the bundle of a SPA: a tar.gz of its dist/, in parts. When the last part arrives: its sha256 checked, unpacked beside the vhost and exchanged with it in one step; the old one kept (3)"),
SDATACM2 (DTP_SCHEMA,   "rollback-gui",     SDF_AUTHZ_X,        0,                  pm_gui_fqdn,    cmd_rollback_gui,"Put back the previous version of a SPA, exchanged in one step"),
SDATACM2 (DTP_SCHEMA,   "delete-gui",       SDF_AUTHZ_X,        0,                  pm_delete_gui,  cmd_delete_gui, "Delete a SPA: its directory, its previous versions and an upload in progress. Refused while a vhost of the web server serves it (root or alias), unless force=1"),

SDATACM2 (DTP_SCHEMA,   "",                 0,                  0,                  0,              0,              "\nConsoles\n--------"),
// HACK DANGER backdoor, use Yuneta only in private networks, or public but encrypted and assured connections.
SDATACM2 (DTP_SCHEMA,    "list-consoles",   SDF_AUTHZ_X,        0,                  0,              cmd_list_consoles, "List consoles"),
SDATACM2 (DTP_SCHEMA,    "open-console",    SDF_AUTHZ_X,        0,                  pm_open_console,cmd_open_console, "Open console"),
SDATACM2 (DTP_SCHEMA,    "close-console",   SDF_AUTHZ_X,        0,                  pm_close_console,cmd_close_console,"Close console"),
SDATACM2 (DTP_SCHEMA,   "write-tty",        SDF_AUTHZ_X,        a_write_tty,        pm_write_tty,   0,              "Write data to tty (permission open-console)"),

SDATACM2 (DTP_SCHEMA,   "",                 0,                  0,                  0,              0,              "\nFiles of the node\n-----------------"),
SDATACM2 (DTP_SCHEMA,   "dir-yuneta",       SDF_AUTHZ_X,        0,                  pm_dir,         cmd_dir_yuneta, "List /yuneta directory"),
SDATACM2 (DTP_SCHEMA,   "dir-realms",       SDF_AUTHZ_X,        0,                  pm_dir,         cmd_dir_realms, "List /yuneta/realms directory"),
SDATACM2 (DTP_SCHEMA,   "dir-repos",        SDF_AUTHZ_X,        0,                  pm_dir,         cmd_dir_repos,  "List /yuneta/repos directory"),
SDATACM2 (DTP_SCHEMA,   "dir-store",        SDF_AUTHZ_X,        0,                  pm_dir,         cmd_dir_store,  "List /yuneta/store directory"),
SDATACM2 (DTP_SCHEMA,   "dir-logs",         SDF_AUTHZ_X,        0,                  pm_logs,        cmd_dir_logs,   "List log filenames of yuno"),
SDATACM2 (DTP_SCHEMA,   "dir-local-data",   SDF_AUTHZ_X,        0,                  pm_local_data,  cmd_dir_local_data, "List local data filenames of yuno"),
SDATACM2 (DTP_SCHEMA,   "read-json",        SDF_AUTHZ_X,        a_read_json,        pm_read_json,   0,              "Read json file"),
SDATACM2 (DTP_SCHEMA,   "read-file",        SDF_AUTHZ_X,        a_read_file,        pm_read_file,   0,              "Read a text file"),
SDATACM2 (DTP_SCHEMA,   "read-binary-file", SDF_AUTHZ_X,        a_read_binary_file, pm_read_binary_file, 0,         "Read a binary file (encoded in base64)"),

SDATACM2 (DTP_SCHEMA,   "",                 0,                  0,                  0,              0,              "\nStores\n------"),
SDATACM2 (DTP_SCHEMA,   "check-store",      SDF_AUTHZ_X,        0,                  pm_check_store, cmd_check_store, "Check a timeranger2 topic of /yuneta/store with tr2check, in a job of its own (permission check-store): records, keys, duplicates, gaps, rate, latency. It answers at once: check-store-status gives the result"),
SDATACM2 (DTP_SCHEMA,   "check-store-status",SDF_AUTHZ_X,       0,                  pm_check_store_status, cmd_check_store_status, "The state of a job of check-store, and its result when it ended (permission check-store)"),
SDATACM2 (DTP_SCHEMA,   "delete-store",     SDF_AUTHZ_X,        0,                  pm_delete_store, cmd_delete_store, "Delete a directory of /yuneta/store of yunos of this agent, none of them running and no file of it open (permission delete-store). The space is freed in the background"),

SDATACM2 (DTP_SCHEMA,   "",                 0,                  0,                  0,              0,              "\nRealms\n------"),
SDATACM2 (DTP_SCHEMA,   "list-realms",      SDF_AUTHZ_X,        a_list_realms,      pm_list_realms,      cmd_list_realms,"List realms"),
SDATACM2 (DTP_SCHEMA,   "list-realms-instances",SDF_AUTHZ_X,    a_realms_instances, pm_list_realms,      cmd_realms_instances,"List realms instances"),
SDATACM2 (DTP_SCHEMA,   "check-realm",      SDF_AUTHZ_X,        0,                  pm_check_realm,  cmd_check_realm,"Check if a realm exists"),
SDATACM2 (DTP_SCHEMA,   "create-realm",     SDF_AUTHZ_X,        0,                  pm_create_realm,  cmd_create_realm,"Create a new realm"),
SDATACM2 (DTP_SCHEMA,   "update-realm",     SDF_AUTHZ_X,        0,                  pm_update_realm,cmd_update_realm,"Update a realm"),
SDATACM2 (DTP_SCHEMA,   "delete-realm",     SDF_AUTHZ_X,        0,                  pm_del_realm,   cmd_delete_realm,"Remove a realm"),

SDATACM2 (DTP_SCHEMA,   "",                 0,                  0,                  0,              0,              "\nBinaries\n--------"),
SDATACM2 (DTP_SCHEMA,   "list-binaries",    SDF_AUTHZ_X,        a_list_binaries,    pm_list_binaries,    cmd_list_binaries,"List binaries"),
SDATACM2 (DTP_SCHEMA,   "list-binaries-instances",SDF_AUTHZ_X,  a_binaries_instances,pm_list_binaries,   cmd_binaries_instances,"List binaries instances"),
SDATACM2 (DTP_SCHEMA,   "check-binaries",   SDF_AUTHZ_X,        0,                  pm_check_binaries, cmd_check_binaries, "Hash the installed binaries again and compare each with the sha256 recorded at its install, in a job of the agent. It answers at once: check-binaries-status gives the progress and the results"),
SDATACM2 (DTP_SCHEMA,   "check-binaries-status",SDF_AUTHZ_X,    0,                  0,              cmd_check_binaries_status, "The state of the last job of check-binaries, and its results"),
SDATACM2 (DTP_SCHEMA,   "install-binary",   SDF_AUTHZ_X,        0,                  pm_install_binary,cmd_install_binary, "Install yuno binary. Use 'content64=$$(role)' for YunetaS (has preference) and Yuneta"),
SDATACM2 (DTP_SCHEMA,   "update-binary",    SDF_AUTHZ_X,        0,                  pm_update_binary,cmd_update_binary, "Update yuno binary. WARNING: Don't use in production!"),
SDATACM2 (DTP_SCHEMA,   "delete-binary",    SDF_AUTHZ_X,        0,                  pm_delete_binary,cmd_delete_binary, "Delete binary"),

SDATACM2 (DTP_SCHEMA,   "",                 0,                  0,                  0,              0,              "\nConfigurations\n--------------"),
SDATACM2 (DTP_SCHEMA,   "list-configs",     SDF_AUTHZ_X,        a_list_configs,     pm_list_configs,     cmd_list_configs,"List configurations"),
SDATACM2 (DTP_SCHEMA,   "list-configs-instances",SDF_AUTHZ_X,   a_configs_instances,pm_list_configs,     cmd_configs_instances,"List configurations instances"),
SDATACM2 (DTP_SCHEMA,   "create-config",    SDF_AUTHZ_X,        a_create_config,    pm_create_config,cmd_create_config, "Create configuration (alias install-config, by analogy with install-binary)"),
SDATACM2 (DTP_SCHEMA,   "edit-config",      SDF_AUTHZ_X,        a_edit_config,      pm_edit_config, 0,              "Edit configuration"),
SDATACM2 (DTP_SCHEMA,   "view-config",      SDF_AUTHZ_X,        a_view_config,      pm_view_config, 0,              "View configuration"),
SDATACM2 (DTP_SCHEMA,   "update-config",    SDF_AUTHZ_X,        0,                  pm_update_config,cmd_update_config, "Update configuration"),
SDATACM2 (DTP_SCHEMA,   "delete-config",    SDF_AUTHZ_X,        0,                  pm_delete_config,cmd_delete_config, "Delete configuration"),

SDATACM2 (DTP_SCHEMA,   "",                 0,                  0,                  0,              0,              "\nYunos\n-----"),
SDATACM2 (DTP_SCHEMA,   "top",              SDF_AUTHZ_X,        a_top_yunos,        pm_list_yunos,       cmd_top_yunos,  "List only enabled yunos"),
SDATACM2 (DTP_SCHEMA,   "list-yunos",       SDF_AUTHZ_X,        a_list_yunos,       pm_list_yunos,       cmd_list_yunos, "List all yunos"),
SDATACM2 (DTP_SCHEMA,   "list-yunos-instances",SDF_AUTHZ_X,     a_yunos_instances,  pm_list_yunos,       cmd_yunos_instances, "List yunos instances"),
SDATACM2 (DTP_SCHEMA,   "find-new-yunos",   SDF_AUTHZ_X,        0,                  pm_find_new_yunos,cmd_find_new_yunos, "List the create-yuno rows for binaries/configs newer than the primary"),
SDATACM2 (DTP_SCHEMA,   "create-yuno",      SDF_AUTHZ_X,        0,                  pm_create_yuno, cmd_create_yuno, "Create a yuno; with role_version/name_version, a new release of one existing"),
SDATACM2 (DTP_SCHEMA,   "delete-yuno",      SDF_AUTHZ_X,        0,                  pm_delete_yuno, cmd_delete_yuno, "Delete a release (yuno_release=...) or the whole yuno (whole=1), one of them"),
SDATACM2 (DTP_SCHEMA,   "set-tag",          SDF_AUTHZ_X,        0,                  pm_set_tag,   cmd_set_tag,  "Set yuno tag"),
SDATACM2 (DTP_SCHEMA,   "set-multiple",     SDF_AUTHZ_X,        0,                  pm_set_multiple,cmd_set_multiple,"Set yuno multiple"),
SDATACM2 (DTP_SCHEMA,   "edit-yuno-config", SDF_AUTHZ_X,        a_edit_yuno_config, pm_list_yunos,  0,              "Edit yuno configuration"),
SDATACM2 (DTP_SCHEMA,   "view-yuno-config", SDF_AUTHZ_X,        a_view_yuno_config, pm_list_yunos,  0,              "View yuno configuration"),

SDATACM2 (DTP_SCHEMA,   "",                 0,                  0,                  0,              0,              "\nRunning yunos\n-------------"),
SDATACM2 (DTP_SCHEMA,   "check-yunos",      SDF_AUTHZ_X,        0,                  pm_check_yunos, cmd_check_yunos,"Check that a deploy went well: per yuno, the expected release against the running one, running and playing against must_play, and the restarts by its watcher; a verdict per yuno and a summary"),
SDATACM2 (DTP_SCHEMA,   "list-alerts",      SDF_AUTHZ_X,        0,                  0,              cmd_list_alerts,"What somebody has to look at in this node: a yuno that ended and the agent did not stop it, a yuno degraded, and the alerts of the yunos (a disk with little room, a certificate that expires). With alert_to, an email says the start and the end of each one"),
SDATACM2 (DTP_SCHEMA,   "run-yuno",         SDF_AUTHZ_X,        0,                  pm_run_yuno,    cmd_run_yuno,   "Run yuno"),
SDATACM2 (DTP_SCHEMA,   "kill-yuno",        SDF_AUTHZ_X,        0,                  pm_kill_yuno,   cmd_kill_yuno,  "Kill yuno"),
SDATACM2 (DTP_SCHEMA,   "crash-yuno",       SDF_AUTHZ_X,        0,                  pm_crash_yuno,  cmd_crash_yuno, "Crash a running yuno on purpose, for a test of faults: a signal to its process (SEGV by default, KILL, ABRT), and its watcher launches it again (permission crash-yuno)"),
SDATACM2 (DTP_SCHEMA,   "play-yuno",        SDF_AUTHZ_X,        0,                  pm_play_yuno,   cmd_play_yuno,  "Play yuno"),
SDATACM2 (DTP_SCHEMA,   "pause-yuno",       SDF_AUTHZ_X,        0,                  pm_pause_yuno,  cmd_pause_yuno, "Pause yuno"),
SDATACM2 (DTP_SCHEMA,   "enable-yuno",      SDF_AUTHZ_X,        0,                  pm_enable_yuno, cmd_enable_yuno,"Enable yuno"),
SDATACM2 (DTP_SCHEMA,   "disable-yuno",     SDF_AUTHZ_X,        0,                  pm_disable_yuno,cmd_disable_yuno,"Disable yuno"),
SDATACM2 (DTP_SCHEMA,   "running-keys",    SDF_AUTHZ_X,         a_read_running_keys,pm_running_keys,0,              "Read yuno running parameters"),
SDATACM2 (DTP_SCHEMA,   "running-bin",      SDF_AUTHZ_X,        a_read_running_bin, pm_running_keys,0,              "Read yuno running bin path"),
SDATACM2 (DTP_SCHEMA,   "command-yuno",     SDF_WILD_CMD|SDF_AUTHZ_X,       0,                  pm_command_yuno,cmd_command_yuno,"Command to yuno. WARNING: parameter's keys are not checked"),
SDATACM2 (DTP_SCHEMA,   "stats-yuno",       SDF_WILD_CMD|SDF_AUTHZ_X,       0,                  pm_stats_yuno,  cmd_stats_yuno, "Get statistics of yuno"),
SDATACM2 (DTP_SCHEMA,   "watch-yuno-stats", SDF_AUTHZ_X,        0,                  pm_watch_yuno_stats, cmd_watch_yuno_stats, "Send the stats of yunos to the requester every period (EV_YUNO_STATS), until stop=1 or its channel closes"),
SDATACM2 (DTP_SCHEMA,   "authzs-yuno",      SDF_WILD_CMD|SDF_AUTHZ_X,       0,                  pm_authzs_yuno,  cmd_authzs_yuno, "Get permissions of yuno"),
SDATACM2 (DTP_SCHEMA,   "trace-on-yuno",    SDF_WILD_CMD|SDF_AUTHZ_X,       0,                  pm_trace_on_yuno,cmd_trace_on_yuno,"Set global trace levels in the yuno"),
SDATACM2 (DTP_SCHEMA,   "trace-off-yuno",   SDF_WILD_CMD|SDF_AUTHZ_X,       0,                  pm_trace_off_yuno,cmd_trace_off_yuno,"Reset every global trace level of the yuno"),

SDATACM2 (DTP_SCHEMA,   "",                 0,                  0,                  0,              0,              "\nPublic services\n---------------"),
SDATACM2 (DTP_SCHEMA,   "list-public-services", SDF_AUTHZ_X,    a_list_public_services,pm_public_services, cmd_list_public_services,"List public services"),
SDATACM2 (DTP_SCHEMA,   "list-public-services-instances",SDF_AUTHZ_X,     a_public_services_instances,pm_public_services, cmd_public_services_instances,"List public services instances"),
SDATACM2 (DTP_SCHEMA,   "list-listening-ports", SDF_AUTHZ_X,    0,                  pm_list_listening_ports, cmd_list_listening_ports, "List the sockets the running yunos listen on (all=1: every listening socket of the node)"),
SDATACM2 (DTP_SCHEMA,   "update-public-service", SDF_AUTHZ_X,   0,                  pm_update_service, cmd_update_public_service, "Update a public service"),
SDATACM2 (DTP_SCHEMA,   "delete-public-service", SDF_AUTHZ_X,   0,                  pm_del_service, cmd_delete_public_service, "Remove a public service"),

SDATACM2 (DTP_SCHEMA,   "",                 0,                  0,                  0,              0,              "\nSnaps\n-----"),
SDATACM2 (DTP_SCHEMA,   "snaps",            SDF_AUTHZ_X,        0,                  0,              cmd_list_snaps, "List snaps"),
SDATACM2 (DTP_SCHEMA,   "snap-content",     SDF_AUTHZ_X,        0,                  pm_snap_content,cmd_snap_content, "Show snap content"),
SDATACM2 (DTP_SCHEMA,   "shoot-snap",       SDF_AUTHZ_X,        0,                  pm_shoot_snap,  cmd_shoot_snap, "Shoot snap"),
SDATACM2 (DTP_SCHEMA,   "activate-snap",    SDF_AUTHZ_X,        0,                  pm_activate_snap,cmd_activate_snap,"Activate snap; restarts the yunos whose launch changes (all=1: every yuno)"),
SDATACM2 (DTP_SCHEMA,   "deactivate-snap",  SDF_AUTHZ_X,        0,                  pm_deactivate_snap,cmd_deactivate_snap,"De-Activate snap; restarts the yunos whose launch changes (all=1: every yuno)"),
SDATACM2 (DTP_SCHEMA,   "remove-snap",      SDF_AUTHZ_X,        0,                  pm_remove_snap, cmd_remove_snap,"Remove a snap: what it held can be deleted, its records stay on disk"),

SDATACM2 (DTP_SCHEMA,   "",                 0,                  0,                  0,              0,              "\nReplication\n-----------"),
SDATACM2 (DTP_SCHEMA,   "replicate-node",   SDF_AUTHZ_X,        0,                  pm_replicate_node, cmd_replicate_node, "Replicate realms' yunos in other node or in file"),
SDATACM2 (DTP_SCHEMA,   "upgrade-node",     SDF_AUTHZ_X,        0,                  pm_replicate_node, cmd_replicate_node, "Upgrade realms' yunos in other node or in file"),
SDATACM2 (DTP_SCHEMA,   "replicate-binaries", SDF_AUTHZ_X,      0,                  pm_replicate_binaries, cmd_replicate_binaries, "Replicate binaries in other node or in file"),

SDATA_END()
};

/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/

/*---------------------------------------------*
 *      GClass trace levels
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type------------name----------------flag----------------default---------description---------- */
SDATA (DTP_STRING,      "__username__",     SDF_RD,             "",             "Username 'yuneta', permission for all"),
SDATA (DTP_STRING,      "startup_command",  SDF_RD,             0,              "Command to execute at startup"),
SDATA (DTP_JSON,        "agent_environment",SDF_RD,             0,              "Agent environment. Override the yuno environment"),
SDATA (DTP_JSON,        "node_variables",   SDF_RD,             0,              "Global to Node json config variables"),
SDATA (DTP_INTEGER,     "timerStBoot",      SDF_RD,             "4000",         "Timer to run yunos on boot"),
SDATA (DTP_INTEGER,     "signal2kill",      SDF_RD,             "3",            "Signal to kill yunos:SIGQUIT"),

SDATA (DTP_JSON,        "range_ports",      SDF_RD,             "[[11100,11199]]", "Range Ports. List of ports to be assigned to public services of yunos."),
SDATA (DTP_INTEGER,     "last_port",        SDF_WR,             0,              "Last port assigned"),
SDATA (DTP_INTEGER,     "max_consoles",     SDF_WR,             "30",           "Maximum consoles opened"),
SDATA (DTP_INTEGER,     "console_pause_tx_queue",SDF_WR,        "256",          "Flow control of a console: when a route of it (a session, or the link to the control center) has this many messages or more waiting to be sent, the console stops reading its terminal (its process waits) until that transport has sent them all. 0: no flow control"),
SDATA (DTP_INTEGER,     "console_pause_timeout",SDF_WR,         "30000",        "Milliseconds a route may hold a console paused with its transport sending nothing while it stops others: then it is taken off the console (closed for it, with a warning), so a session that does not read never stops the console of the others for ever. A transport that sent something in the period (its socket took bytes, txBytes) gets another one, and so does the route that opened the console when no other route of it would read (it freezes only itself: its process waits). A route that starts to stop others (a session joins) starts a new period then"),
SDATA (DTP_INTEGER,     "console_max_tx_queue",SDF_WR,          "8192",         "Most messages a route of a console may have waiting to be sent when the console writes, whatever paused it: over it the console is closed for that route, with a warning, and closed for everybody when that route opened it. A message carries up to 1 KB of console output. 0: no bound"),
SDATA (DTP_INTEGER,     "console_pause_tx_bytes",SDF_WR,        "1048576",      "Flow control of a console, in bytes: when a route of it has this many bytes or more waiting to be sent (its transport's cur_tx_bytes), the console pauses as with console_pause_tx_queue. A message of a console is about 2 KB, so 256 of them (console_pause_tx_queue) come first. 0: none"),
SDATA (DTP_INTEGER,     "console_max_tx_bytes",SDF_WR,          "33554432",     "Most bytes a route of a console may have waiting to be sent when the console writes, whatever paused it: over it the route is taken off the console as with console_max_tx_queue. 0: no bound"),
SDATA (DTP_INTEGER,     "max_watches",      SDF_WR,             "30",           "Maximum requesters with a watch-yuno-stats"),
SDATA (DTP_INTEGER,     "max_watch_ids",    SDF_WR,             "256",          "Maximum yuno ids (id or id:service) in one watch-yuno-stats"),
SDATA (DTP_INTEGER,     "watch_min_period", SDF_WR,             "1000",         "Minimum milliseconds between two readings of a watch-yuno-stats"),
SDATA (DTP_INTEGER,     "watch_ttl",        SDF_WR,             "60000",        "Milliseconds a watch-yuno-stats lives unless asked again (a requester behind a control center is never seen leaving). 0 = until stop or its channel closes"),
SDATA (DTP_INTEGER,     "timeout_expiration",SDF_WR,            "30000",        "Expiration timeout for commands"),
SDATA (DTP_INTEGER,     "timeout_orderly_stop",SDF_WR|SDF_PERSIST,"0",          "Milliseconds that a yuno has to end by itself when the agent stops it: its watcher and it get a SIGQUIT, and a SIGKILL when they live this long after it. For the yunos that activate-snap, deactivate-snap and disable-yuno stop, and for kill-yuno. 0: the first three send the SIGKILL at once, and kill-yuno never sends it (with no force=1)"),
SDATA (DTP_STRING,      "alert_to",         SDF_WR|SDF_PERSIST, "",             "Destination of the emails with the alerts of the node (list-alerts), sent through the yuno emailsender of this node. Empty: no emails"),
SDATA (DTP_INTEGER,     "alert_delay",      SDF_WR|SDF_PERSIST, "30000",        "Milliseconds from an alert to its email: what starts or ends meanwhile goes in the same one"),
SDATA (DTP_INTEGER,     "alert_min_period", SDF_WR|SDF_PERSIST, "600000",       "Minimum milliseconds between two emails of alerts"),
SDATA (DTP_DICT,        "yunos_min_sdk",    SDF_RD|SDF_PERSIST, "{}",           "The oldest SDK whose binary can open the stores of each yuno that said one: {yuno_id: version}. It only goes up. activate-snap refuses an older binary"),
SDATA (DTP_INTEGER,     "timeout_print_role",SDF_RD,            "10000",        "Milliseconds a binary given to install-binary or update-binary has to answer its --print-role: over it the binary is killed and the command refused. The agent waits for it and does nothing else meanwhile. 0: no limit"),
SDATA (DTP_INTEGER,     "timeout_shell_command",SDF_RD,         "20000",        "Milliseconds that a program run by a command of the web server, of the certificates or of the SPAs has to end (nginx, systemctl, node-certs, cp, rm): over it the program is killed and the command answers that it did not end. The agent waits for it and does nothing else meanwhile. 0: no limit"),
SDATA (DTP_INTEGER,     "timeout_unpack_gui",SDF_RD,            "120000",       "Milliseconds that upload-gui has to measure and to unpack a bundle, as timeout_shell_command. 0: no limit"),

SDATA (DTP_BOOLEAN,     "use_audit_command_file",SDF_WR,        "1",            "Use audit file commands"),
SDATA (DTP_INTEGER,     "max_megas_audit_file",SDF_WR,          "500",          "max megas rotatory file size"),
SDATA (DTP_INTEGER,     "min_free_disk_percentage",SDF_WR,      "20",           "min free disk percentage using audit file"),
SDATA (DTP_INTEGER,     "audit_keep_days",  SDF_WR,             "7",            "Days of audit files kept. Older audit files are removed at start and when a new audit file begins. 0 = keep all"),

/*  Certificate auto-sync: self-healing path independent of the certbot
 *  deploy hook. On every tick the agent runs the copy-certs script (as
 *  root via sudo, which yuneta has NOPASSWD for) and, if the files under
 *  cert_sync_store_dir changed, broadcasts reload-certs to all running
 *  yunos — so expired certificates get replaced even when the hook fails.
 */
SDATA (DTP_BOOLEAN,     "cert_sync_enabled",     SDF_WR|SDF_PERSIST, "1",           "Enable periodic TLS certificate auto-sync + hot-reload"),
SDATA (DTP_INTEGER,     "cert_sync_interval_sec",SDF_WR|SDF_PERSIST, "900",         "Seconds between cert-sync checks (default 15 min)"),
SDATA (DTP_STRING,      "cert_sync_store_dir",   SDF_RD,             "/yuneta/store/certs", "Directory watched for cert file changes (owned by yuneta). Config only"),
SDATA (DTP_STRING,      "gui_dir",               SDF_RD,             "/yuneta/gui",      "Directory of the SPAs of the node, one <fqdn> each (upload-gui). Config only"),
SDATA (DTP_STRING,      "webserver_dir",         SDF_RD,             "/yuneta/bin/nginx", "Directory of the web server of the node (nginx): sbin/nginx, conf/, logs/. Config only"),
SDATA (DTP_STRING,      "store_keys_dir",        SDF_RD,             "/yuneta/agent/keys", "Directory of the keys of the encrypted stores of the node, a file <name>.keys each (create-store-key), made with mode 0700. Outside /yuneta/store on purpose: a backup of the stores does not carry their keys. Config only"),
SDATA (DTP_STRING,      "agent_certs_dir",       SDF_RD,             "/yuneta/agent/certs", "Directory of the agents' own certificates (their pair, the control center's), read by info-certs. Config only"),
SDATA (DTP_STRING,      "cert_sync_copy_cmd",    SDF_RD,             "/usr/bin/sudo -n /yuneta/store/certs/copy-certs.sh", "Command to copy fresh letsencrypt certs into cert_sync_store_dir (runs root, with sh -c). Config only: up to 7.25.21 write-attr could set it, and persist it. Its exit 75 is reserved: busy (another run of copy-certs.sh holds its lock), not a failure"),
SDATA (DTP_INTEGER,     "cert_sync_last_check",  SDF_RSTATS,         "0",           "Unix ts of last cert-sync check"),
SDATA (DTP_INTEGER,     "cert_sync_last_action", SDF_RSTATS,         "0",           "Unix ts of last time a cert change was applied"),
SDATA (DTP_STRING,      "cert_sync_last_result", SDF_RSTATS,         "",            "Last cert-sync outcome: reloaded, reloaded (copy script reported error), no-change, busy (another copy holds the lock of the copy script, nothing copied) or copy-script-failed"),
SDATA (DTP_INTEGER,     "cert_sync_failures",    SDF_RSTATS,         "0",           "Cumulative cert-sync failures since startup"),

SDATA (DTP_POINTER,     "user_data",        0,                  0,              "User data"),
SDATA (DTP_POINTER,     "user_data2",       0,                  0,              "More user data"),
SDATA (DTP_POINTER,     "subscriber",       0,                  0,              "Subscriber of output-events. Not a child gobj"),
SDATA_END()
};

enum {
    TRACE_MESSAGES = 0x0001,
};
PRIVATE const trace_level_t s_user_trace_level[16] = {
{"messages",        "Trace messages"},
{0, 0},
};

/*---------------------------------------------*
 *      GClass authz levels
 *---------------------------------------------*/

PRIVATE sdata_desc_t authz_table[] = {
/*-AUTHZ-- type---------name----------------flag----alias---items---description--*/
SDATAAUTHZ (DTP_SCHEMA, "open-console",     0,      0,      0,      "Permission to open a console, and to type in one (write-tty)"),
SDATAAUTHZ (DTP_SCHEMA, "close-console",    0,      0,      0,      "Permission to close console"),
SDATAAUTHZ (DTP_SCHEMA, "list-consoles",    0,      0,      0,      "Permission to list consoles"),
SDATAAUTHZ (DTP_SCHEMA, "restart-agent22",  0,      0,      0,      "Permission to restart agent22 in its systemd unit, with the binary that is on disk (restart-agent22)"),
SDATAAUTHZ (DTP_SCHEMA, "check-store",      0,      0,      0,      "Permission to check a topic of /yuneta/store with tr2check (check-store, check-store-status)"),
SDATAAUTHZ (DTP_SCHEMA, "delete-store",     0,      0,      0,      "Permission to delete a directory of /yuneta/store (delete-store)"),
SDATAAUTHZ (DTP_SCHEMA, "crash-yuno",       0,      0,      0,      "Permission to crash a running yuno on purpose (crash-yuno)"),
SDATAAUTHZ (DTP_SCHEMA, "command-yuno",     0,      0,      pm_authz_command_yuno, "Permission to send a command to a yuno with command-yuno, asked only while the gate is on (enable_command_authz of the yuno, a leaf): a role scopes it by the service and by the name of the inner command"),
SDATA_END()
};

/*---------------------------------------------*
 *              Private data
 *---------------------------------------------*/
typedef struct _PRIVATE_DATA {
    int32_t timerStBoot;
    BOOL enabled_yunos_running;
    BOOL util_yunos_running;

    hgobj gobj_authz;
    hgobj gobj_input_side;

    hgobj gobj_treedbs;             // manager of multiple treedbs
    hgobj gobj_treedb_agentdb;      // service of treedb_agentdb (create in gobj_treedbs)
    // json_t *tranger_treedb_agentdb;
    char treedb_agentdb_name[80];

    json_t *list_consoles; // Dictionary of console names
    hgobj console_timer;    // the deadline of the first pause of a console held by a route
    hgobj webserver_confirm_timer;  // the deadline of a change of the web server to confirm
    json_t *webserver_pending;      // that change: {name, path, backup, deadline}, or NULL
    json_t *console_transports; // the transports (C_TCP) the agent takes EV_TX_READY of: {"<pointer>": true}
    json_int_t console_pauses;  // routes holding a console paused

    json_t *watches;        // watch-yuno-stats, by route: {route, yunos: {id: service}, period}
    json_t *publishing;     // publish-stats asked to the watched yunos: {id: {pid, period, renew, services: {service: state}}}
    hgobj watch_timer;
    json_int_t watch_period; // period the watch timer runs at, 0 = stopped
    json_t *node_sample;    // the last node and proc readings of the watches with node=1 (node_sample.h)

    hgobj restart_wait_timer;   // restart_nodes(): the yunos killed must be gone before the relaunch
    json_t *restart_wait;       // restart_nodes(): {yuno_id: [[pid, start_time] killed, not seen gone yet]}
    uint64_t restart_wait_until; // msectimer: the relaunch goes on anyway
    BOOL restart_sparing;       // after the wait: the yunos left alive are watched, each launched when gone
    json_t *restart_held;       // restart_nodes(): ids the operator stopped or disabled in its first wait

    hgobj orderly_stop_timer;   // the nearest deadline of orderly_stops
    json_t *orderly_stops;      // yunos told to end: [{yuno_id, yuno_role, yuno_name, until, pids: [[pid, start_time]]}]

    json_t *no_play_launches; // set of launch_id (string key) launched with run-yuno play=0

    /*
     *  Set of yuno id (string key) already launched by run_yuno() and not yet
     *  registered by its EV_ON_OPEN. The boot sweeps guard on `yuno_running`,
     *  which only turns TRUE in ac_on_open(): without this, a yuno slower than
     *  timerStBoot to open (one loading a treedb) is launched a second time by
     *  run_enabled_yunos() while its first instance is still coming up.
     */
    json_t *launching_yunos;

    /*
     *  The last opens of each yuno, by its id (memory only): the time, the
     *  pid, the launch_id of its card, whether the open came from a launch
     *  or was a restart by its watcher (a new pid of the same launch), and
     *  the release and the start date of its last card. check-yunos reads
     *  them. After a restart of the agent they start again.
     */
    json_t *yuno_opens;

    /*
     *  What each running yuno says of itself (EV_YUNO_STATUS): {yuno_id:
     *  {busy, busy_why, busy_detail, busy_since, health, health_why,
     *  health_detail, health_since, alerts}}. In memory; a yuno older than 7.38.0
     *  says nothing and is not here: not busy, and its health not known
     */
    json_t *yunos_status;

    /*
     *  What somebody has to look at in the node (node_alerts.h), and its email
     */
    json_t *node_alerts;
    json_t *stopped_yunos;          // {yuno_id: true}: signalled by the agent, until its next card
    hgobj alerts_timer;
    BOOL alerts_email_armed;
    BOOL alerts_email_failed;       // said: no emailsender takes it
    BOOL alerts_email_refused;      // said: emailsender does not queue it
    json_t *alerts_in_email;        // {yuno_id, alerts}: of the email that waits for the answer of emailsender
    uint64_t t_alerts_email;        // msectimer: no email before

    /*
     *  The job of check-binaries, one at a time: the binaries to hash, the
     *  file being hashed (its fd and its sha256 context, CHECK_BINARIES_CHUNK
     *  bytes per turn of the loop) and the results. The last job stays for
     *  check-binaries-status.
     */
    json_t *check_binaries_job;
    int check_binaries_fd;
    sha256_ctx_t check_binaries_ctx;
    char *check_binaries_buf;

    hgobj resource;
    hgobj timer;
    hrotatory_h audit_file;
    json_t *audit_tty_bursts;   // console writes being counted, see audit_tty_command()

    json_int_t timeout_expiration;

    json_int_t channel_sessions;    // sessions opened on __input_side__: each one's id, see ac_on_open()
    uint64_t t_answer_drop_log[ANSWER_DROP_KINDS];  // msectimer: no WARNING of this kind before it
    json_int_t answer_drops[ANSWER_DROP_KINDS];     // answers of this kind dropped since its last WARNING

    /* cert auto-sync (see attrs cert_sync_*) */
    hgobj cert_sync_timer;
    BOOL cert_sync_enabled;
    int32_t cert_sync_interval_sec;
    json_t *cert_sync_state; // dict: filename -> "size:mtime", snapshot of store_dir at the last tick (NULL: none yet)
    json_int_t cert_sync_busy_ticks; // busy ticks since the copy last ran past its lock
    BOOL cert_sync_snapshot_failed;  // the last snapshot of store_dir missed something (said once)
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

    /*----------------------------------------*
     *  Get node uuid
     *----------------------------------------*/
    const char *uuid = node_uuid();
    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INFO,
        "msg",          "%s", "yuneta_agent starting: node uuid",
        "uuid",         "%s", uuid,
        NULL
    );

    /*----------------------------------------*
     *  Check node_owner
     *----------------------------------------*/
    const char *node_owner = gobj_yuno_node_owner();
    if(empty_string(node_owner)) {
        node_owner = "none";
        gobj_write_str_attr(gobj_yuno(), "node_owner", node_owner);

        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "yuneta_agent: node_owner EMPTY, setting none",
            NULL
        );
        print_error(0, "yuneta_agent: node_owner EMPTY, setting none");
    }

    /*----------------------------------------*
     *      Check user yuneta
     *----------------------------------------*/
    gobj_write_str_attr(
        gobj,
        "__username__",
        gobj_read_str_attr(gobj_yuno(), "__username__")
    );

    /*---------------------------------------*
     *      Create timer to start yunos
     *---------------------------------------*/
    priv->timer = gobj_create_pure_child(gobj_name(gobj), C_TIMER, 0, gobj);

    /*---------------------------------------*
     *      Cert auto-sync timer (child). It
     *      fires EV_TIMEOUT on this gobj; we
     *      tell it apart by checking `src`.
     *---------------------------------------*/
    priv->cert_sync_timer = gobj_create_pure_child("cert_sync", C_TIMER, 0, gobj);
    priv->cert_sync_state = NULL;   // the baseline: taken at the first arm with the sync on

    /*---------------------------------------*
     *      watch-yuno-stats timer (child),
     *      told apart by `src` too.
     *---------------------------------------*/
    priv->watch_timer = gobj_create_pure_child("watch_stats", C_TIMER, 0, gobj);
    priv->watches = json_object();
    priv->node_sample = json_object();
    priv->publishing = json_object();

    /*---------------------------------------*
     *      restart_nodes() waits for the
     *      yunos it killed (child, by src)
     *---------------------------------------*/
    priv->restart_wait_timer = gobj_create_pure_child("restart_wait", C_TIMER, 0, gobj);

    /*---------------------------------------*
     *      The time that a yuno has to end
     *      after its SIGQUIT (child, by src)
     *---------------------------------------*/
    priv->orderly_stop_timer = gobj_create_pure_child("orderly_stop", C_TIMER, 0, gobj);
    priv->orderly_stops = json_array();

    /*---------------------------------------*
     *      The email of the alerts of the
     *      node (child, dispatched by src)
     *---------------------------------------*/
    priv->alerts_timer = gobj_create_pure_child("alerts", C_TIMER, 0, gobj);

    /*---------------------------------------*
     *      Check if already running
     *---------------------------------------*/
    {
        int pid = 0;

        FILE *file = fopen(pidfile, "r");
        if(file) {
            int x = fscanf(file, "%d", &pid);
            fclose(file);

            if(x != 1 || pid <= 0) {
                // pid 0 would be read as this very process (/proc/self)
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_OPERATIONAL,
                    "msg",          "%s", "pid file without a pid, removed",
                    "pid_file",     "%s", pidfile,
                    NULL
                );
                unlink(pidfile);
            } else if(pid != getpid()) {
                int ret = is_yuneta_agent(pid);
                if(ret == 0) {
                    gobj_log_warning(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_INFO,
                        "msg",          "%s", "yuneta_agent already running, exiting",
                        "pid_in_file",  "%d", pid,
                        NULL
                    );
                    exit(0);
                } else if(ret == 1) {
                    unlink(pidfile);
                } else if(ret == 2) {
                    gobj_log_warning(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_OPERATIONAL,
                        "msg",          "%s", "pid file left by an agent that did not end in order: its pid is not an agent now (killed and not yet reaped, or taken by another program), removed",
                        "pid_in_file",  "%d", pid,
                        NULL
                    );
                    unlink(pidfile);
                } else {
                    gobj_log_error(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_SYSTEM,
                        "msg",          "%s", "cannot check pid",
                        "pid_in_file",  "%d", pid,
                        "errno",        "%d", errno,
                        "serrno",       "%s", strerror(errno),
                        NULL
                    );
                    unlink(pidfile);
                }
            }
        }
        file = open_file_to_write(pidfile, 0644);
        if(file) {
            fprintf(file, "%d\n", getpid());
            fclose(file);
        } else {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot write the pid file",
                "path",         "%s", pidfile,
                "errno",        "%d", errno,
                "serrno",       "%s", strerror(errno),
                NULL
            );
        }

        if (!atexit_registered) {
            atexit(remove_pid_file);
            atexit_registered = 1;
        }
    }

    /*-----------------------------*
     *      Audit
     *-----------------------------*/
    if(gobj_read_bool_attr(gobj, "use_audit_command_file")) {
        /*
         *  ONE policy: an agent whose commands cannot be audited does not
         *  run. The path is only BUILT here (create FALSE): the audit
         *  directory and the file are both made by rotatory_open() with
         *  exit_on_fail, as the file log of every yuno, so a directory or
         *  a file that cannot be made stops the agent at start (stdout and
         *  syslog say why, and its watcher relaunches it until the cause
         *  is fixed: 2 s after the first end, then with a wait that doubles
         *  up to 60 s, see ydaemon.c). Up to 7.29.3 a directory that could
         *  not be made left an empty path, and the agent ran with no audit.
         */
        char audit_path[PATH_MAX];
        if(yuneta_realm_file(audit_path, sizeof(audit_path), "audit", "ZZZ-DD_MM_CCYY.log", FALSE)) {
            priv->audit_file = rotatory_open(
                audit_path,
                0,                      // 0 = default 64K
                gobj_read_integer_attr(gobj, "max_megas_audit_file"), // 0 = default 8
                gobj_read_integer_attr(gobj, "min_free_disk_percentage"), // 0 = default 10
                yuneta_xpermission(),   // permission for directories and executable files. 0 = default 02775
                0660,                   // permission for regular files. 0 = default 0664
                TRUE
            );
        }
        if(!priv->audit_file) {
            /*
             *  No path (no root or domain directory: both are in the fixed
             *  config of main.c; or longer than PATH_MAX, logged by
             *  build_path()), or rotatory not started up (entry_point does
             *  it). Nothing of the filesystem failed here, so no errno: the
             *  parts of the path are what tells the cause.
             */
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Command audit: the path of the audit file cannot be built, the agent does not run",
                "root_dir",     "%s", yuneta_root_dir(),
                "domain_dir",   "%s", yuneta_domain_dir(),
                "subdir",       "%s", "audit",
                "filename",     "%s", "ZZZ-DD_MM_CCYY.log",
                NULL
            );
            print_error(
                PEF_EXIT,
                "Command audit: the path of the audit file cannot be built (root_dir '%s', "
                "domain_dir '%s', subdir 'audit'), the agent does not run",
                yuneta_root_dir(),
                yuneta_domain_dir()
            );
        }
        if(priv->audit_file) {
            priv->audit_tty_bursts = json_object();
            rotatory_keep_all_old_files(priv->audit_file, TRUE);   // a size rotation deletes no audit
            rotatory_subscribe2newfile(priv->audit_file, audit_newfile_cb, gobj);
            remove_old_audit_files(gobj);
            gobj_audit_commands(audit_command_cb, gobj);
        }
    }

    /*-----------------------------*
     *      Consoles
     *-----------------------------*/
    priv->list_consoles = json_object();
    priv->console_transports = json_object();
    priv->console_timer = gobj_create_pure_child("console_pause", C_TIMER, 0, gobj);
    priv->webserver_confirm_timer = gobj_create_pure_child("webserver_confirm", C_TIMER, 0, gobj);
    priv->webserver_pending = NULL;

    /*-----------------------------*
     *      run-yuno play=0
     *-----------------------------*/
    priv->no_play_launches = json_object();

    /*-----------------------------*
     *      Launched, not open yet
     *-----------------------------*/
    priv->launching_yunos = json_object();
    priv->yuno_opens = json_object();
    priv->yunos_status = json_object();
    priv->node_alerts = json_object();
    priv->stopped_yunos = json_object();
    priv->check_binaries_fd = -1;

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
    SET_PRIV(timerStBoot,             gobj_read_integer_attr)
    SET_PRIV(timeout_expiration,      gobj_read_integer_attr)
    SET_PRIV(cert_sync_enabled,       gobj_read_bool_attr)
    SET_PRIV(cert_sync_interval_sec,  (int32_t)gobj_read_integer_attr)
}

/***************************************************************************
 *      Framework Method writing
 ***************************************************************************/
PRIVATE void mt_writing(hgobj gobj, const char *path)
{
     PRIVATE_DATA *priv = gobj_priv_data(gobj);

     if(strcmp(path, "alert_to")==0 && gobj_is_running(gobj)) {
        arm_alerts_email(gobj);     // the alerts that last already
     }
     IF_EQ_SET_PRIV(timeout_expiration,         gobj_read_integer_attr)
     ELIF_EQ_SET_PRIV(cert_sync_enabled,        gobj_read_bool_attr)
        if(gobj_is_running(gobj)) {
            cert_sync_arm_timer(gobj);
        }
     ELIF_EQ_SET_PRIV(cert_sync_interval_sec,   (int32_t)gobj_read_integer_attr)
        if(gobj_is_running(gobj)) {
            cert_sync_arm_timer(gobj);
        }
     END_EQ_SET_PRIV()
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    JSON_DECREF(priv->list_consoles);
    JSON_DECREF(priv->console_transports);
    JSON_DECREF(priv->webserver_pending);
    JSON_DECREF(priv->watches);
    JSON_DECREF(priv->node_sample);
    JSON_DECREF(priv->publishing);
    JSON_DECREF(priv->restart_wait);
    JSON_DECREF(priv->restart_held);
    JSON_DECREF(priv->orderly_stops);
    JSON_DECREF(priv->no_play_launches);
    JSON_DECREF(priv->launching_yunos);
    JSON_DECREF(priv->yuno_opens);
    JSON_DECREF(priv->yunos_status);
    JSON_DECREF(priv->node_alerts);
    JSON_DECREF(priv->alerts_in_email);
    JSON_DECREF(priv->stopped_yunos);
    if(priv->check_binaries_fd >= 0) {
        close(priv->check_binaries_fd);
        priv->check_binaries_fd = -1;
    }
    GBMEM_FREE(priv->check_binaries_buf);
    JSON_DECREF(priv->check_binaries_job);
    JSON_DECREF(priv->cert_sync_state);

    if(priv->audit_file) {
        /*
         *  The console writes still being counted are written before the end
         */
        json_t *jn_records = json_array();
        audit_tty_close_bursts(priv->audit_tty_bursts, jn_records);
        write_audit_records(gobj, jn_records);
        JSON_DECREF(jn_records)
        rotatory_close(priv->audit_file);
        priv->audit_file = 0;
    }
    JSON_DECREF(priv->audit_tty_bursts);

    remove_pid_file();
}

/***************************************************************************
 *      Framework Method start
 ***************************************************************************/
PRIVATE int mt_start(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*-----------------------------*
     *      Get Authzs service
     *-----------------------------*/
    priv->gobj_authz =  gobj_find_service("authz", TRUE);
    gobj_subscribe_event(priv->gobj_authz, 0, 0, gobj);
    gobj_subscribe_event(gobj_yuno(), EV_YUNO_STATUS, 0, gobj);
    json_t *kw_status = json_pack("{s:O, s:O, s:O, s:O, s:O}",
        "health", gobj_read_attr(gobj_yuno(), "health", gobj),
        "health_why", gobj_read_attr(gobj_yuno(), "health_why", gobj),
        "health_detail", gobj_read_attr(gobj_yuno(), "health_detail", gobj),
        "health_since", gobj_read_attr(gobj_yuno(), "health_since", gobj),
        "alerts", gobj_read_attr(gobj_yuno(), "alerts", gobj)
    );
    alerts_from_status(gobj, "", gobj_yuno_role_plus_name(), kw_status);
    JSON_DECREF(kw_status)

    /*----------------------------------------*
     *  Start controlcenter if it has owner
     *----------------------------------------*/
    const char *node_owner = gobj_yuno_node_owner();
    if(strcasecmp(node_owner, "none")!=0) {
        hgobj gobj_controlcenter = gobj_find_service("controlcenter", TRUE);
        /*
         *  The card the control center sees says the os of this node
         *  (list-agents, list-nodes)
         */
        json_t *jn_extra_info = json_deep_copy(gobj_read_json_attr(gobj_controlcenter, "extra_info"));
        if(!json_is_object(jn_extra_info)) {
            JSON_DECREF(jn_extra_info)
            jn_extra_info = json_object();
        }
        json_object_set_new(jn_extra_info, "os", get_os_info());
        /*
         *  Whether the gate of the commands is on (a closed leaf): a deploy
         *  center sees which leaves are closed, and one opened behind it
         */
        json_object_set_new(jn_extra_info, "command_authz",
            json_boolean(gobj_read_bool_attr(gobj_yuno(), "enable_command_authz"))
        );
        gobj_write_new_json_attr(gobj_controlcenter, "extra_info", jn_extra_info);
        gobj_start_tree(gobj_controlcenter);
    }

    /*----------------------------------------*
     *  Cert auto-sync timer (self-healing for
     *  the Let's Encrypt deploy-hook path)
     *----------------------------------------*/
    cert_sync_arm_timer(gobj);

    return 0;
}

/***************************************************************************
 *      Framework Method stop
 ***************************************************************************/
PRIVATE int mt_stop(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*
     *  Close the live consoles (volatil C_PTY services): left running
     *  they reach gobj_end still started ("Destroying a RUNNING gobj").
     *  HACK copy the key: delete_console KW_EXTRACTs it from
     *  list_consoles and the original string dies mid-call.
     */
    clear_timeout(priv->console_timer);
    clear_timeout(priv->webserver_confirm_timer);
    const char *name; json_t *jn_console; void *n;
    json_object_foreach_safe(priv->list_consoles, n, name, jn_console) {
        char *name_ = gbmem_strdup(name);   // any length: a gobj name can exceed NAME_MAX - 1
        delete_console(gobj, name_, NULL);
        GBMEM_FREE(name_);
    }

    /*
     *  And the C_COUNTERs of run/kill/play/pause-yuno still waiting: the
     *  yuno stops only its direct children, so they reach gobj_end still
     *  running. Not answered: their channels are closing.
     */
    json_t *dl_counters = gobj_match_children(gobj, json_pack("{s:s}",
        "__gclass_name__", C_COUNTER
    ));
    /*
     *  The iter holds a reference of each gobj: it is freed BEFORE they are
     *  destroyed. Up to 7.28.2 they were destroyed under it ("gobj
     *  DESTROYING with references") and its free read the gobjs already
     *  gone ("iter gobj with refs <= 0"), at a stop that came while a
     *  run/play-yuno still waited, as a restart right after a deploy.
     */
    size_t n_counters = json_array_size(dl_counters);
    hgobj *counters = NULL;
    if(n_counters > 0) {
        counters = gbmem_malloc(n_counters * sizeof(hgobj));
        if(!counters) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MEMORY,
                "msg",          "%s", "no memory for the C_COUNTERs to stop: left running",
                "counters",     "%d", (int)n_counters,
                NULL
            );
            n_counters = 0;
        }
    }
    for(size_t i = 0; i < n_counters; i++) {
        counters[i] = (hgobj)(size_t)json_integer_value(json_array_get(dl_counters, i));
    }
    gobj_free_iter(dl_counters);
    for(size_t i = 0; i < n_counters; i++) {
        if(gobj_is_running(counters[i])) {
            gobj_stop(counters[i]);
        }
        gobj_destroy(counters[i]);
    }
    GBMEM_FREE(counters);

    clear_timeout(priv->timer);
    if(priv->cert_sync_timer) {
        clear_timeout(priv->cert_sync_timer);
    }
    clear_timeout(priv->restart_wait_timer);
    clear_timeout(priv->orderly_stop_timer);
    clear_timeout(priv->alerts_timer);
    priv->alerts_email_armed = FALSE;
    gobj_unsubscribe_event(gobj_yuno(), EV_YUNO_STATUS, 0, gobj);
    json_object_clear(priv->watches);
    watch_rearm_timer(gobj);
    gobj_unsubscribe_event(priv->gobj_authz, 0, 0, gobj);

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

    /*-------------------------------------------*
     *          Create Treedb System
     *-------------------------------------------*/
    char path[PATH_MAX];
    if(!yuneta_realm_store_dir(
        path,
        sizeof(path),
        "agent",
        gobj_yuno_realm_owner(),
        gobj_yuno_realm_id(),
        "",  // tenant
        "",  // gclass-treedb controls the directories
        TRUE
    )) {
        gobj_log_critical(gobj, LOG_OPT_EXIT_ZERO,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot build or create the store directory",
            NULL
        );
        return -1;
    }
    json_t *kw_treedbs = json_pack("{s:s, s:s, s:b, s:i, s:i, s:i}",
        "path", path,
        "filename_mask", "%Y",  // to management treedbs we don't need multi-files (per day)
        "master", 1,
        "xpermission", 02770,
        "rpermission", 0660,
        "exit_on_error", LOG_OPT_EXIT_ZERO
    );
    priv->gobj_treedbs = gobj_create_service(
        "treedbs",
        C_TREEDB,
        kw_treedbs,
        gobj
    );

    /*
     *  Start treedbs
     */
    gobj_start_tree(priv->gobj_treedbs);

    /*-------------------------------------------*
     *      Load schema
     *      Open treedb agentdb service
     *      (does not return if it does not open)
     *-------------------------------------------*/
    open_agent_treedb(
        gobj,
        priv->gobj_treedbs,
        priv->treedb_agentdb_name,
        sizeof(priv->treedb_agentdb_name)
    );

    /*-------------------------*
     *      Get services
     *-------------------------*/
    priv->resource = gobj_find_service(priv->treedb_agentdb_name, TRUE);

    remove_temp_config_files_of_yunos(gobj);
    refresh_leaf_roles(gobj);

    // Get timeranger of treedb_agentdb, will be used for alarms too
    // priv->tranger_treedb_agentdb = gobj_read_pointer_attr(priv->gobj_treedb_agentdb, "tranger");

    priv->gobj_input_side = gobj_find_service("__input_side__", TRUE);
    gobj_subscribe_event(priv->gobj_input_side, NULL, 0, gobj);

    /*--------------------------------*
     *      Start
     *--------------------------------*/
    get_last_public_port(gobj);
    gobj_start_tree(priv->gobj_input_side);

    /*
     *  The link to the control center, stopped by a pause (mt_pause()):
     *  started again. At the start of the agent mt_start() started it.
     */
    if(strcasecmp(gobj_yuno_node_owner(), "none")!=0) {
        hgobj gobj_controlcenter = gobj_find_service("controlcenter", TRUE);
        if(gobj_controlcenter && !gobj_is_running(gobj_controlcenter)) {
            gobj_start_tree(gobj_controlcenter);
        }
    }

    set_timeout(priv->timer, 3000); // for util_yunos_running

    return 0;
}

/***************************************************************************
 *      Framework Method pause
 ***************************************************************************/
PRIVATE int mt_pause(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*-----------------------------*
     *      Stop services
     *-----------------------------*/
    /*
     *  The watches go with the channels closed below: the yunos are told
     *  to stop publishing now, while their channels are open and the
     *  treedb says which process each one is. Up to 7.30.26 mt_stop did it
     *  after the close: an ERROR "hgobj NULL or DESTROYED" with a stack,
     *  and the yunos were told nothing.
     */
    json_object_clear(priv->watches);
    watch_rearm_timer(gobj);

    /*
     *  Nothing may bring an order once the treedbs are closed: the
     *  operators' side, and the link to the control center, whose orders
     *  run here (cmd_* on priv->resource). The loop goes on running between
     *  the pause and the stop of a shutdown: up to 7.30.26 the link stayed
     *  in session, and an order read the treedb freed below (SIGSEGV).
     */
    gobj_stop_tree(priv->gobj_input_side);
    hgobj gobj_controlcenter = gobj_find_service("controlcenter", FALSE);
    if(gobj_controlcenter && gobj_is_running(gobj_controlcenter)) {
        gobj_stop_tree(gobj_controlcenter);
    }

    /*---------------------------------------*
     *      Close treedb agentdb
     *---------------------------------------*/
    json_decref(gobj_command(priv->gobj_treedbs,
        "close-treedb",
        json_pack("{s:s}",
            "treedb_name", priv->treedb_agentdb_name
        ),
        gobj
    ));
    priv->resource = 0;     // closed: a late reader says it ("gobj NULL"), never reads freed memory

    /*-------------------------*
     *      Stop treedbs
     *-------------------------*/
    if(priv->gobj_treedbs) {
        gobj_stop_tree(priv->gobj_treedbs);
        EXEC_AND_RESET(gobj_destroy, priv->gobj_treedbs)
    }

    clear_timeout(priv->timer);

    return 0;
}

/***************************************************************************
 *      Framework Method
 ***************************************************************************/
PRIVATE int mt_trace_on(hgobj gobj, const char *level, json_t *kw)
{
    treedb_set_trace(TRUE);

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *      Framework Method
 ***************************************************************************/
PRIVATE int mt_trace_off(hgobj gobj, const char *level, json_t *kw)
{
    treedb_set_trace(FALSE);

    KW_DECREF(kw);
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
PRIVATE json_t *cmd_ping(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: pong", gobj_yuno_role_plus_name()),
        0,
        0,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_uuid(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    /*
     *  The uuid travels in `comment` and in `data` as an object. It used to
     *  be a bare string in `data`: legal, but then every client has to
     *  special-case a scalar, and the ones that did not simply dropped it.
     */
    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: %s", gobj_yuno_role_plus_name(), node_uuid()),
        0,
        json_pack("{s:s}", "uuid", node_uuid()),
        kw  // owned
    );
}

/***************************************************************************
 *  Restart agent22 in its systemd unit, with the binary on disk, or start
 *  it when it does not run: the mirror of agent22's upgrade-agent, without
 *  the upload. On a node that builds from source the build (build-package,
 *  `yunetas build`) puts both agents on disk and restarts neither; agent22's
 *  upgrade-agent restarts the main agent, and this restarts agent22. On a
 *  package node the postinst restarts it, and this is a restart (a changed
 *  json of agent22).
 *
 *  Refused (data.reason) without the permission (no-permission), while a
 *  build-package job holds its lock (busy: it replaces the agents on disk;
 *  build-lock-error when the lock cannot be read), when the binary on disk
 *  does not say it is an agent22 (not-agent22), and when an agent22 runs
 *  outside its unit (outside-unit: a start of the unit would meet it and
 *  fail). `sudo -n systemctl restart --no-block`: the answer comes before
 *  agent22 is back, and a failure of it is restart-failed.
 ***************************************************************************/
PRIVATE json_t *cmd_restart_agent22(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    /*----------------------------------------*
     *  Check AUTHZS
     *----------------------------------------*/
    const char *permission = "restart-agent22";
    if(!gobj_user_has_authz(gobj, permission, kw_incref(kw), src)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: No permission to '%s' in service '%s'",
                gobj_yuno_role_plus_name(), permission, gobj_name(gobj)),
            0,
            json_pack("{s:s}", "reason", "no-permission"),
            kw  // owned
        );
    }

    int held = build_package_lock_held(gobj);
    if(held != 0) {
        return msg_iev_build_response(
            gobj,
            -1,
            (held > 0)?
                json_sprintf(
                    "%s: a build-package job runs, and it replaces the agents on disk: "
                    "ask again when it ends (build-package-status of agent22)",
                    gobj_yuno_role_plus_name()) :
                json_sprintf("%s: cannot read the lock of build-package (%s): see the log",
                    gobj_yuno_role_plus_name(), BUILD_PACKAGE_LOCK),
            0,
            json_pack("{s:s}", "reason", (held > 0)? "busy" : "build-lock-error"),
            kw  // owned
        );
    }

    /*----------------------------------------*
     *  The binary on disk, the one that starts
     *----------------------------------------*/
    json_t *jn_disk = yuno_basic_information(gobj, AGENT22_BINARY);
    const char *disk_role = jn_disk? kw_get_str(gobj, jn_disk, "role", "", 0) : "";
    if(strcmp(disk_role, AGENT22_ROLE) != 0) {
        json_t *jn_comment = json_sprintf(
            "%s: %s is not an agent22 (it says role '%s'): not restarted",
            gobj_yuno_role_plus_name(), AGENT22_BINARY, disk_role
        );
        JSON_DECREF(jn_disk)
        return msg_iev_build_response(
            gobj,
            -1,
            jn_comment,
            0,
            json_pack("{s:s}", "reason", "not-agent22"),
            kw  // owned
        );
    }
    char version[NAME_MAX];
    snprintf(version, sizeof(version), "%s", kw_get_str(gobj, jn_disk, "version", "", 0));
    JSON_DECREF(jn_disk)

    /*----------------------------------------*
     *  The one that runs, in its unit or not
     *----------------------------------------*/
    long unit_pid = agent22_unit_pid(gobj);
    if(unit_pid <= 0 && agent22_runs()) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf(
                "%s: agent22 runs outside its systemd unit (%s): not restarted, "
                "stop it and start the unit by hand",
                gobj_yuno_role_plus_name(), AGENT22_UNIT),
            0,
            json_pack("{s:s}", "reason", "outside-unit"),
            kw  // owned
        );
    }

    /*----------------------------------------*
     *  Restart it
     *----------------------------------------*/
    if(restart_agent22_unit(gobj) < 0) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: the restart of %s FAILED: see the log",
                gobj_yuno_role_plus_name(), AGENT22_UNIT),
            0,
            json_pack("{s:s}", "reason", "restart-failed"),
            kw  // owned
        );
    }

    BOOL was_running = (unit_pid > 0)? TRUE : FALSE;
    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_OPERATIONAL,
        "msg",          "%s", was_running? "agent22: restart queued" : "agent22: start queued",
        "unit",         "%s", AGENT22_UNIT,
        "version",      "%s", version,
        NULL
    );

    json_t *jn_comment;
    if(was_running) {
        jn_comment = json_sprintf("%s: restart of %s queued: it starts %s %s",
            gobj_yuno_role_plus_name(), AGENT22_UNIT, AGENT22_ROLE, version
        );
    } else {
        jn_comment = json_sprintf("%s: agent22 did not run: start of %s queued (%s %s)",
            gobj_yuno_role_plus_name(), AGENT22_UNIT, AGENT22_ROLE, version
        );
    }
    return msg_iev_build_response(
        gobj,
        0,
        jn_comment,
        0,
        json_pack("{s:s, s:s, s:b}",
            "unit", AGENT22_UNIT,
            "version", version,
            "was_running", was_running
        ),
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
PRIVATE json_t *cmd_dir_yuneta(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *match = kw_get_str(gobj, kw, "match", 0, 0);
    if(!match) {
        match = ".*";
    }
    const char *subdirectory = kw_get_str(gobj, kw, "subdirectory", "", 0);
    char directory[PATH_MAX];
    if(!build_path(directory, sizeof(directory), "/yuneta", subdirectory, NULL)) {
        return msg_iev_build_response(gobj,
            -1,
            json_sprintf("%s: subdirectory too long", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    return build_dir_listing_response(gobj, directory, match, kw);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_dir_realms(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *match = kw_get_str(gobj, kw, "match", 0, 0);
    if(!match) {
        match = ".*";
    }
    const char *subdirectory = kw_get_str(gobj, kw, "subdirectory", "", 0);
    char directory[PATH_MAX];
    if(!build_path(directory, sizeof(directory), "/yuneta/realms", subdirectory, NULL)) {
        return msg_iev_build_response(gobj,
            -1,
            json_sprintf("%s: subdirectory too long", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    return build_dir_listing_response(gobj, directory, match, kw);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_dir_repos(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *match = kw_get_str(gobj, kw, "match", 0, 0);
    if(!match) {
        match = ".*";
    }
    const char *subdirectory = kw_get_str(gobj, kw, "subdirectory", "", 0);
    char directory[PATH_MAX];
    if(!build_path(directory, sizeof(directory), "/yuneta/repos", subdirectory, NULL)) {
        return msg_iev_build_response(gobj,
            -1,
            json_sprintf("%s: subdirectory too long", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    return build_dir_listing_response(gobj, directory, match, kw);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_dir_store(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *match = kw_get_str(gobj, kw, "match", 0, 0);
    if(!match) {
        match = ".*";
    }

    const char *subdirectory = kw_get_str(gobj, kw, "subdirectory", "", 0);
    char directory[PATH_MAX];
    if(!build_path(directory, sizeof(directory), "/yuneta/store", subdirectory, NULL)) {
        return msg_iev_build_response(gobj,
            -1,
            json_sprintf("%s: subdirectory too long", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    return build_dir_listing_response(gobj, directory, match, kw);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_dir_logs(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *id = kw_get_str(gobj, kw, "id", 0, 0);
    if(!id) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: 'id' required", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    json_t *node = gobj_get_node(
        priv->resource,
        "yunos",
        kw_incref(kw),
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );
    if(!node) {
        return msg_iev_build_response(gobj,
            -1,
            json_sprintf("%s: Yuno not found: %s", gobj_yuno_role_plus_name(), id),
            0,
            0,
            kw  // owned
        );
    }

    char yuno_log_path[PATH_MAX];
    if(!build_yuno_log_path(gobj, node, yuno_log_path, sizeof(yuno_log_path), FALSE)) {
        json_decref(node);
        return msg_iev_build_response(gobj,
            -1,
            json_sprintf("%s: cannot build the logs path of yuno %s",
                gobj_yuno_role_plus_name(), id),
            0,
            0,
            kw  // owned
        );
    }

    json_decref(node);

    return build_dir_listing_response(gobj, yuno_log_path, ".*", kw);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_dir_local_data(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *id = kw_get_str(gobj, kw, "id", 0, 0);
    if(!id) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: 'id' required", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    json_t *node = gobj_get_node(
        priv->resource,
        "yunos",
        kw_incref(kw),
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );
    if(!node) {
        return msg_iev_build_response(gobj,
            -1,
            json_sprintf("%s: Yuno not found: %s", gobj_yuno_role_plus_name(), id),
            0,
            0,
            kw  // owned
        );
    }

    char private_domain[PATH_MAX];
    char yuno_data_path[PATH_MAX];
    const char *work_dir = yuneta_root_dir();
    if(!build_yuno_private_domain(gobj, node, private_domain, sizeof(private_domain)) ||
            !build_path(yuno_data_path, sizeof(yuno_data_path), work_dir, private_domain, NULL)) {
        json_decref(node);
        return msg_iev_build_response(gobj,
            -1,
            json_sprintf("%s: cannot build the data path of yuno %s",
                gobj_yuno_role_plus_name(), id),
            0,
            0,
            kw  // owned
        );
    }

    json_decref(node);

    return build_dir_listing_response(gobj, yuno_data_path, ".*", kw);
}

// /***************************************************************************
//  *
//  ***************************************************************************/
// PRIVATE BOOL read_json_cb(
//     void *user_data,
//     wd_found_type type,     // type found
//     char *fullpath,         // directory+filename found
//     const char *directory,  // directory of found filename
//     char *name,             // dname[255]
//     int level,              // level of tree where file found
//     int index               // index of file inside of directory, relative to 0
// )
// {
//     json_t *jn_dict = user_data;
//     size_t flags = 0;
//     json_error_t error;
//     json_t *jn_attr = json_load_file(fullpath, flags, &error);
//     if(jn_attr) {
//         json_object_set_new(jn_dict, fullpath, jn_attr);
//     } else {
//         jn_attr = json_sprintf("Invalid json in '%s' file, error '%s'", fullpath, error.text);
//         json_object_set_new(jn_dict, fullpath, jn_attr);
//     }
//     return TRUE; // to continue
// }

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_replicate_node(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
//     PRIVATE_DATA *priv = gobj_priv_data(gobj);
//     BOOL upgrade = strstr(cmd, "upgrade")?1:0;
//     int realm_replicates = 0;
//     json_t *kw_ids = 0;
//
//     const char *realm_id = kw_get_str(gobj, kw, "realm_id", 0, 0);
//     if(!empty_string(realm_id)) {
//         json_int_t realm_id = find_last_id_by_name(gobj, "realms", "name", realm_id);
//         if(!realm_id) {
//             return msg_iev_build_response(
//                 gobj,
//                 -1,
//                 json_sprintf("Realm %s not found", realm_id),
//                 0,
//                 0,
//                 kw  // owned
//             );
//         }
//         kw_ids = kwids_id2kwids(realm_id);
//     } else {
//         kw_ids = kwids_extract_and_expand_ids(kw);
//     }
//
//     KW_INCREF(kw_ids); // use later with yunos
//     dl_list_t *iter_realms = gobj_list_nodes(priv->resource, "realms", kw_ids);
//     realm_replicates = dl_size(iter_realms);
//     if(realm_replicates==0) {
//         KW_DECREF(kw_ids);
//         return msg_iev_build_response(
//             gobj,
//             -1,
//             json_sprintf("No realms found"),
//             0,
//             0,
//             kw  // owned
//         );
//     }
//
//     const char *filename = kw_get_str(gobj, kw, "filename", 0, 0);
//     const char *url = kw_get_str(gobj, kw, "url", 0, 0);
//
//     /*----------------------------------*
//      *      Build destination file
//      *----------------------------------*/
//     char fecha[32];
//     char source_[NAME_MAX];
//     if(empty_string(filename)) {
//         /*
//         *  Mask "DD/MM/CCYY-hh:mm:ss-w-ddd"
//         */
//         time_t t;
//         time(&t);
//         strftime(fecha, sizeof(fecha), "%Y-%m-%d", localtime(&t));
//
//         if(!empty_string(realm_id)) {
//             snprintf(source_, sizeof(source_), "%s-%s-realm-%s.json",
//                 upgrade?"upgrade":"replicate",
//                 fecha,
//                 realm_id
//             );
//         } else {
//             gbuffer_t *gbuf_ids = gbuffer_create((size_t)4*1024, (size_t)32*1024);
//
//             hsdata hs_realm; rc_instance_t *i_hs;
//             i_hs = rc_first_instance(iter_realms, (rc_resource_t **)&hs_realm);
//             while(i_hs) {
//                 json_int_t realm_id = SDATA_GET_ID(hs_realm);
//                 gbuffer_printf(gbuf_ids, "-%d", (int)realm_id);
//
//                 /*
//                 *  Next realm
//                 */
//                 i_hs = rc_next_instance(i_hs, (rc_resource_t **)&hs_realm);
//             }
//
//             char *realms_ids = gbuffer_cur_rd_pointer(gbuf_ids);
//             snprintf(source_, sizeof(source_), "%s-%s-realms%s.json",
//                 upgrade?"upgrade":"replicate",
//                 fecha,
//                 realms_ids
//             );
//             gbuffer_decref(gbuf_ids);
//         }
//         filename = source_;
//     }
//     char path[NAME_MAX];
//     yuneta_store_file(path, sizeof(path), "replicates", "", filename, TRUE);
//
//     /*----------------------------------*
//      *      Create json script file
//      *----------------------------------*/
//     FILE *file = fopen(path, "w");
//     if(!file) {
//         KW_DECREF(kw_ids);
//         gobj_free_iter(iter_realms, TRUE, 0);
//         return msg_iev_build_response(
//             gobj,
//             -1,
//             json_sprintf("Cannot create '%s' file", path),
//             0,
//             0,
//             kw  // owned
//         );
//     }
//
//     /*----------------------------------*
//      *      Fill realms
//      *----------------------------------*/
//     hsdata hs_realm; rc_instance_t *i_hs;
//     i_hs = rc_first_instance(iter_realms, (rc_resource_t **)&hs_realm);
//     while(i_hs) {
//         json_t *jn_range_ports = SDATA_GET_JSON(hs_realm xxxx , "range_ports");
//         char *range_ports = json2uglystr(jn_range_ports);
//         fprintf(file, "{\"command\": \"%screate-realm domain='%s' range_ports=%s role='%s' name='%s' bind_ip='%s'\"}\n",
//             upgrade?"-":"",
//             SDATA_GET_STR(hs_realm, "domain"),
//             range_ports,
//             SDATA_GET_STR(hs_realm, "role"),
//             SDATA_GET_STR(hs_realm, "name"),
//             SDATA_GET_STR(hs_realm, "bind_ip")
//         );
//         gbmem_free(range_ports);
//
//         /*
//          *  Next realm
//          */
//         i_hs = rc_next_instance(i_hs, (rc_resource_t **)&hs_realm);
//     }
//     fprintf(file, "\n");
//     gobj_free_iter(iter_realms, TRUE, 0);
//
//     /*---------------------------------------------------------------*
//      *      Fill top yunos with his binaries and configurations
//      *---------------------------------------------------------------*/
//     /*
//      *  Control repeated binaries/configurations
//      */
//     json_t *jn_added_binaries = json_array();
//     json_t *jn_added_configs = json_array();
//
//     dl_list_t *iter_yunos = gobj_list_nodes(priv->resource, "yunos", 0); // Select all yunos
//     json_t *yuno;
//     i_hs = rc_first_instance(iter_yunos, (rc_resource_t **)&hs_yuno);
//     while(i_hs) {
//         BOOL valid_yuno = TRUE;
//         /*
//          *  The rule: only enabled yunos and taged yunos are replicated.
//          */
//         BOOL yuno_disabled = kw_get_bool(gobj, yuno, "yuno_disabled");
//         const char *tag = kw_get_str(gobj, yuno, "yuno_tag");
//         if(empty_string(tag)) {
//             if(yuno_disabled) {
//                 // Sin tag y disabled, ignora en cualquier caso.
//                 valid_yuno = FALSE;
//             }
//         } else {
//             // NEW Version 2.2.5
//             if(yuno_disabled && upgrade) {
//                 // Con tag y disabled, ignora en upgrade, no en replicate.
//                 valid_yuno = FALSE;
//             }
//         }
//         if(!valid_yuno) {
//             /*
//              *  Next
//              */
//             i_hs = rc_next_instance(i_hs, (rc_resource_t **)&hs_yuno);
//             continue;
//         }
//         /*
//          *  Check if yuno belongs to some realm to replicate.
//          */
//         if(json_array_size(json_object_get(kw_ids, "ids"))>0) {
//             json_int_t realm_id = kw_get_str(gobj, yuno, "realm_id", "", KW_REQUIRED);
//             if(!int_in_dict_list(realm_id, kw_ids, "ids")) {
//                 valid_yuno = FALSE;
//             }
//         }
//         if(!valid_yuno) {
//             /*
//              *  Next
//              */
//             i_hs = rc_next_instance(i_hs, (rc_resource_t **)&hs_yuno);
//             continue;
//         }
//
//         /*
//          *  Valid yuno to replicate.
//          */
//         const char *realm_id = kw_get_str(gobj, yuno, "realm_id");
//         if(!realm_id) {
//             realm_id = "";
//         }
//         const char *yuno_role = kw_get_str(gobj, yuno, "yuno_role");
//         const char *yuno_name = kw_get_str(gobj, yuno, "yuno_name");
//         if(!yuno_name) {
//             yuno_name = "";
//         }
//         const char *yuno_tag = kw_get_str(gobj, yuno, "yuno_tag");
//         if(!yuno_tag) {
//             yuno_tag = "";
//         }
//
//         /*
//          *  Order: kill-yuno.
//          */
//         fprintf(file,
//             "{\"command\": \"-kill-yuno realm_id='%s' yuno_role='%s' yuno_name='%s'\"}\n",
//             realm_id,
//             yuno_role,
//             yuno_name
//         );
//
//         /*
//          *  Save yuno's configurations.
//          */
//         dl_list_t *iter_config_ids = xsdata_read_iter(hs_yuno, "config_ids");
//         if(rc_iter_size(iter_config_ids)>0) {
//             hsdata hs_config; rc_instance_t *i_hs;
//             i_hs = rc_first_instance(iter_config_ids, (rc_resource_t **)&hs_config);
//             while(i_hs) {
//                 json_int_t config_id = SDATA_GET_ID(hs_config);
//                 if(int_in_jn_list(config_id, jn_added_configs)) {
//                     /*
//                      *  Next config
//                      */
//                     i_hs = rc_next_instance(i_hs, (rc_resource_t **)&hs_config);
//                     continue;
//                 }
//
//                 const char *name = SDATA_GET_STR(hs_config, "name");
//                 const char *version = SDATA_GET_STR(hs_config, "version");
//                 const char *description = SDATA_GET_STR(hs_config, "description");
//                 json_t *jn_content = SDATA_GET_JSON(hs_config, "zcontent");
//                 char *content = json2uglystr(jn_content);
//                 gbuffer_t *gbuf_base64 = gbuf_string2base64(content, (size_t)strlen(content));
//                 const char *p = gbuffer_cur_rd_pointer(gbuf_base64);
//
//                 fprintf(file,
//                     "{\"command\": \"%screate-config '%s' version='%s' description='%s' content64=%s\"}\n",
//                     upgrade?"-":"",
//                     name,
//                     version,
//                     description,
//                     p
//                 );
//                 gbmem_free(content);
//                 gbuffer_decref(gbuf_base64);
//
//                 json_array_append_new(jn_added_configs, json_integer(config_id));
//
//                 /*
//                  *  Next config
//                  */
//                 i_hs = rc_next_instance(i_hs, (rc_resource_t **)&hs_config);
//             }
//         }
//
//         /*
//          *  Save yuno's binary.
//          */
//         json_int_t binary_id = xsdata_read_uint64(hs_yuno, "binary_id");
//         hsdata hs_binary = gobj_get_node(priv->resource, "binaries", 0, binary_id);
//         if(hs_binary) {
//             if(!int_in_jn_list(binary_id, jn_added_binaries)) {
//                 const char *role = SDATA_GET_STR(hs_binary, "role");
//                 char temp[NAME_MAX];
//                 snprintf(temp, sizeof(temp), "/yuneta/development/output/yunos/%s", role);
//                 if(access(temp, 0)==0) {
//                     fprintf(file,
//                         "{\"command\": \"%sinstall-binary '%s' content64=$$(%s)\"}\n",
//                         upgrade?"-":"",
//                         role,
//                         role
//                     );
//                 } else {
//                     const char *binary = SDATA_GET_STR(hs_binary, "binary");
//                     gbuffer_t *gbuf_base64 = gbuf_file2base64(binary);
//                     char *p = gbuffer_cur_rd_pointer(gbuf_base64);
//
//                     fprintf(file,
//                         "{\"command\": \"%sinstall-binary '%s' content64=%s\"}\n",
//                         upgrade?"-":"",
//                         role,
//                         p
//                     );
//                     gbuffer_decref(gbuf_base64);
//                 }
//
//                 json_array_append_new(jn_added_binaries, json_integer(binary_id));
//             }
//         }
//
//         /*
//          *  Order: create-yuno.
//          */
//         fprintf(file,
//             "{\"command\": \"%screate-yuno realm_id='%s' yuno_role='%s' yuno_name='%s' yuno_tag='%s' disabled=%d\"}\n",
//             upgrade?"-":"",
//             realm_id,
//             yuno_role,
//             yuno_name,
//             yuno_tag,
//             yuno_disabled?1:0
//         );
//
//         if(upgrade) {
//             /*
//              *  Order: top-last con filtro.
//              */
//             json_t *jn_filter = json_pack("{s:s, s:s, s:s, s:b, s:b}",
//                 "realm_id", realm_id,
//                 "yuno_role", yuno_role,
//                 "yuno_name", yuno_name,
//                 "yuno_running", 1,
//                 "yuno_playing", 1
//             );
//             char *filter = json2uglystr(jn_filter);
//             fprintf(file,
//                 "{\"command\": \"-top-last-yuno realm_id='%s' yuno_role='%s' yuno_name='%s'\", \"response_filter\":%s}\n\n",
//                 realm_id,
//                 yuno_role,
//                 yuno_name,
//                 filter
//             );
//             json_decref(jn_filter);
//             gbmem_free(filter);
//         } else {
//             fprintf(file,
//                 "{\"command\": \"-run-yuno realm_id='%s' yuno_role='%s' yuno_name='%s'\"}\n\n",
//                 realm_id,
//                 yuno_role,
//                 yuno_name
//             );
//         }
//
//         /*
//          *  Next
//          */
//         i_hs = rc_next_instance(i_hs, (rc_resource_t **)&hs_yuno);
//     }
//     fprintf(file, "\n\n");
//     gobj_free_iter(iter_yunos, TRUE, 0);
//
//     /*----------------------------------*
//      *      Close
//      *----------------------------------*/
//     json_decref(jn_added_binaries);
//     json_decref(jn_added_configs);
//
//     fclose(file);
//     KW_DECREF(kw_ids);
//
//     /*----------------------------------*
//      *      Execute the file
//      *----------------------------------*/
//     if(!empty_string(url)) {
//         //ybatch_json_command_file(gobj, url, path);
//         // exec json command
//     }
//
//     return msg_iev_build_response(
//         gobj,
//         0,
//         json_sprintf("%d realms replicated in '%s' filename", realm_replicates, path),
//         0,
//         0,
//         kw  // owned
//     );
    /*
     *  Not implemented in v7 (the body above is the v6 one, kept to restore
     *  it): say so. A handler that answers NULL promises an answer later,
     *  and nobody frees its kw.
     */
    return msg_iev_build_response(
        gobj,
        -1,
        json_sprintf("%s: %s is not implemented", gobj_yuno_role_plus_name(), cmd),
        0,
        0,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_replicate_binaries(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
//     PRIVATE_DATA *priv = gobj_priv_data(gobj);
//     int binary_replicates = 0;
//     json_t *kw_ids = 0;
//
//     const char *role = kw_get_str(gobj, kw, "role", 0, 0);
//     if(!empty_string(role)) {
//         json_int_t binary_id = find_last_id_by_name(gobj, "binaries", "role", role);
//         if(!binary_id) {
//             return msg_iev_build_response(
//                 gobj,
//                 -1,
//                 json_sprintf("Binary %s not found", role),
//                 0,
//                 0,
//                 kw  // owned
//             );
//         }
//         kw_ids = kwids_id2kwids(binary_id);
//     } else {
//         kw_ids = kwids_extract_and_expand_ids(kw);
//     }
//
//     dl_list_t *iter_binaries = gobj_list_nodes(priv->resource, "binaries", kw_ids);
//     binary_replicates = dl_size(iter_binaries);
//     if(binary_replicates==0) {
//         return msg_iev_build_response(
//             gobj,
//             -1,
//             json_sprintf("No binary found"),
//             0,
//             0,
//             kw  // owned
//         );
//     }
//
//     const char *filename = kw_get_str(gobj, kw, "filename", 0, 0);
//     const char *url = kw_get_str(gobj, kw, "url", 0, 0);
//
//     /*----------------------------------*
//      *      Build destination file
//      *----------------------------------*/
//     char fecha[32];
//     char source_[NAME_MAX];
//     if(empty_string(filename)) {
//         /*
//         *  Mask "DD/MM/CCYY-hh:mm:ss-w-ddd"
//         */
//         time_t t;
//         time(&t);
//         strftime(fecha, sizeof(fecha), "%Y-%m-%d", localtime(&t));
//
//         if(!empty_string(role)) {
//             snprintf(source_, sizeof(source_), "%s-%s-binary-%s.json",
//                 "replicate",
//                 fecha,
//                 role
//             );
//         } else {
//             gbuffer_t *gbuf_ids = gbuffer_create(4*1024, 32*1024);
//
//             hsdata hs_binary; rc_instance_t *i_hs;
//             i_hs = rc_first_instance(iter_binaries, (rc_resource_t **)&hs_binary);
//             while(i_hs) {
//                 json_int_t binary_id = SDATA_GET_ID(hs_binary);
//                 gbuffer_printf(gbuf_ids, "-%d", (int)binary_id);
//
//                 /*
//                  *  Next binary
//                  */
//                 i_hs = rc_next_instance(i_hs, (rc_resource_t **)&hs_binary);
//             }
//
//             char *binary_ids = gbuffer_cur_rd_pointer(gbuf_ids);
//             snprintf(source_, sizeof(source_), "%s-%s-binaries%s.json",
//                 "replicate",
//                 fecha,
//                 binary_ids
//             );
//             gbuffer_decref(gbuf_ids);
//         }
//         filename = source_;
//     }
//     char path[NAME_MAX];
//     yuneta_store_file(path, sizeof(path), "replicates", "", filename, TRUE);
//
//     /*----------------------------------*
//      *      Create json script file
//      *----------------------------------*/
//     FILE *file = fopen(path, "w");
//     if(!file) {
//         gobj_free_iter(iter_binaries, TRUE, 0);
//         return msg_iev_build_response(
//             gobj,
//             -1,
//             json_sprintf("Cannot create '%s' file", path),
//             0,
//             0,
//             kw  // owned
//         );
//     }
//
//     /*----------------------------*
//      *      Fill binaries
//      *----------------------------*/
//     hsdata hs_binary; rc_instance_t *i_hs;
//     i_hs = rc_first_instance(iter_binaries, (rc_resource_t **)&hs_binary);
//     while(i_hs) {
//         json_int_t binary_id = SDATA_GET_ID(hs_binary);
//         /*
//          *  Save yuno's binary.
//          */
//         hsdata hs_binary = gobj_get_node(priv->resource, "binaries", 0, binary_id);
//         if(hs_binary) {
//             const char *role = SDATA_GET_STR(hs_binary, "role");
//             char temp[NAME_MAX];
//             snprintf(temp, sizeof(temp), "/yuneta/development/output/yunos/%s", role);
//             if(access(temp, 0)==0) {
//                 fprintf(file,
//                     "{\"command\": \"install-binary '%s' content64=$$(%s)\"}\n",
//                     role,
//                     role
//                 );
//             } else {
//                 const char *binary = SDATA_GET_STR(hs_binary, "binary");
//                 gbuffer_t *gbuf_base64 = gbuf_file2base64(binary);
//                 char *p = gbuffer_cur_rd_pointer(gbuf_base64);
//
//                 fprintf(file,
//                     "{\"command\": \"install-binary '%s' content64=%s\"}\n",
//                     role,
//                     p
//                 );
//                 gbuffer_decref(gbuf_base64);
//             }
//         }
//
//         /*
//          *  Next binary
//          */
//         i_hs = rc_next_instance(i_hs, (rc_resource_t **)&hs_binary);
//     }
//
//     fprintf(file, "\n\n");
//
//     /*----------------------------------*
//      *      Close
//      *----------------------------------*/
//
//     fclose(file);
//
//     /*----------------------------------*
//      *      Execute the file
//      *----------------------------------*/
//     if(!empty_string(url)) {
//         //ybatch_json_command_file(gobj, url, path);
//         // exec json command
//     }
//
//     return msg_iev_build_response(
//         gobj,
//         0,
//         json_sprintf("%d binaries replicated in '%s' filename", binary_replicates, path),
//         0,
//         0,
//         kw  // owned
//     );
    /*
     *  Not implemented in v7 (the body above is the v6 one, kept to restore
     *  it): say so. A handler that answers NULL promises an answer later,
     *  and nobody frees its kw.
     */
    return msg_iev_build_response(
        gobj,
        -1,
        json_sprintf("%s: %s is not implemented", gobj_yuno_role_plus_name(), cmd),
        0,
        0,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_list_public_services(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char *resource = "public_services";

    /*
     *  Get a iter of matched resources
     */
    json_t *jn_data = gobj_list_nodes(
        priv->resource,
        resource,
        json_incref(kw), // filter
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );

    /*
     *  Inform
     */
    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: %s", gobj_yuno_role_plus_name(), cmd),
        tranger2_list_topic_desc_cols(gobj_read_pointer_attr(priv->resource, "tranger"), resource),
        jn_data, // owned
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_update_public_service(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char *resource = "public_services";

    /*
     *  The id is required, as in delete-public-service: without it the filter
     *  selects every public service, and up to 7.34.57 they were all updated
     */
    if(empty_string(kw_get_str(gobj, kw, "id", "", 0))) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: update-public-service needs an id: without one it selects every public service",
                gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  Get a iter of matched resources.
     */
    if(!kw_has_key(kw, "__filter__")) {
        json_object_set_new(kw, "__filter__", json_object());
    }
    json_t *iter = gobj_list_nodes(
        priv->resource,
        resource,
        json_incref(kw),
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );

    if(json_array_size(iter)==0) {
        JSON_DECREF(iter)
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Select some public service please",
                gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  Update database, with new data from kw
     *      (fields allowed defined in command parameters)
     */
    int result = 0;
    json_t *jn_data = json_array();

    gobj_log_set_last_message("%s", "");    // the cause answered is of these updates
    int idx; json_t *node;
    json_array_foreach(iter, idx, node) {
        json_t *update = kw_duplicate(gobj, kw);
        json_object_set(update, "id", kw_get_dict_value(gobj, node, "id", 0, KW_REQUIRED));

        json_t *public_service = gobj_update_node(
            priv->resource,
            resource,
            update,
            json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
            src
        );
        if(public_service) {
            json_array_append_new(jn_data, public_service);
        } else {
            result += -1;
        }
    }
    json_decref(iter);

    /*
     *  Inform
     */
    return msg_iev_build_response(
        gobj,
        result,
        result<0?
            json_sprintf("%s: %s", gobj_yuno_role_plus_name(), last_failure_cause()):
            json_sprintf("%s: Updated", gobj_yuno_role_plus_name()),
        tranger2_list_topic_desc_cols(gobj_read_pointer_attr(priv->resource, "tranger"), resource),
        jn_data, // owned
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_delete_public_service(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char *resource = "public_services";

    BOOL force = kw_get_bool(gobj, kw, "force", 0, KW_WILD_NUMBER);

    /*
     *  The id is required. Without it the filter is empty and selects
     *  every public service: up to 7.29.3 `delete-public-service` with no
     *  id deleted them all. Checked here, not with SDF_REQUIRED: the
     *  parser takes a required parameter by position, and refuses the
     *  `id=X` every caller writes.
     */
    if(empty_string(kw_get_str(gobj, kw, "id", "", 0))) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: delete-public-service needs an id: without one it selects every public service",
                gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  Get a iter of matched resources.
     */
    json_t *iter = gobj_list_nodes(
        priv->resource,
        resource,
        json_incref(kw), // filter
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );

    if(json_array_size(iter)==0) {
        JSON_DECREF(iter)
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Select some public service please",
                gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  Delete
     */
    int result = 0;
    json_t *jn_data = json_array();     // the ones deleted
    json_t *jn_comment = 0;

    int idx; json_t *node;
    json_array_foreach(iter, idx, node) {
        const char *id = kw_get_str(gobj, node, "id", "", 0);
        gobj_log_set_last_message("%s", "");    // the cause answered is this delete's
        if(delete_node_of_a_command(
                gobj, resource, json_incref(node), json_pack("{s:b, s:b}", "force", force, "ignore_snaps", force), src)<0) {
            /*
             *  Said with the ones deleted before it (in `data`): up to
             *  7.29.3 the answer was the cause alone, and `data` named the
             *  one that failed among them
             */
            char after[64] = "";
            int not_tried = (int)json_array_size(iter) - idx - 1;
            if(not_tried > 0) {
                snprintf(after, sizeof(after), "; %d not tried, after it", not_tried);
            }
            jn_comment = json_sprintf(
                "%s: public service '%s' NOT deleted: %s; before it, %d public services deleted%s",
                gobj_yuno_role_plus_name(), id, last_failure_cause(),
                (int)json_array_size(jn_data), after
            );
            result = -1;
            break;
        }
        json_array_append_new(jn_data, json_string(id));
    }

    JSON_DECREF(iter)

    if(!jn_comment) {
        jn_comment = json_sprintf("%s: %d public services deleted",
            gobj_yuno_role_plus_name(), (int)json_array_size(jn_data));
    }
    return msg_iev_build_response(
        gobj,
        result,
        jn_comment,
        0,
        jn_data,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_list_realms(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char *resource = "realms";

    /*
     *  Get a iter of matched resources
     */
    json_t *jn_data = gobj_list_nodes(
        priv->resource,
        resource,
        json_incref(kw), // filter
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );

    /*
     *  Inform
     */
    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: %s", gobj_yuno_role_plus_name(), cmd),
        tranger2_list_topic_desc_cols(gobj_read_pointer_attr(priv->resource, "tranger"), resource),
        jn_data, // owned
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_check_realm(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char *resource = "realms";

    const char *id = kw_get_str(gobj, kw, "id", "", 0);
    if(empty_string(id)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What realm id?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    json_t *node = gobj_get_node(
        priv->resource,
        resource,
        kw_incref(kw),
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );
    int ret = node?0:-1;

    /*
     *  Inform
     */
    return msg_iev_build_response(
        gobj,
        ret,
        ret<0?
            json_sprintf("%s: Not found!", gobj_yuno_role_plus_name()):
            json_sprintf("%s: Exists!", gobj_yuno_role_plus_name()),
        tranger2_list_topic_desc_cols(gobj_read_pointer_attr(priv->resource, "tranger"), resource),
        json_pack("[o]", node), // owned
        kw  // owned
    );
}

/***************************************************************************
 *  The answer that refuses the `range_ports` of a create-realm or an
 *  update-realm, or NULL when it is absent or a range of ports.
 ***************************************************************************/
PRIVATE json_t *refuse_bad_range_ports(hgobj gobj, json_t *kw)
{
    json_t *jn_range = json_object_get(kw, "range_ports");
    if(json_absent(jn_range)) {
        return NULL;
    }
    char why[160];
    if(check_range_ports(jn_range, why, sizeof(why)) < 0) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: %s", gobj_yuno_role_plus_name(), why),
            0,
            0,
            kw  // owned
        );
    }
    return NULL;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_create_realm(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char *resource = "realms";

    const char *realm_owner = kw_get_str(gobj, kw, "realm_owner", "", 0);
    const char *realm_role = kw_get_str(gobj, kw, "realm_role", "", 0);
    const char *realm_name = kw_get_str(gobj, kw, "realm_name", "", 0);
    const char *realm_env = kw_get_str(gobj, kw, "realm_env", "", 0);

    if(empty_string(realm_owner)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What realm owner?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    if(empty_string(realm_role)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What realm role?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    if(empty_string(realm_name)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What realm name?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    if(empty_string(realm_env)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What realm environment?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    json_t *refused = refuse_bad_range_ports(gobj, kw);
    if(refused) {
        return refused;
    }

    /*------------------------------------------------*
     *      Check if already exists
     *------------------------------------------------*/
    json_t *kw_find = json_pack("{s:s, s:s, s:s, s:s}",
        "realm_owner", realm_owner,
        "realm_role", realm_role,
        "realm_name", realm_name,
        "realm_env", realm_env
    );

    json_t *iter = gobj_list_nodes(
        priv->resource,
        resource,
        kw_find, // filter
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );
    if(json_array_size(iter)) {
        /*
         *  1 o more records, yuno already stored and without overwrite.
         */
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Realm already exists", gobj_yuno_role_plus_name()),
            tranger2_list_topic_desc_cols(gobj_read_pointer_attr(priv->resource, "tranger"), resource),
            iter,
            kw  // owned
        );
    }
    JSON_DECREF(iter)

    /*
     *  Add to database
     */
    KW_INCREF(kw);
    gobj_log_set_last_message("%s", "");    // the cause answered is this create's
    json_t *node = gobj_create_node(
        priv->resource,
        resource,
        kw,
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );
    if(!node) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Cannot create realm: %s",
                gobj_yuno_role_plus_name(), last_failure_cause()),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  Convert result in json
     */
    json_t *jn_data = json_array();
    json_array_append_new(jn_data, node);

    /*
     *  Inform
     */
    return msg_iev_build_response(
        gobj,
        0,
        0,
        tranger2_list_topic_desc_cols(gobj_read_pointer_attr(priv->resource, "tranger"), resource),
        jn_data, // owned
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_update_realm(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char *resource = "realms";

    /*
     *  The id is required, as in delete-realm: without it the filter
     *  selects every realm, and up to 7.34.57 they were all updated
     */
    if(empty_string(kw_get_str(gobj, kw, "id", "", 0))) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: update-realm needs an id: without one it selects every realm",
                gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    json_t *refused = refuse_bad_range_ports(gobj, kw);
    if(refused) {
        return refused;
    }

    /*
     *  Get a iter of matched resources.
     */
    if(!kw_has_key(kw, "__filter__")) {
        json_object_set_new(kw, "__filter__", json_object());
    }
    json_t *iter = gobj_list_nodes(
        priv->resource,
        resource,
        json_incref(kw), // filter
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );

    if(json_array_size(iter)==0) {
        JSON_DECREF(iter)
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Select some realm please", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  Update database, with new data from kw
     *      (fields allowed defined in command parameters)
     */
    int result = 0;
    json_t *jn_data = json_array();

    gobj_log_set_last_message("%s", "");    // the cause answered is of these updates
    int idx; json_t *node;
    json_array_foreach(iter, idx, node) {
        json_t *update = kw_duplicate(gobj, kw);
        json_object_set(update, "id", kw_get_dict_value(gobj, node, "id", 0, KW_REQUIRED));

        json_t *realm = gobj_update_node(
            priv->resource,
            resource,
            update,
            json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
            src
        );
        if(realm) {
            json_array_append_new(jn_data, realm);
        } else {
            result += -1;
        }
    }
    json_decref(iter);

    /*
     *  Inform
     */

    return msg_iev_build_response(
        gobj,
        result,
        result<0?
            json_sprintf("%s: %s", gobj_yuno_role_plus_name(), last_failure_cause()):
            json_sprintf("%s: Updated", gobj_yuno_role_plus_name()),
        tranger2_list_topic_desc_cols(gobj_read_pointer_attr(priv->resource, "tranger"), resource),
        jn_data, // owned
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_delete_realm(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char *resource = "realms";

    BOOL force = kw_get_bool(gobj, kw, "force", 0, KW_WILD_NUMBER);

    /*
     *  The id is required. Without it the filter is empty and selects
     *  every realm: up to 7.29.3 `delete-realm` with no id deleted every
     *  realm with no yunos. Checked here, not with SDF_REQUIRED: the
     *  parser takes a required parameter by position, and refuses the
     *  `id=X` every caller writes.
     */
    if(empty_string(kw_get_str(gobj, kw, "id", "", 0))) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: delete-realm needs an id: without one it selects every realm",
                gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  Get a iter of matched resources.
     */
    json_t *iter = gobj_list_nodes(
        priv->resource,
        resource,
        json_incref(kw), // filter
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );

    if(json_array_size(iter)==0) {
        JSON_DECREF(iter)
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Select some realm please", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  Check conditions to delete
     */
    int idx; json_t *node;
    json_array_foreach(iter, idx, node) {
        json_t *yunos = kw_get_list(gobj, node, "yunos", 0, KW_REQUIRED);
        int use = json_array_size(yunos);

        if(use > 0) {
            json_t *comment = json_sprintf(
                "%s: Cannot delete realm '%s'. Using in %d yunos",
                gobj_yuno_role_plus_name(),
                kw_get_str(gobj, node, "id", "", KW_REQUIRED),
                use
            );
            JSON_DECREF(iter)
            return msg_iev_build_response(
                gobj,
                -1,
                comment,
                0,
                0,
                kw  // owned
            );
        }
    }

    /*
     *  Delete
     */
    int result = 0;
    json_t *jn_data = json_array();     // the ones deleted
    json_t *jn_comment = 0;
    json_array_foreach(iter, idx, node) {
        const char *id = kw_get_str(gobj, node, "id", "", 0);
        gobj_log_set_last_message("%s", "");    // the cause answered is this delete's
        if(delete_node_of_a_command(
                gobj, resource, json_incref(node), json_pack("{s:b, s:b}", "force", force, "ignore_snaps", force), src)<0) {
            /*
             *  Said with the ones deleted before it (in `data`): up to
             *  7.29.3 the answer was the cause alone, and `data` named the
             *  one that failed among them
             */
            char after[64] = "";
            int not_tried = (int)json_array_size(iter) - idx - 1;
            if(not_tried > 0) {
                snprintf(after, sizeof(after), "; %d not tried, after it", not_tried);
            }
            jn_comment = json_sprintf(
                "%s: realm '%s' NOT deleted: %s; before it, %d realms deleted%s",
                gobj_yuno_role_plus_name(), id, last_failure_cause(),
                (int)json_array_size(jn_data), after
            );
            result = -1;
            break;
        }
        json_array_append_new(jn_data, json_string(id));
    }

    JSON_DECREF(iter)

    if(!jn_comment) {
        jn_comment = json_sprintf("%s: %d realms deleted",
            gobj_yuno_role_plus_name(), (int)json_array_size(jn_data));
    }
    return msg_iev_build_response(
        gobj,
        result,
        jn_comment,
        0,
        jn_data,
        kw  // owned
    );
}

/***************************************************************************
 *  Add the on-disk file time of each record's `binary` as the sibling of
 *  `size`: `time` (epoch seconds) and `time_str` (local timestamp). This lets
 *  a consumer (sync_binaries) detect a rebuild that kept the byte count
 *  identical — a relink against a changed static lib, or a one-char edit — by
 *  comparing the local file's mtime against the installed slot's, since `size`
 *  alone would call it up-to-date.
 *
 *  Computed live by stat()'ing the stored path: it covers records installed
 *  before this field existed and never mutates the in-memory treedb node (the
 *  array elements are fresh node_collapsed_view dicts, not store references).
 ***************************************************************************/
PRIVATE void add_binary_file_time(json_t *jn_data)
{
    if(!json_is_array(jn_data)) {
        return;
    }
    size_t idx; json_t *node;
    json_array_foreach(jn_data, idx, node) {
        const char *binary = json_string_value(json_object_get(node, "binary"));
        if(empty_string(binary)) {
            continue;
        }
        struct stat st;
        if(stat(binary, &st) != 0) {
            // No log: a slot whose file was pruned is not an error here.
            continue;
        }
        char timestamp[80];
        t2timestamp(timestamp, sizeof(timestamp), st.st_mtime, TRUE);
        json_object_set_new(node, "time", json_integer((json_int_t)st.st_mtime));
        json_object_set_new(node, "time_str", json_string(timestamp));
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_list_binaries(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char *resource = "binaries";

    /*
     *  list-binaries shows ONE node per id (role): the in-memory primary.
     *  Every installed (role, version) is surfaced by the sibling
     *  `list-binaries-instances` (gobj_list_instances) instead. The pkey2
     *  refresh of tr_treedb's runtime save_node made an update-binary of
     *  the primary's version show at once. It does not move the primary:
     *  after an install-binary of a new version the primary is still the
     *  old one until deactivate-snap reloads the treedb, and the reload
     *  takes the newest record of the role, not the highest version.
     */
    json_t *jn_data = gobj_list_nodes(
        priv->resource,
        resource,
        json_incref(kw), // filter
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );

    add_binary_file_time(jn_data);

    /*
     *  Inform
     */
    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: %s", gobj_yuno_role_plus_name(), cmd),
        tranger2_list_topic_desc_cols(gobj_read_pointer_attr(priv->resource, "tranger"), resource),
        jn_data, // owned
        kw  // owned
    );
}

/***************************************************************************
 *  Get the information returned of executing  ``yuno --role``
 ***************************************************************************/
PRIVATE json_t *yuno_basic_information(hgobj gobj, const char *cmd)
{
    /*
     *  Execute cmd --role
     */
    /*
     *  run_command() goes through sh -c: the path goes in single quotes,
     *  each ' of it as '\'' -- the shell reads it as one word, whatever it
     *  holds. Up to 7.29.3 it went in bare.
     */
    char command[2*PATH_MAX + 32];
    size_t n = 0;
    BOOL fits = TRUE;
    command[n++] = '\'';
    for(const char *c = cmd; *c && fits; c++) {
        if(*c == '\'') {
            if(n + 4 >= sizeof(command)) {
                fits = FALSE;
                break;
            }
            memcpy(command + n, "'\\''", 4);
            n += 4;
        } else {
            if(n + 1 >= sizeof(command)) {
                fits = FALSE;
                break;
            }
            command[n++] = *c;
        }
    }
    const char *tail = "' --print-role";
    if(!fits || n + strlen(tail) >= sizeof(command)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Path of the binary too long",
            "path",         "%s", cmd,
            NULL
        );
        return NULL;
    }
    memcpy(command + n, tail, strlen(tail) + 1);
    gbuffer_t *gbuf = run_command_timeout(
        command,
        (int)gobj_read_integer_attr(gobj, "timeout_print_role")
    );
    if(!gbuf) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Incorrect binary",
            "command",      "%s", command,
            NULL
        );
        return NULL;
    }
    char *cmd_output = gbuffer_cur_rd_pointer(gbuf);

    if(empty_string(cmd_output)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Incorrect binary",
            "command",      "%s", command,
            NULL
        );
        gbuffer_decref(gbuf);
        return NULL;
    }

    /*
     *  Parse output
     */
    char *p = strchr(cmd_output, '{');
    if(!p) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Dict not found",
            "command",      "%s", command,
            "output",       "%s", cmd_output,
            NULL
        );
        gbuffer_decref(gbuf);
        return NULL;
    }
    json_t *jn_basic_info = legalstring2json(p, TRUE);
    gbuffer_decref(gbuf);
    return jn_basic_info;
}

/***************************************************************************
 *  The comment of an install-binary, update-binary, create-config or
 *  update-config: the version written, and whether the highest version of
 *  the key was saved again after it (save_highest_version_last()).
 ***************************************************************************/
PRIVATE json_t *build_version_written_comment(
    const char *version,
    int saved_again,    // what save_highest_version_last() answered
    const char *highest
)
{
    if(saved_again > 0) {
        return json_sprintf(
            "%s: version: %s. Version %s written again, so that a reload keeps it as the primary",
            gobj_yuno_role_plus_name(), version, highest
        );
    }
    if(saved_again < 0) {
        return json_sprintf(
            "%s: version: %s. Version %s could NOT be written again: "
            "a reload can make %s the primary (see the log)",
            gobj_yuno_role_plus_name(), version, highest, version
        );
    }
    return json_sprintf("%s: version: %s", gobj_yuno_role_plus_name(), version);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_install_binary(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char *resource = "binaries";

    const char *id = kw_get_str(gobj, kw, "id", "", 0);

    /*
     *  `id` becomes a filename under the realm "temp" dir, run by
     *  yuno_basic_information() (which also quotes it for the shell).
     *  build_path() does not strip shell metacharacters.
     */
    if(!is_safe_binary_name(gobj, "id", id)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf(
                "%s: invalid 'id': only [A-Za-z0-9._-] allowed, "
                "not starting with '.', no '..'",
                gobj_yuno_role_plus_name()
            ),
            0,
            0,
            kw  // owned
        );
    }

    const char *content64 = kw_get_str(gobj, kw, "content64", "", 0);
    if(empty_string(content64)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: No data in content64", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    gbuffer_t *gbuf_content = gbuffer_base64_to_binary_from_peer(gobj, content64, strlen(content64));
    if(!gbuf_content) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Bad data in content64", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    char path[PATH_MAX];
    if(!yuneta_realm_file(path, sizeof(path), "temp", id, TRUE)) {
        GBUFFER_DECREF(gbuf_content);
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: cannot build the temporary path of '%s'",
                gobj_yuno_role_plus_name(), id),
            0,
            0,
            kw  // owned
        );
    }
    /*
     *  The sha256 of the bytes received, for the record: a tool compares it
     *  with the bytes it sent, and check-binaries with the file on disk
     */
    char content_sha256[SHA256_HEX_LEN + 1] = "";
    if(sha256_hex(
            gbuffer_cur_rd_pointer(gbuf_content),
            gbuffer_leftbytes(gbuf_content),
            content_sha256,
            sizeof(content_sha256))<0) {
        content_sha256[0] = 0;  // Error already logged
    }
    gbuf2file(
        gobj,
        gbuf_content, // owned
        path,
        yuneta_xpermission(),
        TRUE
    );

    json_t *jn_basic_info = yuno_basic_information(gobj, path);
    if(!jn_basic_info) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: It seems a wrong yuno binary", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    /*------------------------------------------------*
     *      Binary received.
     *------------------------------------------------*/
    const char *binary_role = kw_get_str(gobj, jn_basic_info, "role", 0, 0);
    const char *binary_version = kw_get_str(gobj, jn_basic_info, "version", "", 0);
    json_t *jn_tags = kw_get_dict_value(gobj, jn_basic_info, "tags", 0, 0);

    /*
     *  They name /yuneta/repos/<tags>/<role>/<version>: an empty version
     *  would make the role's own directory the one of this version.
     */
    if(!is_safe_binary_name(gobj, "role", binary_role) ||
            !is_safe_binary_name(gobj, "version", binary_version)) {
        json_t *comment = json_sprintf(
            "%s: the binary says role '%s' version '%s': only [A-Za-z0-9._-] allowed, "
            "not starting with '.', no '..'",
            gobj_yuno_role_plus_name(), binary_role? binary_role: "", binary_version
        );
        JSON_DECREF(jn_basic_info);
        return msg_iev_build_response(
            gobj,
            -1,
            comment,
            0,
            0,
            kw  // owned
        );
    }

    if(!yuno_version_has_a_comparable_shape(binary_version)) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Binary version neither x.y.z nor x.y.z-a.b.c "
                                  "(nor the old x.y.z.0): its releases may not compare in order",
            "role",         "%s", binary_role? binary_role : "",
            "version",      "%s", binary_version,
            NULL
        );
    }

    /*------------------------------------------------*
     *      Check if already exists
     *------------------------------------------------*/
    json_t *kw_find = json_pack("{s:s, s:s}",
        "id", binary_role,
        "version", binary_version
    );

    json_t *iter = gobj_list_nodes(
        priv->resource,
        resource,
        kw_find, // filter
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );
    if(json_array_size(iter)) {
        /*
         *  1 o more records, yuno already stored and without overwrite.
         */
        json_t *comment = json_sprintf(
            "%s: Binary already exists: role %s, version %s",
            gobj_yuno_role_plus_name(),
            binary_role, binary_version
        );
        JSON_DECREF(iter)
        json_t *msg_webix = msg_iev_build_response(
            gobj,
            -1,
            comment,
            tranger2_list_topic_desc_cols(gobj_read_pointer_attr(priv->resource, "tranger"), resource),
            iter,
            kw  // owned
        );
        JSON_DECREF(jn_basic_info);
        return msg_webix;
    }
    JSON_DECREF(iter)

    /*------------------------------------------------*
     *      Store in filesystem
     *------------------------------------------------*/
    /*
     *  Destination: inside of /yuneta/repos
     *      {{tags}}/{{role}}/{{version}}/binary.exe
     */
    char destination[PATH_MAX];
    if(!yuneta_repos_yuno_dir(
            destination,
            sizeof(destination),
            jn_tags,
            binary_role,
            binary_version,
            TRUE
        ) || access(destination,0)!=0 ||
        !yuneta_repos_yuno_file(
            destination,
            sizeof(destination),
            jn_tags,
            binary_role,
            binary_version,
            binary_role,
            TRUE
        )) {
        JSON_DECREF(jn_basic_info);
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: cannot build or create the repos directory of '%s' '%s'",
                gobj_yuno_role_plus_name(), binary_role, binary_version
            ),
            0,
            0,
            kw  // owned
        );
    }
    /*
     *  Overwrite, the overwrite filter was above.
     */
    if(copyfile(path, destination, yuneta_xpermission(), TRUE)<0) {
         gobj_log_error(gobj, 0,
             "function",     "%s", __FUNCTION__,
             "msgset",       "%s", MSGSET_SYSTEM,
             "msg",          "%s", "copyfile() FAILED",
             "path",         "%s", path,
             "destination",  "%s", destination,
             NULL
         );
         JSON_DECREF(jn_basic_info);
         return msg_iev_build_response(
             gobj,
             -1,
             json_sprintf(
                 "%s: Cannot copy '%s' to '%s'",
                 gobj_yuno_role_plus_name(),
                 path,
                 destination
             ),
             0,
             0,
             kw  // owned
         );
     }

    /*------------------------------------------------*
     *      Store in db
     *------------------------------------------------*/
    json_object_set_new(
        jn_basic_info,
        "size",
        json_integer(
            (json_int_t)filesize(destination)
        )
    );
    json_object_set_new(
        jn_basic_info,
        "binary",
        json_string(destination)
    );
    json_object_set_new(
        jn_basic_info,
        "sha256",
        json_string(content_sha256)
    );
    if(id) {
        json_object_set_new(
            jn_basic_info,
            "id",
            json_string(id)
        );
    }

    /*
     *  Add to database
     */
    gobj_log_set_last_message("%s", "");    // the cause answered is this create's
    json_t *node = gobj_create_node(
        priv->resource,
        resource,
        jn_basic_info,
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );
    if(!node) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Cannot create binary: %s",
                gobj_yuno_role_plus_name(), last_failure_cause()),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  A version lower than the highest installed is the newest record of
     *  the role now: the highest goes on top again, for the next reload.
     */
    char highest[NAME_MAX];
    const char *version = kw_get_str(gobj, node, "version", "", KW_REQUIRED);
    int saved_again = save_highest_version_last(
        gobj,
        priv->resource,
        resource,
        kw_get_str(gobj, node, "id", "", KW_REQUIRED),
        version,
        highest,
        sizeof(highest)
    );
    json_t *comment = build_version_written_comment(version, saved_again, highest);

    /*
     *  Convert result in json
     */
    json_t *jn_data = json_array();
    json_array_append_new(jn_data, node);

    /*
     *  Inform
     */
    return msg_iev_build_response(
        gobj,
        0,
        comment,
        tranger2_list_topic_desc_cols(gobj_read_pointer_attr(priv->resource, "tranger"), resource),
        jn_data, // owned
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_update_binary(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char *resource = "binaries";

    const char *id = kw_get_str(gobj, kw, "id", "", 0);
    if(!id) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: 'id' required", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    json_t *node = gobj_get_node(
        priv->resource,
        resource,
        kw_incref(kw),
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );
    if(!node) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Binary not found", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    const char *role = kw_get_str(gobj, node, "id", "", KW_REQUIRED);
    if(!is_safe_binary_name(gobj, "id", role)) {
        json_t *comment = json_sprintf(
            "%s: invalid binary id '%s': only [A-Za-z0-9._-] allowed, "
            "not starting with '.', no '..'",
            gobj_yuno_role_plus_name(), role
        );
        json_decref(node);  // after the comment: `role` is in it
        return msg_iev_build_response(
            gobj,
            -1,
            comment,
            0,
            0,
            kw  // owned
        );
    }

    const char *content64 = kw_get_str(gobj, kw, "content64", "", 0);
    if(empty_string(content64)) {
        json_decref(node);
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: No data in content64", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    gbuffer_t *gbuf_content = gbuffer_base64_to_binary_from_peer(gobj, content64, strlen(content64));
    if(!gbuf_content) {
        json_decref(node);
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Bad data in content64", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    char path[PATH_MAX];
    if(!yuneta_realm_file(path, sizeof(path), "temp", role, TRUE)) {
        GBUFFER_DECREF(gbuf_content);
        json_decref(node);
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: cannot build the temporary path of '%s'",
                gobj_yuno_role_plus_name(), role),
            0,
            0,
            kw  // owned
        );
    }
    /*
     *  The sha256 of the bytes received, for the record: a tool compares it
     *  with the bytes it sent, and check-binaries with the file on disk
     */
    char content_sha256[SHA256_HEX_LEN + 1] = "";
    if(sha256_hex(
            gbuffer_cur_rd_pointer(gbuf_content),
            gbuffer_leftbytes(gbuf_content),
            content_sha256,
            sizeof(content_sha256))<0) {
        content_sha256[0] = 0;  // Error already logged
    }
    gbuf2file(
        gobj,
        gbuf_content, // owned
        path,
        yuneta_xpermission(),
        TRUE
    );

    json_t *jn_basic_info = yuno_basic_information(gobj, path);
    if(!jn_basic_info) {
        json_decref(node);
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf(
                "%s: It seems a wrong yuno binary: %s",
                gobj_yuno_role_plus_name(), path
            ),
            0,
            0,
            kw  // owned
        );
    }

    /*------------------------------------------------*
     *      Binary received.
     *------------------------------------------------*/
    const char *binary_role = kw_get_str(gobj, jn_basic_info, "role", "", 0);
    const char *binary_version = kw_get_str(gobj, jn_basic_info, "version", "", 0);
    json_t *jn_tags = kw_get_dict_value(gobj, jn_basic_info, "tags", 0, 0);

    /*
     *  The row of THAT version, not the primary one: the primary is the
     *  version installed last, and up to 7.28.9 a rebuild of an older
     *  version was merged into it. A version that is not installed, or a
     *  binary of another role, is refused: install-binary adds a version.
     */
    json_t *installed = NULL;
    if(strcmp(binary_role, role)==0 && is_safe_binary_name(gobj, "version", binary_version)) {
        installed = find_binary_version(gobj, priv->resource, role, binary_version);
    }
    if(!installed) {
        json_t *comment = json_sprintf(
            "%s: binary '%s' version '%s' is not installed here (it is a binary of '%s'): "
            "update-binary replaces an installed version, install-binary adds one",
            gobj_yuno_role_plus_name(),
            role,
            binary_version,
            binary_role
        );
        JSON_DECREF(jn_basic_info);
        json_decref(node);  // after the comment: `role` is in it
        return msg_iev_build_response(
            gobj,
            -1,
            comment,
            0,
            0,
            kw  // owned
        );
    }
    json_decref(node);
    node = installed;
    role = kw_get_str(gobj, node, "id", "", KW_REQUIRED);

    /*------------------------------------------------*
     *      Store in filesystem
     *------------------------------------------------*/
    /*
     *  Destination: inside of /yuneta/repos
     *      {{tags}}/{{role}/{{version}}/binary.exe
     */
    char destination[PATH_MAX];
    if(!yuneta_repos_yuno_dir(
            destination,
            sizeof(destination),
            jn_tags,
            binary_role,
            binary_version,
            TRUE
        ) || access(destination,0)!=0 ||
        !yuneta_repos_yuno_file(
            destination,
            sizeof(destination),
            jn_tags,
            binary_role,
            binary_version,
            binary_role,
            TRUE
        )) {
        JSON_DECREF(jn_basic_info);
        json_decref(node);
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: cannot build or create the repos directory of '%s' '%s'",
                gobj_yuno_role_plus_name(), binary_role, binary_version
            ),
            0,
            0,
            kw  // owned
        );
    }
    /*
     *  Overwrite, the overwrite filter was above.
     */
    if(copyfile(path, destination, yuneta_xpermission(), TRUE)<0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "copyfile() FAILED",
            "path",         "%s", path,
            "destination",  "%s", destination,
            NULL
        );
        JSON_DECREF(jn_basic_info);
        json_decref(node);
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf(
                "%s: Cannot copy '%s' to '%s'",
                gobj_yuno_role_plus_name(),
                path,
                destination
            ),
            0,
            0,
            kw  // owned
        );
    }

    /*------------------------------------------------*
     *  Update the resource
     *------------------------------------------------*/
    json_object_set_new(
        jn_basic_info,
        "size",
        json_integer(
            (json_int_t)filesize(destination)
        )
    );
    json_object_set_new(
        jn_basic_info,
        "binary",
        json_string(destination)
    );
    json_object_set_new(
        jn_basic_info,
        "sha256",
        json_string(content_sha256)
    );
    if(!json_is_object(json_object_get(jn_basic_info, "build"))) {
        json_object_set_new(jn_basic_info, "build", json_object()); // not the one of the replaced binary
    }
    //"tags"
    json_object_update(node, jn_basic_info);
    JSON_DECREF(jn_basic_info);

    gobj_log_set_last_message("%s", "");    // the cause answered is this update's
    node = gobj_update_node(
        priv->resource,
        resource,
        node,
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );
    if(!node) {
        /*
         *  The file is in place, the record is not: sync-binaries read the
         *  old result 0 as "installed" (up to 7.24.1).
         */
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: binary copied but its record was NOT updated: %s",
                gobj_yuno_role_plus_name(), last_failure_cause()),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  An older version than the highest installed is the newest record of
     *  the role now: the highest goes on top again, for the next reload.
     */
    char highest[NAME_MAX];
    const char *version = kw_get_str(gobj, node, "version", "", KW_REQUIRED);
    int saved_again = save_highest_version_last(
        gobj,
        priv->resource,
        resource,
        kw_get_str(gobj, node, "id", "", KW_REQUIRED),
        version,
        highest,
        sizeof(highest)
    );
    json_t *comment = build_version_written_comment(version, saved_again, highest);

    /*
     *  Convert result in json
     */
    json_t *jn_data = json_array();
    json_array_append_new(jn_data, node);

    /*
     *  Inform
     */
    json_t *webix = msg_iev_build_response(
        gobj,
        0,
        comment,
        tranger2_list_topic_desc_cols(gobj_read_pointer_attr(priv->resource, "tranger"), resource),
        jn_data, // owned
        kw  // owned
    );

    return webix;
}

/***************************************************************************
 *  Select the node(s) a delete-* command will act on.
 *
 *  When the caller supplies the topic's pkey2 (yuno_release / version) the
 *  target is that exact instance, listed with gobj_list_instances; otherwise
 *  fall back to the in-memory primary node(s) with gobj_list_nodes — the
 *  historic behaviour. This lets an operator prune a single non-primary
 *  release/version durably (treedb_delete_instance tombstones its md2 rows).
 ***************************************************************************/
PRIVATE json_t *list_delete_targets(
    hgobj gobj,
    const char *topic_name,
    const char *pkey2_field,    // "yuno_release" or "version"
    json_t *kw,                 // NOT owned, used as filter
    hgobj src
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *pkey2_value = kw_get_str(gobj, kw, pkey2_field, "", 0);
    if(!empty_string(pkey2_value)) {
        return gobj_list_instances(
            priv->resource,
            topic_name,
            pkey2_field,
            json_incref(kw),  // filter
            json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
            src
        );
    }

    return gobj_list_nodes(
        priv->resource,
        topic_name,
        json_incref(kw),  // filter
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );
}

/***************************************************************************
 *  Count yunos that actually USE the config/binary instances a delete
 *  takes, robustly.
 *
 *  Each instance (version) has its OWN `yunos` list (an fkey column): a
 *  yuno is linked to the version it was created on (create-yuno
 *  role_version=/name_version=). The lists are not disjoint: a version
 *  installed later starts with a copy of the primary's list (the treedb's
 *  new instance inherits the fkeys of the primary), so it can name yunos
 *  that use another version. So a delete that takes several versions reads
 *  the list of every one of them, a yuno that two lists name counts once,
 *  and the delete of one version counts only the yunos on THAT version
 *  (target_version below). Up to 7.29.3 only the list of the node given
 *  was read: a yuno pinned to another version of a key the delete took
 *  whole was not looked at.
 *
 *  A list can carry STALE refs (a yuno whose record was deleted but whose
 *  ref lingers in memory until the next reload — the list is not always
 *  cleaned on a multi-version key). So validate every listed
 *  yuno id with gobj_get_node (a deleted yuno returns NULL → skip). When
 *  target_version is non-empty, count only yunos pinned to THAT version (a
 *  yuno uses config version = its name_version, binary version = its
 *  role_version), so an unused/superseded version can be pruned while
 *  another is in use.
 ***************************************************************************/
PRIVATE int count_yunos_using(
    hgobj gobj,
    json_t *instances,          // NOT owned, config/binary nodes with their "yunos" list
    const char *version_field,  // "name_version" (config) or "role_version" (binary)
    const char *target_version, // node's version; "" => count any version
    hgobj src
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    int use = 0;
    json_t *seen = json_object();
    int idx; json_t *instance;
    json_array_foreach(instances, idx, instance) {
        json_t *yunos = kw_get_list(gobj, instance, "yunos", 0, 0);
        int i; json_t *jn_yuno_id;
        json_array_foreach(yunos, i, jn_yuno_id) {
            const char *yuno_id = json_string_value(jn_yuno_id);
            if(empty_string(yuno_id)) {
                continue;
            }
            if(json_object_get(seen, yuno_id)) {
                continue;   // named by the list of another version too
            }
            json_object_set_new(seen, yuno_id, json_true());
            json_t *y = gobj_get_node(
                priv->resource,
                "yunos",
                json_pack("{s:s}", "id", yuno_id),
                json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
                src
            );
            if(!y) {
                continue;   // stale hook ref: the yuno is gone, not a real user
            }
            if(empty_string(target_version) ||
                    strcmp(kw_get_str(gobj, y, version_field, "", 0), target_version)==0) {
                use++;
            }
            JSON_DECREF(y);
        }
    }
    JSON_DECREF(seen)
    return use;
}

/***************************************************************************
 *  The instances a delete of `node` takes, and whether it takes the whole
 *  key. A delete of the PRIMARY takes every version of the id: c_node's
 *  delete of the primary's own version reaches treedb_delete_node(), which
 *  deletes the whole key. So it is the whole key with no pkey2 given, and
 *  with the pkey2 of the primary too. Otherwise only `node`. Return YOURS.
 ***************************************************************************/
PRIVATE json_t *instances_taken_by_delete(
    hgobj gobj,
    const char *topic_name,
    const char *pkey2_field,    // "version"
    json_t *node,               // NOT owned, a node of list_delete_targets()
    BOOL by_instance,           // a pkey2 was given
    BOOL *whole_key,            // out
    hgobj src
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *id = kw_get_str(gobj, node, "id", "", KW_REQUIRED);
    const char *pkey2 = kw_get_str(gobj, node, pkey2_field, "", KW_REQUIRED);

    *whole_key = !by_instance;
    if(by_instance) {
        json_t *primary = gobj_get_node(
            priv->resource,
            topic_name,
            json_pack("{s:s}", "id", id),
            json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
            src
        );
        if(primary && strcmp(kw_get_str(gobj, primary, pkey2_field, "", 0), pkey2)==0) {
            *whole_key = TRUE;
        }
        JSON_DECREF(primary)
    }

    if(*whole_key) {
        json_t *instances = gobj_list_instances(
            priv->resource,
            topic_name,
            pkey2_field,
            json_pack("{s:s}", "id", id),
            json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
            src
        );
        if(!instances) {
            instances = json_array();   // Error already logged
        }
        /*
         *  A record with an empty pkey2 (installed by 7.29.3 or older) has
         *  no row in the pkey2 index, so it is not listed: when it is the
         *  node itself, it is taken all the same.
         */
        BOOL listed = FALSE;
        int idx; json_t *instance;
        json_array_foreach(instances, idx, instance) {
            if(strcmp(kw_get_str(gobj, instance, pkey2_field, "", 0), pkey2)==0) {
                listed = TRUE;
                break;
            }
        }
        if(!listed) {
            json_array_append(instances, node);
        }
        return instances;
    }
    return json_pack("[O]", node);
}

/***************************************************************************
 *  Is `snap_id` a snap that exists? The tag of a record is not: it stays on
 *  the record when its snap is removed.
 ***************************************************************************/
PRIVATE BOOL snap_exists(hgobj gobj, json_int_t snap_id, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    BOOL exists = FALSE;
    json_t *snaps = gobj_list_snaps(priv->resource, json_object(), src);
    int idx; json_t *snap;
    json_array_foreach(snaps, idx, snap) {
        if(kw_get_int(gobj, snap, "id", 0, KW_WILD_NUMBER) == snap_id) {
            exists = TRUE;
            break;
        }
    }
    JSON_DECREF(snaps)
    return exists;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_delete_binary(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    char *resource = "binaries";

    BOOL force = kw_get_bool(gobj, kw, "force", 0, KW_WILD_NUMBER);
    BOOL record_only = kw_get_bool(gobj, kw, "record_only", 0, KW_WILD_NUMBER);

    /*
     *  The id is required. Without it the filter is empty and selects
     *  every binary: up to 7.29.3 `delete-binary force=1` with no id
     *  deleted them all, those in use too. Checked here, not with
     *  SDF_REQUIRED: the parser takes a required parameter by position,
     *  and refuses the `id=X` every caller writes.
     */
    if(empty_string(kw_get_str(gobj, kw, "id", "", 0))) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: delete-binary needs an id: without one it selects every binary",
                gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  Get a iter of matched resources.
     */
    json_t *iter = list_delete_targets(gobj, resource, "version", kw, src);

    if(json_array_size(iter)==0) {
        JSON_DECREF(iter)
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: binary not found, nothing deleted",
                gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  What each delete takes: a delete of the primary (no version=, or
     *  the primary's own version) takes EVERY version of the id, so its
     *  guards, its directories and its count are those of every version.
     *  Up to 7.29.3 they were the primary's alone: the record of every
     *  version went, the directory of the primary only (the others were
     *  left in /yuneta/repos, named by no record), the answer said "1
     *  binaries deleted", and a version used by a yuno or held by a snap
     *  was not looked at when the primary's was given.
     */
    BOOL by_instance = !empty_string(kw_get_str(gobj, kw, "version", "", 0));
    json_t *jn_units = json_array();    // [{"node": what is deleted, "whole": BOOL, "taken": [instances]}]
    int idx; json_t *node;
    json_array_foreach(iter, idx, node) {
        BOOL whole = FALSE;
        json_t *taken = instances_taken_by_delete(
            gobj, resource, "version", node, by_instance, &whole, src
        );
        json_array_append_new(jn_units,
            json_pack("{s:O, s:b, s:o}", "node", node, "whole", whole, "taken", taken)
        );
    }
    JSON_DECREF(iter)

    /*
     *  Check conditions to delete, of every version taken
     */
    json_t *unit;
    json_t *jn_comment = 0;
    json_array_foreach(jn_units, idx, unit) {
        node = kw_get_dict(gobj, unit, "node", 0, KW_REQUIRED);
        BOOL whole = kw_get_bool(gobj, unit, "whole", 0, KW_REQUIRED);
        json_t *taken = kw_get_list(gobj, unit, "taken", 0, KW_REQUIRED);
        const char *role = kw_get_str(gobj, node, "id", "", KW_REQUIRED);
        const char *node_version = kw_get_str(gobj, node, "version", "", KW_REQUIRED);

        int use = count_yunos_using(gobj, taken, "role_version",
            whole? "": node_version, src);
        if(use > 0 && !force) {
            if(whole) {
                jn_comment = json_sprintf(
                    "%s: cannot delete binary '%s': the delete of its primary takes its %d versions, "
                    "and %d yunos use it (use force=1 to override)",
                    gobj_yuno_role_plus_name(),
                    role,
                    (int)json_array_size(taken),
                    use
                );
            } else {
                jn_comment = json_sprintf(
                    "%s: cannot delete binary '%s' version '%s'. Using in %d yunos "
                    "(use force=1 to override)",
                    gobj_yuno_role_plus_name(),
                    role,
                    node_version,
                    use
                );
            }
            break;
        }

        /*
         *  A snap shot while a version was the in-use one stamps its id on
         *  the record (surfaced as __md_treedb__.tag). Deleting it would
         *  break that snap's rollback ("primary binary not found" on
         *  activate-snap + run-yuno). The kernel (treedb_delete_node)
         *  already refuses a tagged node, but check here too for a clear
         *  reason and so no binary FILE is ever rmrdir'd. force=1 overrides
         *  (operator accepts breaking the snap), matching the kernel's
         *  force semantics. The tag outlives a snap that remove-snap took
         *  away, and a snap that is gone holds nothing, as for the kernel.
         */
        int i; json_t *instance;
        json_array_foreach(taken, i, instance) {
            json_int_t snap_tag = kw_get_int(gobj, instance, "__md_treedb__`tag", 0, 0);
            if(snap_tag != 0 && !force && snap_exists(gobj, snap_tag, src)) {
                jn_comment = json_sprintf(
                    "%s: cannot delete binary '%s' %s: referenced by snap %d (rollback)%s. "
                    "Use force=1 to delete anyway (breaks that snap's rollback)",
                    gobj_yuno_role_plus_name(),
                    role,
                    kw_get_str(gobj, instance, "version", "", 0),
                    (int)snap_tag,
                    whole? ", and the delete of the primary takes every version": ""
                );
                break;
            }

            /*
             *  Neither the record nor the files: an rmrdir of what a cut
             *  path (or an empty or "." version) names removes an ancestor,
             *  every version of the role. Not force=1: force passes the
             *  guards above (in use, a snap), and up to 7.29.3 cleaning
             *  such a record with it deleted it while a yuno used it.
             */
            const char *version = kw_get_str(gobj, instance, "version", "", 0);
            char destination[PATH_MAX];
            if(!record_only && !binary_version_dir(
                    gobj, destination, sizeof(destination),
                    kw_get_dict_value(gobj, instance, "tags", 0, 0), role, version)) {
                jn_comment = json_sprintf(
                    "%s: binary '%s' '%s': name refused or repos path too long, not deleted%s "
                    "(record_only=1 deletes the record only, its files stay)",
                    gobj_yuno_role_plus_name(), role, version,
                    whole? ", nor any version of it (the delete of the primary takes them all)": ""
                );
                break;
            }
        }
        if(jn_comment) {
            break;
        }
    }
    if(jn_comment) {
        JSON_DECREF(jn_units)
        return msg_iev_build_response(
            gobj,
            -1,
            jn_comment,
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  Delete. The data says each version taken: its id, its version, its
     *  files (its version's directory, or for a name refused the binary
     *  the record says it installed, "" when it names none), and whether
     *  the agent removed them.
     */
    int result = 0;
    int deleted = 0;
    int records_only = 0;
    json_t *jn_data = json_array();
    json_t *jn_kept = json_array();   // the files of the records deleted alone
    json_t *jn_left = json_array();   // the directories rmrdir() could not remove
    json_t *failed_node = 0;          // the delete that failed: the ones after it are not tried
    int not_tried = 0;
    char failed_cause[256] = "";
    json_array_foreach(jn_units, idx, unit) {
        node = kw_get_dict(gobj, unit, "node", 0, KW_REQUIRED);
        json_t *taken = kw_get_list(gobj, unit, "taken", 0, KW_REQUIRED);

        gobj_log_set_last_message("%s", "");    // the cause answered is this delete's
        if(delete_node_of_a_command(
                gobj, resource, json_incref(node), json_pack("{s:b, s:b}", "force", force, "ignore_snaps", force), src)<0) {
            snprintf(failed_cause, sizeof(failed_cause), "%s", last_failure_cause());
            failed_node = node;
            not_tried = (int)json_array_size(jn_units) - idx - 1;
            result = -1;
            break;
        }

        int i; json_t *instance;
        json_array_foreach(taken, i, instance) {
            const char *role = kw_get_str(gobj, instance, "id", "", KW_REQUIRED);
            const char *version = kw_get_str(gobj, instance, "version", "", KW_REQUIRED);
            char destination[PATH_MAX];
            BOOL with_files = binary_version_dir(
                gobj, destination, sizeof(destination),
                kw_get_dict_value(gobj, instance, "tags", 0, KW_REQUIRED), role, version
            )? TRUE: FALSE;
            deleted++;

            if(record_only || !with_files) {
                /*
                 *  Where the files of a record deleted alone are: its
                 *  version's directory, or, for a name refused (a record
                 *  installed by 7.29.3 or older can hold a ^, @, a space,
                 *  an empty version; no directory is exactly its
                 *  version's), the binary the record says it installed.
                 *  No directory is removed.
                 */
                const char *kept_files = with_files?
                    destination: kw_get_str(gobj, instance, "binary", "", 0);
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_PARAMETER,
                    "msg",          "%s", "Binary record deleted with record_only=1, its files stay",
                    "id",           "%s", role,
                    "version",      "%s", version,
                    "files",        "%s", kept_files,
                    NULL
                );
                if(!empty_string(kept_files)) {
                    json_array_append_new(jn_kept, json_string(kept_files));
                }
                json_array_append_new(jn_data, json_pack("{s:s, s:s, s:s, s:b}",
                    "id", role,
                    "version", version,
                    "files", kept_files,
                    "removed", 0
                ));
                records_only++;
                continue;
            }

            /*
             *  Remove from store in filesystem. A directory that is not
             *  there is nothing left behind: ENOENT, or ENOTDIR (a part of
             *  its path is not a directory, so no directory can be at that
             *  path). One rmrdir() could not remove (logged by it) is left,
             *  and so is one the agent cannot look at (access() fails
             *  otherwise: no permission on a parent, say): it may be there.
             *  The answer says so. Up to 7.29.3 the last was "removed".
             */
            BOOL removed = TRUE;
            if(access(destination, F_OK)==0) {
                if(rmrdir(destination)<0) {
                    removed = FALSE;    // Error already logged
                }
            } else if(errno != ENOENT && errno != ENOTDIR) {
                int err = errno;
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_SYSTEM,
                    "msg",          "%s", "Cannot tell whether the directory of a deleted binary exists: not removed",
                    "id",           "%s", role,
                    "version",      "%s", version,
                    "path",         "%s", destination,
                    "errno",        "%d", err,
                    "serrno",       "%s", strerror(err),
                    NULL
                );
                removed = FALSE;
            }
            if(!removed) {
                json_array_append_new(jn_left, json_string(destination));
            }
            json_array_append_new(jn_data, json_pack("{s:s, s:s, s:s, s:b}",
                "id", role,
                "version", version,
                "files", destination,
                "removed", removed
            ));
        }
    }

    /*
     *  What was done, said whole even when a later delete failed: the
     *  records of the units before it are gone, and so are their
     *  directories, or not (jn_left), or they stay (jn_kept). Up to 7.29.3
     *  a failure said only its own cause, and lost all of that.
     *
     *  Directories left and records deleted alone never meet in one call:
     *  record_only=1 removes no directory, and without it every version
     *  taken passed the name guard above, so each has its directory.
     */
    json_t *jn_done;
    if(json_array_size(jn_left) > 0) {
        /*
         *  The records are gone and these directories are not: named by no
         *  record, nothing removes them but a hand.
         */
        char *left = json2uglystr(jn_left);
        jn_done = json_sprintf(
            "%d binaries deleted, %d of them with files the agent could not remove "
            "(see the log): remove them by hand: %s",
            deleted, (int)json_array_size(jn_left),
            left? left: ""
        );
        GBMEM_FREE(left);
        result = -1;
    } else if(records_only > 0) {
        char *kept = json_array_size(jn_kept)? json2uglystr(jn_kept): 0;
        jn_done = json_sprintf(
            "%d binaries deleted, %d of them the record only (record_only=1): "
            "remove its files by hand%s%s",
            deleted, records_only,
            kept? ": ": " (the record names none)",
            kept? kept: ""
        );
        GBMEM_FREE(kept);
    } else {
        jn_done = json_sprintf("%d binaries deleted", deleted);
    }
    if(failed_node) {
        char after[64] = "";
        if(not_tried > 0) {
            snprintf(after, sizeof(after), "; %d not tried, after it", not_tried);
        }
        jn_comment = json_sprintf(
            "%s: binary '%s' version '%s' NOT deleted: %s; before it, %s%s",
            gobj_yuno_role_plus_name(),
            kw_get_str(gobj, failed_node, "id", "", 0),
            kw_get_str(gobj, failed_node, "version", "", 0),
            failed_cause,
            json_string_value(jn_done),
            after
        );
    } else {
        jn_comment = json_sprintf("%s: %s", gobj_yuno_role_plus_name(), json_string_value(jn_done));
    }
    JSON_DECREF(jn_done)
    JSON_DECREF(jn_units)
    JSON_DECREF(jn_kept)
    JSON_DECREF(jn_left)
    return msg_iev_build_response(
        gobj,
        result,
        jn_comment,
        0,
        jn_data,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_list_configs(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char *resource = "configurations";

    /*
     *  Get a iter of matched resources
     */
    json_t *jn_data = gobj_list_nodes(
        priv->resource,
        resource,
        json_incref(kw), // filter
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );

    /*
     *  Inform
     */
    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: %s", gobj_yuno_role_plus_name(), cmd),
        tranger2_list_topic_desc_cols(gobj_read_pointer_attr(priv->resource, "tranger"), resource),
        jn_data, // owned
        kw  // owned
    );
}

/***************************************************************************
 *  The json of a config that a PEER sent in content64 (create-config,
 *  update-config), its comments (INLINE_COMMENT) removed. An empty content
 *  or one that is not json is the peer's doing: ONE warning, no stack and
 *  NO dump of the content -- a config holds keys under names that no mask
 *  knows (a PEM under ssl_certificate_key). config_gbuffer2json() logged
 *  "len is ZERO" and "json_loads() FAILED" as ERRORs with a stack, and
 *  dumped the whole config (7.30.26). So is a json that is not the shape of
 *  a config (not an object, a __version__ or __description__ that is not a
 *  string). Its "gbuffer" keys are dropped, as for any json of a peer. gbuf
 *  is decref. Return NULL if error.
 ***************************************************************************/
PRIVATE json_t *config_from_peer(hgobj gobj, gbuffer_t *gbuf, const char *cmd, hgobj src)
{
    size_t len = gbuffer_leftbytes(gbuf);
    if(len == 0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "content64 of a config is empty, refused",
            "command",      "%s", cmd,
            NULL
        );
        GBUFFER_DECREF(gbuf)
        return NULL;
    }

    const char *p = gbuffer_cur_rd_pointer(gbuf);
    json_t *jn_config = json_config_string2json(p, FALSE);
    if(!jn_config) {
        /*
         *  Where it fails, read without the removal of the comments (which
         *  joins the lines): only the position and jansson's text without
         *  the bytes it quotes
         */
        json_error_t error;
        memset(&error, 0, sizeof(error));
        json_t *jn_raw = json_loadb(p, len, 0, &error);
        BOOL json_as_it_is = jn_raw? TRUE : FALSE;
        JSON_DECREF(jn_raw)
        if(json_as_it_is) {
            /*
             *  Json as it is, and not once its comments are cut: a comment
             *  mark inside a string cut it, and the first mark is in one (out
             *  of a string it is no json). Its position, where jansson has
             *  no error to tell (7.30.26 said "not json" with an empty error
             *  and no position).
             */
            const char *mark = memmem(p, len, INLINE_COMMENT, strlen(INLINE_COMMENT));
            int line = 1;
            int column = 1;
            for(const char *c = p; mark && c < mark; c++) {
                if(*c == '\n') {
                    line++;
                    column = 1;
                } else {
                    column++;
                }
            }
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "content64 of a config is not json once its comments are removed, refused",
                "command",      "%s", cmd,
                "comment_mark", "%s", INLINE_COMMENT,
                "line",         "%d", mark? line : -1,
                "column",       "%d", mark? column : -1,
                "len",          "%d", (int)len,
                NULL
            );
        } else {
            char error_shown[JSON_ERROR_TEXT_LENGTH];
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "content64 of a config is not json, refused",
                "command",      "%s", cmd,
                "error",        "%s", json_error_for_log(&error, error_shown, sizeof(error_shown)),
                "line",         "%d", error.line,
                "column",       "%d", error.column,
                "len",          "%d", (int)len,
                NULL
            );
        }
        GBUFFER_DECREF(gbuf)
        return NULL;
    }
    GBUFFER_DECREF(gbuf)

    /*
     *  The shape of a config: a json object whose __version__ and
     *  __description__ are strings (kw_get_str() of anything else was "path
     *  MUST BE a json str", an ERROR with a stack, 7.30.26)
     */
    if(!json_is_object(jn_config)) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "content64 of a config is not a json object, refused",
            "command",      "%s", cmd,
            NULL
        );
        JSON_DECREF(jn_config)
        return NULL;
    }
    const char *own_keys[] = {"__version__", "__description__", NULL};
    for(int i=0; own_keys[i]; i++) {
        json_t *jn_value = json_object_get(jn_config, own_keys[i]);
        if(jn_value && !json_is_string(jn_value)) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "content64 of a config with a key of its own that is not a string, refused",
                "command",      "%s", cmd,
                "key",          "%s", own_keys[i],
                NULL
            );
            JSON_DECREF(jn_config)
            return NULL;
        }
    }

    /*
     *  Its "gbuffer" keys, looked for in the json and not in the text: the
     *  comment cut joins lines, and "gbu\nffer" or "gbu#^^ x\nffer" become
     *  one (7.30.26 stored them)
     */
    drop_peer_binary_keys(gobj, jn_config, NULL, 0, src);
    return jn_config;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_create_config(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char *resource = "configurations";

    const char *id = kw_get_str(gobj, kw, "id", "", 0);
    if(empty_string(id)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Configuration Id is required", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    /*------------------------------------------------*
     *  Firstly get content in base64 and decode
     *------------------------------------------------*/
    json_t *jn_config;
    const char *content64 = kw_get_str(gobj, kw, "content64", "", 0);
    if(!empty_string(content64)) {
        gbuffer_t *gbuf_content = gbuffer_base64_to_binary_from_peer(gobj, content64, strlen(content64));
        if(!gbuf_content) {
            return msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("%s: Invalid base64 in content64", gobj_yuno_role_plus_name()),
                0,
                0,
                kw  // owned
            );
        }
        jn_config = config_from_peer(
            gobj,
            gbuf_content,  // owned
            cmd,
            src
        );
        if(!jn_config) {
            return msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("%s: Bad json in content64", gobj_yuno_role_plus_name()),
                0,
                0,
                kw  // owned
            );
        }
    } else {
        jn_config = json_object();
    }

    /*
     *  NEW: get version and description from config file
     */
    const char *version = kw_get_str(gobj, jn_config, "__version__", "", 0);
    const char *description = kw_get_str(gobj, jn_config, "__description__", "", 0);
    if(empty_string(version)) {
        JSON_DECREF(jn_config);
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf(
                "%s: Configuration __version__ is required, as a string",
                gobj_yuno_role_plus_name()
            ),
            0,
            0,
            kw  // owned
        );
    }

    /*------------------------------------------------*
     *      Check if already exists
     *------------------------------------------------*/
    json_t *kw_find = json_pack("{s:s, s:s}",
        "id", id,
        "version", version
    );
    json_t *iter = gobj_list_nodes(
        priv->resource,
        resource,
        kw_find, // filter
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );
    if(json_array_size(iter)) {
        /*
         *  1 o more records, yuno already stored and without overwrite.
         */
        JSON_DECREF(jn_config);
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Configuration already exists", gobj_yuno_role_plus_name()),
            tranger2_list_topic_desc_cols(gobj_read_pointer_attr(priv->resource, "tranger"), resource),
            iter,
            kw  // owned
        );
    }
    JSON_DECREF(iter)

    /*------------------------------------------------*
     *      Create record
     *------------------------------------------------*/
    json_t *kw_configuration = json_pack("{s:s, s:s, s:s}",
        "id", id,
        "version", version,
        "description", description
    );

    char current_date[22];
    current_timestamp(current_date, sizeof(current_date));  // "CCYY/MM/DD hh:mm:ss"
    json_object_set_new(
        kw_configuration,
        "date",
        json_string(current_date)
    );
    json_object_set_new(
        kw_configuration,
        "zcontent",
        jn_config // owned
    );
    if(id) {
        json_object_set_new(
            kw_configuration,
            "id",
            json_string(id)
        );
    }

    /*
     *  Add to database
     */
    gobj_log_set_last_message("%s", "");    // the cause answered is this create's
    json_t *node = gobj_create_node(
        priv->resource,
        resource,
        kw_configuration,
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );
    if(!node) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Cannot create config: %s",
                gobj_yuno_role_plus_name(), last_failure_cause()),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  A version lower than the highest of the id is the newest record of
     *  the id now: the highest goes on top again, for the next reload.
     */
    char highest[NAME_MAX];
    const char *node_version = kw_get_str(gobj, node, "version", "", KW_REQUIRED);
    int saved_again = save_highest_version_last(
        gobj,
        priv->resource,
        resource,
        kw_get_str(gobj, node, "id", "", KW_REQUIRED),
        node_version,
        highest,
        sizeof(highest)
    );
    json_t *comment = build_version_written_comment(node_version, saved_again, highest);

    /*
     *  Inform
     */
    json_t *jn_data = json_array();
    json_array_append_new(jn_data, node);

    return msg_iev_build_response(
        gobj,
        0,
        comment,
        tranger2_list_topic_desc_cols(gobj_read_pointer_attr(priv->resource, "tranger"), resource),
        jn_data, // owned
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_update_config(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char *resource = "configurations";

    /*
     *  Get resources to delete.
     *  Search is restricted to id only
     */
    const char *id = kw_get_str(gobj, kw, "id", 0, 0);
    if(!id) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: 'id' required", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  Get new config
     */
    const char *content64 = kw_get_str(gobj, kw, "content64", "", 0);
    json_t *jn_config = 0;
    if(!empty_string(content64)) {
        gbuffer_t *gbuf_content = gbuffer_base64_to_binary_from_peer(gobj, content64, strlen(content64));
        if(!gbuf_content) {
            return msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("%s: Invalid base64 in content64", gobj_yuno_role_plus_name()),
                0,
                0,
                kw  // owned
            );
        }
        jn_config = config_from_peer(
            gobj,
            gbuf_content,  // owned
            cmd,
            src
        );
    }
    if(!jn_config) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Bad json in content64", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  Read both before the content is handed over below: the `zcontent`
     *  assignment takes ownership of jn_config, and reading through a pointer
     *  whose ownership has moved is a trap waiting for the next edit.
     */
    const char *version = kw_get_str(gobj, jn_config, "__version__", "", 0);
    const char *description = kw_get_str(gobj, jn_config, "__description__", "", 0);

    json_t *kw_find = json_pack("{s:s, s:s}",
        "id", id,
        "version", version
    );
    json_t *iter = gobj_list_nodes(
        priv->resource,
        resource,
        kw_find, // filter
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );
    if(json_array_size(iter)!=1) {
        JSON_DECREF(jn_config);
        JSON_DECREF(iter)
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Configuration not found", gobj_yuno_role_plus_name()),
            tranger2_list_topic_desc_cols(gobj_read_pointer_attr(priv->resource, "tranger"), resource),
            iter,
            kw  // owned
        );
    }

    json_t *node = json_array_get(iter, 0);
    json_object_set_new(node, "zcontent", jn_config);

    /*
     *  The description travels with the content, so it has to be rewritten
     *  with it. Only create-config used to write this column, so a row kept
     *  the description of its FIRST version for the rest of its life while
     *  its content changed underneath -- and `list-configs` shows that column,
     *  which is where an operator reads what a config row is for. Found on
     *  a staging node, where the webstats row still announced "1: initial load" after
     *  its content had stopped reading the openresty tree.
     *
     *  Set unconditionally, exactly as create-config does: a content with no
     *  `__description__` leaves the column empty. Keeping the old text there
     *  would describe content that no longer exists, which is the defect.
     */
    json_object_set_new(node, "description", json_string(description));

    char current_date[22];
    current_timestamp(current_date, sizeof(current_date));  // "CCYY/MM/DD hh:mm:ss"
    json_object_set_new(
        node,
        "date",
        json_string(current_date)
    );

    /*
     *  Update config
     */
    gobj_log_set_last_message("%s", "");    // the cause answered is this update's
    node = gobj_update_node(
        priv->resource,
        resource,
        json_incref(node),
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );
    JSON_DECREF(iter)
    if(!node) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: configuration NOT updated: %s",
                gobj_yuno_role_plus_name(), last_failure_cause()),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  An older version than the highest of the id is the newest record of
     *  the id now: the highest goes on top again, for the next reload.
     */
    char highest[NAME_MAX];
    const char *node_version = kw_get_str(gobj, node, "version", "", KW_REQUIRED);
    int saved_again = save_highest_version_last(
        gobj,
        priv->resource,
        resource,
        kw_get_str(gobj, node, "id", "", KW_REQUIRED),
        node_version,
        highest,
        sizeof(highest)
    );
    json_t *comment = build_version_written_comment(node_version, saved_again, highest);

    /*
     *  Inform
     */
    json_t *jn_data = json_array();
    json_array_append_new(jn_data, node);

    json_t *webix = msg_iev_build_response(
        gobj,
        0,
        comment,
        tranger2_list_topic_desc_cols(gobj_read_pointer_attr(priv->resource, "tranger"), resource),
        jn_data, // owned
        kw  // owned
    );

    return webix;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_delete_config(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    char *resource = "configurations";

    BOOL force = kw_get_bool(gobj, kw, "force", 0, KW_WILD_NUMBER);

    /*
     *  The id is required. Without it the filter is empty and selects
     *  every configuration: up to 7.29.3 `delete-config force=1` with no
     *  id deleted them all, those in use too. Checked here, not with
     *  SDF_REQUIRED: the parser takes a required parameter by position,
     *  and refuses the `id=X` every caller writes.
     */
    if(empty_string(kw_get_str(gobj, kw, "id", "", 0))) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: delete-config needs an id: without one it selects every configuration",
                gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  Get a iter of matched resources.
     */
    json_t *iter = list_delete_targets(gobj, resource, "version", kw, src);

    if(json_array_size(iter)==0) {
        JSON_DECREF(iter)
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: configuration not found, nothing deleted",
                gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  Check conditions to delete.
     *  In instance mode (version given) only a yuno pinned to THAT version
     *  blocks; otherwise any using yuno does. Stale hook refs are ignored
     *  (count_yunos_using validates each via gobj_get_node). force overrides.
     */
    BOOL by_instance = !empty_string(kw_get_str(gobj, kw, "version", "", 0));
    int deleted = 0;
    json_t *jn_taken_counts = json_array();    // the versions each delete takes
    int idx; json_t *node;
    json_array_foreach(iter, idx, node) {
        const char *node_version = kw_get_str(gobj, node, "version", "", KW_REQUIRED);
        /*
         *  A delete of the primary (no version=, or its own version) takes
         *  every version of the id: any yuno that uses one blocks it, and
         *  the answer counts them all. Up to 7.29.3 the primary's version
         *  given checked only the yunos of that version.
         */
        BOOL whole = FALSE;
        json_t *taken = instances_taken_by_delete(
            gobj, resource, "version", node, by_instance, &whole, src
        );
        deleted += (int)json_array_size(taken);
        json_array_append_new(jn_taken_counts, json_integer((json_int_t)json_array_size(taken)));
        int use = count_yunos_using(gobj, taken, "name_version",
            whole? "": node_version, src);
        JSON_DECREF(taken)
        if(use > 0 && !force) {
            json_t *comment = json_sprintf(
                "%s: cannot delete configuration '%s' version '%s'%s. Using in %d yunos "
                "(use force=1 to override)",
                gobj_yuno_role_plus_name(),
                kw_get_str(gobj, node, "id", "", KW_REQUIRED),
                node_version,
                whole? " (its primary: the delete takes every version)": "",
                use
            );
            JSON_DECREF(jn_taken_counts)
            JSON_DECREF(iter)
            return msg_iev_build_response(
                gobj,
                -1,
                comment,
                0,
                0,
                kw  // owned
            );
        }
    }

    /*
     *  Delete. A failure stops there, and the answer says it with what
     *  was deleted before it, which is in `data`. Up to 7.29.3 it said
     *  only the one that failed (and its data leaked).
     */
    json_t *jn_data = json_array();
    int done = 0;
    json_array_foreach(iter, idx, node) {
        const char *id = kw_get_str(gobj, node, "id", "", KW_REQUIRED);
        const char *version = kw_get_str(gobj, node, "version", "", KW_REQUIRED);

        gobj_log_set_last_message("%s", "");    // the cause answered is this delete's
        if(delete_node_of_a_command(
                gobj, resource, json_incref(node), json_pack("{s:b, s:b}", "force", force, "ignore_snaps", force), src)<0) {
            char after[64] = "";
            int not_tried = (int)json_array_size(iter) - idx - 1;
            if(not_tried > 0) {
                snprintf(after, sizeof(after), "; %d not tried, after it", not_tried);
            }
            json_t *comment = json_sprintf(
                "%s: configuration '%s' version '%s' NOT deleted: %s; "
                "before it, %d configurations deleted%s",
                gobj_yuno_role_plus_name(), id, version, last_failure_cause(),
                done, after
            );
            JSON_DECREF(jn_taken_counts)
            JSON_DECREF(iter)
            return msg_iev_build_response(
                gobj,
                -1,
                comment,
                0,
                jn_data,
                kw  // owned
            );
        }
        done += (int)json_integer_value(json_array_get(jn_taken_counts, (size_t)idx));
        json_array_append_new(jn_data, json_string(id));
    }

    JSON_DECREF(jn_taken_counts)
    JSON_DECREF(iter)

    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: %d configurations deleted",
            gobj_yuno_role_plus_name(), deleted),
        0,
        jn_data,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_set_tag(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char *resource = "yunos";

    const char *yuno_tag = kw_get_str(gobj, kw, "tag", 0, 0);
    if(!yuno_tag) {
        return msg_iev_build_response(gobj,
            -1,
            json_sprintf("%s: What tag?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  Get a iter of matched resources.
     */
    json_t *iter = gobj_list_nodes(
        priv->resource,
        resource,
        json_incref(kw),  // filter
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );

    if(json_array_size(iter)==0) {
        JSON_DECREF(iter)
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Select some yuno please", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  Update database, with the same node modified.
     */
    json_t *jn_data = json_array();

    int idx; json_t *node;
    json_array_foreach(iter, idx, node) {
        json_object_set_new(node, "yuno_tag", json_string(yuno_tag));
        json_array_append_new(
            jn_data,
            gobj_update_node( // Node updated to collection.
                priv->resource,
                resource,
                json_incref(node),  // You cannot lose old node, belongs to iter.
                json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
                src
            )
        );
    }
    json_decref(iter);

    /*
     *  Inform
     */

    return msg_iev_build_response(
        gobj,
        0,
        0,
        tranger2_list_topic_desc_cols(gobj_read_pointer_attr(priv->resource, "tranger"), resource),
        jn_data, // owned
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_set_multiple(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char *resource = "yunos";

    if(!kw_has_key(kw, "yuno_multiple")) {
        return msg_iev_build_response(gobj,
            -210,
            json_sprintf("%s: What multiple?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    BOOL multiple = kw_get_bool(gobj, kw, "yuno_multiple", 0, 0);
    kw_delete(gobj, kw, "yuno_multiple");

    /*
     *  Get a iter of matched resources.
     */
    json_t *iter = gobj_list_nodes(
        priv->resource,
        resource,
        json_incref(kw),  // filter
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );

    if(json_array_size(iter)==0) {
        JSON_DECREF(iter)
        return msg_iev_build_response(
            gobj,
            -210,
            json_sprintf("%s: Select some yuno please", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  Update database, with the same node modified.
     */
    json_t *jn_data = json_array();

    int idx; json_t *node;
    json_array_foreach(iter, idx, node) {
        json_object_set_new(node, "yuno_multiple", json_boolean(multiple));
        json_array_append_new(
            jn_data,
            gobj_update_node( // Node updated to collection.
                priv->resource,
                resource,
                json_incref(node),  // You cannot lose old node, belongs to iter.
                json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
                src
            )
        );
    }
    json_decref(iter);

    /*
     *  Inform
     */
    return msg_iev_build_response(
        gobj,
        0,
        0,
        tranger2_list_topic_desc_cols(gobj_read_pointer_attr(priv->resource, "tranger"), resource),
        jn_data, // owned
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *yuno2multiselect(
    hgobj gobj,
    json_t *node // not owned
)
{
    json_t * multiselect_element = json_object();
    json_object_set_new(
        multiselect_element,
        "id",
        json_string(kw_get_str(gobj, node, "id", "", KW_REQUIRED))
    );
    char value[NAME_MAX];
    snprintf(value, sizeof(value), "%s^%s",
        kw_get_str(gobj, node, "yuno_role", "", KW_REQUIRED),
        kw_get_str(gobj, node, "yuno_name", "", KW_REQUIRED)
    );
    json_object_set_new(multiselect_element, "value", json_string(value));

    return multiselect_element;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_top_yunos(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    BOOL webix = kw_get_bool(gobj, kw, "webix", 0, KW_WILD_NUMBER);
    char *resource = "yunos";

    /*
     *  Get a iter of matched resources
     */
    json_t *iter = gobj_list_nodes(
        priv->resource,
        resource,
        json_incref(kw), // filter
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );

    /*
     *  Inform
     */
    json_t *jn_data = json_array();
    int idx; json_t *node;
    json_array_foreach(iter, idx, node) {
        BOOL disabled = kw_get_bool(gobj, node, "yuno_disabled", 0, KW_REQUIRED);
        const char *yuno_tag = kw_get_str(gobj, node, "yuno_tag", 0, KW_REQUIRED);
        if(!disabled || !empty_string(yuno_tag)) {
            json_array_append(jn_data, webix?yuno2multiselect(gobj, node):node);
        }
    }
    JSON_DECREF(iter)

    json_t *schema = webix?
        0:tranger2_list_topic_desc_cols(gobj_read_pointer_attr(priv->resource, "tranger"), resource)
    ;
    return msg_iev_build_response(
        gobj,
        0,
        0,
        schema,
        jn_data, // owned
        kw  // owned
    );
}

/***************************************************************************
 *  Whether a deploy went well. Per yuno that is not disabled: the expected
 *  release (of its primary row) against the release of its last open,
 *  running, playing against must_play, and the restarts by its watcher
 *  after `since` (epoch), or after its last launch when `since` is 0. A
 *  verdict per yuno and a summary. `restarting`: activate-snap or
 *  deactivate-snap goes on, some yuno that it stopped is not gone and has
 *  not been launched again. The opens are in memory (note_yuno_open):
 *  after a restart of the agent they start again.
 ***************************************************************************/
PRIVATE json_t *cmd_check_yunos(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *realm_id = kw_get_str(gobj, kw, "realm_id", "", 0);
    json_int_t since = kw_get_int(gobj, kw, "since", 0, 0);

    json_t *filter = json_pack("{s:b}", "yuno_disabled", 0);
    if(!empty_string(realm_id)) {
        json_object_set_new(filter, "realm_id", json_string(realm_id));
    }
    json_t *iter = gobj_list_nodes(
        priv->resource,
        "yunos",
        filter, // owned
        json_pack("{s:b}", "only_id", 1),
        gobj
    );

    json_t *jn_counts = json_pack("{s:i, s:i, s:i, s:i, s:i, s:i}",
        "ok", 0,
        "not running", 0,
        "wrong release", 0,
        "not playing", 0,
        "restarted", 0,
        "degraded", 0
    );
    json_t *jn_yunos = json_array();
    int idx; json_t *yuno;
    json_array_foreach(iter, idx, yuno) {
        const char *yuno_id = kw_get_str(gobj, yuno, "id", "", KW_REQUIRED);
        const char *expected_release = kw_get_str(gobj, yuno, "yuno_release", "", KW_REQUIRED);
        BOOL running = kw_get_bool(gobj, yuno, "yuno_running", 0, KW_REQUIRED);
        BOOL playing = kw_get_bool(gobj, yuno, "yuno_playing", 0, KW_REQUIRED);
        BOOL must_play = kw_get_bool(gobj, yuno, "must_play", 0, KW_REQUIRED);

        const char *running_release = "";
        const char *yuno_startdate = "";
        json_int_t opens = 0;
        json_int_t restarts = 0;
        json_t *jn_noted = json_object_get(priv->yuno_opens, yuno_id); // a key: the id is data
        if(jn_noted) {
            json_t *jn_opens = json_object_get(jn_noted, "opens");
            size_t first = 0;
            if(since <= 0) {
                size_t i; json_t *jn_open;
                json_array_foreach(jn_opens, i, jn_open) {
                    if(json_is_true(json_object_get(jn_open, "launch"))) {
                        first = i;
                    }
                }
            }
            size_t i; json_t *jn_open;
            json_array_foreach(jn_opens, i, jn_open) {
                if(i < first) {
                    continue;
                }
                if(since > 0 && json_integer_value(json_object_get(jn_open, "t")) < since) {
                    continue;
                }
                opens++;
                if(json_is_true(json_object_get(jn_open, "restart"))) {
                    restarts++;
                }
            }
            if(running) {
                running_release = json_string_value(json_object_get(jn_noted, "yuno_release"));
                yuno_startdate = json_string_value(json_object_get(jn_noted, "yuno_startdate"));
            }
        }
        timestamp_t started_at = 0;
        int offset = 0;
        if(!empty_string(yuno_startdate) &&
                parse_date_basic(yuno_startdate, &started_at, &offset) < 0) {
            started_at = 0;
        }

        json_t *jn_status = running? json_object_get(priv->yunos_status, yuno_id) : NULL;
        BOOL busy = json_is_true(json_object_get(jn_status, "busy"));
        BOOL degraded = jn_status &&
            strcmp(kw_get_str(gobj, jn_status, "health", "", 0), "degraded")==0;

        const char *verdict;
        if(!running) {
            verdict = "not running";
        } else if(strcmp(running_release?running_release:"", expected_release)!=0) {
            verdict = "wrong release";
        } else if(must_play && !playing) {
            verdict = "not playing";
        } else if(restarts > 0) {
            verdict = "restarted";
        } else if(degraded) {
            verdict = "degraded";
        } else {
            verdict = "ok";
        }
        json_object_set_new(
            jn_counts,
            verdict,
            json_integer(json_integer_value(json_object_get(jn_counts, verdict)) + 1)
        );

        json_t *jn_row = json_pack(
            "{s:s, s:s, s:s, s:s, s:s, s:s, s:b, s:b, s:b, s:b, s:I, s:s, s:I, s:I, s:I, "
            "s:b, s:s, s:s, s:I, s:s, s:s, s:s, s:I, s:s}",
            "id", yuno_id,
            "realm_id", kw_get_str(gobj, yuno, "realm_id`0", "", 0),
            "yuno_role", kw_get_str(gobj, yuno, "yuno_role", "", 0),
            "yuno_name", kw_get_str(gobj, yuno, "yuno_name", "", 0),
            "expected_release", expected_release,
            "running_release", running_release?running_release:"",
            "yuno_running", running,
            "yuno_playing", playing,
            "must_play", must_play,
            "yuno_disabled", 0,
            "pid", (json_int_t)kw_get_int(gobj, yuno, "yuno_pid", 0, 0),
            "yuno_startdate", yuno_startdate?yuno_startdate:"",
            "started_at", (json_int_t)started_at,
            "opens", opens,
            "restarts", restarts,
            "busy", busy,
            "busy_why", "",
            "busy_detail", "",
            "busy_since", (json_int_t)0,
            "health", "",       // said by nobody: a yuno older than 7.38.0, or not running
            "health_why", "",
            "health_detail", "",
            "health_since", (json_int_t)0,
            "verdict", verdict
        );
        json_object_set_new(jn_row, "alerts", json_array());
        const char *min_sdk = json_string_value(
            json_object_get(gobj_read_json_attr(gobj, "yunos_min_sdk"), yuno_id));
        json_object_set_new(jn_row, "min_sdk_version", json_string(min_sdk? min_sdk : ""));
        if(jn_status) {
            json_object_update(jn_row, jn_status);
        }
        json_array_append_new(jn_yunos, jn_row);
    }
    JSON_DECREF(iter)

    size_t checked = json_array_size(jn_yunos);
    json_int_t n_ok = json_integer_value(json_object_get(jn_counts, "ok"));
    BOOL all_ok = (size_t)n_ok == checked;
    BOOL restarting = json_object_size(priv->restart_wait) > 0;
    json_t *jn_data = json_pack("{s:b, s:b, s:I, s:o, s:o}",
        "all_ok", all_ok,
        "restarting", restarting,
        "checked", (json_int_t)checked,
        "counts", jn_counts,
        "yunos", jn_yunos
    );

    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: %d yunos checked, %s%s",
            gobj_yuno_role_plus_name(), (int)checked, all_ok? "all ok" : "NOT all ok",
            restarting? ", a restart of the node goes on" : ""
        ),
        0,
        jn_data, // owned
        kw  // owned
    );
}

/***************************************************************************
 *  What somebody has to look at in the node (node_alerts.h), the first that
 *  started first
 ***************************************************************************/
PRIVATE json_t *cmd_list_alerts(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    end_alerts_of_gone_yunos(gobj);

    json_t *jn_data = json_array();
    const char *key; json_t *row;
    json_object_foreach(priv->node_alerts, key, row) {
        if(json_integer_value(json_object_get(row, "until")) > 0) {
            continue;   // over: it is here for its email
        }
        json_t *jn_row = json_deep_copy(row);
        json_object_del(jn_row, "until");
        json_object_del(jn_row, "times");
        json_array_append_new(jn_data, jn_row);
    }

    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: %d alerts", gobj_yuno_role_plus_name(), (int)json_array_size(jn_data)),
        0,
        jn_data, // owned
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *yunos2multilselect(
    hgobj gobj,
    json_t *iter  // owned
)
{
    json_t *jn_data = json_array();
    int idx; json_t *node;
    json_array_foreach(iter, idx, node) {
        json_array_append(jn_data, yuno2multiselect(gobj, node));
    }
    JSON_DECREF(iter)

    return jn_data;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_list_yunos(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    BOOL webix = kw_get_bool(gobj, kw, "webix", 0, KW_WILD_NUMBER);
    char *resource = "yunos";

    /*
     *  Get a iter of matched resources.
     */
    json_t *iter = gobj_list_nodes(
        priv->resource,
        resource,
        json_incref(kw), // filter
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );

    /*
     *  Inform
     */
    json_t *jn_data = webix?yunos2multilselect(gobj, iter):iter;

    json_t *schema = webix?
        0:tranger2_list_topic_desc_cols(gobj_read_pointer_attr(priv->resource, "tranger"), resource)
    ;
    return msg_iev_build_response(
        gobj,
        0,
        0,
        schema,
        jn_data, // owned
        kw  // owned
    );
}

/***************************************************************************
 *  The create-yuno rows of the yunos with a newer binary or configuration
 *  (find_new_yunos.c). A row whose instance at the new release already
 *  exists -- a create=1 of an upgrade that was never promoted -- is not a
 *  row to create: create-yuno would answer "Yuno already exists". The
 *  preview still lists it, marked, because there IS something left to do
 *  (deactivate-snap promotes it), and `yunetas upgrade-yunos` stops at an
 *  empty preview; create=1 skips it.
 ***************************************************************************/
PRIVATE json_t *cmd_find_new_yunos(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    BOOL create = kw_get_bool(gobj, kw, "create", 0, KW_WILD_NUMBER);
    BOOL force = kw_get_bool(gobj, kw, "force", 0, KW_WILD_NUMBER);

    json_t *jn_rows = find_new_yunos(
        gobj,
        priv->resource,
        json_incref(kw),  // filter
        force,
        src
    );

    json_t *jn_commands = json_array(); // what create=1 runs
    int registered = 0;
    json_t *jn_data = find_new_yunos_preview( // the preview
        gobj,
        jn_rows,
        jn_commands,
        &registered
    );
    json_decref(jn_rows);

    json_t *jn_comment = 0;
    if(registered > 0) {
        jn_comment = json_sprintf(
            "%s: %d yuno(s) already registered at the new release, pending promotion: run deactivate-snap",
            gobj_yuno_role_plus_name(),
            registered
        );
    }

    int ret = 0;
    json_t *schema = 0;
    if(create) {
        json_t *new_jn_data = json_array();
        int idx; json_t *jn_row;
        json_array_foreach(jn_commands, idx, jn_row) {
            const char *command = json_string_value(jn_row);
            json_t *webix = gobj_command(
                gobj,
                command,
                0,
                gobj
            );
            if(kw_get_int(gobj, webix, "result", 0, KW_REQUIRED)<0) {
                json_t *c = kw_get_dict_value(gobj, webix, "comment", 0, KW_REQUIRED);
                json_array_append(new_jn_data, c);
                ret += -1;
            } else {
                json_t *d = kw_get_dict_value(gobj, webix, "data", 0, KW_REQUIRED);
                json_array_extend(new_jn_data, d);
            }
            json_decref(webix);
        }
        json_decref(jn_data);
        jn_data = new_jn_data;
        if(ret == 0 && json_array_size(jn_commands)) {
            schema = tranger2_list_topic_desc_cols(
                gobj_read_pointer_attr(priv->resource, "tranger"),
                "yunos"
            );
        }
    }
    json_decref(jn_commands);

    /*
     *  Inform
     */
    return msg_iev_build_response(
        gobj,
        ret,
        jn_comment,
        schema,
        jn_data, // owned
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_create_yuno(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char *resource = "yunos";

    /*-----------------------------*
     *      Parameter's filter
     *-----------------------------*/
    const char *realm_id = kw_get_str(gobj, kw, "realm_id", "", 0);
    const char *yuno_role = kw_get_str(gobj, kw, "yuno_role", "", 0);
    const char *yuno_name = kw_get_str(gobj, kw, "yuno_name", "", 0);
    const char *role_version = kw_get_str(gobj, kw, "role_version", "", 0);
    const char *name_version = kw_get_str(gobj, kw, "name_version", "", 0);

    /*---------------------------------------------*
     *      Check Realm
     *---------------------------------------------*/
    json_t *hs_realm = gobj_get_node(
        priv->resource,
        "realms",
        json_pack("{s:s}", "id", realm_id),
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        gobj
    );
    if(!hs_realm) {
        return msg_iev_build_response(gobj,
            -1,
            json_sprintf("%s: Realm not found: '%s' ", gobj_yuno_role_plus_name(), realm_id),
            0,
            0,
            kw  // owned
        );
    }

    /*---------------------------------------------*
     *      Role
     *---------------------------------------------*/
    json_t *hs_binary = find_binary_version(gobj, priv->resource, yuno_role, role_version);
    if(!hs_binary) {
        json_t *comment = json_sprintf(
            "%s: Binary '%s%s%s' not found",
            gobj_yuno_role_plus_name(),
            yuno_role,
            empty_string(role_version)?"":"-",
            empty_string(role_version)?"":role_version
        );
        json_decref(hs_realm);
        return msg_iev_build_response(gobj,
            -1,
            comment,
            0,
            0,
            kw  // owned
        );
    }

    /*---------------------------------------------*
     *      Name
     *---------------------------------------------*/
    json_t *hs_configuration = find_configuration_version(
        gobj,
        priv->resource,
        SDATA_GET_STR(hs_binary, "id"),
        yuno_name,
        name_version
    );
    if(!hs_configuration) {
        json_t *comment = json_sprintf(
            "%s: Yuno '%s.%s': configuration not found '%s.%s%s%s.json' ",
            gobj_yuno_role_plus_name(),
            yuno_role, yuno_name,
            yuno_role, yuno_name,
            empty_string(name_version)?"":"-",
            empty_string(name_version)?"":name_version
        );
        json_decref(hs_realm);
        json_decref(hs_binary);
        return msg_iev_build_response(gobj,
            -1,
            comment,
            0,
            0,
            kw  // owned
        );
    }

    /*---------------------------------------------*
     *      Release
     *---------------------------------------------*/
    char yuno_release[NAME_MAX];
    if(build_release_name(gobj, yuno_release, sizeof(yuno_release), hs_binary, hs_configuration)<0) {
        /*
         *  Error already logged. A release cut short was stored before: a
         *  pkey2 that find-new-yunos never finds, so it offered the yuno
         *  again at every call, and create=1 failed on it for ever.
         */
        json_t *comment = json_sprintf(
            "%s: Yuno '%s.%s': release name too long ('%s' + '%s')",
            gobj_yuno_role_plus_name(),
            yuno_role, yuno_name,
            SDATA_GET_STR(hs_binary, "version"),
            SDATA_GET_STR(hs_configuration, "version")
        );
        json_decref(hs_realm);
        json_decref(hs_binary);
        json_decref(hs_configuration);
        return msg_iev_build_response(gobj,
            -1,
            comment,
            0,
            0,
            kw  // owned
        );
    }
    json_object_set_new(kw, "yuno_release", json_string(yuno_release));

    if(empty_string(role_version)) {
        json_object_set_new(
            kw,
            "role_version",
            json_string(SDATA_GET_STR(hs_binary, "version"))
        );
    }
    if(empty_string(name_version)) {
        json_object_set_new(
            kw,
            "name_version",
            json_string(SDATA_GET_STR(hs_configuration, "version"))
        );
    }

    /*---------------------------------------------*
     *      The id is a key of the whole node
     *---------------------------------------------*/
    /*
     *  The key of the yunos topic holds no realm (REALMS.md 7.6). Up to
     *  7.34.38 an id of a yuno of another realm, role or name was taken
     *  when the release was another one: a release of THAT id, which a
     *  deactivate-snap promoted over it. A new release of the same yuno
     *  (find-new-yunos create=1) passes.
     */
    const char *yuno_id = kw_get_str(gobj, kw, "id", "", 0);
    if(!empty_string(yuno_id)) {
        json_t *iter_id = gobj_list_nodes(
            priv->resource,
            resource,
            json_pack("{s:s}", "id", yuno_id), // filter
            json_pack("{s:b, s:b}", "include-instances", 1, "only_id", 1),
            gobj
        );
        json_t *comment = NULL;
        int idx; json_t *row;
        json_array_foreach(iter_id, idx, row) {
            const char *row_realm_id = kw_get_str(gobj, row, "realm_id`0", "", 0);
            const char *row_role = kw_get_str(gobj, row, "yuno_role", "", 0);
            const char *row_name = kw_get_str(gobj, row, "yuno_name", "", 0);
            if(strcmp(row_realm_id, realm_id)!=0 ||
                    strcmp(row_role, yuno_role)!=0 ||
                    strcmp(row_name, yuno_name)!=0) {
                comment = json_sprintf(
                    "%s: Yuno id '%s' is of another yuno, of realm '%s', role '%s' and name '%s': "
                    "an id is unique on the node",
                    gobj_yuno_role_plus_name(),
                    yuno_id, row_realm_id, row_role, row_name
                );
                break;
            }
        }
        JSON_DECREF(iter_id)
        if(comment) {
            json_decref(hs_realm);
            json_decref(hs_binary);
            json_decref(hs_configuration);
            return msg_iev_build_response(gobj,
                -1,
                comment,
                0,
                0,
                kw  // owned
            );
        }
    }

    /*---------------------------------------------*
     *      Check multiple yuno
     *---------------------------------------------*/
    BOOL multiple = kw_get_bool(gobj, kw, "yuno_multiple", 0, 0);
    if(!multiple) {
        /*
         *  Check if already exists
         */
        json_t *kw_find = json_pack("{s:s, s:s, s:s, s:s}",
            "realm_id", realm_id,
            "yuno_role", yuno_role,
            "yuno_name", yuno_name,
            "yuno_release", yuno_release
        );
        json_t *iter_find = gobj_list_nodes(
            priv->resource,
            resource,
            kw_find, // filter
            json_pack("{s:b, s:b}", "include-instances", 1, "only_id", 1),
            src
        );
        if(json_array_size(iter_find)) {
            /*
             *  1 o more records, yuno already stored and without overwrite.
             */
            json_t *jn_data = iter_find;
            json_t *webix = msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("%s: Yuno already exists", gobj_yuno_role_plus_name()),
                tranger2_list_topic_desc_cols(gobj_read_pointer_attr(priv->resource, "tranger"), resource),
                jn_data,
                kw  // owned
            );
            json_decref(hs_realm);
            json_decref(hs_binary);
            json_decref(hs_configuration);
            return webix;
        }
        JSON_DECREF(iter_find);
    }

    /*---------------------------------------------*
     *      Create the yuno
     *---------------------------------------------*/
    char current_date[22];
    current_timestamp(current_date, sizeof(current_date));  // "CCYY/MM/DD hh:mm:ss"
    json_object_set_new(
        kw,
        "date",
        json_string(current_date)
    );

    /*
     *  Seed the launch tier for framework utilities: a 'util'-tagged yuno
     *  (the same set run_util_yunos starts first) is born at start_priority 1
     *  unless the caller passed one. App tiers are assigned per node with
     *  `yunetas set-start-priorities`; no app role names belong here.
     */
    if(!kw_has_key(kw, "start_priority")) {
        const char *yuno_tag = kw_get_str(gobj, kw, "yuno_tag", "", 0);
        if(!empty_string(yuno_tag) && strstr(yuno_tag, "util")) {
            json_object_set_new(kw, "start_priority", json_integer(1));
        }
    }

    gobj_log_set_last_message("%s", "");    // the cause answered is of this create and its links
    json_t *yuno = gobj_create_node(
        priv->resource,
        resource,
        kw_incref(kw),
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );
    if(!yuno) {
        json_decref(hs_realm);
        json_decref(hs_binary);
        json_decref(hs_configuration);
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Cannot create yuno: %s",
                gobj_yuno_role_plus_name(), last_failure_cause()),
            0,
            0,
            kw  // owned
        );
    }

    /*-----------------------------*
     *  Link
     *-----------------------------*/
    int result = 0;
    result += gobj_link_nodes(
        priv->resource, "yunos",
        "realms",
        json_incref(hs_realm),
        "yunos",
        json_incref(yuno),
        src
    );
    result += gobj_link_nodes(
        priv->resource, "binary",
        "yunos",
        json_incref(yuno),
        "binaries",
        json_incref(hs_binary),
        src
    );
    result += gobj_link_nodes(
        priv->resource,
        "configurations",
        "yunos",
        json_incref(yuno),
        "configurations",
        json_incref(hs_configuration),
        src
    );
    json_t *iter = gobj_list_instances(
        priv->resource,
        resource,
        "",
        yuno,
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );

    yuno = json_array_get(iter, 0);
    json_incref(yuno);
    json_decref(iter);

    /*-----------------------------*
     *  Register public services
     *  A known limit: a release that is not promoted yet (find-new-yunos
     *  create=1, before deactivate-snap) already writes ITS binary's
     *  description, schema and connector into the public services of the
     *  yuno id, while the old release still serves them (the port is kept)
     *-----------------------------*/
    result += register_public_services(gobj, yuno, hs_binary, hs_realm);

    /*
     *  Inform
     */
    json_t *jn_data = json_array();
    json_array_append_new(jn_data, yuno);

    json_decref(hs_realm);
    json_decref(hs_binary);
    json_decref(hs_configuration);

    json_t *webix = msg_iev_build_response(gobj,
        result,
        result<0?
            json_sprintf("%s: %s", gobj_yuno_role_plus_name(), last_failure_cause()):
            json_sprintf("%s: Created", gobj_yuno_role_plus_name()),
        tranger2_list_topic_desc_cols(gobj_read_pointer_attr(priv->resource, "tranger"), resource),
        jn_data, // owned
        kw  // owned
    );

    return webix;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_delete_yuno(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char *resource = "yunos";

    BOOL force = kw_get_bool(gobj, kw, "force", 0, KW_WILD_NUMBER);

    /*
     *  The id is required. Without it the filter is empty and selects
     *  every yuno: up to 7.29.3 `delete-yuno whole=1` with no id deleted
     *  every yuno that was not running, and `yuno_release=` alone that
     *  release of every yuno (a release is two versions, shared). Checked
     *  here, not with SDF_REQUIRED: the parser takes a required parameter
     *  by position, and refuses the `id=X` every caller writes.
     */
    if(empty_string(kw_get_str(gobj, kw, "id", "", 0))) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: delete-yuno needs an id: without one it selects every yuno",
                gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  A yuno_release (the pkey2) targets that exact instance; otherwise the
     *  in-memory primary. See list_delete_targets().
     */
    BOOL by_instance = !empty_string(kw_get_str(gobj, kw, "yuno_release", "", 0));

    /*
     *  Deleting the WHOLE yuno must be asked for, never inherited from an
     *  omission.  Without `yuno_release` the target is the in-memory primary,
     *  i.e. the yuno itself and every release behind it -- the destructive
     *  reading was the one you got by typing LESS, and it has already cost a
     *  realm its auth_bff.  `force` does not stand in for this: it deletes a
     *  release a snap froze, a different question.
     */
    BOOL whole = kw_get_bool(gobj, kw, "whole", 0, KW_WILD_NUMBER);

    /*
     *  One or the other: a release and the whole yuno are two deletes, and
     *  the command does not guess which was meant. Up to 7.29.3 whole=1
     *  with a release other than the primary's deleted that release only,
     *  and with the primary's release every release.
     */
    if(by_instance && whole) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf(
                "%s: delete-yuno takes yuno_release=<release> (one release) "
                "or whole=1 (the yuno and all of its releases), not both",
                gobj_yuno_role_plus_name()
            ),
            0,
            0,
            kw  // owned
        );
    }

    if(!by_instance && !whole) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf(
                "%s: refusing to delete the WHOLE yuno by omission. "
                "Add yuno_release=<release> to delete one release, "
                "or whole=1 to delete the yuno and all of its releases.",
                gobj_yuno_role_plus_name()
            ),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  Get a iter of matched resources.
     */
    json_t *iter = list_delete_targets(gobj, resource, "yuno_release", kw, src);

    if(json_array_size(iter)==0) {
        JSON_DECREF(iter)
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Select some yuno please", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  Check conditions to delete
     */
    int idx; json_t *node;
    json_array_foreach(iter, idx, node) {
        /*
         *  The release of the PRIMARY is not one release: c_node's delete
         *  of the primary's own pkey2 reaches treedb_delete_node(), which
         *  takes every release of the yuno. So, with other releases behind
         *  it, it is the whole yuno, and that is asked with whole=1. Up to
         *  7.29.3 it passed as one release and deleted them all.
         */
        if(by_instance) {
            BOOL whole_key = FALSE;
            json_t *taken = instances_taken_by_delete(
                gobj, resource, "yuno_release", node, by_instance, &whole_key, src
            );
            int releases = (int)json_array_size(taken);
            JSON_DECREF(taken)
            if(whole_key && releases > 1) {
                json_t *comment = json_sprintf(
                    "%s: cannot delete release '%s' of yuno '%s' alone: it is the primary, "
                    "and its delete takes every release of the yuno (%d). "
                    "Use whole=1 without yuno_release to delete the yuno and all of its releases.",
                    gobj_yuno_role_plus_name(),
                    SDATA_GET_STR(node, "yuno_release"),
                    SDATA_GET_ID(node),
                    releases
                );
                JSON_DECREF(iter)
                return msg_iev_build_response(
                    gobj,
                    -1,
                    comment,
                    0,
                    0,
                    kw  // owned
                );
            }
        }

        /*
         *  Instance records carry a stale yuno_running (the live runtime flag
         *  lives on the in-memory primary, not on the per-release record). When
         *  targeting an instance, a release is "running" only if it IS the
         *  primary's current running release, so consult the primary.
         */
        BOOL yuno_running;
        if(by_instance) {
            json_t *primary = gobj_get_node(
                priv->resource,
                resource,
                json_pack("{s:s}", "id", SDATA_GET_ID(node)),
                json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
                src
            );
            yuno_running = kw_get_bool(gobj, primary, "yuno_running", 0, 0) &&
                strcmp(
                    kw_get_str(gobj, primary, "yuno_release", "", 0),
                    SDATA_GET_STR(node, "yuno_release")
                )==0;
            JSON_DECREF(primary);
        } else {
            yuno_running = kw_get_bool(gobj, node, "yuno_running", 0, KW_REQUIRED);
        }
        if(yuno_running > 0) {
            json_t *comment = json_sprintf(
                "%s: Cannot delete yuno '%s', it's running",
                gobj_yuno_role_plus_name(),
                kw_get_str(gobj, node, "id", "", KW_REQUIRED)
            );
            JSON_DECREF(iter)
            return msg_iev_build_response(
                gobj,
                -1,
                comment,
                0,
                0,
                kw  // owned
            );
        }
    }

    /*
     *  Delete. The links go with the yuno (`force`, always); a release a
     *  snap froze goes only when asked (`ignore_snaps` = this command's
     *  `force`). The snapshot guard is the treedb's, and it reads the
     *  RECORDS of the key: the tag in memory it used to read here is 0 for
     *  anything saved after the shot, and the `force = 1` that followed
     *  switched the treedb's own guard off too (up to 7.24.1), so a frozen
     *  release was deleted without force.
     */
    int result = 0;
    int deleted = 0;
    gobj_log_set_last_message("%s", "");    // the cause answered is of these deletes
    json_array_foreach(iter, idx, node) {
        /*
         *  In instance mode pass the pkey2 (yuno_release) too, so mt_delete_node
         *  routes to the durable per-instance delete instead of the whole-key path.
         */
        json_t *kw_delete = json_pack("{s:s}", "id", SDATA_GET_ID(node));
        if(by_instance) {
            json_object_set_new(kw_delete, "yuno_release",
                json_string(SDATA_GET_STR(node, "yuno_release")));
        }
        if(delete_node_of_a_command(
            gobj,
            resource,
            kw_delete,
            json_pack("{s:b, s:b}", "force", 1, "ignore_snaps", force),
            src
        )<0) {
            result += -1;
        } else {
            deleted++;
            /*
             *  The yuno is gone, not only by whole=1: the delete of its
             *  only release takes it too.
             */
            json_t *left = by_instance? gobj_get_node(
                priv->resource,
                resource,
                json_pack("{s:s}", "id", SDATA_GET_ID(node)),
                json_pack("{s:b}", "only_id", 1),
                src
            ) : 0;
            if(!left) {
                remove_saved_attrs_of_yuno(gobj, node);  // a failure is logged, the yuno is deleted
            }
            JSON_DECREF(left)
        }
    }
    JSON_DECREF(iter)

    /*
     *  Inform
     */
    json_t *jn_data = gobj_list_nodes(
        priv->resource,
        resource,
        json_incref(kw),  // filter
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );

    return msg_iev_build_response(
        gobj,
        result,
        result<0?
            json_sprintf("%s: %s", gobj_yuno_role_plus_name(), last_failure_cause()):
            json_sprintf("%s: %d yunos deleted", gobj_yuno_role_plus_name(), deleted),
        tranger2_list_topic_desc_cols(gobj_read_pointer_attr(priv->resource, "tranger"), resource),
        jn_data,
        kw  // owned
    );

}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_run_yuno(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char *resource = "yunos";

    /*
     *  HACK play=1 (default): auto-play on connect (ac_on_open reconciles must_play).
     *  play=0: only launch the process(es); the caller must issue play-yuno later.
     *  Splitting run (launch) from play lets scripts get exactly ONE response per
     *  command: run-yuno aggregates the launch ACKs into a single counter, and the
     *  later play-yuno aggregates over already-running yunos.
     */
    BOOL do_play = kw_get_bool(gobj, kw, "play", 1, KW_WILD_NUMBER);

    /*
     *  Get a iter of matched resources.
     */
    json_object_set_new(kw, "yuno_disabled", json_false());
    json_object_set_new(kw, "yuno_running", json_false());

    json_t *iter = gobj_list_nodes(
        priv->resource,
        resource,
        json_incref(kw), // filter
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );
    if(json_array_size(iter)==0) {
        gobj_log_error(gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_OPERATIONAL,
            "msg",              "%s", "Yuno not found or already running",
            "kw",               "%j", kw,
            NULL
        );
        JSON_DECREF(iter)
        return msg_iev_build_response(gobj,
            -1,
            json_sprintf(
                "%s: Yuno not found or already running",
                gobj_yuno_role_plus_name()
            ),
            0,
            0,
            kw  // owned
        );
    }

    /*---------------------------------------*
     *      Get the requester
     *---------------------------------------*/
    // Who asked: ac_final_count() answers it, all ACKs in or the counter timed out
    const char *requester = kw_get_str(
        gobj, kw, "__md_iev__`ievent_gate_stack`0`input_channel", 0, KW_REQUIRED
    );

    /*
     *  Launch in ascending start_priority order (utilities before gates/dba).
     */
    sort_yunos_by_start_priority(gobj, iter, TRUE);

    /*------------------------------------------------*
     *  Walk over yunos iter:
     *      run
     *      add filter for future counter.
     *------------------------------------------------*/
    json_t *filterlist = json_array();
    int total_run = 0;
    int total_living = 0;

    /*
     *  Update database, with the same node modified.
     */
    int idx; json_t *yuno;
    json_array_foreach(iter, idx, yuno) {
        /*
         *  Run the yuno
         */
        BOOL disabled = kw_get_bool(gobj, yuno, "yuno_disabled", 0, KW_REQUIRED);
        BOOL yuno_running = kw_get_bool(gobj, yuno, "yuno_running", 0, KW_REQUIRED);
        const char *id = SDATA_GET_ID(yuno);
        /*
         *  Skip a yuno already launched and not open yet, like the boot sweeps
         *  do: yuno_running only turns TRUE in ac_on_open(), so a run-yuno
         *  landing in that window would launch a second instance.
         */
        if(!disabled && !yuno_running && !is_launching(gobj, id)) {
            if(yuno_lives_unregistered(gobj, yuno)) {
                total_living++;
                continue;   // Warning already logged
            }
            int r = run_yuno(gobj, yuno, src);
            if(r==0) {
                json_t *jn_EvChkItem = json_pack("{s:s, s:{s:s, s:s, s:I}}",
                    "event", EV_ON_OPEN,
                    "filters",
                        "identity_card`realm_id", kw_get_str(gobj, yuno, "realm_id`0", "", KW_REQUIRED),
                        "identity_card`yuno_id", id,
                        "identity_card`launch_id", kw_get_int(gobj, yuno, "launch_id", 0, KW_REQUIRED)
                );
                json_array_append_new(filterlist, jn_EvChkItem);

                if(do_play) {
                    /*
                     *  Route the implicit play answer back to this requester:
                     *  ac_on_open's must_play reconcile will call play-yuno,
                     *  and gives the ACK to the `_requester` kept here -- at
                     *  the first open of this launch only, and only to this
                     *  session (take_run_requester()).
                     */
                    json_object_set_new(yuno, "_requester", json_string(requester));
                    json_t *md_requester = json_deep_copy(
                        kw_get_dict(gobj, kw, "__md_iev__", 0, KW_REQUIRED)
                    );
                    if(!md_requester) {
                        md_requester = json_object();   // Error already logged
                    }
                    // Whose and which launch: take_run_requester()
                    hgobj requester_channel = gobj_child_by_name(priv->gobj_input_side, requester);
                    json_object_set_new(md_requester, "agent_run", json_pack("{s:I, s:I}",
                        "session", requester_channel?
                            json_integer_value(gobj_read_user_data(requester_channel, "__session__")) : 0,
                        "launch_id", kw_get_int(gobj, yuno, "launch_id", 0, KW_REQUIRED)
                    ));
                    json_object_set_new(yuno, "_requester_md_iev", md_requester);
                } else {
                    /*
                     *  Launch-only: remember this launch_id so ac_on_open skips its
                     *  must_play auto-play once. Kept in-memory (transient), consumed
                     *  on the first connect. The watcher reuses the same launch_id on
                     *  a crash relaunch, but by then the marker is gone, so autonomous
                     *  must_play recovery is intact.
                     */
                    json_object_set_new(yuno, "_requester", json_string(""));
                    char s_launch_id[32];
                    snprintf(s_launch_id, sizeof(s_launch_id), "%lld",
                        (long long)kw_get_int(gobj, yuno, "launch_id", 0, KW_REQUIRED)
                    );
                    json_object_set_new(priv->no_play_launches, s_launch_id, json_true());
                }

                // volatil: memory only -- saved, a lifecycle write would put this release over a newer one
                json_decref(
                    gobj_update_node(
                        priv->resource,
                        resource,
                        json_incref(yuno),
                        json_pack("{s:b}", "volatil", 1),
                        src
                    )
                );
                total_run++;

            } else {
                gobj_log_error(gobj, 0,
                    "function",         "%s", __FUNCTION__,
                    "msgset",           "%s", MSGSET_INTERNAL,
                    "msg",              "%s", "run_yuno() FAILED",
                    "ret",              "%d", r,
                    NULL
                );
            }
        }
    }

    if(!total_run) {
        JSON_DECREF(iter)
        JSON_DECREF(filterlist)
        if(total_living) {
            return msg_iev_build_response(gobj,
                -1,
                json_sprintf(
                    "%s: %d yuno(s) alive but not connected to the agent: not launched again",
                    gobj_yuno_role_plus_name(), total_living
                ),
                0,
                0,
                kw  // owned
            );
        }
        return msg_iev_build_response(gobj,
            -1,
            json_sprintf("%s: Yuno not found to run", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    /*--------------------------------------*
     *  Crea con counter un futuro
     *  que nos indique cuando han arrancado
     *  all yunos arrancados.
     *  HACK one counter for the whole set (like kill/pause/play): a single
     *  command answer when all launched yunos have connected back.
     *--------------------------------------*/
    json_t *kw_answer = kw_incref(kw);

    char info[80];
    snprintf(info, sizeof(info), "%d yunos found to run", total_run);
    json_t *kw_counter = json_pack("{s:s, s:i, s:I, s:o, s:{s:o, s:o}}",
        "info", info,
        "max_count", total_run,
        "expiration_timeout", priv->timeout_expiration,
        "input_schema", filterlist, // owned
        "__user_data__",
            "iter", iter,          // HACK free en diferido, en ac_final_count()
            "kw_answer", kw_answer // HACK free en diferido, en ac_final_count()
    );

    hgobj gobj_counter = gobj_create_volatil( // run-yuno
        sequence_name(gobj),
        C_COUNTER,
        kw_counter,
        gobj
    );

    /*
     *  Subscribe al objeto counter a los eventos del router
     */
    json_t *kw_sub = json_pack("{s:{s:s}}",
        "__config__", "__rename_event_name__", EV_COUNT
    );
    gobj_subscribe_event(
        priv->gobj_input_side,
        EV_ON_OPEN,
        kw_sub,
        gobj_counter
    );

    /*
     *  Subscribe me to the counter's final event, with the requester:
     *  ac_final_count() answers it
     */
    json_t *kw_final_count = json_object();
    json_t *global = json_object();
    json_object_set_new(kw_final_count, "__global__", global);
    json_object_set_new(global, "requester", json_string(requester));

    gobj_subscribe_event(gobj_counter, EV_FINAL_COUNT, kw_final_count, gobj);

    gobj_start(gobj_counter);

    KW_DECREF(kw);
    return 0;   // Asynchronous response
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_kill_yuno(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char *resource = "yunos";

    BOOL app = kw_get_bool(gobj, kw, "app", 0, 0);
    BOOL force = kw_get_bool(gobj, kw, "force", 0, KW_WILD_NUMBER);
    BOOL ignore_busy = kw_get_bool(gobj, kw, "ignore_busy", 0, 0);
    json_object_del(kw, "ignore_busy");     // kw is the filter of the yunos

    /*------------------------------------------------*
     *      Get the yunos
     *------------------------------------------------*/
    /*
     *  Get a iter of matched resources.
     */
    json_t *kw_unconnected = json_deep_copy(kw);
    json_object_set_new(kw, "yuno_running", json_true());

    json_t *iter = gobj_list_nodes(
        priv->resource,
        resource,
        json_incref(kw), // filter
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );

    /*
     *  One busy, and none is killed: refused at once, nothing touched
     */
    if(!ignore_busy) {
        json_t *jn_busy = busy_yunos_of(gobj, iter, app);
        if(jn_busy) {
            JSON_DECREF(iter)
            JSON_DECREF(kw_unconnected)
            return busy_yunos_response(gobj, cmd, jn_busy, kw);
        }
    }

    /*
     *  And the ones alive that the agent does not know running (they lost
     *  their channel, or outlived a restart of the agent): nothing will say
     *  they closed, so they are signalled and said now, not counted. Up to
     *  7.25.21 kill-yuno could not reach them.
     */
    int signal_unconnected = (int)gobj_read_integer_attr(gobj, "signal2kill");
    if(force) {
        signal_unconnected = SIGKILL;
    } else if(!signal_unconnected) {
        signal_unconnected = SIGQUIT;
    }
    json_object_set_new(kw_unconnected, "yuno_running", json_false());
    int not_signalled = 0;
    json_t *jn_unconnected = signal_unconnected_yunos(
        gobj, kw_unconnected, app, signal_unconnected, &not_signalled, src
    );
    char not_signalled_note[128] = "";
    if(not_signalled > 0) {
        snprintf(not_signalled_note, sizeof(not_signalled_note),
            "; %d process(es) alive but not connected could not be signalled (see the log)",
            not_signalled
        );
    }

    if(json_array_size(iter)==0) {
        JSON_DECREF(iter)
        if(json_array_size(jn_unconnected) > 0) {
            return msg_iev_build_response(gobj,
                0,
                json_sprintf("%s: %d yuno(s) alive but not connected to the agent: signalled (%d), "
                    "not waited for: a run-yuno before they are gone does not launch them again%s",
                    gobj_yuno_role_plus_name(), (int)json_array_size(jn_unconnected), signal_unconnected,
                    not_signalled_note
                ),
                0,
                jn_unconnected, // owned
                kw  // owned
            );
        }
        JSON_DECREF(jn_unconnected)
        if(not_signalled > 0) {
            return msg_iev_build_response(gobj,
                -1,
                json_sprintf("%s: %d process(es) of yunos alive but not connected to the agent "
                    "could not be signalled (see the log)",
                    gobj_yuno_role_plus_name(), not_signalled
                ),
                0,
                0,
                kw  // owned
            );
        }
        return msg_iev_build_response(gobj,
            -1,
            json_sprintf(
                "%s: Yuno not found or already not running",
                gobj_yuno_role_plus_name()
            ),
            0,
            0,
            kw  // owned
        );
    }

    int prev_signal2kill = 0;
    if(force) {
        prev_signal2kill = (int)gobj_read_integer_attr(gobj, "signal2kill");
        gobj_write_integer_attr(gobj, "signal2kill", SIGKILL);
    }

    /*---------------------------------------*
     *      Get the requester
     *---------------------------------------*/
    // Who asked: ac_final_count() answers it, all ACKs in or the counter timed out
    const char *requester = kw_get_str(
        gobj, kw, "__md_iev__`ievent_gate_stack`0`input_channel", 0, KW_REQUIRED
    );

    /*
     *  Kill in descending start_priority order so utilities die last
     *  (logcenter stays up to capture everyone's shutdown).
     */
    sort_yunos_by_start_priority(gobj, iter, FALSE);

    /*------------------------------------------------*
     *  Walk over yunos iter:
     *      kill
     *      add filter for future counter.
     *  A yuno that cannot be killed does not stop the walk: the ones
     *  before it are waited for, the ones after it are killed, and the
     *  answer names the ones that failed, with their cause.
     *------------------------------------------------*/
    json_t *filterlist = json_array();
    gbuffer_t *gbuf_failed = gbuffer_create(256, 64*1024);
    int total_failed = 0;
    int total_killed = 0;
    int idx; json_t *yuno;
    json_array_foreach(iter, idx, yuno) {
        /*
         *  Kill the yuno
         */
        BOOL yuno_running = kw_get_bool(gobj, yuno, "yuno_running", 0, KW_REQUIRED);
        const char *id = SDATA_GET_ID(yuno);
        if(app && atoi(id) < 1000) {
            continue;
        }
        hold_restarted_yuno(gobj, id, FALSE, "kill");   // stopped by the operator: not for the restart to launch
        if(yuno_running) {
            if(kill_yuno(gobj, yuno)==0) {
                json_int_t channel_gobj = (json_int_t)(uintptr_t)kw_get_int(gobj, yuno, "_channel_gobj", 0, KW_REQUIRED);
                json_t *jn_EvChkItem = json_pack("{s:s, s:{s:I}}",
                    "event", EV_ON_CLOSE,
                    "filters",
                        "__temp__`channel_gobj", channel_gobj
                );
                json_array_append_new(filterlist, jn_EvChkItem);
                total_killed++;
            } else {
                add_failed_yuno_to_list(gbuf_failed, total_failed, id, last_failure_cause());
                total_failed++;
            }
        }
    }

    if(force) {
        gobj_write_integer_attr(gobj, "signal2kill", prev_signal2kill);
    }

    close_failed_yunos_list(gbuf_failed, total_failed);
    const char *failed_list = gbuffer_cur_rd_pointer(gbuf_failed);

    if(!total_killed && total_failed > 0) {
        JSON_DECREF(iter)
        JSON_DECREF(filterlist);
        json_t *jn_comment = json_sprintf(
            "%s: Can't kill %d yuno(s): %s%s%s",
            gobj_yuno_role_plus_name(), total_failed, failed_list,
            json_array_size(jn_unconnected) > 0?
                "; alive but not connected to the agent: signalled, not waited for" : "",
            not_signalled_note
        );
        GBUFFER_DECREF(gbuf_failed)
        return msg_iev_build_response(gobj,
            -1,
            jn_comment,
            0,
            jn_unconnected, // owned
            kw  // owned
        );
    }

    if(!total_killed) {
        GBUFFER_DECREF(gbuf_failed)
        JSON_DECREF(iter)
        JSON_DECREF(filterlist);
        if(json_array_size(jn_unconnected) > 0) {
            return msg_iev_build_response(gobj,
                0,
                json_sprintf("%s: %d yuno(s) alive but not connected to the agent: signalled (%d), "
                    "not waited for: a run-yuno before they are gone does not launch them again%s",
                    gobj_yuno_role_plus_name(), (int)json_array_size(jn_unconnected), signal_unconnected,
                    not_signalled_note
                ),
                0,
                jn_unconnected, // owned
                kw  // owned
            );
        }
        JSON_DECREF(jn_unconnected)
        if(not_signalled > 0) {
            return msg_iev_build_response(gobj,
                -1,
                json_sprintf("%s: %d process(es) of yunos alive but not connected to the agent "
                    "could not be signalled (see the log)",
                    gobj_yuno_role_plus_name(), not_signalled
                ),
                0,
                0,
                kw  // owned
            );
        }
        return msg_iev_build_response(gobj,
            -1,
            json_sprintf("%s: Yuno not found to kill", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    /*--------------------------------------*
     *  Crea con counter un futuro
     *  que nos indique cuando han arrancado
     *  all yunos arrancados.
     *--------------------------------------*/
    json_t *kw_answer = kw_incref(kw);

    gbuffer_t *gbuf_info = gbuffer_create(256, 64*1024);
    gbuffer_printf(gbuf_info, "%d yunos found to kill", total_killed);
    if(json_array_size(jn_unconnected) > 0) {
        gbuffer_printf(gbuf_info, ", %d alive but not connected signalled (not waited for)",
            (int)json_array_size(jn_unconnected)
        );
    }
    if(total_failed > 0) {
        gbuffer_printf(gbuf_info, "; %d could not be killed: %s", total_failed, failed_list);
    }
    if(not_signalled > 0) {
        gbuffer_printf(gbuf_info, "%s", not_signalled_note);
    }
    gbuffer_append_char(gbuf_info, 0);
    GBUFFER_DECREF(gbuf_failed)
    JSON_DECREF(jn_unconnected)
    json_t *kw_counter = json_pack("{s:s, s:i, s:I, s:o, s:{s:o, s:o, s:b}}",
        "info", gbuffer_cur_rd_pointer(gbuf_info),
        "max_count", total_killed,
        "expiration_timeout", priv->timeout_expiration,
        "input_schema", filterlist, // owned
        "__user_data__",
            "iter", iter,                   // HACK free en diferido, en ac_final_count()
            "kw_answer", kw_answer,         // HACK free en diferido, en ac_final_count()
            "some_failed", total_failed > 0     // the answer is -1 even when every kill is reached
    );
    GBUFFER_DECREF(gbuf_info)

    hgobj gobj_counter = gobj_create_volatil( // kill-yuno
        sequence_name(gobj),
        C_COUNTER,
        kw_counter,
        gobj
    );

    json_t *kw_sub = json_pack("{s:{s:s}}",
        "__config__", "__rename_event_name__", EV_COUNT
    );

    /*
     *  Subscribe al objeto counter a los eventos del router
     */
    gobj_subscribe_event(
        priv->gobj_input_side,
        EV_ON_CLOSE,
        kw_sub,
        gobj_counter
    );

    /*
     *  Subscribe me to the counter's final event, with the requester:
     *  ac_final_count() answers it
     */
    json_t *kw_final_count = json_object();
    json_t *global = json_object();
    json_object_set_new(kw_final_count, "__global__", global);
    json_object_set_new(global, "requester", json_string(requester));

    gobj_subscribe_event(gobj_counter, EV_FINAL_COUNT, kw_final_count, gobj);

    gobj_start(gobj_counter);

    KW_DECREF(kw);
    return 0;   // Asynchronous response
}

/***************************************************************************
 *  HACK this command could come from internal auto-play
 ***************************************************************************/
PRIVATE json_t *cmd_play_yuno(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char *resource = "yunos";

    /*------------------------------------------------*
     *      Get the yunos
     *------------------------------------------------*/
    json_object_set_new(kw, "yuno_disabled", json_false());
    json_object_set_new(kw, "yuno_playing", json_false());

    json_t *iter = gobj_list_nodes(
        priv->resource,
        resource,
        json_incref(kw), // filter
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );
    if(json_array_size(iter)==0) {
        JSON_DECREF(iter)
        return msg_iev_build_response(gobj,
            -1,
            json_sprintf(
                "%s: Yuno not found or already playing",
                gobj_yuno_role_plus_name()
            ),
            0,
            0,
            kw  // owned
        );
    }

    /*-----------------------------------------------*
     *      Get the requester
     *  HACK it can come from internal auto-play
     *-----------------------------------------------*/
    // Who asked: ac_final_count() answers it, all ACKs in or the counter timed out (empty: an auto-play of ac_on_open())
    const char *requester = kw_get_str(
        gobj, kw, "__md_iev__`ievent_gate_stack`0`input_channel", "", 0
    );

    /*------------------------------------------------*
     *  Walk over yunos iter:
     *      play
     *      add filter for future counter.
     *------------------------------------------------*/
    json_t *filterlist = json_array();
    // int total_already_playing = 0;
    int total_to_played = 0;
    int total_to_preplayed = 0;

    /*
     *  Update database, with the same node modified.
     */
    int idx; json_t *yuno;
    json_array_foreach(iter, idx, yuno) {
        /*
         *  Play the yuno
         */
        if(!kw_get_bool(gobj, yuno, "must_play", 0, KW_REQUIRED)) {
            json_object_set_new(yuno, "must_play", json_true());
            json_decref(gobj_update_node(priv->resource, resource, json_incref(yuno), 0, src));
            total_to_preplayed++;
        }

        BOOL yuno_running = kw_get_bool(gobj, yuno, "yuno_running", 0, KW_REQUIRED);
        if(!yuno_running) {
            continue;
        }
        BOOL yuno_playing = kw_get_bool(gobj, yuno, "yuno_playing", 0, KW_REQUIRED);
        if(!yuno_playing) {
            /*
             *  HACK le meto un id al mensaje de petición PLAY_YUNO
             *  que lo devolverá en el mensaje respuesta PLAY_YUNO_ACK.
             */
            json_int_t filter_ref = (json_int_t)long_reference();
            json_t *jn_msg = json_object();
            kw_set_subdict_value(gobj, jn_msg, "__md_iev__", "__id__", json_integer(filter_ref));
            if(play_yuno(gobj, yuno, jn_msg, src)==0) {
                /*
                 *  HACK Guarda el filtro para el counter.
                 *  Realmente solo se necesita para informar al cliente
                 *  solo después de que se hayan ejecutado sus ordenes.
                 */
                json_t *jn_EvChkItem = json_pack("{s:s, s:{s:I}}",
                    "event", EV_PLAY_YUNO_ACK,
                    "filters",
                        "__md_iev__`__id__", (json_int_t)filter_ref
                );
                json_array_append_new(filterlist, jn_EvChkItem);
                total_to_played++;
            }
        } else {
            // total_already_playing++;
        }
    }

    if(!total_to_played && !total_to_preplayed) {
        JSON_DECREF(iter)
        JSON_DECREF(filterlist);
        return msg_iev_build_response(gobj,
            0,
            json_sprintf("%s: Yuno not found to play", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    if(!total_to_played) {
        JSON_DECREF(iter)
        JSON_DECREF(filterlist);
        return msg_iev_build_response(gobj,
            0,
            json_sprintf(
                "%s: %d yunos found to preplay",
                gobj_yuno_role_plus_name(),
                total_to_preplayed
            ),
            0,
            0,
            kw  // owned
        );
    }

    /*--------------------------------------*
     *  Crea con counter un futuro
     *  que nos indique cuando han arrancado
     *  all yunos arrancados.
     *--------------------------------------*/
    json_t *kw_answer = kw_incref(kw);

    char info[80];
    snprintf(info, sizeof(info), "%d to preplay, %d to play",
        total_to_preplayed,
        total_to_played
    );

    json_t *kw_counter = json_pack("{s:s, s:i, s:I, s:o, s:{s:o, s:o}}",
        "info", info,
        "max_count", total_to_played,
        "expiration_timeout", priv->timeout_expiration * 6,
        "input_schema", filterlist, // owned
        "__user_data__",
            "iter", iter,                   // HACK free en diferido, en ac_final_count()
            "kw_answer", kw_answer          // HACK free en diferido, en ac_final_count()
    );

    hgobj gobj_counter = gobj_create_volatil( // play-yuno
        sequence_name(gobj),
        C_COUNTER,
        kw_counter,
        gobj
    );

    json_t *kw_sub = json_pack("{s:{s:s}}",
        "__config__", "__rename_event_name__", EV_COUNT
    );

    /*
     *  Subscribe al objeto counter a los eventos del router
     */
    gobj_subscribe_event(
        gobj,
        EV_PLAY_YUNO_ACK,
        kw_sub,
        gobj_counter
    );

    /*
     *  Subscribe me to the counter's final event, with the requester:
     *  ac_final_count() answers it
     */
    json_t *kw_final_count = json_object();
    json_t *global = json_object();
    json_object_set_new(kw_final_count, "__global__", global);
    json_object_set_new(global, "requester", json_string(requester));

    gobj_subscribe_event(gobj_counter, EV_FINAL_COUNT, kw_final_count, gobj);

    gobj_start(gobj_counter);

    KW_DECREF(kw);
    return 0;   // Asynchronous response
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_pause_yuno(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char *resource = "yunos";

    /*------------------------------------------------*
     *      Get the yunos
     *------------------------------------------------*/
    json_object_set_new(kw, "yuno_disabled", json_false());

    json_t *iter = gobj_list_nodes(
        priv->resource,
        resource,
        json_incref(kw), // filter
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );
    if(json_array_size(iter)==0) {
        JSON_DECREF(iter)
        return msg_iev_build_response(gobj,
            -1,
            json_sprintf(
                "%s: Yuno not found or already in pause",
                gobj_yuno_role_plus_name()
            ),
            0,
            0,
            kw  // owned
        );
    }

    /*---------------------------------------*
     *      Get the requester
     *---------------------------------------*/
    // Who asked: ac_final_count() answers it, all ACKs in or the counter timed out
    const char *requester = kw_get_str(
        gobj, kw, "__md_iev__`ievent_gate_stack`0`input_channel", 0, KW_REQUIRED
    );

    /*
     *  Pause in descending start_priority order (mirror of kill).
     */
    sort_yunos_by_start_priority(gobj, iter, FALSE);

    /*------------------------------------------------*
     *  Walk over yunos iter:
     *      pause
     *      add filter for future counter.
     *------------------------------------------------*/
    json_t *filterlist = json_array();
    // int total_already_pausing = 0;
    int total_to_paused = 0;
    int total_to_prepaused = 0;

    /*
     *  Update database, with the same node modified.
     */
    int idx; json_t *yuno;
    json_array_foreach(iter, idx, yuno) {
        /*
         *  Pause the yuno
         */
        if(kw_get_bool(gobj, yuno, "must_play", 0, KW_REQUIRED)) {
            json_object_set_new(yuno, "must_play", json_false());
            json_decref(gobj_update_node(priv->resource, resource, json_incref(yuno), 0, src));
            total_to_prepaused++;
        }
        BOOL yuno_playing = kw_get_bool(gobj, yuno, "yuno_playing", 0, KW_REQUIRED);
        if(yuno_playing) {
            json_int_t filter_ref = (json_int_t)long_reference();
            json_t *jn_msg = json_object();
            kw_set_dict_value(gobj, jn_msg, "__md_iev__`__id__", json_integer(filter_ref));
            if(pause_yuno(gobj, yuno, jn_msg, src)==0) {
                json_t *jn_EvChkItem = json_pack("{s:s, s:{s:I}}",
                    "event", EV_PAUSE_YUNO_ACK,
                    "filters",
                        "__md_iev__`__id__", (json_int_t)filter_ref
                );
                json_array_append_new(filterlist, jn_EvChkItem);
                total_to_paused++;
            }
        } else {
            // total_already_pausing++;
        }
    }

    if(!total_to_paused && !total_to_prepaused) {
        JSON_DECREF(filterlist);
        JSON_DECREF(iter)
        return msg_iev_build_response(gobj,
            0,
            json_sprintf("%s: Yuno not found to pause", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    if(!total_to_paused) {
        JSON_DECREF(iter)
        JSON_DECREF(filterlist);
        return msg_iev_build_response(gobj,
            0,
            json_sprintf(
                "%s: %d yunos found to prepause",
                gobj_yuno_role_plus_name(),
                total_to_prepaused
            ),
            0,
            0,
            kw  // owned
        );
    }

    /*--------------------------------------*
     *  Crea con counter un futuro
     *  que nos indique cuando han arrancado
     *  all yunos arrancados.
     *--------------------------------------*/
    json_t *kw_answer = kw_incref(kw);

    char info[80];
    snprintf(info, sizeof(info), "%d to prepause, %d to pause",
        total_to_prepaused,
        total_to_paused
    );
    json_t *kw_counter = json_pack("{s:s, s:i, s:I, s:o, s:{s:o, s:o}}",
        "info", info,
        "max_count", total_to_paused,
        "expiration_timeout", priv->timeout_expiration,
        "input_schema", filterlist, // owned
        "__user_data__",
            "iter", iter,                   // HACK free en diferido, en ac_final_count()
            "kw_answer", kw_answer          // HACK free en diferido, en ac_final_count()
    );

    hgobj gobj_counter = gobj_create_volatil( // pause-yuno
        sequence_name(gobj),
        C_COUNTER,
        kw_counter,
        gobj
    );
    json_t *kw_sub = json_pack("{s:{s:s}}",
        "__config__", "__rename_event_name__", EV_COUNT
    );

    /*
     *  Subscribe al objeto counter a los eventos del router
     */
    gobj_subscribe_event(
        gobj,
        EV_PAUSE_YUNO_ACK,
        kw_sub,
        gobj_counter
    );

    /*
     *  Subscribe me to the counter's final event, with the requester:
     *  ac_final_count() answers it
     */
    json_t *kw_final_count = json_object();
    json_t *global = json_object();
    json_object_set_new(kw_final_count, "__global__", global);
    json_object_set_new(global, "requester", json_string(requester));

    gobj_subscribe_event(gobj_counter, EV_FINAL_COUNT, kw_final_count, gobj);

    gobj_start(gobj_counter);

    KW_DECREF(kw);
    return 0;   // Asynchronous response
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t* cmd_enable_yuno(hgobj gobj, const char* cmd, json_t* kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char *resource = "yunos";

    /*------------------------------------------------*
     *      Get the yunos
     *------------------------------------------------*/
    json_object_set_new(kw, "yuno_disabled", json_true());

    json_t *iter = gobj_list_nodes(
        priv->resource,
        resource,
        json_incref(kw), // filter
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );
    if(json_array_size(iter)==0) {
        JSON_DECREF(iter)
        return msg_iev_build_response(gobj,
            -1,
            json_sprintf(
                "%s: Yuno not found or already enabled",
                gobj_yuno_role_plus_name()
            ),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  Update database, with the same node modified.
     */
    json_t *jn_data = json_array();

    int idx; json_t *node;
    json_array_foreach(iter, idx, node) {
        /*
         *  Enable yuno
         */
        json_object_set_new(node, "yuno_disabled", json_false());
        unhold_restarted_yuno(gobj, SDATA_GET_ID(node), "disable");

        json_array_append_new(
            jn_data,
            gobj_update_node( // Node updated to collection.
                priv->resource,
                resource,
                json_incref(node),  // You cannot lose old node, belongs to iter.
                json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
                src
            )
        );
    }
    json_decref(iter);

    /*
     *  Inform
     */
    return msg_iev_build_response(
        gobj,
        0,
        0,
        tranger2_list_topic_desc_cols(gobj_read_pointer_attr(priv->resource, "tranger"), resource),
        jn_data, // owned
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t* cmd_disable_yuno(hgobj gobj, const char* cmd, json_t* kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char *resource = "yunos";

    /*------------------------------------------------*
     *      Get the yunos
     *------------------------------------------------*/
    BOOL ignore_busy = kw_get_bool(gobj, kw, "ignore_busy", 0, 0);
    json_object_del(kw, "ignore_busy");     // kw is the filter of the yunos
    json_object_set_new(kw, "yuno_disabled", json_false());

    json_t *iter = gobj_list_nodes(
        priv->resource,
        resource,
        json_incref(kw), // filter
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );
    if(json_array_size(iter)==0) {
        JSON_DECREF(iter)
        return msg_iev_build_response(gobj,
            -1,
            json_sprintf(
                "%s: Yuno not found or already disabled",
                gobj_yuno_role_plus_name()
            ),
            0,
            0,
            kw  // owned
        );
    }

    json_t *jn_busy = ignore_busy? NULL : busy_yunos_of(gobj, iter, FALSE);
    if(jn_busy) {
        JSON_DECREF(iter)
        return busy_yunos_response(gobj, cmd, jn_busy, kw);
    }

    // Force kill, or an orderly stop with a deadline
    int prev_signal2kill = gobj_read_integer_attr(gobj, "signal2kill");
    gobj_write_integer_attr(gobj, "signal2kill", orderly_stop_timeout(gobj) > 0? SIGQUIT : SIGKILL);

    /*
     *  Update database, with the same node modified.
     */
    json_t *jn_data = json_array();

    int idx; json_t *node;
    json_array_foreach(iter, idx, node) {
        /*
         *  Disable node
         */
        BOOL disabled = kw_get_bool(gobj, node, "yuno_disabled", 0, KW_REQUIRED);
        hold_restarted_yuno(gobj, SDATA_GET_ID(node), FALSE, "disable");
        if(!disabled) {
            BOOL playing = kw_get_bool(gobj, node, "yuno_playing", 0, KW_REQUIRED);
            if(playing) {
                pause_yuno(gobj, node, 0, src);
            }
            BOOL running = kw_get_bool(gobj, node, "yuno_running", 0, KW_REQUIRED);
            if(running) {
                kill_yuno(gobj, node);
            }

            json_object_set_new(node, "yuno_disabled", json_true());

            json_array_append_new(
                jn_data,
                gobj_update_node( // Node updated to collection.
                    priv->resource,
                    resource,
                    json_incref(node),  // You cannot lose old node, belongs to iter.
                    json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
                    src
                )
            );
        }
    }
    json_decref(iter);

    // Restore kill
    gobj_write_integer_attr(gobj, "signal2kill", prev_signal2kill);

    /*
     *  Inform
     */
    return msg_iev_build_response(
        gobj,
        0,
        0,
        tranger2_list_topic_desc_cols(gobj_read_pointer_attr(priv->resource, "tranger"), resource),
        jn_data, // owned
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_trace_on_yuno(hgobj gobj, const char* cmd, json_t* kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char *resource = "yunos";

    /*
     *  `level` is not a column of the yuno: out of the filter
     */
    json_t *jn_level = kw_get_dict_value(gobj, kw, "level", 0, KW_EXTRACT);
    json_t *jn_levels = global_trace_levels_asked(json_string_value(jn_level));
    if(!jn_levels) {
        json_t *jn_comment = json_sprintf(
            "%s: what global trace level? '%s' (one or more, comma separated)",
            gobj_yuno_role_plus_name(),
            json_string_value(jn_level)? json_string_value(jn_level) : ""
        );
        JSON_DECREF(jn_level)
        return msg_iev_build_response(gobj,
            -1,
            jn_comment,
            0,
            gobj_repr_global_trace_levels(),
            kw  // owned
        );
    }
    JSON_DECREF(jn_level)

    /*------------------------------------------------*
     *      Get the yunos
     *------------------------------------------------*/
    json_t *iter = gobj_list_nodes(
        priv->resource,
        resource,
        json_incref(kw), // filter
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );
    if(json_array_size(iter)==0) {
        JSON_DECREF(iter)
        JSON_DECREF(jn_levels)
        return msg_iev_build_response(gobj,
            -1,
            json_sprintf(
                "%s: Yuno not found",
                gobj_yuno_role_plus_name()
            ),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  Update database, with the same node modified.
     */
    json_t *jn_data = json_array();

    int sent = 0;
    json_t *jn_unreached = json_array();
    int idx; json_t *yuno;
    json_array_foreach(iter, idx, yuno) {
        /*
         *  Trace on yuno. Not connected: nothing reaches it, `traced` is
         *  left as it is.
         */
        json_t *kw_clone = kw_duplicate(gobj, kw);  // a kw copy: its gbuffer goes with a reference
        (void)msg_iev_clean_metadata(kw_clone);
        if(trace_on_yuno(gobj, yuno, kw_clone, jn_levels, src) < 0) {
            json_array_append_new(jn_unreached, json_string(SDATA_GET_ID(yuno)));
            continue;
        }
        sent++;
        json_object_set_new(yuno, "traced", json_true());

        json_array_append_new(
            jn_data,
            gobj_update_node( // Node updated to collection.
                priv->resource,
                resource,
                json_incref(yuno),  // You cannot lose old node, belongs to iter.
                json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
                src
            )
        );
    }
    JSON_DECREF(iter)
    JSON_DECREF(jn_levels)

    /*
     *  Inform
     */
    return trace_yunos_response(gobj, cmd, jn_unreached, sent, jn_data, kw);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t* cmd_trace_off_yuno(hgobj gobj, const char* cmd, json_t* kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char *resource = "yunos";

    /*------------------------------------------------*
     *      Get the yunos
     *------------------------------------------------*/
    json_t *iter = gobj_list_nodes(
        priv->resource,
        resource,
        json_incref(kw), // filter
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );
    if(json_array_size(iter)==0) {
        JSON_DECREF(iter)
        return msg_iev_build_response(gobj,
            -1,
            json_sprintf(
                "%s: Yuno not found",
                gobj_yuno_role_plus_name()
            ),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  Update database, with the same node modified.
     */
    json_t *jn_data = json_array();

    int sent = 0;
    json_t *jn_unreached = json_array();
    int idx; json_t *yuno;
    json_array_foreach(iter, idx, yuno) {
        /*
         *  Trace off yuno. Not connected: nothing reaches it, and it keeps
         *  its saved trace for its next start, so `traced` is left as it is.
         *  Up to 7.30.22 it was set false.
         */
        json_t *kw_clone = kw_duplicate(gobj, kw);  // a kw copy: its gbuffer goes with a reference
        (void)msg_iev_clean_metadata(kw_clone);
        if(trace_off_yuno(gobj, yuno, kw_clone, src) < 0) {
            json_array_append_new(jn_unreached, json_string(SDATA_GET_ID(yuno)));
            continue;
        }
        sent++;
        json_object_set_new(yuno, "traced", json_false());

        json_array_append_new(
            jn_data,
            gobj_update_node( // Node updated to collection.
                priv->resource,
                resource,
                json_incref(yuno),  // You cannot lose old node, belongs to iter.
                json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
                src
            )
        );
    }
    JSON_DECREF(iter)

    /*
     *  Inform
     */
    return trace_yunos_response(gobj, cmd, jn_unreached, sent, jn_data, kw);
}

/***************************************************************************
 *  The service of a command-yuno, by the one name that the scope of a role
 *  compares. The yuno takes several names for one service
 *  (gobj_find_service()): any case of it, `__root__` for `__yuno__`, and its
 *  own yuno name (service_is_the_yuno()). Up to 7.34.57 the scope was
 *  compared with the name as it was written, so a deny of `authz` did not
 *  see `service=AUTHZ`.
 *  Return NULL for the default service of the yuno (no service, or
 *  `__default_service__`): the agent does not know its name.
 ***************************************************************************/
PRIVATE const char *scope_name_of_service(char *bf, size_t bfsize, const char *service)
{
    if(empty_string(service) || strcasecmp(service, "__default_service__")==0) {
        return NULL;
    }
    if(strcasecmp(service, "__root__")==0) {
        service = "__yuno__";
    }
    snprintf(bf, bfsize, "%s", service);    // cut as gobj_find_service() cuts it
    strntolower(bf, bfsize);
    return bf;
}

/***************************************************************************
 *  Can the user send `inner_command` to `service` (NULL: not known, the
 *  scopes by service fail closed: a deny applies, a grant does not)?
 ***************************************************************************/
PRIVATE BOOL user_can_command_yuno(
    hgobj gobj,
    const char *username,
    const char *service,
    const char *inner_command,
    hgobj src
)
{
    json_t *kw_authz = json_pack("{s:s, s:s}",
        "__username__", username,
        "command", inner_command
    );
    if(service) {
        json_object_set_new(kw_authz, "service", json_string(service));
    }
    return gobj_user_has_authz(gobj, "command-yuno", kw_authz, src);
}

/***************************************************************************
 *  Is `service` the yuno name of one of these yunos? A yuno is also a
 *  service of its own by its name.
 ***************************************************************************/
PRIVATE BOOL service_is_the_yuno(hgobj gobj, json_t *iter, const char *service)
{
    int idx; json_t *yuno;
    json_array_foreach(iter, idx, yuno) {
        if(strcasecmp(kw_get_str(gobj, yuno, "yuno_name", "", 0), service)==0) {
            return TRUE;
        }
    }
    return FALSE;
}

/***************************************************************************
 *  The user cannot send that command to that service (logged)
 ***************************************************************************/
PRIVATE json_t *no_permission_to_command_yuno(
    hgobj gobj,
    const char *username,
    const char *service,
    const char *inner_command,
    json_t *kw  // owned
)
{
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_AUTH,
        "msg",          "%s", "No permission to command-yuno of the command",
        "command",      "%s", inner_command,
        "service",      "%s", service,
        "username",     "%s", username,
        NULL
    );
    return msg_iev_build_response(gobj,
        -403,
        json_sprintf("%s: No permission to 'command-yuno' of the command '%s'%s",
            gobj_yuno_role_plus_name(),
            inner_command,
            (empty_string(service) || strcasecmp(service, "__default_service__")==0)?
                " (no service given: a role can grant or deny by service, name it with service=)" : ""
        ),
        0,
        0,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_command_yuno(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char *resource = "yunos";

    json_t *jn_command = kw_get_dict_value(gobj, kw, "command", 0, KW_EXTRACT);
    if(empty_string(json_string_value(jn_command))) {
        JSON_DECREF(jn_command);
        return msg_iev_build_response(gobj,
            -1,
            json_sprintf("%s: What command?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    /*------------------------------------------------*
     *      Check AUTHZS, while the gate is on
     *------------------------------------------------*/
    /*
     *  The gate lets command-yuno through (__execute_command__), and most
     *  yunos have no C_AUTHZ to refuse what it forwards: on a leaf the agent
     *  decides, by the service and the NAME of the inner command. Asked only
     *  while the gate is on, so a node with the gate off is as before.
     */
    const char *username = kw_get_str(gobj, kw, "__username__", "", 0);
    char inner_command[NAME_MAX] = "";
    BOOL gate = gobj_read_bool_attr(gobj_yuno(), "enable_command_authz") && !empty_string(username);
    if(gate) {
        /*
         *  The name the role lists must be the name the yuno's parser runs:
         *  only a plain name is taken (a quote, a capital or a blank before
         *  it would be read otherwise by the parser), the rest is refused
         */
        const char *line = json_string_value(jn_command);
        size_t len = strspn(line, "abcdefghijklmnopqrstuvwxyz0123456789-");
        if(len == 0 || len >= sizeof(inner_command) || (line[len] != 0 && line[len] != ' ')) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_AUTH,
                "msg",          "%s", "No permission to command-yuno of a command that is not a plain name",
                "username",     "%s", username,
                NULL
            );
            JSON_DECREF(jn_command);
            return msg_iev_build_response(gobj,
                -403,
                json_sprintf("%s: with the gate on, command-yuno takes a command that starts with a plain name ([a-z0-9-], then a blank)",
                    gobj_yuno_role_plus_name()
                ),
                0,
                0,
                kw  // owned
            );
        }
        snprintf(inner_command, sizeof(inner_command), "%.*s", (int)len, line);
        const char *service = kw_get_str(gobj, kw, "service", "", 0);
        char scope_name[NAME_MAX+1];
        const char *scope = scope_name_of_service(scope_name, sizeof(scope_name), service);
        BOOL allowed = user_can_command_yuno(gobj, username, scope, inner_command, src);
        if(allowed && scope && strcmp(scope, service)!=0) {
            // a role can have the name as it was written: its deny counts too
            allowed = user_can_command_yuno(gobj, username, service, inner_command, src);
        }
        if(!allowed) {
            JSON_DECREF(jn_command);
            return no_permission_to_command_yuno(gobj, username, service, inner_command, kw);
        }
    }

    /*------------------------------------------------*
     *      Get the yunos
     *------------------------------------------------*/
    json_object_set_new(kw, "yuno_disabled", json_false());
    json_object_set_new(kw, "yuno_running", json_true());

    json_t *iter = gobj_list_nodes(
        priv->resource,
        resource,
        json_incref(kw), // filter
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );
    if(json_array_size(iter)==0) {
        JSON_DECREF(iter)
        JSON_DECREF(jn_command);
        return msg_iev_build_response(gobj,
            -1,
            json_sprintf("%s: Yuno not found", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    if(gate) {
        const char *service = kw_get_str(gobj, kw, "service", "", 0);
        if(!empty_string(service) && service_is_the_yuno(gobj, iter, service) &&
                !user_can_command_yuno(gobj, username, "__yuno__", inner_command, src)) {
            JSON_DECREF(iter)
            JSON_DECREF(jn_command);
            return no_permission_to_command_yuno(gobj, username, service, inner_command, kw);
        }
    }

    /*------------------------------------------------*
     *      Send command
     *------------------------------------------------*/
    int sent = 0;
    json_t *jn_unreached = json_array();
    int idx; json_t *yuno;
    json_array_foreach(iter, idx, yuno) {
        /*
         *  Command to yuno
         */
        json_t *kw_yuno = kw_duplicate(gobj, kw);   // a kw copy: its gbuffer goes with a reference
        if(command_to_yuno(gobj, yuno, json_string_value(jn_command), kw_yuno, src) < 0) {
            json_array_append_new(jn_unreached, json_string(kw_get_str(gobj, yuno, "id", "", 0)));
        } else {
            sent++;
        }
    }
    JSON_DECREF(iter)
    json_t *jn_response = unreached_yunos_response(
        gobj, json_string_value(jn_command), jn_unreached, sent, kw
    );
    JSON_DECREF(jn_command);
    if(jn_response) {
        return jn_response;
    }

    KW_DECREF(kw);
    return 0;   /* Asynchronous response */
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_stats_yuno(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char *resource = "yunos";

    const char *stats = kw_get_str(gobj, kw, "stats", "", 0);

    /*------------------------------------------------*
     *      Get the yunos
     *------------------------------------------------*/
    json_object_set_new(kw, "yuno_disabled", json_false());
    json_object_set_new(kw, "yuno_running", json_true());

    json_t *iter = gobj_list_nodes(
        priv->resource,
        resource,
        json_incref(kw), // filter
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );
    if(json_array_size(iter)==0) {
        JSON_DECREF(iter)
        return msg_iev_build_response(gobj,
            -1,
            json_sprintf("%s: Yuno not found", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    /*------------------------------------------------*
     *      Send stats
     *------------------------------------------------*/
    int sent = 0;
    json_t *jn_unreached = json_array();
    int idx; json_t *yuno;
    json_array_foreach(iter, idx, yuno) {
        /*
         *  Command to yuno
         */
        json_t *kw_yuno = kw_duplicate(gobj, kw);   // a kw copy: its gbuffer goes with a reference
        if(stats_to_yuno(gobj, yuno, stats, kw_yuno, src) < 0) {
            json_array_append_new(jn_unreached, json_string(kw_get_str(gobj, yuno, "id", "", 0)));
        } else {
            sent++;
        }
    }
    JSON_DECREF(iter)
    json_t *jn_response = unreached_yunos_response(gobj, cmd, jn_unreached, sent, kw);
    if(jn_response) {
        return jn_response;
    }

    KW_DECREF(kw);
    return 0;   /* Asynchronous response */
}

/***************************************************************************
 *  Send the stats of some yunos to the requester every period, pushed as
 *  EV_YUNO_STATS along the route the request came from -- the way the PTY
 *  mirror sends EV_TTY_DATA -- instead of the requester asking stats-yuno
 *  again and again. A subscription could not do it: they travel from a
 *  client to a server only, and the agent is the SERVER of its yunos.
 *
 *  One watch per requester -- its channel, and the client at the other end
 *  of the route, since every web client of a control center shares that
 *  control center's channel: a new call replaces it, stop=1 or the channel
 *  closing ends it, and so does `watch_ttl` passing without a new call
 *  (the requester renews it; behind a control center its leaving is never
 *  seen here). The client is told by the hop the agent can trust (see
 *  watch_route_name()): its own input channel's when direct, and through a
 *  control center the hop stamped THERE -- the channel it came in by
 *  (`input_channel`) and its connection (`cc_connection`): two tabs of one
 *  browser share the rest, and until 7.25.15 they shared one watch, the
 *  second replacing the first at each renewal. Until 7.25.20 it was the
 *  LAST hop, which the client writes: a forged one named another user's
 *  watch, to stop or replace it.
 *  A yuno may be named more than once with different services; an id that
 *  is not a yuno of this agent does not refuse the watch: it is watched,
 *  and its "state" reading says `missing` (it is named in the answer too);
 *  more than `max_watch_ids` names are refused. The watch is refused unless
 *  the requester says it takes EV_YUNO_STATS (`__relays__`), a control
 *  center in between or a client connected directly: one that does not
 *  know an event drops the connection (a control center) or logs "Event
 *  NOT DEFINED" on each one until the ttl (ycommand). The first readings
 *  follow the answer (EV_WATCH_READING, posted), to this requester only.
 *  Each period, per watched yuno, the
 *  requester gets a "state" event (running, playing, disabled, from the
 *  agent's own record) and, while the yuno runs, a "cpu" one (the stats of
 *  its __yuno__) and an "app" one (the stats of its service). The readings
 *  are taken here, on loopback, ONCE per yuno and service however many
 *  requesters watch it: the timer runs at the shortest period asked.
 *
 *      watch-yuno-stats ids=gen1,7601,7501:db period=2000
 *      watch-yuno-stats stop=1
 ***************************************************************************/
PRIVATE json_t *cmd_watch_yuno_stats(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    hgobj top_service = gobj_nearest_top_service(src);
    const char *route_service = gobj_name(top_service);
    const char *route_child = gobj_name(src);
    BOOL relayed = (top_service != priv->gobj_input_side)? TRUE : FALSE;

    /*
     *  The requester: the channel, and who is at the far end of the route,
     *  told by a hop of the ievent stack that the agent can trust.
     */
    char route_name[PATH_MAX];
    if(watch_route_name(gobj, route_name, sizeof(route_name), route_service, route_child, kw, relayed)<0) {
        // Error already logged
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: the route of this request is too long to watch it",
                gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    if(kw_get_bool(gobj, kw, "stop", 0, KW_WILD_NUMBER)) {
        BOOL had = kw_has_key(priv->watches, route_name);
        json_object_del(priv->watches, route_name);
        watch_rearm_timer(gobj);
        return msg_iev_build_response(
            gobj,
            0,
            json_sprintf("%s: %s",
                gobj_yuno_role_plus_name(),
                had? "watch stopped" : "no watch to stop"),
            0,
            0,
            kw  // owned
        );
    }

    json_t *jn_refusal = watch_refusal(kw, EV_YUNO_STATS, relayed);
    if(jn_refusal) {
        return msg_iev_build_response(
            gobj,
            -1,
            jn_refusal, // owned
            0,
            0,
            kw  // owned
        );
    }

    const char *ids = kw_get_str(gobj, kw, "ids", "", 0);
    if(empty_string(ids)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: what yunos? ids=<id>[:<service>],...",
                gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    if(!kw_has_key(priv->watches, route_name) &&
            kw_size(priv->watches) >= gobj_read_integer_attr(gobj, "max_watches")) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: too many watches: %d",
                gobj_yuno_role_plus_name(),
                (int)kw_size(priv->watches)),
            0,
            0,
            kw  // owned
        );
    }

    json_int_t period = kw_get_int(gobj, kw, "period", 2000, KW_WILD_NUMBER);
    json_int_t min_period = gobj_read_integer_attr(gobj, "watch_min_period");
    if(period < min_period) {
        period = min_period;
    }

    /*
     *  {id: [service, ...]}: one yuno may be read through several services
     */
    json_t *jn_comment = NULL;
    json_t *jn_yunos = watch_ids(ids, gobj_read_integer_attr(gobj, "max_watch_ids"), &jn_comment);
    if(!jn_yunos) {
        return msg_iev_build_response(gobj, -1, jn_comment, 0, 0, kw);
    }
    json_t *jn_missing = json_array();
    const char *id; json_t *jn_services;
    json_object_foreach(jn_yunos, id, jn_services) {
        json_t *yuno = gobj_get_node(
            priv->resource,
            "yunos",
            json_pack("{s:s}", "id", id),
            json_pack("{s:b}", "only_id", 1),
            src
        );
        if(!yuno) {
            json_array_append_new(jn_missing, json_string(id));
        }
        JSON_DECREF(yuno)
    }

    /*
     *  The watch is the requester's SESSION, not its channel's name: the
     *  channels are a pool (console_route_of_its_session())
     */
    hgobj watch_service = gobj_find_service(route_service, FALSE);
    hgobj watch_gate = watch_service? gobj_child_by_name(watch_service, route_child) : 0;
    json_int_t watch_session = watch_gate?
        json_integer_value(gobj_read_user_data(watch_gate, "__session__")) : 0;

    json_int_t ttl = gobj_read_integer_attr(gobj, "watch_ttl");
    BOOL node = kw_get_bool(gobj, kw, "node", 0, 0);
    json_t *jn_watch = json_pack("{s:s, s:s, s:O, s:O, s:I, s:I, s:I, s:b}",
        "route_service", route_service,
        "route_child", route_child,
        "__md_iev__", kw_get_dict(gobj, kw, "__md_iev__", 0, KW_REQUIRED),
        "yunos", jn_yunos,
        "period", period,
        "expires", (json_int_t)(ttl > 0? start_msectimer((uint64_t)ttl) : 0),
        "session", watch_session,
        "node", node
    );
    if(!jn_watch) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "cannot create watch",
            "route",        "%s", route_name,
            NULL
        );
        JSON_DECREF(jn_yunos)
        JSON_DECREF(jn_missing)
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: cannot create the watch", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    json_object_set_new(priv->watches, route_name, jn_watch);
    watch_rearm_timer(gobj);

    json_t *jn_data = json_pack("{s:O, s:o, s:I, s:I, s:b}",
        "yunos", jn_yunos,
        "missing", jn_missing,   // owned
        "period", period,
        "ttl", ttl,
        "node", node
    );
    jn_comment = json_array_size(jn_missing) > 0?
        json_sprintf("%s: watching %d yunos every %d ms, %d of them not found here",
            gobj_yuno_role_plus_name(), (int)json_object_size(jn_yunos), (int)period,
            (int)json_array_size(jn_missing)) :
        json_sprintf("%s: watching %d yunos every %d ms",
            gobj_yuno_role_plus_name(), (int)json_object_size(jn_yunos), (int)period);
    JSON_DECREF(jn_yunos)

    /*
     *  The first readings of this watch now, not one period later -- and
     *  after this answer, which is sent when the command returns.
     */
    gobj_post_event(gobj, EV_WATCH_READING, json_pack("{s:s}", "route", route_name), gobj);

    return msg_iev_build_response(gobj, 0, jn_comment, 0, jn_data, kw);
}

/***************************************************************************
 *  A refusal of a command of the stores or of crash-yuno: its comment
 *  (owned), and its reason in the data, for a program to read
 ***************************************************************************/
PRIVATE json_t *refuse_with_reason(hgobj gobj, const char *reason, json_t *jn_comment, json_t *kw)
{
    return msg_iev_build_response(
        gobj,
        -1,
        jn_comment,
        0,
        json_pack("{s:s}", "reason", reason),
        kw  // owned
    );
}

/***************************************************************************
 *  The signal that crash-yuno sends: SEGV, KILL or ABRT (with or without
 *  "SIG"). 0 for any other.
 ***************************************************************************/
PRIVATE int crash_signal(const char *name)
{
    if(strncmp(name, "SIG", 3) == 0) {
        name += 3;
    }
    if(strcmp(name, "SEGV") == 0) {
        return SIGSEGV;
    }
    if(strcmp(name, "KILL") == 0) {
        return SIGKILL;
    }
    if(strcmp(name, "ABRT") == 0) {
        return SIGABRT;
    }
    return 0;
}

/***************************************************************************
 *  Crash a running yuno on purpose, for a test of faults (what a fault run
 *  of a load test did with a kill by hand): SEGV is what a process that
 *  crashes gets, KILL what the OOM killer sends, ABRT an abort. Only to
 *  the process of the yuno, checked to be one of its own (its argv[0] its
 *  role, its configuration in its bin dir): never its watcher, which
 *  launches it again (also after a SIGKILL, since 7.34.22). A yuno with no
 *  watcher stays down, and the answer says so.
 ***************************************************************************/
PRIVATE json_t *cmd_crash_yuno(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *permission = "crash-yuno";
    if(!gobj_user_has_authz(gobj, permission, kw_incref(kw), src)) {
        return refuse_with_reason(gobj, "no-permission",
            json_sprintf("%s: No permission to '%s' in service '%s'",
                gobj_yuno_role_plus_name(), permission, gobj_name(gobj)),
            kw  // owned
        );
    }

    const char *id = kw_get_str(gobj, kw, "id", "", 0);
    const char *signal_name = kw_get_str(gobj, kw, "signal", "SEGV", 0);
    if(empty_string(id)) {
        return refuse_with_reason(gobj, "no-id",
            json_sprintf("%s: what yuno? id=<id of the yuno>", gobj_yuno_role_plus_name()),
            kw  // owned
        );
    }
    int sig = crash_signal(signal_name);
    if(!sig) {
        return refuse_with_reason(gobj, "bad-signal",
            json_sprintf("%s: signal '%s' is not SEGV, KILL or ABRT",
                gobj_yuno_role_plus_name(), signal_name),
            kw  // owned
        );
    }

    json_t *yuno = gobj_get_node(
        priv->resource,
        "yunos",
        json_pack("{s:s}", "id", id),
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );
    if(!yuno) {
        return refuse_with_reason(gobj, "not-found",
            json_sprintf("%s: Yuno not found: %s", gobj_yuno_role_plus_name(), id),
            kw  // owned
        );
    }
    BOOL running = kw_get_bool(gobj, yuno, "yuno_running", 0, 0);
    pid_t pid = (pid_t)kw_get_int(gobj, yuno, "yuno_pid", 0, 0);
    pid_t watcher_pid = (pid_t)kw_get_int(gobj, yuno, "watcher_pid", 0, 0);
    if(!running || pid <= 1) {
        JSON_DECREF(yuno)
        return refuse_with_reason(gobj, "not-running",
            json_sprintf("%s: yuno %s is not running: nothing to crash",
                gobj_yuno_role_plus_name(), id),
            kw  // owned
        );
    }
    json_t *jn_pids = find_living_yuno_pids(gobj, yuno);
    BOOL its_own = jn_pids? is_yuno_process(jn_pids, pid) : FALSE;
    BOOL has_watcher = jn_pids? is_yuno_process(jn_pids, watcher_pid) : FALSE;
    JSON_DECREF(jn_pids)
    JSON_DECREF(yuno)
    if(!its_own) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_OPERATIONAL,
            "msg",          "%s", "crash-yuno refused: the pid of the yuno is not a process of it",
            "yuno_id",      "%s", id,
            "pid",          "%d", (int)pid,
            NULL
        );
        return refuse_with_reason(gobj, "not-its-process",
            json_sprintf("%s: pid %d is not a process of yuno %s: nothing sent",
                gobj_yuno_role_plus_name(), (int)pid, id),
            kw  // owned
        );
    }

    if(kill(pid, sig) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "crash-yuno: kill() failed",
            "yuno_id",      "%s", id,
            "pid",          "%d", (int)pid,
            "signal",       "%d", sig,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return refuse_with_reason(gobj, "kill-failed",
            json_sprintf("%s: yuno %s (pid %d): kill() failed: %s",
                gobj_yuno_role_plus_name(), id, (int)pid, strerror(errno)),
            kw  // owned
        );
    }
    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_OPERATIONAL,
        "msg",          "%s", "yuno crashed on purpose (crash-yuno)",
        "yuno_id",      "%s", id,
        "pid",          "%d", (int)pid,
        "signal",       "%s", strsignal(sig),
        "watcher",      "%s", has_watcher? "yes" : "no",
        NULL
    );

    return msg_iev_build_response(
        gobj,
        0,
        has_watcher?
            json_sprintf("%s: yuno %s (pid %d) sent %s: its watcher launches it again",
                gobj_yuno_role_plus_name(), id, (int)pid, strsignal(sig)) :
            json_sprintf("%s: yuno %s (pid %d) sent %s: it has no watcher, it stays down",
                gobj_yuno_role_plus_name(), id, (int)pid, strsignal(sig)),
        0,
        json_pack("{s:s, s:i, s:s, s:b}",
            "id", id,
            "pid", (int)pid,
            "signal", signal_name,
            "watcher", has_watcher
        ),
        kw  // owned
    );
}

/***************************************************************************
 *  The directory of the jobs of check-store, or of one of them
 ***************************************************************************/
#define CHECK_STORE_JOBS_KEPT   10

PRIVATE char *check_store_dir(char *bf, size_t bfsize, const char *job)
{
    return build_path(bf, bfsize, yuneta_root_dir(), "agent", "check-store", job, NULL);
}

/***************************************************************************
 *  The jobs of check-store, oldest first (their names are the time they
 *  started, in milliseconds: all of one length)
 ***************************************************************************/
PRIVATE int cmp_job_names(const void *a, const void *b)
{
    return strcmp(json_string_value(*(json_t * const *)a), json_string_value(*(json_t * const *)b));
}

PRIVATE json_t *check_store_jobs(void)
{
    json_t *jn_jobs = json_array();
    char dir[PATH_MAX];
    if(!check_store_dir(dir, sizeof(dir), NULL)) {
        return jn_jobs;   // Error already logged
    }
    DIR *d = opendir(dir);
    if(!d) {
        return jn_jobs;   // no job yet
    }
    struct dirent *dent;
    while((dent = readdir(d))) {
        if(!isdigit((unsigned char)dent->d_name[0])) {
            continue;
        }
        json_array_append_new(jn_jobs, json_string(dent->d_name));
    }
    closedir(d);

    size_t n = json_array_size(jn_jobs);
    if(n > 1) {
        json_t **items = gbmem_malloc(n * sizeof(json_t *));
        if(items) {
            for(size_t i = 0; i < n; i++) {
                items[i] = json_incref(json_array_get(jn_jobs, i));
            }
            qsort(items, n, sizeof(json_t *), cmp_job_names);
            json_array_clear(jn_jobs);
            for(size_t i = 0; i < n; i++) {
                json_array_append_new(jn_jobs, items[i]);
            }
            gbmem_free(items);
        }
    }
    return jn_jobs;
}

/***************************************************************************
 *  A job name is digits only: it names a directory
 ***************************************************************************/
PRIVATE BOOL is_job_name(const char *job)
{
    if(empty_string(job) || strlen(job) > 32) {
        return FALSE;
    }
    for(const char *p = job; *p; p++) {
        if(!isdigit((unsigned char)*p)) {
            return FALSE;
        }
    }
    return TRUE;
}

/***************************************************************************
 *  The process of a job runs: its pid lives, with the start time it had
 *  at its launch (not its name: the launch returns once the exec closed
 *  the pipe, a moment before the kernel names the process after the tool)
 ***************************************************************************/
PRIVATE BOOL check_store_job_runs(hgobj gobj, pid_t pid, uint64_t start_time)
{
    if(pid <= 1 || !start_time) {
        return FALSE;
    }
    return !process_is_gone(gobj, pid, start_time);
}

/***************************************************************************
 *  The state of a job (yours), NULL when there is no such job: its
 *  request, and `state` running, done (with the `result` of tr2check:
 *  PASS, FAIL or ERROR inside) or failed (it ended with no result)
 ***************************************************************************/
PRIVATE json_t *check_store_job_state(hgobj gobj, const char *job)
{
    char dir[PATH_MAX];
    if(!check_store_dir(dir, sizeof(dir), job)) {
        return NULL;    // Error already logged
    }
    if(!file_exists(dir, "request.json")) {
        return NULL;
    }
    json_t *jn_job = load_json_from_file(gobj, dir, "request.json", 0);
    if(!jn_job) {
        return NULL;    // Error already logged
    }
    if(file_exists(dir, "result.json")) {
        json_t *jn_result = load_json_from_file(gobj, dir, "result.json", 0);
        json_object_set_new(jn_job, "state", json_string(jn_result? "done" : "failed"));
        json_object_set_new(jn_job, "result", jn_result? jn_result : json_null());
    } else if(check_store_job_runs(gobj,
            (pid_t)kw_get_int(gobj, jn_job, "pid", 0, 0),
            (uint64_t)kw_get_int(gobj, jn_job, "start_time", 0, 0))) {
        json_object_set_new(jn_job, "state", json_string("running"));
        json_object_set_new(jn_job, "result", json_null());
    } else {
        json_object_set_new(jn_job, "state", json_string("failed"));
        json_object_set_new(jn_job, "result", json_null());
    }
    return jn_job;
}

/***************************************************************************
 *  Check a timeranger2 topic of the store with tr2check, the tool of the
 *  package (/yuneta/bin/tr2check), in a job of its own: a daemon writes
 *  its result in /yuneta/agent/check-store/<job>/result.json, whole or
 *  not at all. A check of tens of millions of records takes minutes: no
 *  yuno and not the agent stops for it. The topic is read as not master,
 *  so its yuno may run. One job at a time (tr2check may take most of the
 *  free memory), and the last CHECK_STORE_JOBS_KEPT are kept.
 ***************************************************************************/
PRIVATE json_t *cmd_check_store(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *permission = "check-store";
    if(!gobj_user_has_authz(gobj, permission, kw_incref(kw), src)) {
        return refuse_with_reason(gobj, "no-permission",
            json_sprintf("%s: No permission to '%s' in service '%s'",
                gobj_yuno_role_plus_name(), permission, gobj_name(gobj)),
            kw  // owned
        );
    }

    /*
     *  The topic
     */
    char store_dir[PATH_MAX];
    char abs_path[PATH_MAX];
    if(!build_path(store_dir, sizeof(store_dir), yuneta_root_dir(), "store", NULL)) {
        return refuse_with_reason(gobj, "bad-path",
            json_sprintf("%s: the store directory is too long", gobj_yuno_role_plus_name()),
            kw  // owned
        );
    }
    json_t *jn_why = NULL;
    const char *path = kw_get_str(gobj, kw, "path", "", 0);
    if(!store_path_resolve(abs_path, sizeof(abs_path), store_dir, path, 2, &jn_why)) {
        json_t *jn_comment = json_sprintf("%s: check-store refused: %s",
            gobj_yuno_role_plus_name(), json_string_value(jn_why));
        JSON_DECREF(jn_why)
        return refuse_with_reason(gobj, "bad-path", jn_comment, kw);
    }
    int walked = store_path_walk(store_dir, abs_path, &jn_why);
    if(walked != 0) {
        json_t *jn_comment = (walked > 0)?
            json_sprintf("%s: check-store refused: '%s' is not there",
                gobj_yuno_role_plus_name(), abs_path) :
            json_sprintf("%s: check-store refused: %s",
                gobj_yuno_role_plus_name(), json_string_value(jn_why));
        JSON_DECREF(jn_why)
        return refuse_with_reason(gobj, (walked > 0)? "not-found" : "bad-path", jn_comment, kw);
    }
    if(!file_exists(abs_path, "topic_desc.json")) {
        return refuse_with_reason(gobj, "not-a-topic",
            json_sprintf("%s: check-store refused: '%s' is not a timeranger2 topic",
                gobj_yuno_role_plus_name(), abs_path),
            kw  // owned
        );
    }

    /*
     *  Its options
     */
    json_int_t expected = kw_get_int(gobj, kw, "expected", 0, 0);
    const char *seq_field = kw_get_str(gobj, kw, "seq_field", "seq", 0);
    const char *seq_scope = kw_get_str(gobj, kw, "seq_scope", "key", 0);
    const char *rkey = kw_get_str(gobj, kw, "rkey", "", 0);
    json_int_t list_max = kw_get_int(gobj, kw, "list_max", 5, 0);
    if(empty_string(seq_field) || (strcmp(seq_scope, "key") != 0 && strcmp(seq_scope, "topic") != 0) ||
            expected < 0 || list_max < 0) {
        return refuse_with_reason(gobj, "bad-option",
            json_sprintf("%s: check-store refused: seq_field must not be empty, seq_scope is "
                "key or topic, expected and list_max are not negative",
                gobj_yuno_role_plus_name()),
            kw  // owned
        );
    }

    /*
     *  The keys of an encrypted store: tr2check gets the paths, never a key
     */
    const char *store_key = kw_get_str(gobj, kw, "store_key", "", 0);
    char a_key_file[PATH_MAX + 16] = "";
    char a_groups_dir[PATH_MAX + 16] = "";
    if(!empty_string(store_key)) {
        char keys_path[PATH_MAX];
        if(!store_key_path(gobj, store_key, "", keys_path, sizeof(keys_path), &jn_why)) {
            return refuse_with_reason(gobj, "bad-option", jn_why, kw);
        }
        if(access(keys_path, F_OK) != 0) {
            return refuse_with_reason(gobj, "no-keys",
                json_sprintf("%s: check-store refused: no keys of the store '%s', see list-store-keys",
                    gobj_yuno_role_plus_name(), store_key),
                kw  // owned
            );
        }
        snprintf(a_key_file, sizeof(a_key_file), "--key-file=%s", keys_path);
        char groups_name[NAME_MAX];
        snprintf(groups_name, sizeof(groups_name), "%s.groups", store_key);
        if(!build_path(keys_path, sizeof(keys_path),
                gobj_read_str_attr(gobj, "store_keys_dir"), groups_name, NULL)) {
            return refuse_with_reason(gobj, "bad-path",
                json_sprintf("%s: the path of the keys is too long", gobj_yuno_role_plus_name()),
                kw  // owned
            );
        }
        if(is_directory(keys_path)) {
            snprintf(a_groups_dir, sizeof(a_groups_dir), "--groups-dir=%s", keys_path);
        }
    }

    /*
     *  The tool, and no other job running
     */
    char tool[PATH_MAX];
    if(!build_path(tool, sizeof(tool), yuneta_root_dir(), "bin", "tr2check", NULL) ||
            access(tool, X_OK) != 0) {
        return refuse_with_reason(gobj, "no-tool",
            json_sprintf("%s: check-store refused: no tr2check in %s/bin",
                gobj_yuno_role_plus_name(), yuneta_root_dir()),
            kw  // owned
        );
    }
    json_t *jn_jobs = check_store_jobs();
    size_t n_jobs = json_array_size(jn_jobs);
    if(n_jobs > 0) {
        const char *last = json_string_value(json_array_get(jn_jobs, n_jobs - 1));
        json_t *jn_last = check_store_job_state(gobj, last);
        BOOL runs = jn_last && strcmp(kw_get_str(gobj, jn_last, "state", "", 0), "running") == 0;
        JSON_DECREF(jn_last)
        if(runs) {
            json_t *jn_comment = json_sprintf(
                "%s: check-store refused: job %s runs, one check at a time",
                gobj_yuno_role_plus_name(), last);
            JSON_DECREF(jn_jobs)
            return refuse_with_reason(gobj, "busy", jn_comment, kw);
        }
    }
    JSON_DECREF(jn_jobs)

    /*
     *  The job
     */
    char job[32];
    snprintf(job, sizeof(job), "%llu", (unsigned long long)time_in_milliseconds());
    char dir[PATH_MAX];
    char result_path[PATH_MAX];
    if(!check_store_dir(dir, sizeof(dir), job) ||
            !build_path(result_path, sizeof(result_path), dir, "result.json", NULL) ||
            mkrdir(dir, yuneta_xpermission()) < 0) {
        return refuse_with_reason(gobj, "no-job-dir",
            json_sprintf("%s: check-store: cannot make the directory of the job, see the log",
                gobj_yuno_role_plus_name()),
            kw  // owned
        );
    }

    char a_output[PATH_MAX + 16];
    char a_seq_field[NAME_MAX + 16];
    char a_seq_scope[32];
    char a_list_max[48];
    char a_expected[48];
    char a_rkey[PATH_MAX];
    snprintf(a_output, sizeof(a_output), "--output=%s", result_path);
    snprintf(a_seq_field, sizeof(a_seq_field), "--seq-field=%s", seq_field);
    snprintf(a_seq_scope, sizeof(a_seq_scope), "--seq-scope=%s", seq_scope);
    snprintf(a_list_max, sizeof(a_list_max), "--list-max=%lld", (long long)list_max);
    snprintf(a_expected, sizeof(a_expected), "--expected=%lld", (long long)expected);
    snprintf(a_rkey, sizeof(a_rkey), "--rkey=%s", rkey);
    /*
     *  The options that may be absent go last: a NULL ends the list
     */
    const char *opts[4] = {NULL, NULL, NULL, NULL};
    int n_opts = 0;
    if(expected > 0) {
        opts[n_opts++] = a_expected;
    }
    if(!empty_string(rkey)) {
        opts[n_opts++] = a_rkey;
    }
    if(!empty_string(a_key_file)) {
        opts[n_opts++] = a_key_file;
    }
    if(!empty_string(a_groups_dir)) {
        opts[n_opts++] = a_groups_dir;
    }

    json_t *jn_request = json_pack("{s:s, s:s, s:I, s:I, s:{s:I, s:s, s:s, s:s, s:I, s:s}}",
        "job", job,
        "path", abs_path,
        "started_at", (json_int_t)time_in_seconds(),
        "pid", (json_int_t)0,
        "options",
            "expected", expected,
            "seq_field", seq_field,
            "seq_scope", seq_scope,
            "rkey", rkey,
            "list_max", list_max,
            "store_key", store_key
    );
    if(save_json_to_file(gobj, dir, "request.json",
            yuneta_xpermission(), yuneta_rpermission(), 0, TRUE, FALSE, json_incref(jn_request)) < 0) {
        // Error already logged
        JSON_DECREF(jn_request)
        rmrdir(dir);
        return refuse_with_reason(gobj, "no-job-dir",
            json_sprintf("%s: check-store: cannot write the request of the job, see the log",
                gobj_yuno_role_plus_name()),
            kw  // owned
        );
    }
    pid_t pid = launch_daemon(TRUE, tool, abs_path,
        a_output, a_seq_field, a_seq_scope, a_list_max, opts[0], opts[1], opts[2], opts[3], NULL);
    if(pid <= 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "check-store: tr2check could not be launched",
            "path",         "%s", abs_path,
            NULL
        );
        JSON_DECREF(jn_request)
        rmrdir(dir);
        return refuse_with_reason(gobj, "launch-failed",
            json_sprintf("%s: check-store: tr2check could not be launched, see the log",
                gobj_yuno_role_plus_name()),
            kw  // owned
        );
    }
    json_object_set_new(jn_request, "pid", json_integer(pid));
    char pid_state = 0;
    uint64_t start_time = 0;
    if(read_process_stat(gobj, pid, &pid_state, NULL, &start_time) < 0) {
        start_time = 0;     // ended already (or cannot be told, logged): its result says
    }
    json_object_set_new(jn_request, "start_time", json_integer((json_int_t)start_time));
    if(save_json_to_file(gobj, dir, "request.json",
            yuneta_xpermission(), yuneta_rpermission(), 0, TRUE, FALSE, json_incref(jn_request)) < 0) {
        // Error already logged: check-store-status says failed until the result is written
    }

    /*
     *  The oldest jobs go
     */
    jn_jobs = check_store_jobs();
    while(json_array_size(jn_jobs) > CHECK_STORE_JOBS_KEPT) {
        char old_dir[PATH_MAX];
        if(check_store_dir(old_dir, sizeof(old_dir), json_string_value(json_array_get(jn_jobs, 0)))) {
            rmrdir(old_dir);
        }
        json_array_remove(jn_jobs, 0);
    }
    JSON_DECREF(jn_jobs)

    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_OPERATIONAL,
        "msg",          "%s", "check-store: tr2check launched",
        "job",          "%s", job,
        "path",         "%s", abs_path,
        "pid",          "%d", (int)pid,
        NULL
    );
    json_object_set_new(jn_request, "state", json_string("running"));
    json_object_set_new(jn_request, "result", json_null());
    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: check of '%s' started, job %s: check-store-status job=%s gives its result",
            gobj_yuno_role_plus_name(), abs_path, job, job),
        0,
        jn_request, // owned
        kw  // owned
    );
}

/***************************************************************************
 *  The state of a job of check-store (the last one with no job=), and
 *  the result of tr2check when it ended
 ***************************************************************************/
PRIVATE json_t *cmd_check_store_status(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *permission = "check-store";
    if(!gobj_user_has_authz(gobj, permission, kw_incref(kw), src)) {
        return refuse_with_reason(gobj, "no-permission",
            json_sprintf("%s: No permission to '%s' in service '%s'",
                gobj_yuno_role_plus_name(), permission, gobj_name(gobj)),
            kw  // owned
        );
    }

    char job[40];
    snprintf(job, sizeof(job), "%s", kw_get_str(gobj, kw, "job", "", 0));
    if(empty_string(job)) {
        json_t *jn_jobs = check_store_jobs();
        size_t n = json_array_size(jn_jobs);
        if(n > 0) {
            snprintf(job, sizeof(job), "%s", json_string_value(json_array_get(jn_jobs, n - 1)));
        }
        JSON_DECREF(jn_jobs)
        if(empty_string(job)) {
            return refuse_with_reason(gobj, "not-found",
                json_sprintf("%s: no job of check-store", gobj_yuno_role_plus_name()),
                kw  // owned
            );
        }
    }
    if(!is_job_name(job)) {
        return refuse_with_reason(gobj, "bad-job",
            json_sprintf("%s: '%s' is no job of check-store (digits only)",
                gobj_yuno_role_plus_name(), job),
            kw  // owned
        );
    }
    json_t *jn_job = check_store_job_state(gobj, job);
    if(!jn_job) {
        return refuse_with_reason(gobj, "not-found",
            json_sprintf("%s: job %s of check-store not found", gobj_yuno_role_plus_name(), job),
            kw  // owned
        );
    }
    const char *state = kw_get_str(gobj, jn_job, "state", "", 0);
    const char *result = kw_get_str(gobj, jn_job, "result`result", "", 0);
    json_t *jn_comment;
    if(strcmp(state, "done") == 0) {
        jn_comment = json_sprintf("%s: job %s done: %s",
            gobj_yuno_role_plus_name(), job, empty_string(result)? "?" : result);
    } else if(strcmp(state, "running") == 0) {
        jn_comment = json_sprintf("%s: job %s runs", gobj_yuno_role_plus_name(), job);
    } else {
        jn_comment = json_sprintf("%s: job %s ended with no result (tr2check died)",
            gobj_yuno_role_plus_name(), job);
    }
    return msg_iev_build_response(
        gobj,
        0,
        jn_comment,
        0,
        jn_job, // owned
        kw  // owned
    );
}

/***************************************************************************
 *  Delete a directory of the store, for a load test that starts each run
 *  from an empty store (the database of the records, the queues of the
 *  gates). What makes it safe on any node:
 *
 *  - the path is in /yuneta/store, two levels down at least, with no
 *    segment ".." and no symbolic link on the way;
 *  - it is not in a directory of the agents and the node (agent/, certs/,
 *    packages/, backups/);
 *  - a yuno of this agent owns it: the store of its realm
 *    (<service>/<realm owner>/<realm_id>/...), or a segment below the first
 *    one starts with its "<role>^<name>" (queues/gate_msgs2/gate_central^2120-0);
 *  - none of its owners runs, or is alive with no channel;
 *  - no process of the user of the agent has a file open under it.
 *
 *  The directory is renamed at once beside itself (.<name>.deleting-<ms>)
 *  and removed by a daemon (rm -rf): gigabytes of files would hold the
 *  agent for seconds. A mount point cannot be renamed: refused.
 ***************************************************************************/
PRIVATE json_t *cmd_delete_store(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *permission = "delete-store";
    if(!gobj_user_has_authz(gobj, permission, kw_incref(kw), src)) {
        return refuse_with_reason(gobj, "no-permission",
            json_sprintf("%s: No permission to '%s' in service '%s'",
                gobj_yuno_role_plus_name(), permission, gobj_name(gobj)),
            kw  // owned
        );
    }

    /*
     *  The path
     */
    char store_dir[PATH_MAX];
    char abs_path[PATH_MAX];
    if(!build_path(store_dir, sizeof(store_dir), yuneta_root_dir(), "store", NULL)) {
        return refuse_with_reason(gobj, "bad-path",
            json_sprintf("%s: the store directory is too long", gobj_yuno_role_plus_name()),
            kw  // owned
        );
    }
    json_t *jn_why = NULL;
    const char *path = kw_get_str(gobj, kw, "path", "", 0);
    if(!store_path_resolve(abs_path, sizeof(abs_path), store_dir, path, 2, &jn_why)) {
        json_t *jn_comment = json_sprintf("%s: delete-store refused: %s",
            gobj_yuno_role_plus_name(), json_string_value(jn_why));
        JSON_DECREF(jn_why)
        return refuse_with_reason(gobj, "bad-path", jn_comment, kw);
    }
    int walked = store_path_walk(store_dir, abs_path, &jn_why);
    if(walked < 0) {
        json_t *jn_comment = json_sprintf("%s: delete-store refused: %s",
            gobj_yuno_role_plus_name(), json_string_value(jn_why));
        JSON_DECREF(jn_why)
        return refuse_with_reason(gobj, "bad-path", jn_comment, kw);
    }
    if(walked > 0) {
        return msg_iev_build_response(
            gobj,
            0,
            json_sprintf("%s: '%s' is not there: nothing to delete",
                gobj_yuno_role_plus_name(), abs_path),
            0,
            json_pack("{s:s, s:b}", "path", abs_path, "deleted", 0),
            kw  // owned
        );
    }
    const char *rel_path = abs_path + strlen(store_dir);
    while(*rel_path == '/') {
        rel_path++;
    }
    if(store_path_is_reserved(rel_path)) {
        return refuse_with_reason(gobj, "reserved",
            json_sprintf("%s: delete-store refused: '%s' is in a directory of the agents and the node",
                gobj_yuno_role_plus_name(), rel_path),
            kw  // owned
        );
    }

    /*
     *  Its owners, none running
     */
    json_t *jn_realm_owners = json_object();
    json_t *jn_realms = gobj_list_nodes(
        priv->resource,
        "realms",
        0,
        json_pack("{s:b}", "only_id", 1),
        gobj
    );
    size_t i_realm;
    json_t *jn_realm;
    json_array_foreach(jn_realms, i_realm, jn_realm) {
        const char *realm_id = kw_get_str(gobj, jn_realm, "id", "", 0);
        const char *realm_owner = kw_get_str(gobj, jn_realm, "realm_owner", "", 0);
        if(!empty_string(realm_id) && !empty_string(realm_owner)) {
            json_object_set_new(jn_realm_owners, realm_id, json_string(realm_owner));
        }
    }
    JSON_DECREF(jn_realms)
    json_t *jn_yunos = gobj_list_nodes(
        priv->resource,
        "yunos",
        0,
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        gobj
    );
    json_t *jn_owners = store_path_owners(rel_path, jn_yunos, jn_realm_owners);
    JSON_DECREF(jn_yunos)
    JSON_DECREF(jn_realm_owners)
    if(json_array_size(jn_owners) == 0) {
        JSON_DECREF(jn_owners)
        return refuse_with_reason(gobj, "no-owner",
            json_sprintf("%s: delete-store refused: no yuno of this agent owns '%s' "
                "(neither <service>/<realm owner>/<realm_id>/... of its realm, "
                "nor its <role>^<name> below the first level)",
                gobj_yuno_role_plus_name(), rel_path),
            kw  // owned
        );
    }
    json_t *jn_owner_ids = json_array();
    json_t *jn_alive = json_array();
    size_t idx;
    json_t *jn_owner;
    json_array_foreach(jn_owners, idx, jn_owner) {
        const char *owner_id = kw_get_str(gobj, jn_owner, "id", "", 0);
        json_array_append_new(jn_owner_ids, json_string(owner_id));
        BOOL alive = kw_get_bool(gobj, jn_owner, "yuno_running", 0, 0);
        if(!alive) {
            json_t *jn_pids = find_living_yuno_pids(gobj, jn_owner);
            alive = !jn_pids || json_array_size(jn_pids) > 0;  // no list: not known, taken as alive
            JSON_DECREF(jn_pids)
        }
        if(alive) {
            json_array_append_new(jn_alive, json_string(owner_id));
        }
    }
    JSON_DECREF(jn_owners)
    if(json_array_size(jn_alive) > 0) {
        char *s = json_dumps(jn_alive, JSON_COMPACT);
        json_t *jn_comment = json_sprintf(
            "%s: delete-store refused: yunos that own '%s' are running: %s (kill-yuno first)",
            gobj_yuno_role_plus_name(), rel_path, s? s : "?");
        GBMEM_FREE(s)
        JSON_DECREF(jn_owner_ids)
        JSON_DECREF(jn_alive)
        return refuse_with_reason(gobj, "owner-running", jn_comment, kw);
    }
    JSON_DECREF(jn_alive)

    /*
     *  No file of it open
     */
    json_t *jn_open = store_path_open_by("/proc", geteuid(), abs_path);
    if(!jn_open || json_array_size(jn_open) > 0) {
        json_t *jn_first = json_array_get(jn_open, 0);
        json_t *jn_comment = jn_first?
            json_sprintf("%s: delete-store refused: %d process(es) have a file of '%s' open, "
                "the first one %s (pid %d): %s",
                gobj_yuno_role_plus_name(), (int)json_array_size(jn_open), rel_path,
                kw_get_str(gobj, jn_first, "name", "", 0),
                (int)kw_get_int(gobj, jn_first, "pid", 0, 0),
                kw_get_str(gobj, jn_first, "file", "", 0)) :
            json_sprintf("%s: delete-store refused: the open files cannot be looked at, see the log",
                gobj_yuno_role_plus_name());
        JSON_DECREF(jn_open)
        JSON_DECREF(jn_owner_ids)
        return refuse_with_reason(gobj, "open-files", jn_comment, kw);
    }
    JSON_DECREF(jn_open)

    /*
     *  Out of the store at once, removed in the background
     */
    char parent[PATH_MAX];
    snprintf(parent, sizeof(parent), "%s", abs_path);
    char *base = strrchr(parent, '/');
    *base = 0;  // abs_path is two levels under the store at least: a '/' is there
    base++;
    char trash_name[NAME_MAX + 1];
    char trash[PATH_MAX];
    snprintf(trash_name, sizeof(trash_name), ".%.200s.deleting-%llu",
        base, (unsigned long long)time_in_milliseconds());
    if(!build_path(trash, sizeof(trash), parent, trash_name, NULL)) {
        JSON_DECREF(jn_owner_ids)
        return refuse_with_reason(gobj, "bad-path",
            json_sprintf("%s: delete-store refused: the path is too long", gobj_yuno_role_plus_name()),
            kw  // owned
        );
    }
    if(rename(abs_path, trash) < 0) {
        int err = errno;
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "delete-store: the directory cannot be renamed, nothing deleted",
            "path",         "%s", abs_path,
            "errno",        "%d", err,
            "serrno",       "%s", strerror(err),
            NULL
        );
        JSON_DECREF(jn_owner_ids)
        return refuse_with_reason(gobj, (err == EBUSY)? "mount-point" : "rename-failed",
            json_sprintf("%s: delete-store: '%s' cannot be renamed (%s): nothing deleted",
                gobj_yuno_role_plus_name(), abs_path, strerror(err)),
            kw  // owned
        );
    }
    const char *rm = is_regular_file("/bin/rm")? "/bin/rm" : "/usr/bin/rm";
    pid_t rm_pid = launch_daemon(TRUE, rm, "-rf", "--", trash, NULL);
    if(rm_pid <= 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "delete-store: rm could not be launched: the space is not freed",
            "path",         "%s", abs_path,
            "trash",        "%s", trash,
            NULL
        );
    }
    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_OPERATIONAL,
        "msg",          "%s", "delete-store: directory of the store deleted",
        "path",         "%s", abs_path,
        "owners",       "%j", jn_owner_ids,
        "trash",        "%s", trash,
        "rm_pid",       "%d", (int)rm_pid,
        NULL
    );

    return msg_iev_build_response(
        gobj,
        0,
        (rm_pid > 0)?
            json_sprintf("%s: '%s' deleted (its space is freed in the background)",
                gobj_yuno_role_plus_name(), abs_path) :
            json_sprintf("%s: '%s' deleted, but its space is not freed: remove %s by hand (see the log)",
                gobj_yuno_role_plus_name(), abs_path, trash),
        0,
        json_pack("{s:s, s:b, s:o, s:s, s:i}",
            "path", abs_path,
            "deleted", 1,
            "owners", jn_owner_ids, // owned
            "trash", trash,
            "rm_pid", (int)rm_pid
        ),
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_authzs_yuno(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char *resource = "yunos";

    /*------------------------------------------------*
     *      Get the yunos
     *------------------------------------------------*/
    json_object_set_new(kw, "yuno_disabled", json_false());
    json_object_set_new(kw, "yuno_running", json_true());

    json_t *iter = gobj_list_nodes(
        priv->resource,
        resource,
        json_incref(kw), // filter
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );
    if(json_array_size(iter)==0) {
        JSON_DECREF(iter)
        return msg_iev_build_response(gobj,
            -1,
            json_sprintf("%s: Yuno not found", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    /*------------------------------------------------*
     *      Send authzs
     *------------------------------------------------*/
    int sent = 0;
    json_t *jn_unreached = json_array();
    int idx; json_t *yuno;
    json_array_foreach(iter, idx, yuno) {
        /*
         *  Command to yuno
         */
        json_t *kw_yuno = kw_duplicate(gobj, kw);   // a kw copy: its gbuffer goes with a reference
        if(authzs_to_yuno(gobj, yuno, kw_yuno, src) < 0) {
            json_array_append_new(jn_unreached, json_string(kw_get_str(gobj, yuno, "id", "", 0)));
        } else {
            sent++;
        }
    }
    JSON_DECREF(iter)
    json_t *jn_response = unreached_yunos_response(gobj, cmd, jn_unreached, sent, kw);
    if(jn_response) {
        return jn_response;
    }

    KW_DECREF(kw);
    return 0;   /* Asynchronous response */
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_command_agent(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *command = kw_get_str(gobj, kw, "command", 0, 0);
    if(empty_string(command)) {
        return msg_iev_build_response(gobj,
            -1,
            json_sprintf("%s: What command?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    const char *service = kw_get_str(gobj, kw, "service", "", 0);

    hgobj service_gobj;
    if(empty_string(service)) {
        service_gobj = gobj_default_service();
    } else {
        service_gobj = gobj_find_service(service, FALSE);
        if(!service_gobj) {
            return msg_iev_build_response(gobj,
                -1,
                json_sprintf("%s: Service '%s' not found", gobj_yuno_role_plus_name(), service),
                0,
                0,
                kw  // owned
            );
        }
    }

    /*
     *  The command the line names, found as the parser finds it (its first
     *  word read once, in any case, or an alias: command_get_cmd_desc() is
     *  the parser's own lookup): the forwarded kw still carries this
     *  `command`, so a line that runs this function again runs it for ever.
     *  Comparing the whole text let "'command-agent'" or
     *  "command-agent service=agent" through, until the stack overflowed;
     *  and while the parser read the first word twice, so did
     *  "\"'command-agent'\"" (the guard read it once).
     */
    const sdata_desc_t *cmd_table = gobj_command_desc(service_gobj, NULL, FALSE);
    const sdata_desc_t *cnf_cmd = cmd_table? command_get_cmd_desc(cmd_table, command) : NULL;
    if(cnf_cmd && cnf_cmd->json_fn == cmd_command_agent) {
        return msg_iev_build_response(gobj,
            -1,
            json_sprintf("%s: Loop command", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  A link to another yuno (the control center's) addresses its answer
     *  to the `src` of the request, and the requester's channel is no
     *  service: the link dropped the answer ("service of the event not
     *  found") and the requester waited for ever. It goes from the agent,
     *  with the requester named in the metadata the answer echoes, and
     *  ac_command_yuno_answer() sends it on.
     */
    if(gobj_typeof_gclass(service_gobj, C_IEVENT_CLI)) {
        kw_set_subdict_value(gobj, kw, "__md_iev__", "agent_requester", json_string(gobj_name(src)));
        json_int_t session = requester_session(gobj, src);
        if(session) {
            kw_set_subdict_value(gobj, kw, "__md_iev__", "agent_session", json_integer(session));
        }
        src = gobj;
    }

    json_t *webix = gobj_command(
        service_gobj,
        command,
        kw, // owned
        src
    );
    return webix;

}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_stats_agent(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *stats = kw_get_str(gobj, kw, "stats", "", 0);
    const char *service = kw_get_str(gobj, kw, "service", "", 0);

    hgobj service_gobj;
    if(empty_string(service)) {
        service_gobj = gobj_default_service();
    } else {
        service_gobj = gobj_find_service(service, FALSE);
        if(!service_gobj) {
            return msg_iev_build_response(gobj,
                -1,
                json_sprintf("%s: Service '%s' not found", gobj_yuno_role_plus_name(), service),
                0,
                0,
                kw  // owned
            );
        }
    }

    /*
     *  A link to another yuno: as in cmd_command_agent(), the answer comes
     *  back to the agent, and ac_stats_yuno_answer() sends it on
     */
    if(gobj_typeof_gclass(service_gobj, C_IEVENT_CLI)) {
        kw_set_subdict_value(gobj, kw, "__md_iev__", "agent_requester", json_string(gobj_name(src)));
        json_int_t session = requester_session(gobj, src);
        if(session) {
            kw_set_subdict_value(gobj, kw, "__md_iev__", "agent_session", json_integer(session));
        }
        src = gobj;
    }

    json_t *webix = gobj_stats(
        service_gobj,
        stats,
        kw, // owned
        src
    );
    return webix;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_set_graceful_kill(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    gobj_write_integer_attr(gobj, "signal2kill", SIGQUIT);
    return msg_iev_build_response(gobj,
        0,
        json_sprintf("%s: Set kill mode = graceful (SIGQUIT)",
            gobj_yuno_role_plus_name()),
        0,
        0,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_set_qkill(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    gobj_write_integer_attr(gobj, "signal2kill", SIGKILL);
    return msg_iev_build_response(gobj,
        0,
        json_sprintf("%s: Set kill mode = quick (with SIGKILL)",
            gobj_yuno_role_plus_name()),
        0,
        0,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_check_json(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*
     *  What it finds is the ANSWER, as C_TRANGER's check-json: an ERROR per
     *  json held more than max_refcount times (with the old default 1,
     *  every node of the agent's treedb) filled the log
     */
    json_int_t max_refcount = kw_get_int(gobj, kw, "max_refcount", 0, 0);

    json_t *tranger = gobj_read_pointer_attr(priv->resource, "tranger");
    json_t *jn_report = json_refcounts_report(tranger, max_refcount, 20);
    if(!jn_report) {
        return msg_iev_build_response(gobj,
            -1,
            json_sprintf("%s: no tranger to check", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );  // Error already logged
    }
    json_int_t corrupted = kw_get_int(gobj, jn_report, "corrupted", 0, 0);
    json_int_t over_max = kw_get_int(gobj, jn_report, "over_max", 0, 0);
    BOOL truncated = kw_get_bool(gobj, jn_report, "truncated", 0, 0);
    if(corrupted > 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Corrupted jsons in the tranger",
            "corrupted",    "%" JSON_INTEGER_FORMAT, corrupted,
            NULL
        );
    }
    /*
     *  -1 is a fault, as C_TRANGER's: a corrupted json or a walk cut short;
     *  what is held more than max_refcount times is the answer, not a fault
     */
    return msg_iev_build_response(gobj,
        (corrupted > 0 || truncated)? -1 : 0,
        json_sprintf(
            "%s: check refcounts of tranger: %" JSON_INTEGER_FORMAT " corrupted, "
            "%" JSON_INTEGER_FORMAT " held more than %" JSON_INTEGER_FORMAT " times%s",
            gobj_yuno_role_plus_name(), corrupted, over_max, max_refcount,
            truncated? " (the walk stopped short: no memory left, see the log)" : ""
        ),
        0,
        jn_report,  // owned
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_snap_content(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    return gobj_command(priv->resource, cmd, kw, src);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_list_snaps(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    return gobj_command(priv->resource, cmd, kw, src);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_remove_snap(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    return gobj_command(priv->resource, cmd, kw, src);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_shoot_snap(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    return gobj_command(priv->resource, cmd, kw, src);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_activate_snap(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    BOOL all = kw_get_bool(gobj, kw, "all", 0, 0);
    json_object_del(kw, "all");     // the agent's, not the treedb's
    BOOL ignore_busy = kw_get_bool(gobj, kw, "ignore_busy", 0, 0);
    json_object_del(kw, "ignore_busy");
    json_t *jn_busy = ignore_busy? NULL : busy_yunos_to_restart(gobj, all, TRUE);
    if(jn_busy) {
        return busy_yunos_response(gobj, cmd, jn_busy, kw);
    }
    BOOL ignore_min_sdk = kw_get_bool(gobj, kw, "ignore_min_sdk", 0, 0);
    json_object_del(kw, "ignore_min_sdk");
    json_t *jn_refused = ignore_min_sdk? NULL : refuse_snap_of_older_sdk(gobj, cmd, kw);
    if(jn_refused) {
        return jn_refused;
    }
    json_t *jn_resp = gobj_command(priv->resource, cmd, kw, src);
    int ret = kw_get_int(gobj, jn_resp, "result", -1, KW_REQUIRED);
    if(ret>=0) {
        ret = restart_nodes(gobj, all);
    }
    return jn_resp;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_deactivate_snap(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    BOOL all = kw_get_bool(gobj, kw, "all", 0, 0);
    json_object_del(kw, "all");     // the agent's, not the treedb's
    BOOL ignore_busy = kw_get_bool(gobj, kw, "ignore_busy", 0, 0);
    json_object_del(kw, "ignore_busy");
    json_t *jn_busy = ignore_busy? NULL : busy_yunos_to_restart(gobj, all, FALSE);
    if(jn_busy) {
        return busy_yunos_response(gobj, cmd, jn_busy, kw);
    }
    json_t *jn_resp = gobj_command(priv->resource, cmd, kw, src);
    int ret = kw_get_int(gobj, jn_resp, "result", -1, KW_REQUIRED);
    if(ret>=0) {
        ret = restart_nodes(gobj, all);
    }
    return jn_resp;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_realms_instances(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char *resource = "realms";

    /*
     *  Get a iter of matched resources
     */
    json_t *jn_data = gobj_list_instances(
        priv->resource,
        resource,
        "",
        json_incref(kw), // filter
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );

    /*
     *  Inform
     */
    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: %s", gobj_yuno_role_plus_name(), cmd),
        tranger2_list_topic_desc_cols(gobj_read_pointer_attr(priv->resource, "tranger"), resource),
        jn_data, // owned
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_yunos_instances(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char *resource = "yunos";

    /*
     *  Get a iter of matched resources.
     */
    json_t *jn_data = gobj_list_instances(
        priv->resource,
        resource,
        "",
        json_incref(kw), // filter
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );

    /*
     *  Inform
     */
    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: %s", gobj_yuno_role_plus_name(), cmd),
        tranger2_list_topic_desc_cols(gobj_read_pointer_attr(priv->resource, "tranger"), resource),
        jn_data, // owned
        kw  // owned
    );
}

/***************************************************************************
 *  Hash the installed binaries again, in a job: one file at a time,
 *  CHECK_BINARIES_CHUNK bytes per turn of the loop (EV_HASH_BINARY posted to
 *  itself), so that the agent goes on answering. It answers at once; the
 *  state and the results are in check-binaries-status.
 ***************************************************************************/
#define CHECK_BINARIES_CHUNK    (4*1024*1024)
PRIVATE json_t *cmd_check_binaries(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *id = kw_get_str(gobj, kw, "id", "", 0);
    const char *version = kw_get_str(gobj, kw, "version", "", 0);

    if(priv->check_binaries_job &&
            strcmp(kw_get_str(gobj, priv->check_binaries_job, "state", "", 0), "running")==0) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: a check of the binaries runs already: check-binaries-status says how it goes",
                gobj_yuno_role_plus_name()
            ),
            0,
            0,
            kw  // owned
        );
    }

    json_t *filter = json_object();
    if(!empty_string(id)) {
        json_object_set_new(filter, "id", json_string(id));
    }
    if(!empty_string(version)) {
        json_object_set_new(filter, "version", json_string(version));
    }
    json_t *iter = gobj_list_nodes(
        priv->resource,
        "binaries",
        filter, // owned
        json_pack("{s:b, s:b}", "include-instances", 1, "only_id", 1),
        gobj
    );
    if(json_array_size(iter)==0) {
        JSON_DECREF(iter)
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: no installed binary matches id '%s' version '%s'",
                gobj_yuno_role_plus_name(), id, version
            ),
            0,
            0,
            kw  // owned
        );
    }

    json_t *jn_todo = json_array();
    int idx; json_t *node;
    json_array_foreach(iter, idx, node) {
        json_array_append_new(jn_todo, json_pack("{s:s, s:s, s:s, s:s}",
            "id", kw_get_str(gobj, node, "id", "", 0),
            "version", kw_get_str(gobj, node, "version", "", 0),
            "binary", kw_get_str(gobj, node, "binary", "", 0),
            "recorded_sha256", kw_get_str(gobj, node, "sha256", "", 0)
        ));
    }
    JSON_DECREF(iter)
    json_int_t total = (json_int_t)json_array_size(jn_todo);

    if(!priv->check_binaries_buf) {
        priv->check_binaries_buf = gbmem_malloc(CHECK_BINARIES_CHUNK);
        if(!priv->check_binaries_buf) {
            JSON_DECREF(jn_todo)
            return msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("%s: no memory for a check of the binaries", gobj_yuno_role_plus_name()),
                0,
                0,
                kw  // owned
            );
        }
    }

    char started_at[90];
    current_timestamp(started_at, sizeof(started_at));
    JSON_DECREF(priv->check_binaries_job)
    priv->check_binaries_job = json_pack("{s:s, s:s, s:s, s:I, s:I, s:I, s:o, s:o}",
        "state", "running",
        "started_at", started_at,
        "ended_at", "",
        "total", total,
        "done", (json_int_t)0,
        "bytes", (json_int_t)0,
        "todo", jn_todo,
        "results", json_array()
    );
    priv->check_binaries_fd = -1;
    gobj_post_event(gobj, EV_HASH_BINARY, json_object(), gobj);

    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: a check of %d binaries started: check-binaries-status says how it goes",
            gobj_yuno_role_plus_name(), (int)total
        ),
        0,
        json_pack("{s:s, s:I}", "state", "running", "total", total),
        kw  // owned
    );
}

/***************************************************************************
 *  The last job of check-binaries: its state, its progress and the result of
 *  each binary hashed, with the counts of a summary
 ***************************************************************************/
PRIVATE json_t *cmd_check_binaries_status(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *job = priv->check_binaries_job;
    if(!job) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: no check of the binaries since the agent started", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    json_int_t n_equal = 0;
    json_int_t n_differ = 0;
    json_int_t n_not_recorded = 0;
    json_int_t n_errors = 0;
    json_t *jn_results = json_object_get(job, "results");
    int idx; json_t *jn_result;
    json_array_foreach(jn_results, idx, jn_result) {
        const char *note = json_string_value(json_object_get(jn_result, "note"));
        if(json_is_true(json_object_get(jn_result, "equal"))) {
            n_equal++;
        } else if(note && strcmp(note, "not recorded")==0) {
            n_not_recorded++;
        } else if(!empty_string(note)) {
            n_errors++;
        } else {
            n_differ++;
        }
    }
    const char *state = kw_get_str(gobj, job, "state", "", 0);
    json_int_t total = kw_get_int(gobj, job, "total", 0, 0);
    BOOL all_equal = strcmp(state, "done")==0 && n_equal == total;

    json_t *jn_data = json_pack("{s:s, s:s, s:s, s:I, s:I, s:I, s:b, s:{s:I, s:I, s:I, s:I}, s:O}",
        "state", state,
        "started_at", kw_get_str(gobj, job, "started_at", "", 0),
        "ended_at", kw_get_str(gobj, job, "ended_at", "", 0),
        "total", total,
        "done", (json_int_t)json_array_size(jn_results),
        "bytes", kw_get_int(gobj, job, "bytes", 0, 0),
        "all_equal", all_equal,
        "counts",
            "equal", n_equal,
            "differ", n_differ,
            "not recorded", n_not_recorded,
            "errors", n_errors,
        "results", jn_results
    );

    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: check of the binaries %s: %d of %d hashed, %s",
            gobj_yuno_role_plus_name(),
            state,
            (int)json_array_size(jn_results),
            (int)total,
            all_equal? "all equal" : (strcmp(state, "done")==0? "NOT all equal" : "not ended")
        ),
        0,
        jn_data, // owned
        kw  // owned
    );
}

/***************************************************************************
 *  The result of the binary being hashed, and the next one
 ***************************************************************************/
PRIVATE void add_check_binaries_result(
    hgobj gobj,
    json_t *item,
    const char *disk_sha256,
    const char *error
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *recorded = kw_get_str(gobj, item, "recorded_sha256", "", 0);
    BOOL equal = FALSE;
    const char *note = "";
    if(!empty_string(error)) {
        note = error;
    } else if(empty_string(recorded)) {
        note = "not recorded";
    } else {
        equal = strcmp(recorded, disk_sha256)==0;
    }
    json_array_append_new(
        json_object_get(priv->check_binaries_job, "results"),
        json_pack("{s:s, s:s, s:s, s:s, s:s, s:b, s:s}",
            "id", kw_get_str(gobj, item, "id", "", 0),
            "version", kw_get_str(gobj, item, "version", "", 0),
            "binary", kw_get_str(gobj, item, "binary", "", 0),
            "recorded_sha256", recorded,
            "disk_sha256", disk_sha256?disk_sha256:"",
            "equal", equal,
            "note", note
        )
    );
}

/***************************************************************************
 *  The job ends: done, or stopped
 ***************************************************************************/
PRIVATE void end_check_binaries(hgobj gobj, const char *state)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->check_binaries_fd >= 0) {
        close(priv->check_binaries_fd);
        priv->check_binaries_fd = -1;
    }
    GBMEM_FREE(priv->check_binaries_buf);
    if(priv->check_binaries_job) {
        char ended_at[90];
        current_timestamp(ended_at, sizeof(ended_at));
        json_object_set_new(priv->check_binaries_job, "state", json_string(state));
        json_object_set_new(priv->check_binaries_job, "ended_at", json_string(ended_at));
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_binaries_instances(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char *resource = "binaries";

    /*
     *  Get a iter of matched resources
     */
    json_t *jn_data = gobj_list_instances(
        priv->resource,
        resource,
        "",
        json_incref(kw), // filter
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );

    add_binary_file_time(jn_data);

    /*
     *  Inform
     */
    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: %s", gobj_yuno_role_plus_name(), cmd),
        tranger2_list_topic_desc_cols(gobj_read_pointer_attr(priv->resource, "tranger"), resource),
        jn_data, // owned
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_configs_instances(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char *resource = "configurations";

    /*
     *  Get a iter of matched resources
     */
    json_t *jn_data = gobj_list_instances(
        priv->resource,
        resource,
        "",
        json_incref(kw), // filter
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );

    /*
     *  Inform
     */
    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: %s", gobj_yuno_role_plus_name(), cmd),
        tranger2_list_topic_desc_cols(gobj_read_pointer_attr(priv->resource, "tranger"), resource),
        jn_data, // owned
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_public_services_instances(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char *resource = "public_services";

    /*
     *  Get a iter of matched resources
     */
    json_t *jn_data = gobj_list_instances(
        priv->resource,
        resource,
        "",
        json_incref(kw), // filter
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );

    /*
     *  Inform
     */
    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: %s", gobj_yuno_role_plus_name(), cmd),
        tranger2_list_topic_desc_cols(gobj_read_pointer_attr(priv->resource, "tranger"), resource),
        jn_data, // owned
        kw  // owned
    );
}

/***************************************************************************
 *  The rows of list-listening-ports
 ***************************************************************************/
static const json_desc_t listening_ports_desc[] = {
// Name             Type        Defaults    Fillspace
{"yuno_id",         "string",   "",         "10"},
{"realm_id",        "string",   "",         "28"},
{"yuno_role",       "string",   "",         "16"},
{"yuno_name",       "string",   "",         "14"},
{"pid",             "integer",  "0",        "8"},
{"process",         "string",   "",         "16"},
{"proto",           "string",   "",         "6"},
{"ip",              "string",   "",         "16"},
{"port",            "integer",  "0",        "6"},
{"service",         "string",   "",         "16"},
{0}
};

/***************************************************************************
 *  The name of the process `pid` (its comm), or "" when it is gone.
 ***************************************************************************/
PRIVATE void process_name_of_pid(pid_t pid, char *bf, size_t bfsize)
{
    bf[0] = 0;
    char spid[32];
    snprintf(spid, sizeof(spid), "%d", (int)pid);
    char path[PATH_MAX];
    if(!build_path(path, sizeof(path), "/proc", spid, "comm", NULL)) {
        return; // Error already logged
    }
    FILE *file = fopen(path, "r");
    if(!file) {
        return; // gone meanwhile
    }
    if(fgets(bf, (int)bfsize, file)) {
        bf[strcspn(bf, "\n")] = 0;
    }
    fclose(file);
}

/***************************************************************************
 *  A row of list-listening-ports
 ***************************************************************************/
PRIVATE json_t *listening_port_row(
    json_t *jn_socket,          // not owned, {proto, ip, port}
    json_t *yuno,               // not owned, NULL: no yuno holds it
    pid_t pid,                  // 0: the owner cannot be read
    json_t *jn_services_by_port // not owned, port -> service
)
{
    char process[64] = "";
    if(pid > 0) {
        process_name_of_pid(pid, process, sizeof(process));
    }
    json_int_t port = json_integer_value(json_object_get(jn_socket, "port"));
    char key[16];
    snprintf(key, sizeof(key), "%d", (int)port);
    const char *service = json_string_value(json_object_get(jn_services_by_port, key));

    return json_pack("{s:s, s:s, s:s, s:s, s:I, s:s, s:O, s:O, s:I, s:s}",
        "yuno_id", yuno? kw_get_str(0, yuno, "id", "", 0) : "",
        "realm_id", yuno? kw_get_str(0, yuno, "realm_id`0", "", 0) : "",
        "yuno_role", yuno? kw_get_str(0, yuno, "yuno_role", "", 0) : "",
        "yuno_name", yuno? kw_get_str(0, yuno, "yuno_name", "", 0) : "",
        "pid", (json_int_t)pid,
        "process", process,
        "proto", json_object_get(jn_socket, "proto"),
        "ip", json_object_get(jn_socket, "ip"),
        "port", port,
        "service", service? service : ""
    );
}

/***************************************************************************
 *  The sockets that the running yunos listen on, read from /proc: one row
 *  for each, with the public service whose port it is. With all=1, also
 *  the listening sockets of the node that no yuno holds, with pid 0 when
 *  their owner cannot be read (another user). For a tool that plans the
 *  ports of a node and compares its plan with the node.
 ***************************************************************************/
PRIVATE json_t *cmd_list_listening_ports(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *realm_id = kw_get_str(gobj, kw, "realm_id", "", 0);
    const char *yuno_role = kw_get_str(gobj, kw, "yuno_role", "", 0);
    const char *yuno_name = kw_get_str(gobj, kw, "yuno_name", "", 0);
    BOOL all = kw_get_bool(gobj, kw, "all", 0, 0);

    json_t *jn_sockets = node_listening_sockets(gobj);
    if(!jn_sockets) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: cannot read the listening sockets of the node (see the log)",
                gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  The public services, by port
     */
    json_t *jn_services_by_port = json_object();
    json_t *jn_services = gobj_list_instances(
        priv->resource,
        "public_services",
        "",
        json_object(),  // filter: every service of the node
        json_pack("{s:b}", "only_id", 1),
        gobj
    );
    int idx; json_t *jn_service;
    json_array_foreach(jn_services, idx, jn_service) {
        char key[16];
        snprintf(key, sizeof(key), "%d", (int)kw_get_int(gobj, jn_service, "port", 0, 0));
        json_object_set_new(jn_services_by_port, key,
            json_string(kw_get_str(gobj, jn_service, "service", "", 0))
        );
    }
    JSON_DECREF(jn_services)

    /*
     *  The yunos: the id as the filter of the treedb, the rest here
     */
    json_t *jn_filter = json_object();
    const char *id = kw_get_str(gobj, kw, "id", "", 0);
    if(!empty_string(id)) {
        json_object_set_new(jn_filter, "id", json_string(id));
    }
    json_t *iter = gobj_list_nodes(
        priv->resource,
        "yunos",
        jn_filter,
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );

    json_t *jn_data = json_array();
    json_t *jn_taken = json_object();   // the inodes said, so a socket is one row
    json_t *yuno;
    json_array_foreach(iter, idx, yuno) {
        if(!empty_string(realm_id) &&
                strcmp(kw_get_str(gobj, yuno, "realm_id`0", "", 0), realm_id)!=0) {
            continue;
        }
        if(!empty_string(yuno_role) && strcmp(kw_get_str(gobj, yuno, "yuno_role", "", 0), yuno_role)!=0) {
            continue;
        }
        if(!empty_string(yuno_name) && strcmp(kw_get_str(gobj, yuno, "yuno_name", "", 0), yuno_name)!=0) {
            continue;
        }
        json_t *jn_pids = find_living_yuno_pids(gobj, yuno);  // NULL is logged
        int ip_; json_t *jn_pid;
        json_array_foreach(jn_pids, ip_, jn_pid) {
            pid_t pid = (pid_t)json_integer_value(jn_pid);
            json_t *jn_inodes = socket_inodes_of_pid(pid);
            int ii; json_t *jn_inode;
            json_array_foreach(jn_inodes, ii, jn_inode) {
                const char *inode = json_string_value(jn_inode);
                json_t *jn_socket = json_object_get(jn_sockets, inode);
                if(!jn_socket || json_object_get(jn_taken, inode)) {
                    continue;
                }
                json_object_set_new(jn_taken, inode, json_true());
                json_array_append_new(jn_data,
                    listening_port_row(jn_socket, yuno, pid, jn_services_by_port)
                );
            }
            JSON_DECREF(jn_inodes)
        }
        JSON_DECREF(jn_pids)
    }
    JSON_DECREF(iter)

    /*
     *  all=1: the other listening sockets of the node, with their owner
     *  when its fds can be read
     */
    if(all) {
        json_t *jn_owner = json_object();   // inode -> pid
        DIR *dir = opendir("/proc");
        if(dir) {
            struct dirent *de;
            while((de = readdir(dir)) != NULL) {
                if(!all_numbers(de->d_name)) {
                    continue;
                }
                pid_t pid = (pid_t)atoi(de->d_name);
                json_t *jn_inodes = socket_inodes_of_pid(pid);
                int ii; json_t *jn_inode;
                json_array_foreach(jn_inodes, ii, jn_inode) {
                    const char *inode = json_string_value(jn_inode);
                    if(json_object_get(jn_sockets, inode) && !json_object_get(jn_owner, inode)) {
                        json_object_set_new(jn_owner, inode, json_integer(pid));
                    }
                }
                JSON_DECREF(jn_inodes)
            }
            closedir(dir);
        } else {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot read /proc: the owners of the sockets are not said",
                "errno",        "%d", errno,
                "serrno",       "%s", strerror(errno),
                NULL
            );
        }

        const char *inode; json_t *jn_socket;
        json_object_foreach(jn_sockets, inode, jn_socket) {
            if(json_object_get(jn_taken, inode)) {
                continue;
            }
            pid_t pid = (pid_t)json_integer_value(json_object_get(jn_owner, inode));
            json_array_append_new(jn_data,
                listening_port_row(jn_socket, NULL, pid, jn_services_by_port)
            );
        }
        JSON_DECREF(jn_owner)
    }

    JSON_DECREF(jn_taken)
    JSON_DECREF(jn_services_by_port)
    JSON_DECREF(jn_sockets)

    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: %d listening sockets", gobj_yuno_role_plus_name(), (int)json_array_size(jn_data)),
        json_desc_to_schema(listening_ports_desc),
        jn_data, // owned
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_list_consoles(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*----------------------------------------*
     *  Check AUTHZS
     *----------------------------------------*/
    const char *permission = "list-consoles";
    if(!gobj_user_has_authz(gobj, permission, kw_incref(kw), src)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: No permission to '%s' in service '%s'",
                gobj_yuno_role_plus_name(), permission, gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }

    /*----------------------------------------*
     *  List consoles
     *----------------------------------------*/
    int result = 0;
    json_t *jn_data = json_object();

    const char *name; json_t *jn_console;
    json_object_foreach(priv->list_consoles, name, jn_console) {
        json_t *jn_dup_console = json_deep_copy(jn_console);
        json_object_set_new(jn_data, name, jn_dup_console);

        json_t *jn_routes = kw_get_dict(gobj, jn_dup_console, "routes", 0, KW_REQUIRED);
        json_t *jn_gobjs = kw_get_dict(gobj, jn_dup_console, "gobjs", json_object(), KW_CREATE);

        const char *route_name; json_t *jn_route;
        json_object_foreach(jn_routes, route_name, jn_route) {
            const char *route_service = kw_get_str(gobj, jn_route, "route_service", "", KW_REQUIRED);
            const char *route_child = kw_get_str(gobj, jn_route,  "route_child", "", KW_REQUIRED);
            hgobj gobj_route_service = gobj_find_service(route_service, TRUE);
            if(gobj_route_service) {
                hgobj gobj_input_gate = gobj_child_by_name(gobj_route_service, route_child);
                if(!gobj_input_gate) {
                    gobj_log_error(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_INTERNAL,
                        "msg",          "%s", "no route child found",
                        "service",      "%s", route_service,
                        "child",        "%s", route_child,
                        NULL
                    );
                    json_object_set_new(jn_gobjs, route_name, json_string("ERROR route_child not found"));
                    result = -1;
                    continue;
                }
                json_t *jn_consoles = gobj_kw_get_user_data(gobj_input_gate, "consoles", 0, 0);
                json_object_set_new(jn_gobjs, route_name, json_deep_copy(jn_consoles));
            } else {
                json_object_set_new(jn_gobjs, route_name, json_string("ERROR route_service not found"));
                result = -1;
            }
        }
    }

    /*
     *  Inform
     */
    return msg_iev_build_response(
        gobj,
        result,
        json_sprintf("%s: ==> List consoles of agent: '%s'",
            gobj_yuno_role_plus_name(), node_uuid()),
        0,
        jn_data, // owned
        kw  // owned
    );
}

/***************************************************************************
 *  The dict named `key` in `dict`. A console (or a route) is named by the
 *  user: the name is a KEY, as it is written (json_object_set), never a
 *  path -- read as one, a name holding the delimiter was not found, or
 *  found a field of another console.
 ***************************************************************************/
PRIVATE json_t *named_dict(hgobj gobj, json_t *dict, const char *key, BOOL required)
{
    json_t *jn = json_object_get(dict, key);
    if(json_is_object(jn)) {
        return jn;
    }
    if(required) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "named dict not found",
            "key",          "%s", key,
            NULL
        );
    }
    return NULL;
}

/***************************************************************************
 *  Take the dict named `key` out of `dict`: yours, NULL if not there.
 ***************************************************************************/
PRIVATE json_t *named_dict_take(json_t *dict, const char *key)
{
    json_t *jn = json_object_get(dict, key);
    if(!json_is_object(jn)) {
        return NULL;
    }
    json_incref(jn);
    json_object_del(dict, key);
    return jn;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_open_console(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*----------------------------------------*
     *  Check AUTHZS
     *----------------------------------------*/
    const char *permission = "open-console";
    if(!gobj_user_has_authz(gobj, permission, kw_incref(kw), src)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: No permission to '%s' in service '%s'",
                gobj_yuno_role_plus_name(), permission, gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }

    /*----------------------------------------*
     *  Open console
     *----------------------------------------*/
    const char *name = kw_get_str(gobj, kw, "name", "", 0);
    const char *process = kw_get_str(gobj, kw, "process", "bash", 0);
    const char *cwd = kw_get_str(gobj, kw, "cwd", "/home/yuneta", 0);
    int cx = kw_get_int(gobj, kw, "cx", 80, KW_WILD_NUMBER);
    int cy = kw_get_int(gobj, kw, "cy", 24, KW_WILD_NUMBER);

    if(empty_string(name)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What console name?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    if(empty_string(process)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What process?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  Get a iter of matched resources
     */
    hgobj gobj_console = 0;

    if(!kw_has_key(priv->list_consoles, name)) {
        /*
         *  New console
         */
        if(kw_size(priv->list_consoles) >= gobj_read_integer_attr(gobj, "max_consoles")) {
            return msg_iev_build_response(
                gobj,
                -1,
                json_sprintf(
                    "%s: Too much opened consoles: %d",
                    gobj_yuno_role_plus_name(),
                    (int)kw_size(priv->list_consoles)
                ),
                0,
                0,
                kw  // owned
            );
        }

        /*
         *  Create pseudoterminal
         */
        json_t *kw_pty = json_pack("{s:s, s:s, s:i, s:i}",
            "process", process,
            "cwd", cwd,
            "cols", cx,
            "rows", cy
        );
        gobj_console = gobj_create_service(name, C_PTY, kw_pty, gobj);
        if(!gobj_console) {
            return msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("%s: Cannot open console: '%s'", gobj_yuno_role_plus_name(), name),
                0,
                0,
                kw  // owned
            );
        }
        gobj_set_volatil(gobj_console, TRUE);

        /*
         *  Save console: it is the console of the route that opens it, and
         *  it closes when that route leaves (delete_consoles_on_disconnection())
         */
        char opener[NAME_MAX];
        json_t *jn_console = json_pack("{s:s, s:s, s:{}}",
            "process", process,
            "opener", console_route_name(src, opener, sizeof(opener)),
            "routes"
        );

        add_console_route(gobj, name, jn_console, src, kw);

        json_object_set(priv->list_consoles, name, jn_console); // save in local list

        json_decref(jn_console);

        gobj_start(gobj_console);

    } else {
        /*
         *  Console already exists
         */
        json_t *jn_console = named_dict(gobj, priv->list_consoles, name, TRUE);
        gobj_console = gobj_find_service(name, FALSE);
        if(!gobj_console) {
            return msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("%s: Console gobj not found: '%s'",
                    gobj_yuno_role_plus_name(), name),
                0,
                0,
                kw  // owned
            );
        }
        int ret = add_console_route(gobj, name, jn_console, src, kw);
        if(ret < 0 && ret != -2) {
            // -2 is not an error: same channel re-opening its console
            // (browser refresh), the route metadata was refreshed.
            return msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("%s: Error opening console: '%s'",
                    gobj_yuno_role_plus_name(), name),
                0,
                0,
                kw  // owned
            );
        }

        /*
         *  Re-attach: the live PTY published EV_TTY_OPEN at start only,
         *  replay it to the requester so its console leaves "Connecting…".
         */
        char route_name[NAME_MAX];
        console_route_name(src, route_name, sizeof(route_name));
        json_t *jn_routes = kw_get_dict(gobj, jn_console, "routes", 0, KW_REQUIRED);
        json_t *jn_route = named_dict(gobj, jn_routes, route_name, TRUE);
        if(jn_route) {
            // Same shape as C_PTY's EV_TTY_OPEN publish (minus fd/slave_name)
            json_t *jn_data = json_pack("{s:s, s:s, s:s, s:s, s:i, s:i}",
                "name", name,
                "process", kw_get_str(gobj, jn_console, "process", "", KW_REQUIRED),
                "uuid", node_uuid(),
                "cwd", gobj_read_str_attr(gobj_console, "cwd"),
                "rows", (int)gobj_read_integer_attr(gobj_console, "rows"),
                "cols", (int)gobj_read_integer_attr(gobj_console, "cols")
            );
            gobj_send_event(
                src,
                EV_TTY_OPEN,
                msg_iev_build_response(gobj,
                    0,  // result
                    0,  // comment
                    0,  // schema
                    jn_data,  // owned
                    kw_incref(jn_route)  // owned
                ),
                gobj
            );
        }
    }

    /*
     *  Inform
     */
    return msg_iev_build_response(
        gobj,
        0,
        0,
        0,
        json_sprintf("%s: Console opened: '%s'", gobj_yuno_role_plus_name(), name),  // owned
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_close_console(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*----------------------------------------*
     *  Check AUTHZS
     *----------------------------------------*/
    const char *permission = "close-console";
    if(!gobj_user_has_authz(gobj, permission, kw_incref(kw), src)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: No permission to '%s' in service '%s'",
                gobj_yuno_role_plus_name(), permission, gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }


    /*----------------------------------------*
     *  Close console
     *----------------------------------------*/
    const char *name = kw_get_str(gobj, kw, "name", "", 0);
    // BOOL force = kw_get_bool(gobj, kw, "force", 0, KW_WILD_NUMBER);

    if(empty_string(name)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What console name?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    json_t *jn_console = named_dict(gobj, priv->list_consoles, name, FALSE);
    if(!jn_console) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Console not found: '%s'", gobj_yuno_role_plus_name(), name),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  Delete console or route
     */
    int ret = 0;
    hgobj gobj_console = gobj_find_service(name, TRUE);
    if(gobj_console) {
        ret = gobj_stop(gobj_console); // volatil, auto-destroy
    } else {
        ret = -1;
    }

    /*
     *  Inform
     */
    return msg_iev_build_response(
        gobj,
        ret,
        json_sprintf("%s: Console closed: '%s'", gobj_yuno_role_plus_name(), name),
        0,
        0, // owned
        kw  // owned
    );
}

/***************************************************************************
 *  Command: cert-sync-now
 *  Trigger a cert-sync tick immediately (admin override).
 ***************************************************************************/
PRIVATE json_t *cmd_cert_sync_now(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    int changed = cert_sync_tick(gobj);
    json_t *resp = build_command_response(
        gobj,
        0,
        json_sprintf("%s: cert-sync tick done: %s",
            gobj_yuno_role_plus_name(),
            priv->cert_sync_enabled?
                gobj_read_str_attr(gobj, "cert_sync_last_result"):
                "nothing done, cert_sync_enabled is 0"),
        0,
        json_pack("{s:s, s:i, s:s}",
            "result",   gobj_read_str_attr(gobj, "cert_sync_last_result"),
            "changed",  changed,
            "store_dir", gobj_read_str_attr(gobj, "cert_sync_store_dir")
        )
    );
    KW_DECREF(kw)
    return resp;
}

/***************************************************************************
 *  Command: cert-sync-status
 *  Show current cert-sync state: interval, last check, last action, etc.
 ***************************************************************************/
PRIVATE json_t *cmd_cert_sync_status(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /* Read /var/lib/yuneta/last-deploy-hook-run if present (set by the
     * letsencrypt deploy hook). A missing/stale value is a strong hint
     * that the hook is failing.
     */
    json_int_t hook_last_run = 0;
    FILE *f = fopen("/var/lib/yuneta/last-deploy-hook-run", "r");
    if(f) {
        long long v = 0;
        if(fscanf(f, "%lld", &v) == 1) {
            hook_last_run = (json_int_t)v;
        }
        fclose(f);
    }

    json_t *data = json_pack("{s:b, s:I, s:s, s:s, s:I, s:I, s:s, s:I, s:I, s:I}",
        "enabled",           priv->cert_sync_enabled,
        "interval_sec",      (json_int_t)priv->cert_sync_interval_sec,
        "store_dir",         gobj_read_str_attr(gobj, "cert_sync_store_dir"),
        "copy_cmd",          gobj_read_str_attr(gobj, "cert_sync_copy_cmd"),
        "last_check",        gobj_read_integer_attr(gobj, "cert_sync_last_check"),
        "last_action",       gobj_read_integer_attr(gobj, "cert_sync_last_action"),
        "last_result",       gobj_read_str_attr(gobj, "cert_sync_last_result"),
        "failures",          gobj_read_integer_attr(gobj, "cert_sync_failures"),
        "busy_ticks",        priv->cert_sync_busy_ticks,
        "deploy_hook_last_run", hook_last_run
    );

    json_t *resp = build_command_response(gobj, 0, 0, 0, data);
    KW_DECREF(kw)
    return resp;
}

/***************************************************************************
 *  The columns of info-certs shown in a table. The rows carry more (see
 *  node_certs.h): path, dns_names, subject, not_before, not_after, serial,
 *  spki_sha256, self_signed, key_path, chain_path, mtime, error.
 ***************************************************************************/
static const json_desc_t info_certs_desc[] = {
// Name             Type        Defaults    Fillspace
{"store",           "string",   "",         "7"},
{"name",            "string",   "",         "30"},
{"status",          "string",   "",         "15"},
{"days_remaining",  "integer",  "0",        "5"},
{"expires",         "string",   "",         "12"},
{"cn",              "string",   "",         "24"},
{"issuer",          "string",   "",         "24"},
{"key",             "string",   "",         "10"},
{"chain",           "boolean",  "0",        "5"},
{"certs_in_file",   "integer",  "0",        "4"},
{"used_by",         "json",     "",         "24"},
{0}
};

/***************************************************************************
 *  The certificates of the node with their users: the rows of info-certs.
 *  The directories and the files of the web server not read go to
 *  `jn_unread` (said by the caller). NULL when a path is too long (logged).
 ***************************************************************************/
PRIVATE json_t *build_certs_inventory(hgobj gobj, json_int_t warn_days, json_t *jn_unread)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    time_t now = time(NULL);

    const char *store_dir = gobj_read_str_attr(gobj, "cert_sync_store_dir");
    const char *agent_dir = gobj_read_str_attr(gobj, "agent_certs_dir");
    char store_key_dir[PATH_MAX];
    if(!build_path(store_key_dir, sizeof(store_key_dir), store_dir, "private", NULL)) {
        return NULL;    // Error already logged
    }

    struct {
        const char *store;
        const char *dir;
        const char *key_dir;
    } stores[] = {
        {"node",    store_dir,  store_key_dir},
        {"agent",   agent_dir,  agent_dir},
    };

    json_t *jn_data = json_array();
    for(size_t i = 0; i < ARRAY_SIZE(stores); i++) {
        char why[256] = "";
        json_t *jn_rows = certs_of_dir(
            gobj,
            stores[i].store,
            stores[i].dir,
            stores[i].key_dir,
            now,
            warn_days,
            why,
            sizeof(why)
        );
        if(!jn_rows) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "info-certs: cannot read a directory of certificates",
                "dir",          "%s", stores[i].dir,
                "error",        "%s", why,
                NULL
            );
            json_array_append_new(jn_unread, json_sprintf("%s (%s)", stores[i].dir, why));
            continue;
        }
        json_array_extend(jn_data, jn_rows);
        json_decref(jn_rows);
    }

    /*
     *  Who names each one: this agent, the enabled yunos and the web
     *  server. A certificate that one of them names and that is not on
     *  disk gets a row `missing`.
     */
    add_cert_users(jn_data, yuneta_json_config(), "agent");
    for(size_t i = 0; i < ARRAY_SIZE(stores); i++) {
        add_missing_certs(jn_data, yuneta_json_config(), "agent", stores[i].store, stores[i].dir);
    }

    json_t *iter = gobj_list_nodes(
        priv->resource,
        "yunos",
        json_object(),  // filter: every yuno
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        gobj
    );
    size_t idx;
    json_t *yuno;
    json_array_foreach(iter, idx, yuno) {
        if(kw_get_bool(gobj, yuno, "yuno_disabled", 0, 0)) {
            continue;
        }
        json_t *hs_config = get_yuno_config(gobj, yuno, TRUE);
        if(!hs_config) {
            continue;   // a yuno with no configuration names no certificate
        }
        char user[NAME_MAX];
        snprintf(user, sizeof(user), "%s^%s",
            kw_get_str(gobj, yuno, "yuno_role", "", 0),
            kw_get_str(gobj, yuno, "yuno_name", "", 0)
        );
        add_cert_users(jn_data, SDATA_GET_JSON(hs_config, "zcontent"), user);
        for(size_t i = 0; i < ARRAY_SIZE(stores); i++) {
            add_missing_certs(jn_data, SDATA_GET_JSON(hs_config, "zcontent"), user,
                stores[i].store, stores[i].dir);
        }
        json_decref(hs_config);
    }
    JSON_DECREF(iter)

    json_t *jn_confs = read_webserver_confs(gobj, jn_unread);   // empty: a node with no web server
    size_t ic;
    json_t *jn_conf;
    json_array_foreach(jn_confs, ic, jn_conf) {
        const char *error = kw_get_str(gobj, jn_conf, "error", "", 0);
        if(!empty_string(error)) {
            json_array_append_new(jn_unread, json_sprintf("%s (%s)",
                kw_get_str(gobj, jn_conf, "path", "", 0), error));
        }
    }
    char conf_dir[PATH_MAX];
    if(json_array_size(jn_confs) > 0 &&
            build_path(conf_dir, sizeof(conf_dir), gobj_read_str_attr(gobj, "webserver_dir"), "conf", NULL)) {
        json_t *jn_paths = webserver_cert_paths(jn_confs, conf_dir, store_dir);
        add_cert_users(jn_data, jn_paths, "webserver");
        for(size_t i = 0; i < ARRAY_SIZE(stores); i++) {
            add_missing_certs(jn_data, jn_paths, "webserver", stores[i].store, stores[i].dir);
        }
        JSON_DECREF(jn_paths)
    }
    JSON_DECREF(jn_confs)

    return jn_data;
}

/***************************************************************************
 *  Command: info-certs
 *  The certificates of the node: those of the store that the yunos read
 *  (cert_sync_store_dir, their keys in private/) and the agents' own
 *  (agent_certs_dir, their keys beside them). /etc/letsencrypt is root's
 *  and is not read: the store holds its copies. used_by names this agent,
 *  the enabled yunos and the web server; agent22 is not seen.
 ***************************************************************************/
PRIVATE json_t *cmd_info_certs(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    json_int_t warn_days = kw_get_int(gobj, kw, "warn_days", 21, 0);
    if(warn_days < 0) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: warn_days must be 0 or more", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    json_t *jn_unread = json_array();   // the directories not read, said in the comment
    json_t *jn_data = build_certs_inventory(gobj, warn_days, jn_unread);
    if(!jn_data) {
        JSON_DECREF(jn_unread)
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: a path of the certificates is too long", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    size_t idx;

    /*
     *  The comment: what needs a look
     */
    int n_expired = 0;
    int n_expiring = 0;
    int n_other = 0;    // not-yet-valid, unreadable, invalid, or a key that is not the one
    json_t *row;
    json_array_foreach(jn_data, idx, row) {
        const char *status = kw_get_str(gobj, row, "status", "", 0);
        const char *key = kw_get_str(gobj, row, "key", "", 0);
        if(strcmp(status, "expired") == 0) {
            n_expired++;
        } else if(strcmp(status, "expiring") == 0) {
            n_expiring++;
        } else if(strcmp(status, "valid") != 0) {
            n_other++;  // not-yet-valid, unreadable, invalid, missing
        } else if(strcmp(key, "mismatch") == 0 || strcmp(key, "unreadable") == 0) {
            n_other++;
        }
    }

    json_t *jn_comment = json_sprintf(
        "%s: %d certificates: %d expired, %d expiring (fewer than %d days), %d to look at",
        gobj_yuno_role_plus_name(),
        (int)json_array_size(jn_data),
        n_expired,
        n_expiring,
        (int)warn_days,
        n_other
    );
    if(json_array_size(jn_unread) > 0) {
        char *unread = json2uglystr(jn_unread);
        json_t *jn_full = json_sprintf("%s. Not read: %s", json_string_value(jn_comment), unread);
        GBMEM_FREE(unread);
        JSON_DECREF(jn_comment)
        jn_comment = jn_full;
    }
    JSON_DECREF(jn_unread)

    return msg_iev_build_response(
        gobj,
        0,
        jn_comment,
        json_desc_to_schema(info_certs_desc),
        jn_data, // owned
        kw  // owned
    );
}

/***************************************************************************
 *  The directories of the web server: its configuration and its pid file
 *  (the `pid` of nginx.conf, from the prefix, or logs/nginx.pid)
 ***************************************************************************/
PRIVATE int webserver_paths(
    hgobj gobj,
    char *conf_dir, size_t conf_dir_size,
    char *pid_file, size_t pid_file_size
)
{
    const char *dir = gobj_read_str_attr(gobj, "webserver_dir");
    if(!build_path(conf_dir, conf_dir_size, dir, "conf", NULL)) {
        return -1;  // Error already logged
    }
    char why[256];
    json_t *jn_confs = webserver_confs(gobj, conf_dir, why, sizeof(why));
    const char *pid = json_string_value(json_object_get(json_array_get(jn_confs, 0), "pid"));
    if(!empty_string(pid) && pid[0] == '/') {
        snprintf(pid_file, pid_file_size, "%s", pid);
    } else if(!build_path(pid_file, pid_file_size, dir, empty_string(pid)? "logs/nginx.pid" : pid, NULL)) {
        JSON_DECREF(jn_confs)
        return -1;  // Error already logged
    }
    JSON_DECREF(jn_confs)
    return 0;
}

/***************************************************************************
 *  The first line of the output of a command, trimmed
 ***************************************************************************/
PRIVATE void first_line_of(hgobj gobj, const char *command, char *bf, size_t bfsize)
{
    bf[0] = 0;
    gbuffer_t *gbuf = run_command_timeout(
        command,
        (int)gobj_read_integer_attr(gobj, "timeout_shell_command")
    );
    if(!gbuf) {
        return; // Error already logged
    }
    const char *p = gbuffer_cur_rd_pointer(gbuf);
    size_t len = gbuffer_leftbytes(gbuf);
    size_t n = 0;
    while(n < len && p[n] != '\n' && n < bfsize - 1) {
        bf[n] = p[n];
        n++;
    }
    bf[n] = 0;
    GBUFFER_DECREF(gbuf)
}

/***************************************************************************
 *  Command: webserver-status
 ***************************************************************************/
PRIVATE json_t *cmd_webserver_status(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    char conf_dir[PATH_MAX];
    char pid_file[PATH_MAX];
    if(webserver_paths(gobj, conf_dir, sizeof(conf_dir), pid_file, sizeof(pid_file)) < 0) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: the paths of the web server are too long", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    char binary[PATH_MAX];
    if(!build_path(binary, sizeof(binary), gobj_read_str_attr(gobj, "webserver_dir"), "sbin", "nginx", NULL)) {
        binary[0] = 0;  // Error already logged
    }

    char version[128] = "";
    if(access(binary, X_OK) == 0) {
        char command[PATH_MAX + 32];
        snprintf(command, sizeof(command), "'%s' -v 2>&1", binary);
        first_line_of(gobj, command, version, sizeof(version));
        const char *slash = strchr(version, '/');
        if(strncmp(version, "nginx version:", 14) == 0 && slash) {
            memmove(version, slash + 1, strlen(slash + 1) + 1);
        }
    }
    char unit[64] = "";
    first_line_of(gobj, "systemctl is-active yuneta-webserver 2>/dev/null", unit, sizeof(unit));

    json_t *jn_master = webserver_master(pid_file);
    json_t *jn_data = json_pack("{s:s, s:s, s:s, s:s, s:s, s:s, s:s}",
        "dir",          gobj_read_str_attr(gobj, "webserver_dir"),
        "binary",       binary,
        "conf_dir",     conf_dir,
        "pid_file",     pid_file,
        "version",      version,
        "unit",         unit,
        "runs_as",      kw_get_str(gobj, jn_master, "user", "", 0)
    );
    json_object_set_new(jn_data, "master", jn_master);

    json_int_t pid = kw_get_int(gobj, jn_master, "pid", 0, 0);
    return msg_iev_build_response(
        gobj,
        0,
        pid?
            json_sprintf("%s: nginx %s runs as %s (pid %d, %d workers), unit %s",
                gobj_yuno_role_plus_name(), version,
                kw_get_str(gobj, jn_master, "user", "?", 0), (int)pid,
                (int)kw_get_int(gobj, jn_master, "workers", 0, 0),
                empty_string(unit)? "unknown" : unit) :
            json_sprintf("%s: the web server does not run (no master in %s), unit %s",
                gobj_yuno_role_plus_name(), pid_file, empty_string(unit)? "unknown" : unit),
        0,
        jn_data, // owned
        kw  // owned
    );
}

/***************************************************************************
 *  The columns of list-webserver-confs shown in a table
 ***************************************************************************/
static const json_desc_t webserver_confs_desc[] = {
// Name                 Type        Defaults    Fillspace
{"name",                "string",   "",         "36"},
{"size",                "integer",  "0",        "7"},
{"server_names",        "json",     "",         "30"},
{"listens",             "json",     "",         "14"},
{"ssl_certificates",    "json",     "",         "30"},
{"roots",               "json",     "",         "24"},
{"error",               "string",   "",         "20"},
{0}
};

/***************************************************************************
 *  Command: list-webserver-confs
 ***************************************************************************/
PRIVATE json_t *cmd_list_webserver_confs(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    char conf_dir[PATH_MAX];
    if(!build_path(conf_dir, sizeof(conf_dir), gobj_read_str_attr(gobj, "webserver_dir"), "conf", NULL)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: the path of the configuration is too long", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    char why[256] = "";
    json_t *jn_confs = webserver_confs(gobj, conf_dir, why, sizeof(why));
    if(!jn_confs) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: cannot read %s: %s", gobj_yuno_role_plus_name(), conf_dir, why),
            0,
            0,
            kw  // owned
        );
    }
    int n_errors = 0;
    size_t idx;
    json_t *row;
    json_array_foreach(jn_confs, idx, row) {
        if(!empty_string(kw_get_str(gobj, row, "error", "", 0))) {
            n_errors++;
        }
    }
    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: %d configuration files in %s, %d not read",
            gobj_yuno_role_plus_name(), (int)json_array_size(jn_confs), conf_dir, n_errors),
        json_desc_to_schema(webserver_confs_desc),
        jn_confs, // owned
        kw  // owned
    );
}

#define WEBSERVER_PROGRAM       "/usr/libexec/yuneta/yuneta-webserver"
#define WEBSERVER_BACKUPS_KEEP  10
#define WEBSERVER_OUTPUT_MAX    4000

/***************************************************************************
 *  Run a command with sh and wait for its end, `timeout_ms` at most
 *  (0: no limit). Returns its exit code, and its output with both streams
 *  in `text` (yours, gbmem_free()), with no newline at its end. -1 and
 *  `text` NULL when it did not run, or was killed at its time (logged).
 *
 *  The echo keeps the shell as the parent of the command: the shell is a
 *  process of the agent, that the kill ends. A program of root (sudo)
 *  cannot be killed by the agent: it ends by itself, and nobody waits.
 ***************************************************************************/
PRIVATE int run_shell(const char *command, json_int_t timeout_ms, char **text)
{
    *text = NULL;
    char line[PATH_MAX*6 + 128];
    if(snprintf(line, sizeof(line), "%s 2>&1; echo \"__rc=$?\"", command) >= (int)sizeof(line)) {
        gobj_log_error(0, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Command too long, not run",
            "command",      "%.256s", command,
            NULL
        );
        return -1;
    }
    gbuffer_t *gbuf = run_command_timeout(line, (int)timeout_ms);
    if(!gbuf) {
        return -1;  // Error already logged
    }
    size_t len = gbuffer_leftbytes(gbuf);
    char *t = gbmem_malloc(len + 1);
    if(!t) {
        GBUFFER_DECREF(gbuf)
        return -1;  // Error already logged
    }
    memcpy(t, gbuffer_cur_rd_pointer(gbuf), len);
    t[len] = 0;
    GBUFFER_DECREF(gbuf)

    int rc = -1;
    char *mark = NULL;
    for(char *p = strstr(t, "__rc="); p; p = strstr(p + 1, "__rc=")) {
        mark = p;   // the last one: the output can hold the text too
    }
    if(mark) {
        rc = atoi(mark + 5);
        *mark = 0;
    }
    size_t n = strlen(t);
    while(n > 0 && (t[n-1] == '\n' || t[n-1] == '\r')) {
        t[--n] = 0;
    }
    *text = t;
    return rc;
}

/***************************************************************************
 *  run_shell() with the output cut to `out`, or the reason of no output
 ***************************************************************************/
PRIVATE int run_shell_ms(const char *command, json_int_t timeout_ms, char *out, size_t out_size)
{
    char *text;
    int rc = run_shell(command, timeout_ms, &text);
    snprintf(out, out_size, "%s", text? text : "the command did not run, or did not end in its time (see the log)");
    GBMEM_FREE(text)
    return rc;
}

PRIVATE int run_shell_rc(hgobj gobj, const char *command, char *out, size_t out_size)
{
    return run_shell_ms(command, gobj_read_integer_attr(gobj, "timeout_shell_command"), out, out_size);
}

/***************************************************************************
 *  rm -rf of a directory that the agent made. `path`: a quotable_path().
 *  What stays takes disk and nobody sees it, so a failure is logged
 ***************************************************************************/
PRIVATE int remove_tree(hgobj gobj, const char *path)
{
    char command[PATH_MAX + 32];
    char out[512];
    snprintf(command, sizeof(command), "rm -rf '%s'", path);
    int rc = run_shell_rc(gobj, command, out, sizeof(out));
    if(rc != 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "A directory of the agent is not removed whole",
            "path",         "%s", path,
            "rc",           "%d", rc,
            "output",       "%s", out,
            NULL
        );
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  A path of the web server that a command line of the shell can hold in
 *  single quotes
 ***************************************************************************/
PRIVATE BOOL quotable_path(const char *path)
{
    return path[0] == '/' && !strchr(path, '\'');
}

/***************************************************************************
 *  `nginx -t` of the configuration whose nginx.conf is `nginx_conf`, as the
 *  user of the agents, by the program of root of the package (the test
 *  binds the ports too: only it gives the capability). Returns the exit
 *  code of nginx, -1 when it did not run; the output in `out`.
 ***************************************************************************/
PRIVATE int test_webserver_conf(hgobj gobj, const char *nginx_conf, char *out, size_t out_size)
{
    if(access(WEBSERVER_PROGRAM, X_OK) != 0) {
        snprintf(out, out_size, "%s is not there: it comes with the package of 7.34.48 or later "
            "(a node that builds from source: packages/install-yuneta-root-programs.sh, as root)",
            WEBSERVER_PROGRAM);
        return -1;
    }
    if(!quotable_path(nginx_conf)) {
        snprintf(out, out_size, "%s", "a path that cannot be quoted");
        return -1;
    }
    char command[PATH_MAX + 128];
    snprintf(command, sizeof(command), "/usr/bin/sudo -n " WEBSERVER_PROGRAM " test-conf '%s'", nginx_conf);
    return run_shell_rc(gobj, command, out, out_size);
}

/***************************************************************************
 *  The user that the master of the web server runs as, when it runs and it
 *  is not the user of the agents: the agent changes the configuration only
 *  of a nginx of its own user (with root, the configuration is root)
 ***************************************************************************/
PRIVATE BOOL webserver_master_is_other(hgobj gobj, char *user, size_t user_size)
{
    char conf_dir[PATH_MAX];
    char pid_file[PATH_MAX];
    user[0] = 0;
    if(webserver_paths(gobj, conf_dir, sizeof(conf_dir), pid_file, sizeof(pid_file)) < 0) {
        snprintf(user, user_size, "%s", "?");
        return TRUE;    // Error already logged
    }
    json_t *jn_master = webserver_master(pid_file);
    json_int_t pid = kw_get_int(gobj, jn_master, "pid", 0, 0);
    json_int_t uid = kw_get_int(gobj, jn_master, "uid", -1, 0);
    snprintf(user, user_size, "%s", kw_get_str(gobj, jn_master, "user", "", 0));
    JSON_DECREF(jn_master)
    return pid > 0 && uid != (json_int_t)getuid();
}

/***************************************************************************
 *  The sha256 of a file, "" when it is not there; FALSE when it cannot be
 *  read (the reason in `why`)
 ***************************************************************************/
PRIVATE BOOL sha256_of_file(const char *path, char *hex, size_t hex_size, char *why, size_t why_size)
{
    hex[0] = 0;
    int fd = open(path, O_RDONLY|O_CLOEXEC|O_NONBLOCK);     // O_NONBLOCK: a FIFO does not hold it
    if(fd < 0) {
        if(errno == ENOENT) {
            return TRUE;
        }
        snprintf(why, why_size, "%s", strerror(errno));
        return FALSE;
    }
    struct stat st;
    if(fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        snprintf(why, why_size, "%s", "not a regular file");
        close(fd);
        return FALSE;
    }
    sha256_ctx_t ctx;
    sha256_init(&ctx);
    char bf[64*1024];
    ssize_t n;
    while((n = read(fd, bf, sizeof(bf))) != 0) {
        if(n < 0) {
            if(errno == EINTR) {
                continue;
            }
            snprintf(why, why_size, "%s", strerror(errno));
            close(fd);
            return FALSE;
        }
        sha256_update(&ctx, bf, (size_t)n);
    }
    close(fd);
    if(sha256_final_hex(&ctx, hex, hex_size) < 0) {
        snprintf(why, why_size, "%s", "cannot compute its sha256");
        return FALSE;
    }
    return TRUE;
}

/***************************************************************************
 *  A UTC stamp with milliseconds: 20261221T101500.123Z
 ***************************************************************************/
PRIVATE void utc_stamp(char *bf, size_t bfsize)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    struct tm tm;
    gmtime_r(&ts.tv_sec, &tm);
    char base[32];
    strftime(base, sizeof(base), "%Y%m%dT%H%M%S", &tm);
    snprintf(bf, bfsize, "%s.%03dZ", base, (int)(ts.tv_nsec / 1000000));
}

/***************************************************************************
 *  Change a configuration file of the web server: write `content` (NULL:
 *  delete the file), tested in a copy of the configuration, the old file
 *  kept, then reloaded. NODE_SEALING.md 5.6, the rules of a write.
 ***************************************************************************/
PRIVATE json_t *webserver_change(
    hgobj gobj,
    json_t *kw,                 // owned
    const char *cmd,
    const char *name,
    const char *content,        // NULL: delete
    size_t len,
    json_int_t confirm_within
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char why[512] = "";

    /*
     *  1. Only a nginx of the user of the agents
     */
    char user[64];
    if(webserver_master_is_other(gobj, user, sizeof(user))) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: %s: nginx runs as %s. The agent changes its configuration only when it runs "
                "as the user of the agents: move the vhosts to /yuneta/store/certs and restart it "
                "(files-outside-yuneta: The user of the web server)",
                gobj_yuno_role_plus_name(), cmd, empty_string(user)? "another user" : user),
            0, 0, kw);
    }

    /*
     *  2. The name, one change at a time, a file that is not a link, and
     *     the sha256 of the file as the caller read it
     */
    if(!webserver_conf_name_ok(name, why, sizeof(why))) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: %s: %s", gobj_yuno_role_plus_name(), cmd, why), 0, 0, kw);
    }
    if(!content && strcmp(name, "nginx.conf") == 0) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: %s: nginx.conf is not deleted", gobj_yuno_role_plus_name(), cmd), 0, 0, kw);
    }
    if(priv->webserver_pending) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: %s: a change of %s waits for its confirmation (confirm-webserver-conf)",
                gobj_yuno_role_plus_name(), cmd,
                kw_get_str(gobj, priv->webserver_pending, "name", "", 0)),
            0, 0, kw);
    }
    json_t *jn_sha = json_object_get(kw, "sha256");
    if(!json_is_string(jn_sha)) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: %s: what sha256? The one of the file as it was read (read-webserver-conf), "
                "sha256='' for a file that is not there", gobj_yuno_role_plus_name(), cmd),
            0, 0, kw);
    }

    const char *dir = gobj_read_str_attr(gobj, "webserver_dir");
    char conf_dir[PATH_MAX];
    char path[PATH_MAX];
    char backups_dir[PATH_MAX];
    if(!build_path(conf_dir, sizeof(conf_dir), dir, "conf", NULL) ||
            !build_path(path, sizeof(path), conf_dir, name, NULL) ||
            !build_path(backups_dir, sizeof(backups_dir), dir, "conf-backups", NULL)) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: %s: a path too long", gobj_yuno_role_plus_name(), cmd), 0, 0, kw);
    }
    struct stat st;
    if(lstat(path, &st) == 0 && !S_ISREG(st.st_mode)) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: %s: %s is not a regular file (a link?)", gobj_yuno_role_plus_name(), cmd, name),
            0, 0, kw);
    }
    char current_sha[SHA256_HEX_LEN + 1];
    if(!sha256_of_file(path, current_sha, sizeof(current_sha), why, sizeof(why))) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: %s: cannot read %s: %s", gobj_yuno_role_plus_name(), cmd, name, why), 0, 0, kw);
    }
    if(!content && empty_string(current_sha)) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: %s: %s is not there", gobj_yuno_role_plus_name(), cmd, name), 0, 0, kw);
    }
    if(strcmp(json_string_value(jn_sha), current_sha) != 0) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: %s: %s changed since it was read: its sha256 is now '%s'. Read it again",
                gobj_yuno_role_plus_name(), cmd, name, current_sha),
            0, 0, kw);
    }

    /*
     *  3. The test, in a copy of the whole configuration
     */
    char stamp[40];
    utc_stamp(stamp, sizeof(stamp));
    char cand_dir[PATH_MAX];
    char cand_conf[PATH_MAX];
    char cand_file[PATH_MAX];
    char cand_nginx_conf[PATH_MAX];
    char cand_name[64];
    snprintf(cand_name, sizeof(cand_name), ".candidate-%s", stamp);
    if(!build_path(cand_dir, sizeof(cand_dir), dir, cand_name, NULL) ||
            !build_path(cand_conf, sizeof(cand_conf), cand_dir, "conf", NULL) ||
            !build_path(cand_file, sizeof(cand_file), cand_conf, name, NULL) ||
            !build_path(cand_nginx_conf, sizeof(cand_nginx_conf), cand_conf, "nginx.conf", NULL) ||
            !quotable_path(cand_dir) || !quotable_path(conf_dir)) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: %s: a path too long, or with a quote", gobj_yuno_role_plus_name(), cmd), 0, 0, kw);
    }
    char command[PATH_MAX*3 + 64];
    char out[WEBSERVER_OUTPUT_MAX];
    if(snprintf(command, sizeof(command), "mkdir -p '%s' && cp -a '%s' '%s'",
            cand_dir, conf_dir, cand_conf) >= (int)sizeof(command)) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: %s: a path too long", gobj_yuno_role_plus_name(), cmd), 0, 0, kw);
    }
    if(run_shell_rc(gobj, command, out, sizeof(out)) != 0) {
        remove_tree(gobj, cand_dir);    // Error already logged
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: %s: cannot copy the configuration: %s", gobj_yuno_role_plus_name(), cmd, out),
            0, 0, kw);
    }
    int ret = 0;
    if(content) {
        char cand_confd[PATH_MAX];
        if(build_path(cand_confd, sizeof(cand_confd), cand_conf, "conf.d", NULL)) {
            mkdir(cand_confd, 0755);    // there already, mostly
        }
        ret = write_file_atomically(cand_file, content, len, why, sizeof(why));
    } else {
        ret = unlink(cand_file);
        if(ret != 0) {
            snprintf(why, sizeof(why), "%s", strerror(errno));
        }
    }
    int rc = -1;
    if(ret == 0) {
        rc = test_webserver_conf(gobj, cand_nginx_conf, out, sizeof(out));
    }
    remove_tree(gobj, cand_dir);    // Error already logged
    if(ret != 0) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: %s: cannot change the copy: %s", gobj_yuno_role_plus_name(), cmd, why), 0, 0, kw);
    }
    if(rc != 0) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: %s: the test of the configuration failed, nothing changed: %s",
                gobj_yuno_role_plus_name(), cmd, out),
            0, 0, kw);
    }

    /*
     *  4. The old file kept, the new one in place
     */
    char backup_path[PATH_MAX] = "";
    if(!empty_string(current_sha)) {
        size_t old_len = 0;
        char *old = read_file_content(gobj, path, &old_len, why, sizeof(why));
        char backup_name[NAME_MAX + 1];
        webserver_backup_name(name, stamp, backup_name, sizeof(backup_name));
        mkdir(backups_dir, 0755);   // there already, mostly
        if(!old || !build_path(backup_path, sizeof(backup_path), backups_dir, backup_name, NULL) ||
                write_file_atomically(backup_path, old, old_len, why, sizeof(why)) < 0) {
            GBMEM_FREE(old);
            return msg_iev_build_response(gobj, -1,
                json_sprintf("%s: %s: cannot keep the old file, nothing changed: %s",
                    gobj_yuno_role_plus_name(), cmd, why),
                0, 0, kw);
        }
        GBMEM_FREE(old);
        webserver_prune_backups(backups_dir, name, WEBSERVER_BACKUPS_KEEP);
    }
    if(content) {
        char confd[PATH_MAX];
        if(build_path(confd, sizeof(confd), conf_dir, "conf.d", NULL)) {
            mkdir(confd, 0755); // there already, mostly
        }
        ret = write_file_atomically(path, content, len, why, sizeof(why));
    } else {
        ret = unlink(path);
        if(ret != 0) {
            snprintf(why, sizeof(why), "%s", strerror(errno));
        }
    }
    if(ret != 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot change a configuration file of the web server",
            "name",         "%s", name,
            "why",          "%s", why,
            NULL
        );
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: %s: cannot change %s: %s", gobj_yuno_role_plus_name(), cmd, name, why),
            0, 0, kw);
    }

    /*
     *  5. Reload, and the confirmation
     */
    char reason[128];
    snprintf(reason, sizeof(reason), "%s %s", cmd, name);
    int reloaded = reload_webserver_if_ours(gobj, reason);

    char new_sha[SHA256_HEX_LEN + 1] = "";
    if(content) {
        sha256_hex(content, len, new_sha, sizeof(new_sha));
    }
    json_int_t deadline = 0;
    if(confirm_within > 0) {
        deadline = (json_int_t)time(NULL) + confirm_within;
        priv->webserver_pending = json_pack("{s:s, s:s, s:s, s:I, s:s}",
            "name",     name,
            "path",     path,
            "backup",   backup_path,
            "deadline", deadline,
            "command",  cmd
        );
        set_timeout(priv->webserver_confirm_timer, confirm_within * 1000);
    }

    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INFO,
        "msg",          "%s", "A configuration file of the web server changed",
        "command",      "%s", cmd,
        "name",         "%s", name,
        "backup",       "%s", backup_path,
        "confirm_within", "%d", (int)confirm_within,
        NULL
    );

    return msg_iev_build_response(gobj, 0,
        json_sprintf("%s: %s %s: tested, the old one kept, %s%s",
            gobj_yuno_role_plus_name(), cmd, name,
            reloaded == 0? "nginx reloaded" : "nginx not reloaded (it does not run)",
            confirm_within > 0? ". Confirm it with confirm-webserver-conf, or it is put back" : ""),
        0,
        json_pack("{s:s, s:s, s:s, s:b, s:I, s:s}",
            "name",     name,
            "sha256",   new_sha,
            "backup",   backup_path,
            "reloaded", reloaded == 0,
            "confirm_by", deadline,
            "test",     out
        ),
        kw);
}

/***************************************************************************
 *  Put back the change that waits for its confirmation
 ***************************************************************************/
PRIVATE int webserver_revert_pending(hgobj gobj, const char *why)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    if(!priv->webserver_pending) {
        return 0;
    }
    const char *name = kw_get_str(gobj, priv->webserver_pending, "name", "", 0);
    const char *path = kw_get_str(gobj, priv->webserver_pending, "path", "", 0);
    const char *backup = kw_get_str(gobj, priv->webserver_pending, "backup", "", 0);
    char error[512] = "";
    int ret = 0;
    if(empty_string(backup)) {
        ret = unlink(path);     // a file that was new
        if(ret != 0 && errno != ENOENT) {
            snprintf(error, sizeof(error), "%s", strerror(errno));
        } else {
            ret = 0;
        }
    } else {
        size_t len = 0;
        char *old = read_file_content(gobj, backup, &len, error, sizeof(error));
        ret = old? write_file_atomically(path, old, len, error, sizeof(error)) : -1;
        GBMEM_FREE(old);
    }
    if(ret != 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot put back a change of the web server",
            "name",         "%s", name,
            "backup",       "%s", backup,
            "why",          "%s", why,
            "error",        "%s", error,
            NULL
        );
    } else {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "A change of the web server put back",
            "name",         "%s", name,
            "backup",       "%s", backup,
            "why",          "%s", why,
            NULL
        );
        reload_webserver_if_ours(gobj, "a change put back");
    }
    JSON_DECREF(priv->webserver_pending)
    return ret;
}

/***************************************************************************
 *  Command: test-webserver
 ***************************************************************************/
PRIVATE json_t *cmd_test_webserver(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    char conf_dir[PATH_MAX];
    char pid_file[PATH_MAX];
    char nginx_conf[PATH_MAX];
    if(webserver_paths(gobj, conf_dir, sizeof(conf_dir), pid_file, sizeof(pid_file)) < 0 ||
            !build_path(nginx_conf, sizeof(nginx_conf), conf_dir, "nginx.conf", NULL)) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: the paths of the web server are too long", gobj_yuno_role_plus_name()), 0, 0, kw);
    }
    char out[WEBSERVER_OUTPUT_MAX];
    int rc = test_webserver_conf(gobj, nginx_conf, out, sizeof(out));
    return msg_iev_build_response(gobj, rc == 0? 0 : -1,
        json_sprintf("%s: nginx -t %s: %s", gobj_yuno_role_plus_name(),
            rc == 0? "passed" : "FAILED", out),
        0,
        json_pack("{s:i, s:s}", "rc", rc, "output", out),
        kw);
}

/***************************************************************************
 *  Command: reload-webserver
 ***************************************************************************/
PRIVATE json_t *cmd_reload_webserver(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    char user[64];
    if(webserver_master_is_other(gobj, user, sizeof(user))) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: nginx runs as %s: reload it with its unit (the certbot hook does)",
                gobj_yuno_role_plus_name(), empty_string(user)? "another user" : user),
            0, 0, kw);
    }
    char conf_dir[PATH_MAX];
    char pid_file[PATH_MAX];
    char nginx_conf[PATH_MAX];
    if(webserver_paths(gobj, conf_dir, sizeof(conf_dir), pid_file, sizeof(pid_file)) < 0 ||
            !build_path(nginx_conf, sizeof(nginx_conf), conf_dir, "nginx.conf", NULL)) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: the paths of the web server are too long", gobj_yuno_role_plus_name()), 0, 0, kw);
    }
    char out[WEBSERVER_OUTPUT_MAX];
    if(test_webserver_conf(gobj, nginx_conf, out, sizeof(out)) != 0) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: nginx -t FAILED, not reloaded: %s", gobj_yuno_role_plus_name(), out), 0, 0, kw);
    }
    int reloaded = reload_webserver_if_ours(gobj, "reload-webserver");
    return msg_iev_build_response(gobj, reloaded == 0? 0 : -1,
        json_sprintf("%s: %s", gobj_yuno_role_plus_name(),
            reloaded == 0? "nginx reloaded" : "nginx does not run: nothing to reload"),
        0, 0, kw);
}

/***************************************************************************
 *  Command: read-webserver-conf
 ***************************************************************************/
PRIVATE json_t *cmd_read_webserver_conf(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *name = kw_get_str(gobj, kw, "name", "", 0);
    char why[256] = "";
    char conf_dir[PATH_MAX];
    char path[PATH_MAX];
    if(!webserver_conf_name_ok(name, why, sizeof(why))) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: %s", gobj_yuno_role_plus_name(), why), 0, 0, kw);
    }
    if(!build_path(conf_dir, sizeof(conf_dir), gobj_read_str_attr(gobj, "webserver_dir"), "conf", NULL) ||
            !build_path(path, sizeof(path), conf_dir, name, NULL)) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: a path too long", gobj_yuno_role_plus_name()), 0, 0, kw);
    }
    struct stat st;
    if(lstat(path, &st) != 0 || !S_ISREG(st.st_mode)) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: %s is not a regular file of the configuration", gobj_yuno_role_plus_name(), name),
            0, 0, kw);
    }
    size_t len = 0;
    char *text = read_file_content(gobj, path, &len, why, sizeof(why));
    if(!text) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: cannot read %s: %s", gobj_yuno_role_plus_name(), name, why), 0, 0, kw);
    }
    char hex[SHA256_HEX_LEN + 1] = "";
    sha256_hex(text, len, hex, sizeof(hex));
    gbuffer_t *gbuf64 = gbuffer_binary_to_base64(text, len);
    gbmem_free(text);
    json_t *jn_data = json_pack("{s:s, s:I, s:I, s:s, s:s#}",
        "name",     name,
        "size",     (json_int_t)st.st_size,
        "mtime",    (json_int_t)st.st_mtime,
        "sha256",   hex,
        "content64", gbuf64? gbuffer_cur_rd_pointer(gbuf64) : "", gbuf64? (int)gbuffer_leftbytes(gbuf64) : 0
    );
    GBUFFER_DECREF(gbuf64)
    return msg_iev_build_response(gobj, 0,
        json_sprintf("%s: %s, %d bytes", gobj_yuno_role_plus_name(), name, (int)st.st_size),
        0, jn_data, kw);
}

/***************************************************************************
 *  Command: write-webserver-conf
 ***************************************************************************/
PRIVATE json_t *cmd_write_webserver_conf(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *content64 = kw_get_str(gobj, kw, "content64", "", 0);
    if(empty_string(content64)) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: what content64? The file in base64", gobj_yuno_role_plus_name()), 0, 0, kw);
    }
    gbuffer_t *gbuf = gbuffer_base64_to_binary_from_peer(gobj, content64, strlen(content64));
    if(!gbuf) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: content64 is not base64", gobj_yuno_role_plus_name()), 0, 0, kw);
    }
    size_t len = gbuffer_leftbytes(gbuf);
    char *content = gbmem_malloc(len + 1);
    if(!content) {
        GBUFFER_DECREF(gbuf)
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: no memory for the file", gobj_yuno_role_plus_name()), 0, 0, kw);
    }
    memcpy(content, gbuffer_cur_rd_pointer(gbuf), len);
    content[len] = 0;
    GBUFFER_DECREF(gbuf)

    char name[NAME_MAX + 16];
    snprintf(name, sizeof(name), "%s", kw_get_str(gobj, kw, "name", "", 0));
    json_int_t confirm_within = kw_get_int(gobj, kw, "confirm_within", 0, 0);
    json_t *resp = webserver_change(gobj, kw, "write-webserver-conf", name, content, len, confirm_within);
    gbmem_free(content);
    return resp;
}

/***************************************************************************
 *  Command: delete-webserver-conf
 ***************************************************************************/
PRIVATE json_t *cmd_delete_webserver_conf(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    char name[NAME_MAX + 16];
    snprintf(name, sizeof(name), "%s", kw_get_str(gobj, kw, "name", "", 0));
    json_int_t confirm_within = kw_get_int(gobj, kw, "confirm_within", 0, 0);
    return webserver_change(gobj, kw, "delete-webserver-conf", name, NULL, 0, confirm_within);
}

/***************************************************************************
 *  Command: restore-webserver-conf
 ***************************************************************************/
PRIVATE json_t *cmd_restore_webserver_conf(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    char name[NAME_MAX + 16];
    snprintf(name, sizeof(name), "%s", kw_get_str(gobj, kw, "name", "", 0));
    const char *backup = kw_get_str(gobj, kw, "backup", "", 0);
    char backups_dir[PATH_MAX];
    if(!build_path(backups_dir, sizeof(backups_dir), gobj_read_str_attr(gobj, "webserver_dir"), "conf-backups", NULL)) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: a path too long", gobj_yuno_role_plus_name()), 0, 0, kw);
    }
    json_t *jn_backups = webserver_backups(backups_dir, name);
    const char *path = NULL;
    size_t idx;
    json_t *row;
    json_array_foreach(jn_backups, idx, row) {
        if(strcmp(kw_get_str(gobj, row, "backup", "", 0), backup) == 0) {
            path = kw_get_str(gobj, row, "path", "", 0);
            break;
        }
    }
    if(!path) {
        JSON_DECREF(jn_backups)
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: '%s' is no backup of %s (list-webserver-backups)",
                gobj_yuno_role_plus_name(), backup, name),
            0, 0, kw);
    }
    char why[256] = "";
    size_t len = 0;
    char *content = read_file_content(gobj, path, &len, why, sizeof(why));
    JSON_DECREF(jn_backups)
    if(!content) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: cannot read the backup: %s", gobj_yuno_role_plus_name(), why), 0, 0, kw);
    }
    json_int_t confirm_within = kw_get_int(gobj, kw, "confirm_within", 0, 0);
    json_t *resp = webserver_change(gobj, kw, "restore-webserver-conf", name, content, len, confirm_within);
    gbmem_free(content);
    return resp;
}

/***************************************************************************
 *  Command: confirm-webserver-conf
 ***************************************************************************/
PRIVATE json_t *cmd_confirm_webserver_conf(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    if(!priv->webserver_pending) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: no change of the web server waits for its confirmation", gobj_yuno_role_plus_name()),
            0, 0, kw);
    }
    clear_timeout(priv->webserver_confirm_timer);
    json_t *jn_data = priv->webserver_pending;  // owned, to the answer
    priv->webserver_pending = NULL;
    return msg_iev_build_response(gobj, 0,
        json_sprintf("%s: the change of %s stays", gobj_yuno_role_plus_name(),
            kw_get_str(gobj, jn_data, "name", "", 0)),
        0, jn_data, kw);
}

/***************************************************************************
 *  Command: list-webserver-backups
 ***************************************************************************/
PRIVATE json_t *cmd_list_webserver_backups(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    char backups_dir[PATH_MAX];
    if(!build_path(backups_dir, sizeof(backups_dir), gobj_read_str_attr(gobj, "webserver_dir"), "conf-backups", NULL)) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: a path too long", gobj_yuno_role_plus_name()), 0, 0, kw);
    }
    json_t *jn_backups = webserver_backups(backups_dir, kw_get_str(gobj, kw, "name", "", 0));
    return msg_iev_build_response(gobj, 0,
        json_sprintf("%s: %d backups in %s", gobj_yuno_role_plus_name(), (int)json_array_size(jn_backups), backups_dir),
        0, jn_backups, kw);
}

#define NODE_CERTS_PROGRAM      "/usr/libexec/yuneta/node-certs"
#define NODE_CERTS_DIR          "/yuneta/agent/node-certs"
#define NODE_CERTS_RESULT       "/var/lib/yuneta/node-certs/result"

/***************************************************************************
 *  Is node-certs there? FALSE with the reason in `why`
 ***************************************************************************/
PRIVATE BOOL node_certs_program_ok(char *why, size_t why_size)
{
    if(access(NODE_CERTS_PROGRAM, X_OK) != 0) {
        snprintf(why, why_size, "%s is not there: it comes with the package of 7.34.48 or later "
            "(a node that builds from source: packages/install-yuneta-root-programs.sh, as root)",
            NODE_CERTS_PROGRAM);
        return FALSE;
    }
    return TRUE;
}

/***************************************************************************
 *  The directory of the agent for node-certs, made when it is not there.
 *  Private: a request, credentials and keys pass through it
 ***************************************************************************/
PRIVATE int make_node_certs_dir(hgobj gobj)
{
    if(mkdir(NODE_CERTS_DIR, 0700) == 0 || errno == EEXIST) {
        return 0;
    }
    int errno_ = errno;
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_SYSTEM,
        "msg",          "%s", "Cannot make the directory of the agent for node-certs",
        "path",         "%s", NODE_CERTS_DIR,
        "errno",        "%d", errno_,
        "serrno",       "%s", strerror(errno_),
        NULL
    );
    return -1;
}

/***************************************************************************
 *  A value for a line `key=value` of a request: no newline, no '='
 *  needed, [A-Za-z0-9._*@/ -] only
 ***************************************************************************/
PRIVATE BOOL request_value_ok(const char *v)
{
    for(const char *p = v; *p; p++) {
        if(!((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') ||
                strchr("._*@/ -", *p))) {
            return FALSE;
        }
    }
    return TRUE;
}

/***************************************************************************
 *  Write the request of a job of node-certs and start it. Returns the
 *  answer of the command
 ***************************************************************************/
PRIVATE json_t *start_certs_job(hgobj gobj, json_t *kw, const char *cmd, const char *request)
{
    char why[512];
    if(!node_certs_program_ok(why, sizeof(why))) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: %s: %s", gobj_yuno_role_plus_name(), cmd, why), 0, 0, kw);
    }
    make_node_certs_dir(gobj);  // Error already logged: the write below says it
    if(write_file_atomically(NODE_CERTS_DIR "/request", request, strlen(request), why, sizeof(why)) < 0) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: %s: cannot write the request: %s", gobj_yuno_role_plus_name(), cmd, why),
            0, 0, kw);
    }
    char out[1024];
    int rc = run_shell_rc(gobj, "/usr/bin/sudo -n " NODE_CERTS_PROGRAM " start", out, sizeof(out));
    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INFO,
        "msg",          "%s", "A job of certificates asked",
        "command",      "%s", cmd,
        "rc",           "%d", rc,
        "answer",       "%s", out,
        NULL
    );
    return msg_iev_build_response(gobj, rc == 0? 0 : -1,
        json_sprintf("%s: %s: %s%s", gobj_yuno_role_plus_name(), cmd, out,
            rc == 0? ". certs-job-status says how it goes" : ""),
        0, 0, kw);
}

/***************************************************************************
 *  The certificate of a lineage, that node-certs gives in base64: read
 *  through a file, as ytls_read_cert_file() takes it. NULL with `why`
 ***************************************************************************/
PRIVATE json_t *read_cert_base64(hgobj gobj, const char *b64, char *why, size_t why_size)
{
    if(empty_string(b64)) {
        snprintf(why, why_size, "%s", "node-certs gave no certificate");
        return NULL;
    }
    if(make_node_certs_dir(gobj) < 0) {
        snprintf(why, why_size, "cannot make %s (see the log)", NODE_CERTS_DIR);
        return NULL;    // Error already logged
    }
    gbuffer_t *gbuf = gbuffer_base64_to_binary_from_peer(gobj, b64, strlen(b64));
    if(!gbuf) {
        snprintf(why, why_size, "%s", "node-certs gave a certificate that is not base64");
        return NULL;    // Warning already logged
    }
    char tmp[PATH_MAX];
    snprintf(tmp, sizeof(tmp), NODE_CERTS_DIR "/.lineage-%d.pem", (int)getpid());
    int ret = write_file_atomically(tmp, gbuffer_cur_rd_pointer(gbuf), gbuffer_leftbytes(gbuf), why, why_size);
    GBUFFER_DECREF(gbuf)
    if(ret < 0) {
        return NULL;
    }
    json_t *jn_cert = ytls_read_cert_file(gobj, tmp, NULL);
    unlink(tmp);
    if(!jn_cert) {
        snprintf(why, why_size, "%s", "not a certificate");
    }
    return jn_cert;
}

/***************************************************************************
 *  The lineages of certbot: a dict name -> {name, authenticator, row of
 *  the certificate}. In the row of a certificate that is not read,
 *  days_remaining and not_after are null and `error` says why. NULL when
 *  node-certs is not there or fails (`why`)
 ***************************************************************************/
PRIVATE json_t *certbot_lineages(hgobj gobj, char *why, size_t why_size)
{
    if(!node_certs_program_ok(why, why_size)) {
        return NULL;
    }
    char *text;
    int rc = run_shell(
        "/usr/bin/sudo -n " NODE_CERTS_PROGRAM " list",
        gobj_read_integer_attr(gobj, "timeout_shell_command"),
        &text
    );
    if(rc != 0) {
        snprintf(why, why_size, "node-certs list failed: %s",
            text? text : "it did not run, or did not end in its time (see the log)");
        GBMEM_FREE(text)
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "The certificates of certbot are not known: node-certs list failed",
            "rc",           "%d", rc,
            "why",          "%s", why,
            NULL
        );
        return NULL;
    }

    json_t *jn_lineages = json_object();
    time_t now = time(NULL);
    char *save = NULL;
    for(char *line = strtok_r(text, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        char *tab1 = strchr(line, '\t');
        char *tab2 = tab1? strchr(tab1 + 1, '\t') : NULL;
        if(!tab1 || !tab2) {
            continue;   // not a certificate: a message of sudo
        }
        *tab1 = 0;
        *tab2 = 0;
        const char *name = line;
        const char *auth = tab1 + 1;
        const char *b64 = tab2 + 1;
        json_t *row = json_pack("{s:s, s:s, s:s, s:n, s:s, s:n, s:s, s:[], s:s}",
            "name",             name,
            "authenticator",    auth,
            "cn",               "",
            "days_remaining",
            "expires",          "",
            "not_after",
            "spki_sha256",      "",
            "dns_names",
            "error",            ""
        );
        if(!row) {
            continue;   // not utf8
        }
        char error[256] = "";
        json_t *jn_cert = read_cert_base64(gobj, b64, error, sizeof(error));
        if(jn_cert) {
            json_int_t not_after = kw_get_int(gobj, jn_cert, "not_after", 0, 0);
            time_t t = (time_t)not_after;
            struct tm tm;
            char expires[32] = "";
            if(gmtime_r(&t, &tm)) {
                strftime(expires, sizeof(expires), "%Y-%m-%d", &tm);
            }
            json_t *jn_cn = json_object_get(jn_cert, "cn");
            json_object_set_new(row, "cn", jn_cn? json_incref(jn_cn) : json_string(""));
            json_object_set(row, "dns_names", json_object_get(jn_cert, "dns_names"));
            json_object_set(row, "spki_sha256", json_object_get(jn_cert, "spki_sha256"));
            json_object_set_new(row, "not_after", json_integer(not_after));
            json_object_set_new(row, "days_remaining", json_integer((not_after - (json_int_t)now) / 86400));
            json_object_set_new(row, "expires", json_string(expires));
            json_decref(jn_cert);
        } else {
            json_object_set_new(row, "error", json_string(error));
        }
        json_object_set_new(jn_lineages, name, row);
    }
    GBMEM_FREE(text)
    return jn_lineages;
}

/***************************************************************************
 *  The columns of list-certbot-certs shown in a table
 ***************************************************************************/
static const json_desc_t certbot_certs_desc[] = {
// Name             Type        Defaults    Fillspace
{"name",            "string",   "",         "30"},
{"authenticator",   "string",   "",         "10"},
{"days_remaining",  "integer",  "0",        "5"},
{"expires",         "string",   "",         "12"},
{"store_copy",      "string",   "",         "10"},
{"dns_names",       "json",     "",         "30"},
{"error",           "string",   "",         "30"},
{0}
};

/***************************************************************************
 *  Command: list-certbot-certs
 ***************************************************************************/
PRIVATE json_t *cmd_list_certbot_certs(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    char why[512] = "";
    json_t *jn_lineages = certbot_lineages(gobj, why, sizeof(why));
    if(!jn_lineages) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: %s", gobj_yuno_role_plus_name(), why), 0, 0, kw);
    }
    const char *store_dir = gobj_read_str_attr(gobj, "cert_sync_store_dir");
    json_t *jn_data = json_array();
    int not_read = 0;
    const char *name;
    json_t *row;
    json_object_foreach(jn_lineages, name, row) {
        if(!empty_string(kw_get_str(gobj, row, "error", "", 0))) {
            not_read++;
        }
        char path[PATH_MAX];
        char crt_name[NAME_MAX + 1];
        snprintf(crt_name, sizeof(crt_name), "%s.crt", name);
        const char *copy = "none";
        if(build_path(path, sizeof(path), store_dir, crt_name, NULL) && access(path, F_OK) == 0) {
            json_t *jn_copy = ytls_read_cert_file(gobj, path, NULL);
            if(!empty_string(kw_get_str(gobj, row, "error", "", 0))) {
                copy = "unknown";
            } else if(jn_copy && strcmp(kw_get_str(gobj, jn_copy, "spki_sha256", "?", 0),
                    kw_get_str(gobj, row, "spki_sha256", "", 0)) == 0 &&
                    kw_get_int(gobj, jn_copy, "not_after", 0, 0) == kw_get_int(gobj, row, "not_after", -1, 0)) {
                copy = "same";
            } else {
                copy = "differs";
            }
            JSON_DECREF(jn_copy)
        }
        json_object_set_new(row, "store_copy", json_string(copy));
        json_array_append(jn_data, row);
    }
    JSON_DECREF(jn_lineages)
    return msg_iev_build_response(gobj, 0,
        not_read > 0?
            json_sprintf("%s: %d certificates of certbot, %d of them not read (see error)",
                gobj_yuno_role_plus_name(), (int)json_array_size(jn_data), not_read) :
            json_sprintf("%s: %d certificates of certbot",
                gobj_yuno_role_plus_name(), (int)json_array_size(jn_data)),
        json_desc_to_schema(certbot_certs_desc), jn_data, kw);
}

/***************************************************************************
 *  Command: certbot-status
 ***************************************************************************/
PRIVATE json_t *cmd_certbot_status(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    char why[512];
    if(!node_certs_program_ok(why, sizeof(why))) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: %s", gobj_yuno_role_plus_name(), why), 0, 0, kw);
    }
    char out[2048];
    int rc = run_shell_rc(gobj, "/usr/bin/sudo -n " NODE_CERTS_PROGRAM " status", out, sizeof(out));
    if(rc != 0) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: node-certs status failed: %s", gobj_yuno_role_plus_name(), out), 0, 0, kw);
    }
    json_t *jn_data = json_object();
    char *save = NULL;
    for(char *line = strtok_r(out, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        char *eq = strchr(line, '=');
        if(eq) {
            *eq = 0;
            json_t *jn_v = json_string(eq + 1);
            if(jn_v) {
                json_object_set_new(jn_data, line, jn_v);
            }
        }
    }
    return msg_iev_build_response(gobj, 0,
        json_sprintf("%s: certbot %s, account '%s', dns plugin '%s', credentials %s", gobj_yuno_role_plus_name(),
            kw_get_str(gobj, jn_data, "version", "?", 0), kw_get_str(gobj, jn_data, "email", "", 0),
            kw_get_str(gobj, jn_data, "dns_plugin", "", 0), kw_get_str(gobj, jn_data, "credentials", "no", 0)),
        0, jn_data, kw);
}

/***************************************************************************
 *  Command: issue-cert
 ***************************************************************************/
PRIVATE json_t *cmd_issue_cert(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *cert_name = kw_get_str(gobj, kw, "cert_name", "", 0);
    const char *challenge = kw_get_str(gobj, kw, "challenge", "dns", 0);
    char domains[2048];
    snprintf(domains, sizeof(domains), "%s", kw_get_str(gobj, kw, "domains", "", 0));
    for(char *p = domains; *p; p++) {
        if(*p == ',') {
            *p = ' ';
        }
    }
    if(empty_string(cert_name) || empty_string(domains) ||
            !request_value_ok(cert_name) || !request_value_ok(domains) ||
            !request_value_ok(challenge) || strchr(cert_name, ' ')) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: issue-cert cert_name=<name> domains=<d1,d2> [challenge=dns|webroot]: "
                "values of [A-Za-z0-9._*@/-]", gobj_yuno_role_plus_name()),
            0, 0, kw);
    }
    char request[4096];
    snprintf(request, sizeof(request),
        "action=issue\ncert_name=%s\ndomains=%s\nchallenge=%s\nstaging=%d\ndry_run=%d\n",
        cert_name, domains, challenge,
        kw_get_bool(gobj, kw, "staging", 0, 0)? 1 : 0,
        kw_get_bool(gobj, kw, "dry_run", 0, 0)? 1 : 0
    );
    return start_certs_job(gobj, kw, "issue-cert", request);
}

/***************************************************************************
 *  Command: renew-certs
 ***************************************************************************/
PRIVATE json_t *cmd_renew_certs(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *cert_name = kw_get_str(gobj, kw, "cert_name", "", 0);
    if(!request_value_ok(cert_name) || strchr(cert_name, ' ')) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: a cert_name of [A-Za-z0-9._-]", gobj_yuno_role_plus_name()), 0, 0, kw);
    }
    char request[1024];
    snprintf(request, sizeof(request), "action=renew\ncert_name=%s\ndry_run=%d\n",
        cert_name, kw_get_bool(gobj, kw, "dry_run", 0, 0)? 1 : 0);
    return start_certs_job(gobj, kw, "renew-certs", request);
}

/***************************************************************************
 *  Command: certs-job-status
 ***************************************************************************/
PRIVATE json_t *cmd_certs_job_status(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    char why[512];
    if(!node_certs_program_ok(why, sizeof(why))) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: %s", gobj_yuno_role_plus_name(), why), 0, 0, kw);
    }
    int lines = (int)kw_get_int(gobj, kw, "lines", 40, 0);
    if(lines < 1 || lines > 1000) {
        lines = 40;
    }
    char result[512] = "";
    FILE *f = fopen(NODE_CERTS_RESULT, "r");
    if(f) {
        if(fgets(result, sizeof(result), f)) {
            result[strcspn(result, "\n")] = 0;
        }
        fclose(f);
    }
    char command[128];
    snprintf(command, sizeof(command), "/usr/bin/sudo -n " NODE_CERTS_PROGRAM " journal %d", lines);
    char out[WEBSERVER_OUTPUT_MAX * 4];
    run_shell_rc(gobj, command, out, sizeof(out));
    return msg_iev_build_response(gobj, 0,
        json_sprintf("%s: %s", gobj_yuno_role_plus_name(), empty_string(result)? "no job ran" : result),
        0,
        json_pack("{s:s, s:s}", "result", result, "journal", out),
        kw);
}

/***************************************************************************
 *  Command: set-certbot-account
 ***************************************************************************/
PRIVATE json_t *cmd_set_certbot_account(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *email = kw_get_str(gobj, kw, "email", "", 0);
    char why[512];
    if(!node_certs_program_ok(why, sizeof(why))) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: %s", gobj_yuno_role_plus_name(), why), 0, 0, kw);
    }
    if(empty_string(email) || !request_value_ok(email) || strchr(email, ' ') || strchr(email, '/') ||
            !strchr(email, '@')) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: not an email", gobj_yuno_role_plus_name()), 0, 0, kw);
    }
    char command[512];
    snprintf(command, sizeof(command), "/usr/bin/sudo -n " NODE_CERTS_PROGRAM " set-email '%s'", email);
    char out[512];
    int rc = run_shell_rc(gobj, command, out, sizeof(out));
    return msg_iev_build_response(gobj, rc == 0? 0 : -1,
        json_sprintf("%s: set-certbot-account: %s", gobj_yuno_role_plus_name(), out), 0, 0, kw);
}

/***************************************************************************
 *  Command: set-certbot-credentials
 ***************************************************************************/
PRIVATE json_t *cmd_set_certbot_credentials(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *plugin = kw_get_str(gobj, kw, "plugin", "", 0);
    const char *content64 = kw_get_str(gobj, kw, "content64", "", 0);
    char why[512];
    if(!node_certs_program_ok(why, sizeof(why))) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: %s", gobj_yuno_role_plus_name(), why), 0, 0, kw);
    }
    for(const char *p = plugin; *p; p++) {
        if(!((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '-')) {
            plugin = "";
            break;
        }
    }
    if(empty_string(plugin) || empty_string(content64)) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: set-certbot-credentials plugin=<dns-ovh...> content64=<the .ini in base64>",
                gobj_yuno_role_plus_name()),
            0, 0, kw);
    }
    gbuffer_t *gbuf = gbuffer_base64_to_binary_from_peer(gobj, content64, strlen(content64));
    if(!gbuf) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: content64 is not base64", gobj_yuno_role_plus_name()), 0, 0, kw);
    }
    make_node_certs_dir(gobj);  // Error already logged: the write below says it
    char tmp[PATH_MAX];
    snprintf(tmp, sizeof(tmp), NODE_CERTS_DIR "/.credentials-%d", (int)getpid());
    int ret = write_file_atomically(tmp, gbuffer_cur_rd_pointer(gbuf), gbuffer_leftbytes(gbuf), why, sizeof(why));
    GBUFFER_DECREF(gbuf)
    if(ret == 0) {
        chmod(tmp, 0600);
    }
    if(ret < 0) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: cannot pass the credentials: %s", gobj_yuno_role_plus_name(), why), 0, 0, kw);
    }
    char command[PATH_MAX + 128];
    snprintf(command, sizeof(command), "/usr/bin/sudo -n " NODE_CERTS_PROGRAM " set-credentials '%s' < '%s'",
        plugin, tmp);
    char out[2048];
    int rc = run_shell_rc(gobj, command, out, sizeof(out));
    unlink(tmp);
    return msg_iev_build_response(gobj, rc == 0? 0 : -1,
        json_sprintf("%s: set-certbot-credentials %s: %s", gobj_yuno_role_plus_name(), plugin, out), 0, 0, kw);
}

/***************************************************************************
 *  The files of the web server in a list of what was not read (the other
 *  entries are directories of certificates), as text (yours,
 *  gbmem_free()). NULL when every one was read
 ***************************************************************************/
PRIVATE char *unread_webserver_confs(hgobj gobj, json_t *jn_unread)
{
    const char *dir = gobj_read_str_attr(gobj, "webserver_dir");
    json_t *jn_confs = json_array();
    size_t idx;
    json_t *jn_what;
    json_array_foreach(jn_unread, idx, jn_what) {
        const char *what = json_string_value(jn_what);
        if(what && (strncmp(what, dir, strlen(dir)) == 0 || strncmp(what, "conf (", 6) == 0)) {
            json_array_append(jn_confs, jn_what);
        }
    }
    char *text = json_array_size(jn_confs) > 0? json2uglystr(jn_confs) : NULL;
    JSON_DECREF(jn_confs)
    return text;
}

/***************************************************************************
 *  The path of the keys `name` of the node, <store_keys_dir>/<name>.keys.
 *  NULL, with `*why` the answer for the peer (yours, a json string), when
 *  the name is not one of a file or the path does not fit.
 ***************************************************************************/
PRIVATE BOOL store_key_name_ok(const char *name)
{
    BOOL good = !empty_string(name) && name[0] != '.' && strlen(name) <= 100;
    for(const char *p = name; good && *p; p++) {
        if(!(isalnum((unsigned char)*p) || *p == '.' || *p == '_' || *p == '-')) {
            good = FALSE;
        }
    }
    return good;
}

PRIVATE char *store_key_path(
    hgobj gobj,
    const char *name,
    const char *group,  // "": the keys of the store
    char *bf,
    size_t bfsize,
    json_t **why
)
{
    *why = NULL;
    if(!store_key_name_ok(name)) {
        *why = json_sprintf("%s: a name of [A-Za-z0-9._-], not starting with '.'",
            gobj_yuno_role_plus_name());
        return NULL;
    }
    /*
     *  A group is named as the store names it: with "{key}" it is a key of
     *  a topic (a MAC, an email), and the store makes its file by itself.
     *  The agent must be able to name every one of them, to delete it.
     */
    if(!empty_string(group) && !tranger2_group_name_ok(group)) {
        *why = json_sprintf("%s: a group is the name of a file: no '/', not starting with '.', %d bytes at most",
            gobj_yuno_role_plus_name(), NAME_MAX - 8);
        return NULL;
    }
    char filename[NAME_MAX];
    char *path;
    if(empty_string(group)) {
        snprintf(filename, sizeof(filename), "%s.keys", name);
        path = build_path(bf, bfsize, gobj_read_str_attr(gobj, "store_keys_dir"), filename, NULL);
    } else {
        char dirname[NAME_MAX];
        snprintf(dirname, sizeof(dirname), "%s.groups", name);
        snprintf(filename, sizeof(filename), "%s.keys", group);
        path = build_path(bf, bfsize, gobj_read_str_attr(gobj, "store_keys_dir"), dirname, filename, NULL);
    }
    if(!path) {
        // Error already logged
        *why = json_sprintf("%s: the path of the keys is too long", gobj_yuno_role_plus_name());
        return NULL;
    }
    return bf;
}

/***************************************************************************
 *  How many groups of the store <name> have keys: the files of
 *  <store_keys_dir>/<name>.groups. 0 with no directory, -1 (logged) when it
 *  cannot be read.
 ***************************************************************************/
PRIVATE int groups_with_keys(hgobj gobj, const char *name)
{
    char dirname[NAME_MAX];
    char dir[PATH_MAX];
    snprintf(dirname, sizeof(dirname), "%s.groups", name);
    if(!build_path(dir, sizeof(dir), gobj_read_str_attr(gobj, "store_keys_dir"), dirname, NULL)) {
        return -1;  // Error already logged
    }
    DIR *dp = opendir(dir);
    if(!dp) {
        if(errno == ENOENT) {
            return 0;
        }
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot read the directory of the keys of the groups of a store",
            "path",         "%s", dir,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return -1;
    }
    int count = 0;
    struct dirent *entry;
    while((entry = readdir(dp)) != NULL) {
        size_t len = strlen(entry->d_name);
        if(entry->d_name[0] != '.' && len > 5 && strcmp(entry->d_name + len - 5, ".keys") == 0) {
            count++;
        }
    }
    closedir(dp);
    return count;
}

/***************************************************************************
 *  Command: list-store-keys
 ***************************************************************************/
PRIVATE json_t *cmd_list_store_keys(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *dir = gobj_read_str_attr(gobj, "store_keys_dir");
    const char *store = kw_get_str(gobj, kw, "name", "", 0);
    char groups_dir[PATH_MAX];
    if(!empty_string(store)) {
        char dirname[NAME_MAX];
        if(!store_key_name_ok(store)) {
            return msg_iev_build_response(gobj, -1,
                json_sprintf("%s: a name of [A-Za-z0-9._-], not starting with '.'", gobj_yuno_role_plus_name()),
                0, 0, kw);
        }
        snprintf(dirname, sizeof(dirname), "%s.groups", store);
        if(!build_path(groups_dir, sizeof(groups_dir), dir, dirname, NULL)) {
            // Error already logged
            return msg_iev_build_response(gobj, -1,
                json_sprintf("%s: the path of the keys is too long", gobj_yuno_role_plus_name()),
                0, 0, kw);
        }
        dir = groups_dir;
    }
    json_t *jn_rows = json_array();

    DIR *dp = opendir(dir);
    if(!dp) {
        if(errno != ENOENT) {
            int err = errno;
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot read the directory of the keys of the stores",
                "path",         "%s", dir,
                "errno",        "%d", err,
                "serrno",       "%s", strerror(err),
                NULL
            );
            JSON_DECREF(jn_rows)
            return msg_iev_build_response(gobj, -1,
                json_sprintf("%s: cannot read %s: %s", gobj_yuno_role_plus_name(), dir, strerror(err)),
                0, 0, kw);
        }
        // No directory yet: no keys
        return msg_iev_build_response(gobj, 0, 0, 0, jn_rows, kw);
    }

    struct dirent *entry;
    while((entry = readdir(dp)) != NULL) {
        const char *filename = entry->d_name;
        size_t len = strlen(filename);
        if(empty_string(store) && filename[0] != '.' &&
                len > 7 && strcmp(filename + len - 7, ".groups") == 0) {
            /*
             *  The keys of the store were deleted and the ones of its
             *  groups were not: they still open the records of the groups
             */
            char owner[NAME_MAX + 1];
            char owner_keys[NAME_MAX + 1];
            char owner_path[PATH_MAX];
            snprintf(owner, sizeof(owner), "%.*s", (int)(len - 7), filename);
            snprintf(owner_keys, sizeof(owner_keys), "%.*s.keys", (int)(len - 7), filename);
            int groups = groups_with_keys(gobj, owner);
            if(groups != 0 &&
                    build_path(owner_path, sizeof(owner_path), dir, owner_keys, NULL) &&
                    access(owner_path, F_OK) != 0) {
                json_array_append_new(jn_rows, json_pack("{s:s, s:i, s:s}",
                    "name", owner,
                    "groups", groups,
                    "error", "no keys of the store, only the ones of its groups (list-store-keys name=)"
                ));
            }
            continue;
        }
        if(filename[0] == '.' || len <= 5 || strcmp(filename + len - 5, ".keys") != 0) {
            continue;   // not a file of keys
        }
        char path[PATH_MAX];
        if(!build_path(path, sizeof(path), dir, filename, NULL)) {
            continue;   // Error already logged
        }
        json_t *jn_row = json_pack("{s:s#, s:s}",
            empty_string(store)? "name": "group", filename, (int)(len - 5),
            "path", path
        );
        if(!empty_string(store)) {
            json_object_set_new(jn_row, "name", json_string(store));
        } else {
            const char *name = kw_get_str(gobj, jn_row, "name", "", 0);
            json_object_set_new(jn_row, "groups", json_integer(groups_with_keys(gobj, name)));
        }
        json_t *jn_info = tranger2_keys_file_info(gobj, path);
        if(jn_info) {
            json_object_update(jn_row, jn_info);
            JSON_DECREF(jn_info)
        } else {
            // Error already logged
            json_object_set_new(jn_row, "error", json_string("the file does not load (see the log)"));
        }
        json_array_append_new(jn_rows, jn_row);
    }
    closedir(dp);

    return msg_iev_build_response(gobj, 0, 0, 0, jn_rows, kw);
}

/***************************************************************************
 *  Command: create-store-key
 ***************************************************************************/
PRIVATE json_t *cmd_create_store_key(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *name = kw_get_str(gobj, kw, "name", "", 0);
    const char *group = kw_get_str(gobj, kw, "group", "", 0);
    char path[PATH_MAX];
    json_t *why;
    if(!store_key_path(gobj, name, group, path, sizeof(path), &why)) {
        return msg_iev_build_response(gobj, -1, why, 0, 0, kw);
    }

    /*
     *  The directory of the file: the one of the keys, or the one of the
     *  groups of the store, both of their owner alone
     */
    char dir[PATH_MAX];
    snprintf(dir, sizeof(dir), "%s", path);
    char *slash = strrchr(dir, '/');
    if(slash) {
        *slash = 0;
    }
    if(mkrdir(gobj_read_str_attr(gobj, "store_keys_dir"), 0700) < 0 ||
            (!empty_string(group) && mkrdir(dir, 0700) < 0)) {
        // Error already logged
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: cannot make %s: %s", gobj_yuno_role_plus_name(), dir, strerror(errno)),
            0, 0, kw);
    }
    if(access(path, F_OK) == 0) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: the keys %s exist (rotate-store-key adds a key to them)",
                gobj_yuno_role_plus_name(), name),
            0, 0, kw);
    }

    json_t *jn_info = tranger2_keys_file_create(gobj, path);
    if(!jn_info) {
        // Error already logged
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: cannot make the keys %s (see the log)", gobj_yuno_role_plus_name(), name),
            0, 0, kw);
    }
    json_object_set_new(jn_info, "name", json_string(name));
    json_object_set_new(jn_info, "path", json_string(path));
    if(!empty_string(group)) {
        json_object_set_new(jn_info, "group", json_string(group));
        json_object_set_new(jn_info, "groups_keys_dir", json_string(dir));
    }

    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INFO,
        "msg",          "%s", "Keys of a store created",
        "name",         "%s", name,
        "group",        "%s", group,
        "path",         "%s", path,
        NULL
    );
    return msg_iev_build_response(gobj, 0,
        empty_string(group)?
            json_sprintf("%s: keys %s created. Its path is the keys_file of the tranger. A lost file is lost data: keep a copy away from the backup of the store",
                gobj_yuno_role_plus_name(), name):
            json_sprintf("%s: keys of the group %s of %s created. Its directory is the groups_keys_dir of the tranger. A lost file is the lost data of the group",
                gobj_yuno_role_plus_name(), group, name),
        0, jn_info, kw);
}

/***************************************************************************
 *  Command: rotate-store-key
 ***************************************************************************/
PRIVATE json_t *cmd_rotate_store_key(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *name = kw_get_str(gobj, kw, "name", "", 0);
    const char *group = kw_get_str(gobj, kw, "group", "", 0);
    char path[PATH_MAX];
    json_t *why;
    if(!store_key_path(gobj, name, group, path, sizeof(path), &why)) {
        return msg_iev_build_response(gobj, -1, why, 0, 0, kw);
    }
    if(access(path, F_OK) != 0) {
        return msg_iev_build_response(gobj, -1,
            empty_string(group)?
                json_sprintf("%s: no keys %s (list-store-keys)", gobj_yuno_role_plus_name(), name):
                json_sprintf("%s: no keys of the group %s of %s (list-store-keys name=%s)",
                    gobj_yuno_role_plus_name(), group, name, name),
            0, 0, kw);
    }

    json_t *jn_info = tranger2_keys_file_rotate(gobj, path);
    if(!jn_info) {
        // Error already logged
        return msg_iev_build_response(gobj, -1,
            empty_string(group)?
                json_sprintf("%s: cannot add a key to the keys %s, they are as they were (see the log)",
                    gobj_yuno_role_plus_name(), name):
                json_sprintf("%s: cannot add a key to the keys of the group %s of %s, they are as they were (see the log)",
                    gobj_yuno_role_plus_name(), group, name),
            0, 0, kw);
    }
    json_int_t current = kw_get_int(gobj, jn_info, "current", 0, 0);
    json_object_set_new(jn_info, "name", json_string(name));
    json_object_set_new(jn_info, "path", json_string(path));
    if(!empty_string(group)) {
        json_object_set_new(jn_info, "group", json_string(group));
    }

    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INFO,
        "msg",          "%s", "Keys of a store rotated",
        "name",         "%s", name,
        "group",        "%s", group,
        "path",         "%s", path,
        "current",      "%d", (int)current,
        NULL
    );
    return msg_iev_build_response(gobj, 0,
        empty_string(group)?
            json_sprintf("%s: keys %s have the version %d. Now reload-keys in the tranger of each yuno of the store: the replicas first, the master last",
                gobj_yuno_role_plus_name(), name, (int)current):
            json_sprintf("%s: keys of the group %s of %s have the version %d. Now reload-keys in the tranger of each yuno of the store: the replicas first, the master last",
                gobj_yuno_role_plus_name(), group, name, (int)current),
        0, jn_info, kw);
}

/***************************************************************************
 *  Command: delete-store-key
 ***************************************************************************/
PRIVATE json_t *cmd_delete_store_key(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *name = kw_get_str(gobj, kw, "name", "", 0);
    const char *group = kw_get_str(gobj, kw, "group", "", 0);
    BOOL force = kw_get_bool(gobj, kw, "force", 0, 0);
    char path[PATH_MAX];
    json_t *why;
    if(!store_key_path(gobj, name, group, path, sizeof(path), &why)) {
        return msg_iev_build_response(gobj, -1, why, 0, 0, kw);
    }
    if(access(path, F_OK) != 0) {
        return msg_iev_build_response(gobj, -1,
            empty_string(group)?
                json_sprintf("%s: no keys %s (list-store-keys)", gobj_yuno_role_plus_name(), name):
                json_sprintf("%s: no keys of the group %s of %s (list-store-keys name=%s)",
                    gobj_yuno_role_plus_name(), group, name, name),
            0, 0, kw);
    }
    if(!force) {
        return msg_iev_build_response(gobj, -1,
            empty_string(group)?
                json_sprintf("%s: every record encrypted with the keys %s is lost for good without them. force=1 to delete them",
                    gobj_yuno_role_plus_name(), name):
                json_sprintf("%s: every record encrypted with the keys of the group %s of %s is lost for good without them. force=1 to delete them",
                    gobj_yuno_role_plus_name(), group, name),
            0, 0, kw);
    }
    if(tranger2_keys_file_delete(gobj, path) < 0) {
        // Error already logged
        return msg_iev_build_response(gobj, -1,
            empty_string(group)?
                json_sprintf("%s: cannot delete the keys %s (see the log)", gobj_yuno_role_plus_name(), name):
                json_sprintf("%s: cannot delete the keys of the group %s of %s (see the log)",
                    gobj_yuno_role_plus_name(), group, name),
            0, 0, kw);
    }

    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INFO,
        "msg",          "%s", "Keys of a store deleted: the records encrypted with them cannot be read any more",
        "name",         "%s", name,
        "group",        "%s", group,
        "path",         "%s", path,
        NULL
    );
    /*
     *  The file is gone, the keys in the memory of a running yuno are
     *  not: it goes on reading AND WRITING with them, and what it writes
     *  from now on is lost when it stops. The answer says how to end
     *  that: reload-keys forgets the keys of the groups, and it keeps the
     *  keys of the store when their file does not load.
     *
     *  The records of a group have the keys of the group, not these ones:
     *  a store thought to be gone is still read with them.
     */
    char left[256] = "";
    int groups = empty_string(group)? groups_with_keys(gobj, name): 0;
    if(groups > 0) {
        snprintf(left, sizeof(left),
            ". THE KEYS OF %d GROUPS OF IT ARE STILL HERE, and they open the records of those groups: list-store-keys name=<name>, then delete-store-key name=<name> group=<group> force=1 for each one",
            groups
        );
    } else if(groups < 0) {
        snprintf(left, sizeof(left),    // Error already logged
            ". The directory of the keys of its groups cannot be read (see the log): they can be still here"
        );
    }
    return msg_iev_build_response(gobj, 0,
        empty_string(group)?
            json_sprintf("%s: keys %s deleted. A yuno that has them in memory goes on reading AND WRITING its store with them until it stops, and reload-keys does not end that (a file that does not load changes nothing). Every record it writes from now on is lost for good: stop the yuno now%s",
                gobj_yuno_role_plus_name(), name, left):
            json_sprintf("%s: keys of the group %s of %s deleted. A yuno that has them in memory goes on reading AND WRITING the records of the group with them, and every record it writes from now on is lost for good: reload-keys in its tranger now (it forgets the keys of the groups), or stop the yuno. The group is then locked, with groups_autocreate too, until create-store-key makes its keys again",
                gobj_yuno_role_plus_name(), group, name),
        0, 0, kw);
}

/***************************************************************************
 *  Why this agent has no wraps of keys, for the answer of its command:
 *  mbedTLS has no ML-KEM. NULL: it has them.
 ***************************************************************************/
PRIVATE json_t *why_no_wrap(hgobj gobj)
{
#if defined(CONFIG_HAVE_OPENSSL)
    return NULL;
#else
    return json_sprintf("%s: the wrap of the keys needs OpenSSL, and this agent is built with mbedTLS alone",
        gobj_yuno_role_plus_name()
    );
#endif
}

/***************************************************************************
 *  The path of the private key of this node for the wraps of keys:
 *  <store_keys_dir>/.wrap/node.private, its directory made (0700).
 *  NULL (logged) when it cannot be.
 ***************************************************************************/
PRIVATE char *node_wrap_private_path(hgobj gobj, char *bf, size_t bfsize)
{
    char dir[PATH_MAX];
    const char *keys_dir = gobj_read_str_attr(gobj, "store_keys_dir");
    if(!build_path(dir, sizeof(dir), keys_dir, ".wrap", NULL) ||
            !build_path(bf, bfsize, dir, "node.private", NULL)) {
        return NULL;    // Error already logged
    }
    if(mkrdir(keys_dir, 0700) < 0 || mkrdir(dir, 0700) < 0) {
        return NULL;    // Error already logged
    }
    return bf;
}

/***************************************************************************
 *  Command: node-wrap-key
 ***************************************************************************/
PRIVATE json_t *cmd_node_wrap_key(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    json_t *why = why_no_wrap(gobj);
    if(why) {
        return msg_iev_build_response(gobj, -1, why, 0, 0, kw);
    }
    char path[PATH_MAX];
    if(!node_wrap_private_path(gobj, path, sizeof(path))) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: cannot make the directory of the wrap key (see the log)", gobj_yuno_role_plus_name()),
            0, 0, kw);
    }
    json_t *jn_public;
    if(access(path, F_OK) == 0) {
        jn_public = tranger2_wrap_public_key(gobj, path);
    } else {
        jn_public = tranger2_wrap_keypair_create(gobj, path);
        if(jn_public) {
            gobj_log_info(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INFO,
                "msg",          "%s", "Wrap key of the node created",
                "path",         "%s", path,
                NULL
            );
        }
    }
    if(!jn_public) {
        // Error already logged
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: no wrap key of the node (see the log)", gobj_yuno_role_plus_name()),
            0, 0, kw);
    }
    return msg_iev_build_response(gobj, 0, 0, 0, jn_public, kw);
}

/***************************************************************************
 *  Command: export-store-key
 ***************************************************************************/
PRIVATE json_t *cmd_export_store_key(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *name = kw_get_str(gobj, kw, "name", "", 0);
    const char *group = kw_get_str(gobj, kw, "group", "", 0);
    json_t *jn_recipient = kw_get_dict(gobj, kw, "recipient", 0, 0);
    char path[PATH_MAX];
    json_t *why = why_no_wrap(gobj);
    if(why || !store_key_path(gobj, name, group, path, sizeof(path), &why)) {
        return msg_iev_build_response(gobj, -1, why, 0, 0, kw);
    }
    if(!jn_recipient) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: recipient, the public key that node-wrap-key of the other node answers",
                gobj_yuno_role_plus_name()),
            0, 0, kw);
    }
    /*
     *  A public key is not a secret, and it is not authentic either: the
     *  one that arrives can be another one's. Its fingerprint, read on
     *  the node of the recipient, says that it is the right one.
     */
    const char *fingerprint = kw_get_str(gobj, kw, "fingerprint", "", 0);
    if(empty_string(fingerprint)) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: fingerprint, the one that node-wrap-key says on the node of the recipient: read it there, not where the public key came from",
                gobj_yuno_role_plus_name()),
            0, 0, kw);
    }
    json_object_set_new(jn_recipient, "fingerprint", json_string(fingerprint));
    if(access(path, F_OK) != 0) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: no keys %s (list-store-keys)", gobj_yuno_role_plus_name(), name),
            0, 0, kw);
    }

    json_t *jn_wrapped = tranger2_keys_file_wrap(gobj, path, jn_recipient);
    if(!jn_wrapped) {
        // Error already logged
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: the keys %s are not wrapped: the recipient is not a public key of a wrap, or it is not the one of the fingerprint (see the log)",
                gobj_yuno_role_plus_name(), name),
            0, 0, kw);
    }
    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INFO,
        "msg",          "%s", "Keys of a store wrapped for a recipient",
        "name",         "%s", name,
        "group",        "%s", group,
        "recipient_fingerprint", "%s", kw_get_str(gobj, jn_wrapped, "recipient_fingerprint", "", 0),
        "keys_fingerprint", "%s", kw_get_str(gobj, jn_wrapped, "keys_fingerprint", "", 0),
        NULL
    );
    return msg_iev_build_response(gobj, 0,
        json_sprintf("%s: keys %s wrapped: only the private key of the recipient opens them (import-store-key wrapped=)",
            gobj_yuno_role_plus_name(), name),
        0, jn_wrapped, kw);
}

/***************************************************************************
 *  Command: import-store-key
 ***************************************************************************/
PRIVATE json_t *cmd_import_store_key(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *name = kw_get_str(gobj, kw, "name", "", 0);
    const char *group = kw_get_str(gobj, kw, "group", "", 0);
    json_t *jn_wrapped = kw_get_dict(gobj, kw, "wrapped", 0, 0);
    char path[PATH_MAX];
    char private_path[PATH_MAX];
    json_t *why = why_no_wrap(gobj);
    if(why || !store_key_path(gobj, name, group, path, sizeof(path), &why)) {
        return msg_iev_build_response(gobj, -1, why, 0, 0, kw);
    }
    if(!jn_wrapped) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: wrapped, the keys that export-store-key of the other node answered",
                gobj_yuno_role_plus_name()),
            0, 0, kw);
    }
    if(access(path, F_OK) == 0) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: the keys %s exist, and keys are never replaced", gobj_yuno_role_plus_name(), name),
            0, 0, kw);
    }
    if(!node_wrap_private_path(gobj, private_path, sizeof(private_path)) ||
            access(private_path, F_OK) != 0) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: this node has no wrap key: nothing was wrapped for it (node-wrap-key)",
                gobj_yuno_role_plus_name()),
            0, 0, kw);
    }

    char dir[PATH_MAX];
    snprintf(dir, sizeof(dir), "%s", path);
    char *slash = strrchr(dir, '/');
    if(slash) {
        *slash = 0;
    }
    if(!empty_string(group) && mkrdir(dir, 0700) < 0) {
        // Error already logged
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: cannot make %s: %s", gobj_yuno_role_plus_name(), dir, strerror(errno)),
            0, 0, kw);
    }

    json_t *jn_info = tranger2_keys_file_unwrap(gobj, jn_wrapped, private_path, path);
    if(!jn_info) {
        // Error already logged
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: nothing was made: the wrapped keys do not open with the wrap key of this node, "
                "or other keys were deleted here under this name (see the log)",
                gobj_yuno_role_plus_name()),
            0, 0, kw);
    }
    json_object_set_new(jn_info, "name", json_string(name));
    json_object_set_new(jn_info, "path", json_string(path));
    if(!empty_string(group)) {
        json_object_set_new(jn_info, "group", json_string(group));
    }
    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INFO,
        "msg",          "%s", "Keys of a store imported",
        "name",         "%s", name,
        "group",        "%s", group,
        "path",         "%s", path,
        NULL
    );
    return msg_iev_build_response(gobj, 0,
        json_sprintf("%s: keys %s imported", gobj_yuno_role_plus_name(), name),
        0, jn_info, kw);
}

/***************************************************************************
 *  Command: delete-cert
 ***************************************************************************/
PRIVATE json_t *cmd_delete_cert(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *name = kw_get_str(gobj, kw, "name", "", 0);
    BOOL force = kw_get_bool(gobj, kw, "force", 0, 0);
    if(empty_string(name) || !request_value_ok(name) || strchr(name, ' ') || strchr(name, '/') ||
            name[0] == '.' || strstr(name, "..")) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: a name of [A-Za-z0-9._-]", gobj_yuno_role_plus_name()), 0, 0, kw);
    }

    /*
     *  Who uses it: the row of the store, or the one of a certificate that
     *  is named and not there (`missing`). nginx can read a lineage of
     *  certbot from /etc/letsencrypt/live/<name>/ with no copy in the store.
     */
    json_t *jn_unread = json_array();
    json_t *jn_rows = build_certs_inventory(gobj, 21, jn_unread);
    if(!jn_rows) {
        JSON_DECREF(jn_unread)
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: a path of the certificates is too long", gobj_yuno_role_plus_name()), 0, 0, kw);
    }
    BOOL found = FALSE;
    json_t *jn_used_by = json_array();
    size_t idx;
    json_t *row;
    json_array_foreach(jn_rows, idx, row) {
        if(strcmp(kw_get_str(gobj, row, "name", "", 0), name) == 0 &&
                strcmp(kw_get_str(gobj, row, "store", "", 0), "node") == 0) {
            if(strcmp(kw_get_str(gobj, row, "status", "", 0), "missing") != 0) {
                found = TRUE;
            }
            json_array_extend(jn_used_by, json_object_get(row, "used_by"));
        }
    }
    JSON_DECREF(jn_rows)

    /*
     *  Is it a lineage of certbot
     */
    BOOL of_certbot = FALSE;
    BOOL certbot_not_known = FALSE;
    char why[512] = "";
    json_t *jn_lineages = certbot_lineages(gobj, why, sizeof(why));
    if(jn_lineages) {
        of_certbot = json_object_get(jn_lineages, name)? TRUE : FALSE;
        JSON_DECREF(jn_lineages)
    } else if(access(NODE_CERTS_PROGRAM, X_OK) == 0) {
        certbot_not_known = TRUE;   // Error already logged
    }

    if(!found && !of_certbot) {
        JSON_DECREF(jn_unread)
        JSON_DECREF(jn_used_by)
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: no certificate %s in the store (info-certs)%s%s", gobj_yuno_role_plus_name(), name,
                certbot_not_known? ", and those of certbot are not known: " : "", certbot_not_known? why : ""),
            0, 0, kw);
    }
    if(json_array_size(jn_used_by) > 0 && !force) {
        char *users = json2uglystr(jn_used_by);
        json_t *resp = msg_iev_build_response(gobj, -1,
            json_sprintf("%s: %s is used by %s: change them first, or force=1", gobj_yuno_role_plus_name(),
                name, users? users : "?"),
            0, 0, kw);
        GBMEM_FREE(users)
        JSON_DECREF(jn_unread)
        JSON_DECREF(jn_used_by)
        return resp;
    }
    JSON_DECREF(jn_used_by)
    char *unread = unread_webserver_confs(gobj, jn_unread);
    JSON_DECREF(jn_unread)
    if(unread && !force) {
        json_t *resp = msg_iev_build_response(gobj, -1,
            json_sprintf("%s: files of the web server not read, so who uses %s is not known: %s. "
                "force=1 to delete it anyway", gobj_yuno_role_plus_name(), name, unread),
            0, 0, kw);
        GBMEM_FREE(unread)
        return resp;
    }
    GBMEM_FREE(unread)

    /*
     *  Asked last: where yuneta cannot use sudo it is never known, and the
     *  force=1 is then given knowing that nobody uses the certificate
     */
    if(certbot_not_known && !force) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: nobody uses %s, but is it of certbot? Not known, nothing deleted: %s. "
                "force=1 to delete it from the store", gobj_yuno_role_plus_name(), name, why),
            0, 0, kw);
    }

    if(of_certbot) {
        /*
         *  Root deletes it, and its copies
         */
        char request[512];
        snprintf(request, sizeof(request), "action=delete\ncert_name=%s\n", name);
        return start_certs_job(gobj, kw, "delete-cert", request);
    }

    /*
     *  Only in the store: kept in .deleted/<name>@<time>/, out of the way
     */
    const char *store_dir = gobj_read_str_attr(gobj, "cert_sync_store_dir");
    char stamp[40];
    utc_stamp(stamp, sizeof(stamp));
    char keep_name[NAME_MAX + 1];
    snprintf(keep_name, sizeof(keep_name), "%s@%s", name, stamp);
    char deleted_dir[PATH_MAX];
    char keep_dir[PATH_MAX];
    if(!build_path(deleted_dir, sizeof(deleted_dir), store_dir, ".deleted", NULL) ||
            !build_path(keep_dir, sizeof(keep_dir), deleted_dir, keep_name, NULL)) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: a path too long", gobj_yuno_role_plus_name()), 0, 0, kw);
    }
    mkdir(deleted_dir, 0700);
    if(mkdir(keep_dir, 0700) != 0) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: cannot make %s: %s", gobj_yuno_role_plus_name(), keep_dir, strerror(errno)),
            0, 0, kw);
    }
    const char *files[][2] = {{"", ".crt"}, {"", ".chain"}, {"private", ".key"}};
    int moved = 0;
    for(size_t i = 0; i < ARRAY_SIZE(files); i++) {
        char file_name[NAME_MAX + 1];
        snprintf(file_name, sizeof(file_name), "%s%s", name, files[i][1]);
        char from[PATH_MAX];
        char to[PATH_MAX];
        if(!build_path(from, sizeof(from), store_dir, files[i][0], file_name, NULL) ||
                !build_path(to, sizeof(to), keep_dir, file_name, NULL)) {
            continue;   // Error already logged
        }
        if(rename(from, to) == 0) {
            moved++;
        }
    }
    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INFO,
        "msg",          "%s", "A certificate of the store deleted",
        "name",         "%s", name,
        "kept_in",      "%s", keep_dir,
        "files",        "%d", moved,
        NULL
    );
    return msg_iev_build_response(gobj, 0,
        json_sprintf("%s: %s deleted from the store (%d files kept in %s)", gobj_yuno_role_plus_name(),
            name, moved, keep_dir),
        0, 0, kw);
}

/***************************************************************************
 *  A file given in base64 by a command, written in `path`. -1 with `why`
 ***************************************************************************/
PRIVATE int write_base64_file(hgobj gobj, const char *b64, const char *path, char *why, size_t why_size)
{
    gbuffer_t *gbuf = gbuffer_base64_to_binary_from_peer(gobj, b64, strlen(b64));
    if(!gbuf) {
        snprintf(why, why_size, "%s", "not base64");
        return -1;
    }
    int ret = write_file_atomically(path, gbuffer_cur_rd_pointer(gbuf), gbuffer_leftbytes(gbuf), why, why_size);
    GBUFFER_DECREF(gbuf)
    return ret;
}

/***************************************************************************
 *  Command: install-cert
 ***************************************************************************/
PRIVATE json_t *cmd_install_cert(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *name = kw_get_str(gobj, kw, "name", "", 0);
    const char *crt64 = kw_get_str(gobj, kw, "crt64", "", 0);
    const char *key64 = kw_get_str(gobj, kw, "key64", "", 0);
    const char *chain64 = kw_get_str(gobj, kw, "chain64", "", 0);
    BOOL replace = kw_get_bool(gobj, kw, "replace", 0, 0);
    if(empty_string(name) || !request_value_ok(name) || strchr(name, ' ') || strchr(name, '/') ||
            strchr(name, '*') || strchr(name, '@') || name[0] == '.' || strstr(name, "..")) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: a name of [A-Za-z0-9._-]", gobj_yuno_role_plus_name()), 0, 0, kw);
    }
    if(empty_string(crt64) || empty_string(key64)) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: install-cert name=<name> crt64=<the certificate> key64=<its key> [chain64=]",
                gobj_yuno_role_plus_name()),
            0, 0, kw);
    }

    char why[512] = "";
    json_t *jn_lineages = certbot_lineages(gobj, why, sizeof(why));
    BOOL certbot_not_known = !jn_lineages && access(NODE_CERTS_PROGRAM, X_OK) == 0;   // Error already logged
    BOOL of_certbot = jn_lineages && json_object_get(jn_lineages, name);
    JSON_DECREF(jn_lineages)
    if(of_certbot) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: certbot has a certificate %s: the next sync writes over it. Use another name",
                gobj_yuno_role_plus_name(), name),
            0, 0, kw);
    }

    const char *store_dir = gobj_read_str_attr(gobj, "cert_sync_store_dir");
    char crt_name[NAME_MAX + 1];
    char key_name[NAME_MAX + 1];
    char chain_name[NAME_MAX + 1];
    snprintf(crt_name, sizeof(crt_name), "%s.crt", name);
    snprintf(key_name, sizeof(key_name), "%s.key", name);
    snprintf(chain_name, sizeof(chain_name), "%s.chain", name);
    char crt_path[PATH_MAX], key_path[PATH_MAX], chain_path[PATH_MAX], key_dir[PATH_MAX];
    char tmp_crt[PATH_MAX], tmp_key[PATH_MAX], tmp_chain[PATH_MAX];
    if(!build_path(crt_path, sizeof(crt_path), store_dir, crt_name, NULL) ||
            !build_path(key_dir, sizeof(key_dir), store_dir, "private", NULL) ||
            !build_path(key_path, sizeof(key_path), key_dir, key_name, NULL) ||
            !build_path(chain_path, sizeof(chain_path), store_dir, chain_name, NULL)) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: a path too long", gobj_yuno_role_plus_name()), 0, 0, kw);
    }
    if(access(crt_path, F_OK) == 0 && !replace) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: the store has %s: replace=1 to replace it", gobj_yuno_role_plus_name(), name),
            0, 0, kw);
    }
    snprintf(tmp_crt, sizeof(tmp_crt), NODE_CERTS_DIR "/.install-%d.crt", (int)getpid());
    snprintf(tmp_key, sizeof(tmp_key), NODE_CERTS_DIR "/.install-%d.key", (int)getpid());
    snprintf(tmp_chain, sizeof(tmp_chain), NODE_CERTS_DIR "/.install-%d.chain", (int)getpid());
    make_node_certs_dir(gobj);  // Error already logged: the write below says it

    /*
     *  Checked before anything moves: the certificate, its key, the pair,
     *  the chain
     */
    json_t *jn_cert = NULL;
    json_t *jn_key = NULL;
    json_t *jn_chain = NULL;
    const char *refusal = NULL;
    if(write_base64_file(gobj, crt64, tmp_crt, why, sizeof(why)) < 0 ||
            !(jn_cert = ytls_read_cert_file(gobj, tmp_crt, NULL))) {
        refusal = "crt64 is not a certificate";
    } else if(write_base64_file(gobj, key64, tmp_key, why, sizeof(why)) < 0 ||
            (chmod(tmp_key, 0600), !(jn_key = ytls_read_key_file(gobj, tmp_key, NULL)))) {
        refusal = "key64 is not a key that can be read (an encrypted one is not)";
    } else if(strcmp(kw_get_str(gobj, jn_cert, "spki_sha256", "?", 0), kw_get_str(gobj, jn_key, "spki_sha256", "", 0)) != 0) {
        refusal = "the key is not the key of the certificate";
    } else if(!empty_string(chain64) && (write_base64_file(gobj, chain64, tmp_chain, why, sizeof(why)) < 0 ||
            !(jn_chain = ytls_read_cert_file(gobj, tmp_chain, NULL)))) {
        refusal = "chain64 is not a certificate";
    }
    json_t *jn_data = jn_cert? json_pack("{s:s, s:O, s:O, s:O}",
        "name", name,
        "cn", json_object_get(jn_cert, "cn")? json_object_get(jn_cert, "cn") : json_null(),
        "dns_names", json_object_get(jn_cert, "dns_names"),
        "not_after", json_object_get(jn_cert, "not_after")) : NULL;
    JSON_DECREF(jn_cert)
    JSON_DECREF(jn_key)
    JSON_DECREF(jn_chain)
    if(refusal) {
        unlink(tmp_crt);
        unlink(tmp_key);
        unlink(tmp_chain);
        JSON_DECREF(jn_data)
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: install-cert %s: %s", gobj_yuno_role_plus_name(), name, refusal), 0, 0, kw);
    }

    /*
     *  In place: the key first, the .crt (what the sync watches) last
     */
    mkdir(key_dir, 0700);   // there already, mostly
    int ret = rename(tmp_key, key_path);
    if(ret == 0 && !empty_string(chain64)) {
        ret = rename(tmp_chain, chain_path);
    }
    if(ret == 0) {
        ret = rename(tmp_crt, crt_path);
    }
    int errno_ = errno;
    unlink(tmp_crt);
    unlink(tmp_key);
    unlink(tmp_chain);
    if(ret != 0) {
        JSON_DECREF(jn_data)
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot put a certificate in the store",
            "name",         "%s", name,
            "errno",        "%d", errno_,
            "serrno",       "%s", strerror(errno_),
            NULL
        );
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: install-cert %s: cannot move it in place: %s (see the log)",
                gobj_yuno_role_plus_name(), name, strerror(errno_)),
            0, 0, kw);
    }

    cert_sync_broadcast_reload(gobj);
    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INFO,
        "msg",          "%s", "A certificate put in the store",
        "name",         "%s", name,
        NULL
    );
    return msg_iev_build_response(gobj, 0,
        json_sprintf("%s: %s in the store, its key is its pair; the yunos and the web server reloaded%s",
            gobj_yuno_role_plus_name(), name, certbot_not_known?
                ". The certificates of certbot are not known (see the log): if it has one of this name, "
                "the next sync writes over it" : ""),
        0, jn_data, kw);
}

#define GUI_PREVIOUS_KEEP       3
#define GUI_MAX_BYTES           ((json_int_t)512*1024*1024)     // of a bundle, compressed
#define GUI_MAX_UNPACKED_BYTES  ((json_int_t)2*1024*1024*1024)  // of a bundle, unpacked
#define GUI_MAX_ENTRIES         20000       // files and directories of a bundle
#define GUI_KEEP_FREE_PERCENT   5           // of the disk, that upload-gui does not use
#define GUI_UPLOAD_STALE_S      (60*60)     // an upload with no new part in this time was left

/***************************************************************************
 *  The previous versions of a SPA, newest first: names .<fqdn>.prev-<stamp>
 ***************************************************************************/
PRIVATE json_t *gui_previous_versions(const char *gui_dir, const char *fqdn)
{
    json_t *jn_names = json_array();
    DIR *d = opendir(gui_dir);
    if(d) {
        struct dirent *de;
        while((de = readdir(d)) != NULL) {
            const char *kind = gui_entry_kind(de->d_name, fqdn);
            if(kind && strcmp(kind, "previous") == 0) {
                size_t idx;
                for(idx = 0; idx < json_array_size(jn_names); idx++) {
                    if(strcmp(de->d_name, json_string_value(json_array_get(jn_names, idx))) > 0) {
                        break;
                    }
                }
                json_array_insert_new(jn_names, idx, json_string(de->d_name));
            }
        }
        closedir(d);
    }
    return jn_names;
}

/***************************************************************************
 *  Exchange two directories in one step, or move `from` to `to` when `to`
 *  is not there. The old content of `to` is then in `from`.
 ***************************************************************************/
PRIVATE int exchange_dirs(const char *from, const char *to, BOOL *exchanged, char *why, size_t why_size)
{
    *exchanged = FALSE;
    if(access(to, F_OK) == 0) {
        if(renameat2(AT_FDCWD, from, AT_FDCWD, to, RENAME_EXCHANGE) != 0) {
            snprintf(why, why_size, "renameat2(RENAME_EXCHANGE) failed: %s", strerror(errno));
            return -1;
        }
        *exchanged = TRUE;
        return 0;
    }
    if(rename(from, to) != 0) {
        snprintf(why, why_size, "rename failed: %s", strerror(errno));
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  Keep the newest GUI_PREVIOUS_KEEP previous versions of a SPA
 ***************************************************************************/
PRIVATE void gui_prune_previous(hgobj gobj, const char *gui_dir, const char *fqdn)
{
    json_t *jn_prev = gui_previous_versions(gui_dir, fqdn);
    for(size_t i = GUI_PREVIOUS_KEEP; i < json_array_size(jn_prev); i++) {
        char path[PATH_MAX];
        if(build_path(path, sizeof(path), gui_dir, json_string_value(json_array_get(jn_prev, i)), NULL) &&
                quotable_path(path)) {
            remove_tree(gobj, path);    // Error already logged
        }
    }
    JSON_DECREF(jn_prev)
}

/***************************************************************************
 *  What upload-gui can use of the disk of `gui_dir`: what is free but
 *  GUI_KEEP_FREE_PERCENT of it. -1 when it is not known (logged)
 ***************************************************************************/
typedef struct {
    json_int_t bytes;
    json_int_t block;       // a file takes whole blocks
    json_int_t inodes;      // -1: a filesystem with no count of them (btrfs)
} gui_room_t;

PRIVATE json_int_t free_but_reserve(json_int_t total, json_int_t available)
{
    json_int_t room = available - (total / 100) * GUI_KEEP_FREE_PERCENT;
    return room > 0? room : 0;
}

PRIVATE int gui_disk_room(hgobj gobj, const char *gui_dir, gui_room_t *room)
{
    struct statvfs vfs;
    if(statvfs(gui_dir, &vfs) != 0) {
        int errno_ = errno;
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot read the free space of the directory of the SPAs",
            "path",         "%s", gui_dir,
            "errno",        "%d", errno_,
            "serrno",       "%s", strerror(errno_),
            NULL
        );
        return -1;
    }
    room->block = (json_int_t)(vfs.f_frsize? vfs.f_frsize : vfs.f_bsize);
    room->bytes = free_but_reserve((json_int_t)vfs.f_blocks, (json_int_t)vfs.f_bavail) * room->block;
    room->inodes = vfs.f_files == 0? -1 :
        free_but_reserve((json_int_t)vfs.f_files, (json_int_t)vfs.f_favail);
    return 0;
}

/***************************************************************************
 *  Remove the uploads of other SPAs that were left with no end
 ***************************************************************************/
PRIVATE void gui_remove_left_uploads(hgobj gobj, const char *gui_dir, const char *upload_name)
{
    DIR *d = opendir(gui_dir);
    if(!d) {
        return; // the write of the part says it
    }
    time_t now = time(NULL);
    struct dirent *de;
    while((de = readdir(d)) != NULL) {
        size_t len = strlen(de->d_name);
        if(strncmp(de->d_name, ".upload-", 8) != 0 || len < 7 + 8 ||
                strcmp(de->d_name + len - 7, ".tar.gz") != 0 ||
                strcmp(de->d_name, upload_name) == 0) {
            continue;
        }
        struct stat st;
        if(fstatat(dirfd(d), de->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0 || !S_ISREG(st.st_mode) ||
                now - st.st_mtime < GUI_UPLOAD_STALE_S) {
            continue;
        }
        int ret = unlinkat(dirfd(d), de->d_name, 0);
        int errno_ = errno;
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "An upload of a SPA left with no end is removed",
            "name",         "%s", de->d_name,
            "size",         "%lld", (long long)st.st_size,
            "result",       "%s", ret == 0? "removed" : strerror(errno_),
            NULL
        );
    }
    closedir(d);
}

/***************************************************************************
 *  A number that a command of the shell writes. -1 with `why`
 ***************************************************************************/
PRIVATE json_int_t count_of_bundle(hgobj gobj, const char *command, char *why, size_t why_size)
{
    char out[256];
    int rc = run_shell_ms(command, gobj_read_integer_attr(gobj, "timeout_unpack_gui"), out, sizeof(out));
    if(rc != 0) {
        snprintf(why, why_size, "cannot measure the bundle: %s", out);
        return -1;
    }
    return atoll(out);
}

/***************************************************************************
 *  Does the bundle fit, unpacked? Its bytes and its entries are counted,
 *  up to the most that it can have. A file takes whole blocks and an inode,
 *  so many small files take more disk than their bytes. FALSE with `why`
 ***************************************************************************/
PRIVATE BOOL gui_bundle_fits(hgobj gobj, const char *gui_dir, const char *upload, char *why, size_t why_size)
{
    gui_room_t room;
    if(gui_disk_room(gobj, gui_dir, &room) < 0) {
        snprintf(why, why_size, "%s", "the free space of the disk is not known (see the log)");
        return FALSE;   // Error already logged
    }
    json_int_t max = room.bytes < GUI_MAX_UNPACKED_BYTES? room.bytes : GUI_MAX_UNPACKED_BYTES;
    char command[PATH_MAX + 128];
    snprintf(command, sizeof(command), "gzip -dc '%s' 2>/dev/null | head -c %lld | wc -c",
        upload, (long long)max + 1);
    json_int_t bytes = count_of_bundle(gobj, command, why, why_size);
    if(bytes < 0) {
        return FALSE;
    }
    if(bytes > max) {
        snprintf(why, why_size, "unpacked, it is over %lld MB: %s", (long long)(max / (1024*1024)),
            max < GUI_MAX_UNPACKED_BYTES? "the room of the disk" : "the most that a bundle can have");
        return FALSE;
    }

    snprintf(command, sizeof(command), "tar -tzf '%s' 2>/dev/null | head -n %d | wc -l",
        upload, GUI_MAX_ENTRIES + 1);
    json_int_t entries = count_of_bundle(gobj, command, why, why_size);
    if(entries < 0) {
        return FALSE;
    }
    if(entries > GUI_MAX_ENTRIES) {
        snprintf(why, why_size, "it has over %d files and directories: the most that a bundle can have",
            GUI_MAX_ENTRIES);
        return FALSE;
    }
    if(bytes + entries * room.block > room.bytes) {
        snprintf(why, why_size, "unpacked, its %lld files and directories can take %lld MB: over the room of the disk, %lld MB",
            (long long)entries, (long long)((bytes + entries * room.block) / (1024*1024)),
            (long long)(room.bytes / (1024*1024)));
        return FALSE;
    }
    if(room.inodes >= 0 && entries > room.inodes) {
        snprintf(why, why_size, "it has %lld files and directories, and the disk has room for %lld more (inodes)",
            (long long)entries, (long long)room.inodes);
        return FALSE;
    }
    return TRUE;
}

/***************************************************************************
 *  Command: upload-gui
 ***************************************************************************/
PRIVATE json_t *cmd_upload_gui(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *fqdn = kw_get_str(gobj, kw, "fqdn", "", 0);
    const char *sha = kw_get_str(gobj, kw, "sha256", "", 0);
    json_int_t size = kw_get_int(gobj, kw, "size", 0, 0);
    json_int_t offset = kw_get_int(gobj, kw, "offset", 0, 0);
    const char *content64 = kw_get_str(gobj, kw, "content64", "", 0);
    const char *gui_dir = gobj_read_str_attr(gobj, "gui_dir");
    char why[512] = "";

    if(!gui_fqdn_ok(fqdn, why, sizeof(why))) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: upload-gui: %s", gobj_yuno_role_plus_name(), why), 0, 0, kw);
    }
    if(strlen(sha) != SHA256_HEX_LEN || size <= 0 || size > GUI_MAX_BYTES || offset < 0 || offset >= size ||
            empty_string(content64)) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: upload-gui fqdn=<fqdn> sha256=<of the tar.gz> size=<bytes, 512 MB at most> "
                "offset=<0, or what was sent> content64=<this part>", gobj_yuno_role_plus_name()),
            0, 0, kw);
    }
    char upload_name[NAME_MAX + 64];  // fqdn of 200 at most: it fits in NAME_MAX
    snprintf(upload_name, sizeof(upload_name), ".upload-%s.tar.gz", fqdn);
    char upload[PATH_MAX];
    char target[PATH_MAX];
    if(!build_path(upload, sizeof(upload), gui_dir, upload_name, NULL) ||
            !build_path(target, sizeof(target), gui_dir, fqdn, NULL) ||
            !quotable_path(upload) || !quotable_path(target)) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: upload-gui: a path too long", gobj_yuno_role_plus_name()), 0, 0, kw);
    }

    /*
     *  This part, at its offset
     */
    gbuffer_t *gbuf = gbuffer_base64_to_binary_from_peer(gobj, content64, strlen(content64));
    if(!gbuf) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: upload-gui: content64 is not base64", gobj_yuno_role_plus_name()), 0, 0, kw);
    }
    size_t part = gbuffer_leftbytes(gbuf);
    struct stat st;
    json_int_t have = (lstat(upload, &st) == 0 && S_ISREG(st.st_mode))? (json_int_t)st.st_size : 0;
    if(offset != 0 && offset != have) {
        GBUFFER_DECREF(gbuf)
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: upload-gui: offset %lld, but %lld bytes are here: send from %lld, or from 0",
                gobj_yuno_role_plus_name(), (long long)offset, (long long)have, (long long)have),
            0, 0, kw);
    }
    if(offset + (json_int_t)part > size) {
        GBUFFER_DECREF(gbuf)
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: upload-gui: this part goes past size", gobj_yuno_role_plus_name()), 0, 0, kw);
    }
    if(offset == 0) {
        gui_remove_left_uploads(gobj, gui_dir, upload_name);
        gui_room_t room;
        if(gui_disk_room(gobj, gui_dir, &room) == 0 && size > room.bytes) {    // not known: the write says it
            GBUFFER_DECREF(gbuf)
            return msg_iev_build_response(gobj, -1,
                json_sprintf("%s: upload-gui %s: no room for %lld bytes in %s: %lld can be used "
                    "(%d%% of the disk stays free)", gobj_yuno_role_plus_name(), fqdn,
                    (long long)size, gui_dir, (long long)room.bytes, GUI_KEEP_FREE_PERCENT),
                0, 0, kw);
        }
    }
    int fd = open(upload, O_WRONLY|O_CREAT|O_CLOEXEC|O_NOFOLLOW|(offset == 0? O_TRUNC : O_APPEND), 0600);
    BOOL written = FALSE;
    if(fd >= 0) {
        size_t done = 0;
        const char *p = gbuffer_cur_rd_pointer(gbuf);
        while(done < part) {
            ssize_t w = write(fd, p + done, part - done);
            if(w < 0) {
                if(errno == EINTR) {
                    continue;
                }
                break;
            }
            done += (size_t)w;
        }
        written = done == part;
        close(fd);
    }
    GBUFFER_DECREF(gbuf)
    if(!written) {
        unlink(upload);
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: upload-gui: cannot write %s: %s", gobj_yuno_role_plus_name(), upload, strerror(errno)),
            0, 0, kw);
    }
    if(offset + (json_int_t)part < size) {
        return msg_iev_build_response(gobj, 0,
            json_sprintf("%s: upload-gui %s: %lld of %lld bytes", gobj_yuno_role_plus_name(), fqdn,
                (long long)(offset + (json_int_t)part), (long long)size),
            0, json_pack("{s:I, s:I}", "received", offset + (json_int_t)part, "size", size), kw);
    }

    /*
     *  The last part: the whole file checked, unpacked, exchanged
     */
    char hex[SHA256_HEX_LEN + 1] = "";
    if(!sha256_of_file(upload, hex, sizeof(hex), why, sizeof(why))) {
        unlink(upload);
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: upload-gui %s: cannot read what arrived: %s", gobj_yuno_role_plus_name(), fqdn, why),
            0, 0, kw);
    }
    if(strcmp(hex, sha) != 0) {
        unlink(upload);
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: upload-gui %s: the sha256 of what arrived is '%s', not the one given: send it again",
                gobj_yuno_role_plus_name(), fqdn, hex),
            0, 0, kw);
    }

    char stamp[40];
    utc_stamp(stamp, sizeof(stamp));
    char new_name[NAME_MAX + 64];
    snprintf(new_name, sizeof(new_name), ".%s.new-%s", fqdn, stamp);
    char new_dir[PATH_MAX];
    if(!build_path(new_dir, sizeof(new_dir), gui_dir, new_name, NULL) || !quotable_path(new_dir)) {
        unlink(upload);
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: upload-gui: a path too long", gobj_yuno_role_plus_name()), 0, 0, kw);
    }
    char command[PATH_MAX*6 + 256];
    char out[WEBSERVER_OUTPUT_MAX];
    int rc = -1;
    if(!gui_bundle_fits(gobj, gui_dir, upload, why, sizeof(why))) {
        snprintf(out, sizeof(out), "%s", why);
    } else if(snprintf(command, sizeof(command),
            "mkdir '%s' && chmod 2775 '%s' && tar -xzf '%s' -C '%s' --no-same-owner --no-same-permissions "
            "&& chmod -R ug+rwX,o+rX,o-w '%s' && test -z \"$(find '%s' -type l -print -quit)\" "
            "|| { echo 'a symbolic link in the bundle, or tar failed'; false; }",
            new_dir, new_dir, upload, new_dir, new_dir, new_dir) >= (int)sizeof(command)) {
        snprintf(out, sizeof(out), "%s", "a path too long");
    } else {
        rc = run_shell_ms(command, gobj_read_integer_attr(gobj, "timeout_unpack_gui"), out, sizeof(out));
    }
    unlink(upload);
    if(rc != 0) {
        remove_tree(gobj, new_dir);     // Error already logged
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: upload-gui %s: the bundle is not taken, nothing changed: %s",
                gobj_yuno_role_plus_name(), fqdn, out),
            0, 0, kw);
    }

    BOOL exchanged;
    if(exchange_dirs(new_dir, target, &exchanged, why, sizeof(why)) < 0) {
        remove_tree(gobj, new_dir);     // Error already logged
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot put the new bundle of a SPA in place",
            "fqdn",         "%s", fqdn,
            "why",          "%s", why,
            NULL
        );
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: upload-gui %s: %s", gobj_yuno_role_plus_name(), fqdn, why), 0, 0, kw);
    }
    char prev[PATH_MAX] = "";
    if(exchanged) {
        char prev_name[NAME_MAX + 64];
        snprintf(prev_name, sizeof(prev_name), ".%s.prev-%s", fqdn, stamp);
        if(build_path(prev, sizeof(prev), gui_dir, prev_name, NULL)) {
            rename(new_dir, prev);  // the old version, kept
        }
        gui_prune_previous(gobj, gui_dir, fqdn);
    }
    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INFO,
        "msg",          "%s", "A new bundle of a SPA in place",
        "fqdn",         "%s", fqdn,
        "sha256",       "%s", sha,
        "previous",     "%s", prev,
        NULL
    );
    return msg_iev_build_response(gobj, 0,
        json_sprintf("%s: upload-gui %s: in place%s", gobj_yuno_role_plus_name(), fqdn,
            exchanged? ", the old one kept (rollback-gui)" : ""),
        0, json_pack("{s:s, s:s, s:s}", "fqdn", fqdn, "sha256", sha, "previous", prev), kw);
}

/***************************************************************************
 *  Command: rollback-gui
 ***************************************************************************/
PRIVATE json_t *cmd_rollback_gui(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *fqdn = kw_get_str(gobj, kw, "fqdn", "", 0);
    const char *gui_dir = gobj_read_str_attr(gobj, "gui_dir");
    char why[512] = "";
    if(!gui_fqdn_ok(fqdn, why, sizeof(why))) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: rollback-gui: %s", gobj_yuno_role_plus_name(), why), 0, 0, kw);
    }
    json_t *jn_prev = gui_previous_versions(gui_dir, fqdn);
    if(json_array_size(jn_prev) == 0) {
        JSON_DECREF(jn_prev)
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: rollback-gui: %s has no previous version", gobj_yuno_role_plus_name(), fqdn),
            0, 0, kw);
    }
    char prev[PATH_MAX];
    char target[PATH_MAX];
    BOOL ok = build_path(prev, sizeof(prev), gui_dir, json_string_value(json_array_get(jn_prev, 0)), NULL) &&
        build_path(target, sizeof(target), gui_dir, fqdn, NULL);
    JSON_DECREF(jn_prev)
    BOOL exchanged;
    if(!ok || exchange_dirs(prev, target, &exchanged, why, sizeof(why)) < 0) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: rollback-gui %s: %s", gobj_yuno_role_plus_name(), fqdn, why), 0, 0, kw);
    }
    if(exchanged) {
        // what was in place becomes the newest previous: a second rollback goes forward
        char stamp[40];
        utc_stamp(stamp, sizeof(stamp));
        char newest_name[NAME_MAX + 64];
        char newest[PATH_MAX];
        snprintf(newest_name, sizeof(newest_name), ".%s.prev-%s", fqdn, stamp);
        if(build_path(newest, sizeof(newest), gui_dir, newest_name, NULL)) {
            rename(prev, newest);
        }
    }
    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INFO,
        "msg",          "%s", "The previous bundle of a SPA put back",
        "fqdn",         "%s", fqdn,
        NULL
    );
    return msg_iev_build_response(gobj, 0,
        json_sprintf("%s: rollback-gui %s: the previous version in place", gobj_yuno_role_plus_name(), fqdn),
        0, 0, kw);
}

/***************************************************************************
 *  The configuration files of the web server (webserver_confs()), for
 *  webserver_confs_serving(). What cannot be read goes to `jn_unread`. A
 *  node with no configuration of a web server: an empty list.
 ***************************************************************************/
PRIVATE json_t *read_webserver_confs(hgobj gobj, json_t *jn_unread)
{
    char conf_dir[PATH_MAX];
    if(!build_path(conf_dir, sizeof(conf_dir), gobj_read_str_attr(gobj, "webserver_dir"), "conf", NULL)) {
        json_array_append_new(jn_unread, json_string("conf (a path too long)"));
        return json_array();    // Error already logged
    }
    if(!is_directory(conf_dir)) {
        return json_array();    // a node with no web server
    }
    char why[256] = "";
    json_t *jn_confs = webserver_confs(gobj, conf_dir, why, sizeof(why));
    if(!jn_confs) {
        json_array_append_new(jn_unread, json_sprintf("%s (%s)", conf_dir, why));
        return json_array();
    }
    return jn_confs;
}

/***************************************************************************
 *  Command: delete-gui
 ***************************************************************************/
PRIVATE json_t *cmd_delete_gui(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *fqdn = kw_get_str(gobj, kw, "fqdn", "", 0);
    BOOL force = kw_get_bool(gobj, kw, "force", 0, 0);
    const char *gui_dir = gobj_read_str_attr(gobj, "gui_dir");
    char why[512] = "";
    if(!gui_fqdn_ok(fqdn, why, sizeof(why))) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: delete-gui: %s", gobj_yuno_role_plus_name(), why), 0, 0, kw);
    }
    char target[PATH_MAX];
    if(!build_path(target, sizeof(target), gui_dir, fqdn, NULL) || !quotable_path(target)) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: delete-gui: a path too long", gobj_yuno_role_plus_name()), 0, 0, kw);
    }

    /*
     *  What of it is here
     */
    DIR *d = opendir(gui_dir);
    if(!d) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: delete-gui: cannot read %s: %s", gobj_yuno_role_plus_name(), gui_dir,
                strerror(errno)),
            0, 0, kw);
    }
    json_t *jn_entries = json_array();
    BOOL live = FALSE;
    int previous = 0;
    BOOL upload = FALSE;
    int leftovers = 0;
    struct dirent *de;
    while((de = readdir(d)) != NULL) {
        const char *kind = gui_entry_kind(de->d_name, fqdn);
        if(!kind) {
            continue;
        }
        json_array_append_new(jn_entries, json_string(de->d_name));
        if(strcmp(kind, "live") == 0) {
            live = TRUE;
        } else if(strcmp(kind, "previous") == 0) {
            previous++;
        } else if(strcmp(kind, "upload") == 0) {
            upload = TRUE;
        } else {
            leftovers++;
        }
    }
    closedir(d);
    if(json_array_size(jn_entries) == 0) {
        JSON_DECREF(jn_entries)
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: delete-gui: no SPA %s in %s (list-guis)", gobj_yuno_role_plus_name(), fqdn, gui_dir),
            0, 0, kw);
    }

    /*
     *  Who serves it
     */
    json_t *jn_unread = json_array();
    json_t *jn_confs = read_webserver_confs(gobj, jn_unread);
    json_t *jn_served_by = webserver_confs_serving(jn_confs,
        gobj_read_str_attr(gobj, "webserver_dir"), target, jn_unread);
    JSON_DECREF(jn_confs)
    if(!force && (json_array_size(jn_served_by) > 0 || json_array_size(jn_unread) > 0)) {
        json_t *resp;
        if(json_array_size(jn_served_by) > 0) {
            char *users = json2uglystr(jn_served_by);
            resp = msg_iev_build_response(gobj, -1,
                json_sprintf("%s: delete-gui %s: the web server serves it: %s. "
                    "Delete its vhost first (delete-webserver-conf), or force=1",
                    gobj_yuno_role_plus_name(), fqdn, users? users : "?"),
                0, 0, kw);
            GBMEM_FREE(users);
        } else {
            char *unread = json2uglystr(jn_unread);
            resp = msg_iev_build_response(gobj, -1,
                json_sprintf("%s: delete-gui %s: files of the web server not read, so what they serve "
                    "is not known: %s. force=1 to delete it anyway",
                    gobj_yuno_role_plus_name(), fqdn, unread? unread : "?"),
                0, 0, kw);
            GBMEM_FREE(unread);
        }
        JSON_DECREF(jn_entries)
        JSON_DECREF(jn_unread)
        JSON_DECREF(jn_served_by)
        return resp;
    }
    JSON_DECREF(jn_unread)

    /*
     *  Out of the way of the web server in one step, then removed: a
     *  delete that does not end leaves a .deleting-, which the next one
     *  removes
     */
    if(live) {
        char stamp[40];
        utc_stamp(stamp, sizeof(stamp));
        char deleting_name[NAME_MAX + 64];
        char deleting[PATH_MAX];
        snprintf(deleting_name, sizeof(deleting_name), ".%s.deleting-%s", fqdn, stamp);
        if(!build_path(deleting, sizeof(deleting), gui_dir, deleting_name, NULL) ||
                rename(target, deleting) != 0) {
            int errno_ = errno;
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot take a SPA out of the way of the web server",
                "fqdn",         "%s", fqdn,
                "errno",        "%d", errno_,
                "serrno",       "%s", strerror(errno_),
                NULL
            );
            JSON_DECREF(jn_entries)
            JSON_DECREF(jn_served_by)
            return msg_iev_build_response(gobj, -1,
                json_sprintf("%s: delete-gui %s: cannot move it: %s, nothing changed",
                    gobj_yuno_role_plus_name(), fqdn, strerror(errno_)),
                0, 0, kw);
        }
        size_t idx;
        json_t *jn_entry;
        json_array_foreach(jn_entries, idx, jn_entry) {
            if(strcmp(json_string_value(jn_entry), fqdn) == 0) {
                json_array_set_new(jn_entries, idx, json_string(deleting_name));
                break;
            }
        }
    }

    json_t *jn_removed = json_array();
    json_t *jn_failed = json_array();
    size_t idx;
    json_t *jn_entry;
    json_array_foreach(jn_entries, idx, jn_entry) {
        const char *name = json_string_value(jn_entry);
        char path[PATH_MAX];
        char command[PATH_MAX + 32];
        char out[512];
        int rc = -1;
        if(!build_path(path, sizeof(path), gui_dir, name, NULL) || !quotable_path(path)) {
            snprintf(out, sizeof(out), "%s", "a path too long");
        } else {
            snprintf(command, sizeof(command), "rm -rf '%s'", path);
            rc = run_shell_rc(gobj, command, out, sizeof(out));
        }
        if(rc == 0) {
            json_array_append(jn_removed, jn_entry);
        } else {
            json_array_append_new(jn_failed, json_pack("{s:s, s:s}", "name", name, "why", out));
        }
    }
    JSON_DECREF(jn_entries)

    json_t *jn_data = json_pack("{s:s, s:o, s:o, s:o}",
        "fqdn",         fqdn,
        "removed",      jn_removed,
        "not_removed",  jn_failed,
        "served_by",    jn_served_by
    );
    if(json_array_size(jn_failed) > 0) {
        char *failed = json2uglystr(jn_failed);
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot remove all of a SPA",
            "fqdn",         "%s", fqdn,
            "not_removed",  "%s", failed? failed : "?",
            NULL
        );
        json_t *resp = msg_iev_build_response(gobj, -1,
            json_sprintf("%s: delete-gui %s: not all removed: %s. It is out of the web server; "
                "delete-gui again removes the rest",
                gobj_yuno_role_plus_name(), fqdn, failed? failed : "?"),
            0, jn_data, kw);
        GBMEM_FREE(failed);
        return resp;
    }

    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INFO,
        "msg",          "%s", "A SPA deleted",
        "fqdn",         "%s", fqdn,
        "previous",     "%d", previous,
        "forced",       "%d", (json_array_size(json_object_get(jn_data, "served_by")) > 0)? 1 : 0,
        NULL
    );
    char what[256] = "";
    if(live) {
        snprintf(what + strlen(what), sizeof(what) - strlen(what), "%s", ", the SPA");
    }
    if(previous) {
        snprintf(what + strlen(what), sizeof(what) - strlen(what), ", %d previous version%s",
            previous, previous == 1? "" : "s");
    }
    if(upload) {
        snprintf(what + strlen(what), sizeof(what) - strlen(what), "%s", ", an upload in progress");
    }
    if(leftovers) {
        snprintf(what + strlen(what), sizeof(what) - strlen(what), ", %d leftover%s of an unpack or a delete",
            leftovers, leftovers == 1? "" : "s");
    }
    return msg_iev_build_response(gobj, 0,
        json_sprintf("%s: delete-gui %s: %sremoved%s%s",
            gobj_yuno_role_plus_name(), fqdn,
            live? "" : "the SPA was not in place; ",
            what + 1,   // past the first ','
            json_array_size(json_object_get(jn_data, "served_by")) > 0?
                ". Its vhost serves nothing now (force)" : ""),
        0, jn_data, kw);
}

/***************************************************************************
 *  Command: list-guis
 ***************************************************************************/
PRIVATE json_t *cmd_list_guis(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *gui_dir = gobj_read_str_attr(gobj, "gui_dir");
    json_t *jn_data = json_array();
    DIR *d = opendir(gui_dir);
    if(!d) {
        JSON_DECREF(jn_data)
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: cannot read %s: %s", gobj_yuno_role_plus_name(), gui_dir, strerror(errno)),
            0, 0, kw);
    }
    json_t *jn_unread = json_array();
    json_t *jn_confs = read_webserver_confs(gobj, jn_unread);
    const char *webserver_dir = gobj_read_str_attr(gobj, "webserver_dir");
    struct dirent *de;
    while((de = readdir(d)) != NULL) {
        char why[256];
        if(de->d_name[0] == '.' || !gui_fqdn_ok(de->d_name, why, sizeof(why))) {
            continue;
        }
        char path[PATH_MAX];
        struct stat st;
        if(!build_path(path, sizeof(path), gui_dir, de->d_name, NULL) || lstat(path, &st) != 0 ||
                !S_ISDIR(st.st_mode)) {
            continue;
        }
        json_t *jn_prev = gui_previous_versions(gui_dir, de->d_name);
        char upload_name[NAME_MAX + 64];  // fqdn of 200 at most: it fits in NAME_MAX
        char upload[PATH_MAX];
        struct stat su;
        snprintf(upload_name, sizeof(upload_name), ".upload-%s.tar.gz", de->d_name);
        json_int_t uploading = (build_path(upload, sizeof(upload), gui_dir, upload_name, NULL) &&
            stat(upload, &su) == 0)? (json_int_t)su.st_size : 0;
        json_t *row = json_pack("{s:s, s:I, s:I, s:o, s:I, s:o}",
            "fqdn",         de->d_name,
            "mtime",        (json_int_t)st.st_mtime,
            "previous",     (json_int_t)json_array_size(jn_prev),
            "previous_versions", jn_prev,
            "uploading",    uploading,
            "served_by",    webserver_confs_serving(jn_confs, webserver_dir, path, NULL)
        );
        if(row) {
            json_array_append_new(jn_data, row);
        }
    }
    closedir(d);
    JSON_DECREF(jn_confs)
    char unread[512] = "";
    if(json_array_size(jn_unread) > 0) {
        char *text = json2uglystr(jn_unread);
        snprintf(unread, sizeof(unread), ". Files of the web server not read: %s", text? text : "?");
        GBMEM_FREE(text);
    }
    JSON_DECREF(jn_unread)
    return msg_iev_build_response(gobj, 0,
        json_sprintf("%s: %d SPAs in %s%s", gobj_yuno_role_plus_name(), (int)json_array_size(jn_data), gui_dir,
            unread),
        0, jn_data, kw);
}




            /***************************
             *      Local Methods
             ***************************/




/*****************************************************************
 *
 *****************************************************************/
PRIVATE const char *sequence_name(hgobj gobj)
{
    static char se_name[120];
    static int n = 0;
    n++;
    snprintf(se_name, sizeof(se_name), "%d", n);
    return se_name;
}

/*****************************************************************
 *  The cause of a failure, for its answer: what the last ERROR
 *  said, or "(see the log)" when nothing did. A refusal said with a
 *  WARNING (treedb_delete_node()'s "has down links") does not fill
 *  gobj_log_last_message(): up to 7.29.3 the answer named an empty
 *  cause, or the cause of an older failure. Clear it before the call
 *  whose cause is answered (gobj_log_set_last_message("%s", "")).
 *****************************************************************/
PRIVATE const char *last_failure_cause(void)
{
    const char *m = gobj_log_last_message();
    return empty_string(m)? "(see the log)" : m;
}

/***************************************************************************
 *  The delete of a node that a command asked for: the node, and what can
 *  stop its delete, are the peer's to know. Inside the treedb's window of a
 *  peer's data, the refusal the operator can expect (a snapshot still holds
 *  it) is a WARNING, and its cause is the last message the command answers.
 *  Up to 7.34.43 it was an ERROR with a stack: a cleanup of old releases on
 *  a node logged one for each release that a snap kept.
 ***************************************************************************/
PRIVATE int delete_node_of_a_command(
    hgobj gobj,
    const char *topic_name,
    json_t *kw,         // owned
    json_t *jn_options, // owned
    hgobj src
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    BOOL peer_data = treedb_set_peer_data(TRUE);
    int ret = gobj_delete_node(priv->resource, topic_name, kw, jn_options, src);
    treedb_set_peer_data(peer_data);
    return ret;
}

/*****************************************************************
 *  Name a yuno that kill-yuno could not kill, with its cause, in the
 *  list of its answer. Only the first MAX_FAILED_YUNOS_NAMED are
 *  named, so the answer stays readable and inside its buffer: every
 *  failure has its ERROR in the log, and close_failed_yunos_list()
 *  counts the ones not named.
 *****************************************************************/
PRIVATE void add_failed_yuno_to_list(gbuffer_t *gbuf, int n_failed, const char *id, const char *cause)
{
    if(n_failed >= MAX_FAILED_YUNOS_NAMED) {
        return;
    }
    gbuffer_printf(gbuf, "%s%s (%s)", n_failed? ", " : "", id, cause);
}

/*****************************************************************
 *  End the list of add_failed_yuno_to_list(): the failures beyond
 *  MAX_FAILED_YUNOS_NAMED are counted (" ... and N more (see the
 *  log)"), and the list gets its NUL.
 *****************************************************************/
PRIVATE void close_failed_yunos_list(gbuffer_t *gbuf, int n_failed)
{
    if(n_failed > MAX_FAILED_YUNOS_NAMED) {
        gbuffer_printf(gbuf, " ... and %d more (see the log)", n_failed - MAX_FAILED_YUNOS_NAMED);
    }
    gbuffer_append_char(gbuf, 0);
}

/*****************************************************************
 *
 *****************************************************************/
PRIVATE int is_yuneta_agent(pid_t pid)
{
    /*
     *  0 an agent runs with the pid, 1 nothing does, 2 something that is
     *  not an agent does: a zombie (its cmdline is empty) or another
     *  program; -1 cannot tell (errno). EPERM is an agent of another user
     *  as much as a stranger: its cmdline is readable, so it is read.
     */
    if(kill(pid, 0) < 0 && errno != EPERM) {
        return (errno == ESRCH)? 1 : -1;
    }
    char cmdline[1024];
    if(read_process_cmdline(cmdline, sizeof(cmdline), pid) < 0) {
        return (errno == ENOENT || errno == ESRCH)? 1 : -1;
    }
    if(strstr(cmdline, "yuneta_agent ")) {
        return 0;
    }
    return 2;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void remove_pid_file(void)
{
    unlink(pidfile);
}

/***************************************************************************
 *  The MainPID of agent22's unit (its watcher): 0 when the unit does not
 *  run it, or there is no systemctl
 ***************************************************************************/
PRIVATE long agent22_unit_pid(hgobj gobj)
{
    gbuffer_t *gbuf = run_command_timeout(
        "systemctl show -p MainPID --value " AGENT22_UNIT " 2>/dev/null",
        (int)gobj_read_integer_attr(gobj, "timeout_shell_command")
    );
    if(!gbuf) {
        return 0;   // Error already logged
    }
    char *output = gbuffer_cur_rd_pointer(gbuf);
    long unit_pid = output? strtol(output, NULL, 10) : 0;
    gbuffer_decref(gbuf);
    return unit_pid;
}

/***************************************************************************
 *  Whether an agent22 runs, in its unit or not: the pid that its worker
 *  wrote at its start, and that pid's cmdline
 ***************************************************************************/
PRIVATE BOOL agent22_runs(void)
{
    FILE *file = fopen(AGENT22_PID_FILE, "r");
    if(!file) {
        return FALSE;
    }
    int pid = 0;
    int x = fscanf(file, "%d", &pid);
    fclose(file);
    if(x != 1 || pid <= 0) {
        return FALSE;
    }
    if(kill(pid, 0) < 0 && errno != EPERM) {
        return FALSE;
    }
    char cmdline[1024];
    if(read_process_cmdline(cmdline, sizeof(cmdline), pid) < 0) {
        return FALSE;
    }
    return strstr(cmdline, AGENT22_ROLE " ")? TRUE : FALSE;
}

/***************************************************************************
 *  Whether a build-package job of agent22 holds its lock (it holds it while
 *  it runs): 1 held, 0 free (or no lock file), -1 cannot tell (logged).
 *  The lock is taken here for an instant only: a job that starts meanwhile
 *  waits for it (flock -w 30).
 ***************************************************************************/
PRIVATE int build_package_lock_held(hgobj gobj)
{
    int fd = open(BUILD_PACKAGE_LOCK, O_RDONLY|O_NOFOLLOW|O_CLOEXEC);
    if(fd < 0) {
        if(errno == ENOENT) {
            return 0;
        }
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot open the lock of build-package",
            "path",         "%s", BUILD_PACKAGE_LOCK,
            "errno",        "%d", errno,
            "strerror",     "%s", strerror(errno),
            NULL
        );
        return -1;
    }
    int held = 0;
    if(flock(fd, LOCK_EX|LOCK_NB) < 0) {
        if(errno == EWOULDBLOCK) {
            held = 1;
        } else {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "flock() FAILED on the lock of build-package",
                "path",         "%s", BUILD_PACKAGE_LOCK,
                "errno",        "%d", errno,
                "strerror",     "%s", strerror(errno),
                NULL
            );
            held = -1;
        }
    }
    close(fd);  // a lock taken here goes with it
    return held;
}

/***************************************************************************
 *  Restart agent22's unit (a restart starts a unit that does not run),
 *  without waiting for it: 0 queued, -1 failed (logged)
 ***************************************************************************/
PRIVATE int restart_agent22_unit(hgobj gobj)
{
    char *const argv[] = {
        "sudo", "-n", "systemctl", "restart", "--no-block", AGENT22_UNIT, NULL
    };
    int status = run_process2("/usr/bin/sudo", argv);
    if(status < 0 || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "sudo -n systemctl restart FAILED",
            "unit",         "%s", AGENT22_UNIT,
            "status",       "%d", status,
            NULL
        );
        return -1;
    }
    return 0;
}

/***************************************************************************
 *      long age reference
 ***************************************************************************/
PRIVATE uint64_t long_reference(void)
{
    static uint64_t __long_reference__ = 0;
    return ++__long_reference__;
}

/***************************************************************************
 *  The name of the route of a console for the requester `src` (the gate it
 *  came by, a C_IEVENT_SRV of a channel or the link to the control
 *  center): "<service>.<gate>", the key of the console's "routes".
 ***************************************************************************/
PRIVATE const char *console_route_name(hgobj src, char *bf, size_t bfsize)
{
    snprintf(bf, bfsize, "%s.%s",
        gobj_name(gobj_nearest_top_service(src)),
        gobj_name(src)
    );
    return bf;
}

/***************************************************************************
 *  The gate of a route of a console: a channel of __input_side__, or the
 *  link to the control center (C_IEVENT_CLI). NULL when it is gone.
 ***************************************************************************/
PRIVATE hgobj console_route_gate(hgobj gobj, json_t *jn_route)
{
    const char *route_service = kw_get_str(gobj, jn_route, "route_service", "", KW_REQUIRED);
    const char *route_child = kw_get_str(gobj, jn_route,  "route_child", "", KW_REQUIRED);
    hgobj gobj_route_service = gobj_find_service(route_service, TRUE);
    if(!gobj_route_service) {
        return NULL;    // Error already logged
    }
    hgobj gobj_input_gate = gobj_child_by_name(gobj_route_service, route_child);
    if(!gobj_input_gate) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "no route child found",
            "service",      "%s", route_service,
            "child",        "%s", route_child,
            NULL
        );
    }
    return gobj_input_gate;
}

/***************************************************************************
 *  Tell the requester of a write-tty (kw not owned) that the console
 *  `name` is closed for it: src is the gate the write-tty came through --
 *  the same path ac_tty_close() uses to reach the client -- and the answer
 *  echoes its __md_iev__ back.
 ***************************************************************************/
PRIVATE void send_tty_close_to_requester(hgobj gobj, const char *name, json_t *kw, hgobj src)
{
    gobj_send_event(
        src,
        EV_TTY_CLOSE,
        msg_iev_build_response(gobj,
            0,  // result
            0,  // comment
            0,  // schema
            json_pack("{s:s}", "name", name?name:""),   // owned
            kw_incref(kw)  // owned, echoes __md_iev__ back
        ),
        gobj
    );
}

/***************************************************************************
 *  Whether the gate of a route still holds the session that joined the
 *  console. The channels of __input_side__ are a pool: the next session
 *  of a channel is somebody else, and a route is tied to the SESSION
 *  (`session`, the __session__ of its channel at the join), not to the
 *  name of the channel. The link to the control center has no session:
 *  its consoles outlive its reconnections.
 ***************************************************************************/
PRIVATE BOOL console_route_of_its_session(json_t *jn_route, hgobj gate)
{
    json_int_t session = json_integer_value(json_object_get(jn_route, "session"));
    if(!session) {
        return TRUE;
    }
    return json_integer_value(gobj_read_user_data(gate, "__session__")) == session;
}

/***************************************************************************
 *  Whether the gate of a route of a console takes its events now: the
 *  link to the control center while it is open, a session while it is in
 *  session. Said by nobody: see console_route_listening().
 ***************************************************************************/
PRIVATE BOOL console_gate_listening(hgobj gate)
{
    if(gobj_has_attr(gate, "opened")) {
        return gobj_read_bool_attr(gate, "opened");
    }
    return gobj_in_this_state(gate, ST_SESSION);
}

/***************************************************************************
 *  Whether the gate of a route of a console takes its events now. A route
 *  that does not is said ONCE (an INFO), and again only after it listened:
 *  up to 7.30.26 an INFO per chunk of output (the link to the control
 *  center out of session, or a session gone while its console wrote).
 ***************************************************************************/
PRIVATE BOOL console_route_listening(
    hgobj gobj,
    const char *name,
    json_t *jn_route,
    hgobj gate,
    gobj_event_t event
)
{
    BOOL listening = console_gate_listening(gate);
    json_t *jn_said = json_object_get(jn_route, "gone_said");
    if(listening) {
        if(jn_said) {
            json_object_del(jn_route, "gone_said");
        }
        return TRUE;
    }
    if(!jn_said) {
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "requester gone before its answer, answer dropped",
            "requester",    "%s", gobj_short_name(gate),
            "event",        "%s", event,
            "console",      "%s", name,
            "detail",       "%s", "said once, until the route listens again",
            NULL
        );
        json_object_set_new(jn_route, "gone_said", json_true());
    }
    return FALSE;
}

/***************************************************************************
 *  An event of a console to a route, as the answers of the agent go
 *  (ac_final_count()): an inter-event (iev_create()) sent with EV_SEND_IEV
 *  to the gate of the route.
 ***************************************************************************/
PRIVATE int send_console_event(
    hgobj gobj,
    gobj_event_t event,
    json_t *jn_data,    // owned
    json_t *jn_route,
    hgobj gate
)
{
    json_t *iev = iev_create(
        gobj,
        event,
        msg_iev_build_response(gobj,
            0,  // result
            0,  // comment
            0,  // schema
            jn_data, // owned
            kw_incref(jn_route)  // owned
        )
    );
    return gobj_send_event(gate, EV_SEND_IEV, iev, gobj);
}

/***************************************************************************
 *  What an EV_TTY_CLOSE of the console `name` carries.
 ***************************************************************************/
PRIVATE json_t *console_close_data(hgobj gobj, const char *name, json_t *jn_console)
{
    return json_pack("{s:s, s:s, s:s}",
        "name", name,
        "process", kw_get_str(gobj, jn_console, "process", "", 0),
        "uuid", node_uuid()
    );
}

/***************************************************************************
 *  Take the route `route_name` off the console `name`, and the console off
 *  the gate of the route: the console goes on for its other routes.
 *  `tell`: the route is sent the EV_TTY_CLOSE of the console first, if it
 *  listens. `route_name` must not be a key of the routes: it is deleted.
 ***************************************************************************/
PRIVATE int remove_console_route(
    hgobj gobj,
    const char *name,
    json_t *jn_console,
    const char *route_name,
    hgobj gate,
    BOOL tell
)
{
    json_t *jn_routes = kw_get_dict(gobj, jn_console, "routes", 0, KW_REQUIRED);
    json_t *jn_route = named_dict(gobj, jn_routes, route_name, TRUE);
    if(!jn_route) {
        return -1;  // Error already logged
    }
    if(gate) {
        if(tell && console_route_listening(gobj, name, jn_route, gate, EV_TTY_CLOSE)) {
            send_console_event(gobj,
                EV_TTY_CLOSE,
                console_close_data(gobj, name, jn_console),
                jn_route,
                gate
            );
        }
        json_t *consoles = gobj_kw_get_user_data(gate, "consoles", 0, 0);
        if(consoles) {
            json_object_del(consoles, name);
        }
    }
    BOOL held = json_object_get(jn_route, "pause")? TRUE : FALSE;
    console_release_pause(gobj, jn_route, NULL);
    json_object_del(jn_routes, route_name);
    if(held) {
        console_update_pause(gobj, name, jn_console);
    }
    console_review_freezes(gobj, jn_console);
    console_arm_pause_timer(gobj);
    return 0;
}

/***************************************************************************
 *  The transport (C_TCP) under the gate of a route: the queue the flow
 *  control of a console looks at, and the EV_TX_READY it waits for. NULL:
 *  no flow control for that route (only console_max_tx_queue).
 ***************************************************************************/
PRIVATE hgobj console_route_transport(hgobj gate)
{
    hgobj transport = gobj_last_bottom_gobj(gate);
    if(!transport || !gobj_typeof_gclass(transport, C_TCP)) {
        return NULL;
    }
    return transport;
}

/***************************************************************************
 *  The route has console_pause_tx_queue messages or more waiting in its
 *  transport, or console_pause_tx_bytes bytes or more: the console stops
 *  reading its terminal (its process waits on its write) until the
 *  transport has sent them all (its EV_TX_READY,
 *  ac_console_tx_ready()). The route holds the pause for at most
 *  console_pause_timeout with its transport sending nothing
 *  (console_pause_deadline()). The agent takes the EV_TX_READY and the
 *  EV_DISCONNECTED of a transport from its first pause on: a transport of
 *  the pool serves the next sessions too, and the link to the control
 *  center reconnects with the same one.
 ***************************************************************************/
PRIVATE void console_hold_pause(
    hgobj gobj,
    const char *name,
    json_t *jn_route,
    hgobj transport,
    hgobj gobj_console
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char key[32];
    snprintf(key, sizeof(key), "%p", transport);
    if(!json_object_get(priv->console_transports, key)) {
        gobj_subscribe_event(transport, EV_TX_READY, NULL, gobj);
        gobj_subscribe_event(transport, EV_DISCONNECTED, NULL, gobj);
        json_object_set_new(priv->console_transports, key, json_true());
    }
    json_object_set_new(jn_route, "pause", json_true());
    json_object_set_new(jn_route, "pause_tx_bytes",
        json_integer(gobj_read_integer_attr(transport, "txBytes")));
    json_object_set_new(jn_route, "pause_deadline", json_integer((json_int_t)start_msectimer(
        gobj_read_integer_attr(gobj, "console_pause_timeout"))));
    priv->console_pauses++;

    if(!gobj_read_bool_attr(gobj_console, "rx_paused")) {
        gobj_write_bool_attr(gobj_console, "rx_paused", TRUE);
    }
    json_t *jn_console = json_object_get(priv->list_consoles, name);
    if(jn_console) {
        console_review_freezes(gobj, jn_console);
    }
    console_arm_pause_timer(gobj);
}

/***************************************************************************
 *  The route holds the pause of its console no more (its transport sent
 *  all, it is taken off, its console closes)
 ***************************************************************************/
PRIVATE void console_release_pause(hgobj gobj, json_t *jn_route, hgobj transport)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!json_object_get(jn_route, "pause")) {
        return;
    }
    json_object_del(jn_route, "pause");
    json_object_del(jn_route, "pause_tx_bytes");
    json_object_del(jn_route, "pause_deadline");
    json_object_del(jn_route, "pause_freezes");
    if(priv->console_pauses > 0) {
        priv->console_pauses--;
    }
}

/***************************************************************************
 *  The console reads its terminal while no route of it holds a pause
 ***************************************************************************/
PRIVATE void console_update_pause(hgobj gobj, const char *name, json_t *jn_console)
{
    json_t *jn_routes = kw_get_dict(gobj, jn_console, "routes", 0, KW_REQUIRED);
    BOOL paused = FALSE;
    const char *route_name; json_t *jn_route;
    json_object_foreach(jn_routes, route_name, jn_route) {
        if(json_object_get(jn_route, "pause")) {
            paused = TRUE;
            break;
        }
    }
    hgobj gobj_console = gobj_find_service(name, FALSE);
    if(gobj_console && gobj_typeof_gclass(gobj_console, C_PTY) &&
            gobj_read_bool_attr(gobj_console, "rx_paused") != paused) {
        gobj_write_bool_attr(gobj_console, "rx_paused", paused);
    }
}

/***************************************************************************
 *  The console timer fires at the first deadline of a pause held by a
 *  route (a real time, not a poll), and is cleared when none is held.
 ***************************************************************************/
PRIVATE void console_arm_pause_timer(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_int_t first = 0;
    if(priv->console_pauses > 0) {
        const char *name; json_t *jn_console;
        json_object_foreach(priv->list_consoles, name, jn_console) {
            json_t *jn_routes = json_object_get(jn_console, "routes");
            const char *route_name; json_t *jn_route;
            json_object_foreach(jn_routes, route_name, jn_route) {
                json_int_t deadline = json_integer_value(json_object_get(jn_route, "pause_deadline"));
                if(deadline && (!first || deadline < first)) {
                    first = deadline;
                }
            }
        }
    }
    if(!first) {
        clear_timeout(priv->console_timer);
        return;
    }
    json_int_t now = (json_int_t)start_msectimer(0);
    set_timeout(priv->console_timer, first > now? first - now : 1);
}

/***************************************************************************
 *  Whether the route `route_name` of a console, which holds it paused,
 *  stops OTHERS reading it: a route that only joined the console always
 *  does (the session that opened it waits for it); the route that opened
 *  it, when another route of the console holds no pause and listens (it
 *  would read). The route that opened a console and is alone on it, or
 *  with routes that hold a pause too, or that take nothing now (the link
 *  to the control center while it is down, a session gone), freezes only
 *  itself: a reader that is slow or away (the link to the control center,
 *  shared by all its operators, while the control center does not read)
 *  waits with its process, as behind an ssh.
 ***************************************************************************/
PRIVATE BOOL console_route_freezes_others(
    hgobj gobj,
    json_t *jn_console,
    const char *route_name
)
{
    if(strcmp(route_name, kw_get_str(gobj, jn_console, "opener", "", 0))!=0) {
        return TRUE;
    }
    json_t *jn_routes = kw_get_dict(gobj, jn_console, "routes", 0, KW_REQUIRED);
    const char *other; json_t *jn_other;
    json_object_foreach(jn_routes, other, jn_other) {
        if(strcmp(other, route_name)==0 || json_object_get(jn_other, "pause")) {
            continue;
        }
        hgobj gate = console_route_gate(gobj, jn_other);
        if(gate && console_route_of_its_session(jn_other, gate) && console_gate_listening(gate)) {
            return TRUE;
        }
    }
    return FALSE;
}

/***************************************************************************
 *  A new period of the pause of a route: its deadline from now, and the
 *  progress of its transport measured from now.
 ***************************************************************************/
PRIVATE void console_restart_pause_period(hgobj gobj, json_t *jn_route)
{
    hgobj gate = console_route_gate(gobj, jn_route);
    hgobj transport = gate? console_route_transport(gate) : NULL;
    json_object_set_new(jn_route, "pause_tx_bytes",
        json_integer(transport? gobj_read_integer_attr(transport, "txBytes") : 0));
    json_object_set_new(jn_route, "pause_deadline", json_integer((json_int_t)start_msectimer(
        gobj_read_integer_attr(gobj, "console_pause_timeout"))));
}

/***************************************************************************
 *  Whether each route that holds the console paused stops others NOW
 *  (`pause_freezes`, console_route_freezes_others()). A route that starts
 *  to stop others then -- a session joins the console of a reader away, a
 *  route released its pause, the link to the control center came back --
 *  starts a new period: it is judged only for a whole period in which it
 *  stopped another route, never for the time it waited alone. Called
 *  whenever the routes of a console or their pauses change, and at each
 *  deadline (the link coming back is seen there: nothing tells the agent).
 *  Before the fix a session that joined the console of a reader that waited
 *  alone had it closed, and its process killed, at that reader's next
 *  deadline: anywhere from at once to console_pause_timeout after the join.
 ***************************************************************************/
PRIVATE void console_review_freezes(hgobj gobj, json_t *jn_console)
{
    json_t *jn_routes = kw_get_dict(gobj, jn_console, "routes", 0, KW_REQUIRED);
    const char *route_name; json_t *jn_route;
    json_object_foreach(jn_routes, route_name, jn_route) {
        if(!json_object_get(jn_route, "pause")) {
            continue;
        }
        BOOL freezes = console_route_freezes_others(gobj, jn_console, route_name);
        if(freezes && !json_is_true(json_object_get(jn_route, "pause_freezes"))) {
            console_restart_pause_period(gobj, jn_route);
        }
        json_object_set_new(jn_route, "pause_freezes", json_boolean(freezes));
    }
}

/***************************************************************************
 *  A pause held past its deadline: a transport that sent something in the
 *  period (a slow reader: its socket took bytes, `txBytes`, which C_TCP
 *  counts on every write, in clear or TLS) gets another period, and so
 *  does a route that freezes nobody else (console_route_freezes_others()),
 *  or that did not stop others the whole period (console_review_freezes());
 *  one that sent nothing and stops the others (a session that joined and
 *  does not read, an opener that does not read while another session
 *  does) is taken off the console, ONE WARNING, and the console goes on
 *  for the others, or is closed when that route opened it. Up to 7.30.26
 *  there was no pause. Before the fix the progress was the transport's
 *  `txMsgs`, which C_TCP never counted on TLS: a reader over wss or the
 *  link to the control center was taken off at its first deadline, and a
 *  console of the control center was closed when it was away some 30 s.
 ***************************************************************************/
PRIVATE int console_pause_deadline(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_int_t now = (json_int_t)start_msectimer(0);
    json_int_t timeout = gobj_read_integer_attr(gobj, "console_pause_timeout");

    const char *name; json_t *jn_console; void *n;
    json_object_foreach_safe(priv->list_consoles, n, name, jn_console) {
        char *name_ = gbmem_strdup(name);   // the key goes if the console is closed
        BOOL close_it = FALSE;
        json_t *jn_routes = kw_get_dict(gobj, jn_console, "routes", 0, KW_REQUIRED);
        const char *route_name; json_t *jn_route; void *nr;
        json_object_foreach_safe(jn_routes, nr, route_name, jn_route) {
            json_int_t deadline = json_integer_value(json_object_get(jn_route, "pause_deadline"));
            if(!deadline || deadline > now) {
                continue;
            }
            hgobj gate = console_route_gate(gobj, jn_route);
            hgobj transport = gate? console_route_transport(gate) : NULL;
            json_int_t tx_bytes = transport? gobj_read_integer_attr(transport, "txBytes") : 0;
            BOOL freezes = console_route_freezes_others(gobj, jn_console, route_name);
            BOOL froze = json_is_true(json_object_get(jn_route, "pause_freezes"));
            if((transport &&
                    tx_bytes != json_integer_value(json_object_get(jn_route, "pause_tx_bytes"))) ||
                    !freezes || !froze) {
                json_object_set_new(jn_route, "pause_tx_bytes", json_integer(tx_bytes));
                json_object_set_new(jn_route, "pause_deadline",
                    json_integer((json_int_t)start_msectimer(timeout)));
                json_object_set_new(jn_route, "pause_freezes", json_boolean(freezes));
                continue;
            }
            BOOL is_opener = strcmp(route_name, kw_get_str(gobj, jn_console, "opener", "", 0))==0;
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PROTOCOL,
                "msg",          "%s", "console output not taken by its session, console closed for it",
                "console",      "%s", name_,
                "route",        "%s", route_name,
                "peername",     "%s", transport? gobj_read_str_attr(transport, "peername") : "",
                "opener",       "%s", is_opener? "yes, the console is closed" : "no",
                "detail",       "%s", "it held the console paused and took nothing",
                "console_pause_timeout", "%ld", (long)timeout,
                "tx_queue",     "%ld", (long)(transport? gobj_read_integer_attr(transport, "cur_tx_queue") : 0),
                "tx_bytes",     "%ld", (long)(transport? gobj_read_integer_attr(transport, "cur_tx_bytes") : 0),
                NULL
            );
            if(is_opener) {
                close_it = TRUE;
            }
            char *route_ = gbmem_strdup(route_name);
            remove_console_route(gobj, name_, jn_console, route_, gate, TRUE);
            GBMEM_FREE(route_);
        }
        if(close_it) {
            delete_console(gobj, name_, NULL);
        }
        GBMEM_FREE(name_);
    }

    console_arm_pause_timer(gobj);
    return 0;
}

/***************************************************************************
 *  What a route of a console keeps of the `__md_iev__` of the request
 *  that opened or joined it: what routes its events back, the stack of
 *  the hops (`ievent_gate_stack`) and the `__msg_type__`, and nothing
 *  else. Every event of the console to the route carries it, copied, so
 *  a key of the peer's own would travel with every chunk of output: up to
 *  7.30.26 the whole `__md_iev__` was kept, and a request padded with
 *  1 MB made each chunk of 1 KB a message of 1 MB. Return yours.
 ***************************************************************************/
PRIVATE json_t *console_route_md(json_t *kw)
{
    json_t *md_iev = json_object_get(kw, "__md_iev__");
    json_t *md_route = json_object();
    json_t *jn_stack = json_object_get(md_iev, "ievent_gate_stack");
    if(jn_stack) {
        json_object_set_new(md_route, "ievent_gate_stack", json_deep_copy(jn_stack));
    }
    json_t *jn_msg_type = json_object_get(md_iev, "__msg_type__");
    if(json_is_string(jn_msg_type)) {
        json_object_set(md_route, "__msg_type__", jn_msg_type);
    }
    return md_route;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int add_console_route(
    hgobj gobj,
    const char *name,
    json_t *jn_console_,
    hgobj src,
    json_t *kw
)
{
    json_t *jn_routes = kw_get_dict(gobj, jn_console_, "routes", 0, KW_REQUIRED);

    const char *route_service = gobj_name(gobj_nearest_top_service(src));
    const char *route_child = gobj_name(src);

    char route_name[NAME_MAX];
    console_route_name(src, route_name, sizeof(route_name));

    /*
     *  The gate of the route is where its consoles are kept: the one the
     *  console's events and the close of its channel find by the route.
     *  Up to 7.30.26 they were kept in `src`, the C_IEVENT_SRV of a
     *  channel of __input_side__, and looked for in the channel: the
     *  console of a session outlived it, and wrote to the next session of
     *  its channel.
     */
    hgobj gobj_route_service = gobj_find_service(route_service, FALSE);
    hgobj gobj_input_gate = gobj_route_service?
        gobj_child_by_name(gobj_route_service, route_child) : 0;
    if(!gobj_input_gate) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "no gate of the route of the console",
            "route_service","%s", route_service,
            "route_child",  "%s", route_child,
            NULL
        );
        return -1;
    }
    json_int_t session = json_integer_value(gobj_read_user_data(gobj_input_gate, "__session__"));

    if(kw_has_key(jn_routes, route_name)) {
        /*
         *  Re-open through the same channel (e.g. a browser refresh behind
         *  the controlcenter): the stored __md_iev__ belongs to the previous
         *  requester, refresh it so replies route to the new one.
         */
        json_t *jn_route = json_object_get(jn_routes, route_name);
        json_object_set_new(jn_route, "__md_iev__", console_route_md(kw));
        if(session) {
            json_object_set_new(jn_route, "session", json_integer(session));
        }
        return -2;
    }

    /*
     *  add in local list
     */
    json_t *jn_route = json_pack("{s:s, s:s, s:o}",
        "route_service", route_service,
        "route_child", route_child,
        "__md_iev__", console_route_md(kw)
    );
    if(!jn_route) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "cannot create route",
            "route_service","%s", route_service,
            "route_child",  "%s", route_child,
            "kw",           "%j", kw,
            NULL
        );
        return -1;
    }
    if(session) {
        json_object_set_new(jn_route, "session", json_integer(session));
    }

    json_object_set_new(jn_routes, route_name, jn_route);

    /*
     *  A route that held the console paused alone stops this one now: its
     *  period starts again (console_review_freezes())
     */
    console_review_freezes(gobj, jn_console_);
    console_arm_pause_timer(gobj);

    /*
     *  add in input gate
     */
    return add_console_in_input_gate(gobj, name, gobj_input_gate);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int add_console_in_input_gate(hgobj gobj, const char *name, hgobj src)
{
    /*  The console name is the user's: a KEY of "consoles", as the close
     *  removes it, not a segment of a path.  */
    json_t *consoles = gobj_kw_get_user_data( // save in input gate
        src,
        "consoles",
        json_object(), // owned
        KW_CREATE
    );
    if(!json_is_object(consoles) || json_object_set_new(consoles, name, json_true()) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "cannot save the console in the input gate",
            "console",      "%s", name,
            NULL
        );
        return -1;
    }

    return 0;
}

/***************************************************************************
 *  Close the console `name`: every route of it is told (EV_TTY_CLOSE)
 *  but `gate_gone`, the gate of a session that is leaving, and the agent's
 *  stop tells nobody. The console is taken out of the list before its PTY
 *  stops, so the EV_TTY_CLOSE of the PTY, which comes later, finds no
 *  route: up to 7.30.26 nobody was told, and the sessions still joined to
 *  a console whose opener left learnt it at their next write.
 ***************************************************************************/
PRIVATE int delete_console(hgobj gobj, const char *name, hgobj gate_gone)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*
     *  delete in local list
     */
    json_t *jn_console = named_dict_take(priv->list_consoles, name);

    hgobj gobj_console = gobj_find_service(name, FALSE);

    if(!jn_console) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "no console conf found",
            "name",         "%s", name,
            NULL
        );
        if(gobj_console) {
            gobj_stop(gobj_console); // volatil, auto-destroy
        }
        return -1;
    }

    /*
     *  delete routes in input gates, telling them
     */
    BOOL tell = !gobj_is_shutdowning();
    json_t *jn_routes = kw_get_dict(gobj, jn_console, "routes", 0, KW_REQUIRED);

    const char *route; json_t *jn_route; void *n;
    json_object_foreach_safe(jn_routes, n, route, jn_route) {
        console_release_pause(gobj, jn_route, NULL);
        hgobj gobj_input_gate = console_route_gate(gobj, jn_route);
        if(!gobj_input_gate) {
            continue;   // Error already logged, or its service is gone
        }
        if(tell && gobj_input_gate != gate_gone &&
                console_route_of_its_session(jn_route, gobj_input_gate) &&
                console_route_listening(gobj, name, jn_route, gobj_input_gate, EV_TTY_CLOSE)) {
            send_console_event(gobj,
                EV_TTY_CLOSE,
                console_close_data(gobj, name, jn_console),
                jn_route,
                gobj_input_gate
            );
        }
        json_t *consoles = gobj_kw_get_user_data(gobj_input_gate, "consoles", 0, 0);
        if(consoles) {
            json_object_del(consoles, name);
        }
    }

    if(gobj_console) {
        gobj_stop(gobj_console); // volatil, auto-destroy
    }
    json_decref(jn_console);
    console_arm_pause_timer(gobj);

    return 0;
}

/***************************************************************************
 *  The session of `gobj_channel` leaves: its route goes off every console
 *  it joined, and a console it opened is closed, telling the sessions
 *  still joined. Up to 7.30.26 the console was closed whichever route
 *  left, a session that only joined it closing it for everybody (its PTY
 *  and its processes too), and nobody was told.
 ***************************************************************************/
PRIVATE int delete_consoles_on_disconnection(hgobj gobj, hgobj gobj_channel)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *consoles = gobj_kw_get_user_data(gobj_channel, "consoles", 0, 0);
    if(!consoles) {
        return 0;
    }

    /*
     *  Copy the keys: `name` IS the key of `consoles`, and the route name
     *  a key of the routes; both are deleted from there while they are
     *  still read.
     */
    const char *name; json_t *jn_; void *n;
    json_object_foreach_safe(consoles, n, name, jn_) {
        char *name_ = gbmem_strdup(name);   // any length: a gobj name can exceed NAME_MAX - 1
        json_t *jn_console = named_dict(gobj, priv->list_consoles, name_, FALSE);
        char *route_ = NULL;
        BOOL opener = FALSE;
        if(jn_console) {
            json_t *jn_routes = kw_get_dict(gobj, jn_console, "routes", 0, KW_REQUIRED);
            const char *route; json_t *jn_route;
            json_object_foreach(jn_routes, route, jn_route) {
                if(console_route_gate(gobj, jn_route) == gobj_channel) {
                    route_ = gbmem_strdup(route);
                    opener = strcmp(route, kw_get_str(gobj, jn_console, "opener", "", 0))==0;
                    break;
                }
            }
        }
        if(!route_) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "console of a channel with no route of it",
                "console",      "%s", name_,
                "channel",      "%s", gobj_short_name(gobj_channel),
                NULL
            );
            json_object_del(consoles, name_);
        } else if(opener) {
            delete_console(gobj, name_, gobj_channel);
        } else {
            remove_console_route(gobj, name_, jn_console, route_, gobj_channel, FALSE);
        }
        GBMEM_FREE(route_);
        GBMEM_FREE(name_);
    }

    return 0;
}

/***************************************************************************
 *  Run the watch timer at the shortest period of the watches, or stop it.
 ***************************************************************************/
PRIVATE int watch_rearm_timer(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_int_t period = 0;
    const char *route_name; json_t *jn_watch;
    json_object_foreach(priv->watches, route_name, jn_watch) {
        json_int_t p = kw_get_int(gobj, jn_watch, "period", 0, KW_REQUIRED);
        if(p > 0 && (period == 0 || p < period)) {
            period = p;
        }
    }
    if(period == priv->watch_period) {
        return 0;
    }
    priv->watch_period = period;
    if(period == 0) {
        clear_timeout(priv->watch_timer);
        /*
         *  Nobody watches any more: the yunos stop publishing
         */
        void *n; const char *yuno_id; json_t *jn_;
        json_object_foreach_safe(priv->publishing, n, yuno_id, jn_) {
            publications_stop(gobj, yuno_id);
        }
    } else {
        set_timeout_periodic(priv->watch_timer, period);
    }
    return 0;
}

/***************************************************************************
 *  Send one EV_YUNO_STATS to every requester watching `yuno_id` (and
 *  `service`, when given), or to the one of `only_route`. `node_only`: to
 *  the requesters that asked for node readings (node=1) only, and with no
 *  `yuno_id` (the reading of the machine) to every one of them. A
 *  requester that is gone takes its watch with it.
 ***************************************************************************/
PRIVATE int watch_send(
    hgobj gobj,
    const char *only_route, // NULL: every requester
    const char *yuno_id,    // NULL: no yuno (a node reading, with node_only)
    const char *service,    // NULL: whatever service the requester reads
    json_t *jn_data,        // not owned
    BOOL node_only
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*
     *  Walk a copy: a send can close the requester's channel on the spot,
     *  and its ac_on_close removes the watch from priv->watches.
     */
    json_t *jn_watches = json_copy(priv->watches);
    json_t *jn_gone = json_array();
    const char *route_name; json_t *jn_watch;
    json_object_foreach(jn_watches, route_name, jn_watch) {
        if(only_route && strcmp(route_name, only_route) != 0) {
            continue;
        }
        if(node_only && !json_is_true(json_object_get(jn_watch, "node"))) {
            continue;
        }
        if(yuno_id) {
            json_t *jn_yunos = kw_get_dict(gobj, jn_watch, "yunos", 0, KW_REQUIRED);
            json_t *jn_services = json_object_get(jn_yunos, yuno_id);
            if(!jn_services) {
                continue;
            }
            if(service && !json_str_in_list(gobj, jn_services, service, FALSE)) {
                continue;
            }
        } else if(!node_only) {
            continue;   // a reading of no yuno goes to the node watches only
        }
        const char *route_service = kw_get_str(gobj, jn_watch, "route_service", "", KW_REQUIRED);
        const char *route_child = kw_get_str(gobj, jn_watch, "route_child", "", KW_REQUIRED);
        hgobj gobj_route_service = gobj_find_service(route_service, FALSE);
        hgobj gobj_input_gate = gobj_route_service?
            gobj_child_by_name(gobj_route_service, route_child) : 0;
        json_int_t session = json_integer_value(json_object_get(jn_watch, "session"));
        if(!gobj_input_gate || !requester_is_listening(gobj, gobj_input_gate, EV_YUNO_STATS) ||
                (session &&
                json_integer_value(gobj_read_user_data(gobj_input_gate, "__session__")) != session)) {
            gobj_log_info(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INFO,
                "msg",          "%s", "watch-yuno-stats requester gone, watch dropped",
                "route",        "%s", route_name,
                NULL
            );
            json_array_append_new(jn_gone, json_string(route_name));
            continue;
        }
        /*
         *  As an iev, like the answers of ac_stats_yuno_answer(): the channel
         *  (or the controlcenter's C_IEVENT_CLI) serializes it to the peer.
         */
        json_t *kw_ev = msg_iev_build_response(gobj,
            0,  // result
            0,  // comment
            0,  // schema
            json_incref(jn_data), // owned
            kw_incref(jn_watch)  // owned, used to get ONLY __md_iev__
        );
        gobj_send_event(
            gobj_input_gate,
            EV_SEND_IEV,
            iev_create(gobj, EV_YUNO_STATS, kw_ev),
            gobj
        );
    }

    if(json_array_size(jn_gone) > 0) {
        size_t idx; json_t *jn_route;
        json_array_foreach(jn_gone, idx, jn_route) {
            json_object_del(priv->watches, json_string_value(jn_route));
        }
        watch_rearm_timer(gobj);
    }
    JSON_DECREF(jn_gone)
    JSON_DECREF(jn_watches)
    return 0;
}

/***************************************************************************
 *  One reading of every watched yuno: its state at once, and its cpu and
 *  service stats asked on loopback (they come back through
 *  ac_stats_yuno_answer, marked in __md_iev__`agent_watch). With
 *  `only_route`, of the yunos of that watch only, sent to it only (the
 *  first readings of a new or renewed watch).
 ***************************************************************************/
PRIVATE int watch_tick(hgobj gobj, const char *only_route)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*
     *  Watches not asked again within watch_ttl go
     */
    BOOL expired = FALSE;
    const char *route_name; json_t *jn_watch; void *n;
    json_object_foreach_safe(priv->watches, n, route_name, jn_watch) {
        uint64_t expires = (uint64_t)kw_get_int(gobj, jn_watch, "expires", 0, 0);
        if(test_msectimer(expires)) {
            gobj_log_info(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INFO,
                "msg",          "%s", "watch-yuno-stats not renewed, expired",
                "route",        "%s", route_name,
                NULL
            );
            json_object_del(priv->watches, route_name);
            expired = TRUE;
        }
    }
    if(expired) {
        watch_rearm_timer(gobj);
    }

    /*
     *  The (yuno, service) pairs asked by anybody, each read once
     */
    json_t *jn_asked = json_object();
    json_object_foreach(priv->watches, route_name, jn_watch) {
        if(only_route && strcmp(route_name, only_route) != 0) {
            continue;
        }
        json_t *jn_yunos = kw_get_dict(gobj, jn_watch, "yunos", 0, KW_REQUIRED);
        const char *yuno_id; json_t *jn_watched;
        json_object_foreach(jn_yunos, yuno_id, jn_watched) {
            json_t *jn_services = json_object_get(jn_asked, yuno_id);
            if(!jn_services) {
                jn_services = json_object();
                json_object_set_new(jn_asked, yuno_id, jn_services);
            }
            size_t i; json_t *jn_service;
            json_array_foreach(jn_watched, i, jn_service) {
                json_object_set_new(jn_services, json_string_value(jn_service), json_true());
            }
        }
    }

    json_t *jn_pids = json_object();    // of the yunos that run, for watch_node_readings()
    const char *yuno_id; json_t *jn_services;
    json_object_foreach(jn_asked, yuno_id, jn_services) {
        json_t *yuno = gobj_get_node(
            priv->resource,
            "yunos",
            json_pack("{s:s}", "id", yuno_id),
            json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
            gobj
        );
        BOOL running = yuno? kw_get_bool(gobj, yuno, "yuno_running", 0, 0) : FALSE;
        hgobj channel_gobj = yuno?
            (hgobj)(size_t)kw_get_int(gobj, yuno, "_channel_gobj", 0, 0) : 0;
        if(running) {
            json_object_set_new(jn_pids, yuno_id,
                json_integer(kw_get_int(gobj, yuno, "yuno_pid", 0, 0))
            );
        }

        json_t *jn_state = json_pack("{s:s, s:s, s:b, s:b, s:b, s:b}",
            "yuno_id", yuno_id,
            "kind", "state",
            "missing", yuno? 0 : 1,
            "yuno_running", running,
            "yuno_playing", yuno? kw_get_bool(gobj, yuno, "yuno_playing", 0, 0) : 0,
            "yuno_disabled", yuno? kw_get_bool(gobj, yuno, "yuno_disabled", 0, 0) : 0
        );
        watch_send(gobj, only_route, yuno_id, NULL, jn_state, FALSE);
        JSON_DECREF(jn_state)

        if(running && channel_gobj) {
            /*
             *  What the yuno publishes is not asked for; the first
             *  readings of a watch (only_route) are always asked
             */
            if(!only_route) {
                publications_arm(gobj, yuno, yuno_id, jn_services);
            }
            if(only_route || !publication_is_on(gobj, yuno_id, "__yuno__")) {
                json_t *kw_cpu = json_pack("{s:s}", "service", "__yuno__");
                kw_set_subdict_value(gobj, kw_cpu, "__md_iev__", "agent_watch",
                    json_pack("{s:s, s:s, s:s, s:s}", "yuno_id", yuno_id, "kind", "cpu", "service", "",
                        "route", only_route? only_route : "")
                );
                stats_to_yuno(gobj, yuno, "", kw_cpu, gobj);
            }

            const char *service; json_t *jn_;
            json_object_foreach(jn_services, service, jn_) {
                if(!only_route && publication_is_on(gobj, yuno_id, service)) {
                    continue;
                }
                json_t *kw_app = json_object();
                if(!empty_string(service)) {
                    json_object_set_new(kw_app, "service", json_string(service));
                }
                kw_set_subdict_value(gobj, kw_app, "__md_iev__", "agent_watch",
                    json_pack("{s:s, s:s, s:s, s:s}", "yuno_id", yuno_id, "kind", "app", "service", service,
                        "route", only_route? only_route : "")
                );
                stats_to_yuno(gobj, yuno, "", kw_app, gobj);
            }
        } else if(!only_route) {
            json_object_del(priv->publishing, yuno_id);  // no process: nothing is published
        }
        JSON_DECREF(yuno)
    }

    watch_node_readings(gobj, only_route, jn_pids);
    JSON_DECREF(jn_pids)

    /*
     *  The yunos nobody watches any more stop publishing
     */
    if(!only_route) {
        void *n2; const char *pub_yuno_id; json_t *jn_pub;
        json_object_foreach_safe(priv->publishing, n2, pub_yuno_id, jn_pub) {
            if(!json_object_get(jn_asked, pub_yuno_id)) {
                publications_stop(gobj, pub_yuno_id);
            }
        }
    }

    JSON_DECREF(jn_asked)
    return 0;
}

/***************************************************************************
 *  The readings of the machine (kind "node") and of the process of each
 *  watched yuno that runs (kind "proc"), for the watches that asked for
 *  them (node=1): read here once per tick, from /proc and /sys, with no
 *  round trip to a yuno (node_sample.h). With `only_route`, for that watch
 *  only (the first readings of a new or renewed one): the last ones of the
 *  tick, when it runs. The rates of the tick are measured from its own last
 *  sample, shared by every watch: up to 7.34.57 each renewal moved it, and
 *  the next tick gave everybody a rate over the milliseconds in between.
 *  `jn_pids`: {yuno_id: pid} of the watched yunos that run (not owned).
 ***************************************************************************/
PRIVATE void watch_node_readings(hgobj gobj, const char *only_route, json_t *jn_pids)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*
     *  The yunos of the watches with node=1
     */
    json_t *jn_node_yunos = json_object();
    BOOL any = FALSE;
    const char *route_name; json_t *jn_watch;
    json_object_foreach(priv->watches, route_name, jn_watch) {
        if(only_route && strcmp(route_name, only_route) != 0) {
            continue;
        }
        if(!json_is_true(json_object_get(jn_watch, "node"))) {
            continue;
        }
        any = TRUE;
        json_t *jn_yunos = kw_get_dict(gobj, jn_watch, "yunos", 0, KW_REQUIRED);
        const char *yuno_id; json_t *jn_;
        json_object_foreach(jn_yunos, yuno_id, jn_) {
            json_object_set_new(jn_node_yunos, yuno_id, json_true());
        }
    }
    if(!any) {
        JSON_DECREF(jn_node_yunos)
        return;
    }

    uint64_t now_ms = time_in_milliseconds_monotonic();
    uint64_t max_age_ms = 2 * (uint64_t)priv->watch_period;     // older: the tick does not run
    json_t *jn_node = only_route? node_sample_last(priv->node_sample, now_ms, max_age_ms) : NULL;
    if(!jn_node) {
        char store_dir[PATH_MAX];
        if(!build_path(store_dir, sizeof(store_dir), yuneta_root_dir(), "store", NULL)) {
            store_dir[0] = 0;   // Error already logged: no figures of the store
        }
        jn_node = node_sample_read(gobj, "/proc", "/sys", store_dir, priv->node_sample, now_ms);
    }
    json_t *jn_reading = json_pack("{s:s, s:s, s:s, s:i, s:o}",
        "yuno_id", "",
        "kind", "node",
        "service", "",
        "result", 0,
        "data", jn_node
    );
    watch_send(gobj, only_route, NULL, NULL, jn_reading, TRUE);
    JSON_DECREF(jn_reading)

    const char *yuno_id; json_t *jn_;
    json_object_foreach(jn_node_yunos, yuno_id, jn_) {
        pid_t pid = (pid_t)json_integer_value(json_object_get(jn_pids, yuno_id));
        if(pid <= 1) {
            continue;   // no process: its state reading says so
        }
        json_t *jn_proc = only_route?
            proc_sample_last(priv->node_sample, pid, now_ms, max_age_ms) : NULL;
        if(!jn_proc) {
            jn_proc = proc_sample_read(gobj, "/proc", pid, priv->node_sample, now_ms);
        }
        if(!jn_proc) {
            continue;   // the process ended between two readings
        }
        json_t *jn_r = json_pack("{s:s, s:s, s:s, s:i, s:o}",
            "yuno_id", yuno_id,
            "kind", "proc",
            "service", "",
            "result", 0,
            "data", jn_proc
        );
        watch_send(gobj, only_route, yuno_id, NULL, jn_r, TRUE);
        JSON_DECREF(jn_r)
    }
    if(!only_route) {
        node_sample_forget_procs(priv->node_sample);
    }
    JSON_DECREF(jn_node_yunos)
}

/***************************************************************************
 *  publish-stats to a yuno: the stats of `service` (`__yuno__` is the cpu
 *  reading of a watch, "" the service named as the role, as
 *  stats_to_yuno() reads it) at the period of the watches, with watch_ttl
 *  as its ttl. Its readings come back as the agent's own stats answers,
 *  marked in __md_iev__`agent_watch like the ones watch_tick() asks for;
 *  the answer to the command itself is marked in __md_iev__`agent_publish
 *  (publication_answer()).
 ***************************************************************************/
PRIVATE int publication_ask(
    hgobj gobj,
    json_t *yuno,   // not owned
    const char *yuno_id,
    const char *service,
    json_int_t pid,
    BOOL stop
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    BOOL cpu = strcmp(service, "__yuno__")==0;
    const char *stats_service = service;
    if(empty_string(stats_service)) {
        stats_service = kw_get_str(gobj, yuno, "yuno_role", "", 0);
    }
    json_int_t ttl = gobj_read_integer_attr(gobj, "watch_ttl");

    json_t *kw_pub = json_pack("{s:s, s:s, s:I, s:I, s:b}",
        "service", "__yuno__",      // the command is the yuno's (C_YUNO)
        "stats_service", stats_service,
        "period", (json_int_t)priv->watch_period,
        "ttl", ttl > 0? ttl : (json_int_t)0,
        "stop", stop
    );
    kw_set_subdict_value(gobj, kw_pub, "__md_iev__", "agent_watch",
        json_pack("{s:s, s:s, s:s, s:s}", "yuno_id", yuno_id, "kind", cpu? "cpu" : "app",
            "service", cpu? "" : service, "route", "")
    );
    kw_set_subdict_value(gobj, kw_pub, "__md_iev__", "agent_publish",
        json_pack("{s:s, s:s, s:I, s:b}", "yuno_id", yuno_id, "service", service,
            "pid", pid, "stop", stop)
    );
    return command_to_yuno(gobj, yuno, "publish-stats", kw_pub, gobj);
}

/***************************************************************************
 *  The yunos publish their own stats (publish-stats, C_YUNO) instead of
 *  being asked for them every period. For a watched yuno and each service
 *  of it somebody watches (`__yuno__`: its cpu reading), ask for a
 *  publication; ask again at half its ttl, when the period of the watches
 *  changes, or when the process does (a new one publishes nothing); stop
 *  the services nobody watches. Until a publication is on, and for good
 *  when the yuno refuses it (one built before 7.28.11, or a service it does
 *  not have), the agent samples the yuno as before.
 ***************************************************************************/
PRIVATE int publications_arm(hgobj gobj, json_t *yuno, const char *yuno_id, json_t *jn_services)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_int_t pid = kw_get_int(gobj, yuno, "yuno_pid", 0, 0);
    json_t *jn_pub = json_object_get(priv->publishing, yuno_id);
    if(jn_pub && kw_get_int(gobj, jn_pub, "pid", 0, KW_REQUIRED) != pid) {
        json_object_del(priv->publishing, yuno_id);
        jn_pub = NULL;
    }

    BOOL again = FALSE;
    if(!jn_pub) {
        jn_pub = json_pack("{s:I, s:I, s:I, s:{}}",
            "pid", pid,
            "period", (json_int_t)0,
            "renew", (json_int_t)0,
            "services"
        );
        json_object_set_new(priv->publishing, yuno_id, jn_pub);
        again = TRUE;
    }
    uint64_t renew = (uint64_t)kw_get_int(gobj, jn_pub, "renew", 0, KW_REQUIRED);
    if(kw_get_int(gobj, jn_pub, "period", 0, KW_REQUIRED) != priv->watch_period ||
            (renew && test_msectimer(renew))) {
        again = TRUE;
    }
    if(again) {
        json_int_t ttl = gobj_read_integer_attr(gobj, "watch_ttl");
        json_object_set_new(jn_pub, "period", json_integer(priv->watch_period));
        json_object_set_new(jn_pub, "renew",
            json_integer(ttl > 0? (json_int_t)start_msectimer(ttl/2) : 0));
    }

    json_t *jn_states = kw_get_dict(gobj, jn_pub, "services", 0, KW_REQUIRED);
    json_t *jn_wanted = json_object();
    json_object_set_new(jn_wanted, "__yuno__", json_true());
    const char *service; json_t *jn_;
    json_object_foreach(jn_services, service, jn_) {
        json_object_set_new(jn_wanted, service, json_true());
    }

    json_object_foreach(jn_wanted, service, jn_) {
        const char *state = json_string_value(json_object_get(jn_states, service));
        if(state && strcmp(state, "refused")==0) {
            continue;   // it does not publish: sampled
        }
        if(!state || again) {
            if(!state) {
                json_object_set_new(jn_states, service, json_string("asked"));
            }
            publication_ask(gobj, yuno, yuno_id, service, pid, FALSE);
        }
    }

    void *n;
    json_object_foreach_safe(jn_states, n, service, jn_) {
        if(json_object_get(jn_wanted, service)) {
            continue;
        }
        if(strcmp(json_string_value(jn_), "refused")!=0) {
            publication_ask(gobj, yuno, yuno_id, service, pid, TRUE);
        }
        json_object_del(jn_states, service);
    }

    JSON_DECREF(jn_wanted)
    return 0;
}

/***************************************************************************
 *  TRUE when the yuno publishes the stats of `service` itself
 ***************************************************************************/
PRIVATE BOOL publication_is_on(hgobj gobj, const char *yuno_id, const char *service)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_pub = json_object_get(priv->publishing, yuno_id);
    json_t *jn_states = jn_pub? json_object_get(jn_pub, "services") : NULL;
    const char *state = jn_states? json_string_value(json_object_get(jn_states, service)) : NULL;
    return (state && strcmp(state, "on")==0)? TRUE : FALSE;
}

/***************************************************************************
 *  Nobody watches the yuno any more: its publications stop
 ***************************************************************************/
PRIVATE int publications_stop(hgobj gobj, const char *yuno_id)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_pub = json_object_get(priv->publishing, yuno_id);
    if(!jn_pub) {
        return 0;
    }
    json_t *yuno = gobj_get_node(
        priv->resource,
        "yunos",
        json_pack("{s:s}", "id", yuno_id),
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        gobj
    );
    json_int_t pid = kw_get_int(gobj, jn_pub, "pid", 0, KW_REQUIRED);
    if(yuno && kw_get_bool(gobj, yuno, "yuno_running", 0, 0) &&
            kw_get_int(gobj, yuno, "yuno_pid", 0, 0) == pid) {
        json_t *jn_states = kw_get_dict(gobj, jn_pub, "services", 0, KW_REQUIRED);
        const char *service; json_t *jn_state;
        json_object_foreach(jn_states, service, jn_state) {
            if(strcmp(json_string_value(jn_state), "refused")!=0) {
                publication_ask(gobj, yuno, yuno_id, service, pid, TRUE);
            }
        }
    }
    JSON_DECREF(yuno)
    json_object_del(priv->publishing, yuno_id);
    return 0;
}

/***************************************************************************
 *  The answer of a yuno to a publish-stats of the agent: it publishes (the
 *  agent stops asking it for those stats) or refuses (it goes on asking).
 *  An answer of another process, or of a service nobody watches, is late.
 ***************************************************************************/
PRIVATE int publication_answer(hgobj gobj, json_t *jn_publish_md, json_t *kw)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(kw_get_bool(gobj, jn_publish_md, "stop", 0, 0)) {
        return 0;
    }
    const char *yuno_id = kw_get_str(gobj, jn_publish_md, "yuno_id", "", KW_REQUIRED);
    const char *service = kw_get_str(gobj, jn_publish_md, "service", "", KW_REQUIRED);
    json_int_t pid = kw_get_int(gobj, jn_publish_md, "pid", 0, KW_REQUIRED);

    json_t *jn_pub = json_object_get(priv->publishing, yuno_id);
    if(!jn_pub || kw_get_int(gobj, jn_pub, "pid", 0, KW_REQUIRED) != pid) {
        return 0;
    }
    json_t *jn_states = kw_get_dict(gobj, jn_pub, "services", 0, KW_REQUIRED);
    const char *state = json_string_value(json_object_get(jn_states, service));
    if(!state) {
        return 0;
    }

    if(kw_get_int(gobj, kw, "result", -1, 0) < 0) {
        if(strcmp(state, "refused")!=0) {
            gobj_log_info(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INFO,
                "msg",          "%s", "publish-stats refused, the agent asks for these stats",
                "yuno_id",      "%s", yuno_id,
                "service",      "%s", service,
                "comment",      "%s", kw_get_str(gobj, kw, "comment", "", 0),
                NULL
            );
        }
        json_object_set_new(jn_states, service, json_string("refused"));
    } else {
        json_object_set_new(jn_states, service, json_string("on"));
    }
    return 0;
}

/***************************************************************************
 *  A reading of a watch came back: send it to the requesters watching it.
 ***************************************************************************/
PRIVATE int watch_answer(hgobj gobj, json_t *jn_watch_md, json_t *kw)
{
    const char *yuno_id = kw_get_str(gobj, jn_watch_md, "yuno_id", "", KW_REQUIRED);
    const char *kind = kw_get_str(gobj, jn_watch_md, "kind", "", KW_REQUIRED);
    const char *service = kw_get_str(gobj, jn_watch_md, "service", "", 0);
    const char *route = kw_get_str(gobj, jn_watch_md, "route", "", 0);

    json_t *jn_data = json_pack("{s:s, s:s, s:s, s:I, s:O?, s:O?}",
        "yuno_id", yuno_id,
        "kind", kind,
        "service", service,
        "result", (json_int_t)kw_get_int(gobj, kw, "result", 0, 0),
        "comment", kw_get_dict_value(gobj, kw, "comment", 0, 0),
        "data", kw_get_dict_value(gobj, kw, "data", 0, 0)
    );
    if(!jn_data) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "cannot build the watch reading",
            "yuno_id",      "%s", yuno_id,
            "kind",         "%s", kind,
            NULL
        );
        return -1;
    }
    watch_send(gobj, empty_string(route)? NULL : route, yuno_id,
        strcmp(kind, "app")==0? service : NULL, jn_data, FALSE);
    JSON_DECREF(jn_data)
    return 0;
}

/***************************************************************************
 *  The channel of a requester closed: its watch goes.
 ***************************************************************************/
PRIVATE int delete_watch_of_channel(hgobj gobj, hgobj channel_gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *route_service = gobj_name(gobj_nearest_top_service(channel_gobj));
    const char *route_child = gobj_name(channel_gobj);

    BOOL deleted = FALSE;
    const char *route_name; json_t *jn_watch; void *n;
    json_object_foreach_safe(priv->watches, n, route_name, jn_watch) {
        if(strcmp(kw_get_str(gobj, jn_watch, "route_service", "", 0), route_service)==0 &&
                strcmp(kw_get_str(gobj, jn_watch, "route_child", "", 0), route_child)==0) {
            json_object_del(priv->watches, route_name);
            deleted = TRUE;
        }
    }
    if(deleted) {
        watch_rearm_timer(gobj);
    }
    return 0;
}

/***************************************************************************
 *      Execute command
 ***************************************************************************/
PRIVATE int exec_startup_command(hgobj gobj)
{
    const char *startup_command = gobj_read_str_attr(gobj, "startup_command");
    if(!empty_string(startup_command)) {
        gobj_log_debug(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_STARTUP,
            "msg",          "%s", "exec_startup_command",
            "cmd",          "%s", startup_command,
            NULL
        );
        /*
         *  run_process2() and not system(): the command starts with no
         *  signal blocked (system() gives it the agent's mask, the signals
         *  it keeps for its signalfd), and SIGQUIT is not set to SIG_IGN
         *  while it runs (that throws away a stop that is pending)
         */
        char *const argv[] = {"sh", "-c", (char *)startup_command, NULL};
        int status = run_process2("/bin/sh", argv);
        if(status != 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "The startup command FAILED",
                "script",       "%s", startup_command,
                "status",       "%d", status,
                "exit_code",    "%d", (status > 0 && WIFEXITED(status))? WEXITSTATUS(status): -1,
                NULL
            );
        }
    }
    return 0;
}

/***************************************************************************
 *  role^name of a yuno: the name of its run script and of its
 *  configuration files. One that does not fit is refused (-1, logged, bf
 *  empty): up to 7.29.3 it was cut, and the files of the yuno were written
 *  under the cut name.
 ***************************************************************************/
PRIVATE int build_role_plus_name(hgobj gobj, char *bf, int bf_len, json_t *yuno)
{
    const char *yuno_role = kw_get_str(gobj, yuno, "yuno_role", "", KW_REQUIRED);
    const char *yuno_name = kw_get_str(gobj, yuno, "yuno_name", "", KW_REQUIRED);

    int n;
    if(empty_string(yuno_name)) {
        n = snprintf(bf, bf_len, "%s",
            yuno_role
        );
    } else {
        n = snprintf(bf, bf_len, "%s^%s",
            yuno_role,
            yuno_name
        );
    }
    if(n < 0 || n >= bf_len) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "role^name of a yuno too long for a file name",
            "yuno_role",    "%s", yuno_role,
            "yuno_name",    "%s", yuno_name,
            NULL
        );
        if(bf_len > 0) {
            *bf = 0;
        }
        return -1;
    }
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int build_role_plus_id(hgobj gobj, char *bf, int bf_len, json_t *yuno)
{
    const char *yuno_role = kw_get_str(gobj, yuno, "yuno_role", "", KW_REQUIRED);
    const char *yuno_name = kw_get_str(gobj, yuno, "yuno_name", "", KW_REQUIRED);
    const char *yuno_id = kw_get_str(gobj, yuno, "id", yuno_name, KW_REQUIRED);

    int n;
    if(empty_string(yuno_id)) {
        n = snprintf(bf, bf_len, "%s",
            yuno_role
        );
    } else {
        n = snprintf(bf, bf_len, "%s^%s",
            yuno_role,
            yuno_id
        );
    }
    if(n < 0 || n >= bf_len) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "role^id of a yuno too long for a directory name",
            "yuno_role",    "%s", yuno_role,
            "yuno_id",      "%s", yuno_id,
            NULL
        );
        if(bf_len > 0) {
            *bf = 0;
        }
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  A name of a binary (its id/role, its version, a tag): one directory or
 *  file name of /yuneta/repos/<tags>/<role>/<version>, and part of the
 *  temporary file that yuno_basic_information() runs through the shell.
 *  Only [A-Za-z0-9._-], not empty, not starting with '.', no "..".
 *  Logged when refused.
 *
 *  build_path() drops a "." segment: a version "." named the role's own
 *  directory (a delete-binary of that record removed every version), a
 *  role "." the directory of the tags, where other roles live.
 ***************************************************************************/
PRIVATE BOOL is_safe_binary_name(hgobj gobj, const char *what, const char *name)
{
    static const char allowed[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-";
    if(empty_string(name) || name[0] == '.' ||
            strspn(name, allowed) != strlen(name) || strstr(name, "..")) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Binary name refused: only [A-Za-z0-9._-], not empty, "
                                  "not starting with '.', no '..'",
            "what",         "%s", what,
            "name",         "%s", name? name: "",
            NULL
        );
        return FALSE;
    }
    return TRUE;
}

/***************************************************************************
 *  Convert json list of names into path
 ***************************************************************************/
PRIVATE char *multiple_dir(char* bf, int bflen, json_t* jn_l)
{
    char *p = bf;
    int ln;

    *bf = 0;

    /*--------------------------------------------------------*
     *  Add domain
     *--------------------------------------------------------*/
    if(jn_l) {
        size_t index;
        json_t *jn_s_domain_name;

        if(!json_is_array(jn_l)) {
            gobj_log_error(0, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "tags is not a list",
                NULL
            );
            return 0;
        }
        json_array_foreach(jn_l, index, jn_s_domain_name) {
            if(!json_is_string(jn_s_domain_name)) {
                gobj_log_error(0, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_PARAMETER,
                    "msg",          "%s", "a tag is not a string",
                    NULL
                );
                *bf = 0;
                return 0;
            }
            if(!is_safe_binary_name(0, "tag", json_string_value(jn_s_domain_name))) {
                *bf = 0;
                return 0;   // Error already logged
            }
            if(index == 0) {
                ln = snprintf(p, bflen, "%s", json_string_value(jn_s_domain_name));
            } else {
                ln = snprintf(p, bflen, "/%s", json_string_value(jn_s_domain_name));
            }
            if(ln<0) {
                gobj_log_error(0, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_INTERNAL,
                    "msg",          "%s", "snprintf() FAILED building tags dir",
                    "domain",       "%s", json_string_value(jn_s_domain_name),
                    NULL
                );
                *bf = 0;
                return 0;
            }
            if(ln >= bflen) {
                /*
                 *  snprintf truncated: the buffer is full and already
                 *  NUL-terminated. Stop before p/bflen advance past the end
                 *  (bflen would go negative and widen to a huge size_t in the
                 *  next snprintf -> out-of-bounds write). A truncated tags
                 *  path would silently place the yuno under a WRONG repos
                 *  dir — surface it.
                 */
                gobj_log_error(0, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_INTERNAL,
                    "msg",          "%s", "tags dir truncated, domain list too long",
                    "tags",         "%s", bf,
                    NULL
                );
                *bf = 0;
                return 0;
            }

            p += ln;
            bflen -= ln;
        }
    }
    return bf;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE char *yuneta_repos_yuno_dir(
    char *bf,
    int bfsize,
    json_t *jn_tags,  // not owned
    const char *yuno_role,
    const char *yuno_version,
    BOOL create)
{
    const char *work_dir = yuneta_root_dir();
    char tags[PATH_MAX];
    if(!multiple_dir(tags, sizeof(tags), jn_tags)) {
        *bf = 0;
        return 0;   // Error already logged
    }

    /*
     *  A path cut here is an ANCESTOR (.../<role>, .../<tags>): up to 7.29.3
     *  delete-binary rmrdir'ed it, every version of the role, and an install
     *  stored the binary there.
     */
    if(!build_path(bf, bfsize, work_dir, "repos", tags, yuno_role, yuno_version, NULL)) {
        *bf = 0;
        return 0;   // Error already logged
    }

    if(create) {
        if(access(bf, 0)!=0) {
            mkrdir(bf, yuneta_xpermission());
            if(access(bf, 0)!=0) {
                *bf = 0;
                return 0;
            }
        }
    }
    return bf;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE char *yuneta_repos_yuno_file(
    char * bf,
    int bfsize,
    json_t *jn_tags, // not owned
    const char *yuno_role,
    const char *yuno_version,
    const char *filename,
    BOOL create)
{
    char repos_dir[PATH_MAX];
    if(!yuneta_repos_yuno_dir(
        repos_dir,
        sizeof(repos_dir),
        jn_tags,
        yuno_role,
        yuno_version,
        create
    )) {
        *bf = 0;
        return 0;   // Error already logged
    }

    if(!build_path(bf, bfsize, repos_dir, filename, NULL)) {
        *bf = 0;
        return 0;   // Error already logged
    }
    return bf;
}

/***************************************************************************
 *  The directory of ONE version of a binary record,
 *  /yuneta/repos/<tags>/<role>/<version>, or NULL (logged, bf empty) when
 *  a name of the record is refused or the path does not fit. Never a
 *  shorter path: a "." or an empty name dropped, or a path cut, names an
 *  ANCESTOR -- every version of the role, or other roles.
 ***************************************************************************/
PRIVATE char *binary_version_dir(
    hgobj gobj,
    char *bf,
    int bfsize,
    json_t *jn_tags, // not owned
    const char *role,
    const char *version
)
{
    if(!is_safe_binary_name(gobj, "id", role) ||
            !is_safe_binary_name(gobj, "version", version)) {
        *bf = 0;
        return 0;   // Error already logged
    }
    /*
     *  The tags are checked by multiple_dir() with the same rule
     */
    return yuneta_repos_yuno_dir(bf, bfsize, jn_tags, role, version, FALSE);
}

/***************************************************************************
 *  Build the private domain of yuno (defined by his realm)
 ***************************************************************************/
PRIVATE char * build_yuno_private_domain(
    hgobj gobj,
    json_t *yuno,
    char *bf,
    int bfsize
)
{
    json_t *realm = get_yuno_realm(gobj, yuno);
    if(!realm) {
        *bf = 0;
        return 0;
    }
    const char *realm_owner = kw_get_str(gobj, realm, "realm_owner", 0, KW_REQUIRED);
    const char *realm_role = kw_get_str(gobj, realm, "realm_role", 0, KW_REQUIRED);
    const char *realm_name = kw_get_str(gobj, realm, "realm_name", 0, KW_REQUIRED);
    const char *realm_env = kw_get_str(gobj, realm, "realm_env", 0, KW_REQUIRED);

    char url[NAME_MAX];
    int n = snprintf(url, sizeof(url), "%s.%s.%s", realm_name, realm_role, realm_env);
    if(n < 0 || n >= (int)sizeof(url)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "name.role.env of a realm too long for a directory name",
            "realm_name",   "%s", realm_name,
            "realm_role",   "%s", realm_role,
            "realm_env",    "%s", realm_env,
            NULL
        );
        json_decref(realm);
        *bf = 0;
        return 0;
    }

    char role_plus_id[NAME_MAX];
    if(build_role_plus_id(gobj, role_plus_id, sizeof(role_plus_id), yuno) < 0) {
        json_decref(realm);
        *bf = 0;
        return 0;   // Error already logged
    }

    char *ret = build_path(bf, bfsize, "realms", realm_owner, url, role_plus_id, NULL);
    json_decref(realm);     // realm_owner lives in it
    if(!ret) {
        *bf = 0;
        return 0;   // Error already logged
    }
    return bf;
}

/***************************************************************************
 *  Remove the attributes the yuno saved of its own (the persistent attrs
 *  of its C_YUNO: its trace levels, and what was written to its __yuno__
 *  with persistence), at the delete of the WHOLE yuno (whole=1, or its
 *  only release): a yuno created again with the same id took them up, its
 *  trace on and `traced` false. Up to 7.30.22 they survived the delete, up
 *  to 7.30.23 a delete by the only release. The rest of its data is left. A yuno
 *  whose binary fixes its own domain_dir (logcenter, webstats) saves them
 *  elsewhere, out of the agent's knowledge: not removed.
 ***************************************************************************/
PRIVATE int remove_saved_attrs_of_yuno(hgobj gobj, json_t *yuno)
{
    char private_domain[PATH_MAX];
    if(!build_yuno_private_domain(gobj, yuno, private_domain, sizeof(private_domain))) {
        return -1;  // Error already logged
    }

    /*
     *  The name dbsimple gives it: <gclass>-<gobj name>-persistent-attrs.json,
     *  the gobj name of a yuno being its yuno_name
     */
    const char *yuno_name = kw_get_str(gobj, yuno, "yuno_name", "", KW_REQUIRED);
    char filename[NAME_MAX];
    int n = snprintf(filename, sizeof(filename), "%s-%s-persistent-attrs.json", C_YUNO, yuno_name);
    if(n < 0 || n >= (int)sizeof(filename)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "yuno_name too long for the file of its saved attrs",
            "yuno_id",      "%s", SDATA_GET_ID(yuno),
            "yuno_name",    "%s", yuno_name,
            NULL
        );
        return -1;
    }

    char path[PATH_MAX];
    if(!build_path(path, sizeof(path), yuneta_root_dir(), private_domain, "data", filename, NULL)) {
        return -1;  // Error already logged
    }

    if(unlink(path) < 0) {
        if(errno == ENOENT) {
            return 0;
        }
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot remove the saved attrs of a yuno deleted whole",
            "yuno_id",      "%s", SDATA_GET_ID(yuno),
            "path",         "%s", path,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return -1;
    }

    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INFO,
        "msg",          "%s", "Saved attrs of a yuno deleted whole removed (its trace levels among them)",
        "yuno_id",      "%s", SDATA_GET_ID(yuno),
        "path",         "%s", path,
        NULL
    );
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE char * build_yuno_bin_path(hgobj gobj, json_t *yuno, char *bf, int bfsize, BOOL create_dir)
{
    char private_domain[PATH_MAX];
    if(!build_yuno_private_domain(gobj, yuno, private_domain, sizeof(private_domain))) {
        *bf = 0;
        return 0;   // Error already logged
    }

    const char *work_dir = yuneta_root_dir();
    if(!build_path(bf, bfsize, work_dir, private_domain, "bin", NULL)) {
        *bf = 0;
        return 0;   // Error already logged
    }

    if(create_dir) {
        if(mkrdir(bf, yuneta_xpermission())<0) {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot create directory",
                "path",         "%s", bf,
                "errno",        "%d", errno,
                "serrno",       "%s", strerror(errno),
                NULL
            );
        }
    }
    return bf;
}

/***************************************************************************
 *  A configuration file the agent did not finish (it died between the
 *  write and the rename) leaves a temporary file in the yuno's bin
 *  directory. Removed at the agent's start, when no write is under way,
 *  for every yuno: up to 7.25.21 only the next launch of that yuno removed
 *  it, and a yuno not launched again kept it.
 ***************************************************************************/
PRIVATE int remove_temp_config_files_of_yunos(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *iter = gobj_list_nodes(
        priv->resource,
        "yunos",
        json_object(), // filter
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        gobj
    );

    int ret = 0;
    int idx; json_t *yuno;
    json_array_foreach(iter, idx, yuno) {
        char private_domain[PATH_MAX];
        if(!build_yuno_private_domain(gobj, yuno, private_domain, sizeof(private_domain))) {
            // Error already logged (no realm): no bin directory to look at
            ret = -1;
            continue;
        }
        char yuno_bin_path[PATH_MAX];
        if(!build_yuno_bin_path(gobj, yuno, yuno_bin_path, sizeof(yuno_bin_path), FALSE)) {
            ret = -1;   // Error already logged
            continue;
        }
        if(remove_temp_yuno_config_files(gobj, yuno_bin_path) < 0) {
            ret = -1;   // Error already logged
        }
    }
    JSON_DECREF(iter)

    return ret;
}

/***************************************************************************
 *  The roles of a closed leaf name commands of this binary, so what they
 *  grant follows the binary. The seeds of Authz.initial_load create a
 *  record that is missing and never rewrite one that is present, so a
 *  command added to one of them in a release did not reach a store that
 *  had the role already (list-listening-ports of agent-read in 7.34.45:
 *  refused on a closed leaf). At every play, the grant of each of these
 *  roles -- the fields `permission`, `permissions` and `parameters` that
 *  its seed names -- is written over the stored one when they differ.
 *  Nothing else of the role is touched (its description, `disabled`, its
 *  links), and no other role.
 ***************************************************************************/
PRIVATE int refresh_leaf_roles(hgobj gobj)
{
    static const char *leaf_roles[] = {     // seeded in main.c
        "agent-deploy",
        "agent-operate",
        "agent-read",
        "agent-test",
        0
    };
    static const char *grant_fields[] = {
        "permission",
        "permissions",
        "parameters",
        0
    };
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    hgobj gobj_authzs_db = gobj_find_service("treedb_authzs", FALSE);
    if(!gobj_authzs_db || !gobj_is_running(gobj_authzs_db)) {
        /*
         *  The agent goes on without its store of users (C_AUTHZ said why
         *  when it did not open): nothing to refresh.
         */
        return 0;
    }

    json_t *seeds = kw_get_list(
        gobj,
        gobj_read_json_attr(priv->gobj_authz, "initial_load"),
        "roles",
        0,
        0
    );

    int ret = 0;
    for(int i = 0; leaf_roles[i]; i++) {
        const char *role_id = leaf_roles[i];

        json_t *seed = NULL;
        size_t idx; json_t *item;
        json_array_foreach(seeds, idx, item) {
            const char *id = json_string_value(json_object_get(item, "id"));
            if(id && strcmp(id, role_id)==0) {
                seed = item;
                break;
            }
        }
        if(!seed) {
            /*
             *  Not seeded: the json file wrote another case of the key, and
             *  its seeds replace these (see main.c). C_NODE does not create
             *  the role either.
             */
            continue;
        }

        json_t *node = gobj_get_node( // Return is YOURS
            gobj_authzs_db,
            "roles",
            json_pack("{s:s}", "id", role_id),
            json_pack("{s:b}", "only_id", 1),
            gobj
        );
        if(!node) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_AUTH,
                "msg",          "%s", "A role of a leaf is seeded but it is not in the store of users",
                "role_id",      "%s", role_id,
                NULL
            );
            ret = -1;
            continue;
        }

        json_t *kw_update = json_pack("{s:s}", "id", role_id);
        json_t *changed = json_array();
        for(int f = 0; grant_fields[f]; f++) {
            json_t *seed_value = json_object_get(seed, grant_fields[f]);
            if(!seed_value) {
                continue;
            }
            if(!json_equal(seed_value, json_object_get(node, grant_fields[f]))) {
                json_object_set_new(kw_update, grant_fields[f], json_deep_copy(seed_value));
                json_array_append_new(changed, json_string(grant_fields[f]));
            }
        }
        JSON_DECREF(node)

        if(json_array_size(changed) == 0) {
            JSON_DECREF(kw_update)
            JSON_DECREF(changed)
            continue;
        }

        json_t *updated = gobj_update_node( // Return is YOURS
            gobj_authzs_db,
            "roles",
            kw_update,  // owned
            0,          // a plain update: no links move
            gobj
        );
        if(!updated) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_AUTH,
                "msg",          "%s", "Cannot write the grant of a role of a leaf from the binary (see the previous log)",
                "role_id",      "%s", role_id,
                "fields",       "%j", changed,
                NULL
            );
            ret = -1;
        } else {
            gobj_log_info(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_AUTH,
                "msg",          "%s", "The grant of a role of a leaf written from the binary",
                "role_id",      "%s", role_id,
                "fields",       "%j", changed,
                NULL
            );
            JSON_DECREF(updated)
        }
        JSON_DECREF(changed)
    }

    return ret;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE char * build_yuno_log_path(hgobj gobj, json_t *yuno, char *bf, int bfsize, BOOL create_dir)
{
    char private_domain[PATH_MAX];
    if(!build_yuno_private_domain(gobj, yuno, private_domain, sizeof(private_domain))) {
        *bf = 0;
        return 0;   // Error already logged
    }

    const char *work_dir = yuneta_root_dir();
    if(!build_path(bf, bfsize, work_dir, private_domain, "logs", NULL)) {
        *bf = 0;
        return 0;   // Error already logged
    }

    if(create_dir) {
        if(mkrdir(bf, yuneta_xpermission())<0) {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot create directory",
                "path",         "%s", bf,
                "errno",        "%d", errno,
                "serrno",       "%s", strerror(errno),
                NULL
            );
        }
    }
    return bf;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *find_required_services_size(
    hgobj gobj,
    json_t *hs_binary,
    json_t *jn_config_required_services  // owned
)
{
    json_t *jn_required_services = json_array();

    json_t *_jn_required_services = SDATA_GET_JSON(hs_binary, "required_services");
    if(_jn_required_services) {
        json_array_extend(jn_required_services, _jn_required_services);
    }
    int idx; json_t *jn_service;
    json_array_foreach(jn_config_required_services, idx, jn_service) {
        const char *service = json_string_value(jn_service);
        if(!json_str_in_list(gobj, jn_required_services, service, FALSE)) {
            json_array_append_new(jn_required_services, json_string(service));
        }
    }
    JSON_DECREF(jn_config_required_services)

    return jn_required_services;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *get_yuno_realm(hgobj gobj, json_t *yuno)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *realm_id = kw_get_str(gobj, yuno, "realm_id`0", "", KW_REQUIRED);
    json_t *hs_realm = gobj_get_node(
        priv->resource,
        "realms",
        json_pack("{s:s}", "id", realm_id),
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        gobj
    );
    if(!hs_realm) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "no realm found",
            "realm_id",     "%s", realm_id,
            NULL
        );
        return 0;
    }
    return hs_realm;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *get_yuno_binary(hgobj gobj, json_t *yuno)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *snaps = gobj_list_snaps(
        priv->resource,
        json_pack("{s:b}", "active", 1),
        gobj
    );
    BOOL is_snap_activated = json_array_size(snaps)?TRUE:FALSE;
    JSON_DECREF(snaps);

    json_t *kw_find = json_pack("{s:s, s:s}",
        "id", SDATA_GET_STR(yuno, "yuno_role"),
        "version", SDATA_GET_STR(yuno, "role_version")
    );
    json_t *binaries = gobj_list_nodes(
        priv->resource,
        "binaries",
        json_incref(kw_find), // filter
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        gobj
    );
    if(json_array_size(binaries)==0) {
        if(is_snap_activated) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "primary binary not found",
                NULL
            );
            JSON_DECREF(kw_find);
            JSON_DECREF(binaries);
            return 0;
        }

        JSON_DECREF(binaries);
        binaries = gobj_list_instances(
            priv->resource,
            "binaries",
            "",
            json_incref(kw_find), // filter
            json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
            gobj
        );
        if(json_array_size(binaries)==0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "secondary binary not found",
                NULL
            );
            JSON_DECREF(kw_find);
            JSON_DECREF(binaries);
            return 0;
        }
    }

    json_t *hs_binary = json_array_get(binaries, 0);
    json_incref(hs_binary);
    json_decref(kw_find);
    json_decref(binaries);
    return hs_binary;

}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *get_yuno_config(hgobj gobj, json_t *yuno, BOOL quiet)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *snaps = gobj_list_snaps(
        priv->resource,
        json_pack("{s:b}", "active", 1),
        gobj
    );
    BOOL is_snap_activated = json_array_size(snaps)?TRUE:FALSE;
    JSON_DECREF(snaps);

    char config_name[80];
    snprintf(config_name, sizeof(config_name), "%s.%s",
        SDATA_GET_STR(yuno, "yuno_role"),
        SDATA_GET_STR(yuno, "yuno_name")
    );

    json_t *kw_find = json_pack("{s:s, s:s}",
        "id", config_name,
        "version", SDATA_GET_STR(yuno, "name_version")
    );
    json_t *configurations = gobj_list_nodes(
        priv->resource,
        "configurations",
        json_incref(kw_find), // filter
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        gobj
    );

    if(json_array_size(configurations)==0) {
        if(is_snap_activated) {
            if(!quiet) {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_INTERNAL,
                    "msg",          "%s", "primary configuration not found",
                    NULL
                );
            }
            JSON_DECREF(kw_find);
            JSON_DECREF(configurations);
            return 0;
        }

        JSON_DECREF(configurations);
        configurations = gobj_list_instances(
            priv->resource,
            "configurations",
            "",
            json_incref(kw_find), // filter
            json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
            gobj
        );
        if(json_array_size(configurations)==0) {
            if(!quiet) {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_INTERNAL,
                    "msg",          "%s", "secondary configuration not found",
                    NULL
                );
            }
            JSON_DECREF(kw_find);
            JSON_DECREF(configurations);
            return 0;
        }
    }

    json_t *hs_configuration = json_array_get(configurations, 0);
    json_incref(hs_configuration);
    json_decref(kw_find);
    json_decref(configurations);
    return hs_configuration;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *find_public_service(
    hgobj gobj,
    const char *yuno_id,
    const char *service
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char *resource = "public_services";

    json_t *kw_find = json_pack("{s:s}",
        "service", service
    );
    if(!empty_string(yuno_id)) {
        json_object_set_new(kw_find, "yuno_id", json_string(yuno_id));
    }

    json_t *iter_find = gobj_list_nodes(
        priv->resource,
        resource,
        kw_find, // filter
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        gobj
    );

    json_t *hs = json_array_get(iter_find, 0);

    json_incref(hs);
    JSON_DECREF(iter_find);
    return hs;
}


/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int write_service_client_connectors(
    hgobj gobj,
    json_t *yuno,
    const char *config_path,
    json_t *jn_required_services
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *realm_id_ = kw_get_str(gobj, yuno, "realm_id`0", "", KW_REQUIRED);
    const char *yuno_role_ = kw_get_str(gobj, yuno, "yuno_role", "", KW_REQUIRED);
    const char *yuno_name_ = kw_get_str(gobj, yuno, "yuno_name", "", KW_REQUIRED);
    const char *yuno_id_ = kw_get_str(gobj, yuno, "id", "", KW_REQUIRED);

    json_t *hs_binary = get_yuno_binary(gobj, yuno);
    json_t *jn_services = json_array();
    json_t *jn_yuno_services = json_pack("{s:o}",
        "services", jn_services
    );
    size_t index;
    json_t *jn_service;
    json_array_foreach(jn_required_services, index, jn_service) {
        const char *yuno_service = json_string_value(jn_service);
        if(empty_string(yuno_service)) {
            continue;
        }
        json_t *hs_service = find_required_service(gobj, priv->resource, yuno_service, realm_id_);
        if(!hs_service) {
            gobj_log_error(gobj, 0,
                "function",         "%s", __FUNCTION__,
                "msgset",           "%s", MSGSET_SERVICE,
                "msg",              "%s", "required service NOT FOUND",
                "required service", "%s", yuno_service,
                "required yuno_id", "%s", yuno_id_,
                "realm_id",         "%s", realm_id_,
                "yuno_role",        "%s", yuno_role_,
                "yuno_name",        "%s", yuno_name_,
                NULL
            );
            continue;
        }
        json_t *jn_connector = SDATA_GET_JSON(hs_service, "connector");
        if(!jn_connector) {
            gobj_log_error(gobj, 0,
                "function",         "%s", __FUNCTION__,
                "msgset",           "%s", MSGSET_SERVICE,
                "msg",              "%s", "service connector NULL",
                "required service", "%s", yuno_service,
                "required yuno_id", "%s", yuno_id_,
                "realm_id",         "%s", realm_id_,
                "yuno_role",        "%s", yuno_role_,
                "yuno_name",        "%s", yuno_name_,
                NULL
            );
            continue;
        }
        const char *url = SDATA_GET_STR(hs_service, "url");
        const char *realm_id = SDATA_GET_STR(hs_service, "realm_id");
        const char *yuno_role = SDATA_GET_STR(hs_service, "yuno_role");
        const char *yuno_name = SDATA_GET_STR(hs_service, "yuno_name");
        const char *schema = SDATA_GET_STR(hs_service, "schema");
        const char *ip =  SDATA_GET_STR(hs_service, "ip");
        uint32_t port_ =  SDATA_GET_INT(hs_service, "port");
        char port[32];
        snprintf(port, sizeof(port), "%d", port_);
        json_t * jn_config_variables = json_pack("{s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s}",
            "__realm_id__", realm_id,
            "__yuno_name__", yuno_name,
            "__yuno_role__", yuno_role,
            "__yuno_service__", yuno_service,
            "__ip__", ip,
            "__port__", port,
            "__schema__", schema,
            "__url__", url
        );

        json_t *kw_connector = json_replace_var( // old kw_apply_json_config_variables
            json_incref(jn_connector), // owned
            jn_config_variables // owned
        );

        json_array_append_new(jn_services, kw_connector);
        json_decref(hs_service);
    }

    int ret = write_yuno_json_file( // save: service connectors
        gobj,
        jn_yuno_services, // owned
        config_path
    );

    json_decref(hs_binary);

    return ret;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *assigned_yuno_global_service_variables(
    hgobj gobj,
    const char *yuno_id,
    const char *yuno_name,
    const char *yuno_role
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    json_t *jn_global_content = json_object();

    /*
     *  Busca los servicios públicos de este yuno.
     */

    /*
     *  Crea una entrada en global por servicio: "__service__`__json_config_variables__"
     *  con
     *      __realm_id__
     *      __yuno_name__
     *      __yuno_role__
     *      __yuno_service__
     *      __url__
     *      __port__
     *      __ip__
     *
     */
    json_t *kw_find = json_pack("{s:s}",
        "yuno_id", yuno_id
    );
    json_t *iter = gobj_list_nodes(
        priv->resource,
        "public_services",
        kw_find, // filter
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        gobj
    );

    int idx; json_t *hs;
    json_array_foreach(iter, idx, hs) {
        /*
         *  Add the service variables
         */
        const char *service = SDATA_GET_STR(hs, "service");
        char key[256];
        snprintf(key, sizeof(key), "%s.__json_config_variables__", service);
        json_t *jn_variables = json_object();
        json_object_set_new(jn_global_content, key, jn_variables);

        const char *ip = SDATA_GET_STR(hs, "ip");
        const char *realm_id = SDATA_GET_STR(hs, "realm_id");
        uint32_t port_ = SDATA_GET_INT(hs, "port");
        char port[32];
        snprintf(port, sizeof(port), "%d", port_);
        const char *url = SDATA_GET_STR(hs, "url");

        json_object_set_new(jn_variables, "__realm_id__", json_string(realm_id));
        json_object_set_new(jn_variables, "__yuno_name__", json_string(yuno_name));
        json_object_set_new(jn_variables, "__yuno_role__", json_string(yuno_role));
        json_object_set_new(jn_variables, "__yuno_service__", json_string(service));
        json_object_set_new(jn_variables, "__ip__", json_string(ip));
        json_object_set_new(jn_variables, "__port__", json_string(port));
        json_object_set_new(jn_variables, "__url__", json_string(url));
    }
    JSON_DECREF(iter)

    return jn_global_content;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE gbuffer_t *build_yuno_running_script(
    hgobj gobj,
    gbuffer_t *gbuf_script,
    json_t *yuno,
    char *bfbinary,
    int bfbinary_size,
    BOOL only_double_quotes
)
{
    const char *work_dir = yuneta_root_dir();
    const char *yuno_id = SDATA_GET_ID(yuno);

    if(bfbinary && bfbinary_size > 0) {
        bfbinary[0] = '\0';
    }

    /*
     *  Build the domain of yuno (defined by his realm)
     */
    char domain_dir[PATH_MAX];
    if(!build_yuno_private_domain(gobj, yuno, domain_dir, sizeof(domain_dir))) {
        return 0;   // Error already logged
    }

    char yuno_bin_path[PATH_MAX];
    if(!build_yuno_bin_path(gobj, yuno, yuno_bin_path, sizeof(yuno_bin_path), TRUE)) {
        return 0;   // Error already logged
    }

    json_t *hs_realm = get_yuno_realm(gobj, yuno);
    if(!hs_realm) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "get_yuno_realm() FAILED",
            "yuno_id",      "%s", yuno_id,
            NULL
        );
        return 0;
    }
    const char *bind_ip = SDATA_GET_STR(hs_realm, "bind_ip");
    const char *realm_owner = kw_get_str(gobj, hs_realm, "realm_owner", "", KW_REQUIRED);
    const char *realm_role = kw_get_str(gobj, hs_realm, "realm_role", "", KW_REQUIRED);
    const char *realm_name = kw_get_str(gobj, hs_realm, "realm_name", "", KW_REQUIRED);
    const char *realm_env = kw_get_str(gobj, hs_realm, "realm_env", "", KW_REQUIRED);

    BOOL multiple = kw_get_bool(gobj, yuno, "yuno_multiple", 0, KW_REQUIRED);
    const char *yuno_role = kw_get_str(gobj, yuno, "yuno_role", "", KW_REQUIRED);
    const char *yuno_name = kw_get_str(gobj, yuno, "yuno_name", "", KW_REQUIRED);
    const char *yuno_tag = kw_get_str(gobj, yuno, "yuno_tag", "", KW_REQUIRED);
    const char *yuno_release = kw_get_str(gobj, yuno, "yuno_release", "", KW_REQUIRED);
    json_int_t launch_id = kw_get_int(gobj, yuno, "launch_id", 0, KW_REQUIRED);

    /*
     *  Node placement, injected as __yuno__ attrs (c_yuno reads
     *  "sched_priority"/"cpu_core"). These are only defaults: the user config
     *  file, merged after this one, wins.
     */
    json_int_t sched_priority = kw_get_int(gobj, yuno, "sched_priority", 20, 0);
    json_int_t cpu_core = kw_get_int(gobj, yuno, "cpu_core", 0, 0);

    json_t *binary = get_yuno_binary(gobj, yuno);
    if(!binary) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "get_yuno_binary() FAILED",
            "yuno_id",      "%s", yuno_id,
            "yuno_role",    "%s", yuno_role,
            "yuno_release", "%s", yuno_release,
            NULL
        );
        json_decref(hs_realm);
        return 0;
    }
    const char *binary_path = kw_get_str(gobj, binary, "binary", "", KW_REQUIRED);
    char role_plus_name[NAME_MAX];
    if(build_role_plus_name(gobj, role_plus_name, sizeof(role_plus_name), yuno) < 0) {
        json_decref(hs_realm);
        json_decref(binary);
        return 0;   // Error already logged
    }

    /*
     *  Build the run script
     */
    snprintf(bfbinary, bfbinary_size, "%s", binary_path);

    char config_file_name[PATH_MAX+15];
    char config_path[(PATH_MAX+15)*2];
    int n_config = 0;
    BOOL write_failed = FALSE;
    gbuffer_printf(gbuf_script, "[");

    if(1) {
        /*-------------------------------------------*
         *      Put environment and yuno variables
         *-------------------------------------------*/
        snprintf(config_file_name, sizeof(config_file_name), "%d-%s",
            n_config+1,
            role_plus_name
        );
        snprintf(config_path, sizeof(config_path), "%s/%s.json", yuno_bin_path, config_file_name);

        json_t *jn_global = assigned_yuno_global_service_variables(
            gobj,
            yuno_id,
            yuno_name,
            yuno_role
        );
        json_t *jn_node_variables = gobj_read_json_attr(gobj, "node_variables");
        if(jn_node_variables) {
            json_object_update(jn_global, jn_node_variables);
        }

        const char *node_owner = gobj_yuno_node_owner();
        if(empty_string(node_owner)) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "node_owner EMPTY",
                NULL
            );
            node_owner = "none";
        }

        json_t *jn_environment = json_pack("{s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s}",
            "work_dir", work_dir,
            "domain_dir", domain_dir,
            "node_owner", node_owner,
            "realm_id", SDATA_GET_STR(yuno, "realm_id`0"),
            "realm_owner", realm_owner,
            "realm_role", realm_role,
            "realm_name", realm_name,
            "realm_env", realm_env
        );
        json_t *jn_content = json_pack("{s:o, s:o, s:{s:s, s:s, s:s, s:s, s:s, s:b, s:I, s:I, s:I}}",
            "global", jn_global,
            "environment", jn_environment,
            "yuno",
                "yuno_id", yuno_id,
                "yuno_name", yuno_name,
                "yuno_tag", yuno_tag,
                "yuno_release", yuno_release,
                "bind_ip", bind_ip,
                "yuno_multiple", multiple,
                "launch_id", (json_int_t)launch_id,
                "sched_priority", (json_int_t)sched_priority,
                "cpu_core", (json_int_t)cpu_core
        );
        json_t *jn_agent_environment = gobj_read_json_attr(gobj, "agent_environment");
        if(jn_agent_environment) {
            // HACK Override the yuno environment by agent environment.
            json_object_update(jn_environment, jn_agent_environment);
        }

        if(write_yuno_json_file( // save: environment and yuno variables
                gobj,
                jn_content, // owned
                config_path)<0) {
            write_failed = TRUE;    // Error already logged
        }
        if(n_config > 0) {
            gbuffer_printf(gbuf_script, ",");
        }
        if(only_double_quotes) {
            gbuffer_printf(gbuf_script, "\\\"%s\\\"", config_path);
        } else {
            gbuffer_printf(gbuf_script, "\"%s\"", config_path);
        }
        n_config++;
    }

    if(1) {
        /*------------------------------------*
         *      Put agent client service
         *------------------------------------*/
        snprintf(config_file_name, sizeof(config_file_name), "%d-%s",
            n_config+1,
            role_plus_name
        );
        snprintf(config_path, sizeof(config_path), "%s/%s.json", yuno_bin_path, config_file_name);

        gbuffer_t *gbuf_config = gbuffer_create((size_t)4*1024, 256*1024);
        char *client_agent_config = gbmem_strdup(agent_filter_chain_config);
        helper_quote2doublequote(client_agent_config);

        gbuffer_printf(
            gbuf_config,
            client_agent_config,
            SDATA_GET_STR(yuno, "realm_id`0"),
            yuno_id
        );

        if(write_yuno_config_file( // save: agent connector
                gobj,
                gbuf_config, // owned
                config_path)<0) {
            write_failed = TRUE;    // Error already logged
        }
        if(n_config > 0) {
            gbuffer_printf(gbuf_script, ",");
        }
        if(only_double_quotes) {
            gbuffer_printf(gbuf_script, "\\\"%s\\\"", config_path);
        } else {
            gbuffer_printf(gbuf_script, "\"%s\"", config_path);
        }

        n_config++;

        gbmem_free(client_agent_config);

        /*--------------------------------------*
         *      Put yuno configuration
         *--------------------------------------*/
        json_t *jn_config_required_services = 0;
        json_t *hs_config = get_yuno_config(gobj, yuno, FALSE);
        if(hs_config) {
            snprintf(config_file_name, sizeof(config_file_name), "%d-%s",
                n_config+1,
                role_plus_name
            );
            snprintf(config_path, sizeof(config_path),
                "%s/%s.json",
                yuno_bin_path,
                config_file_name
            );

            json_t *content = SDATA_GET_JSON(hs_config, "zcontent");

            jn_config_required_services = kw_get_list(gobj, content, "yuno`required_services", 0, 0);
            if(jn_config_required_services) {
                json_incref(jn_config_required_services);
            }

            /*
             *  Exactly as it is: up to 7.29.2 through json2str(), its reals
             *  at 12 digits, into a gbuffer of 256 KB that cut a larger one
             */
            JSON_INCREF(content);
            if(write_yuno_json_file( // save: user configurations
                    gobj,
                    content, // owned
                    config_path)<0) {
                write_failed = TRUE;    // Error already logged
            }
            if(n_config > 0) {
                gbuffer_printf(gbuf_script, ",");
            }
            if(only_double_quotes) {
                gbuffer_printf(gbuf_script, "\\\"%s\\\"", config_path);
            } else {
                gbuffer_printf(gbuf_script, "\"%s\"", config_path);
            }
            n_config++;

            json_decref(hs_config);
        }

        /*--------------------------------------*
         *      Put required service clients
         *--------------------------------------*/
        json_t *jn_required_services = find_required_services_size(gobj, binary, jn_config_required_services);
        if(json_array_size(jn_required_services)>0) {
            snprintf(config_file_name, sizeof(config_file_name), "%d-%s",
                n_config+1,
                role_plus_name
            );
            snprintf(config_path, sizeof(config_path), "%s/%s.json", yuno_bin_path, config_file_name);
            if(write_service_client_connectors( // save: service connectors
                    gobj,
                    yuno,
                    config_path,
                    jn_required_services)<0) {
                write_failed = TRUE;    // Error already logged
            }
            if(n_config > 0) {
                gbuffer_printf(gbuf_script, ",");
            }
            if(only_double_quotes) {
                gbuffer_printf(gbuf_script, "\\\"%s\\\"", config_path);
            } else {
                gbuffer_printf(gbuf_script, "\"%s\"", config_path);
            }

            n_config++;
        }
        JSON_DECREF(jn_required_services)
    }

    gbuffer_printf(gbuf_script, "]");

    json_decref(hs_realm);
    json_decref(binary);

    /*
     *  An earlier launch may have written more of them, with the mode of
     *  that time: the launch script no longer names them, the secrets are
     *  still in them. A failure is logged, and does not stop the launch.
     */
    narrow_stale_yuno_config_files(gobj, yuno_bin_path, role_plus_name, n_config);

    if(write_failed) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "A configuration file of the yuno cannot be written, not run",
            "yuno_id",      "%s", yuno_id,
            NULL
        );
        return 0;
    }
    return gbuf_script;
}

/***************************************************************************
 *  Reorder a yunos iter in place by the per-yuno 'start_priority' (band 0..9).
 *  ascending=TRUE for run-yuno (utilities first: logcenter/emailsender/auth_bff,
 *  then gates, then dba); ascending=FALSE for kill/pause so utilities die last
 *  (e.g. logcenter stays up to capture everyone's shutdown). Stable: yunos that
 *  share a priority keep their treedb order. Out-of-range values are clamped to
 *  the band; a yuno that predates the column reads its default (5).
 ***************************************************************************/
PRIVATE void sort_yunos_by_start_priority(hgobj gobj, json_t *iter, BOOL ascending)
{
    size_t size = json_array_size(iter);
    if(size < 2) {
        return;
    }

    json_t *sorted = json_array();
    for(int band=0; band<=9; band++) {
        int prio = ascending? band : (9 - band);
        size_t idx; json_t *yuno;
        json_array_foreach(iter, idx, yuno) {
            int p = (int)kw_get_int(gobj, yuno, "start_priority", 5, 0);
            if(p < 0) {
                p = 0;
            } else if(p > 9) {
                p = 9;
            }
            if(p == prio) {
                json_array_append(sorted, yuno);
            }
        }
    }

    if(json_array_size(sorted) != size) {
        /*
         *  Must never happen (clamp guarantees a bucket for every yuno): keep
         *  the original order rather than silently dropping any yuno.
         */
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "sort_yunos_by_start_priority() lost yunos, keeping order",
            "before",       "%d", (int)size,
            "after",        "%d", (int)json_array_size(sorted),
            NULL
        );
        json_decref(sorted);
        return;
    }

    /*
     *  Replace iter contents in place: callers keep the same array pointer
     *  (cmd_run_yuno hands it to the counter's deferred free).
     */
    json_array_clear(iter);
    size_t idx; json_t *yuno;
    json_array_foreach(sorted, idx, yuno) {
        json_array_append(iter, yuno);
    }
    json_decref(sorted);
}

/***************************************************************************
 *  TRUE if the yuno was already launched and has not registered yet.
 *
 *  `yuno_running` only turns TRUE in ac_on_open(), so between run_yuno() and
 *  that handshake a yuno looks stopped and gets launched again. run_yuno()
 *  marks it and ac_on_open() drops the mark.
 *
 *  The mark holds a `timeout_expiration` msectimer because a yuno that dies
 *  before opening never clears it and the agent doesn't watch pids: a stale
 *  mark would otherwise block run-yuno for that yuno until the agent restarts.
 *  Same window the command counters already give a yuno to connect back.
 ***************************************************************************/
PRIVATE BOOL is_launching(hgobj gobj, const char *yuno_id)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_timer = json_object_get(priv->launching_yunos, yuno_id);
    if(!jn_timer) {
        return FALSE;
    }

    if(test_msectimer((uint64_t)json_integer_value(jn_timer))) {
        json_object_del(priv->launching_yunos, yuno_id);
        return FALSE;
    }

    return TRUE;
}

/***************************************************************************
 *  Note an open of a yuno, for check-yunos. An open is one of three:
 *  - a launch: the first open this agent sees of the yuno, a new launch_id
 *    of its card (run_yuno() gives one to each launch), or, from a yuno
 *    whose card has no launch_id, an open that the launch mark announced;
 *  - a restart by its watcher: the same launch with a new pid (the watcher
 *    launches the binary again with the launch_id it had);
 *  - its own process again, on a link that opened again: the same pid.
 *  The last YUNO_OPENS_KEPT opens of each yuno are kept, in memory only.
 ***************************************************************************/
#define YUNO_OPENS_KEPT 16
PRIVATE void note_yuno_open(
    hgobj gobj,
    const char *yuno_id,
    pid_t pid,
    json_int_t launch_id,
    BOOL launched_by_agent,
    const char *yuno_release,
    const char *yuno_startdate
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_noted = json_object_get(priv->yuno_opens, yuno_id); // a key: the id is data
    if(!jn_noted) {
        jn_noted = json_object();
        json_object_set_new(jn_noted, "opens", json_array());
        json_object_set_new(priv->yuno_opens, yuno_id, jn_noted);
    }
    json_t *jn_opens = json_object_get(jn_noted, "opens");

    BOOL launch = FALSE;
    BOOL restart = FALSE;
    size_t n = json_array_size(jn_opens);
    json_t *jn_last = n? json_array_get(jn_opens, n-1) : NULL;
    if(!jn_last) {
        launch = TRUE;
    } else if(launch_id && launch_id != json_integer_value(json_object_get(jn_last, "launch_id"))) {
        launch = TRUE;
    } else if(!launch_id && launched_by_agent) {
        launch = TRUE;
    } else if((json_int_t)pid != json_integer_value(json_object_get(jn_last, "pid"))) {
        restart = TRUE;
    }

    json_array_append_new(jn_opens, json_pack("{s:I, s:I, s:I, s:b, s:b}",
        "t", (json_int_t)time_in_seconds(),
        "pid", (json_int_t)pid,
        "launch_id", launch_id,
        "launch", launch,
        "restart", restart
    ));
    while(json_array_size(jn_opens) > YUNO_OPENS_KEPT) {
        json_array_remove(jn_opens, 0);
    }
    json_object_set_new(jn_noted, "yuno_release", json_string(yuno_release?yuno_release:""));
    json_object_set_new(jn_noted, "yuno_startdate", json_string(yuno_startdate?yuno_startdate:""));
}

/***************************************************************************
 *  The pids of the processes that run this yuno, whether the agent knows
 *  them or not (its watcher and its child both): argv[0] is its role and
 *  its configuration files are in its bin dir. A json list of pids, owned;
 *  NULL if /proc cannot be read (logged): then nobody can tell.
 *
 *  yuno_running and yuno_pid say only what the agent saw on the yuno's
 *  channel, and are not persistent: a yuno that lost its channel, or that
 *  outlived a restart of the agent, is "not running" there while it lives.
 *  Its yuno.pid is no guide either: a yuno writes it where its own config
 *  says (logcenter's is under realms/agent/), not in the bin dir the agent
 *  made. A zombie has no cmdline: it is dead.
 *
 *  The command line is whatever its starter chose: a process of another
 *  user is never one of the yunos this agent launched (they run as its
 *  user), whatever it looks like. In 7.30.18 any local user could start
 *  a look-alike that the agent took for a living yuno, not launched again.
 ***************************************************************************/
PRIVATE json_t *find_living_yuno_pids(hgobj gobj, json_t *yuno)
{
    const char *yuno_role = kw_get_str(gobj, yuno, "yuno_role", "", KW_REQUIRED);

    char yuno_bin_path[PATH_MAX];
    if(!build_yuno_bin_path(gobj, yuno, yuno_bin_path, sizeof(yuno_bin_path), FALSE)) {
        return NULL;    // Error already logged
    }
    char config_mark[PATH_MAX];
    if(snprintf(config_mark, sizeof(config_mark), "%s/1-", yuno_bin_path) >= (int)sizeof(config_mark)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "yuno bin path too long: its processes cannot be looked for",
            "yuno_id",      "%s", SDATA_GET_ID(yuno),
            "path",         "%s", yuno_bin_path,
            NULL
        );
        return NULL;
    }

    DIR *dir = opendir("/proc");
    if(!dir) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot read /proc: the processes of a yuno cannot be looked for",
            "yuno_id",      "%s", SDATA_GET_ID(yuno),
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return NULL;
    }

    json_t *jn_pids = json_array();
    pid_t self = getpid();
    uid_t euid = geteuid();
    struct dirent *de;
    while((de = readdir(dir)) != NULL) {
        if(!all_numbers(de->d_name)) {
            continue;   // not a process
        }
        pid_t pid = (pid_t)atoi(de->d_name);
        if(pid <= 0 || pid == self) {
            continue;
        }
        char cmdline[2*PATH_MAX];
        if(read_process_cmdline(cmdline, sizeof(cmdline), pid) < 0) {
            continue;   // gone meanwhile
        }
        char *end_argv0 = strchr(cmdline, ' ');
        if(!end_argv0) {
            continue;   // no arguments: not a yuno launched with its configuration
        }
        *end_argv0 = 0;
        const char *argv0 = strrchr(cmdline, '/');
        argv0 = argv0? argv0 + 1 : cmdline;
        if(strcmp(argv0, yuno_role) != 0) {
            continue;
        }
        if(!strstr(end_argv0 + 1, config_mark)) {
            continue;
        }
        char proc_path[PATH_MAX];
        if(!build_path(proc_path, sizeof(proc_path), "/proc", de->d_name, NULL)) {
            continue;   // Error already logged
        }
        struct stat st;
        if(stat(proc_path, &st) < 0) {
            continue;   // gone meanwhile
        }
        if(st.st_uid != euid) {
            continue;   // another user's: a look-alike
        }
        json_array_append_new(jn_pids, json_integer(pid));
    }
    closedir(dir);

    return jn_pids;
}

/***************************************************************************
 *  A yuno alive that the agent does not know running: not launched again.
 *  It comes back on its own once it reaches the agent (a yuno slow to
 *  start, or one that outlived a restart of the agent). A second instance
 *  fought the first for its exclusive resources: up to 7.25.21 it opened
 *  the persistent queues of a living one "as not master" and aborted.
 ***************************************************************************/
PRIVATE BOOL yuno_lives_unregistered(hgobj gobj, json_t *yuno)
{
    json_t *jn_pids = find_living_yuno_pids(gobj, yuno);
    if(!jn_pids) {
        return FALSE;   // Error already logged: launched as before
    }
    if(json_array_size(jn_pids) == 0) {
        JSON_DECREF(jn_pids)
        return FALSE;
    }

    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_OPERATIONAL,
        "msg",          "%s", "yuno alive but not connected to the agent: not launched again",
        "yuno_id",      "%s", SDATA_GET_ID(yuno),
        "yuno_role",    "%s", kw_get_str(gobj, yuno, "yuno_role", "", KW_REQUIRED),
        "yuno_name",    "%s", kw_get_str(gobj, yuno, "yuno_name", "", KW_REQUIRED),
        "yuno_release", "%s", kw_get_str(gobj, yuno, "yuno_release", "", KW_REQUIRED),
        "pids",         "%j", jn_pids,
        NULL
    );
    JSON_DECREF(jn_pids)
    return TRUE;
}

/***************************************************************************
 *  The alerts of a status (EV_YUNO_STATUS), with its texts cut as the others
 ***************************************************************************/
#define YUNO_ALERTS_MAX 1000    // a control center has one for each node lost
#define ALERTS_EMAIL_ANSWER_MS  (10*1000)   // to emailsender, to say whether it queued the email
#define ALERTS_EMAIL_RETRY_MS   (5*1000)    // the least from an email not queued to the next one

PRIVATE json_t *status_alerts(json_t *kw)
{
    json_t *jn_alerts = json_array();
    size_t idx; json_t *jn_alert;
    json_array_foreach(json_object_get(kw, "alerts"), idx, jn_alert) {
        if(idx >= YUNO_ALERTS_MAX) {
            gobj_log_warning(0, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_OPERATIONAL,
                "msg",          "%s", "A yuno says too many alerts, the rest are left out",
                "alerts",       "%d", (int)json_array_size(json_object_get(kw, "alerts")),
                "max",          "%d", YUNO_ALERTS_MAX,
                NULL
            );
            break;
        }
        json_array_append_new(jn_alerts, json_pack("{s:o, s:o, s:o, s:o, s:I}",
            "gobj", status_text(jn_alert, "gobj"),
            "why", status_text(jn_alert, "why"),
            "id", status_text(jn_alert, "id"),
            "detail", status_text(jn_alert, "detail"),
            "since", json_integer_value(json_object_get(jn_alert, "since"))
        ));
    }
    return jn_alerts;
}

/***************************************************************************
 *  The row of an alert of a yuno, and its key in the table of the node
 ***************************************************************************/
PRIVATE void start_alert(
    hgobj gobj,
    json_t *jn_key,     // owned
    const char *yuno_id,
    const char *yuno,
    const char *kind,
    json_t *jn_said     // owned: gobj, why, id, detail, since
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_object_set_new(jn_said, "yuno_id", json_string(yuno_id));
    json_object_set_new(jn_said, "yuno", json_string(yuno));
    json_object_set_new(jn_said, "kind", json_string(kind));
    node_alert_on(priv->node_alerts, json_string_value(jn_key), jn_said);
    JSON_DECREF(jn_key)
}

/***************************************************************************
 *  What a yuno says now: degraded or not, and its alerts. Those that it
 *  does not say any more are over.
 ***************************************************************************/
PRIVATE void alerts_from_status(hgobj gobj, const char *yuno_id, const char *yuno, json_t *jn_status)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_now = json_object();     // {key: true}
    if(strcmp(kw_get_str(gobj, jn_status, "health", "", 0), "degraded")==0) {
        json_t *jn_key = json_sprintf("%s`degraded", yuno_id);
        json_object_set_new(jn_now, json_string_value(jn_key), json_true());
        start_alert(gobj, jn_key, yuno_id, yuno, "degraded", json_pack("{s:s, s:s, s:s, s:s, s:I}",
            "gobj", "",
            "why", kw_get_str(gobj, jn_status, "health_why", "", 0),
            "id", "",
            "detail", kw_get_str(gobj, jn_status, "health_detail", "", 0),
            "since", (json_int_t)kw_get_int(gobj, jn_status, "health_since", 0, 0)
        ));
    }

    size_t idx; json_t *jn_alert;
    json_array_foreach(json_object_get(jn_status, "alerts"), idx, jn_alert) {
        json_t *jn_key = json_sprintf("%s`alert`%s`%s`%s", yuno_id,
            kw_get_str(gobj, jn_alert, "gobj", "", 0),
            kw_get_str(gobj, jn_alert, "why", "", 0),
            kw_get_str(gobj, jn_alert, "id", "", 0)
        );
        json_object_set_new(jn_now, json_string_value(jn_key), json_true());
        start_alert(gobj, jn_key, yuno_id, yuno, "alert", json_deep_copy(jn_alert));
    }

    const char *key; json_t *row;
    json_object_foreach(priv->node_alerts, key, row) {
        if(strcmp(kw_get_str(gobj, row, "yuno_id", "", 0), yuno_id)==0 &&
                strcmp(kw_get_str(gobj, row, "kind", "", 0), "down")!=0 &&
                !json_object_get(jn_now, key)) {
            node_alert_off(priv->node_alerts, key);
        }
    }
    JSON_DECREF(jn_now)

    arm_alerts_email(gobj);
}

/***************************************************************************
 *  The agent stopped the yuno: nothing of it to look at
 ***************************************************************************/
PRIVATE void end_alerts_of_yuno(hgobj gobj, const char *yuno_id)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *key; json_t *row;
    json_object_foreach(priv->node_alerts, key, row) {
        if(strcmp(kw_get_str(gobj, row, "yuno_id", "", 0), yuno_id)==0) {
            node_alert_off(priv->node_alerts, key);
        }
    }
    arm_alerts_email(gobj);
}

/***************************************************************************
 *  A yuno ended (or its link with the agent did) and the agent did not stop
 *  it, or it is back (its watcher launched it again). Back in the time of alert_delay, one email says both.
 ***************************************************************************/
PRIVATE void yuno_is_down(hgobj gobj, json_t *yuno, BOOL down)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *yuno_id = kw_get_str(gobj, yuno, "id", "", KW_REQUIRED);
    json_t *jn_key = json_sprintf("%s`down", yuno_id);
    if(down) {
        char name[NAME_MAX];
        build_role_plus_name(gobj, name, sizeof(name), yuno);
        start_alert(gobj, json_incref(jn_key), yuno_id, name, "down", json_pack("{s:s, s:s, s:s, s:s}",
            "gobj", "",
            "why", "link_closed",
            "id", "",
            "detail", "the yuno ended or lost its link, and the agent did not stop it"
        ));
    } else {
        node_alert_off(priv->node_alerts, json_string_value(jn_key));
    }
    JSON_DECREF(jn_key)
    arm_alerts_email(gobj);
}

/***************************************************************************
 *  A yuno plays: when it is an emailsender, the email that nobody took goes.
 *  Not before: an emailsender opens its queue when it plays.
 ***************************************************************************/
PRIVATE void retry_alerts_email(hgobj gobj, json_t *yuno)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(strcmp(kw_get_str(gobj, yuno, "yuno_role", "", KW_REQUIRED), "emailsender")==0) {
        priv->alerts_email_failed = FALSE;
        arm_alerts_email(gobj);
    }
}

/***************************************************************************
 *  A yuno deleted or disabled has nothing to look at
 ***************************************************************************/
PRIVATE void end_alerts_of_gone_yunos(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *key; json_t *row;
    json_object_foreach(priv->node_alerts, key, row) {
        const char *yuno_id = kw_get_str(gobj, row, "yuno_id", "", 0);
        if(empty_string(yuno_id)) {
            continue;   // the agent's own
        }
        json_t *iter = gobj_list_nodes(
            priv->resource,
            "yunos",
            json_pack("{s:s, s:b}", "id", yuno_id, "yuno_disabled", 0),
            json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
            gobj
        );
        if(json_array_size(iter)==0) {
            node_alert_off(priv->node_alerts, key);
        }
        JSON_DECREF(iter)
    }
}

/***************************************************************************
 *  The email of the alerts goes `alert_delay` after the first change that no
 *  email said, and `alert_min_period` after the last email.
 ***************************************************************************/
PRIVATE void arm_alerts_email(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(empty_string(gobj_read_str_attr(gobj, "alert_to"))) {
        node_alerts_drop_ended(priv->node_alerts);
        return;
    }
    if(priv->alerts_email_armed || priv->alerts_email_failed || priv->alerts_in_email ||
            !node_alerts_to_mail(priv->node_alerts)) {
        return;
    }
    json_int_t delay = gobj_read_integer_attr(gobj, "alert_delay");
    if(priv->t_alerts_email && !test_msectimer(priv->t_alerts_email)) {
        json_int_t left = (json_int_t)(priv->t_alerts_email - time_in_milliseconds_monotonic());
        delay = MAX(delay, left);
    }
    priv->alerts_email_armed = TRUE;
    set_timeout(priv->alerts_timer, delay > 0? delay : 1);
}

/***************************************************************************
 *  By the yuno emailsender of this node, as `command-yuno` asks it. With
 *  none that takes it, an ERROR, and it goes when one connects.
 ***************************************************************************/
PRIVATE void send_alerts_email(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->alerts_email_armed = FALSE;
    end_alerts_of_gone_yunos(gobj);

    const char *to = gobj_read_str_attr(gobj, "alert_to");
    if(empty_string(to) || !node_alerts_to_mail(priv->node_alerts)) {
        return;     // nobody to say it, or nothing to say, any more
    }
    json_t *jn_email = node_alerts_email(priv->node_alerts, get_hostname());
    if(!jn_email) {
        return;     // Error already logged
    }

    json_t *iter = gobj_list_nodes(
        priv->resource,
        "yunos",
        json_pack("{s:s, s:b, s:b, s:b}",
            "yuno_role", "emailsender", "yuno_running", 1, "yuno_playing", 1, "yuno_disabled", 0
        ),
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        gobj
    );
    BOOL sent = FALSE;
    size_t idx; json_t *yuno;
    json_array_foreach(iter, idx, yuno) {
        json_t *kw_email = json_pack("{s:s, s:s, s:O, s:O}",
            "service", "emailsender",
            "to", to,
            "subject", json_object_get(jn_email, "subject"),
            "body", json_object_get(jn_email, "body")
        );
        kw_set_subdict_value(gobj, kw_email, "__md_iev__", "agent_alerts_email",
            json_pack("{s:s}", "yuno_id", SDATA_GET_ID(yuno)));
        if(command_to_yuno(gobj, yuno, "send-email", kw_email, gobj) >= 0) {
            sent = TRUE;
            priv->alerts_in_email = json_pack("{s:s, s:o}",     // arm_alerts_email(): one at a time
                "yuno_id", SDATA_GET_ID(yuno),
                "alerts", json_deep_copy(priv->node_alerts)
            );
            set_timeout(priv->alerts_timer, ALERTS_EMAIL_ANSWER_MS);
            break;
        }
    }
    JSON_DECREF(iter)

    if(!sent) {
        priv->alerts_email_failed = TRUE;
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_OPERATIONAL,
            "msg",          "%s", "The email of the alerts is not sent: no yuno emailsender plays in this node",
            "alert_to",     "%s", to,
            "subject",      "%s", kw_get_str(gobj, jn_email, "subject", "", 0),
            NULL
        );
        JSON_DECREF(jn_email)
        return;
    }
    JSON_DECREF(jn_email)
    node_alerts_mailed(priv->node_alerts);
    priv->t_alerts_email = start_msectimer(gobj_read_integer_attr(gobj, "alert_min_period"));
}

/***************************************************************************
 *  What the emailsender `yuno_id` did with the email of the alerts. Not in
 *  its queue: its alerts are to be mailed again, `alert_min_period` later.
 *  An emailsender that ends, or that is alive and does not answer in
 *  ALERTS_EMAIL_ANSWER_MS, did not queue it as far as the agent knows: an
 *  email twice is better than none.
 ***************************************************************************/
PRIVATE void alerts_email_answer(hgobj gobj, const char *yuno_id, BOOL queued, const char *comment)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->alerts_in_email ||
            strcmp(kw_get_str(gobj, priv->alerts_in_email, "yuno_id", "", KW_REQUIRED), yuno_id)!=0) {
        return;     // no email of it waits
    }
    clear_timeout(priv->alerts_timer);
    if(queued) {
        priv->alerts_email_refused = FALSE;
    } else {
        node_alerts_not_mailed(
            priv->node_alerts,
            kw_get_dict(gobj, priv->alerts_in_email, "alerts", 0, KW_REQUIRED)
        );
        priv->t_alerts_email = start_msectimer(
            MAX(gobj_read_integer_attr(gobj, "alert_min_period"), ALERTS_EMAIL_RETRY_MS)
        );
        if(!priv->alerts_email_refused) {
            priv->alerts_email_refused = TRUE;
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_OPERATIONAL,
                "msg",          "%s", "The email of the alerts is not in the queue of emailsender: tried again later",
                "yuno_id",      "%s", yuno_id,
                "alert_to",     "%s", gobj_read_str_attr(gobj, "alert_to"),
                "comment",      "%s", comment,
                NULL
            );
        }
    }
    JSON_DECREF(priv->alerts_in_email)
    arm_alerts_email(gobj);
}

/***************************************************************************
 *  TRUE if `pid` is in `jn_pids` (find_living_yuno_pids()): a process of
 *  that yuno. Never a pid of 1 or less: -1 is every process of the user.
 ***************************************************************************/
PRIVATE BOOL is_yuno_process(json_t *jn_pids, pid_t pid)
{
    if(pid <= 1) {
        return FALSE;
    }
    int idx; json_t *jn_pid;
    json_array_foreach(jn_pids, idx, jn_pid) {
        if((pid_t)json_integer_value(jn_pid) == pid) {
            return TRUE;
        }
    }
    return FALSE;
}

/***************************************************************************
 *  A SIGQUIT to each process of a yuno (`jn_pids`, its watcher and its
 *  child) before the SIGKILL that kills it on purpose: the watcher notes
 *  the stop and does not relaunch the child that the SIGKILL ends. A
 *  watcher relaunches a child ended by SIGKILL (7.34.22+), the signal of
 *  the OOM killer. The child gets the SIGQUIT too, and the SIGKILL cuts
 *  the orderly stop it begins.
 ***************************************************************************/
PRIVATE void send_stop_before_kill(json_t *jn_pids)
{
    int idx; json_t *jn_pid;
    json_array_foreach(jn_pids, idx, jn_pid) {
        pid_t pid = (pid_t)json_integer_value(jn_pid);
        if(pid > 1) {
            kill(pid, SIGQUIT); // a failure is said by the SIGKILL that follows
        }
    }
}

/***************************************************************************
 *  The yuno says that a stop now would lose a work of it (EV_YUNO_STATUS)
 ***************************************************************************/
PRIVATE BOOL yuno_is_busy(hgobj gobj, const char *yuno_id)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    return json_is_true(json_object_get(json_object_get(priv->yunos_status, yuno_id), "busy"));
}

/***************************************************************************
 *  A row of the refusal of a command: `yuno` (its record) is busy
 ***************************************************************************/
PRIVATE void add_busy_yuno(hgobj gobj, json_t *jn_busy, json_t *yuno)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_status = json_object_get(priv->yunos_status, SDATA_GET_ID(yuno));
    json_array_append_new(jn_busy, json_pack("{s:s, s:s, s:s, s:s, s:s, s:I}",
        "id", SDATA_GET_ID(yuno),
        "yuno_role", kw_get_str(gobj, yuno, "yuno_role", "", KW_REQUIRED),
        "yuno_name", kw_get_str(gobj, yuno, "yuno_name", "", KW_REQUIRED),
        "busy_why", kw_get_str(gobj, jn_status, "busy_why", "", 0),
        "busy_detail", kw_get_str(gobj, jn_status, "busy_detail", "", 0),
        "busy_since", (json_int_t)kw_get_int(gobj, jn_status, "busy_since", 0, 0)
    ));
}

/***************************************************************************
 *  The busy yunos of `iter` (with `app`, only those of an id of 1000 or more):
 *  the rows of add_busy_yuno(), NULL if none
 ***************************************************************************/
PRIVATE json_t *busy_yunos_of(hgobj gobj, json_t *iter, BOOL app)  // iter not owned
{
    json_t *jn_busy = json_array();
    int idx; json_t *yuno;
    json_array_foreach(iter, idx, yuno) {
        const char *yuno_id = SDATA_GET_ID(yuno);
        if(!(app && atoi(yuno_id) < 1000) && yuno_is_busy(gobj, yuno_id)) {
            add_busy_yuno(gobj, jn_busy, yuno);
        }
    }
    if(json_array_size(jn_busy) == 0) {
        JSON_DECREF(jn_busy)
        return NULL;
    }
    return jn_busy;
}

/***************************************************************************
 *  A deactivate-snap will keep this running yuno: what restart_nodes()
 *  decides after the reload, told before it. The reload leaves the highest
 *  release of the yuno as its primary, so the launch of that one is compared
 *  with the launch that runs. With a snap active the treedb in memory has
 *  only the records of the snap: not known, FALSE.
 ***************************************************************************/
PRIVATE BOOL deactivate_snap_keeps_yuno(hgobj gobj, json_t *yuno)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *tranger = gobj_read_pointer_attr(priv->resource, "tranger");
    if(!tranger || current_snap_tag(tranger, priv->treedb_agentdb_name) != 0) {
        return FALSE;
    }

    char bin_path[PATH_MAX];
    char role_plus_name[NAME_MAX];
    if(build_role_plus_name(gobj, role_plus_name, sizeof(role_plus_name), yuno) != 0 ||
            !build_yuno_bin_path(gobj, yuno, bin_path, sizeof(bin_path), FALSE)) {
        return FALSE;   // Error already logged
    }
    json_t *jn_launched = yuno_launched_signature(gobj, bin_path, role_plus_name);

    json_t *instances = gobj_list_instances(
        priv->resource,
        "yunos",
        "",
        json_pack("{s:s}", "id", SDATA_GET_ID(yuno)),
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        gobj
    );
    const char *primary_release = kw_get_str(gobj, yuno, "yuno_release", "", 0);
    const char *best_release = highest_release(gobj, instances, primary_release);
    json_t *yuno_after = yuno;
    int idx; json_t *inst;
    json_array_foreach(instances, idx, inst) {
        if(strcmp(best_release, primary_release)!=0 &&
                strcmp(kw_get_str(gobj, inst, "yuno_release", "", 0), best_release)==0) {
            yuno_after = inst;
        }
    }
    json_t *jn_after = yuno_launch_signature(gobj, priv->resource, yuno_after);
    BOOL keeps = strcmp(restart_decision(jn_launched, jn_after), "keep")==0;
    JSON_DECREF(jn_after)
    JSON_DECREF(jn_launched)
    JSON_DECREF(instances)
    return keeps;
}

/***************************************************************************
 *  The busy yunos that a restart of the node would stop: [{id, yuno_role,
 *  yuno_name, busy_why, busy_detail, busy_since}], NULL if none. Of an
 *  activate-snap (`to_snap`) it is every busy yuno: what the snap launches is
 *  known only when it is loaded.
 ***************************************************************************/
PRIVATE json_t *busy_yunos_to_restart(hgobj gobj, BOOL all, BOOL to_snap)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_busy = json_array();
    const char *yuno_id; json_t *jn_status;
    json_object_foreach(priv->yunos_status, yuno_id, jn_status) {
        if(!json_is_true(json_object_get(jn_status, "busy"))) {
            continue;
        }
        json_t *yuno = gobj_get_node(
            priv->resource,
            "yunos",
            json_pack("{s:s}", "id", yuno_id),
            json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
            gobj
        );
        if(yuno && (all || to_snap || !deactivate_snap_keeps_yuno(gobj, yuno))) {
            add_busy_yuno(gobj, jn_busy, yuno);
        }
        JSON_DECREF(yuno)
    }
    if(json_array_size(jn_busy) == 0) {
        JSON_DECREF(jn_busy)
        return NULL;
    }
    return jn_busy;
}

/***************************************************************************
 *  The refusal of a command that would stop a busy yuno: nothing was done
 ***************************************************************************/
PRIVATE json_t *busy_yunos_response(
    hgobj gobj,
    const char *cmd,
    json_t *jn_busy,    // owned
    json_t *kw          // owned
)
{
    json_t *jn_first = json_array_get(jn_busy, 0);
    json_t *jn_comment = json_sprintf(
        "%s: %s refused, nothing done: %d yuno(s) busy, the first %s %s^%s (%s): wait, or ignore_busy=1",
        gobj_yuno_role_plus_name(), cmd, (int)json_array_size(jn_busy),
        kw_get_str(gobj, jn_first, "id", "", 0),
        kw_get_str(gobj, jn_first, "yuno_role", "", 0),
        kw_get_str(gobj, jn_first, "yuno_name", "", 0),
        kw_get_str(gobj, jn_first, "busy_why", "", 0)
    );
    return msg_iev_build_response(gobj, -1, jn_comment, 0, jn_busy, kw);
}

/***************************************************************************
 *  A yuno said which SDK its binary needs (EV_YUNO_STATUS). It stays on disk
 *  and only goes up: the yuno that activate-snap would bring back may not
 *  run, or be one that says nothing. Of the peer: a version, or nothing.
 ***************************************************************************/
PRIVATE void keep_min_sdk(hgobj gobj, const char *yuno_id, const char *min_sdk_version)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(empty_string(min_sdk_version)) {
        return;     // any SDK, or a yuno older than 7.38.0
    }
    if(strlen(min_sdk_version) >= SDK_VERSION_MAX ||
            strspn(min_sdk_version, "0123456789.") != strlen(min_sdk_version)) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", "min_sdk_version of a yuno is not a version: ignored",
            "yuno_id",      "%s", yuno_id,
            "min_sdk_version", "%.*s", SDK_VERSION_MAX, min_sdk_version,
            NULL
        );
        return;
    }
    json_t *jn_before = gobj_read_json_attr(gobj, "yunos_min_sdk");     // not owned
    const char *before = json_string_value(json_object_get(jn_before, yuno_id));
    if(before && version_cmp(min_sdk_version, before) <= 0) {
        return;
    }

    json_t *jn_min_sdk = json_object();
    const char *id; json_t *jn_version;
    json_object_foreach(jn_before, id, jn_version) {
        json_t *yuno = gobj_get_node(
            priv->resource,
            "yunos",
            json_pack("{s:s}", "id", id),
            json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
            gobj
        );
        if(yuno) {      // the ones deleted leave here
            json_object_set(jn_min_sdk, id, jn_version);
        }
        JSON_DECREF(yuno)
    }
    json_object_set_new(jn_min_sdk, yuno_id, json_string(min_sdk_version));
    gobj_write_new_json_attr(gobj, "yunos_min_sdk", jn_min_sdk);
    gobj_save_persistent_attrs(gobj, json_string("yunos_min_sdk"));
    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INFO,
        "msg",          "%s", "A yuno has stores that an older SDK cannot open",
        "yuno_id",      "%s", yuno_id,
        "min_sdk_version", "%s", min_sdk_version,
        NULL
    );
}

/***************************************************************************
 *  The SDK that built a binary, "" when it does not say it. Asked once for
 *  each path. Return is of `jn_versions`.
 ***************************************************************************/
PRIVATE const char *sdk_of_binary(hgobj gobj, const char *path, json_t *jn_versions)
{
    const char *version = json_string_value(json_object_get(jn_versions, path));
    if(!version) {
        json_t *jn_info = yuno_basic_information(gobj, path);   // NULL: Error already logged
        const char *said = json_string_value(json_object_get(jn_info, "yuneta_version"));
        json_object_set_new(jn_versions, path, json_string(said? said : ""));
        JSON_DECREF(jn_info)
        version = json_string_value(json_object_get(jn_versions, path));
    }
    return version? version : "";
}

/***************************************************************************
 *  Refuse a snap that would start a yuno with a binary of an SDK that cannot
 *  open its stores: an SDK of before 7.38.0 does not look at that, and would
 *  write there what the later ones do not expect. The data of the answer:
 *      [{id, yuno_role, yuno_name, role_version, yuneta_version, min_sdk_version}]
 *  A binary that does not say its SDK counts as an old one.
 *  Return NULL when the snap can be activated.
 ***************************************************************************/
PRIVATE json_t *refuse_snap_of_older_sdk(
    hgobj gobj,
    const char *cmd,
    json_t *kw      // owned only when refused
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_min_sdk = gobj_read_json_attr(gobj, "yunos_min_sdk");    // not owned
    const char *name = kw_get_str(gobj, kw, "name", "", 0);
    if(json_object_size(jn_min_sdk) == 0 || empty_string(name) || strcmp(name, "__clear__") == 0) {
        return NULL;
    }

    json_t *jn_content = gobj_command(priv->resource, "snap-content",
        json_pack("{s:s, s:s}", "name", name, "topic_name", "yunos"), gobj);
    if(kw_get_int(gobj, jn_content, "result", -1, KW_REQUIRED) < 0) {
        json_t *jn_comment = json_sprintf("%s: %s refused, nothing done: %s",
            gobj_yuno_role_plus_name(), cmd, kw_get_str(gobj, jn_content, "comment", "", 0));
        JSON_DECREF(jn_content)
        return msg_iev_build_response(gobj, -1, jn_comment, 0, 0, kw);
    }

    json_t *jn_old = json_array();
    json_t *jn_seen = json_object();
    json_t *jn_versions = json_object();
    json_t *jn_yunos = kw_get_list(gobj, jn_content, "data", 0, KW_REQUIRED);
    size_t idx; json_t *yuno;
    json_array_foreach(jn_yunos, idx, yuno) {   // newest first: the first of each yuno is its row
        const char *yuno_id = SDATA_GET_ID(yuno);
        const char *min_sdk_version = json_string_value(json_object_get(jn_min_sdk, yuno_id));
        if(!min_sdk_version || json_object_get(jn_seen, yuno_id)) {
            continue;
        }
        json_object_set_new(jn_seen, yuno_id, json_true());
        const char *yuno_role = kw_get_str(gobj, yuno, "yuno_role", "", KW_REQUIRED);
        const char *role_version = kw_get_str(gobj, yuno, "role_version", "", KW_REQUIRED);
        json_t *binary = find_binary_version(gobj, priv->resource, yuno_role, role_version);
        if(!binary) {
            continue;   // deleted: the yuno does not start with it
        }
        const char *yuneta_version = sdk_of_binary(gobj,
            kw_get_str(gobj, binary, "binary", "", KW_REQUIRED), jn_versions);
        if(version_cmp(yuneta_version, min_sdk_version) < 0) {
            // disabled in the snap too: enabled some day, that binary opens the store
            json_array_append_new(jn_old, json_pack("{s:s, s:s, s:s, s:b, s:s, s:s, s:s}",
                "id", yuno_id,
                "yuno_role", yuno_role,
                "yuno_name", kw_get_str(gobj, yuno, "yuno_name", "", KW_REQUIRED),
                "yuno_disabled", kw_get_bool(gobj, yuno, "yuno_disabled", 0, KW_REQUIRED),
                "role_version", role_version,
                "yuneta_version", yuneta_version,
                "min_sdk_version", min_sdk_version
            ));
        }
        JSON_DECREF(binary)
    }
    JSON_DECREF(jn_versions)
    JSON_DECREF(jn_seen)
    JSON_DECREF(jn_content)
    if(json_array_size(jn_old) == 0) {
        JSON_DECREF(jn_old)
        return NULL;
    }

    json_t *jn_first = json_array_get(jn_old, 0);
    json_t *jn_comment = json_sprintf(
        "%s: %s refused, nothing done: the snap has %d yuno(s) with a binary too old for their stores, "
        "the first %s %s^%s (SDK %s, it needs %s): ignore_min_sdk=1 to go on",
        gobj_yuno_role_plus_name(), cmd, (int)json_array_size(jn_old),
        kw_get_str(gobj, jn_first, "id", "", 0),
        kw_get_str(gobj, jn_first, "yuno_role", "", 0),
        kw_get_str(gobj, jn_first, "yuno_name", "", 0),
        kw_get_str(gobj, jn_first, "yuneta_version", "", 0),
        kw_get_str(gobj, jn_first, "min_sdk_version", "", 0)
    );
    return msg_iev_build_response(gobj, -1, jn_comment, 0, jn_old, kw);
}

/***************************************************************************
 *  The time that a yuno has to end after its SIGQUIT, in ms: 0, none
 ***************************************************************************/
PRIVATE json_int_t orderly_stop_timeout(hgobj gobj)
{
    json_int_t timeout = gobj_read_integer_attr(gobj, "timeout_orderly_stop");
    return timeout > 0? timeout : 0;
}

/***************************************************************************
 *  Arm the timer of the orderly stops at the nearest deadline
 ***************************************************************************/
PRIVATE void rearm_orderly_stop_timer(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_int_t nearest = 0;
    int idx; json_t *jn_stop;
    json_array_foreach(priv->orderly_stops, idx, jn_stop) {
        json_int_t until = json_integer_value(json_object_get(jn_stop, "until"));
        if(nearest == 0 || until < nearest) {
            nearest = until;
        }
    }
    clear_timeout(priv->orderly_stop_timer);
    if(nearest > 0) {
        json_int_t left = nearest - (json_int_t)start_msectimer(0);
        set_timeout(priv->orderly_stop_timer, left > 0? left : 1);
    }
}

/***************************************************************************
 *  `jn_pids` (not owned: the watcher and the child of `yuno`) got their
 *  SIGQUIT: the ones alive timeout_orderly_stop ms later get a SIGKILL
 *  (orderly_stop_deadline()). Each one goes with its start time: a pid that
 *  is another process by then is not touched.
 ***************************************************************************/
PRIVATE void watch_orderly_stop(hgobj gobj, json_t *yuno, json_t *jn_pids)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_int_t timeout = orderly_stop_timeout(gobj);
    if(timeout == 0) {
        return;
    }
    json_t *jn_entries = json_array();
    int idx; json_t *jn_pid;
    json_array_foreach(jn_pids, idx, jn_pid) {
        pid_t pid = (pid_t)json_integer_value(jn_pid);
        uint64_t start_time = 0;
        char state;
        if(read_process_stat(gobj, pid, &state, NULL, &start_time) < 0) {
            continue;   // gone already, or nobody can tell whose it is (Error already logged)
        }
        json_array_append_new(jn_entries, json_pack("[I, I]",
            (json_int_t)pid, (json_int_t)start_time
        ));
    }
    if(json_array_size(jn_entries) == 0) {
        JSON_DECREF(jn_entries)
        return;
    }
    json_array_append_new(priv->orderly_stops, json_pack("{s:s, s:s, s:s, s:I, s:I, s:o}",
        "yuno_id", SDATA_GET_ID(yuno),
        "yuno_role", kw_get_str(gobj, yuno, "yuno_role", "", KW_REQUIRED),
        "yuno_name", kw_get_str(gobj, yuno, "yuno_name", "", KW_REQUIRED),
        "timeout", timeout,
        "until", (json_int_t)start_msectimer((uint64_t)timeout),
        "pids", jn_entries  // owned
    ));
    rearm_orderly_stop_timer(gobj);
}

/***************************************************************************
 *  The time of an orderly stop is over: a SIGKILL to what lives of the
 *  yunos whose deadline passed, said with a WARNING. The watcher noted the
 *  stop with its SIGQUIT, so it relaunches nothing.
 ***************************************************************************/
PRIVATE void orderly_stop_deadline(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    for(int idx = (int)json_array_size(priv->orderly_stops) - 1; idx >= 0; idx--) {
        json_t *jn_stop = json_array_get(priv->orderly_stops, (size_t)idx);
        if(!test_msectimer((uint64_t)json_integer_value(json_object_get(jn_stop, "until")))) {
            continue;
        }
        json_t *jn_living = json_array();
        int i; json_t *jn_entry;
        json_array_foreach(json_object_get(jn_stop, "pids"), i, jn_entry) {
            pid_t pid = (pid_t)json_integer_value(json_array_get(jn_entry, 0));
            uint64_t start_time = (uint64_t)json_integer_value(json_array_get(jn_entry, 1));
            if(!process_is_gone(gobj, pid, start_time)) {
                json_array_append_new(jn_living, json_integer(pid));
            }
        }
        if(json_array_size(jn_living) > 0) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_OPERATIONAL,
                "msg",          "%s", "yuno did not end in the time of its orderly stop: killed",
                "yuno_id",      "%s", json_string_value(json_object_get(jn_stop, "yuno_id")),
                "yuno_role",    "%s", json_string_value(json_object_get(jn_stop, "yuno_role")),
                "yuno_name",    "%s", json_string_value(json_object_get(jn_stop, "yuno_name")),
                "timeout",      "%" JSON_INTEGER_FORMAT, json_integer_value(json_object_get(jn_stop, "timeout")),
                "pids",         "%j", jn_living,
                NULL
            );
            json_t *jn_pid;
            json_array_foreach(jn_living, i, jn_pid) {
                pid_t pid = (pid_t)json_integer_value(jn_pid);
                if(kill(pid, SIGKILL) < 0 && errno != ESRCH) {
                    gobj_log_error(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_SYSTEM,
                        "msg",          "%s", "Cannot kill a yuno that did not end in its orderly stop",
                        "yuno_id",      "%s", json_string_value(json_object_get(jn_stop, "yuno_id")),
                        "pid",          "%d", (int)pid,
                        "errno",        "%d", errno,
                        "serrno",       "%s", strerror(errno),
                        NULL
                    );
                }
            }
        }
        JSON_DECREF(jn_living)
        json_array_remove(priv->orderly_stops, (size_t)idx);
    }
    rearm_orderly_stop_timer(gobj);
}

/***************************************************************************
 *  SIGKILL the process that sent an identity card the agent refuses, only
 *  when it is one of the processes of that yuno (find_living_yuno_pids():
 *  argv[0] its role, its configuration in its bin dir). The pid of a card
 *  is the peer's word: up to 7.30.17 whatever pid it said got the SIGKILL,
 *  a process of anybody's, and -1 every process of the user, yuneta_agent22
 *  included. `yuno` is the agent's record of that id, NULL if it has none.
 *  Its watcher, its parent when it is a process of that yuno too, gets a
 *  SIGQUIT first, so it does not relaunch it: since 7.34.22 a watcher
 *  relaunches a child ended by SIGKILL, and a refused yuno would be
 *  relaunched to be refused again.
 ***************************************************************************/
PRIVATE void kill_refused_card_pid(hgobj gobj, json_t *yuno, const char *yuno_id, pid_t pid)
{
    if(!pid) {
        return; // the card names no process
    }

    BOOL its_own = FALSE;
    pid_t watcher_pid = 0;
    if(yuno && pid > 1) {
        json_t *jn_pids = find_living_yuno_pids(gobj, yuno);
        if(!jn_pids) {
            return; // Error already logged
        }
        its_own = is_yuno_process(jn_pids, pid);
        char state = 0;
        pid_t ppid = 0;
        uint64_t start_time = 0;
        if(its_own && read_process_stat(gobj, pid, &state, &ppid, &start_time) == 0 &&
                is_yuno_process(jn_pids, ppid)) {
            watcher_pid = ppid;
        }
        JSON_DECREF(jn_pids)
    }

    if(!its_own) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", "identity card refused: its pid is not a process of that yuno, not killed",
            "yuno_id",      "%s", yuno_id?yuno_id:"",
            "pid",          "%d", (int)pid,
            NULL
        );
        return;
    }

    if(watcher_pid && kill(watcher_pid, SIGQUIT) < 0 && errno != ESRCH) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot stop the watcher of a refused identity card: it can relaunch the yuno",
            "yuno_id",      "%s", yuno_id?yuno_id:"",
            "pid",          "%d", (int)pid,
            "watcher_pid",  "%d", (int)watcher_pid,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
    }
    if(kill(pid, SIGKILL) < 0 && errno != ESRCH) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot kill the process of a refused identity card",
            "yuno_id",      "%s", yuno_id?yuno_id:"",
            "pid",          "%d", (int)pid,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
    }
}

/***************************************************************************
 *  A bounce of the node (restart_nodes()) kills every yuno before it runs
 *  them again: also the ones alive that the agent does not know running,
 *  or they would outlive it beside their new instance. Their watchers are
 *  stopped first (send_stop_before_kill()). With timeout_orderly_stop that
 *  SIGQUIT is their orderly stop, and the SIGKILL comes after that time.
 ***************************************************************************/
PRIVATE void kill_yuno_unregistered(
    hgobj gobj,
    json_t *yuno,
    json_t *jn_killed   // the pids killed are appended here
)
{
    json_t *jn_pids = find_living_yuno_pids(gobj, yuno);
    if(!jn_pids) {
        return; // Error already logged
    }

    BOOL orderly = orderly_stop_timeout(gobj) > 0;
    send_stop_before_kill(jn_pids);
    if(orderly) {
        watch_orderly_stop(gobj, yuno, jn_pids);
    }
    int idx; json_t *jn_pid;
    json_array_foreach(jn_pids, idx, jn_pid) {
        pid_t pid = (pid_t)json_integer_value(jn_pid);
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_OPERATIONAL,
            "msg",          "%s", orderly?
                "yuno alive but not connected to the agent: stopped with the node" :
                "yuno alive but not connected to the agent: killed with the node",
            "yuno_id",      "%s", SDATA_GET_ID(yuno),
            "yuno_role",    "%s", kw_get_str(gobj, yuno, "yuno_role", "", KW_REQUIRED),
            "pid",          "%d", (int)pid,
            NULL
        );
        json_array_append_new(jn_killed, json_integer(pid));
        if(orderly) {
            continue;
        }
        if(kill(pid, SIGKILL) < 0 && errno != ESRCH) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot kill a yuno not connected to the agent",
                "yuno_id",      "%s", SDATA_GET_ID(yuno),
                "pid",          "%d", (int)pid,
                "errno",        "%d", errno,
                "serrno",       "%s", strerror(errno),
                NULL
            );
        }
    }
    JSON_DECREF(jn_pids)
}

/***************************************************************************
 *  kill-yuno of the yunos alive that the agent does not know running: the
 *  processes of each one (its watcher and its child) get `signal2kill`; a
 *  SIGQUIT tells the watcher not to relaunch, and it ends with its child's
 *  exit (or at once, when it is waiting to relaunch), SIGKILL takes both,
 *  after a SIGQUIT to both (send_stop_before_kill()). Return a list of {id, yuno_role, yuno_name, pids}, owned:
 *  the pids signalled. A process that could not be signalled (logged) is
 *  counted in `not_signalled`, not listed: in 7.30.18 it was said
 *  "signalled" all the same.
 ***************************************************************************/
PRIVATE json_t *signal_unconnected_yunos(
    hgobj gobj,
    json_t *kw_filter,  // owned
    BOOL app,
    int signal2kill,
    int *not_signalled,
    hgobj src
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_signalled = json_array();
    json_t *iter = gobj_list_nodes(
        priv->resource,
        "yunos",
        kw_filter,  // owned
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );

    int idx; json_t *yuno;
    json_array_foreach(iter, idx, yuno) {
        const char *id = SDATA_GET_ID(yuno);
        if(app && atoi(id) < 1000) {
            continue;
        }
        /*
         *  A yuno spared by a restart is never "running" for the agent: its
         *  kill-yuno comes here, not to the loop of the running ones
         */
        hold_restarted_yuno(gobj, id, FALSE, "kill");
        json_t *jn_pids = find_living_yuno_pids(gobj, yuno);
        if(!jn_pids) {
            continue;   // Error already logged
        }
        if(json_array_size(jn_pids) == 0) {
            JSON_DECREF(jn_pids)
            continue;
        }
        if(signal2kill == SIGKILL) {
            send_stop_before_kill(jn_pids);
        }
        json_t *jn_signalled_pids = json_array();
        int idx2; json_t *jn_pid;
        json_array_foreach(jn_pids, idx2, jn_pid) {
            pid_t pid = (pid_t)json_integer_value(jn_pid);
            if(kill(pid, signal2kill) < 0) {
                if(errno != ESRCH) {
                    gobj_log_error(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_SYSTEM,
                        "msg",          "%s", "Cannot signal a yuno not connected to the agent",
                        "yuno_id",      "%s", id,
                        "pid",          "%d", (int)pid,
                        "signal",       "%d", signal2kill,
                        "errno",        "%d", errno,
                        "serrno",       "%s", strerror(errno),
                        NULL
                    );
                    (*not_signalled)++;
                }
                continue;
            }
            json_array_append_new(jn_signalled_pids, json_integer(pid));
        }
        JSON_DECREF(jn_pids)
        jn_pids = jn_signalled_pids;
        if(json_array_size(jn_pids) == 0) {
            JSON_DECREF(jn_pids)
            continue;
        }
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_OPERATIONAL,
            "msg",          "%s", "yuno alive but not connected to the agent: signalled by kill-yuno",
            "yuno_id",      "%s", id,
            "yuno_role",    "%s", kw_get_str(gobj, yuno, "yuno_role", "", KW_REQUIRED),
            "signal",       "%d", signal2kill,
            "pids",         "%j", jn_pids,
            NULL
        );
        if(signal2kill == SIGQUIT) {
            watch_orderly_stop(gobj, yuno, jn_pids);
        }
        json_array_append_new(jn_signalled, json_pack("{s:s, s:s, s:s, s:o}",
            "id", id,
            "yuno_role", kw_get_str(gobj, yuno, "yuno_role", "", KW_REQUIRED),
            "yuno_name", kw_get_str(gobj, yuno, "yuno_name", "", KW_REQUIRED),
            "pids", jn_pids     // owned
        ));
    }
    JSON_DECREF(iter)

    return jn_signalled;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int run_yuno(
    hgobj gobj,
    json_t *yuno, // not owned
    hgobj src
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    hold_restarted_yuno(gobj, SDATA_GET_ID(yuno), TRUE, "run");  // launched: not for the restart to run

    /*
     *  Launch id
     */
    static uint16_t counter = 0;
    uint64_t t;
    time((time_t*)&t);
    t = t<<(sizeof(uint16_t)*8);
    t += ++counter;
    json_object_set_new(yuno, "launch_id", json_integer(t));

    char bfbinary[PATH_MAX];
    bfbinary[0] = '\0';
    gbuffer_t *gbuf_sh = gbuffer_create(4*1024, 32*1024);
    if(!build_yuno_running_script(gobj, gbuf_sh, yuno, bfbinary, sizeof(bfbinary), FALSE)) {
        // Error already logged
        gbuffer_decref(gbuf_sh);
        return -1;
    }

    const char *realm_id = kw_get_str(gobj, yuno, "realm_id`0", "", KW_REQUIRED);
    const char *yuno_id = kw_get_str(gobj, yuno, "id", "", KW_REQUIRED);
    const char *yuno_role = kw_get_str(gobj, yuno, "yuno_role", "", KW_REQUIRED);
    const char *yuno_name = kw_get_str(gobj, yuno, "yuno_name", "", KW_REQUIRED);
    const char *yuno_tag = kw_get_str(gobj, yuno, "yuno_tag", "", KW_REQUIRED);
    const char *yuno_release = kw_get_str(gobj, yuno, "yuno_release", "", KW_REQUIRED);

    /*
     *  PATH_MAX, as build_yuno_running_script() and restart_nodes() build
     *  it: up to 7.29.2 a path cut at NAME_MAX here put the launch noted
     *  (note_yuno_launch()) and the .sh where nobody looks for them
     */
    char yuno_bin_path[PATH_MAX];
    if(!build_yuno_bin_path(gobj, yuno, yuno_bin_path, sizeof(yuno_bin_path), TRUE)) {
        gbuffer_decref(gbuf_sh);
        return -1;  // Error already logged
    }

    char role_plus_name[NAME_MAX];
    if(build_role_plus_name(gobj, role_plus_name, sizeof(role_plus_name), yuno) < 0) {
        gbuffer_decref(gbuf_sh);
        return -1;  // Error already logged
    }

    char script_name[NAME_MAX];
    char script_path[PATH_MAX];
    int n = snprintf(script_name, sizeof(script_name), "%s.sh", role_plus_name);
    if(n < 0 || (size_t)n >= sizeof(script_name) ||
            strlen(yuno_bin_path) + 1 + (size_t)n >= sizeof(script_path)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "The path of the run script of a yuno is too long: not launched",
            "yuno_id",      "%s", yuno_id,
            "bin_path",     "%s", yuno_bin_path,
            "role_plus_name", "%s", role_plus_name,
            NULL
        );
        gbuffer_decref(gbuf_sh);
        return -1;
    }
    if(!build_path(script_path, sizeof(script_path), yuno_bin_path, script_name, NULL)) {
        gbuffer_decref(gbuf_sh);
        return -1;  // Error already logged
    }

    char exec_cmd[PATH_MAX + 16];
    snprintf(exec_cmd, sizeof(exec_cmd), "%s --start", script_path);

    gobj_log_debug(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_STARTUP,
        "msg",          "%s", "run yuno",
        "realm_id",     "%s", realm_id,
        "yuno_id",      "%s", yuno_id,
        "exec_cmd",     "%s", exec_cmd,
        NULL
    );

    char *bfarg = gbuffer_cur_rd_pointer(gbuf_sh);
    char *const argv[]={(char *)yuno_role, "-f", bfarg, "--start", 0};

    int ret = run_process2(bfbinary, argv);
    if(ret != 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot run the yuno",
            "realm_id",     "%s", realm_id,
            "yuno_id",      "%s", yuno_id,
            "yuno_role",    "%s", yuno_role,
            "yuno_name",    "%s", yuno_name?yuno_name:"",
            "yuno_tag",     "%s", yuno_name?yuno_tag:"",
            "yuno_release", "%s", yuno_release?yuno_release:"",
            "ret",          "%d", ret,
            NULL
        );
    } else {
        /*
         *  Launched: mark it until its EV_ON_OPEN clears the mark, so nobody
         *  launches it again while it is still coming up. See is_launching().
         */
        json_object_set_new(
            priv->launching_yunos,
            yuno_id,
            json_integer((json_int_t)start_msectimer(priv->timeout_expiration))
        );
        note_yuno_launch(gobj, priv->resource, yuno_id, yuno_bin_path, role_plus_name);
    }

    int fd = newfile(script_path, yuneta_xpermission(), TRUE);
    if(fd<0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "newfile() FAILED",
            "path",         "%s", script_path,
            "errno",        "%d", errno,
            "strerror",     "%s", strerror(errno),
            NULL
        );
    } else {
        ssize_t x = write(fd, bfbinary, strlen(bfbinary));
        x = write(fd, " --config-file='", strlen(" --config-file='"));
        if(x) {} // avoid warning
        x = write(fd, bfarg, strlen(bfarg));
        if(x) {} // avoid warning
        x = write(fd, "' $1\n", strlen("' $1\n"));
        if(x) {} // avoid warning
        close(fd);
    }
    gbuffer_decref(gbuf_sh);
    return ret;
}

/***************************************************************************
 *  Send the yuno its signal2kill. -1 when it cannot be signalled (logged
 *  with an ERROR), with its cause in gobj_log_last_message() for the answer
 *  of kill-yuno: the error of kill() (pid, strerror, errno) when kill()
 *  refuses the signal, "yuno PID NULL" when the record has no pid, and
 *  "not a process of that yuno" when its pid is alive and is not one of
 *  find_living_yuno_pids(): only a process of the yuno is signalled, and
 *  its watcher only when it is one too. With SIGKILL the watcher gets a
 *  SIGQUIT before the yuno its SIGKILL, so it does not relaunch it: since
 *  7.34.22 a watcher relaunches a child ended by SIGKILL, the signal of
 *  the OOM killer. With a SIGQUIT and timeout_orderly_stop the watcher gets
 *  its SIGQUIT too, and what lives after that time gets a SIGKILL
 *  (watch_orderly_stop()).
 *  A yuno already gone (ESRCH) is no failure, and kill-yuno waits for its
 *  EV_ON_CLOSE like the others': a process closes its sockets when it
 *  exits, before it can be reaped, so the end of its channel is already
 *  queued at the agent and arrives on a next turn of the loop. That close
 *  is what clears yuno_running, so the answer comes after it.
 ***************************************************************************/
PRIVATE int kill_yuno(hgobj gobj, json_t *yuno)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*
     *  Get some yuno data
     */
    int signal2kill = gobj_read_integer_attr(gobj, "signal2kill");
    if(!signal2kill) {
        signal2kill = SIGQUIT;
    }
    const char *realm_id = kw_get_str(gobj, yuno, "realm_id`0", "", KW_REQUIRED);
    const char *yuno_id = kw_get_str(gobj, yuno, "id", "", KW_REQUIRED);
    const char *yuno_role = kw_get_str(gobj, yuno, "yuno_role", "", KW_REQUIRED);
    const char *yuno_name = kw_get_str(gobj, yuno, "yuno_name", "", KW_REQUIRED);
    const char *yuno_release = kw_get_str(gobj, yuno, "yuno_release", "", KW_REQUIRED);
    pid_t pid = (pid_t)kw_get_int(gobj, yuno, "yuno_pid", 0, KW_REQUIRED);
    pid_t watcher_pid = (pid_t)kw_get_int(gobj, yuno, "watcher_pid", 0, KW_REQUIRED);
    if(!pid) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "yuno PID NULL",
            "yuno_id",      "%s", yuno_id,
            "pid",          "%d", (int)pid,
            "yuno_role",    "%s", yuno_role,
            "yuno_name",    "%s", yuno_name?yuno_name:"",
            "yuno_release", "%s", yuno_release?yuno_release:"",

            NULL
        );
        return -1;
    }
    gobj_log_debug(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_STARTUP,
        "msg",          "%s", "kill yuno",
        "realm_id",     "%s", realm_id,
        "yuno_id",      "%s", yuno_id,
        "pid",          "%d", (int)pid,
        "watcher_pid",  "%d", (int)watcher_pid,
        NULL
    );

    int ret = 0;
    BOOL yuno_was_gone = FALSE;

    /*
     *  Only a process of this yuno is signalled: a pid of its record that
     *  is not (one that ended and was given to another process, or one
     *  recorded from a card up to 7.30.17, -1 every process of the user) is
     *  gone, or refused.
     */
    json_t *jn_yuno_pids = find_living_yuno_pids(gobj, yuno);  // NULL: logged
    BOOL pid_is_yuno = is_yuno_process(jn_yuno_pids, pid);
    BOOL watcher_is_yuno = is_yuno_process(jn_yuno_pids, watcher_pid);
    JSON_DECREF(jn_yuno_pids)

    BOOL orderly = signal2kill == SIGQUIT && orderly_stop_timeout(gobj) > 0;
    if((signal2kill == SIGKILL || orderly) && pid_is_yuno && watcher_is_yuno) {
        if(kill(watcher_pid, SIGQUIT) < 0 && errno != ESRCH) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot stop the watcher of the yuno: it can relaunch the yuno",
                "yuno_id",      "%s", yuno_id,
                "watcher_pid",  "%d", (int)watcher_pid,
                "yuno_role",    "%s", yuno_role,
                "yuno_name",    "%s", yuno_name?yuno_name:"",
                "yuno_release", "%s", yuno_release?yuno_release:"",
                "error",        "%d", errno,
                "strerror",     "%s", strerror(errno),
                NULL
            );
        }
    }

    if(!pid_is_yuno) {
        char state = 0;
        uint64_t start_time = 0;
        int st = (pid > 1)? read_process_stat(gobj, pid, &state, NULL, &start_time) : 0;
        if(pid > 1 && (st == -1 || (st == 0 && state == 'Z'))) {
            yuno_was_gone = TRUE;   // ended, or dead and not reaped yet
        } else {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "The pid of the yuno is not a process of that yuno: not signalled",
                "yuno_id",      "%s", yuno_id,
                "pid",          "%d", (int)pid,
                "yuno_role",    "%s", yuno_role,
                "yuno_name",    "%s", yuno_name?yuno_name:"",
                "yuno_release", "%s", yuno_release?yuno_release:"",
                NULL
            );
            gobj_log_set_last_message("The pid %d of the yuno is not a process of that yuno: not signalled",
                (int)pid
            );
            return -1;
        }
    } else if(kill(pid, signal2kill)<0) {
        int last_errno = errno;
        if(last_errno == ESRCH) { // No such process
            yuno_was_gone = TRUE;
        } else {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "Cannot kill yuno",
                "yuno_id",      "%s", yuno_id,
                "pid",          "%d", (int)pid,
                "yuno_role",    "%s", yuno_role,
                "yuno_name",    "%s", yuno_name?yuno_name:"",
                "yuno_release", "%s", yuno_release?yuno_release:"",
                "error",        "%d", last_errno,
                "strerror",     "%s", strerror(last_errno),
                NULL
            );
            gobj_log_set_last_message("Cannot kill yuno pid %d: %s (errno %d)",
                (int)pid, strerror(last_errno), last_errno
            );
            ret = -1;
        }
    }

    if(ret == 0) {
        json_object_set_new(priv->stopped_yunos, yuno_id, json_true());
        end_alerts_of_yuno(gobj, yuno_id);
    }

    if(orderly && ret == 0 && !yuno_was_gone) {
        json_t *jn_pids = json_pack("[I]", (json_int_t)pid);
        if(watcher_is_yuno) {
            json_array_append_new(jn_pids, json_integer(watcher_pid));
        }
        watch_orderly_stop(gobj, yuno, jn_pids);
        JSON_DECREF(jn_pids)
    }

    if(signal2kill == SIGKILL && ret == 0) {
        // Kill the watcher: a process of the yuno, or it is gone
        if(watcher_is_yuno) {
            if(kill(watcher_pid, signal2kill)<0) {
                int last_errno = errno;
                if(last_errno != ESRCH) { // No such process
                    // Not a failure of the kill: a watcher whose child ends leaves by itself
                    gobj_log_warning(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_PARAMETER,
                        "msg",          "%s", yuno_was_gone?
                            "Cannot kill the watcher of the yuno: the yuno was already gone" :
                            "Cannot kill the watcher of the yuno: the yuno got its SIGKILL",
                        "yuno_id",      "%s", yuno_id,
                        "watcher_pid",  "%d", (int)watcher_pid,
                        "yuno_role",    "%s", yuno_role,
                        "yuno_name",    "%s", yuno_name?yuno_name:"",
                        "yuno_release", "%s", yuno_release?yuno_release:"",
                        "error",        "%d", last_errno,
                        "strerror",     "%s", strerror(last_errno),
                        NULL
                    );
                }
            }
        }
    }

    return ret;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int play_yuno(hgobj gobj, json_t *yuno, json_t *kw, hgobj src)
{
    const char *realm_id = kw_get_str(gobj, yuno, "realm_id`0", "", KW_REQUIRED);
    const char *yuno_id = kw_get_str(gobj, yuno, "id", "", KW_REQUIRED);
    hgobj channel_gobj = (hgobj)(size_t)kw_get_int(gobj, yuno, "_channel_gobj", 0, KW_REQUIRED);
    if(!channel_gobj) {
        KW_DECREF(kw);
        return -1;
    }

    gobj_log_debug(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_STARTUP,
        "msg",          "%s", "play yuno",
        "realm_id",     "%s", realm_id,
        "yuno_id",      "%s", yuno_id,
        NULL
    );

    json_t *iev = iev_create(
        gobj,
        EV_PLAY_YUNO,
        kw    // owned
    );

    return gobj_send_event(
        channel_gobj,
        EV_SEND_IEV,
        iev,
        gobj
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int pause_yuno(hgobj gobj, json_t *yuno, json_t *kw, hgobj src)
{
    const char *realm_id = kw_get_str(gobj, yuno, "realm_id`0", "", KW_REQUIRED);
    const char *yuno_id = kw_get_str(gobj, yuno, "id", "", KW_REQUIRED);
    hgobj channel_gobj = (hgobj)(size_t)kw_get_int(gobj, yuno, "_channel_gobj", 0, KW_REQUIRED);
    if(!channel_gobj) {
        KW_DECREF(kw);
        return -1;
    }

    gobj_log_debug(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_STARTUP,
        "msg",          "%s", "pause yuno",
        "realm_id",     "%s", realm_id,
        "yuno_id",      "%s", yuno_id,
        NULL
    );

    json_t *iev = iev_create(
        gobj,
        EV_PAUSE_YUNO,
        kw    // owned
    );

    return gobj_send_event(
        channel_gobj,
        EV_SEND_IEV,
        iev,
        gobj
    );
}

/***************************************************************************
 *  The global trace levels asked in `level` ("machine" or "machine,ev_kw"):
 *  a json list of their names, owned, or NULL when it is empty or names one
 *  that is not a global level (the global levels are the same in every
 *  yuno: gobj.c's table)
 ***************************************************************************/
PRIVATE json_t *global_trace_levels_asked(const char *level)
{
    if(empty_string(level)) {
        return NULL;
    }
    json_t *jn_known = gobj_repr_global_trace_levels();
    json_t *jn_known_levels = json_object_get(json_array_get(jn_known, 0), "trace_levels");

    json_t *jn_levels = json_array();
    int list_size;
    const char **names = split2(level, ", ", &list_size);
    for(int i=0; i<list_size; i++) {
        if(!json_object_get(jn_known_levels, names[i])) {
            JSON_DECREF(jn_levels)
            break;
        }
        json_array_append_new(jn_levels, json_string(names[i]));
    }
    split_free2(names);
    JSON_DECREF(jn_known)

    if(jn_levels && json_array_size(jn_levels) == 0) {
        JSON_DECREF(jn_levels)
    }
    return jn_levels;
}

/***************************************************************************
 *  Send `set-global-trace level=<level> set=<0|1>` to the yuno's root
 *  (`__root__`, its C_YUNO). The answer comes back to the agent itself,
 *  which says it when it failed (ac_command_yuno_answer()). `kw` owned.
 ***************************************************************************/
PRIVATE int send_global_trace_to_yuno(
    hgobj gobj,
    hgobj channel_gobj,
    const char *level,
    BOOL set,
    json_t *kw
)
{
    json_object_set_new(kw, "service", json_string("__root__"));

    char command[NAME_MAX];
    snprintf(command, sizeof(command), "set-global-trace level=%s set=%d", level, set?1:0);
    json_t *webix = gobj_command( // debe retornar siempre 0.
        channel_gobj,
        command,
        kw,
        gobj
    );
    JSON_DECREF(webix);
    return 0;
}

/***************************************************************************
 *  Set in the yuno the global trace levels of `jn_levels`. Up to 7.30.21
 *  it set every user level of the yuno's root gobj, and C_YUNO has none:
 *  nothing was traced. `kw` owned.
 ***************************************************************************/
PRIVATE int trace_on_yuno(hgobj gobj, json_t *yuno, json_t *kw, json_t *jn_levels, hgobj src)
{
    hgobj channel_gobj = (hgobj)(size_t)kw_get_int(gobj, yuno, "_channel_gobj", 0, KW_REQUIRED);
    if(!channel_gobj) {
        KW_DECREF(kw);
        return -1;
    }

    size_t idx; json_t *jn_level;
    json_array_foreach(jn_levels, idx, jn_level) {
        send_global_trace_to_yuno(
            gobj,
            channel_gobj,
            json_string_value(jn_level),
            TRUE,
            kw_duplicate(gobj, kw)  // a kw copy: its gbuffer goes with a reference
        );
    }
    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  Reset every global trace level of the yuno, whoever set it
 ***************************************************************************/
PRIVATE int trace_off_yuno(hgobj gobj, json_t *yuno, json_t *kw,  hgobj src)
{
    hgobj channel_gobj = (hgobj)(size_t)kw_get_int(gobj, yuno, "_channel_gobj", 0, KW_REQUIRED);
    if(!channel_gobj) {
        KW_DECREF(kw);
        return -1;
    }

    json_t *jn_known = gobj_repr_global_trace_levels();
    json_t *jn_known_levels = json_object_get(json_array_get(jn_known, 0), "trace_levels");
    const char *level; json_t *jn_v;
    json_object_foreach(jn_known_levels, level, jn_v) {
        send_global_trace_to_yuno(
            gobj,
            channel_gobj,
            level,
            FALSE,
            kw_duplicate(gobj, kw)  // a kw copy: its gbuffer goes with a reference
        );
    }
    JSON_DECREF(jn_known)
    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  After a command, stats or authzs was sent to the yunos that matched: a
 *  yuno that runs but whose row has no channel yet (starting) or any more
 *  (going) got nothing, and nothing will answer for it. When none got it,
 *  the requester is answered NOW -- a control center running a scenario
 *  otherwise waited its step's whole deadline, holding every other run --
 *  and when only some did, it is logged.
 *  Returns the response (kw owned by it), or NULL: the answers are
 *  asynchronous and kw stays the caller's.
 ***************************************************************************/
PRIVATE json_t *unreached_yunos_response(
    hgobj gobj,
    const char *what,
    json_t *jn_unreached,   // owned
    int sent,
    json_t *kw              // owned only when a response is returned
)
{
    json_t *jn_response = NULL;
    if(json_array_size(jn_unreached) > 0) {
        char ids[256];
        join_yuno_ids(jn_unreached, ids, sizeof(ids));
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "yuno running but not connected to the agent, nothing sent to it",
            "what",         "%s", what? what : "",
            "yunos",        "%j", jn_unreached,
            "sent",         "%d", sent,
            NULL
        );
        if(sent == 0) {
            jn_response = msg_iev_build_response(gobj,
                -1,
                json_sprintf("%s: %s: yuno %s runs but is not connected to the agent "
                    "(starting or stopping): nothing sent",
                    gobj_yuno_role_plus_name(), what? what : "", ids),
                0,
                0,
                kw  // owned
            );
        }
    }
    JSON_DECREF(jn_unreached)
    return jn_response;
}

/***************************************************************************
 *  The ids of `jn_ids` (not owned), comma separated, cut to `bfsize`: the
 *  log that goes with it carries the whole list.
 ***************************************************************************/
PRIVATE void join_yuno_ids(json_t *jn_ids, char *bf, size_t bfsize)
{
    size_t len = 0;
    bf[0] = 0;
    size_t i; json_t *jn_id;
    json_array_foreach(jn_ids, i, jn_id) {
        int n = snprintf(bf + len, bfsize - len, "%s%s",
            i? "," : "", json_string_value(jn_id));
        if(n < 0 || (size_t)n >= bfsize - len) {
            break;  // cut: snprintf() left it terminated
        }
        len += (size_t)n;
    }
}

/***************************************************************************
 *  The answer of trace-on-yuno and trace-off-yuno: the rows of the yunos
 *  reached, and the ids of those not connected to the agent (stopped,
 *  starting or stopping), whose trace and `traced` were not changed. -1
 *  when none was reached. `jn_unreached`, `jn_data` and `kw` owned.
 ***************************************************************************/
PRIVATE json_t *trace_yunos_response(
    hgobj gobj,
    const char *cmd,
    json_t *jn_unreached,
    int sent,
    json_t *jn_data,
    json_t *kw
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_comment = 0;
    if(json_array_size(jn_unreached) > 0) {
        char ids[256];
        join_yuno_ids(jn_unreached, ids, sizeof(ids));
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "yuno not connected to the agent, its trace not changed",
            "what",         "%s", cmd,
            "yunos",        "%j", jn_unreached,
            "sent",         "%d", sent,
            NULL
        );
        jn_comment = json_sprintf(
            "%s: %s: yuno %s not connected to the agent (stopped, starting or stopping): "
            "its trace not changed",
            gobj_yuno_role_plus_name(), cmd, ids
        );
    }
    JSON_DECREF(jn_unreached)

    return msg_iev_build_response(
        gobj,
        (sent == 0 && jn_comment)? -1 : 0,
        jn_comment,
        tranger2_list_topic_desc_cols(gobj_read_pointer_attr(priv->resource, "tranger"), "yunos"),
        jn_data, // owned
        kw  // owned
    );
}

/***************************************************************************
 *  -1: the yuno has no channel (the caller says so, see
 *  unreached_yunos_response).
 ***************************************************************************/
PRIVATE int command_to_yuno(hgobj gobj, json_t *yuno, const char *command, json_t *kw, hgobj src)
{
    hgobj channel_gobj = (hgobj)(size_t)kw_get_int(gobj, yuno, "_channel_gobj", 0, KW_REQUIRED);
    if(!channel_gobj) {
        KW_DECREF(kw);
        return -1;
    }
    json_int_t session = requester_session(gobj, src);
    if(session) {
        kw_set_subdict_value(gobj, kw, "__md_iev__", "agent_session", json_integer(session));
    }
    json_t *webix = gobj_command(
        channel_gobj,
        command,
        kw,
        src //gobj
    );
    if(webix) {
        /*
         *  Answered at once, not sent: the link to the yuno is closing, or
         *  out of session ("not in session", its WARNING logged). Up to
         *  7.30.26 that answer was dropped and the yuno counted as sent: the
         *  requester waited for an answer nobody would send.
         */
        JSON_DECREF(webix);
        return -1;
    }
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int stats_to_yuno(hgobj gobj, json_t *yuno, const char* stats, json_t* kw, hgobj src)
{
    hgobj channel_gobj = (hgobj)(size_t)kw_get_int(gobj, yuno, "_channel_gobj", 0, KW_REQUIRED);
    if(!channel_gobj) {
        KW_DECREF(kw);
        return -1;
    }
    json_int_t session = requester_session(gobj, src);
    if(session) {
        kw_set_subdict_value(gobj, kw, "__md_iev__", "agent_session", json_integer(session));
    }
    /*  Default `service` to the yuno_role of the matched yuno.  The
     *  convention is `gobj_create_default_service(yuno_role, GCLASS,
     *  ...)`, so service name == yuno role; the operator then gets
     *  the real SDF_RSTATS counters of the citizen gclass without
     *  having to spell out the service.  To explicitly query the
     *  top C_YUNO attributes (the previous default), pass
     *  `service=__yuno__`.  Yunos that don't register a service
     *  named like their role will surface a "Service not found"
     *  reply — also the right signal to learn the actual service. */
    if(empty_string(kw_get_str(gobj, kw, "service", "", 0))) {
        const char *yuno_role = kw_get_str(gobj, yuno, "yuno_role", "", 0);
        if(!empty_string(yuno_role)) {
            json_object_set_new(kw, "service", json_string(yuno_role));
        }
    }
    json_t *webix = gobj_stats(
        channel_gobj,
        stats,
        kw,
        src // gobj
    );
    if(webix) {
        /*
         *  Answered at once, not sent: the link to the yuno is closing, or
         *  out of session ("not in session", its WARNING logged). Up to
         *  7.30.26 that answer was dropped and the yuno counted as sent: the
         *  requester waited for an answer nobody would send.
         */
        JSON_DECREF(webix);
        return -1;
    }
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int authzs_to_yuno(
    hgobj gobj,
    json_t *yuno,
    json_t* kw,
    hgobj src
)
{
    hgobj channel_gobj = (hgobj)(size_t)kw_get_int(gobj, yuno, "_channel_gobj", 0, KW_REQUIRED);
    if(!channel_gobj) {
        KW_DECREF(kw);
        return -1;
    }
    json_int_t session = requester_session(gobj, src);
    if(session) {
        kw_set_subdict_value(gobj, kw, "__md_iev__", "agent_session", json_integer(session));
    }
    json_t *webix = gobj_command(
        channel_gobj,
        "authzs",
        kw,
        src //gobj
    );
    if(webix) {
        /*
         *  Answered at once, not sent: the link to the yuno is closing, or
         *  out of session ("not in session", its WARNING logged). Up to
         *  7.30.26 that answer was dropped and the yuno counted as sent: the
         *  requester waited for an answer nobody would send.
         */
        JSON_DECREF(webix);
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  The highest release of the enabled `instances` of a yuno, from the one of
 *  its primary up
 ***************************************************************************/
PRIVATE const char *highest_release(
    hgobj gobj,
    json_t *instances,          // not owned
    const char *primary_release
)
{
    const char *best_release = primary_release;
    int idx; json_t *inst;
    json_array_foreach(instances, idx, inst) {
        if(kw_get_bool(gobj, inst, "yuno_disabled", 0, 0)) {
            continue;
        }
        const char *rel = kw_get_str(gobj, inst, "yuno_release", "", 0);
        if(empty_string(rel)) {
            continue;
        }
        if(version_cmp(rel, best_release) > 0) {
            best_release = rel;
        }
    }
    return best_release;
}

/***************************************************************************
 *  Promote the highest yuno_release per id so the reload makes it primary.
 *
 *  The treedb primary for a yuno-id is the highest-ROWID record, not the
 *  highest yuno_release: lifecycle writes (kill/run/snap) append records for
 *  whatever release is active, so an older release can sit on top and a
 *  pending binary upgrade never takes effect. That is why the agent's own
 *  lifecycle writes (run, kill, play, pause) are volatil (the "force
 *  volatil" of the original code); a write that is saved still appends.
 *
 *  An append does NOT move the in-memory primary index — only a reload
 *  rebuilds it. So this MUST run BEFORE the restart_nodes() reload: for each
 *  id whose highest non-disabled yuno_release is newer than the current
 *  primary, re-append that release (gobj_update_node) so it becomes the
 *  highest rowid; the imminent reload then makes it the primary and
 *  run_enabled_yunos() launches the newest version.
 ***************************************************************************/
PRIVATE int promote_highest_release_yunos(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char *resource = "yunos";

    json_t *primaries = gobj_list_nodes(
        priv->resource,
        resource,
        0, // filter
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        gobj
    );

    int idx; json_t *primary;
    json_array_foreach(primaries, idx, primary) {
        const char *id = kw_get_str(gobj, primary, "id", 0, 0);
        const char *primary_release = kw_get_str(gobj, primary, "yuno_release", "", 0);
        if(empty_string(id)) {
            continue;
        }

        json_t *instances = gobj_list_instances(
            priv->resource,
            resource,
            "",
            json_pack("{s:s}", "id", id),
            json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
            gobj
        );

        const char *best_release = highest_release(gobj, instances, primary_release);

        /*
         *  best_release starts AT primary_release and only ever moves up,
         *  so this cannot fire -- which is exactly why it is worth saying
         *  if it ever does. The eleven days this guard commemorates were a
         *  promotion running backwards while every line in the log read
         *  like routine progress.
         */
        if(version_cmp(best_release, primary_release) < 0) {
            gobj_log_error(gobj, 0,
                "function", "%s", __FUNCTION__,
                "msgset",   "%s", MSGSET_INTERNAL,
                "msg",      "%s", "promotion would go BACKWARDS, refused",
                "id",       "%s", id,
                "from",     "%s", primary_release,
                "to",       "%s", best_release,
                NULL
            );
            JSON_DECREF(instances)
            continue;
        }

        if(version_cmp(best_release, primary_release) > 0) {
            gobj_log_info(gobj, 0,
                "function", "%s", __FUNCTION__,
                "msgset",   "%s", MSGSET_STARTUP,
                "msg",      "%s", "promote highest yuno_release to primary",
                "id",       "%s", id,
                "from",     "%s", primary_release,
                "to",       "%s", best_release,
                NULL
            );
            json_decref(
                gobj_update_node(   // re-append → highest rowid for the reload
                    priv->resource,
                    resource,
                    json_pack("{s:s, s:s}", "id", id, "yuno_release", best_release),
                    0, // options
                    gobj
                )
            );
        }
        JSON_DECREF(instances);
    }
    JSON_DECREF(primaries);
    return 0;
}

/***************************************************************************
 *  Try to run the activated yunos.
 *  This function is called once by timer at startup
 ***************************************************************************/
PRIVATE int run_enabled_yunos(
    hgobj gobj,
    BOOL spare_the_living   // FALSE only after restart_nodes() killed them all, and all are gone
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char *resource = "yunos";

    gobj_log_debug(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_STARTUP,
        "msg",          "%s", "run_enabled_yunos",
        NULL
    );

    /*
     *  Esta bien así, no le paso nada, que devuelva all yunos de all reinos.
     */
    json_t *iter_yunos = gobj_list_nodes(
        priv->resource,
        resource,
        0, // filter
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        gobj
    );

    /*
     *  Launch in ascending start_priority order so a node bounce (restart_nodes
     *  / deactivate-snap) brings utilities up before gates and dba.
     */
    sort_yunos_by_start_priority(gobj, iter_yunos, TRUE);

    int idx; json_t *yuno;
    json_array_foreach(iter_yunos, idx, yuno) {
        if(priv->restart_sparing && priv->restart_wait &&
                json_object_get(priv->restart_wait, SDATA_GET_ID(yuno))) {
            continue;   // spared by the restart: its window launches it, once it is gone
        }
        if(priv->restart_held && json_object_get(priv->restart_held, SDATA_GET_ID(yuno))) {
            continue;   // stopped or disabled by the operator while the restart waited
        }
        launch_enabled_yuno(gobj, yuno, spare_the_living);
    }
    JSON_DECREF(iter_yunos);

    return 0;
}

/***************************************************************************
 *  Launch a yuno if it is enabled, not running and not being launched;
 *  with `spare_the_living`, not if a process of it lives unregistered
 ***************************************************************************/
PRIVATE void launch_enabled_yuno(hgobj gobj, json_t *yuno, BOOL spare_the_living)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    BOOL disabled = kw_get_bool(gobj, yuno, "yuno_disabled", 0, KW_REQUIRED);
    if(disabled) {
        return;
    }
    BOOL running = kw_get_bool(gobj, yuno, "yuno_running", 0, KW_REQUIRED);
    if(running || is_launching(gobj, kw_get_str(gobj, yuno, "id", "", 0))) {
        return;
    }
    if(spare_the_living && yuno_lives_unregistered(gobj, yuno)) {
        return;   // Warning already logged
    }
    run_yuno(gobj, yuno, 0);
    // volatil: memory only -- saved, a lifecycle write would put this release over a newer one
    json_decref(
        gobj_update_node(
            priv->resource,
            "yunos",
            json_incref(yuno),
            json_pack("{s:b}", "volatil", 1),
            gobj
        )
    );
}

/***************************************************************************
 *  Try to run the util yunos.
 *  This function is called once by timer at startup
 ***************************************************************************/
PRIVATE int run_util_yunos(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char *resource = "yunos";

    gobj_log_debug(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_STARTUP,
        "msg",          "%s", "run_util_yunos",
        NULL
    );

    /*
     *  Esta bien así, no le paso nada, que devuelva all yunos de all reinos.
     */
    json_t *iter_yunos = gobj_list_nodes(
        priv->resource,
        resource,
        json_pack("{s:s}", "yuno_tag", "util"),
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        gobj
    );

    int idx; json_t *yuno;
    json_array_foreach(iter_yunos, idx, yuno) {
        /*
         *  Activate the yuno
         */
        BOOL disabled = kw_get_bool(gobj, yuno, "yuno_disabled", 0, KW_REQUIRED);
        if(!disabled) {
            BOOL running = kw_get_bool(gobj, yuno, "yuno_running", 0, KW_REQUIRED);
            if(!running && !is_launching(gobj, kw_get_str(gobj, yuno, "id", "", 0))) {
                if(yuno_lives_unregistered(gobj, yuno)) {
                    continue;   // Warning already logged
                }
                run_yuno(gobj, yuno, 0);
                // volatil: memory only -- saved, a lifecycle write would put this release over a newer one
                json_decref(
                    gobj_update_node(
                        priv->resource,
                        resource,
                        json_incref(yuno),
                        json_pack("{s:b}", "volatil", 1),
                        gobj
                    )
                );

            }
        }
    }
    JSON_DECREF(iter_yunos);

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int audit_command_cb(const char *command, json_t *kw, void *user_data)
{
    hgobj gobj = user_data;
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->audit_file) {
        char date[90];  // current_timestamp() wants 90 bytes
        current_timestamp(date, sizeof(date));
        json_t *jn_records = json_array();

        /*
         *  The command word is told as the parser tells it: by the command
         *  table of the agent (any case, quotes, aliases such as EV_WRITE_TTY)
         */
        const sdata_desc_t *command_table = gobj_command_desc(gobj, NULL, FALSE);

        /*
         *  A console write (one per keystroke) keeps only the fact, one
         *  record per burst: see audit_tty_command(). Any other command,
         *  its record: see audit_record_build().
         */
        audit_command_records(  // on -1 error already logged
            priv->audit_tty_bursts,
            command,
            kw,             // not owned
            date,
            AUDIT_TTY_BURST_SECONDS,
            command_table,
            jn_records
        );
        write_audit_records(gobj, jn_records);
        JSON_DECREF(jn_records)
    }
    return 0;
}

/***************************************************************************
 *  Write the records to the audit file, and flush them: a record reaches
 *  the file (one write()) before the command runs, so a crash of the
 *  agent loses no record, not even the first write of a console burst
 *  (who typed). Up to now they waited in the buffer of the file for the
 *  flush of C_YUNO (every 2 seconds). A command costs one write(), about
 *  0.7 us more per record (perf_rotatory, audit_record_flush).
 ***************************************************************************/
PRIVATE void write_audit_records(hgobj gobj, json_t *jn_records)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(json_array_size(jn_records) == 0) {
        return;
    }

    size_t idx;
    json_t *jn_record;
    json_array_foreach(jn_records, idx, jn_record) {
        char *audit = json2uglystr(jn_record);
        if(!audit) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "Cannot serialize an audit record",
                NULL
            );
            continue;
        }
        rotatory_write(priv->audit_file, LOG_AUDIT, audit, strlen(audit));
        rotatory_write(priv->audit_file, LOG_AUDIT, "\n", 1);  // double new line: the separator field
        gbmem_free(audit);
    }
    rotatory_flush(priv->audit_file);
}

/***************************************************************************
 *  A new audit file has begun (new day, or the size limit was reached):
 *  the moment to apply the retention. This runs inside the
 *  rotatory_write() of the first record of the new file, before that
 *  record is written: once a day, or at a size rotation.
 ***************************************************************************/
PRIVATE int audit_newfile_cb(void *user_data, const char *old_filename, const char *new_filename)
{
    hgobj gobj = user_data;
    remove_old_audit_files(gobj);
    return 0;
}

/***************************************************************************
 *  Retention of the audit directory: remove the audit files older than
 *  audit_keep_days. Only the files named by the audit mask are candidates
 *  (see rotatory_remove_old_files()), never a link or anything else.
 ***************************************************************************/
PRIVATE int remove_old_audit_files(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_int_t keep_days = gobj_read_integer_attr(gobj, "audit_keep_days");
    if(keep_days == 0) {
        return 0;
    }
    if(keep_days < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "audit_keep_days negative, no audit file removed",
            "audit_keep_days", "%d", (int)keep_days,
            NULL
        );
        return -1;
    }

    json_t *jn_removed = json_array();
    uint64_t removed_bytes = 0;
    int removed = rotatory_remove_old_files(
        priv->audit_file,
        (unsigned)keep_days,
        jn_removed,
        &removed_bytes
    );
    if(removed > 0) {
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "Old audit files removed",
            "audit_keep_days", "%d", (int)keep_days,
            "removed",      "%d", removed,
            "megas",        "%lu", (unsigned long)(removed_bytes/(1024*1024)),
            "current_file", "%s", rotatory_path(priv->audit_file),
            "files",        "%j", jn_removed,
            NULL
        );
    }
    JSON_DECREF(jn_removed);

    return removed; // on -1 error already logged
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int build_release_name(
    hgobj gobj, char *bf, int bfsize, json_t *hs_binary, json_t *hs_config
) {
    return build_yuno_release_name(
        gobj,
        bf,
        (size_t)bfsize,
        SDATA_GET_STR(hs_binary, "version"),
        SDATA_GET_STR(hs_config, "version")
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int get_last_public_port(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char *resource = "public_services";

    /*
     *  Get a iter of matched resources.
     */
    json_t *iter = gobj_list_nodes(
        priv->resource,
        resource,
        json_object(), // filter
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        gobj
    );

    if(json_array_size(iter)==0) {
        JSON_DECREF(iter)
        return 0;
    }

    /*
     *  Delete
     */
    int last_port = 0;

    int idx; json_t *node;
    json_array_foreach(iter, idx, node) {
        int port = (int)kw_get_int(gobj, node, "port", 0, KW_REQUIRED);
        if(port > last_port) {
            last_port = port;
        }
    }

    gobj_write_integer_attr(gobj, "last_port", last_port);

    JSON_DECREF(iter)
    return last_port;
}

/***************************************************************************
 *  A port for a new public service of a yuno of `hs_realm`, from its range
 *  or the agent's (choose_service_port()). 0, with the reason in `why`
 *  (logged), when the range has no free port.
 ***************************************************************************/
PRIVATE unsigned get_new_service_port(
    hgobj gobj,
    json_t *hs_realm,   // not owned
    char *why,
    size_t why_size
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    unsigned port = choose_service_port(
        gobj,
        priv->resource,
        hs_realm,
        gobj_read_json_attr(gobj, "range_ports"),
        why,
        why_size
    );
    if(port) {
        gobj_write_integer_attr(gobj, "last_port", port);
    }
    return port;
}

/***************************************************************************
 *  The public services of `yuno`, from its binary: created with a new port,
 *  or updated (description, schema, connector) keeping theirs. The write is
 *  saved like any other, so a snap shot afterwards holds it, and an
 *  activate-snap of an earlier snap brings back the earlier connector.
 ***************************************************************************/
PRIVATE int register_public_services(
    hgobj gobj,
    json_t *yuno, // not owned
    json_t *hs_binary, // not owned
    json_t *hs_realm // not owned
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char *resource = "public_services";

    int ret = 0;

    const char *yuno_id = SDATA_GET_ID(yuno);
    const char *yuno_role = SDATA_GET_STR(yuno, "yuno_role");
    const char *yuno_name = SDATA_GET_STR(yuno, "yuno_name");

    const char *realm_id = SDATA_GET_ID(hs_realm);
    json_t *jn_public_services = SDATA_GET_JSON(hs_binary, "public_services");
    json_t *jn_service_descriptor = SDATA_GET_JSON(hs_binary, "service_descriptor");
    if(jn_public_services) {
        size_t index;
        json_t *jn_service;
        json_array_foreach(jn_public_services, index, jn_service) {
            const char *service = json_string_value(jn_service);
            if(empty_string(service)) {
                continue;
            }

            json_t *jn_descriptor = json_object_get(jn_service_descriptor, service);   // a key, not a path
            const char *description = kw_get_str(gobj, jn_descriptor, "description", "", 0);
            const char *schema = kw_get_str(gobj, jn_descriptor, "schema", "", 0);
            json_t *jn_connector = kw_get_dict_value(gobj, jn_descriptor, "connector", 0, 0);

            unsigned port = 0;

            /*
             *  Check if already exists the service
             */
            json_t *hs_service = find_public_service(
                gobj,
                yuno_id,
                service
            );
            if(hs_service) {
                SDATA_SET_STR(hs_service, "description", description);
                SDATA_SET_STR(hs_service, "schema", schema);
                SDATA_SET_JSON(hs_service, "connector", jn_connector);
                port = SDATA_GET_INT(hs_service, "port");

            } else {
                /*
                 *  The port first: a range with no free port creates no row
                 */
                char why[256] = "";
                port = get_new_service_port(gobj, hs_realm, why, sizeof(why));
                if(!port) {
                    gobj_log_set_last_message("%s", why);   // Error already logged
                    ret += -1;
                    continue;
                }

                json_t *kw_write_service = json_pack("{s:s, s:s, s:s, s:s, s:s, s:s}",
                    "realm_id", realm_id,
                    "service", service,
                    "description", description,
                    "schema", schema,
                    "yuno_role", yuno_role,
                    "yuno_name", yuno_name
                );
                if(jn_connector) {
                    json_object_set(kw_write_service, "connector", jn_connector);
                } else {
                    json_object_set_new(kw_write_service, "connector", json_object());
                }

                hs_service = gobj_create_node(
                    priv->resource,
                    resource,
                    kw_write_service,
                    json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
                    gobj
                );
                if(!hs_service) {
                    gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_SERVICE,
                        "msg",          "%s", "Cannot create service",
                        "yuno_role",    "%s", yuno_role,
                        "yuno_name",    "%s", yuno_name,
                        "service",      "%s", service,
                        NULL
                    );
                    ret += -1;
                    continue;
                }
            }

            /*
             *  Write calculated fields: ip, port (__service_ip__, __service_port__)
             */
            const char *ip;
            BOOL public_ = SDATA_GET_BOOL(yuno, "global");
            if(public_) {
                ip = SDATA_GET_STR(hs_realm, "bind_ip");
            } else {
                ip = "127.0.0.1";
            }

            SDATA_SET_STR(hs_service, "ip", ip);
            SDATA_SET_INT(hs_service, "port", port);
            char url[128];
            snprintf(url, sizeof(url), "%s://%s:%d", schema, ip, port);
            SDATA_SET_STR(hs_service, "url", url);

            /*
             *  yuno_id will change with each new yuno release
             */
            json_object_set_new(hs_service, "yuno_id", json_string(yuno_id));
            json_decref(gobj_update_node(priv->resource, resource, hs_service, 0, gobj));
        }
    }
    return ret;
}

/***************************************************************************
 *  The pids of a yuno just killed, each with its start time, read after
 *  the kill: a pid alive later with another one is another process (a pid
 *  reused), and the yuno is gone. One gone already is not kept.
 ***************************************************************************/
PRIVATE void note_killed(hgobj gobj, json_t *jn_killed, const char *yuno_id, json_t *jn_pids)
{
    if(json_array_size(jn_pids) == 0) {
        return;
    }
    json_t *jn_entries = json_array();
    int idx2; json_t *jn_pid;
    json_array_foreach(jn_pids, idx2, jn_pid) {
        pid_t pid = (pid_t)json_integer_value(jn_pid);
        uint64_t start_time = 0;
        char state;
        int r = read_process_stat(gobj, pid, &state, NULL, &start_time);
        if(r == -1) {
            continue;   // gone already: nothing to wait for
        }
        if(r < 0) {
            start_time = 0; // Error already logged: judged by its existence alone
        }
        json_array_append_new(jn_entries, json_pack("[I, I]",
            (json_int_t)pid, (json_int_t)start_time
        ));
    }
    json_t *jn_prev = json_object_get(jn_killed, yuno_id);
    if(json_array_size(jn_entries) == 0) {
        // all gone already
    } else if(jn_prev) {
        json_array_extend(jn_prev, jn_entries);   // another release of the same id
    } else {
        json_object_set(jn_killed, yuno_id, jn_entries);
    }
    JSON_DECREF(jn_entries)
}

/***************************************************************************
 *  Kill a yuno that runs, with the signal2kill that restart_nodes() set,
 *  from its record (`yuno`, not owned: the row of before a reload of the
 *  treedb does), and note its pids
 ***************************************************************************/
PRIVATE void kill_running_yuno(hgobj gobj, json_t *yuno, json_t *jn_killed)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_pids = json_array();
    pid_t pids[2] = {
        (pid_t)kw_get_int(gobj, yuno, "yuno_pid", 0, KW_REQUIRED),
        (pid_t)kw_get_int(gobj, yuno, "watcher_pid", 0, 0)
    };
    for(int i = 0; i < 2; i++) {
        if(pids[i] > 0) {
            json_array_append_new(jn_pids, json_integer(pids[i]));
        }
    }
    hgobj channel_gobj = (hgobj)(size_t)kw_get_int(gobj, yuno, "_channel_gobj", 0, KW_REQUIRED);
    if(channel_gobj) {
        gobj_write_user_data( // HACK release yuno info connection
            channel_gobj,
            "__yuno__",
            json_string("")
        );
    }
    json_object_del(priv->yunos_status, SDATA_GET_ID(yuno));
    alerts_email_answer(gobj, SDATA_GET_ID(yuno), FALSE, "the yuno is stopped, with no answer");
    kill_yuno(gobj, yuno);
    note_killed(gobj, jn_killed, SDATA_GET_ID(yuno), jn_pids);
    JSON_DECREF(jn_pids)
}

/***************************************************************************
 *  Restart the node: activate-snap and deactivate-snap, and the promotion
 *  of the newest release of each yuno (yunetas upgrade-yunos).
 *
 *  The agent's treedb is reloaded, and a reload loses what the agent knows
 *  of a running yuno (in memory only: running, its pids, its channel). With
 *  `all` every yuno is SIGKILLed and the enabled ones launched again, as up
 *  to 7.28.10. Without it, only the yunos whose launch changed go: each
 *  running yuno's launch signature (restart_plan.c: its row, binary,
 *  configuration, realm, public services) as run_yuno() wrote it at its
 *  launch, in its bin/ (note_yuno_launch()), is compared with the one
 *  after the reload; the same one keeps its runtime and stays alive,
 *  another one is killed and launched again (or not, if it is gone or
 *  disabled). A running yuno with no launch noted (launched by an agent up
 *  to 7.29.1) is launched again: what it runs is not known. A yuno that does not run is launched afterwards, if
 *  enabled, as before. Up to 7.29.1 the signature of before was taken from
 *  the treedb when the restart began, where a change that waits for the
 *  next launch (update-config of the version in use) already was: the yuno
 *  was kept on what it ran.
 *
 *  "Killed" is a SIGKILL at once, or, with timeout_orderly_stop, a SIGQUIT
 *  and a SIGKILL to what lives after that time (watch_orderly_stop()).
 *  Nothing waits here: the signals go out, and the relaunch comes when
 *  every process signalled is gone (restart_wait_tick()).
 ***************************************************************************/
PRIVATE int restart_nodes(hgobj gobj, BOOL all)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int ret = 0;

    json_t *iter = gobj_list_nodes(
        priv->resource,
        "yunos",
        0, // filter
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        gobj
    );

    // Force kill, or an orderly stop with a deadline
    json_int_t stop_timeout = orderly_stop_timeout(gobj);
    if(stop_timeout > 0) {
        // As kill-yuno: the utilities last. A SIGKILL has no order to keep
        sort_yunos_by_start_priority(gobj, iter, FALSE);
    }
    int prev_signal2kill = (int)gobj_read_integer_attr(gobj, "signal2kill");
    gobj_write_integer_attr(gobj, "signal2kill", stop_timeout > 0? SIGQUIT : SIGKILL);

    json_t *jn_killed = json_object();  // {yuno_id: [[pid, start_time]]}
    json_t *jn_before = json_object();  // {yuno_id: {signature, runtime, record}}, decided after the reload
    int idx; json_t *yuno;
    json_array_foreach(iter, idx, yuno) {
        /*
         *  Kill yuno
         */
        BOOL running = kw_get_bool(gobj, yuno, "yuno_running", 0, KW_REQUIRED);
        if(running && !all) {
            json_t *jn_b = json_pack("{s:o, s:O}",
                "runtime", yuno_runtime_fields(gobj, priv->resource, yuno),
                "record", yuno
            );
            char bin_path[PATH_MAX];
            char role_plus_name[NAME_MAX];
            if(build_role_plus_name(gobj, role_plus_name, sizeof(role_plus_name), yuno) == 0 &&
                    build_yuno_bin_path(gobj, yuno, bin_path, sizeof(bin_path), FALSE)) {
                // Without a signature the yuno counts as changed: restarted
                json_t *jn_launched = yuno_launched_signature(gobj, bin_path, role_plus_name);
                if(jn_launched) {
                    json_object_set_new(jn_b, "signature", jn_launched);
                }
            }
            json_object_set_new(jn_before, SDATA_GET_ID(yuno), jn_b);
        } else if(running) {
            kill_running_yuno(gobj, yuno, jn_killed);
        } else {
            json_t *jn_pids = json_array();
            kill_yuno_unregistered(gobj, yuno, jn_pids);
            note_killed(gobj, jn_killed, SDATA_GET_ID(yuno), jn_pids);
            JSON_DECREF(jn_pids)
        }
    }
    JSON_DECREF(iter)

    /*----------------------------------------*
     *  Promote the highest yuno_release per id BEFORE the reload, so the
     *  rebuilt primary index is the newest version (not just the highest
     *  rowid left by lifecycle writes). Must precede the gobj_stop/start.
     *----------------------------------------*/
    promote_highest_release_yunos(gobj);

    /*----------------------------*
     *  Restart treedb
     *----------------------------*/
    gobj_stop(priv->resource);
    gobj_start(priv->resource);

    /*----------------------------------------*
     *  The running yunos, after the reload:
     *  the same launch keeps its runtime and
     *  lives on, another one is killed
     *----------------------------------------*/
    if(!all) {
        json_t *jn_kept = json_array();
        json_t *jn_restarted = json_array();
        json_t *jn_changed = json_object();
        json_t *jn_stopped = json_array();
        json_t *jn_unknown = json_array();  // restarted: not launched by this agent
        const char *before_id; json_t *jn_b;
        json_object_foreach(jn_before, before_id, jn_b) {
            json_t *yuno_after = gobj_get_node(
                priv->resource,
                "yunos",
                json_pack("{s:s}", "id", before_id),
                json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
                gobj
            );
            json_t *jn_signature_after = yuno_after?
                yuno_launch_signature(gobj, priv->resource, yuno_after) : NULL;
            const char *decision = restart_decision(
                json_object_get(jn_b, "signature"),
                jn_signature_after
            );
            if(strcmp(decision, "restart")==0 && json_object_get(jn_b, "signature")) {
                json_object_set_new(jn_changed, before_id,
                    launch_changes(json_object_get(jn_b, "signature"), jn_signature_after)
                );
            }
            JSON_DECREF(jn_signature_after)

            if(strcmp(decision, "keep")==0) {
                json_object_update(yuno_after, json_object_get(jn_b, "runtime"));
                json_decref(gobj_update_node(
                    priv->resource,
                    "yunos",
                    yuno_after,     // owned
                    json_pack("{s:b}", "volatil", 1),
                    gobj
                ));
                yuno_after = NULL;
                json_array_append_new(jn_kept, json_string(before_id));
            } else {
                kill_running_yuno(gobj, json_object_get(jn_b, "record"), jn_killed);
                json_array_append_new(
                    strcmp(decision, "stop")==0? jn_stopped : jn_restarted,
                    json_string(before_id)
                );
                if(strcmp(decision, "restart")==0 && !json_object_get(jn_b, "signature")) {
                    json_array_append_new(jn_unknown, json_string(before_id));
                }
            }
            JSON_DECREF(yuno_after)
        }

        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "Node restart: only the yunos whose launch changed",
            "kept",         "%j", jn_kept,
            "restarted",    "%j", jn_restarted,
            "changed",      "%j", jn_changed,
            "stopped",      "%j", jn_stopped,
            "launch_not_known", "%j", jn_unknown,
            NULL
        );
        JSON_DECREF(jn_kept)
        JSON_DECREF(jn_restarted)
        JSON_DECREF(jn_changed)
        JSON_DECREF(jn_stopped)
        JSON_DECREF(jn_unknown)
    }
    JSON_DECREF(jn_before)

    // Restore kill
    gobj_write_integer_attr(gobj, "signal2kill", prev_signal2kill);

    /*
     *  The relaunch waits for the yunos killed above to be gone: a SIGKILL
     *  is delivered, not done, and a process in an uninterruptible wait (a
     *  disk) lives on a while. Run at once, a new instance met the old
     *  one's exclusive resources, or the launch found it still alive and
     *  did not launch it (up to 7.25.21). Looked at every 100 ms, for 10 s
     *  after the SIGKILL at most (which goes out stop_timeout ms from now, to
     *  what did not end in its orderly stop): then the relaunch goes on, and
     *  says who was left.
     */
    if(!priv->restart_wait) {
        priv->restart_wait = json_object();
    }
    const char *yuno_id; json_t *jn_pids;
    json_object_foreach(jn_killed, yuno_id, jn_pids) {
        json_t *jn_prev = json_object_get(priv->restart_wait, yuno_id);
        if(jn_prev) {
            json_array_extend(jn_prev, jn_pids);    // a restart while the previous one waits
        } else {
            json_object_set(priv->restart_wait, yuno_id, jn_pids);
        }
    }
    JSON_DECREF(jn_killed)
    priv->restart_wait_until = start_msectimer((uint64_t)stop_timeout + 10*1000);
    priv->restart_sparing = FALSE;
    if(priv->restart_held) {
        json_object_clear(priv->restart_held);
    }
    clear_timeout(priv->restart_wait_timer);    // a previous restart's, maybe at its slower pace
    restart_wait_tick(gobj);    // none to wait for: the relaunch at once

    return ret;
}

/***************************************************************************
 *  The state of a process, its parent (`ppid`, NULL to skip it) and its
 *  start time (clock ticks since boot), from /proc/<pid>/stat. 0 read; -1
 *  the process does not exist (ENOENT, ESRCH); -2 it cannot be told
 *  (another errno -- EMFILE, a hidepid mount -- or a content that does not
 *  parse), logged at the transition only: the restart asks every 100 ms.
 ***************************************************************************/
PRIVATE BOOL proc_stat_failing_said = FALSE;

PRIVATE int read_process_stat(hgobj gobj, pid_t pid, char *state, pid_t *ppid, uint64_t *start_time)
{
    char path[PATH_MAX];
    char bf[1024];
    snprintf(path, sizeof(path), "/proc/%d/stat", (int)pid);
    int fd = open(path, O_RDONLY|O_CLOEXEC);
    ssize_t n = -1;
    int err = 0;
    if(fd >= 0) {
        n = read(fd, bf, sizeof(bf) - 1);
        err = errno;
        close(fd);
    } else {
        err = errno;
    }
    if(fd < 0 || n < 0) {
        if(err == ENOENT || err == ESRCH) {
            return -1;
        }
        if(!proc_stat_failing_said) {
            proc_stat_failing_said = TRUE;
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot read the stat of a process: taken as alive (said once, until a read works)",
                "path",         "%s", path,
                "errno",        "%d", err,
                "serrno",       "%s", strerror(err),
                NULL
            );
        }
        return -2;
    }
    bf[n] = 0;
    /*
     *  After the command, which may hold spaces and ')': its state (field
     *  3), its parent (field 4) and its start time (field 22)
     */
    char *p = strrchr(bf, ')');
    if(p) {
        char *save = NULL;
        char *tok = strtok_r(p + 1, " ", &save);
        for(int field = 3; tok; field++, tok = strtok_r(NULL, " ", &save)) {
            if(field == 3) {
                *state = tok[0];
            } else if(field == 4) {
                if(ppid) {
                    *ppid = (pid_t)strtol(tok, NULL, 10);
                }
            } else if(field == 22) {
                *start_time = strtoull(tok, NULL, 10);
                proc_stat_failing_said = FALSE;
                return 0;
            }
        }
    }
    if(!proc_stat_failing_said) {
        proc_stat_failing_said = TRUE;
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "The stat of a process does not parse: taken as alive (said once, until a read works)",
            "path",         "%s", path,
            NULL
        );
    }
    return -2;
}

/***************************************************************************
 *  A pid the restart killed is gone when it does not exist, is a zombie
 *  (dead, only waiting for its parent to reap it), or runs with another
 *  start time than the one recorded: another process that took the pid.
 *  Not gone: a task in D state, whatever its cmdline says (it loses it at
 *  exit_mm(), while it still holds its files); nor one whose stat cannot be
 *  read -- taken for gone in the first wait, it emptied the map, and the
 *  relaunch without sparing gave it a second instance. Up to cb3d6c70a a
 *  reused pid was told apart by the scan alone at the window's end, which
 *  took that task for gone too.
 ***************************************************************************/
PRIVATE BOOL process_is_gone(hgobj gobj, pid_t pid, uint64_t start_time)
{
    char state = 0;
    uint64_t now_start = 0;
    int r = read_process_stat(gobj, pid, &state, NULL, &now_start);
    if(r == -1) {
        return TRUE;
    }
    if(r < 0) {
        return FALSE;   // cannot be told (Error already logged): alive
    }
    if(state == 'Z') {
        return TRUE;
    }
    if(start_time && now_start != start_time) {
        return TRUE;    // another process with the pid
    }
    return FALSE;
}

/***************************************************************************
 *  restart_nodes(): the relaunch, once every yuno it killed is gone, or
 *  when the wait is over.
 *  Those still alive after the wait (a SIGKILL waits for the end of an
 *  uninterruptible wait, a disk) are not launched beside themselves: they
 *  are SPARED, and each one is launched when its processes are gone,
 *  looked at every second for RESTART_SPARE_MS (restart_spare_tick()). Up
 *  to 7.25.22 such a yuno was relaunched at 10 s anyway, beside itself; a
 *  first form of the sparing left it down until a run-yuno. A deliberate
 *  poll: the death of a process that is not our child gives no event here.
 ***************************************************************************/
#define RESTART_SPARE_MS    (5*60*1000)

PRIVATE void restart_wait_tick(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->restart_sparing) {
        restart_spare_tick(gobj);
        return;
    }

    const char *yuno_id; json_t *jn_pids; void *n;
    json_object_foreach_safe(priv->restart_wait, n, yuno_id, jn_pids) {
        for(int idx = (int)json_array_size(jn_pids) - 1; idx >= 0; idx--) {
            json_t *jn_entry = json_array_get(jn_pids, (size_t)idx);
            pid_t pid = (pid_t)json_integer_value(json_array_get(jn_entry, 0));
            uint64_t start_time = (uint64_t)json_integer_value(json_array_get(jn_entry, 1));
            if(process_is_gone(gobj, pid, start_time)) {
                json_array_remove(jn_pids, (size_t)idx);
            }
        }
        if(json_array_size(jn_pids) == 0) {
            json_object_del(priv->restart_wait, yuno_id);
        }
    }

    if(json_object_size(priv->restart_wait) == 0) {
        clear_timeout(priv->restart_wait_timer);
        run_enabled_yunos(gobj, FALSE);    // all gone: none is left alive to spare (the held are not run)
        if(priv->restart_held) {
            json_object_clear(priv->restart_held);
        }
        return;
    }

    if(!test_msectimer(priv->restart_wait_until)) {
        if(!gobj_is_running(priv->restart_wait_timer)) {
            set_timeout_periodic(priv->restart_wait_timer, 100);
        }
        return;
    }

    /*
     *  The ones the operator stopped, disabled or launched while the
     *  restart waited are not for the window: taken out first, so the
     *  warning names only the spared, and no window opens for none
     */
    const char *held_id; json_t *jn_v;
    json_object_foreach(priv->restart_held, held_id, jn_v) {
        json_object_del(priv->restart_wait, held_id);
    }
    if(json_object_size(priv->restart_wait) == 0) {
        clear_timeout(priv->restart_wait_timer);
        run_enabled_yunos(gobj, TRUE);    // the held are not run
        if(priv->restart_held) {
            json_object_clear(priv->restart_held);
        }
        return;
    }

    /*
     *  Not launched beside the one still alive (run_enabled_yunos() skips
     *  the spared ids): up to 7.25.22 they were relaunched anyway, and a
     *  yuno stuck in a disk wait got a second instance
     */
    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_OPERATIONAL,
        "msg",          "%s", "yunos killed for the restart still alive after 10 s: each one launched when it is gone (looked at every second, for 5 minutes)",
        "yunos",        "%j", priv->restart_wait,
        NULL
    );
    priv->restart_sparing = TRUE;
    priv->restart_wait_until = start_msectimer(RESTART_SPARE_MS);
    clear_timeout(priv->restart_wait_timer);
    set_timeout_periodic(priv->restart_wait_timer, 1000);
    run_enabled_yunos(gobj, TRUE);
    if(priv->restart_held) {
        json_object_clear(priv->restart_held);
    }
}

/***************************************************************************
 *  The yunos spared by the restart: ONLY those, each one launched when it
 *  is gone. One the operator stops, disables or launches meanwhile leaves
 *  the window (forget_spared_yuno()): a first form of this relaunched a
 *  spared yuno the operator had stopped with kill-yuno. And the window
 *  launches nothing else: an earlier one ran run_enabled_yunos() at each
 *  death, which launched every enabled yuno not running.
 ***************************************************************************/
PRIVATE void restart_spare_tick(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *key; json_t *jn_pids; void *n;
    json_object_foreach_safe(priv->restart_wait, n, key, jn_pids) {
        char yuno_id[NAME_MAX];
        snprintf(yuno_id, sizeof(yuno_id), "%s", key);  // the launch takes the key out
        if(launch_spared_yuno(gobj, yuno_id, jn_pids)) {
            forget_spared_yuno(gobj, yuno_id);
        }
    }

    if(json_object_size(priv->restart_wait) == 0) {
        priv->restart_sparing = FALSE;
        clear_timeout(priv->restart_wait_timer);
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_OPERATIONAL,
            "msg",          "%s", "yunos spared by the restart: none left to wait for",
            NULL
        );
        return;
    }

    if(test_msectimer(priv->restart_wait_until)) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_OPERATIONAL,
            "msg",          "%s", "yunos killed for the restart still alive after 5 minutes: not launched, run-yuno once they are gone",
            "yunos",        "%j", priv->restart_wait,
            NULL
        );
        json_object_clear(priv->restart_wait);
        priv->restart_sparing = FALSE;
        clear_timeout(priv->restart_wait_timer);
    }
}

/***************************************************************************
 *  A spared yuno: TRUE when it is gone (and then launched, if it is enabled
 *  and not running), FALSE while a process of it lives, or when /proc
 *  cannot tell (logged).
 *  Gone is both: every pid the restart killed is gone (process_is_gone(),
 *  /proc/<pid>/stat: a task in D state is alive; a pid reused by another
 *  process reads gone by its start time), AND no process runs the yuno
 *  (find_living_yuno_pids(), its role and configuration). The scan alone
 *  is fooled by a task that lost its cmdline (exit_mm()) and still holds
 *  its files -- a SIGKILLed yuno stuck while closing, the one the window is
 *  for: a first form of this launched a second instance beside it. The
 *  scan, a read of every cmdline, runs only once the pids are gone.
 ***************************************************************************/
PRIVATE BOOL launch_spared_yuno(hgobj gobj, const char *yuno_id, json_t *jn_pids)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    int idx; json_t *jn_entry;
    json_array_foreach(jn_pids, idx, jn_entry) {
        pid_t pid = (pid_t)json_integer_value(json_array_get(jn_entry, 0));
        uint64_t start_time = (uint64_t)json_integer_value(json_array_get(jn_entry, 1));
        if(!process_is_gone(gobj, pid, start_time)) {
            return FALSE;
        }
    }

    json_t *iter = gobj_list_nodes(
        priv->resource,
        "yunos",
        json_pack("{s:s}", "id", yuno_id),
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        gobj
    );

    BOOL gone = TRUE;
    json_t *yuno;
    json_array_foreach(iter, idx, yuno) {
        json_t *jn_living = find_living_yuno_pids(gobj, yuno);
        if(!jn_living || json_array_size(jn_living) > 0) {
            gone = FALSE;   // alive, or /proc cannot tell (Error already logged)
        }
        JSON_DECREF(jn_living)
    }
    if(gone) {
        json_array_foreach(iter, idx, yuno) {
            launch_enabled_yuno(gobj, yuno, FALSE);   // just seen gone: none to spare
        }
    }
    JSON_DECREF(iter)
    return gone;
}

/***************************************************************************
 *  A yuno leaves the restart's window: it is gone (launched or not), or the
 *  operator stopped, disabled or launched it. The window closes at its
 *  next tick when none is left
 ***************************************************************************/
PRIVATE void forget_spared_yuno(hgobj gobj, const char *yuno_id)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*
     *  Only in the window: in the first wait the map holds the pids still
     *  to be gone, and an id taken out there emptied it early -- the
     *  relaunch without sparing then gave a living yuno a second instance
     */
    if(priv->restart_sparing && priv->restart_wait && !empty_string(yuno_id)) {
        json_object_del(priv->restart_wait, yuno_id);
    }
}

/***************************************************************************
 *  The operator stopped (kill-yuno) or disabled a yuno while a restart
 *  runs, or it was launched: in the window it leaves it; in the first wait
 *  its pids are still waited for, and it is held apart, not run by the
 *  relaunch nor spared. A launch holds only an id the wait still has
 *  (`only_waited`): the relaunch's own launches come after the wait.
 ***************************************************************************/
PRIVATE void hold_restarted_yuno(hgobj gobj, const char *yuno_id, BOOL only_waited, const char *why)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(empty_string(yuno_id) || !priv->restart_wait) {
        return;
    }
    if(only_waited && !json_object_get(priv->restart_wait, yuno_id)) {
        return;
    }
    if(priv->restart_sparing) {
        forget_spared_yuno(gobj, yuno_id);
        return;
    }
    if(json_object_size(priv->restart_wait) == 0) {
        return;     // no restart waiting
    }
    if(!priv->restart_held) {
        priv->restart_held = json_object();
    }
    /*
     *  Each act is kept: enable-yuno takes back a disable only, not a stop
     *  or a launch of the same yuno
     */
    json_t *jn_why = json_object_get(priv->restart_held, yuno_id);
    if(!jn_why) {
        jn_why = json_object();
        json_object_set_new(priv->restart_held, yuno_id, jn_why);
    }
    json_object_set_new(jn_why, why, json_true());
}

/***************************************************************************
 *  enable-yuno takes back the `why` (a disable) of a held yuno: it is the
 *  restart's again when no other act of the operator holds it
 ***************************************************************************/
PRIVATE void unhold_restarted_yuno(hgobj gobj, const char *yuno_id, const char *why)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->restart_held || empty_string(yuno_id)) {
        return;
    }
    json_t *jn_why = json_object_get(priv->restart_held, yuno_id);
    if(!jn_why) {
        return;
    }
    json_object_del(jn_why, why);
    if(json_object_size(jn_why) == 0) {
        json_object_del(priv->restart_held, yuno_id);
    }
}

/***************************************************************************
 *  Cert auto-sync helpers.
 *
 *  The yuneta user cannot read /etc/letsencrypt/live/ (0700 root), so the
 *  agent delegates the privileged copy to copy-certs.sh via sudo (yuneta
 *  has NOPASSWD:ALL). To detect whether the copy actually changed anything
 *  we snapshot the size+mtime of every .crt file in the store directory
 *  before and after the copy; a diff triggers the reload broadcast.
 ***************************************************************************/

/* Build a {filename: "size:mtime"} snapshot of *.crt files in dir.
 * A directory or a .crt that cannot be read leaves the snapshot without
 * it: said once when it starts (WARNING), and once when it ends (INFO),
 * not at each tick. */
PRIVATE json_t *cert_sync_snapshot_dir(hgobj gobj, const char *dir)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *snap = json_object();
    char failed_path[PATH_MAX] = {0};
    int failed_errno = 0;

    DIR *d = opendir(dir);
    if(!d) {
        failed_errno = errno;
        snprintf(failed_path, sizeof(failed_path), "%s", dir);
    } else {
        struct dirent *ent;
        while((ent = readdir(d)) != NULL) {
            const char *name = ent->d_name;
            size_t len = strlen(name);
            if(len < 5) {
                continue;
            }
            /* only .crt files (ignore .chain, .key, and dotfiles) */
            if(strcmp(name + len - 4, ".crt") != 0) {
                continue;
            }
            char path[PATH_MAX];
            if(!build_path(path, sizeof(path), dir, name, NULL)) {
                continue;   // Error already logged
            }
            struct stat st;
            if(stat(path, &st) != 0) {
                if(!failed_errno) {
                    failed_errno = errno;
                    snprintf(failed_path, sizeof(failed_path), "%s", path);
                }
                continue;
            }
            char buf[64];
            snprintf(buf, sizeof(buf), "%lld:%lld",
                (long long)st.st_size, (long long)st.st_mtime);
            json_object_set_new(snap, name, json_string(buf));
        }
        closedir(d);
    }

    if(failed_errno) {
        if(!priv->cert_sync_snapshot_failed) {
            priv->cert_sync_snapshot_failed = TRUE;
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "cert-sync: cannot read the store of certificates, a change there is not seen",
                "path",         "%s", failed_path,
                "errno",        "%d", failed_errno,
                "strerror",     "%s", strerror(failed_errno),
                NULL
            );
        }
    } else if(priv->cert_sync_snapshot_failed) {
        priv->cert_sync_snapshot_failed = FALSE;
        gobj_log_info(gobj, 0,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "cert-sync: the store of certificates can be read again",
            "path",         "%s", dir,
            NULL
        );
    }
    return snap;
}

PRIVATE BOOL cert_sync_snapshots_differ(json_t *a, json_t *b)
{
    if(!a || !b) {
        return TRUE;
    }
    if(json_object_size(a) != json_object_size(b)) {
        return TRUE;
    }
    const char *key; json_t *val;
    json_object_foreach(a, key, val) {
        json_t *other = json_object_get(b, key);
        if(!other) {
            return TRUE;
        }
        const char *sa = json_string_value(val);
        const char *sb = json_string_value(other);
        if(!sa || !sb || strcmp(sa, sb) != 0) {
            return TRUE;
        }
    }
    return FALSE;
}

/*
 *  Broadcast the yuno-level 'reload-certs' command to every running yuno
 *  plus the local agent (in case it has TLS listeners of its own).
 *  We piggy-back on cmd_command_yuno() to reuse its iteration + dispatch
 *  for the remote yunos.
 */
PRIVATE int cert_sync_broadcast_reload(hgobj gobj)
{
    /* Remote yunos (the yunos table does not include the agent itself). */
    json_t *kw_remote = json_pack("{s:s, s:s}",
        "command", "reload-certs",
        "service", "__yuno__"
    );
    json_t *resp_remote = cmd_command_yuno(gobj, "command-yuno", kw_remote, gobj);
    JSON_DECREF(resp_remote);
    /* kw_remote was consumed by cmd_command_yuno. */

    /* Agent itself — in case it ever exposes a TLS listener. */
    json_t *resp_local = gobj_command(gobj_yuno(), "reload-certs", json_object(), gobj);
    JSON_DECREF(resp_local);

    /*
     *  The web server, when it runs as the user of the agent: then it reads
     *  its certificates from the store (7.34.48+). One that runs as root is
     *  reloaded by the certbot hook, as before.
     */
    reload_webserver_if_ours(gobj, "cert-sync: a certificate of the store changed");

    return 0;
}

/***************************************************************************
 *  Reload the web server (SIGHUP to its master) when its master runs as the
 *  user of this agent. Returns 0 when reloaded, 1 when it does not run or
 *  runs as another user (nothing done), -1 when the signal fails (logged).
 ***************************************************************************/
PRIVATE int reload_webserver_if_ours(hgobj gobj, const char *why)
{
    char conf_dir[PATH_MAX];
    char pid_file[PATH_MAX];
    if(webserver_paths(gobj, conf_dir, sizeof(conf_dir), pid_file, sizeof(pid_file)) < 0) {
        return -1;  // Error already logged
    }
    json_t *jn_master = webserver_master(pid_file);
    pid_t pid = (pid_t)kw_get_int(gobj, jn_master, "pid", 0, 0);
    json_int_t uid = kw_get_int(gobj, jn_master, "uid", -1, 0);
    JSON_DECREF(jn_master)
    if(pid <= 0 || uid != (json_int_t)getuid()) {
        return 1;
    }
    if(kill(pid, SIGHUP) != 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot reload the web server: kill(SIGHUP) failed",
            "pid",          "%d", (int)pid,
            "why",          "%s", why,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return -1;
    }
    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INFO,
        "msg",          "%s", "Web server reloaded",
        "pid",          "%d", (int)pid,
        "why",          "%s", why,
        NULL
    );
    return 0;
}

PRIVATE int cert_sync_tick(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->cert_sync_enabled) {
        return 0;
    }

    const char *store_dir = gobj_read_str_attr(gobj, "cert_sync_store_dir");
    const char *copy_cmd  = gobj_read_str_attr(gobj, "cert_sync_copy_cmd");

    gobj_write_integer_attr(gobj, "cert_sync_last_check", (json_int_t)time(NULL));

    /* 1) snapshot store dir BEFORE the copy */
    json_t *before = cert_sync_snapshot_dir(gobj, store_dir);

    /* 2) run copy-certs.sh via sudo. A non-zero return means the script
     *    failed entirely (e.g. sudo denied) — we bump failures but still
     *    compare the snapshots, because the previous run may have copied
     *    successfully and the store could be out of sync with the yunos.
     *    CERT_SYNC_EXIT_BUSY is not a failure: another run of the script
     *    (the certbot hook) holds its lock and copies; this one copied
     *    nothing, and the next tick copies.
     */
    BOOL copy_ok = TRUE;
    BOOL busy = FALSE;
    if(!empty_string(copy_cmd)) {
        char *const argv[] = {"sh", "-c", (char *)copy_cmd, NULL};
        int rc = run_process2("/bin/sh", argv);    // not system(): see exec_startup_command()
        if(rc > 0 && WIFEXITED(rc) && WEXITSTATUS(rc) == CERT_SYNC_EXIT_BUSY) {
            busy = TRUE;
        } else if(rc != 0) {
            copy_ok = FALSE;
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "cert-sync copy command FAILED",
                "cmd",          "%s", copy_cmd,
                "rc",           "%d", rc,
                "exit_code",    "%d", (rc > 0 && WIFEXITED(rc))? WEXITSTATUS(rc): -1,
                NULL
            );
        }
    }

    /* 3) snapshot AFTER; compare against the stored snapshot from last tick
     *    (or the pre-copy one if it's the first). A change in either means
     *    new cert material, so we reload every yuno.
     */
    json_t *after = cert_sync_snapshot_dir(gobj, store_dir);

    BOOL changed = cert_sync_snapshots_differ(priv->cert_sync_state, after)
                || cert_sync_snapshots_differ(before, after);

    if(changed) {
        cert_sync_broadcast_reload(gobj);
        gobj_write_integer_attr(gobj, "cert_sync_last_action", (json_int_t)time(NULL));
        gobj_write_str_attr(gobj, "cert_sync_last_result",
            copy_ok ? "reloaded" : "reloaded (copy script reported error)");
        gobj_log_info(gobj, 0,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "cert-sync detected cert change, broadcasted reload-certs",
            "store_dir",    "%s", store_dir,
            NULL
        );
    } else if(busy) {
        gobj_write_str_attr(gobj, "cert_sync_last_result", "busy");
    } else if(!copy_ok) {
        gobj_write_str_attr(gobj, "cert_sync_last_result", "copy-script-failed");
        gobj_write_integer_attr(gobj, "cert_sync_failures",
            gobj_read_integer_attr(gobj, "cert_sync_failures") + 1);
    } else {
        gobj_write_str_attr(gobj, "cert_sync_last_result", "no-change");
    }

    /* A run of the script lasts seconds: a lock taken at several ticks in
     * a row is held by something that does not end, and no certificate is
     * copied meanwhile. Said once on the way in, and once on the way out:
     * out is a copy that ran past the lock (exit 0). A copy that failed is
     * neither busy nor free (it may have failed before the lock), so the
     * streak stays.
     */
    if(busy) {
        priv->cert_sync_busy_ticks++;
        if(priv->cert_sync_busy_ticks == CERT_SYNC_BUSY_WARN_TICKS) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "cert-sync: the copy command found its lock taken at several ticks in a row, no certificate copied (journalctl -t copy-certs)",
                "cmd",          "%s", copy_cmd,
                "busy_ticks",   "%d", (int)priv->cert_sync_busy_ticks,
                NULL
            );
        }
    } else if(copy_ok && priv->cert_sync_busy_ticks > 0) {
        if(priv->cert_sync_busy_ticks >= CERT_SYNC_BUSY_WARN_TICKS) {
            gobj_log_info(gobj, 0,
                "msgset",       "%s", MSGSET_INFO,
                "msg",          "%s", "cert-sync: the lock of the copy command is free again",
                "cmd",          "%s", copy_cmd,
                "busy_ticks",   "%d", (int)priv->cert_sync_busy_ticks,
                NULL
            );
        }
        priv->cert_sync_busy_ticks = 0;
    }

    JSON_DECREF(priv->cert_sync_state);
    priv->cert_sync_state = after;   // becomes the baseline for next tick
    JSON_DECREF(before);
    return changed ? 1 : 0;
}

PRIVATE int cert_sync_arm_timer(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->cert_sync_timer) {
        return -1;
    }
    if(!priv->cert_sync_enabled) {
        clear_timeout(priv->cert_sync_timer);
        gobj_log_info(gobj, 0,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "cert-sync disabled: timer stopped",
            NULL
        );
        return 0;
    }

    int32_t secs = priv->cert_sync_interval_sec;
    if(secs < 30) {
        secs = 30;  // guardrail — don't hammer sudo + disk
    }

    /* The baseline of the first tick's "changed?" check, taken once: at the
     * first arm with the sync on (mt_start, or the write-attr that turns it
     * on). Without it the very first tick would see "different" against
     * nothing and broadcast a reload for nothing. Arming again (a write-attr
     * of cert_sync_enabled or of the interval) keeps the snapshot of the
     * last tick: a change of the store since then (a hook that copied, and
     * whose reload failed) is still to be applied by the next tick. Up to
     * 7.32.13 each arm took a new snapshot, and such a change was never
     * reloaded.
     */
    const char *store_dir = gobj_read_str_attr(gobj, "cert_sync_store_dir");
    if(!priv->cert_sync_state) {
        priv->cert_sync_state = cert_sync_snapshot_dir(gobj, store_dir);
    }

    set_timeout_periodic(priv->cert_sync_timer, ((json_int_t)secs) * 1000);
    gobj_log_info(gobj, 0,
        "msgset",       "%s", MSGSET_INFO,
        "msg",          "%s", "cert-sync timer armed",
        "interval_sec", "%d", (int)secs,
        "store_dir",    "%s", store_dir,
        NULL
    );
    return 0;
}

/***************************************************************************
 *  Is the requester still there to take its answer? A client that left
 *  before it (a ycommand that timed out, a closed tab) leaves its channel
 *  of __input_side__ CLOSED, and a controlcenter link that dropped leaves
 *  its C_IEVENT_CLI out of session: neither takes EV_SEND_IEV. The answer
 *  has nowhere to go, and that is the client's leaving, not an error here.
 ***************************************************************************/
PRIVATE BOOL requester_is_listening(hgobj gobj, hgobj requester, gobj_event_t event)
{
    BOOL listening;
    if(gobj_has_attr(requester, "opened")) {
        listening = gobj_read_bool_attr(requester, "opened");
    } else {
        listening = gobj_in_this_state(requester, ST_SESSION);
    }
    if(!listening) {
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "requester gone before its answer, answer dropped",
            "requester",    "%s", gobj_short_name(requester),
            "event",        "%s", event,
            NULL
        );
    }
    return listening;
}

/***************************************************************************
 *  The requester a run-yuno that plays keeps in the row of the yuno
 *  (cmd_run_yuno()), for the answer of the play of that launch: taken out
 *  of the row at the first open of the yuno, whatever comes next. Yours:
 *  the routing of the play's answer, or NULL -- no play (`for_play`
 *  FALSE), a requester kept for another launch, or one whose session is
 *  gone (its channel closed and taken by another session, or by a yuno:
 *  the channels are a pool). Up to 7.30.26 a yuno that did not play by
 *  itself (must_play false) kept it, and the play of its next launch (a
 *  relaunch by its watcher, after a play-yuno) answered that run-yuno
 *  again, to whoever held the channel then: the same session, another
 *  one, or the yuno itself, whose link to the agent was cut by it.
 ***************************************************************************/
PRIVATE json_t *take_run_requester(hgobj gobj, json_t *yuno, json_int_t launch_id, BOOL for_play)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *requester = kw_get_str(gobj, yuno, "_requester", "", 0);
    json_t *md_iev = json_object_get(yuno, "_requester_md_iev");
    if(empty_string(requester) || !json_is_object(md_iev)) {
        return NULL;
    }

    json_t *md_play = NULL;
    if(for_play) {
        json_t *jn_run = json_object_get(md_iev, "agent_run");
        json_int_t session = json_integer_value(json_object_get(jn_run, "session"));
        hgobj channel = gobj_child_by_name(priv->gobj_input_side, requester);
        const char *gone = NULL;
        if(json_integer_value(json_object_get(jn_run, "launch_id")) != launch_id) {
            gone = "it ran another launch of the yuno";
        } else if(session) {
            if(!channel || json_integer_value(gobj_read_user_data(channel, "__session__")) != session) {
                gone = "its channel is another session's now";
            }
        } else if(channel) {
            gone = "it was no channel, a channel has its name now";
        }
        if(gone) {
            gobj_log_info(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INFO,
                "msg",          "%s", "requester gone before its answer, answer dropped",
                "requester",    "%s", requester,
                "event",        "%s", "play-yuno",
                "detail",       "%s", gone,
                NULL
            );
        } else {
            md_play = json_deep_copy(md_iev);
            json_object_del(md_play, "agent_run");
        }
    }

    json_object_set_new(yuno, "_requester", json_string(""));
    json_object_set_new(yuno, "_requester_md_iev", json_object());
    return md_play;
}

/***************************************************************************
 *  The session of `src`, the requester of an order, when it is a channel of
 *  __input_side__ (an operator): the id ac_on_open() gave the session that
 *  holds that channel now. 0 when it is none (the agent, a link).
 *
 *  The channels are a pool: a session takes the first one free, so the next
 *  session to come takes the one the last left, and its name. An order the
 *  agent sends on carries this id in __md_iev__`agent_session, which its
 *  answer echoes: the answer goes to the session that asked, or to nobody.
 ***************************************************************************/
PRIVATE json_int_t requester_session(hgobj gobj, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    hgobj channel = src? gobj_child_by_name(priv->gobj_input_side, gobj_name(src)) : NULL;
    if(!channel) {
        return 0;
    }
    return json_integer_value(gobj_read_user_data(channel, "__session__"));
}

/***************************************************************************
 *  Where an answer that came to the agent goes (ac_command_yuno_answer,
 *  ac_stats_yuno_answer): the requester to send it to, or NULL. NULL with
 *  *for_agent TRUE: the answer is the agent's own; else it goes to nobody
 *  (said here).
 *
 *  Answers come from the __input_side__, where a yuno's channel and any
 *  session's look alike (anybody may send one), and from a link the agent
 *  opened (a C_IEVENT_CLI: the control center's). So:
 *  - `agent_requester` (the operator of a command-agent / stats-agent sent
 *    through a link, cmd_command_agent()) is taken only from a link, and
 *    names only a channel of __input_side__. Any session could send an
 *    answer to `agent` naming the link, and the agent sent it to the
 *    control center with its own identity;
 *  - a `dst_service` names a channel of __input_side__, or a link (an order
 *    the control center cascaded): a requester that is neither is a peer's
 *    doing, a WARNING with a brake (up to 7.30.26 an ERROR "child not found"
 *    per answer, and a service that is no link was sent the answer). An
 *    empty `dst_service` names nobody (up to 7.30.26 an ERROR "name NULL"
 *    with a stack per answer);
 *  - the answer goes back by the hop under the agent's own (popped by the
 *    caller): one with none, or one that cannot be reversed, has no route
 *    back. A session sends one with a single hop to its own channel, and
 *    up to 7.30.26 it was sent on with no route, a WARNING and six ERRORs
 *    per answer;
 *  - `agent_session` (requester_session()) must be the session that holds
 *    the requester's channel now: one that left, its channel taken by the
 *    next session, has its answer dropped as gone.
 ***************************************************************************/
PRIVATE hgobj answer_requester(
    hgobj gobj,
    gobj_event_t event,
    const char *dst_service,
    json_t *kw,     // not owned
    hgobj src,
    BOOL *for_agent
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    *for_agent = FALSE;
    json_t *md_iev = json_object_get(kw, "__md_iev__");
    const char *agent_requester = json_string_value(json_object_get(md_iev, "agent_requester"));
    json_int_t session = json_integer_value(json_object_get(md_iev, "agent_session"));

    hgobj requester;
    const char *requester_name;
    if(strcmp(dst_service, gobj_name(gobj))==0) {
        if(empty_string(agent_requester)) {
            *for_agent = TRUE;
            return NULL;
        }
        if(!gobj_typeof_gclass(src, C_IEVENT_CLI)) {
            log_answer_dropped(gobj, ANSWER_DROP_NOT_FROM_LINK,
                "answer naming a requester of a link, not from a link: dropped",
                event, "requester", agent_requester, kw, src
            );
            return NULL;
        }
        requester_name = agent_requester;
        requester = gobj_child_by_name(priv->gobj_input_side, requester_name);
    } else if(empty_string(dst_service)) {
        requester_name = "";
        requester = NULL;
    } else {
        requester_name = dst_service;
        requester = gobj_child_by_name(priv->gobj_input_side, requester_name);
        if(!requester) {
            /*
             *  Command cascaded from a controlcenter: it arrived via the
             *  outbound "controlcenter" C_IEVENT_CLI service, not an
             *  __input_side__ child. Send EV_SEND_IEV to that C_IEVENT_CLI:
             *  it is the ievent serializer on its own stack (its channel sits
             *  above a raw C_PROT_TCP4H, not a C_IEVENT_SRV), so its
             *  ac_send_iev unwraps and serializes the inner iev
             *  (EV_MT_COMMAND_ANSWER / EV_MT_STATS_ANSWER) up the link --
             *  uniform with the input-side C_CHANNEL path.
             */
            requester = gobj_find_service(requester_name, FALSE);
            if(requester && !gobj_typeof_gclass(requester, C_IEVENT_CLI)) {
                requester = NULL;
            }
        }
    }
    if(!requester) {
        log_answer_dropped(gobj, ANSWER_DROP_NO_REQUESTER,
            "requester of the answer not found: dropped",
            event, "requester", requester_name, kw, src
        );
        return NULL;
    }
    if(!requester_is_listening(gobj, requester, event)) {
        return NULL;
    }
    json_t *jn_back = json_array_get(json_object_get(md_iev, IEVENT_STACK_ID), 0);
    if(!json_is_string(json_object_get(jn_back, "src_yuno")) ||
            !json_is_string(json_object_get(jn_back, "src_role")) ||
            !json_is_string(json_object_get(jn_back, "src_service"))) {
        log_answer_dropped(gobj, ANSWER_DROP_NO_ROUTE_BACK,
            "answer with no route back to its requester: dropped",
            event, "requester", requester_name, kw, src
        );
        return NULL;
    }
    if(session && json_integer_value(gobj_read_user_data(requester, "__session__")) != session) {
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "requester gone before its answer, answer dropped",
            "requester",    "%s", gobj_short_name(requester),
            "event",        "%s", event,
            "detail",       "%s", "its channel is another session's now",
            NULL
        );
        return NULL;
    }

    json_object_del(md_iev, "agent_requester");
    json_object_del(md_iev, "agent_session");
    return requester;
}

/***************************************************************************
 *  A reading of a watch (`agent_watch`) or the answer to a publish-stats
 *  (`agent_publish`) is taken only from the channel of the yuno it names:
 *  the agent asked that yuno. Any session could send one, and the watchers
 *  got its reading, or the yuno was taken as refusing its publication.
 ***************************************************************************/
PRIVATE BOOL answer_is_of_its_yuno(hgobj gobj, gobj_event_t event, json_t *jn_md, json_t *kw)
{
    hgobj channel_gobj = (hgobj)(size_t)kw_get_int(gobj, kw, "__temp__`channel_gobj", 0, 0);
    const char *yuno_id = json_string_value(json_object_get(jn_md, "yuno_id"));
    const char *channel_yuno = channel_gobj?
        json_string_value(gobj_read_user_data(channel_gobj, "__yuno__")) : NULL;
    if(!empty_string(yuno_id) && !empty_string(channel_yuno) && strcmp(yuno_id, channel_yuno)==0) {
        return TRUE;
    }
    log_answer_dropped(gobj, ANSWER_DROP_NOT_FROM_YUNO,
        "answer for the agent, not from the yuno it names: dropped",
        event, "yuno_id", yuno_id? yuno_id : "", kw, NULL
    );
    return FALSE;
}

/***************************************************************************
 *  The yuno of an ack of play / pause: the `__yuno__` of the channel it
 *  came from, or NULL. Only a yuno acks, and only on its channel: any
 *  session can send one (its channel has no `__yuno__`), and so can the
 *  control center's link, which has no channel at all. Up to 7.30.26 the
 *  agent read either as a yuno's, ERRORs with a stack per ack.
 ***************************************************************************/
PRIVATE const char *ack_yuno_id(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    hgobj channel_gobj = (hgobj)(size_t)kw_get_int(gobj, kw, "__temp__`channel_gobj", 0, 0);
    const char *yuno_id = channel_gobj?
        json_string_value(gobj_read_user_data(channel_gobj, "__yuno__")) : NULL;
    if(empty_string(yuno_id)) {
        log_answer_dropped(gobj, ANSWER_DROP_ACK_NOT_FROM_YUNO,
            "ack not from a yuno: dropped",
            event, "yuno_id", "", kw, src
        );
        return NULL;
    }
    return yuno_id;
}

/***************************************************************************
 *  An event of a console (EV_TTY_OPEN, EV_TTY_DATA, EV_TTY_CLOSE) comes
 *  from a console of the agent (C_PTY), which the agent names after it.
 *  The same names are public in C_PTY, so a session can send them too, and
 *  the agent's channels publish them with their own name: up to 7.30.26 an
 *  ERROR "named dict not found" per frame.
 ***************************************************************************/
PRIVATE BOOL tty_event_from_console(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    if(src && gobj_typeof_gclass(src, C_PTY)) {
        return TRUE;
    }
    log_answer_dropped(gobj, ANSWER_DROP_TTY_NOT_FROM_CONSOLE,
        "console event not from a console: dropped",
        event, "src", src? gobj_short_name(src) : "", kw, src
    );
    return FALSE;
}

/***************************************************************************
 *  A request of the agent's own (EV_EDIT_CONFIG, EV_READ_FILE, ...) comes
 *  by its command (edit-config, read-file, ...), from the C_IEVENT_SRV of a
 *  channel or from a link, and goes back to it. The same names are public,
 *  so a session can send one as an event of its own, which the gate of the
 *  agent's channels publishes: the answer went to the gate, which takes no
 *  such event (up to 7.30.26 an ERROR "Event NOT DEFINED in state" with a
 *  stack per frame).
 ***************************************************************************/
PRIVATE BOOL request_from_command(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    if(src && !gobj_typeof_gclass(src, C_IOGATE)) {
        return TRUE;
    }
    log_answer_dropped(gobj, ANSWER_DROP_REQUEST_NOT_BY_COMMAND,
        "request of the agent not by its command: dropped",
        event, "src", src? gobj_short_name(src) : "", kw, src
    );
    return FALSE;
}

/***************************************************************************
 *  An answer that goes nowhere is what a peer sent: one WARNING of each
 *  kind per ANSWER_DROP_LOG_INTERVAL_MS, with how many were dropped since
 *  the last one (a session can send them in a loop)
 ***************************************************************************/
PRIVATE void log_answer_dropped(
    hgobj gobj,
    answer_drop_kind_t kind,
    const char *msg,
    gobj_event_t event,
    const char *name_key,   // what `name` is: "requester", "yuno_id"
    const char *name,       // of the peer
    json_t *kw,     // not owned
    hgobj src       // NULL: the channel of kw
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->answer_drops[kind]++;
    if(priv->t_answer_drop_log[kind] && !test_msectimer(priv->t_answer_drop_log[kind])) {
        return;
    }
    priv->t_answer_drop_log[kind] = start_msectimer(ANSWER_DROP_LOG_INTERVAL_MS);

    hgobj from = (hgobj)(size_t)kw_get_int(gobj, kw, "__temp__`channel_gobj", 0, 0);
    if(!from) {
        from = src;
    }
    char shown[ANSWER_NAME_SHOWN];
    mask_secrets_inline_capped(shown, sizeof(shown), name, strlen(name));
    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PROTOCOL,
        "msg",          "%s", msg,
        "event",        "%s", event,
        name_key,       "%s", shown,
        "channel",      "%s", from? gobj_short_name(from) : "",
        "dropped",      "%ld", (long)priv->answer_drops[kind],
        NULL
    );
    priv->answer_drops[kind] = 0;
}





            /***************************
             *      Actions
             ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_edit_config(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char *resource = "configurations";

    if(!request_from_command(gobj, event, kw, src)) {
        // Warning already logged
        KW_DECREF(kw);
        return 0;
    }

    const char *id = kw_get_str(gobj, kw, "id", 0, 0);
    if(id==0) {
        return gobj_send_event(
            src,
            event,
            msg_iev_build_response(gobj,
                -1,
                json_sprintf("%s: 'id' required", gobj_yuno_role_plus_name()),
                0,
                0,
                kw  // owned
            ),
            gobj
        );
    }
    JSON_INCREF(kw);
    json_t *iter = gobj_list_instances(
        priv->resource,
        resource,
        "",
        kw, // filter
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );
    int found = (int)json_array_size(iter);
    if(found != 1) {
        JSON_DECREF(iter)
        return gobj_send_event(
            src,
            event,
            msg_iev_build_response(gobj,
                -1,
                json_sprintf("%s: %s",
                    gobj_yuno_role_plus_name(),
                    found==0?
                        "Configuration not found":
                        "Too many configurations. Select only one"
                ),
                0,
                0,
                kw  // owned
            ),
            gobj
        );
    }

    /*
     *  Convert result in json
     */
    json_t *jn_data = iter;

    /*
     *  Inform
     */
    json_t *webix = msg_iev_build_response(gobj,
        0,
        0,
        tranger2_list_topic_desc_cols(gobj_read_pointer_attr(priv->resource, "tranger"), resource),
        jn_data, // owned
        kw  // owned
    );

    return gobj_send_event(
        src,
        event,
        webix,
        gobj
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_view_config(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char *resource = "configurations";

    if(!request_from_command(gobj, event, kw, src)) {
        // Warning already logged
        KW_DECREF(kw);
        return 0;
    }

    const char *id = kw_get_str(gobj, kw, "id", 0, 0);
    if(id==0) {
        return gobj_send_event(
            src,
            event,
            msg_iev_build_response(gobj,
                -1,
                json_sprintf("%s: 'id' required", gobj_yuno_role_plus_name()),
                0,
                0,
                kw  // owned
            ),
            gobj
        );
    }
    JSON_INCREF(kw);
    json_t *iter = gobj_list_instances(
        priv->resource,
        resource,
        "",
        kw, // filter
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );
    int found = json_array_size(iter);
    if(found != 1) {
        JSON_DECREF(iter)
        return gobj_send_event(
            src,
            event,
            msg_iev_build_response(gobj,
                -1,
                json_sprintf("%s: %s",
                    gobj_yuno_role_plus_name(),
                    found==0?
                        "Configuration not found":
                        "Too many configurations. Select only one"
                ),
                0,
                0,
                kw  // owned
            ),
            gobj
        );
    }

    /*
     *  Convert result in json
     */
    json_t *jn_data = iter;

    /*
     *  Inform
     */
    json_t *webix = msg_iev_build_response(gobj,
        0,
        0,
        0,
        jn_data, // owned
        kw  // owned
    );

    return gobj_send_event(
        src,
        event,
        webix,
        gobj
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_edit_yuno_config(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char *resource = "yunos";

    if(!request_from_command(gobj, event, kw, src)) {
        // Warning already logged
        KW_DECREF(kw);
        return 0;
    }

    /*------------------------------------------------*
     *      Get the yunos
     *------------------------------------------------*/
    json_t *iter = gobj_list_nodes(
        priv->resource,
        resource,
        json_incref(kw), // filter
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );
    if(json_array_size(iter)==0) {
        JSON_DECREF(iter)
        return gobj_send_event(
            src,
            event,
            msg_iev_build_response(gobj,
                -1,
                json_sprintf("%s: Yuno not found", gobj_yuno_role_plus_name()),
                0,
                0,
                kw  // owned
            ),
            gobj
        );
    }
    if(json_array_size(iter)!=1) {
        JSON_DECREF(iter)
        return gobj_send_event(
            src,
            event,
            msg_iev_build_response(gobj,
                -1,
                json_sprintf("%s: Select only one yuno please", gobj_yuno_role_plus_name()),
                0,
                0,
                kw  // owned
            ),
            gobj
        );
    }

    json_t *yuno = json_array_get(iter, 0);

    /*------------------------------------------*
     *  Found the yuno, now get his config
     *------------------------------------------*/
    resource = "configurations";

    json_t *iter_config_ids = SDATA_GET_ITER(yuno, "config_ids");
    int found = json_array_size(iter_config_ids);
    if(found == 0) {
        JSON_DECREF(iter)
        return gobj_send_event(
            src,
            event,
            msg_iev_build_response(gobj,
                -1,
                json_sprintf("%s: Yuno without configuration", gobj_yuno_role_plus_name()),
                0,
                0,
                kw  // owned
            ),
            gobj
        );
    }
    if(found > 1) {
        JSON_DECREF(iter)
        return gobj_send_event(
            src,
            event,
            msg_iev_build_response(gobj,
                -1,
                json_sprintf("%s: Yuno with too much configurations. Not supported",
                    gobj_yuno_role_plus_name()),
                0,
                0,
                kw  // owned
            ),
            gobj
        );
    }

    /*
     *  Convert result in json
     */
    json_t *jn_data = iter;

    /*
     *  Inform
     */
    json_t *webix = msg_iev_build_response(gobj,
        0,
        0,
        tranger2_list_topic_desc_cols(gobj_read_pointer_attr(priv->resource, "tranger"), resource),
        jn_data, // owned
        kw  // owned
    );

    return gobj_send_event(
        src,
        event,
        webix,
        gobj
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_view_yuno_config(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char *resource = "yunos";

    if(!request_from_command(gobj, event, kw, src)) {
        // Warning already logged
        KW_DECREF(kw);
        return 0;
    }

    /*------------------------------------------------*
     *      Get the yunos
     *------------------------------------------------*/
    json_t *iter = gobj_list_nodes(
        priv->resource,
        resource,
        json_incref(kw), // filter
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );
    if(json_array_size(iter)==0) {
        JSON_DECREF(iter)
        return gobj_send_event(
            src,
            event,
            msg_iev_build_response(gobj,
                -1,
                json_sprintf("%s: Yuno not found", gobj_yuno_role_plus_name()),
                0,
                0,
                kw  // owned
            ),
            gobj
        );
    }
    if(json_array_size(iter)!=1) {
        JSON_DECREF(iter)
        return gobj_send_event(
            src,
            event,
            msg_iev_build_response(gobj,
                -1,
                json_sprintf("%s: Select only one yuno please", gobj_yuno_role_plus_name()),
                0,
                0,
                kw  // owned
            ),
            gobj
        );
    }

    json_t *yuno = json_array_get(iter, 0);

    /*------------------------------------------*
     *  Found the yuno, now get his config
     *------------------------------------------*/
    resource = "configurations";

    json_t *iter_config_ids = SDATA_GET_ITER(yuno, "config_ids");
    int found = json_array_size(iter_config_ids);
    if(found == 0) {
        JSON_DECREF(iter)
        return gobj_send_event(
            src,
            event,
            msg_iev_build_response(gobj,
                -1,
                json_sprintf("%s: Yuno without configuration", gobj_yuno_role_plus_name()),
                0,
                0,
                kw  // owned
            ),
            gobj
        );
    }
    if(found > 1) {
        JSON_DECREF(iter)
        return gobj_send_event(
            src,
            event,
            msg_iev_build_response(gobj,
                -1,
                json_sprintf("%s: Yuno with too much configurations. Not supported",
                    gobj_yuno_role_plus_name()),
                0,
                0,
                kw  // owned
            ),
            gobj
        );
    }

    /*
     *  Convert result in json
     */
    json_t *jn_data = iter;

    /*
     *  Inform
     */
    json_t *webix = msg_iev_build_response(gobj,
        0,
        0,
        tranger2_list_topic_desc_cols(gobj_read_pointer_attr(priv->resource, "tranger"), resource),
        jn_data, // owned
        kw  // owned
    );

    return gobj_send_event(
        src,
        event,
        webix,
        gobj
    );
}

/***************************************************************************
 *  Confine a caller-supplied read path to the yuneta tree (the same roots the
 *  dir-* browse commands expose: yuneta_root_dir() and "/yuneta"). realpath()
 *  canonicalizes "." / ".." and resolves symlinks, so it blocks traversal and
 *  symlink escapes and requires the file to exist. Returns 0 and fills
 *  `resolved` on success, -1 if the path is empty, missing, or escapes the
 *  allowed roots. Closes the arbitrary-file-read surface (e.g. /etc/shadow,
 *  ~/.ssh) while preserving every legitimate read under the yuneta install.
 ***************************************************************************/
PRIVATE BOOL path_is_under(const char *rp, const char *root)
{
    if(empty_string(root)) {
        return FALSE;
    }
    size_t n = strlen(root);
    while(n > 1 && root[n-1] == '/') {
        n--;  // ignore trailing slashes on the root
    }
    if(strncmp(rp, root, n) != 0) {
        return FALSE;
    }
    return rp[n] == '/' || rp[n] == 0;  // exact root or a child, not a sibling prefix
}

PRIVATE int safe_read_path(hgobj gobj, const char *filename, char *resolved, size_t resolved_sz)
{
    if(empty_string(filename)) {
        return -1;
    }
    char rp[PATH_MAX];
    if(realpath(filename, rp) == NULL) {
        return -1;  // missing/unreadable path (also rejects non-existent files)
    }
    if(!path_is_under(rp, yuneta_root_dir()) && !path_is_under(rp, "/yuneta")) {
        return -1;
    }
    /*
     *  The keys of the stores leave the node only wrapped for a public key
     *  (export-store-key): no command answers a file of theirs
     */
    char keys_dir[PATH_MAX];
    const char *store_keys_dir = gobj_read_str_attr(gobj, "store_keys_dir");
    if(!empty_string(store_keys_dir) && realpath(store_keys_dir, keys_dir) &&
            path_is_under(rp, keys_dir)) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_AUTH,
            "msg",          "%s", "Read of a file of the keys of the stores refused",
            "path",         "%s", rp,
            NULL
        );
        return -1;
    }
    if(snprintf(resolved, resolved_sz, "%s", rp) >= (int)resolved_sz) {
        return -1;
    }
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_read_json(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    if(!request_from_command(gobj, event, kw, src)) {
        // Warning already logged
        KW_DECREF(kw);
        return 0;
    }

    const char *filename = kw_get_str(gobj, kw, "filename", 0, 0);
    if(!filename) {
        return gobj_send_event(
            src,
            event,
            msg_iev_build_response(gobj,
                -1,
                json_sprintf("%s: filename required", gobj_yuno_role_plus_name()),
                0,
                0,
                kw  // owned
            ),
            gobj
        );
    }
    char resolved[PATH_MAX];
    if(safe_read_path(gobj, filename, resolved, sizeof(resolved)) < 0) {
        return gobj_send_event(
            src,
            event,
            msg_iev_build_response(gobj,
                -1,
                json_sprintf("%s: File '%s' not found or not allowed",
                    gobj_yuno_role_plus_name(), filename),
                0,
                0,
                kw  // owned
            ),
            gobj
        );
    }
    char why[256];
    size_t readed = 0;
    char *s = read_file_content(gobj, resolved, &readed, why, sizeof(why));
    if(!s || readed == 0) {
        json_t *jn_comment = json_sprintf("%s: cannot read '%s': %s",
            gobj_yuno_role_plus_name(), filename, s? "it is empty" : why);
        GBMEM_FREE(s);
        return gobj_send_event(
            src,
            event,
            msg_iev_build_response(gobj,
                -1,
                jn_comment,
                0,
                0,
                kw  // owned
            ),
            gobj
        );
    }

    const char *p = strrchr(filename, '/');
    if(!p) {
        p = filename;
    } else {
        p++;
    }
    json_error_t jn_error;
    json_t *jn_s = json_loadb(s, (size_t)readed, JSON_DECODE_ANY, &jn_error);
    if(!jn_s) {
        // The operator's file, not ours: where it breaks, never its content
        char error[JSON_ERROR_TEXT_LENGTH];
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "File is not json",
            "filename",     "%s", filename,
            "error",        "%s", json_error_for_log(&jn_error, error, sizeof(error)),
            "line",         "%d", jn_error.line,
            "position",     "%d", jn_error.position,
            NULL
        );
    }
    json_t *jn_data = json_pack("{s:s, s:o}",
        "name", p,
        "zcontent", jn_s?jn_s:json_string("Invalid json in filename")
    );
    gbmem_free(s);

    /*
     *  Inform
     */
    return gobj_send_event(
        src,
        event,
        msg_iev_build_response(gobj,
            0,
            0,
            0,
            jn_data, // owned
            kw  // owned
        ),
        gobj
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_read_file(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    if(!request_from_command(gobj, event, kw, src)) {
        // Warning already logged
        KW_DECREF(kw);
        return 0;
    }

    const char *filename = kw_get_str(gobj, kw, "filename", 0, 0);
    if(!filename) {
        return gobj_send_event(
            src,
            event,
            msg_iev_build_response(gobj,
                -1,
                json_sprintf("%s: filename required", gobj_yuno_role_plus_name()),
                0,
                0,
                kw  // owned
            ),
            gobj
        );
    }
    char resolved[PATH_MAX];
    if(safe_read_path(gobj, filename, resolved, sizeof(resolved)) < 0) {
        return gobj_send_event(
            src,
            event,
            msg_iev_build_response(gobj,
                -1,
                json_sprintf("%s: File '%s' not found or not allowed",
                    gobj_yuno_role_plus_name(), filename),
                0,
                0,
                kw  // owned
            ),
            gobj
        );
    }

    char why[256];
    size_t readed = 0;
    char *s = read_file_content(gobj, resolved, &readed, why, sizeof(why));
    if(!s) {
        return gobj_send_event(
            src,
            event,
            msg_iev_build_response(gobj,
                -1,
                json_sprintf("%s: cannot read '%s': %s",
                    gobj_yuno_role_plus_name(), filename, why),
                0,
                0,
                kw  // owned
            ),
            gobj
        );
    }

    const char *p = strrchr(filename, '/');
    if(!p) {
        p = filename;
    } else {
        p++;
    }
    json_t *jn_s = json_string(s);
    json_t *jn_data = json_pack("{s:s, s:o}",
        "name", p,
        "zcontent", jn_s?jn_s:json_string("Invalid content in filename")
    );
    gbmem_free(s);

    /*
     *  Inform
     */
    return gobj_send_event(
        src,
        event,
        msg_iev_build_response(gobj,
            0,
            0,
            0,
            jn_data, // owned
            kw  // owned
        ),
        gobj
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_read_binary_file(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    if(!request_from_command(gobj, event, kw, src)) {
        // Warning already logged
        KW_DECREF(kw);
        return 0;
    }

    const char *filename = kw_get_str(gobj, kw, "filename", 0, 0);
    if(!filename) {
        return gobj_send_event(
            src,
            event,
            msg_iev_build_response(gobj,
                -200,
                json_sprintf("%s: filename required", gobj_yuno_role_plus_name()),
                0,
                0,
                kw  // owned
            ),
            gobj
        );
    }
    char resolved[PATH_MAX];
    if(safe_read_path(gobj, filename, resolved, sizeof(resolved)) < 0) {
        return gobj_send_event(
            src,
            event,
            msg_iev_build_response(gobj,
                -201,
                json_sprintf("%s: File '%s' not found or not allowed",
                    gobj_yuno_role_plus_name(), filename),
                0,
                0,
                kw  // owned
            ),
            gobj
        );
    }
    /*
     *  O_NONBLOCK: a FIFO with no writer opens at once instead of holding
     *  the agent, and only a regular file is read (a FIFO, a socket or a
     *  device never ends, or has no size)
     */
    int fp = open(resolved, O_RDONLY|O_NONBLOCK|O_CLOEXEC);
    struct stat st;
    const char *why = NULL;
    if(fp < 0 || fstat(fp, &st) < 0) {
        why = strerror(errno);
    } else if(!S_ISREG(st.st_mode)) {
        why = "not a regular file";
    }
    if(why) {
        if(fp >= 0) {
            close(fp);
        }
        return gobj_send_event(
            src,
            event,
            msg_iev_build_response(gobj,
                -202,
                json_sprintf("%s: Cannot open '%s', %s",
                    gobj_yuno_role_plus_name(), filename, why),
                0,
                0,
                kw  // owned
            ),
            gobj
        );
    }
    size_t max_size = gbmem_get_maximum_block();
    uint64_t size = (uint64_t)st.st_size;
    if(size > max_size) {
        close(fp);
        return gobj_send_event(
            src,
            event,
            msg_iev_build_response(gobj,
                -205,
                json_sprintf("%s: File '%s' too large. Maximum supported size is %zu",
                    gobj_yuno_role_plus_name(),
                    filename,
                    max_size
                ),
                0,
                0,
                kw  // owned
            ),
            gobj
        );
    }

    char *s = gbmem_malloc(size);
    if(!s) {
        close(fp);
        return gobj_send_event(
            src,
            event,
            msg_iev_build_response(gobj,
                -203,
                json_sprintf("%s: No memory", gobj_yuno_role_plus_name()),
                0,
                0,
                kw  // owned
            ),
            gobj
        );
    }

    int readed = read(fp, s, size);
    if(readed!=size) {
        int err = errno;
        close(fp);
        gbmem_free(s);
        return gobj_send_event(
            src,
            event,
            msg_iev_build_response(gobj,
                -204,
                json_sprintf("%s: Error with file '%s': %s",
                    gobj_yuno_role_plus_name(), filename, strerror(err)),
                0,
                0,
                kw  // owned
            ),
            gobj
        );
    }
    close(fp);

    const char *p = strrchr(filename, '/');
    if(!p) {
        p = filename;
    } else {
        p++;
    }

    gbuffer_t *gbuf_base64 = gbuffer_binary_to_base64(s, size);

    json_t *jn_s = json_string(gbuffer_cur_rd_pointer(gbuf_base64));
    json_t *jn_data = json_pack("{s:s, s:o}",
        "name", p,
        "content64", jn_s?jn_s:json_string("Invalid content64")
    );
    gbmem_free(s);
    gbuffer_decref(gbuf_base64);

    /*
     *  Inform
     */
    return gobj_send_event(
        src,
        event,
        msg_iev_build_response(gobj,
            0,
            0,
            0,
            jn_data, // owned
            kw  // owned
        ),
        gobj
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_read_running_keys(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char *resource = "yunos";

    if(!request_from_command(gobj, event, kw, src)) {
        // Warning already logged
        KW_DECREF(kw);
        return 0;
    }

    /*------------------------------------------------*
     *      Get the yunos
     *------------------------------------------------*/
    json_t *iter = gobj_list_nodes(
        priv->resource,
        resource,
        json_incref(kw), // filter
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );
    if(json_array_size(iter)==0) {
        JSON_DECREF(iter)
        return gobj_send_event(
            src,
            EV_READ_FILE,
            msg_iev_build_response(gobj,
                -1,
                json_sprintf("%s: Yuno not found", gobj_yuno_role_plus_name()),
                0,
                0,
                kw  // owned
            ),
            gobj
        );
    }
    if(json_array_size(iter)!=1) {
        JSON_DECREF(iter)
        return gobj_send_event(
            src,
            EV_READ_FILE,
            msg_iev_build_response(gobj,
                -1,
                json_sprintf("%s: Select only one yuno please", gobj_yuno_role_plus_name()),
                0,
                0,
                kw  // owned
            ),
            gobj
        );
    }

    json_t *yuno = json_array_get(iter, 0);

    /*------------------------------------------------*
     *  Walk over yunos iter
     *------------------------------------------------*/
    char bfbinary[PATH_MAX];
    bfbinary[0] = '\0';
    gbuffer_t *gbuf_sh = gbuffer_create(4*1024, 32*1024);
    if(!build_yuno_running_script(gobj, gbuf_sh, yuno, bfbinary, sizeof(bfbinary), TRUE)) {
        // Error already logged
        gbuffer_decref(gbuf_sh);
        JSON_DECREF(iter)
        return gobj_send_event(
            src,
            EV_READ_FILE,
            msg_iev_build_response(gobj,
                -1,
                json_sprintf("%s: build_yuno_running_script() FAILED",
                    gobj_yuno_role_plus_name()),
                0,
                0,
                kw  // owned
            ),
            gobj
        );
    }
    char *s = gbuffer_cur_rd_pointer(gbuf_sh);
    if(!s) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "running script is empty",
            NULL
        );
        gbuffer_decref(gbuf_sh);
        JSON_DECREF(iter)
        return gobj_send_event(
            src,
            EV_READ_FILE,
            msg_iev_build_response(gobj,
                -1,
                json_sprintf("%s: running script is empty", gobj_yuno_role_plus_name()),
                0,
                0,
                kw  // owned
            ),
            gobj
        );
    }

    char temp[4*1024];
    snprintf(temp, sizeof(temp), "--config-file=\"%s\"", s);
    json_t *jn_s = json_string(temp);
    json_t *jn_data = json_pack("{s:s, s:o}",
        "name", "running-keys2",
        "zcontent", jn_s?jn_s:json_string("Invalid content in filename")
    );
    gbuffer_decref(gbuf_sh);
    JSON_DECREF(iter)

    /*
     *  Inform
     */
    return gobj_send_event(
        src,
        EV_READ_FILE,
        msg_iev_build_response(gobj,
            0,
            0,
            0,
            jn_data, // owned
            kw  // owned
        ),
        gobj
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_read_running_bin(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char *resource = "yunos";

    if(!request_from_command(gobj, event, kw, src)) {
        // Warning already logged
        KW_DECREF(kw);
        return 0;
    }

    /*------------------------------------------------*
     *      Get the yunos
     *------------------------------------------------*/
    json_t *iter = gobj_list_nodes(
        priv->resource,
        resource,
        json_incref(kw), // filter
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );
    if(json_array_size(iter)==0) {
        JSON_DECREF(iter)
        return gobj_send_event(
            src,
            EV_READ_FILE,
            msg_iev_build_response(gobj,
                -1,
                json_sprintf("%s: Yuno not found", gobj_yuno_role_plus_name()),
                0,
                0,
                kw  // owned
            ),
            gobj
        );
    }
    if(json_array_size(iter)!=1) {
        JSON_DECREF(iter)
        return gobj_send_event(
            src,
            EV_READ_FILE,
            msg_iev_build_response(gobj,
                -1,
                json_sprintf("%s: Select only one yuno please", gobj_yuno_role_plus_name()),
                0,
                0,
                kw  // owned
            ),
            gobj
        );
    }

    json_t *yuno = json_array_get(iter, 0);

    /*------------------------------------------------*
     *  Walk over yunos iter
     *------------------------------------------------*/
    char bfbinary[PATH_MAX];
    bfbinary[0] = '\0';
    gbuffer_t *gbuf_sh = gbuffer_create(4*1024, 32*1024);
    if(!build_yuno_running_script(gobj, gbuf_sh, yuno, bfbinary, sizeof(bfbinary), FALSE)) {
        // Error already logged
        gbuffer_decref(gbuf_sh);
        JSON_DECREF(iter)
        return gobj_send_event(
            src,
            EV_READ_FILE,
            msg_iev_build_response(gobj,
                -1,
                json_sprintf("%s: build_yuno_running_script() FAILED",
                    gobj_yuno_role_plus_name()),
                0,
                0,
                kw  // owned
            ),
            gobj
        );
    }

    json_t *jn_s = json_string(bfbinary);
    json_t *jn_data = json_pack("{s:s, s:o}",
        "name", "running-bin",
        "zcontent", jn_s?jn_s:json_string("Invalid content in filename")
    );
    gbuffer_decref(gbuf_sh);
    JSON_DECREF(iter)

    /*
     *  Inform
     */
    return gobj_send_event(
        src,
        EV_READ_FILE,
        msg_iev_build_response(gobj,
            0,
            0,
            0,
            jn_data, // owned
            kw  // owned
        ),
        gobj
    );
}

/***************************************************************************
 *  A text of the status of a yuno, "" when it is no text. Of the peer: capped
 ***************************************************************************/
PRIVATE json_t *status_text(json_t *kw, const char *key)
{
    const char *text = json_string_value(json_object_get(kw, key));
    if(!text) {
        text = "";
    }
    size_t len = strnlen(text, YUNO_STATUS_TEXT_MAX);
    while(len > 0 && text[len] != 0 && ((unsigned char)text[len] & 0xC0) == 0x80) {
        len--;      // not in the middle of a UTF-8 character
    }
    return json_stringn(text, len);
}

/***************************************************************************
 *  A yuno says its status, when it changed: busy, degraded
 ***************************************************************************/
PRIVATE int ac_yuno_status(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(src == gobj_yuno()) {
        // The agent's own yuno: it has no link to an agent
        alerts_from_status(gobj, "", gobj_yuno_role_plus_name(), kw);
        KW_DECREF(kw)
        return 0;
    }

    hgobj channel_gobj = (hgobj)(size_t)kw_get_int(gobj, kw, "__temp__`channel_gobj", 0, 0);
    json_t *jn_yuno_id = channel_gobj? gobj_read_user_data(channel_gobj, "__yuno__") : NULL;
    if(json_is_string(jn_yuno_id) && empty_string(json_string_value(jn_yuno_id))) {
        // The yuno of this channel was stopped by the agent (kill_running_yuno()) and is ending
        KW_DECREF(kw)
        return 0;
    }
    const char *yuno_id = ack_yuno_id(gobj, event, kw, src);
    if(!yuno_id) {
        KW_DECREF(kw)
        return 0;   // Error already logged
    }

    BOOL degraded = strcmp(
        json_string_value(json_object_get(kw, "health"))?
            json_string_value(json_object_get(kw, "health")) : "",
        "degraded"
    )==0;
    json_t *jn_status = json_pack(
        "{s:b, s:o, s:o, s:I, s:s, s:o, s:o, s:I, s:o}",
        "busy", json_is_true(json_object_get(kw, "busy"))? 1:0,
        "busy_why", status_text(kw, "busy_why"),
        "busy_detail", status_text(kw, "busy_detail"),
        "busy_since", json_integer_value(json_object_get(kw, "busy_since")),
        "health", degraded? "degraded" : "ok",
        "health_why", status_text(kw, "health_why"),
        "health_detail", status_text(kw, "health_detail"),
        "health_since", json_integer_value(json_object_get(kw, "health_since")),
        "alerts", status_alerts(kw)
    );
    json_object_set_new(priv->yunos_status, yuno_id, jn_status);
    keep_min_sdk(gobj, yuno_id, json_string_value(json_object_get(kw, "min_sdk_version")));

    if(json_object_get(priv->stopped_yunos, yuno_id)) {
        KW_DECREF(kw)
        return 0;   // kill_yuno() ended its alerts: what it says while it stops starts none
    }

    json_t *yuno = gobj_get_node(
        priv->resource,
        "yunos",
        json_pack("{s:s}", "id", yuno_id),
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        gobj
    );
    if(yuno) {
        char name[NAME_MAX];
        build_role_plus_name(gobj, name, sizeof(name), yuno);
        alerts_from_status(gobj, yuno_id, name, jn_status);
        JSON_DECREF(yuno)
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Este mensaje llega directamente del channel superior (ievent_srv)
 ***************************************************************************/
PRIVATE int ac_play_yuno_ack(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*
     *  Saco al originante por el user_data del canal.
     *  HACK aquí nos viene directamente el evento del canal,
     *  sin pasar por C_IOGATE (spiderden), y por lo tanto sin "_channel_gobj"
     *  porque el iev_srv no eleva ON_MESSAGE como los gossamer a spiderden,
     *  se lo queda, y procesa el inter-evento.
     *  Los mensajes ON_OPEN y ON_CLOSE del iogate:route nos llegan porque estamos
     *  suscritos a all ellos.
     */
    const char *__yuno__ = ack_yuno_id(gobj, event, kw, src);
    if(!__yuno__) {
        // Error already logged
        KW_DECREF(kw);
        return 0;
    }
    json_t *yuno = gobj_get_node(
        priv->resource,
        "yunos",
        json_pack("{s:s}", "id", __yuno__),
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        src
    );
    if(!yuno) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "hs_yuno NULL",
            NULL
        );
        KW_DECREF(kw);
        return 0;
    }

    int action_return = kw_get_int(gobj, kw, "result", -1, 0);
    if(action_return == 0) {
        json_object_set_new(yuno, "yuno_playing", json_true());
        retry_alerts_email(gobj, yuno);

        // volatil: memory only -- saved, a lifecycle write would put this release over a newer one
        json_decref(
            gobj_update_node(
                priv->resource,
                "yunos",
                yuno,
                json_pack("{s:b}", "volatil", 1),
                src
            )
        );

        gobj_publish_event(
            gobj,
            event,
            kw // own kw
        );
    } else {
        json_object_set_new(yuno, "yuno_playing", json_false());

        // Volatil if you don't want historic data
        json_decref(
            gobj_update_node(
                priv->resource,
                "yunos",
                yuno,
                json_pack("{s:b}", "volatil", 1),
                src
            )
        );

        /*
         *  Not published: the counter of play-yuno counts every ACK as a
         *  yuno played, so its requester gets the failure by timeout.
         */
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SERVICE,
            "msg",          "%s", "The yuno refused to play",
            "yuno_id",      "%s", __yuno__,
            "result",       "%d", action_return,
            "comment",      "%s", kw_get_str(gobj, kw, "comment", "", 0),
            NULL
        );
        KW_DECREF(kw);
    }
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_pause_yuno_ack(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *__yuno__ = ack_yuno_id(gobj, event, kw, src);
    if(!__yuno__) {
        // Error already logged
        KW_DECREF(kw);
        return 0;
    }

    int action_return = kw_get_int(gobj, kw, "result", -1, 0);
    if(action_return == 0) {
        json_t *yuno = gobj_get_node(
            priv->resource,
            "yunos",
            json_pack("{s:s}", "id", __yuno__),
            json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
            src
        );
        if(!yuno) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "hs_yuno NULL",
                NULL
            );
            KW_DECREF(kw);
            return 0;
        }
        json_object_set_new(yuno, "yuno_playing", json_false());
        // volatil: memory only -- saved, a lifecycle write would put this release over a newer one
        json_decref(
            gobj_update_node(
                priv->resource,
                "yunos",
                yuno,
                json_pack("{s:b}", "volatil", 1),
                src
            )
        );

        gobj_publish_event(
            gobj,
            event,
            kw // own kw
        );
    } else {
        /*
         *  Not published: the counter of pause-yuno counts every ACK as a
         *  yuno paused, so its requester gets the failure by timeout.
         */
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SERVICE,
            "msg",          "%s", "The yuno refused to pause",
            "yuno_id",      "%s", __yuno__,
            "result",       "%d", action_return,
            "comment",      "%s", kw_get_str(gobj, kw, "comment", "", 0),
            NULL
        );
        KW_DECREF(kw);
    }
    return 0;
}

/***************************************************************************
 *  HACK intermediate node
 ***************************************************************************/
PRIVATE int ac_stats_yuno_answer(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    json_t *jn_ievent_id = msg_iev_pop_stack(gobj, kw, IEVENT_STACK_ID);

    const char *dst_service = kw_get_str(gobj, jn_ievent_id, "dst_service", "", 0);
    BOOL for_agent;
    hgobj gobj_requester = answer_requester(gobj, event, dst_service, kw, src, &for_agent);
    JSON_DECREF(jn_ievent_id);
    if(for_agent) {
        /*
         *  Stats asked by the agent itself: a reading of a watch-yuno-stats
         *  goes to its requesters, anything else has nowhere to go.
         */
        json_t *jn_watch_md = kw_get_dict(gobj, kw, "__md_iev__`agent_watch", 0, 0);
        if(jn_watch_md && answer_is_of_its_yuno(gobj, event, jn_watch_md, kw)) {
            watch_answer(gobj, jn_watch_md, kw);
        }
        KW_DECREF(kw);
        return 0;
    }
    if(!gobj_requester) {
        // Error already logged
        KW_DECREF(kw);
        return 0;
    }

    KW_INCREF(kw);
    json_t *kw_redirect = msg_iev_set_back_metadata(gobj, kw, kw, TRUE);

    json_t *iev = iev_create(
        gobj,
        event,
        kw_redirect    // owned
    );

    return gobj_send_event(
        gobj_requester,
        EV_SEND_IEV,
        iev,
        gobj
    );
}

/***************************************************************************
 *  HACK intermediate node
 ***************************************************************************/
PRIVATE int ac_command_yuno_answer(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    json_t *jn_ievent_id = msg_iev_pop_stack(gobj, kw, IEVENT_STACK_ID);

    const char *dst_service = kw_get_str(gobj, jn_ievent_id, "dst_service", "", 0);
    BOOL for_agent;
    hgobj gobj_requester = answer_requester(gobj, event, dst_service, kw, src, &for_agent);
    JSON_DECREF(jn_ievent_id);
    if(for_agent) {
        /*
         *  Command requested by the agent itself: nothing to forward. The
         *  answer to a publish-stats says whether the yuno publishes, the
         *  one to the send-email of the alerts whether it is queued; any
         *  other that failed (a trace-on-yuno) is said.
         */
        json_t *jn_publish_md = kw_get_dict(gobj, kw, "__md_iev__`agent_publish", 0, 0);
        json_t *jn_alerts_md = kw_get_dict(gobj, kw, "__md_iev__`agent_alerts_email", 0, 0);
        if(jn_publish_md) {
            if(answer_is_of_its_yuno(gobj, event, jn_publish_md, kw)) {
                publication_answer(gobj, jn_publish_md, kw);
            }
        } else if(jn_alerts_md) {
            if(answer_is_of_its_yuno(gobj, event, jn_alerts_md, kw)) {
                alerts_email_answer(gobj,
                    kw_get_str(gobj, jn_alerts_md, "yuno_id", "", KW_REQUIRED),
                    kw_get_int(gobj, kw, "result", -1, KW_WILD_NUMBER) >= 0,
                    kw_get_str(gobj, kw, "comment", "", 0)
                );
            }
        } else if(kw_get_int(gobj, kw, "result", 0, KW_WILD_NUMBER) < 0) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_OPERATIONAL,
                "msg",          "%s", "a command of the agent to a yuno failed",
                "comment",      "%s", kw_get_str(gobj, kw, "comment", "", 0),
                NULL
            );
        }
        KW_DECREF(kw);
        return 0;
    }
    if(!gobj_requester) {
        // Error already logged
        KW_DECREF(kw);
        return 0;
    }

    KW_INCREF(kw);
    json_t *kw_redirect = msg_iev_set_back_metadata(gobj, kw, kw, TRUE);

    json_t *iev = iev_create(
        gobj,
        event,
        kw_redirect    // owned
    );

    return gobj_send_event(
        gobj_requester,
        EV_SEND_IEV,
        iev,
        gobj
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_on_open(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*
     *  The id of this session of the channel (requester_session())
     */
    hgobj session_channel = (hgobj)(size_t)kw_get_int(gobj, kw, "__temp__`channel_gobj", 0, 0);
    if(session_channel) {
        gobj_write_user_data(session_channel, "__session__", json_integer(++priv->channel_sessions));
    }

    const char *client_yuno_role = kw_get_str(gobj, kw, "client_yuno_role", "", 0);
    if(strcasecmp(client_yuno_role, "yuneta_cli")==0 ||
        strcasecmp(client_yuno_role, "yuneta_agent")==0 ||
        strcasecmp(client_yuno_role, "ycli")==0 ||
        strcasecmp(client_yuno_role, "ybatch")==0 ||
        strcasecmp(client_yuno_role, "ystats")==0 ||
        strcasecmp(client_yuno_role, "ycommand")==0 ||
        strcasecmp(client_yuno_role, "ytests")==0 ||
        strcasecmp(client_yuno_role, "gui_agent")==0 ||
        strcasecmp(client_yuno_role, "gui_treedb")==0
    ) {
        // let it.

        KW_DECREF(kw);
        return 0;
    }

    const char *yuno_id = kw_get_str(gobj, kw, "identity_card`yuno_id", 0, KW_REQUIRED);
    pid_t pid = (pid_t)kw_get_int(gobj, kw, "identity_card`pid", 0, KW_REQUIRED);
    pid_t watcher_pid = (pid_t)kw_get_int(gobj, kw, "identity_card`watcher_pid", 0, 0);
    BOOL playing = kw_get_bool(gobj, kw, "identity_card`playing", 0, KW_REQUIRED);
    const char *realm_id = kw_get_str(gobj, kw, "identity_card`realm_id", "", KW_REQUIRED);
    const char *yuno_role = kw_get_str(gobj, kw, "identity_card`yuno_role", "", KW_REQUIRED);
    const char *yuno_name = kw_get_str(gobj, kw, "identity_card`yuno_name", "", KW_REQUIRED);
    const char *yuno_release = kw_get_str(gobj, kw, "identity_card`yuno_release", "", KW_REQUIRED);
    const char *yuno_startdate= kw_get_str(gobj, kw, "identity_card`yuno_startdate", "", KW_REQUIRED);
    hgobj channel_gobj = (hgobj)(size_t)kw_get_int(gobj, kw, "__temp__`channel_gobj", 0, KW_REQUIRED);

    json_t *kw_find = json_pack("{s:s, s:s, s:s, s:b, s:s, s:s}",
        "yuno_role", yuno_role,
        "yuno_name", yuno_name,
        "yuno_release", yuno_release,
        "yuno_disabled", 0,
        "id", yuno_id,
        "realm_id", realm_id
    );

    json_t *iter_yunos = gobj_list_nodes(
        priv->resource,
        "yunos",
        kw_find, // filter
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        channel_gobj
    );


    int found = (int)json_array_size(iter_yunos);
    if(found==0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "yuno NOT FOUND",
            "yuno_id",      "%s", yuno_id,
            NULL
        );
        json_t *yuno_of_id = gobj_get_node(
            priv->resource,
            "yunos",
            json_pack("{s:s}", "id", yuno_id?yuno_id:""),
            json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
            channel_gobj
        );
        kill_refused_card_pid(gobj, yuno_of_id, yuno_id, pid);
        JSON_DECREF(yuno_of_id);
        JSON_DECREF(iter_yunos);
        KW_DECREF(kw);
        return -1;
    }

    json_t *yuno = json_array_get(iter_yunos, 0);

    /*
     *  Check if it's already live.
     */
    pid_t _pid = SDATA_GET_INT(yuno, "yuno_pid");
    if(_pid && getpgid(_pid) >= 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "yuno ALREADY living, killing new yuno",
            "yuno_id",      "%s", yuno_id,
            "current pid",  "%d", (int)_pid,
            "new pid",      "%d", (int)pid,
            "yuno_role",    "%s", yuno_role,
            "yuno_name",    "%s", yuno_name,
            "yuno_release", "%s", yuno_release,
            NULL
        );
        kill_refused_card_pid(gobj, yuno, yuno_id, pid);
        KW_DECREF(kw);
        JSON_DECREF(iter_yunos);
        return -1;
    }

    if(strcmp(yuno_role, SDATA_GET_STR(yuno, "yuno_role"))!=0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "yuno_role not match",
            "yuno_role registered", "%s", SDATA_GET_STR(yuno, "yuno_role"),
            "yuno_role incoming",   "%s", yuno_role,
            "yuno_id",      "%s", yuno_id,
            "current pid",  "%d", (int)_pid,
            "new pid",      "%d", (int)pid,
            NULL
        );
        kill_refused_card_pid(gobj, yuno, yuno_id, pid);
        KW_DECREF(kw);
        JSON_DECREF(iter_yunos);
        return -1;
    }
    if(strcmp(yuno_name, SDATA_GET_STR(yuno, "yuno_name"))!=0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "yuno_name not match",
            "yuno_name registered", "%s", SDATA_GET_STR(yuno, "yuno_name"),
            "yuno_name incoming",   "%s", yuno_name,
            "yuno_role",    "%s", yuno_role,
            "yuno_id",      "%s", yuno_id,
            "current pid",  "%d", (int)_pid,
            "new pid",      "%d", (int)pid,
            NULL
        );
        kill_refused_card_pid(gobj, yuno, yuno_id, pid);
        KW_DECREF(kw);
        JSON_DECREF(iter_yunos);
        return -1;
    }
    if(strcmp(yuno_release, SDATA_GET_STR(yuno, "yuno_release"))!=0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "yuno_release not match",
            "yuno_release registered", "%s", SDATA_GET_STR(yuno, "yuno_release"),
            "yuno_release incoming","%s", yuno_release,
            "yuno_role",    "%s", yuno_role,
            "yuno_name",    "%s", yuno_name,
            "yuno_id",      "%s", yuno_id,
            "current pid",  "%d", (int)_pid,
            "new pid",      "%d", (int)pid,
            NULL
        );
        kill_refused_card_pid(gobj, yuno, yuno_id, pid);
        KW_DECREF(kw);
        JSON_DECREF(iter_yunos);
        return -1;
    }
    if(strcmp(realm_id, SDATA_GET_STR(yuno, "realm_id`0"))!=0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "realm_id not match",
            "realm_id registered", "%s", SDATA_GET_STR(yuno, "realm_id`0"),
            "realm_id incoming","%s", realm_id,
            "yuno_role",    "%s", yuno_role,
            "yuno_name",    "%s", yuno_name,
            "yuno_id",      "%s", yuno_id,
            "current pid",  "%d", (int)_pid,
            "new pid",      "%d", (int)pid,
            NULL
        );
        kill_refused_card_pid(gobj, yuno, yuno_id, pid);
        KW_DECREF(kw);
        JSON_DECREF(iter_yunos);
        return -1;
    }

    /*
     *  It's open: yuno_running below is now the authoritative mark.
     */
    json_object_del(priv->yunos_status, yuno_id);   // it says its own after this open
    json_object_del(priv->stopped_yunos, yuno_id);
    yuno_is_down(gobj, yuno, FALSE);
    BOOL launched_by_agent = json_object_get(priv->launching_yunos, yuno_id)? TRUE : FALSE;
    json_object_del(priv->launching_yunos, yuno_id);

    json_object_set_new(yuno, "yuno_startdate", json_string(yuno_startdate));
    json_object_set_new(yuno, "yuno_running", json_true());
    json_object_set_new(yuno, "yuno_playing", playing?json_true():json_false());
    if(playing) {
        retry_alerts_email(gobj, yuno);
    }
    /*
     *  The pids of the card are the peer's word, and kill-yuno signals them:
     *  only a process of this yuno is recorded (up to 7.30.17 any pid was,
     *  and -1 made the next kill-yuno signal every process of the user)
     */
    json_t *jn_yuno_pids = find_living_yuno_pids(gobj, yuno);  // NULL: logged
    pid_t pid_recorded = is_yuno_process(jn_yuno_pids, pid)? pid : 0;
    pid_t watcher_pid_recorded = is_yuno_process(jn_yuno_pids, watcher_pid)? watcher_pid : 0;
    JSON_DECREF(jn_yuno_pids)
    if(pid_recorded != pid || watcher_pid_recorded != watcher_pid) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", "identity card accepted: its pid is not a process of that yuno, not recorded",
            "yuno_id",      "%s", yuno_id,
            "pid",          "%d", (int)pid,
            "watcher_pid",  "%d", (int)watcher_pid,
            NULL
        );
    }
    json_object_set_new(yuno, "yuno_pid", json_integer(pid_recorded));
    json_object_set_new(yuno, "watcher_pid", json_integer(watcher_pid_recorded));

    json_object_set_new(yuno, "_channel_gobj", json_integer((json_int_t)(uintptr_t)channel_gobj));
    if(channel_gobj) {
        gobj_write_user_data(
            channel_gobj,
            "__yuno__",
            json_string(SDATA_GET_ID(yuno))
        );
    } else {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "channel_gobj NULL",
            NULL
        );
    }

    /*
     *  The requester of the run-yuno that launched it, kept for the answer
     *  of its play: taken out at this open, whatever comes next
     */
    json_t *run_md_iev = take_run_requester(
        gobj,
        yuno,
        kw_get_int(gobj, kw, "identity_card`launch_id", 0, 0),
        !playing && SDATA_GET_BOOL(yuno, "must_play")
    );

    // volatil: memory only -- saved, a lifecycle write would put this release over a newer one
    json_decref(
        gobj_update_node(
            priv->resource,
            "yunos",
            json_incref(yuno),
            json_pack("{s:b}", "volatil", 1),
            src
        )
    );

    note_yuno_open(
        gobj,
        yuno_id,
        pid,
        kw_get_int(gobj, kw, "identity_card`launch_id", 0, 0),
        launched_by_agent,
        yuno_release,
        yuno_startdate
    );

    gobj_log_debug(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_STARTUP,
        "msg",          "%s", "yuno up",
        "yuno_id",      "%s", yuno_id,
        "pid",          "%d", (int)pid,
        "yuno_role",    "%s", yuno_role,
        "yuno_name",    "%s", yuno_name?yuno_name:"",
        "yuno_release", "%s", yuno_release?yuno_release:"",
        NULL
    );

    /*---------------*
     *  Check play
     *---------------*/
    if(!playing) {
        /*
         *  run-yuno play=0 launched this process and asked us NOT to auto-play it.
         *  Honour it once and consume the transient marker; a watcher crash relaunch
         *  reuses the same launch_id but the marker is already gone, so must_play
         *  reconciliation stays intact for it.
         */
        BOOL skip_auto_play = FALSE;
        json_int_t launch_id = kw_get_int(gobj, kw, "identity_card`launch_id", 0, 0);
        if(launch_id) {
            char s_launch_id[32];
            snprintf(s_launch_id, sizeof(s_launch_id), "%lld", (long long)launch_id);
            if(kw_has_key(priv->no_play_launches, s_launch_id)) {
                skip_auto_play = TRUE;
                json_object_del(priv->no_play_launches, s_launch_id);
            }
        }

        BOOL must_play = SDATA_GET_BOOL(yuno, "must_play");
        if(must_play && !skip_auto_play) {
            json_t *kw_play = json_pack("{s:s, s:s}",
                "realm_id", realm_id,
                "id", yuno_id
            );

            // The requester of the run-yuno of this launch: the ACK of this play goes back to it
            if(run_md_iev) {
                json_object_set_new(kw_play, "__md_iev__", run_md_iev);
                run_md_iev = NULL;
            }
            cmd_play_yuno(gobj, "play-yuno", kw_play, gobj);
        }
        // volatil: memory only -- saved, a lifecycle write would put this release over a newer one

        json_decref(
            gobj_update_node(
                priv->resource,
                "yunos",
                json_incref(yuno),
                json_pack("{s:b}", "volatil", 1),
                src
            )
        );
    }

    JSON_DECREF(run_md_iev);
    JSON_DECREF(iter_yunos);
    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_on_close(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(gobj_is_shutdowning()) {
        KW_DECREF(kw);
        return 0;
    }
    hgobj channel_gobj = (hgobj)(size_t)kw_get_int(gobj, kw, "__temp__`channel_gobj", 0, KW_REQUIRED);
    if(!channel_gobj) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "channel_gobj NULL",
            NULL
        );
        KW_DECREF(kw);
        return 0;
    }

    /*
     *  The consoles and the watches of the session go with it, whatever
     *  card it presented: up to 7.30.26 a session with the card of a yuno
     *  (one that runs or one that is only registered: its pid is not
     *  checked) kept them, and the next session of its channel got their
     *  output.
     */
    delete_consoles_on_disconnection(gobj, channel_gobj);
    delete_watch_of_channel(gobj, channel_gobj);

    json_t *yuno = NULL;
    const char *__yuno__ = json_string_value(gobj_read_user_data(channel_gobj, "__yuno__"));
    if(!empty_string(__yuno__)) {
        yuno = gobj_get_node(
            priv->resource,
            "yunos",
            json_pack("{s:s}", "id", __yuno__),
            json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
            src
        );
    }

    if(!yuno) {
        // Must be yuneta_cli or a yuno refused!.
        KW_DECREF(kw);
        return 0;
    }

    gobj_write_user_data( // HACK release yuno info connection
        channel_gobj,
        "__yuno__",
        json_string("")
    );

    const char *realm_id = SDATA_GET_STR(yuno, "realm_id`0");
    const char *yuno_role = SDATA_GET_STR(yuno, "yuno_role");
    const char *yuno_name = SDATA_GET_STR(yuno, "yuno_name");
    const char *yuno_release = SDATA_GET_STR(yuno, "yuno_release");
    gobj_log_debug(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_STARTUP,
        "msg",          "%s", "yuno down",
        "realm_id",     "%s", realm_id,
        "yuno_id",      "%s", SDATA_GET_STR(yuno, "id"),
        "pid",          "%d", (int)SDATA_GET_INT(yuno, "yuno_pid"),
        "yuno_role",    "%s", yuno_role,
        "yuno_name",    "%s", yuno_name?yuno_name:"",
        "yuno_release", "%s", yuno_release?yuno_release:"",
        NULL
    );

    json_object_del(priv->yunos_status, SDATA_GET_ID(yuno));
    alerts_email_answer(gobj, SDATA_GET_ID(yuno), FALSE, "the yuno ended with no answer");
    if(!json_object_get(priv->stopped_yunos, SDATA_GET_ID(yuno))) {
        yuno_is_down(gobj, yuno, TRUE);
    }
    json_object_set_new(yuno, "yuno_running", json_false());
    json_object_set_new(yuno, "yuno_playing", json_false());
    json_object_set_new(yuno, "yuno_pid", json_integer(0));
    json_object_set_new(yuno, "_channel_gobj", json_integer(0));

    // volatil: memory only -- saved, a lifecycle write would put this release over a newer one
    json_decref(
        gobj_update_node(
            priv->resource,
            "yunos",
            yuno,
            json_pack("{s:b}", "volatil", 1),
            src
        )
    );

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_final_count(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    const char *info = kw_get_str(gobj, kw, "info", "", 0);
    int max_count = (int)kw_get_int(gobj, kw, "max_count", 0, 0);
    int cur_count = (int)kw_get_int(gobj, kw, "cur_count", 0, 0);

    /*
     *  The end of the answer of run-yuno, kill-yuno, play-yuno and pause-yuno:
     *  every yuno ACKed, or the counter's expiration_timeout ran out (then
     *  cur_count < max_count); the requester the command noted gets it
     */
    json_t *iter_yunos = gobj_kw_get_user_data(src, "iter", 0, KW_EXTRACT|KW_REQUIRED);
    json_t *kw_answer = gobj_kw_get_user_data(src, "kw_answer", 0, KW_EXTRACT|KW_REQUIRED);

    const char *requester = kw_get_str(gobj, kw, "requester", 0, 0);
    if(empty_string(requester)) {
        // Can be empty if it comes from auto-play
        JSON_DECREF(iter_yunos);
        KW_DECREF(kw_answer);
        KW_DECREF(kw);
        return -1;
    }

    hgobj gobj_requester_channel = gobj_child_by_name(
        priv->gobj_input_side,
        requester
    );
    if(!gobj_requester_channel) {
        /*
         *  Command cascaded from a controlcenter: it arrived via the outbound
         *  "controlcenter" C_IEVENT_CLI service, not an __input_side__ child,
         *  so the requester names a top-level service. Same fallback as
         *  ac_command_yuno_answer / ac_stats_yuno_answer: send EV_SEND_IEV to
         *  that C_IEVENT_CLI, which serializes the inner iev up the link.
         *
         *  Without it EVERY counter-driven answer — kill-yuno, run-yuno,
         *  play-yuno, pause-yuno — was dropped here for any client behind a
         *  controlcenter, which is every SPA. The work was done; only the
         *  answer was lost, so the caller waits forever.
         */
        gobj_requester_channel = gobj_find_service(requester, FALSE);
    }
    if(!gobj_requester_channel) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "requester channel child not found",
            "chanel child", "%s", requester,
            NULL
        );
        JSON_DECREF(iter_yunos);
        KW_DECREF(kw_answer);
        KW_DECREF(kw);
        return 0;
    }
    if(!requester_is_listening(gobj, gobj_requester_channel, EV_MT_COMMAND_ANSWER)) {
        JSON_DECREF(iter_yunos);
        KW_DECREF(kw_answer);
        KW_DECREF(kw);
        return 0;
    }

    json_t *jn_some_failed = gobj_kw_get_user_data(src, "some_failed", 0, 0);
    BOOL ok = (max_count>0 && max_count==cur_count && !json_is_true(jn_some_failed));

    json_t *jn_comment = json_sprintf("%s: %s%s (%d raised, %d reached)\n",
        gobj_yuno_role_plus_name(),
        ok?"OK: ":"",
        info,
        max_count,
        cur_count
    );

    json_t *jn_data = gobj_list_nodes(
        priv->resource,
        "yunos",
        json_pack("{s:o}",
            "id", iter_yunos // owned
        ),
        json_pack("{s:b, s:b}", "only_id", 1, "with_metadata", 1),
        gobj
    );

    /*
     *  Inform
     */
    json_t *webix = msg_iev_build_response(gobj,
        ok?0:-1,
        jn_comment, // owned
        tranger2_list_topic_desc_cols(
            gobj_read_pointer_attr(priv->resource, "tranger"),
            "yunos"
        ),
        jn_data,
        kw_answer  // owned
    );

    KW_DECREF(kw);

    json_t *iev = iev_create(
        gobj,
        EV_MT_COMMAND_ANSWER,
        webix    // owned
    );

    return gobj_send_event(
        gobj_requester_channel,
        EV_SEND_IEV,
        iev,
        gobj
    );
}

/***************************************************************************
 *  The events of a console go to every route of it, as the answers of the
 *  agent go (ac_final_count()): an inter-event (iev_create()) sent with
 *  EV_SEND_IEV to the gate of the route, a channel of __input_side__ or a
 *  link (C_IEVENT_CLI), while it is listening and holds the session that
 *  joined (console_route_of_its_session()). Up to 7.30.26 the event was
 *  sent as it was: the link passed it on, the channel of a session takes
 *  no such event (an ERROR "Event NOT DEFINED in state" with a stack per
 *  frame), and a console opened by a session never reached it.
 ***************************************************************************/
PRIVATE int ac_tty_open(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!tty_event_from_console(gobj, event, kw, src)) {
        // Warning already logged
        KW_DECREF(kw);
        return 0;
    }

    const char *name = gobj_name(src);
    json_t *jn_console = named_dict(gobj, priv->list_consoles, name, TRUE);
    if(jn_console) {
        json_t *jn_routes = kw_get_dict(gobj, jn_console, "routes", 0, KW_REQUIRED);

        const char *route_name; json_t *jn_route;
        json_object_foreach(jn_routes, route_name, jn_route) {
            hgobj gobj_input_gate = console_route_gate(gobj, jn_route);
            if(!gobj_input_gate) {
                continue;   // Error already logged, or its service is gone
            }
            if(!console_route_of_its_session(jn_route, gobj_input_gate) ||
                    !console_route_listening(gobj, name, jn_route, gobj_input_gate, event)) {
                continue;
            }
            send_console_event(gobj, EV_TTY_OPEN, json_incref(kw), jn_route, gobj_input_gate);
        }
    }

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_tty_close(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(gobj_is_shutdowning()) {
        KW_DECREF(kw);
        return 0;
    }
    if(!tty_event_from_console(gobj, event, kw, src)) {
        // Warning already logged
        KW_DECREF(kw);
        return 0;
    }

    const char *name = gobj_name(src);
    json_t *jn_console = named_dict_take(priv->list_consoles, name);
    if(jn_console) {
        json_t *jn_routes = kw_get_dict(gobj, jn_console, "routes", 0, KW_REQUIRED);

        const char *route_name; json_t *jn_route; void *n;
        json_object_foreach_safe(jn_routes, n, route_name, jn_route) {
            hgobj gobj_input_gate = console_route_gate(gobj, jn_route);
            if(!gobj_input_gate) {
                continue;   // Error already logged, or its service is gone
            }

            json_t *consoles = gobj_kw_get_user_data(gobj_input_gate, "consoles", 0, 0);

            if(consoles) {
                json_object_del(consoles, name);
            }
            console_release_pause(gobj, jn_route, NULL);

            if(!console_route_of_its_session(jn_route, gobj_input_gate) ||
                    !console_route_listening(gobj, name, jn_route, gobj_input_gate, event)) {
                continue;
            }
            send_console_event(gobj, EV_TTY_CLOSE, json_incref(kw), jn_route, gobj_input_gate);
        }

        json_decref(jn_console);
        console_arm_pause_timer(gobj);
    }

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  The output of a console, with flow control. A route whose transport
 *  holds `console_pause_tx_queue` messages or more, or
 *  `console_pause_tx_bytes` bytes or more (its `cur_tx_bytes`: a message
 *  is of any size), pauses the reading of
 *  the console's terminal (console_hold_pause()) until the transport has
 *  sent them all: a slow reader gets everything, as behind an ssh. A
 *  route that holds the pause `console_pause_timeout` with its transport
 *  sending nothing is taken off (console_pause_deadline()). And a hard
 *  bound whatever paused it: a route whose transport holds
 *  `console_max_tx_queue` messages or more, or `console_max_tx_bytes`
 *  bytes or more, is taken off the console, ONE
 *  WARNING, and is sent its EV_TTY_CLOSE after what it has waiting; the
 *  console goes on for the others. When it is the route that opened the
 *  console, the console is closed for everybody (posted:
 *  EV_CLOSE_CONSOLE). Up to 7.30.26 there was neither: a session that
 *  flooded its console and did not read grew the agent some 50 MB/s until
 *  it aborted ("REACHED MAX_SYSTEM_MEMORY"). Before the fix both bounds
 *  counted messages only, and a message carried the whole `__md_iev__` of
 *  the request (console_route_md()): a request padded with 1 MB held 256
 *  MB waiting for a session that did not read.
 ***************************************************************************/
PRIVATE int ac_tty_data(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!tty_event_from_console(gobj, event, kw, src)) {
        // Warning already logged
        KW_DECREF(kw);
        return 0;
    }

    const char *name = gobj_name(src);
    json_t *jn_console = named_dict(gobj, priv->list_consoles, name, TRUE);
    if(!jn_console) {
        // Error already logged
        KW_DECREF(kw);
        return 0;
    }

    json_int_t max_tx_queue = gobj_read_integer_attr(gobj, "console_max_tx_queue");
    json_int_t pause_tx_queue = gobj_read_integer_attr(gobj, "console_pause_tx_queue");
    json_int_t max_tx_bytes = gobj_read_integer_attr(gobj, "console_max_tx_bytes");
    json_int_t pause_tx_bytes = gobj_read_integer_attr(gobj, "console_pause_tx_bytes");
    const char *opener = kw_get_str(gobj, jn_console, "opener", "", 0);
    BOOL opener_off = FALSE;
    json_t *jn_routes = kw_get_dict(gobj, jn_console, "routes", 0, KW_REQUIRED);

    const char *route_name; json_t *jn_route; void *n;
    json_object_foreach_safe(jn_routes, n, route_name, jn_route) {
        hgobj gobj_input_gate = console_route_gate(gobj, jn_route);
        if(!gobj_input_gate) {
            continue;   // Error already logged, or its service is gone
        }
        if(!console_route_of_its_session(jn_route, gobj_input_gate)) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "route of a console held by another session, taken off",
                "console",      "%s", name,
                "route",        "%s", route_name,
                NULL
            );
            char *route_ = gbmem_strdup(route_name);
            remove_console_route(gobj, name, jn_console, route_, gobj_input_gate, FALSE);
            GBMEM_FREE(route_);
            continue;
        }
        if(!console_route_listening(gobj, name, jn_route, gobj_input_gate, event)) {
            continue;
        }
        if((max_tx_queue > 0 || pause_tx_queue > 0 || max_tx_bytes > 0 || pause_tx_bytes > 0) &&
                gobj_has_bottom_attr(gobj_input_gate, "cur_tx_queue")) {
            json_int_t tx_queue = gobj_read_integer_attr(gobj_input_gate, "cur_tx_queue");
            json_int_t tx_bytes = gobj_has_bottom_attr(gobj_input_gate, "cur_tx_bytes")?
                gobj_read_integer_attr(gobj_input_gate, "cur_tx_bytes") : 0;
            BOOL to_pause = (pause_tx_queue > 0 && tx_queue >= pause_tx_queue) ||
                (pause_tx_bytes > 0 && tx_bytes >= pause_tx_bytes);
            BOOL over = (max_tx_queue > 0 && tx_queue >= max_tx_queue) ||
                (max_tx_bytes > 0 && tx_bytes >= max_tx_bytes);
            if(to_pause && !json_object_get(jn_route, "pause")) {
                hgobj transport = console_route_transport(gobj_input_gate);
                if(transport) {
                    console_hold_pause(gobj, name, jn_route, transport, src);
                }
            }
            if(over) {
                BOOL is_opener = strcmp(route_name, opener)==0;
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_PROTOCOL,
                    "msg",          "%s", "console output not taken by its session, console closed for it",
                    "console",      "%s", name,
                    "route",        "%s", route_name,
                    "peername",     "%s", gobj_read_str_attr(gobj_input_gate, "peername"),
                    "opener",       "%s", is_opener? "yes, the console is closed" : "no",
                    "tx_queue",     "%ld", (long)tx_queue,
                    "console_max_tx_queue", "%ld", (long)max_tx_queue,
                    "tx_bytes",     "%ld", (long)tx_bytes,
                    "console_max_tx_bytes", "%ld", (long)max_tx_bytes,
                    NULL
                );
                if(is_opener) {
                    opener_off = TRUE;
                }
                char *route_ = gbmem_strdup(route_name);
                remove_console_route(gobj, name, jn_console, route_, gobj_input_gate, TRUE);
                GBMEM_FREE(route_);
                continue;
            }
        }
        send_console_event(gobj, EV_TTY_DATA, json_incref(kw), jn_route, gobj_input_gate);
    }

    if(opener_off) {
        gobj_post_event(gobj, EV_CLOSE_CONSOLE, json_pack("{s:s}", "name", name), gobj);
    }

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  A transport whose EV_TX_READY the agent takes (console_hold_pause())
 *  has sent all it had: the routes over it hold no pause now, and their
 *  consoles read again unless another route holds one.
 ***************************************************************************/
PRIVATE int ac_console_tx_ready(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->console_pauses <= 0) {
        KW_DECREF(kw);
        return 0;
    }

    const char *name; json_t *jn_console;
    json_object_foreach(priv->list_consoles, name, jn_console) {
        BOOL released = FALSE;
        json_t *jn_routes = kw_get_dict(gobj, jn_console, "routes", 0, KW_REQUIRED);
        const char *route_name; json_t *jn_route;
        json_object_foreach(jn_routes, route_name, jn_route) {
            if(!json_object_get(jn_route, "pause")) {
                continue;
            }
            hgobj gate = console_route_gate(gobj, jn_route);
            if(gate && console_route_transport(gate) == src) {
                console_release_pause(gobj, jn_route, src);
                released = TRUE;
            }
        }
        if(released) {
            console_update_pause(gobj, name, jn_console);
            console_review_freezes(gobj, jn_console);
        }
    }
    console_arm_pause_timer(gobj);

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  A transport whose EV_DISCONNECTED the agent takes (console_hold_pause())
 *  lost its connection, and with it what it had waiting (C_TCP drops its
 *  queue): no EV_TX_READY of that queue will come, so the routes over it
 *  hold no pause now. The routes stay: a session that leaves takes its
 *  route off with its close, and the link to the control center keeps its
 *  consoles while it is down (their output is dropped, said once) and
 *  sends it up the next connection. Before the fix the pause was held over
 *  the dead connection until its deadline, and the console of the control
 *  center was closed.
 ***************************************************************************/
PRIVATE int ac_console_transport_gone(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->console_pauses <= 0) {
        KW_DECREF(kw);
        return 0;
    }

    const char *name; json_t *jn_console;
    json_object_foreach(priv->list_consoles, name, jn_console) {
        BOOL released = FALSE;
        json_t *jn_routes = kw_get_dict(gobj, jn_console, "routes", 0, KW_REQUIRED);
        const char *route_name; json_t *jn_route;
        json_object_foreach(jn_routes, route_name, jn_route) {
            if(!json_object_get(jn_route, "pause")) {
                continue;
            }
            hgobj gate = console_route_gate(gobj, jn_route);
            if(gate && console_route_transport(gate) == src) {
                console_release_pause(gobj, jn_route, src);
                released = TRUE;
            }
        }
        if(released) {
            console_update_pause(gobj, name, jn_console);
            console_review_freezes(gobj, jn_console);
        }
    }
    console_arm_pause_timer(gobj);

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  One turn of the job of check-binaries: open the next binary, or hash
 *  CHECK_BINARIES_CHUNK bytes of the one open, or close it with its result.
 *  Then the next turn, posted to itself, until every binary is hashed.
 ***************************************************************************/
PRIVATE int ac_hash_binary(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *job = priv->check_binaries_job;
    if(!job || strcmp(kw_get_str(gobj, job, "state", "", 0), "running")!=0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "EV_HASH_BINARY with no check of the binaries running",
            NULL
        );
        KW_DECREF(kw)
        return -1;
    }

    json_t *jn_todo = json_object_get(job, "todo");
    json_t *jn_results = json_object_get(job, "results");
    size_t done = json_array_size(jn_results);
    json_t *item = json_array_get(jn_todo, done);
    if(!item) {
        end_check_binaries(gobj, "done");
        KW_DECREF(kw)
        return 0;
    }
    const char *path = kw_get_str(gobj, item, "binary", "", 0);

    if(priv->check_binaries_fd < 0) {
        priv->check_binaries_fd = open(path, O_RDONLY|O_CLOEXEC);
        if(priv->check_binaries_fd < 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "check-binaries: cannot open an installed binary",
                "path",         "%s", path,
                "errno",        "%d", errno,
                "serrno",       "%s", strerror(errno),
                NULL
            );
            char error[NAME_MAX];
            snprintf(error, sizeof(error), "cannot open: %s", strerror(errno));
            add_check_binaries_result(gobj, item, "", error);
        } else {
            sha256_init(&priv->check_binaries_ctx);
        }
    } else {
        ssize_t n = read(priv->check_binaries_fd, priv->check_binaries_buf, CHECK_BINARIES_CHUNK);
        if(n > 0) {
            sha256_update(&priv->check_binaries_ctx, priv->check_binaries_buf, (size_t)n);
            json_object_set_new(job, "bytes",
                json_integer(json_integer_value(json_object_get(job, "bytes")) + n)
            );
        } else {
            char disk_sha256[SHA256_HEX_LEN + 1] = "";
            char error[NAME_MAX] = "";
            if(n < 0) {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_SYSTEM,
                    "msg",          "%s", "check-binaries: cannot read an installed binary",
                    "path",         "%s", path,
                    "errno",        "%d", errno,
                    "serrno",       "%s", strerror(errno),
                    NULL
                );
                snprintf(error, sizeof(error), "cannot read: %s", strerror(errno));
            } else if(sha256_final_hex(&priv->check_binaries_ctx, disk_sha256, sizeof(disk_sha256))<0) {
                snprintf(error, sizeof(error), "cannot write its sha256");    // Error already logged
            }
            close(priv->check_binaries_fd);
            priv->check_binaries_fd = -1;
            add_check_binaries_result(gobj, item, disk_sha256, error);
        }
    }

    json_object_set_new(job, "done", json_integer((json_int_t)json_array_size(jn_results)));
    if(json_array_size(jn_results) >= json_array_size(jn_todo)) {
        end_check_binaries(gobj, "done");
    } else {
        gobj_post_event(gobj, EV_HASH_BINARY, json_object(), gobj);
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The route that opened a console was taken off it (ac_tty_data()): the
 *  console is closed, telling the routes still on it. Posted, never done in
 *  ac_tty_data(), which runs inside the publication of the PTY: a stop
 *  there would destroy the PTY under its own read. Nothing to do when the
 *  console is gone already, or is another console of that name.
 ***************************************************************************/
PRIVATE int ac_close_console(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *name = kw_get_str(gobj, kw, "name", "", KW_REQUIRED);
    json_t *jn_console = named_dict(gobj, priv->list_consoles, name, FALSE);
    if(jn_console) {
        json_t *jn_routes = kw_get_dict(gobj, jn_console, "routes", 0, KW_REQUIRED);
        const char *opener = kw_get_str(gobj, jn_console, "opener", "", 0);
        if(!json_object_get(jn_routes, opener)) {
            delete_console(gobj, name, NULL);
        }
    }

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_write_tty(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    const char *name= kw_get_str(gobj, kw, "name", 0, 0);

    /*----------------------------------------*
     *  Check AUTHZS
     *----------------------------------------*/
    /*
     *  Who may open a console may type in one, and nobody else. Up to
     *  7.32.4 write-tty asked no permission: a user with any role of this
     *  service could type in a console that an operator with root had
     *  open. A key refused closes the console of the requester
     *  (EV_TTY_CLOSE), and the console goes on for its other routes.
     */
    const char *permission = "open-console";
    if(!gobj_user_has_authz(gobj, permission, kw_incref(kw), src)) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_AUTH,
            "msg",          "%s", "write-tty refused: no permission to open-console",
            "username",     "%s", kw_get_str(gobj, kw, "__username__", "", 0),
            "name",         "%s", name,
            NULL
        );
        send_tty_close_to_requester(gobj, name, kw, src);
        KW_DECREF(kw);
        return -1;
    }

    const char *content64 = kw_get_str(gobj, kw, "content64", 0, 0);
    if(empty_string(content64)) {
        /*
         *  Malformed write-tty frame, the peer's doing: a WARNING (an ERROR
         *  up to 7.30.26), and drop THIS message, not the shared
         *  controlcenter_cli link.
         */
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", "content64 required",
            "name",         "%s", name,
            NULL
        );
        KW_DECREF(kw);
        return -1;
    }

    hgobj gobj_console = gobj_find_service(name, FALSE);
    if(!gobj_console || !gobj_typeof_gclass(gobj_console, C_PTY)) {
        /*
         *  A write-tty for a console that isn't here — usually a benign race:
         *  the client (e.g. gui_agent) sent a keystroke in the window between
         *  the console closing on this node and its EV_TTY_CLOSE reaching the
         *  client. Do NOT EV_DROP src: over the shared controlcenter_cli link
         *  that would tear down the whole control channel (every panel + every
         *  other console) for one stray tty write. Log and ignore.
         *  A service that is not a console (__yuno__, the agent itself) is no
         *  console by that name either: up to 7.30.26 it was sent
         *  EV_WRITE_TTY, which __yuno__ answered with "Event NOT DEFINED in
         *  state" (an ERROR with a stack), and the agent sent it to itself.
         */
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", gobj_console? "not a console" : "console not found",
            "name",         "%s", name,
            NULL
        );
        /*
         *  Tell the requester the console is gone so its Terminal tab can
         *  close/cleanup: the original EV_TTY_CLOSE may have been lost while
         *  its link flapped. src is the gate this write-tty came through —
         *  the same path ac_tty_close() uses to reach the client.
         */
        send_tty_close_to_requester(gobj, name, kw, src);
        KW_DECREF(kw);
        return gobj_console? -1 : 0;
    }

    gbuffer_t *gbuf = gbuffer_base64_to_binary_from_peer(gobj, content64, strlen(content64));
    if(!gbuf) {
        /*  Undecodable base64: a WARNING already logged (the sender's
         *  bytes); drop THIS message, not the shared controlcenter_cli link. */
        KW_DECREF(kw);
        return 0;
    }

    json_t *kw_tty = json_pack("{s:I}",
        "gbuffer", (json_int_t)(uintptr_t)gbuf
    );
    gobj_send_event(gobj_console, EV_WRITE_TTY, kw_tty, gobj);

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(src == priv->console_timer) {
        console_pause_deadline(gobj);
        KW_DECREF(kw);
        return 0;
    }
    if(src == priv->webserver_confirm_timer) {
        webserver_revert_pending(gobj, "not confirmed in time");
        KW_DECREF(kw);
        return 0;
    }
    if(src == priv->orderly_stop_timer) {
        orderly_stop_deadline(gobj);
        KW_DECREF(kw);
        return 0;
    }
    if(src == priv->alerts_timer) {
        if(priv->alerts_in_email) {
            alerts_email_answer(
                gobj,
                kw_get_str(gobj, priv->alerts_in_email, "yuno_id", "", KW_REQUIRED),
                FALSE,
                "no answer in time"
            );
        } else {
            send_alerts_email(gobj);
        }
        KW_DECREF(kw);
        return 0;
    }

    if(!priv->util_yunos_running) {
        priv->util_yunos_running = 1;
        run_util_yunos(gobj);
        set_timeout(priv->timer, priv->timerStBoot);
    } else if(!priv->enabled_yunos_running) {
        priv->enabled_yunos_running = 1;
        run_enabled_yunos(gobj, TRUE);
        exec_startup_command(gobj);
    }

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  Periodic cert-sync tick.
 ***************************************************************************/
PRIVATE int ac_timeout_periodic(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(src == priv->watch_timer) {
        watch_tick(gobj, NULL);
    } else if(src == priv->restart_wait_timer) {
        restart_wait_tick(gobj);
    } else if(src == priv->cert_sync_timer) {
        cert_sync_tick(gobj);
    } else {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "periodic timeout of an unknown timer",
            "src",          "%s", gobj_short_name(src),
            NULL
        );
    }

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  The first readings of a watch-yuno-stats, posted by the command so
 *  that they follow its answer.
 ***************************************************************************/
PRIVATE int ac_watch_reading(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *route = kw_get_str(gobj, kw, "route", "", KW_REQUIRED);
    if(kw_has_key(priv->watches, route)) {    // stop=1 or its channel closed in between: none
        watch_tick(gobj, route);
    }

    KW_DECREF(kw);
    return 0;
}

/***********************************************************************
 *                          FSM
 ***********************************************************************/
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
    .mt_trace_on    = mt_trace_on,
    .mt_trace_off   = mt_trace_off,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_AGENT);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/
GOBJ_DEFINE_EVENT(EV_READ_RUNNING_KEYS);
GOBJ_DEFINE_EVENT(EV_READ_RUNNING_BIN);
GOBJ_DEFINE_EVENT(EV_WATCH_READING);
GOBJ_DEFINE_EVENT(EV_CLOSE_CONSOLE);
GOBJ_DEFINE_EVENT(EV_HASH_BINARY);

/***************************************************************************
 *  Authz service notifications.  In mt_start the agent subscribes to ALL of
 *  its authz service's output events; the agent has nothing to do on
 *  EV_AUTHZ_USER_LOGIN/LOGOUT/NEW, so it only accepts-and-ignores them.
 *  Without this they reach the FSM as "Event NOT DEFINED in state" on every
 *  login/logout.
 ***************************************************************************/
PRIVATE int ac_authz_user_event(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int create_gclass(gclass_name_t gclass_name)
{
    static hgclass __gclass__ = 0;
    if(__gclass__) {
        gobj_log_error(0, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "GClass ALREADY created",
            "gclass",       "%s", gclass_name,
            NULL
        );
        return -1;
    }

    /*----------------------------------------*
     *          Define States
     *----------------------------------------*/
    ev_action_t st_idle[] = {
        {EV_EDIT_CONFIG,          ac_edit_config,         0},
        {EV_VIEW_CONFIG,          ac_view_config,         0},
        {EV_EDIT_YUNO_CONFIG,     ac_edit_yuno_config,    0},
        {EV_VIEW_YUNO_CONFIG,     ac_view_yuno_config,    0},
        {EV_READ_JSON,            ac_read_json,           0},
        {EV_READ_FILE,            ac_read_file,           0},
        {EV_READ_BINARY_FILE,     ac_read_binary_file,    0},
        {EV_READ_RUNNING_KEYS,    ac_read_running_keys,   0},
        {EV_READ_RUNNING_BIN,     ac_read_running_bin,    0},

        {EV_PLAY_YUNO_ACK,        ac_play_yuno_ack,       0},
        {EV_PAUSE_YUNO_ACK,       ac_pause_yuno_ack,      0},
        {EV_YUNO_STATUS,          ac_yuno_status,         0},
        {EV_MT_STATS_ANSWER,      ac_stats_yuno_answer,   0},
        {EV_MT_COMMAND_ANSWER,    ac_command_yuno_answer, 0},
        {EV_ON_COMMAND,           ac_command_yuno_answer, 0},

        {EV_ON_OPEN,              ac_on_open,             0},
        {EV_ON_CLOSE,             ac_on_close,            0},
        {EV_AUTHZ_USER_LOGIN,     ac_authz_user_event,    0},
        {EV_AUTHZ_USER_LOGOUT,    ac_authz_user_event,    0},
        {EV_AUTHZ_USER_NEW,       ac_authz_user_event,    0},
        {EV_FINAL_COUNT,          ac_final_count,         0},
        {EV_TTY_DATA,             ac_tty_data,            0},
        {EV_TTY_OPEN,             ac_tty_open,            0},
        {EV_TTY_CLOSE,            ac_tty_close,           0},
        {EV_WRITE_TTY,            ac_write_tty,           0},
        {EV_TIMEOUT,              ac_timeout,             0},
        {EV_TIMEOUT_PERIODIC,     ac_timeout_periodic,    0},
        {EV_WATCH_READING,        ac_watch_reading,       0},
        {EV_CLOSE_CONSOLE,        ac_close_console,       0},
        {EV_HASH_BINARY,          ac_hash_binary,         0},
        {EV_TX_READY,             ac_console_tx_ready,    0},
        {EV_DISCONNECTED,         ac_console_transport_gone, 0},
        {EV_STOPPED,              0,                      0},
        {0,0,0}
    };

    states_t states[] = {
        {ST_IDLE,                 st_idle},
        {0, 0}
    };

    /*------------------------*
     *      Events table
     *------------------------*/
    event_type_t event_types[] = {
        /* Public input (requests) */
        {EV_EDIT_CONFIG,          EVF_PUBLIC_EVENT},
        {EV_VIEW_CONFIG,          EVF_PUBLIC_EVENT},
        {EV_EDIT_YUNO_CONFIG,     EVF_PUBLIC_EVENT},
        {EV_VIEW_YUNO_CONFIG,     EVF_PUBLIC_EVENT},
        {EV_READ_JSON,            EVF_PUBLIC_EVENT},
        {EV_READ_FILE,            EVF_PUBLIC_EVENT},
        {EV_READ_BINARY_FILE,     EVF_PUBLIC_EVENT},
        {EV_READ_RUNNING_KEYS,    EVF_PUBLIC_EVENT},
        {EV_READ_RUNNING_BIN,     EVF_PUBLIC_EVENT},
        {EV_ON_COMMAND,           EVF_PUBLIC_EVENT},

        /* Non-public inputs */
        {EV_TTY_DATA,             0},
        {EV_TTY_OPEN,             0},
        {EV_TTY_CLOSE,            0},
        {EV_WRITE_TTY,            0},
        {EV_ON_OPEN,              0},
        {EV_ON_CLOSE,             0},
        {EV_AUTHZ_USER_LOGIN,     0},
        {EV_AUTHZ_USER_LOGOUT,    0},
        {EV_AUTHZ_USER_NEW,       0},
        {EV_FINAL_COUNT,          0},
        {EV_TIMEOUT,              0},
        {EV_TIMEOUT_PERIODIC,     0},
        {EV_WATCH_READING,        0},
        {EV_CLOSE_CONSOLE,        0},
        {EV_HASH_BINARY,          0},
        {EV_TX_READY,             0},
        {EV_DISCONNECTED,         0},
        {EV_STOPPED,              0},

        /* Publications (outputs) */
        {EV_PLAY_YUNO_ACK,        EVF_PUBLIC_EVENT|EVF_OUTPUT_EVENT|EVF_NO_WARN_SUBS},
        {EV_PAUSE_YUNO_ACK,       EVF_PUBLIC_EVENT|EVF_OUTPUT_EVENT|EVF_NO_WARN_SUBS},
        {EV_YUNO_STATUS,          EVF_PUBLIC_EVENT},
        {EV_MT_STATS_ANSWER,      EVF_PUBLIC_EVENT|EVF_OUTPUT_EVENT},
        {EV_MT_COMMAND_ANSWER,    EVF_PUBLIC_EVENT|EVF_OUTPUT_EVENT},

        {0, 0}
    };

    /*----------------------------------------*
     *          Create the gclass
     *----------------------------------------*/
    __gclass__ = gclass_create(
        gclass_name,
        event_types,
        states,
        &gmt,
        0,              /* lmt (none) */
        attrs_table,
        sizeof(PRIVATE_DATA),
        authz_table,    /* acl */
        command_table,  /* command table */
        s_user_trace_level,
        0               /* gcflag */
    );
    if(!__gclass__) {
        // Error already logged
        return -1;
    }

    return 0;
}

/***************************************************************************
 *          Public access
 ***************************************************************************/
PUBLIC int register_c_agent(void)
{
    return create_gclass(C_AGENT);
}
