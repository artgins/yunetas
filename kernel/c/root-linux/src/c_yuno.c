/****************************************************************************
 *          c_yuno.c
 *
 *          GClass __yuno__
 *          Low level esp-idf
 *
 *          Copyright (c) 2023 Niyamaka.
 *          Copyright (c) 2024-2026, ArtGins
 *          All Rights Reserved.
 ****************************************************************************/
#include <time.h>
#include <libintl.h>
#include <pwd.h>
#include <errno.h>
#include <grp.h>
#include <locale.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <signal.h>
#include <sys/signalfd.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/utsname.h>
#include <sys/resource.h>
#include <ifaddrs.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <net/if.h>
#include <netpacket/packet.h>
#include <mntent.h>
#include <fcntl.h>

#include <sched.h>
#include <sys/mman.h>
#include <sys/syscall.h>       // SYS_capget
#include <linux/capability.h>  // CAP_SYS_NICE, CAP_IPC_LOCK

#include <gobj.h>
#include <g_ev_kernel.h>
#include <g_st_kernel.h>
#include <helpers.h>
#include <command_parser.h>
#include <log_udp_handler.h>
#include "ydaemon.h"
#include <yuneta_version.h>
#include <yev_loop.h>
#include <rotatory.h>
#include <tr_treedb.h>
#include "yunetas_environment.h"
#include "c_timer0.h"
#include "msg_ievent.h"
#include "c_ievent_cli.h"
#include "c_ievent_srv.h"
#include "entry_point.h"
#include "c_yuno.h"

#include "manage_services.h"

/***************************************************************
 *              Constants
 ***************************************************************/
#define KW_GET(__name__, __default__, __func__) \
    __name__ = __func__(gobj, kw, #__name__, __default__, 0);

#define SIGNAL_READ_AT_ONCE_MSEC    10  // 128 children take longer, a read that fails by itself does not

/***************************************************************
 *              Structures
 ***************************************************************/

/***************************************************************
 *              Prototypes
 ***************************************************************/
PRIVATE json_t *get_cpus(void);
PRIVATE void boost_process_performance(hgobj gobj, int priority, int cpu_core);
PRIVATE json_t *get_process_memory_info(void);
PRIVATE json_int_t yuno_uptime(hgobj gobj);
PRIVATE json_t *get_machine_memory_info(void);
PRIVATE json_t *get_network_interfaces(hgobj gobj);
PRIVATE json_t *get_mounted_disks(hgobj gobj);
PRIVATE json_int_t meminfo_bytes(json_t *jn_meminfo, const char *key);

/*
 *  The write half of the allowed/denied ip lists. PRIVATE on purpose: the
 *  state is the `allowed_ips`/`denied_ips` attributes and the door for the
 *  outside is the add-/remove- commands, which call these. Only the read
 *  half (is_ip_allowed/is_ip_denied) is exported, because c_tcp_s and
 *  c_authz ask it once per connection.
 */
PRIVATE void peername_to_ip(char *ip, size_t ip_size, const char *peername);
PRIVATE int canonical_ip(
    char *ip, size_t ip_size,
    char *cause, size_t cause_size,
    const char *text,
    BOOL scope_required
);
PRIVATE int normalize_ip_list(hgobj gobj, const char *attr, BOOL scope_required);
PRIVATE int add_allowed_ip(const char *ip, BOOL allowed);
PRIVATE int remove_allowed_ip(const char *ip);
PRIVATE int add_denied_ip(const char *ip, BOOL denied);
PRIVATE int remove_denied_ip(const char *ip);

PRIVATE int capture_signals(hgobj gobj);
PRIVATE void load_memory_stats(hgobj gobj);
PRIVATE void add_disk_path(json_t *disk_paths, const char *path);
PRIVATE void load_disk_stats(hgobj gobj);
PRIVATE void start_reading_signals(hgobj gobj);
PRIVATE void read_signals_again(hgobj gobj, yev_event_h yev_event);
PRIVATE hgclass get_gclass_from_gobj(const char *gobj_name);
PRIVATE int trace_set_value(json_t *kw, int *value);
PRIVATE void remove_pid_file(void);
PRIVATE int save_pid_in_file(hgobj gobj);

PRIVATE int set_user_gclass_traces(hgobj gobj);
PRIVATE int set_user_gclass_no_traces(hgobj gobj);
PRIVATE int set_user_trace_filter(hgobj gobj);
PRIVATE int set_user_gobj_traces(hgobj gobj);
PRIVATE int set_user_gobj_no_traces(hgobj gobj);
PRIVATE int set_limit_open_files(hgobj gobj, json_int_t limit_open_files);

PRIVATE json_t *cmd_help(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_view_gclass_register(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_view_services(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_view_top_services(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_write_attr(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_view_attrs(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_attrs_schema(hgobj gobj, const char *cmd, json_t *kw, hgobj src);

PRIVATE json_t *cmd_authzs(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_print_role(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_shutdown(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_view_config(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_info_mem(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_publish_stats(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE void publish_stats_tick(hgobj gobj);
PRIVATE json_t *cmd_reload_certs(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_cert_expiry_status(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE int check_cert_expiry(hgobj gobj);
PRIVATE void say_disk_low(hgobj gobj);
PRIVATE void say_default_service_health(hgobj gobj, const char *detail);
PRIVATE void store_opened(json_t *tranger, hgobj gobj_store);
PRIVATE int cb_walk_reload_certs(hgobj child, void *user_data, void *user_data2, void *user_data3);
PRIVATE int cb_walk_cert_expiry(hgobj child, void *user_data, void *user_data2, void *user_data3);
PRIVATE json_t *cmd_view_gclass(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_view_gobj(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_view_gobj_tree(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t* cmd_enable_gobj(hgobj gobj, const char* cmd, json_t* kw, hgobj src);
PRIVATE json_t* cmd_disable_gobj(hgobj gobj, const char* cmd, json_t* kw, hgobj src);

PRIVATE json_t* cmd_list_persistent_attrs(hgobj gobj, const char* cmd, json_t* kw, hgobj src);
PRIVATE json_t* cmd_remove_persistent_attrs(hgobj gobj, const char* cmd, json_t* kw, hgobj src);

PRIVATE json_t *cmd_info_global_trace(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_get_global_trace(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_set_global_trace(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_get_global_no_trace(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_set_global_no_trace(hgobj gobj, const char *cmd, json_t *kw, hgobj src);

PRIVATE json_t *cmd_info_gclass_trace(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_get_gclass_trace(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_get_gclass_no_trace(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_set_gclass_trace(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_set_no_gclass_trace(hgobj gobj, const char *cmd, json_t *kw, hgobj src);

PRIVATE json_t *cmd_get_gobj_trace(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_get_gobj_no_trace(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_set_gobj_trace(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_set_no_gobj_trace(hgobj gobj, const char *cmd, json_t *kw, hgobj src);

PRIVATE json_t *cmd_set_trace_filter(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_get_trace_filter(hgobj gobj, const char *cmd, json_t *kw, hgobj src);

PRIVATE json_t *cmd_reset_all_traces(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_set_deep_trace(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_set_trace_machine_format(hgobj gobj, const char *cmd, json_t *kw, hgobj src);

PRIVATE json_t *cmd_truncate_log_file(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_reset_log_counters(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_view_log_counters(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t* cmd_add_log_handler(hgobj gobj, const char* cmd, json_t* kw, hgobj src);
PRIVATE json_t* cmd_del_log_handler(hgobj gobj, const char* cmd, json_t* kw, hgobj src);
PRIVATE json_t* cmd_list_log_handlers(hgobj gobj, const char* cmd, json_t* kw, hgobj src);

PRIVATE json_t *cmd_info_cpus(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_info_ifs(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_info_os(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_info_machine(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_info_uptime(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_info_inotify(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t* cmd_list_allowed_ips(hgobj gobj, const char* cmd, json_t* kw, hgobj src);
PRIVATE json_t* cmd_add_allowed_ip(hgobj gobj, const char* cmd, json_t* kw, hgobj src);
PRIVATE json_t* cmd_remove_allowed_ip(hgobj gobj, const char* cmd, json_t* kw, hgobj src);
PRIVATE json_t* cmd_list_denied_ips(hgobj gobj, const char* cmd, json_t* kw, hgobj src);
PRIVATE json_t* cmd_add_denied_ip(hgobj gobj, const char* cmd, json_t* kw, hgobj src);
PRIVATE json_t* cmd_remove_denied_ip(hgobj gobj, const char* cmd, json_t* kw, hgobj src);
PRIVATE json_t* cmd_system_schema(hgobj gobj, const char* cmd, json_t* kw, hgobj src);
PRIVATE json_t* cmd_global_variables(hgobj gobj, const char* cmd, json_t* kw, hgobj src);
PRIVATE json_t* cmd_list_subscriptions(hgobj gobj, const char* cmd, json_t* kw, hgobj src);
PRIVATE json_t* cmd_list_subscribings(hgobj gobj, const char* cmd, json_t* kw, hgobj src);
PRIVATE json_t* cmd_list_gclass_commands(hgobj gobj, const char* cmd, json_t* kw, hgobj src);
PRIVATE json_t* cmd_list_gobj_commands(hgobj gobj, const char* cmd, json_t* kw, hgobj src);

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE yev_loop_h yev_loop = NULL;

PRIVATE int atexit_registered = 0; /* Register atexit just 1 time. */
PRIVATE char pidfile[PATH_MAX] = {0};

PRIVATE const sdata_desc_t pm_gclass_name[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "gclass_name",  0,              0,          "gclass-name"),
SDATAPM (DTP_STRING,    "gclass",       0,              0,          "gclass-name"),
SDATA_END()
};
PRIVATE const sdata_desc_t pm_list_gclass_commands[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "gclass_name",  0,              0,          "gclass-name"),
SDATAPM (DTP_STRING,    "gclass",       0,              0,          "gclass-name"),
SDATAPM (DTP_INTEGER,   "details",      0,              0,          "1 show details"),
SDATA_END()
};
PRIVATE const sdata_desc_t pm_list_gobj_commands[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "gobj_name",    0,              0,          "named-gobj or full gobj"),
SDATAPM (DTP_STRING,    "gobj",         0,              "__default_service__", "named-gobj or full gobj"),
SDATAPM (DTP_INTEGER,   "details",      0,              0,          "0 show only names, 1 show details"),
SDATAPM (DTP_BOOLEAN,   "bottoms",      0,              0,          "TRUE show bottoms too"),
SDATA_END()
};
PRIVATE const sdata_desc_t pm_wr_attr[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "gobj_name",    0,              0,          "named-gobj or full gobj name"),
SDATAPM (DTP_STRING,    "gobj",         0,              "__default_service__", "named-gobj or full gobj name"),
SDATAPM (DTP_STRING,    "attribute",    0,              0,          "attribute name"),
SDATAPM (DTP_STRING,    "value",        0,              0,          "value"),
SDATA_END()
};
PRIVATE const sdata_desc_t pm_rd_attr[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "gobj_name",    0,              0,          "named-gobj or full gobj name"),
SDATAPM (DTP_STRING,    "gobj",         0,              "__default_service__", "named-gobj or full gobj name"),
SDATAPM (DTP_STRING,    "attribute",    0,              0,          "attribute name"),
SDATA_END()
};
PRIVATE const sdata_desc_t pm_gobj_def_name[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "gobj_name",    0,              0,          "named-gobj or full gobj name"),
SDATAPM (DTP_STRING,    "gobj",         0,              "__default_service__", "named-gobj or full gobj name"),
SDATA_END()
};
PRIVATE const sdata_desc_t pm_list_persistent_attrs[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "gobj_name",    0,              0,          "named-gobj or full gobj"),
SDATAPM (DTP_STRING,    "gobj",         0,              0,          "named-gobj or full gobj"),
SDATAPM (DTP_STRING,    "attribute",    0,              0,          "Attribute to list/remove"),
SDATA_END()
};
PRIVATE const sdata_desc_t pm_remove_persistent_attrs[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "gobj_name",    0,              0,          "named-gobj or full gobj"),
SDATAPM (DTP_STRING,    "gobj",         0,              0,          "named-gobj or full gobj"),
SDATAPM (DTP_STRING,    "attribute",    0,              0,          "Attribute to list/remove"),
SDATAPM (DTP_BOOLEAN,   "__all__",      0,              0,          "Remove all persistent attrs"),
SDATA_END()
};
PRIVATE const sdata_desc_t pm_set_global_tr[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "level",        0,              0,          "attribute name"),
SDATAPM (DTP_JSON,      "set",          0,              0,          "1/true/set to set, 0/false/reset to reset"),
SDATA_END()
};
PRIVATE const sdata_desc_t pm_set_gclass_tr[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "gclass_name",  0,              0,          "gclass-name"),
SDATAPM (DTP_STRING,    "gclass",       0,              0,          "gclass-name"),
SDATAPM (DTP_STRING,    "level",        0,              0,          "attribute name"),
SDATAPM (DTP_JSON,      "set",          0,              0,          "1/true/set to set, 0/false/reset to reset"),
SDATA_END()
};
PRIVATE const sdata_desc_t pm_reset_all_tr[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "gobj",         0,              "",         "named-gobj or full gobj name"),
SDATAPM (DTP_STRING,    "gclass",       0,              0,          "gclass-name"),
SDATA_END()
};
PRIVATE const sdata_desc_t pm_gobj_root_name[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "gobj_name",    0,              0,          "named-gobj or full gobj name"),
SDATAPM (DTP_STRING,    "gobj",         0,              "__yuno__", "named-gobj or full gobj name"),
SDATA_END()
};
PRIVATE const sdata_desc_t pm_gobj_tree[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "gobj_name",    0,              0,          "named-gobj or full gobj name"),
SDATAPM (DTP_STRING,    "gobj",         0,              "__yuno__", "named-gobj or full gobj name"),
SDATAPM (DTP_JSON,      "options",      0,              "[\"name\",\"state\",\"running\",\"playing\",\"service\",\"disabled\",\"volatil\",\"gobj_trace_level\",\"bottom_gobj\",\"commands\",\"play_methods\"]",       "json LIST with strings, empty all"),
SDATA_END()
};
PRIVATE const sdata_desc_t pm_set_gobj_tr[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "gobj_name",    0,              0,          "named-gobj or full gobj name"),
SDATAPM (DTP_STRING,    "gobj",         0,              "",         "named-gobj or full gobj name"),
SDATAPM (DTP_STRING,    "level",        0,              0,          "attribute name"),
SDATAPM (DTP_JSON,      "set",          0,              0,          "1/true/set to set, 0/false/reset to reset"),
SDATA_END()
};

PRIVATE const sdata_desc_t pm_set_trace_filter[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "gclass_name",  0,              0,          "gclass-name"),
SDATAPM (DTP_STRING,    "gclass",       0,              0,          "gclass-name"),
SDATAPM (DTP_STRING,    "attr",         0,              "",         "Attribute of gobj to filter"),
SDATAPM (DTP_STRING,    "value",        0,              "",         "Value of attribute to filer"),
SDATAPM (DTP_JSON,      "set",          0,              0,          "1/true/set to set, 0/false/reset to reset"),
SDATAPM (DTP_BOOLEAN,   "all",          0,              0,          "Remove all filters"),
SDATA_END()
};
PRIVATE const sdata_desc_t pm_set_deep_trace[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_JSON,      "set",          0,              0,          "the level, a number (1/true/set is 1, 0/false/reset is 0)"),
SDATA_END()
};
PRIVATE const sdata_desc_t pm_add_log_handler[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "name",         0,              0,          "Handler log name"),
SDATAPM (DTP_STRING,    "type",         0,              0,          "Handler log type"),
SDATAPM (DTP_STRING,    "options",      0,              0,          "Handler log options"),
SDATAPM (DTP_STRING,    "url",          0,              0,          "Url for log 'udp' type"),
SDATAPM (DTP_STRING,    "bindip",       0,              0,          "Local ip of the 'udp' socket"),
SDATAPM (DTP_INTEGER,   "bf_size",      0,              0,          "Size in bytes of the buffer of a record of 'udp' type, 0: the default, 256K"),
SDATAPM (DTP_INTEGER,   "udp_frame_size", 0,            0,          "Largest datagram in bytes of 'udp' type, 0: the default, 1500"),
SDATAPM (DTP_INTEGER,   "output_format", 0,             0,          "Format of 'udp' type, 0: the default, the yuneta format"),
SDATA_END()
};
PRIVATE const sdata_desc_t pm_del_log_handler[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "name",         0,              0,          "Handler name"),
SDATA_END()
};
PRIVATE const sdata_desc_t pm_authzs[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "authz",        0,              0,          "permission to search"),
SDATAPM (DTP_STRING,    "service",      0,              0,          "Service where to search the permission. If empty print all service's permissions"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_publish_stats[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "stats_service",0,              "",         "Service whose stats are published: `__yuno__` for the yuno's own, empty for the default service"),
SDATAPM (DTP_STRING,    "stats",        0,              "",         "Stats to publish, as in a stats request (empty: all)"),
SDATAPM (DTP_INTEGER,   "period",       0,              "2000",     "Milliseconds between two publications (never under timeout_periodic)"),
SDATAPM (DTP_INTEGER,   "ttl",          0,              0,          "Milliseconds it lives unless asked again; 0 or -1: until stop=1 or its requester goes. Absent: publish_stats_ttl"),
SDATAPM (DTP_BOOLEAN,   "stop",         0,              "0",        "Stop the publication of this requester and service"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_add_allowed_ip[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "ip",           0,              "",         "ip"),
SDATAPM (DTP_BOOLEAN,   "allowed",      0,              0,          "TRUE allowed, FALSE denied"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_remove_allowed_ip[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "ip",           0,              "",         "ip"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_add_denied_ip[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "ip",           0,              "",         "ip"),
SDATAPM (DTP_BOOLEAN,   "denied",       0,              0,          "TRUE denied, FALSE denied"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_remove_denied_ip[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "ip",           0,              "",         "ip"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_list_subscriptions[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "gobj_name",    0,              0,          "named-gobj or full gobj name"),
SDATAPM (DTP_STRING,    "gobj",         0,              "__default_service__", "named-gobj or full gobj name"),
SDATAPM (DTP_STRING,    "event",        0,              0,          "Event"),
SDATAPM (DTP_BOOLEAN,   "tree",         0,              0,          "TRUE: search subs in all below tree"),
SDATA_END()
};

PRIVATE const sdata_desc_t pm_help[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "cmd",          0,              0,          "command about you want help."),
SDATAPM (DTP_INTEGER,   "level",        0,              0,          "level=1: search in bottoms, level=2: search in all childs"),
SDATA_END()
};

/*
 *  Grace between answering `shutdown` and leaving the event loop. The answer
 *  travels over the same loop that is about to stop, so dying inside the
 *  command handler would take the socket down with the response still in it.
 *  The wait is served by the periodic tick, so anything below one period is
 *  the same "next tick" -- this only has to be > 0 to arm the timer.
 */
#define MUST_DIE_GRACE_MS   200
#define FIRST_CERT_CHECK    10      // seconds from the start to the first look at the certificates

PRIVATE const char *a_help[] = {"h", "?", 0};
PRIVATE const char *a_read_attrs[] = {"read-attrs", 0};
PRIVATE const char *a_read_attrs2[] = {"read-attrs2", 0};
PRIVATE const char *a_pers_attrs[] = {"persistent-attrs", 0};

PRIVATE const sdata_desc_t command_table[] = {
/*-CMD---type-----------name------------------------alias---items-------json_fn---------------------description*/
SDATACM (DTP_SCHEMA,    "help",                     a_help, pm_help,    cmd_help,                   "Command's help"),
SDATACM (DTP_SCHEMA,    "authzs",                   0,      pm_authzs,  cmd_authzs,                 "Authorization's help"),
SDATACM (DTP_SCHEMA,    "view-config",              0,      0,          cmd_view_config,            "View final json configuration"),
SDATACM (DTP_SCHEMA,    "print-role",               0,      0,          cmd_print_role,             "Basic yuno info at runtime (role, version, yuneta_version, ...) — runtime equivalent of the CLI --print-role"),

/*-CMD2---type----------name------------------------flag---------alias---items-------json_fn-------------description--*/
SDATACM2(DTP_SCHEMA,    "shutdown",                 SDF_AUTHZ_X, 0,      0,          cmd_shutdown,               "Shutdown this yuno, orderly. It exits with code 0, so the ydaemon watcher does NOT relaunch it"),
SDATACM2(DTP_SCHEMA,    "info-cpus",                SDF_AUTHZ_X, 0,      0,          cmd_info_cpus,              "Info of cpus"),
SDATACM2(DTP_SCHEMA,    "info-ifs",                 SDF_AUTHZ_X, 0,      0,          cmd_info_ifs,               "Info of ifs"),
SDATACM2(DTP_SCHEMA,    "info-os",                  SDF_AUTHZ_X, 0,      0,          cmd_info_os,                "Info os: uname, and the distribution (os-release)"),
SDATACM2(DTP_SCHEMA,    "info-machine",             SDF_AUTHZ_X, 0,      0,          cmd_info_machine,           "The machine at once: os, cpu, memory, disks, network interfaces, uptime"),
SDATACM2(DTP_SCHEMA,    "info-uptime",              SDF_AUTHZ_X, 0,      0,          cmd_info_uptime,            "Uptime and boot date of the machine, and of this yuno"),
SDATACM2(DTP_SCHEMA,    "info-inotify",             SDF_AUTHZ_X, 0,      0,          cmd_info_inotify,           "Info of inotify limits and this yuno's usage"),
SDATACM2(DTP_SCHEMA,    "info-mem",                 SDF_AUTHZ_X, 0,      0,          cmd_info_mem,               "Info yuno memory and system"),
SDATACM2(DTP_SCHEMA,    "publish-stats",            SDF_AUTHZ_X, 0,      pm_publish_stats, cmd_publish_stats,    "Send the stats of a service to the requester every period (EV_MT_STATS_ANSWER), until the ttl passes without a new call, stop=1, or the requester goes"),
SDATACM2(DTP_SCHEMA,    "reload-certs",             SDF_AUTHZ_X, 0,      0,          cmd_reload_certs,           "Reload TLS certificates on all TLS listeners (TCP/UDP) of this yuno. Active connections are preserved."),
SDATACM2(DTP_SCHEMA,    "cert-expiry-status",       SDF_AUTHZ_X, 0,      0,          cmd_cert_expiry_status,     "Report TLS cert metadata (subject, notAfter, days_remaining) for every TLS listener of this yuno."),
SDATACM2(DTP_SCHEMA,    "list-allowed-ips",         SDF_AUTHZ_X, 0,      0,          cmd_list_allowed_ips,       "List allowed ips"),
SDATACM2(DTP_SCHEMA,    "add-allowed-ip",           SDF_AUTHZ_X, 0,      pm_add_allowed_ip,  cmd_add_allowed_ip, "Add a ip to allowed list"),
SDATACM2(DTP_SCHEMA,    "remove-allowed-ip",        SDF_AUTHZ_X, 0,      pm_remove_allowed_ip, cmd_remove_allowed_ip, "Add a ip to allowed list"),
SDATACM2(DTP_SCHEMA,    "list-denied-ips",          SDF_AUTHZ_X, 0,      0,          cmd_list_denied_ips,        "List denied ips"),
SDATACM2(DTP_SCHEMA,    "add-denied-ip",            SDF_AUTHZ_X, 0,      pm_add_denied_ip, cmd_add_denied_ip,    "Add a ip to denied list"),
SDATACM2(DTP_SCHEMA,    "remove-denied-ip",         SDF_AUTHZ_X, 0,      pm_remove_denied_ip, cmd_remove_denied_ip, "Add a ip to denied list"),
SDATACM2(DTP_SCHEMA,    "system-schema",            SDF_AUTHZ_X, 0,      0, cmd_system_schema,                   "Get the treedb meta-schema"),
SDATACM2(DTP_SCHEMA,    "global-variables",         SDF_AUTHZ_X, 0,      0, cmd_global_variables,                "Get global variables"),

SDATACM2(DTP_SCHEMA,    "truncate-log-file",        SDF_AUTHZ_X, 0,      0,          cmd_truncate_log_file,        "Truncate current log file"),
SDATACM2(DTP_SCHEMA,    "reset-log-counters",       SDF_AUTHZ_X, 0,      0,          cmd_reset_log_counters,     "Reset log counters"),
SDATACM2(DTP_SCHEMA,    "view-log-counters",        SDF_AUTHZ_X, 0,      0,          cmd_view_log_counters,      "View log counters"),
SDATACM2(DTP_SCHEMA,    "add-log-handler",          SDF_AUTHZ_X, 0,      pm_add_log_handler,cmd_add_log_handler, "Add log handler"),
SDATACM2(DTP_SCHEMA,    "delete-log-handler",       SDF_AUTHZ_X, 0,      pm_del_log_handler,cmd_del_log_handler, "Delete log handler"),
SDATACM2(DTP_SCHEMA,    "list-log-handlers",        SDF_AUTHZ_X, 0,      0,          cmd_list_log_handlers,      "List log handlers"),

SDATACM2(DTP_SCHEMA,    "view-gclass-register",     SDF_AUTHZ_X, 0,      0,          cmd_view_gclass_register,   "View gclass's register"),
SDATACM2(DTP_SCHEMA,    "services",                 SDF_AUTHZ_X, 0,     0,cmd_view_services,         "View services"),
SDATACM2(DTP_SCHEMA,    "top-services",             SDF_AUTHZ_X, 0,     0,cmd_view_top_services,         "View top services"),
SDATACM2(DTP_SCHEMA,    "write-attr",               SDF_AUTHZ_X, 0,      pm_wr_attr, cmd_write_attr,             "Write a writable attribute)"),
SDATACM2(DTP_SCHEMA,    "view-attrs",               SDF_AUTHZ_X, a_read_attrs,pm_rd_attr, cmd_view_attrs,  "View gobj's attrs"),
SDATACM2(DTP_SCHEMA,    "view-attrs-schema",        SDF_AUTHZ_X, a_read_attrs2,pm_gobj_def_name, cmd_attrs_schema,"View gobj's attrs schema"),

SDATACM2(DTP_SCHEMA,    "view-gclass",              SDF_AUTHZ_X, 0,      pm_gclass_name, cmd_view_gclass,        "View gclass description"),
SDATACM2(DTP_SCHEMA,    "view-gobj",                SDF_AUTHZ_X, 0,      pm_gobj_def_name, cmd_view_gobj,        "View gobj"),

SDATACM2(DTP_SCHEMA,    "view-gobj-tree",           SDF_AUTHZ_X, 0,      pm_gobj_tree,cmd_view_gobj_tree,        "View gobj tree"),

SDATACM2(DTP_SCHEMA,    "enable-gobj",              SDF_AUTHZ_X, 0,      pm_gobj_def_name,cmd_enable_gobj,       "Enable named-gobj, exec own mt_enable() or gobj_start_tree()"),
SDATACM2(DTP_SCHEMA,    "disable-gobj",             SDF_AUTHZ_X, 0,      pm_gobj_def_name,cmd_disable_gobj,      "Disable named-gobj, exec own mt_disable() or gobj_stop_tree()"),

SDATACM2(DTP_SCHEMA,    "list-persistent-attrs",    SDF_AUTHZ_X, a_pers_attrs,pm_list_persistent_attrs,cmd_list_persistent_attrs,  "List persistent attributes of yuno"),
SDATACM2(DTP_SCHEMA,    "remove-persistent-attrs",  SDF_AUTHZ_X, 0,      pm_remove_persistent_attrs,cmd_remove_persistent_attrs,  "Remove persistent attributes from the file of a gobj: the next start does not load them"),

SDATACM2(DTP_SCHEMA,    "list-subscriptions",       SDF_AUTHZ_X, 0,      pm_list_subscriptions,cmd_list_subscriptions,          "List subscriptions [of __default_service__]"),

SDATACM2(DTP_SCHEMA,    "list-subscribings",        SDF_AUTHZ_X, 0,      pm_list_subscriptions,cmd_list_subscribings,          "List subscribings [of __default_service__]"),

SDATACM2(DTP_SCHEMA,    "list-gclass-commands",     SDF_AUTHZ_X, 0,      pm_list_gclass_commands, cmd_list_gclass_commands,          "List commands of gclass's"),

SDATACM2(DTP_SCHEMA,    "list-gobj-commands",       SDF_AUTHZ_X, 0,      pm_list_gobj_commands, cmd_list_gobj_commands,          "List commands of gobj and bottoms"),

SDATACM2(DTP_SCHEMA,    "info-global-trace",        SDF_AUTHZ_X, 0,      0, cmd_info_global_trace,  "Info of global trace levels"),
SDATACM2(DTP_SCHEMA,    "info-gclass-trace",        SDF_AUTHZ_X, 0,      pm_gclass_name, cmd_info_gclass_trace,  "Info of class's trace levels"),

SDATACM2(DTP_SCHEMA,    "get-global-trace",         SDF_AUTHZ_X, 0,      0, cmd_get_global_trace,   "Get global trace levels"),
SDATACM2(DTP_SCHEMA,    "set-global-trace",         SDF_AUTHZ_X, 0,      pm_set_global_tr,cmd_set_global_trace,  "Set global trace level"),
SDATACM2(DTP_SCHEMA,    "get-global-no-trace",      SDF_AUTHZ_X, 0,      0, cmd_get_global_no_trace,"Get global no-trace levels"),
SDATACM2(DTP_SCHEMA,    "set-global-no-trace",      SDF_AUTHZ_X, 0,      pm_set_global_tr,cmd_set_global_no_trace,"Set global no-trace level"),

SDATACM2(DTP_SCHEMA,    "get-gclass-trace",         SDF_AUTHZ_X, 0,      pm_gclass_name, cmd_get_gclass_trace,   "Get gclass' trace"),
SDATACM2(DTP_SCHEMA,    "set-gclass-trace",         SDF_AUTHZ_X, 0,      pm_set_gclass_tr,cmd_set_gclass_trace,  "Set trace of a gclass)"),
SDATACM2(DTP_SCHEMA,    "get-gclass-no-trace",      SDF_AUTHZ_X, 0,      pm_gclass_name, cmd_get_gclass_no_trace,"Get no gclass' trace"),
SDATACM2(DTP_SCHEMA,    "set-gclass-no-trace",      SDF_AUTHZ_X, 0,      pm_set_gclass_tr,cmd_set_no_gclass_trace,"Set no-trace of a gclass)"),

SDATACM2(DTP_SCHEMA,    "get-gobj-trace",           SDF_AUTHZ_X, 0,      pm_gobj_root_name, cmd_get_gobj_trace,   "Get gobj's trace and his children"),
SDATACM2(DTP_SCHEMA,    "set-gobj-trace",           SDF_AUTHZ_X, 0,      pm_set_gobj_tr, cmd_set_gobj_trace,      "Set trace of a named-gobj"),
SDATACM2(DTP_SCHEMA,    "get-gobj-no-trace",        SDF_AUTHZ_X, 0,      pm_gobj_root_name, cmd_get_gobj_no_trace,"Get no gobj's trace  and his children"),
SDATACM2(DTP_SCHEMA,    "set-gobj-no-trace",        SDF_AUTHZ_X, 0,      pm_set_gobj_tr, cmd_set_no_gobj_trace,   "Set no-trace of a named-gobj"),

SDATACM2(DTP_SCHEMA,    "set-trace-filter",         SDF_AUTHZ_X, 0,      pm_set_trace_filter, cmd_set_trace_filter,"Set a gclass trace filter"),
SDATACM2(DTP_SCHEMA,    "get-trace-filter",         SDF_AUTHZ_X, 0,      0, cmd_get_trace_filter, "Get trace filters"),

SDATACM2(DTP_SCHEMA,    "reset-all-traces",         SDF_AUTHZ_X, 0,      pm_reset_all_tr, cmd_reset_all_traces,    "Reset all traces of a named-gobj of gclass"),
SDATACM2(DTP_SCHEMA,    "set-deep-trace",           SDF_AUTHZ_X, 0,      pm_set_deep_trace,cmd_set_deep_trace,   "Set deep trace, all traces active"),
SDATACM2(DTP_SCHEMA,    "set-machine-format",       SDF_AUTHZ_X, 0,      pm_set_deep_trace,cmd_set_trace_machine_format,   "Set trace machine format, 0 legacy default, 1 simpler"),

SDATA_END()
};

/*---------------------------------------------*
 *          Attributes
 *---------------------------------------------*/
PRIVATE const sdata_desc_t attrs_table[] = {
/*-ATTR-type---------name---------------flag------------default---------description---------- */
SDATA (DTP_STRING,  "url_udp_log",      SDF_PERSIST,    "",             "UDP Log url"),
SDATA (DTP_STRING,  "process",          SDF_RD,         "",             "Process name"),
SDATA (DTP_STRING,  "hostname",         SDF_PERSIST,    "",             "Hostname"),
SDATA (DTP_STRING,  "__username__",     SDF_RD,         "",             "Username"),
SDATA (DTP_INTEGER, "pid",              SDF_RD,         "",             "pid"),
SDATA (DTP_STRING,  "node_uuid",        SDF_RD,         "",             "uuid of node"),
SDATA (DTP_STRING,  "node_owner",       SDF_RD,         "",             "Owner of node"),
SDATA (DTP_STRING,  "realm_id",         SDF_RD,         "",             "Realm id where the yuno lives"),
SDATA (DTP_STRING,  "realm_owner",      SDF_RD,         "",             "Owner of realm"),
SDATA (DTP_STRING,  "realm_role",       SDF_RD,         "",             "Role of realm"),
SDATA (DTP_STRING,  "realm_name",       SDF_RD,         "",             "Name of realm"),
SDATA (DTP_STRING,  "realm_env",        SDF_RD,         "",             "Environment of realm"),

SDATA (DTP_STRING,  "yuno_role",        SDF_RD,         "",             "Yuno Role"),
SDATA (DTP_STRING,  "yuno_id",          SDF_RD,         "",             "Yuno Id. Set by agent"),
SDATA (DTP_STRING,  "yuno_name",        SDF_RD,         "",             "Yuno name. Set by agent"),
SDATA (DTP_STRING,  "yuno_tag",         SDF_RD,         "",             "Tags of yuno. Set by agent"),
SDATA (DTP_STRING,  "yuno_release",     SDF_RD,         "",             "Yuno Release. Set by agent"),
SDATA (DTP_STRING,  "yuno_role_plus_name",SDF_RD,       "",             "Yuno Role plus name"),

SDATA (DTP_STRING,  "yuno_version",     SDF_RD,         "",             "Yuno version (APP_VERSION)"),
SDATA (DTP_STRING,  "yuneta_version",   SDF_RD,         YUNETA_VERSION, "Yuneta version"),

SDATA (DTP_STRING,  "appName",          SDF_RD,         "",             "App name, must match the role"),
SDATA (DTP_STRING,  "appDesc",          SDF_RD,         "",             "App Description"),
SDATA (DTP_STRING,  "appDate",          SDF_RD,         "",             "App date/time"),

SDATA (DTP_STRING,  "work_dir",         SDF_RD,         "",             "Work dir"),
SDATA (DTP_STRING,  "domain_dir",       SDF_RD,         "",             "Domain dir"),
SDATA (DTP_STRING,  "bind_ip",          SDF_RD,         "",             "Bind ip of yuno's realm. Set by agent"),
SDATA (DTP_BOOLEAN, "yuno_multiple",    SDF_RD,         "0",            "True when yuno can open shared ports. Set by agent"),
SDATA (DTP_INTEGER, "keep_alive",       SDF_RD,         "60",           "Set keep-alive"),
SDATA (DTP_INTEGER, "launch_id",        SDF_RD,         "0",            "Launch Id. Set by agent"),
SDATA (DTP_STRING,  "start_date",       SDF_RD|SDF_STATS,"",            "Yuno starting date"),
SDATA (DTP_INTEGER, "start_time",       SDF_RD,         "0",            "Yuno starting time"),
SDATA (DTP_INTEGER, "uptime",           SDF_RD|SDF_STATS,"0",           "Seconds since the yuno started (monotonic clock)"),
SDATA (DTP_INTEGER, "cpu",              SDF_RD|SDF_STATS,"0",           "Cpu percent usage"),
SDATA (DTP_INTEGER, "loop_longest_delay_ms", SDF_RD|SDF_RSTATS,"0",     "The most that a tick of the yuno (timeout_periodic) came late, in milliseconds: something kept the event loop so long, or longer"),
SDATA (DTP_INTEGER, "publications",     SDF_RD|SDF_STATS,"0",           "publish-stats this yuno is sending (see the command)"),
SDATA (DTP_INTEGER, "disk_size_in_gigas",SDF_RD|SDF_STATS,"0",          "Disk size of /yuneta"),
SDATA (DTP_INTEGER, "disk_free_percent",SDF_RD|SDF_STATS, "0",          "Disk free of /yuneta"),
SDATA (DTP_INTEGER, "disk_min_free_percent",SDF_RD|SDF_STATS,"100",     "Free percent of the fullest filesystem the yuno writes to: /yuneta and the store of each of its C_TRANGERs (a queue on a ramdisk, a store on another disk)"),
SDATA (DTP_STRING,  "disk_min_free_path",SDF_RD|SDF_STATS,"",           "A path of the yuno on that fullest filesystem"),
SDATA (DTP_INTEGER, "disk_min_free_size_gigas",SDF_RD|SDF_STATS,"0",    "Size of that fullest filesystem, in gigas"),
SDATA (DTP_INTEGER, "mem_rss_kb",       SDF_RD|SDF_STATS,"0",           "Resident memory of the yuno's process, KB (VmRSS)"),
SDATA (DTP_INTEGER, "mem_node_total_mb",SDF_RD|SDF_STATS,"0",           "Memory of the node, MB (MemTotal)"),
SDATA (DTP_INTEGER, "mem_node_available_percent",SDF_RD|SDF_STATS,"0",  "Memory the node still has available, percent of its total (MemAvailable)"),

SDATA (DTP_BOOLEAN, "busy",             SDF_RD|SDF_STATS,"0",           "The yuno does a work that a stop would lose, said by a gobj of it (EV_YUNO_BUSY). The agent refuses kill-yuno, activate-snap and deactivate-snap of a busy yuno, with no ignore_busy=1"),
SDATA (DTP_STRING,  "busy_why",         SDF_RD|SDF_STATS,"",            "Short code of the work of a busy yuno"),
SDATA (DTP_STRING,  "busy_detail",      SDF_RD|SDF_STATS,"",            "Text of the work of a busy yuno"),
SDATA (DTP_INTEGER, "busy_since",       SDF_RD|SDF_STATS,"0",           "Time (epoch, seconds) of the start of that work, 0 when not busy"),
SDATA (DTP_STRING,  "health",           SDF_RD|SDF_STATS,"ok",          "ok, or degraded: the yuno runs and does not do all its work, said by a gobj of it (EV_YUNO_HEALTH)"),
SDATA (DTP_STRING,  "health_why",       SDF_RD|SDF_STATS,"",            "Short code of the fault of a degraded yuno"),
SDATA (DTP_STRING,  "health_detail",    SDF_RD|SDF_STATS,"",            "Text of the fault of a degraded yuno"),
SDATA (DTP_INTEGER, "health_since",     SDF_RD|SDF_STATS,"0",           "Time (epoch, seconds) of the start of that fault, 0 when ok"),
SDATA (DTP_LIST,    "alerts",           SDF_RD,         "[]",           "What somebody has to look at in a yuno that works: [{gobj, why, id, detail, since}], said by its gobjs (EV_YUNO_ALERT)"),
SDATA (DTP_STRING,  "min_sdk_version",  SDF_RD,         "",             "The oldest SDK whose binary of this yuno can open its stores, the highest one said by its gobjs (EV_YUNO_MIN_SDK). Empty: any"),
SDATA (DTP_DICT,    "stores",           SDF_RD,         "{}",           "The stores of timeranger2 that this yuno opened as their master since it started: {path: {database, gobj, copy_directory, copy_at, copies_kept, journal_directory, last_try, last_try_cause, last_try_t, keys_file, groups_keys_dir, keys_fingerprint}}. An empty gobj: no C_TRANGER has it, so nothing can copy it, nor give it keys. keys_fingerprint: of the keys that the store has loaded, never a key; empty: none"),
SDATA (DTP_STRING,  "persistent_attrs_keys_file", SDF_RD, "",           "Encryption at rest of the secrets that the services of this yuno save (their persistent attributes flagged SDF_SECRET: the password of the emailsender, the client secret of an IdP): the path of the file with the keys, never the keys (create-store-key of the agent makes it). The secrets saved in clear are encrypted at the next start. With this file configured, no secret that is given or saved is written in clear. Empty: they are saved in clear, in a file that only the user of the yuno reads"),
SDATA (DTP_DICT,    "saved_secrets",    SDF_RD,         "{}",           "The secrets that the services of this yuno have in the files of their persistent attributes, never one of them: {service: {attribute: state}}. The state: plain (in clear), encrypted, or locked (encrypted, and the keys of persistent_attrs_keys_file do not open it: the service goes on without it)"),
SDATA (DTP_INTEGER, "disk_alert_percent",SDF_WR|SDF_PERSIST,"10",       "An alert disk_low while disk_min_free_percent is below it, until 2 points above it. 0: no alert"),

SDATA (DTP_LIST,    "tags",             SDF_RD,         "[]",           "tags"),
SDATA (DTP_LIST,    "required_services",SDF_RD,         "[]",           "Required services. Format: 'public_service_name[.yuno_name]'. TODO add alternative parameter: dict (jn_filter)"),
SDATA (DTP_LIST,    "public_services",  SDF_RD,         "[]",           "Public services"),
SDATA (DTP_DICT,    "service_descriptor",SDF_RD,        "{}",           "Public service descriptor"),
SDATA (DTP_STRING,  "i18n_dirname",     SDF_RD,         "",             "dir_name parameter of bindtextdomain()"),
SDATA (DTP_STRING,  "i18n_domain",      SDF_RD,         "",             "domain_name parameter of bindtextdomain() and textdomain()"),
SDATA (DTP_STRING,  "i18n_codeset",     SDF_RD,         "UTF-8",        "codeset of textdomain"),
SDATA (DTP_INTEGER, "watcher_pid",      SDF_RD,         "0",            "Watcher pid"),
SDATA (DTP_JSON,    "allowed_ips",      SDF_PERSIST,    "{}",           "Allowed peer ip's if TRUE, FALSE not allowed"),
SDATA (DTP_JSON,    "denied_ips",       SDF_PERSIST,    "{}",           "Denied peer ip's if TRUE, FALSE not denied"),
SDATA (DTP_BOOLEAN, "enable_command_authz", SDF_RD,     "0",            "Enforce per-command SDF_AUTHZ_X authorization (needs a C_AUTHZ role model). Default off keeps historical behaviour."),
SDATA (DTP_BOOLEAN, "enable_subscription_authz", SDF_RD, "0",          "Enforce the authorization of an external subscription to an EVF_AUTHZ_SUBSCRIBE event (needs a C_AUTHZ role model). Default off keeps historical behaviour."),
SDATA (DTP_BOOLEAN, "enable_stats_authz", SDF_RD,       "0",            "Enforce the authorization of an external stats request (EV_MT_STATS through a C_IEVENT_SRV): __read_stats__ to read, and __reset_stats__ too to reset (needs a C_AUTHZ role model). Default off keeps historical behaviour: any session of a service reads and resets its stats."),
SDATA (DTP_LIST,    "allowed_origins",  SDF_RD,         "[]",           "Origins (scheme://host[:port], exact) whose websocket may open a session with the cookie of its upgrade, in every gate (C_IEVENT_SRV) of this yuno with no allowed_origins of its own. Empty: each gate's own host name, at any port. A page of a listed origin can also log in by its address, with no token, where C_AUTHZ trusts the address (trust_peer_ip, allowed_ips). Set in the config only"),


SDATA (DTP_INTEGER, "trace_machine_format", SDF_WR|SDF_PERSIST,"0",     "trace machine format, 0 legacy default, 1 simpler"),
SDATA (DTP_INTEGER, "deep_trace",       SDF_WR|SDF_PERSIST,"0", "Deep trace set or not set"),
SDATA (DTP_DICT,    "trace_levels",     SDF_PERSIST,    "{}",           "Trace levels"),
SDATA (DTP_DICT,    "no_trace_levels",  SDF_PERSIST,    "{}",           "No trace levels"),
SDATA (DTP_INTEGER, "timeout_periodic", SDF_RD,         "1000",         "Timeout periodic, in milliseconds. This periodic timeout feeds C_TIMER, the precision is important, but affect to performance, many C_TIMER gobjs will be consumed a lot of CPU"),
SDATA (DTP_INTEGER, "timeout_stats",    SDF_RD,         "1000",         "timeout (milliseconds) for publishing stats."),
SDATA (DTP_INTEGER, "timeout_loop_blocked", SDF_WR,     "60000",        "Milliseconds without a turn of the event loop to say that it is blocked, with one ERROR of the watcher of the yuno, and another one of the yuno when it turns again. 0: not looked at. Make it longer than any call of the yuno that blocks on purpose. Its start and its end are not counted"),
SDATA (DTP_BOOLEAN, "restart_loop_blocked", SDF_WR,     "0",            "The watcher ends a yuno whose loop is blocked for timeout_loop_blocked, with SIGABRT (a core dump), and launches it again"),
SDATA (DTP_INTEGER, "publish_stats_ttl",SDF_WR|SDF_PERSIST, "60000",    "Milliseconds a publish-stats lives unless asked again, when the request gives no ttl. 0 or -1: until stop=1 or its requester goes"),
SDATA (DTP_INTEGER, "timeout_flush",    SDF_RD,         "2000",         "timeout (milliseconds) for rotatory flush"),
SDATA (DTP_INTEGER, "timeout_restart",  SDF_PERSIST,    "0",            "timeout (seconds) to restart"),
SDATA (DTP_INTEGER, "timeout_cert_check", SDF_WR|SDF_PERSIST, "3600",   "Seconds between TLS cert expiry checks (0 to disable)"),
SDATA (DTP_INTEGER, "cert_warn_days",   SDF_WR|SDF_PERSIST, "7",        "Log WARNING when a TLS cert expires in fewer than N days"),
SDATA (DTP_INTEGER, "cert_critical_days",SDF_WR|SDF_PERSIST,"2",        "Log CRITICAL when a TLS cert expires in fewer than N days"),
SDATA (DTP_BOOLEAN, "autoplay",         SDF_RD,         "0",            "Auto play the yuno, don't use in yunos citizen, only in standalone or tests"),

SDATA (DTP_INTEGER, "io_uring_entries", SDF_RD,         "0",            "Entries for the SQ ring, multiply by 3 the maximum number of wanted connections. Default if 0 = 2400"),
SDATA (DTP_INTEGER, "io_uring_entries_done", SDF_RD,    "0",            "Entries that the ring of the yuno was made with (the kernel rounds them up to a power of 2): less than asked if the machine had no memory for it"),
SDATA (DTP_INTEGER, "limit_open_files", SDF_PERSIST,    "0",            "Limit open files. 0: the soft limit raised to the hard one"),
SDATA (DTP_INTEGER, "limit_open_files_done", SDF_RD,    "",             "Limit open files done"),

SDATA (DTP_INTEGER, "cpu_core",         SDF_WR|SDF_PERSIST, "0",        "Cpu the yuno is pinned to, if > 0 (0: not pinned, so cpu 0 cannot be a pin)"),
SDATA (DTP_INTEGER, "sched_priority",   SDF_WR|SDF_PERSIST, "20",       "Real-time priority (SCHED_RR), applied if cpu_core > 0 and the process has CAP_SYS_NICE. BE CAREFUL"),

SDATA_END()
};

/*---------------------------------------------*
 *      GClass trace levels
 *  HACK strict ascendant value!
 *  required paired correlative strings
 *  in s_user_trace_level
 *---------------------------------------------*/
enum {
    TRACE_XXXX          = 0x0001,
};
PRIVATE const trace_level_t s_user_trace_level[16] = {
    //{"xxxx",             "Trace xxxx"},
    {0, 0},
};

/*---------------------------------------------*
 *      GClass authz levels
 *---------------------------------------------*/
PRIVATE const sdata_desc_t authz_table[] = {
/*-AUTHZ-- type---------name----------------flag----alias---items---description--*/
//SDATAAUTHZ (DTP_SCHEMA, "open-console",     0,      0,      0,      "Permission to open console"),
//SDATAAUTHZ (DTP_SCHEMA, "close-console",    0,      0,      0,      "Permission to close console"),
//SDATAAUTHZ (DTP_SCHEMA, "list-consoles",    0,      0,      0,      "Permission to list consoles"),
SDATA_END()
};

/*---------------------------------------------*
 *              Private data
 *---------------------------------------------*/
typedef struct _PRIVATE_DATA {
    hgobj gobj_timer;

    uint64_t last_cpu_ticks;
    uint64_t last_ms;
    uint64_t start_ms;      // monotonic, base of the uptime attr

    uint64_t t_flush;
    uint64_t t_stats;
    uint64_t t_cert_check;
    time_t t_restart;
    uint64_t t_must_die;    // armed by the shutdown command, served by the periodic
    json_int_t timeout_flush;
    json_int_t timeout_stats;
    json_int_t timeout_loop_blocked;
    BOOL restart_loop_blocked;
    uint64_t t_last_turn;       // the last tick, monotonic ms; 0: none yet
    json_int_t timeout_restart;
    json_int_t timeout_periodic;
    json_int_t timeout_cert_check;   // seconds
    json_int_t cert_warn_days;
    json_int_t cert_critical_days;
    json_int_t limit_open_files;

    yev_event_h yev_signal;
    int signal_read_failures;   // in a row, see read_signals_again()
    uint64_t t_signal_read_at_once; // a read of the signals that ends before it ended at once

    json_t *disk_paths;         // {"<st_dev>": "<a path of the yuno on it>"}, see load_disk_stats()
    json_t *publications;       // publish-stats: {"<requester> <service>": {...}}, see publish_stats_tick()
    uint64_t t_disk_paths;      // when the filesystems are looked for again

    json_t *busy_gobjs;         // {"gobj_full_name`pointer": {gobj, why, detail, since}}, the first said first
    json_t *degraded_gobjs;     // the same, of EV_YUNO_HEALTH
    BOOL default_service_fault_said;    // its default service does not play: the yuno said degraded of itself
    json_t *alert_gobjs;        // the same, of EV_YUNO_ALERT: {"gobj_full_name`pointer`why`id": ...}
    json_int_t disk_alert_percent;
    BOOL disk_alert_said;
    BOOL status_to_tell;        // its alerts, stores or saved secrets changed: EV_YUNO_STATUS in the next tick
} PRIVATE_DATA;





                    /******************************
                     *      Framework Methods
                     ******************************/




/***************************************************************************
 *  Orderly shutdown asked by a signal.
 *
 *  In the FOREGROUND the second signal is taken as "I said now" (a second
 *  ctrl+c): exit with 0 at once.
 *
 *  A DAEMON takes the first one and no other: its stop is sent to its
 *  watcher, which passes it to the child, and to the child as well (the
 *  ExecStop of the agents' units, --stop, the agent's kill-yuno of a yuno
 *  it does not know running), so a second SIGQUIT is the same stop arriving
 *  twice, not an order. Taken as an order, it was an _exit() in the middle
 *  of the orderly stop, as soon as the watcher passed the stop on: the end
 *  of the stop of the services, gobj_end(), the memory audit and the close
 *  of the logs were skipped. A daemon hung in its stop is ended by a
 *  SIGKILL: --stop's after its wait, the unit's after TimeoutStopSec,
 *  kill-yuno force=1.
 ***************************************************************************/
PRIVATE void quit_by_signal(void)
{
    static int tries = 0;

    tries++;
    daemon_mark_stop_asked();
    set_yuno_must_die();
    if(tries > 1 && !yuneta_is_daemon()) {
        _exit(0);
    }
}

/***************************************************************************
 *  yev_loop callback
 ***************************************************************************/
PRIVATE int yev_loop_callback(yev_event_h yev_event)
{
    if (!yev_event) {
        /*
         *  It's the timeout
         */
        return 0;  // don't break the loop, c_yuno is not using yev_loop_run with timeout, by now
    }

    uint32_t trace_level = gobj_global_trace_level();
    if(trace_level & (TRACE_URING)) {
        json_t *jn_flags = bits2jn_strlist(yev_flag_strings(), yev_get_flag(yev_event));
        gobj_log_debug(0, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_YEV_LOOP,
            "msg",          "%s", "yev callback",
            "msg2",         "%s", "👁💥 yev callback",
            "event type",   "%s", yev_event_type_name(yev_event),
            "state",        "%s", yev_get_state_name(yev_event),
            "result",       "%d", yev_get_result(yev_event),
            "sres",         "%s", (yev_get_result(yev_event)<0)? strerror(-yev_get_result(yev_event)):"",
            "flag",         "%j", jn_flags,
            "fd",           "%d", yev_get_fd(yev_event),
            "gbuffer",      "%p", yev_get_gbuf(yev_event),
            "p",            "%p", yev_event,
            NULL
        );
        json_decref(jn_flags);
    }

    hgobj gobj = yev_get_gobj(yev_event);
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    yev_state_t yev_state = yev_get_state(yev_event);
    switch(yev_get_type(yev_event)) {
        case YEV_READ_TYPE:
            if(yev_event == priv->yev_signal) {
                if(yev_state == YEV_ST_IDLE) {
                    priv->signal_read_failures = 0;
                    gbuffer_t *gbuf = yev_get_gbuf(yev_event);
                    size_t len = gbuffer_leftbytes(gbuf);
                    if(len == sizeof(struct signalfd_siginfo)) {
                        struct signalfd_siginfo *fdsi = gbuffer_cur_rd_pointer(gbuf);
                        if(trace_level & (TRACE_URING)) {
                            gobj_log_info(0, 0,
                                "function",     "%s", __FUNCTION__,
                                "msgset",       "%s", MSGSET_YEV_LOOP,
                                "msg",          "%s", "yev signal",
                                "msg2",         "%s", "👁💥 yev signal",
                                "signal",       "%d", fdsi->ssi_signo,
                                NULL
                            );
                        }

                        switch(fdsi->ssi_signo) {
                            case SIGALRM:
                            case SIGQUIT:
                            case SIGINT:
                                quit_by_signal();
                                break;

                            case SIGTERM:
                                /*
                                 *  A DAEMON ignores SIGTERM on purpose: its
                                 *  watcher parent ignores it too, and
                                 *  `--stop` kills with SIGQUIT then SIGKILL
                                 *  (ydaemon.c), so SIGTERM is no part of the
                                 *  stop protocol. Honouring it would let any
                                 *  stray SIGTERM — init at shutdown, a rogue
                                 *  `killall` — take a node's yunos down.
                                 *
                                 *  A FOREGROUND process is another matter: a
                                 *  CLI utility that ignores SIGTERM breaks the
                                 *  Unix contract, and `timeout` never escalates
                                 *  to SIGKILL on its own, so `timeout N
                                 *  ycommand …` hangs forever and leaves an
                                 *  immortal process behind.
                                 */
                                if(!yuneta_is_daemon()) {
                                    quit_by_signal();
                                }
                                break;

                            case SIGUSR1: {
                                uint32_t global_trace = gobj_global_trace_level2();
                                if(global_trace == 0) {
                                    gobj_set_global_trace2(TRACE_GLOBAL_LEVEL0, 1);
                                } else if(global_trace == TRACE_GLOBAL_LEVEL0) {
                                    gobj_set_global_trace2(TRACE_GLOBAL_LEVEL2, 0);
                                    gobj_set_global_trace2(TRACE_GLOBAL_LEVEL1, 1);
                                } else if(global_trace == TRACE_GLOBAL_LEVEL1) {
                                    gobj_set_global_trace2(TRACE_GLOBAL_LEVEL2, 0);
                                    gobj_set_global_trace2(TRACE_GLOBAL_LEVEL2, 1);
                                } else {
                                    gobj_set_global_trace2(TRACE_GLOBAL_LEVEL2, 0);
                                }
                                global_trace = gobj_global_trace_level2();
                                gobj_trace_msg(gobj, "======> global_trace x%08X", global_trace);
                            }
                            break;

                            case SIGUSR2: {
                                int deep_trace = gobj_get_deep_tracing();
                                if(deep_trace) {
                                    gobj_set_deep_tracing(0);
                                } else  {
                                    gobj_set_deep_tracing(1);
                                }
                            }
                            break;

                            case SIGPIPE:
                                // ignored
                            default:
                                // unexpected signal
                                break;
                        }

                    } else {
                        gobj_log_error(gobj, 0,
                            "function",     "%s", __FUNCTION__,
                            "msgset",       "%s", MSGSET_SYSTEM,
                            "msg",          "%s", "len != sizeof(struct signalfd_siginfo)",
                            "len",          "%d", len,
                            NULL
                        );
                    }

                    /*
                     *  Clear buffer
                     *  Re-arm read
                     */
                    if(gbuf) {
                        gbuffer_clear(gbuf);
                        start_reading_signals(gobj);
                    }
                } else if(gobj_is_running(gobj)) {
                    read_signals_again(gobj, yev_event);
                }

            } else {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_INTERNAL,
                    "msg",          "%s", "what event?",
                    NULL
                );
            }
            break;

        default:
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "event type NOT IMPLEMENTED",
                NULL
            );
            break;
    }

    return 0;
}

/***************************************************************************
 *      Framework Method
 ***************************************************************************/
PRIVATE void mt_create(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->publications = json_object();
    priv->busy_gobjs = json_object();
    priv->degraded_gobjs = json_object();
    priv->alert_gobjs = json_object();
    tranger2_set_store_opened_callback(store_opened);

    char role_plus_name[NAME_MAX];
    if(empty_string(gobj_yuno_name())) {
        snprintf(role_plus_name, sizeof(role_plus_name),
            "%s",
            gobj_yuno_role()
        );
    } else {
        snprintf(role_plus_name, sizeof(role_plus_name),
            "%s^%s",
            gobj_yuno_role(),
            gobj_yuno_name()
        );
    }
    gobj_write_str_attr(gobj, "yuno_role_plus_name", role_plus_name);

    /*-----------------------------------------------------*
     *  The ip lists, loaded from the persistent attrs, in
     *  the form a peer is looked up by (7.25.4 stored the
     *  entries as typed)
     *-----------------------------------------------------*/
    normalize_ip_list(gobj, "allowed_ips", TRUE);
    normalize_ip_list(gobj, "denied_ips", FALSE);

    /*--------------------------*
     *  Create the event loop
     *--------------------------*/
    if(yev_loop_create(
        gobj,
        (unsigned)gobj_read_integer_attr(gobj, "io_uring_entries"),
        (int) gobj_read_integer_attr(gobj, "keep_alive"),
        yev_loop_callback,
        &yev_loop
    )==0) {
        gobj_write_integer_attr(gobj, "io_uring_entries_done", (json_int_t)yev_get_loop_entries(yev_loop));
    }

    if (!atexit_registered) {
        atexit(remove_pid_file);
        atexit_registered = 1;
    }

    /*-----------------------------*
     *  Set scheduler priority and cpu core
     *-----------------------------*/
    int priority = (int)gobj_read_integer_attr(gobj, "sched_priority");
    int cpu_core = (int)gobj_read_integer_attr(gobj, "cpu_core");
    if(cpu_core > 0) {
        boost_process_performance(gobj, priority, cpu_core);
    }

    /*--------------------------*
     *  Set limit open files
     *--------------------------*/
    json_int_t limit_open_files = gobj_read_integer_attr(gobj, "limit_open_files");
    set_limit_open_files(gobj, limit_open_files);

    /*--------------------------*
     *      Set start time
     *--------------------------*/
    time_t now;
    time(&now);
    gobj_write_integer_attr(gobj, "start_time", now);
    priv->start_ms = time_in_milliseconds_monotonic();

    char bfdate[90];
    current_timestamp(bfdate, sizeof(bfdate));
    gobj_write_str_attr(gobj, "start_date", bfdate);

    /*--------------------------*
     *  Show attrs in start
     *--------------------------*/
    json_t *attrs = gobj_read_attrs(gobj, -1, gobj);
    gobj_mask_secret_attrs(gobj, attrs);
    gobj_trace_json(gobj, attrs, "yuno's attrs"); // Show attributes of yuno
    JSON_DECREF(attrs)

    /*--------------------------*
     *      Set i18n
     *--------------------------*/
    const char *i18n_domain = gobj_read_str_attr(gobj, "i18n_domain");
    if(!empty_string(i18n_domain)) {
        const char *i18n_dirname = gobj_read_str_attr(gobj, "i18n_dirname");
        if(!empty_string(i18n_dirname)) {
            bindtextdomain(i18n_domain, i18n_dirname);
        }
        textdomain(i18n_domain);
        const char *i18n_codeset = gobj_read_str_attr(gobj, "i18n_codeset");
        if(!empty_string(i18n_codeset)) {
            bind_textdomain_codeset(i18n_domain, i18n_codeset);
        }
    }

    /*----------------------------------------*
     *      Check user yuneta
     *----------------------------------------*/
    BOOL is_yuneta = FALSE;
#ifdef __linux__
    struct passwd *pw = yuneta_getpwuid(getuid());
    const char *username = (pw) ? pw->pw_name : "yuneta";
    is_yuneta = is_yuneta_user(username);
#endif
#ifdef ESP_PLATFORM
    is_yuneta = TRUE;
#endif
    if(!is_yuneta) {
        gobj_log_error(gobj, LOG_OPT_EXIT_ZERO,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "User or group 'yuneta' is needed to run a yuno",
            NULL
        );
        printf("User or group 'yuneta' is needed to run a yuno\n");
        exit(0);
    }
    gobj_write_str_attr(gobj, "__username__", "yuneta");

    /*------------------------*
     *  Traces
     *------------------------*/
    set_user_gclass_traces(gobj);
    set_user_gclass_no_traces(gobj);
    set_user_trace_filter(gobj);
    if(gobj_read_integer_attr(gobj, "deep_trace")) {
        gobj_set_deep_tracing((int)gobj_read_integer_attr(gobj, "deep_trace"));
    }
    if(gobj_read_integer_attr(gobj, "trace_machine_format")) {
        gobj_set_trace_machine_format((int)gobj_read_integer_attr(gobj, "trace_machine_format"));
    }

    /*------------------------*
     *  Create children
     *------------------------*/
    priv->gobj_timer = gobj_create_pure_child(gobj_name(gobj), C_TIMER0, 0, gobj);

    if(gobj_read_integer_attr(gobj, "launch_id")) {
        save_pid_in_file(gobj);
    }

    /*-------------------------------*
     *  Capture the signals to quit
     *-------------------------------*/
    capture_signals(gobj);

    SET_PRIV(timeout_periodic,      gobj_read_integer_attr)
    SET_PRIV(timeout_stats,         gobj_read_integer_attr)
    SET_PRIV(timeout_loop_blocked,  gobj_read_integer_attr)
    SET_PRIV(restart_loop_blocked,  gobj_read_bool_attr)
    SET_PRIV(timeout_flush,         gobj_read_integer_attr)
    SET_PRIV(timeout_restart,       gobj_read_integer_attr)
    SET_PRIV(timeout_cert_check,    gobj_read_integer_attr)
    SET_PRIV(cert_warn_days,        gobj_read_integer_attr)
    SET_PRIV(disk_alert_percent,    gobj_read_integer_attr)
    SET_PRIV(cert_critical_days,    gobj_read_integer_attr)
    SET_PRIV(limit_open_files,      gobj_read_integer_attr)
}

/***************************************************************************
 *      Framework Method writing
 ***************************************************************************/
PRIVATE void mt_writing(hgobj gobj, const char *path)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    IF_EQ_SET_PRIV(timeout_periodic,            gobj_read_integer_attr)
        if(gobj_is_running(gobj)) {
            set_timeout_periodic0(priv->gobj_timer, priv->timeout_periodic);
        }
    ELIF_EQ_SET_PRIV(timeout_stats,     gobj_read_integer_attr)
    ELIF_EQ_SET_PRIV(timeout_loop_blocked, gobj_read_integer_attr)
    ELIF_EQ_SET_PRIV(restart_loop_blocked, gobj_read_bool_attr)
    ELIF_EQ_SET_PRIV(timeout_flush,     gobj_read_integer_attr)
    ELIF_EQ_SET_PRIV(timeout_restart,   gobj_read_integer_attr)
        if(priv->timeout_restart > 0) {
            priv->t_restart = start_sectimer(priv->timeout_restart);
        } else {
            priv->t_restart = 0;
        }
    ELIF_EQ_SET_PRIV(timeout_cert_check, gobj_read_integer_attr)
        if(priv->timeout_cert_check > 0) {
            priv->t_cert_check = start_msectimer(priv->timeout_cert_check * 1000);
        } else {
            priv->t_cert_check = 0;
        }
    ELIF_EQ_SET_PRIV(cert_warn_days,     gobj_read_integer_attr)
    ELIF_EQ_SET_PRIV(disk_alert_percent, gobj_read_integer_attr)
    ELIF_EQ_SET_PRIV(cert_critical_days, gobj_read_integer_attr)
    END_EQ_SET_PRIV()
}

/***************************************************************************
 *      Framework Method
 ***************************************************************************/
PRIVATE int mt_start(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*
     *  Set user traces
     *  Here set gclass/gobj traces
     */
    set_user_gobj_traces(gobj);
    set_user_gobj_no_traces(gobj);

    gobj_start(priv->gobj_timer);

    set_timeout_periodic0(priv->gobj_timer, priv->timeout_periodic);

    if(priv->timeout_flush > 0) {
        priv->t_flush = start_msectimer(priv->timeout_flush);
    }
    if(priv->timeout_stats > 0) {
        priv->t_stats = start_msectimer(priv->timeout_stats);
    }
    if(priv->timeout_restart > 0) {
        priv->t_restart = start_sectimer(priv->timeout_restart);
    }
    if(priv->timeout_cert_check > 0) {
        /*
         *  The first look soon: a yuno that starts again says again its alert
         */
        priv->t_cert_check = start_msectimer(MIN(priv->timeout_cert_check, FIRST_CERT_CHECK) * 1000);
    }

    start_reading_signals(gobj);

    return 0;
}

/***************************************************************************
 *      Framework Method
 ***************************************************************************/
PRIVATE int mt_stop(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*
     *  When yuno stops, it's the death of the app
     */
    yev_stop_event(priv->yev_signal);

    gobj_stop(priv->gobj_timer);
    gobj_stop_children(gobj); //TODO WARNING efectos colaterales

    return 0;
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    yev_destroy_event(priv->yev_signal);
    priv->yev_signal = 0;
    JSON_DECREF(priv->disk_paths)
    JSON_DECREF(priv->publications)
    JSON_DECREF(priv->busy_gobjs)
    JSON_DECREF(priv->degraded_gobjs)
    JSON_DECREF(priv->alert_gobjs)
    tranger2_set_store_opened_callback(NULL);
}

/***************************************************************************
 *      Framework Method play
 *
 *  The yuno plays when its default service does. One that does not (a
 *  required attribute empty, its own mt_play says -1) is answered with -1:
 *  the yuno is not playing (list-yunos, the verdict "not playing" of
 *  check-yunos), it is degraded with the cause, and a play-yuno tries it
 *  again. Up to 7.42.3 the answer of its default service was ignored, and a
 *  yuno that did nothing was "playing" and "ok".
 ***************************************************************************/
PRIVATE int mt_play(hgobj gobj)
{
    /*
     *  This play order can come from yuneta_agent or autoplay config option or programmatic sentence
     */
    hgobj default_service = gobj_default_service();
    char service_name[NAME_MAX];    // a service can destroy itself in its play
    snprintf(service_name, sizeof(service_name), "%s", gobj_name(default_service));

    if(!gobj_is_running(default_service)) {
        // It could be defined as no autostart
        gobj_start(default_service);
    }

    BOOL started = gobj_is_running(default_service);
    int ret = started? 0:-1;    // error already logged by gobj_start(): a play would only start it again
    if(started && !gobj_is_playing(default_service)) {
        ret = gobj_play(default_service);
    }
    if(ret < 0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_OPERATIONAL,
            "msg",          "%s", "Yuno NOT playing: its default service does not play",
            "service",      "%s", service_name,
            "started",      "%d", started? 1:0,
            NULL
        );
        char detail[2*NAME_MAX];
        snprintf(detail, sizeof(detail), "the service %s did not %s: the log of the yuno has the cause",
            service_name, started? "play":"start");
        say_default_service_health(gobj, detail);
        return -1;
    }
    say_default_service_health(gobj, NULL);

    gobj_log_info(gobj, 0,
        "function",         "%s", __FUNCTION__,
        "msgset",           "%s", MSGSET_STARTUP,
        "msg",              "%s", "Playing yuno",
        "yuno_id",          "%s", gobj_read_str_attr(gobj, "yuno_id"),
        "yuno_name",        "%s", gobj_read_str_attr(gobj, "yuno_name"),
        "yuno_role",        "%s", gobj_read_str_attr(gobj, "yuno_role"),
        NULL
    );

    return 0;
}

/***************************************************************************
 *      Framework Method pause
 ***************************************************************************/
PRIVATE int mt_pause(hgobj gobj)
{
    /*
     *  This play order can come from yuneta_agent or programmatic sentence
     */
    gobj_log_info(gobj, 0,
        "function",         "%s", __FUNCTION__,
        "msgset",           "%s", MSGSET_STARTUP,
        "msg",              "%s", "Pausing yuno",
        "yuno_id",          "%s", gobj_read_str_attr(gobj, "yuno_id"),
        "yuno_name",        "%s", gobj_read_str_attr(gobj, "yuno_name"),
        "yuno_role",        "%s", gobj_read_str_attr(gobj, "yuno_role"),
        NULL
    );
    if(gobj_is_playing(gobj_default_service())) {
        gobj_pause(gobj_default_service());
    }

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
    KW_INCREF(kw)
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
 *  Basic yuno information at runtime — the equivalent of the binary's CLI
 *  flags --print-role / --version / --yuneta-version, but queryable from a
 *  running yuno (e.g. the agent itself).  Reads C_YUNO's own identity attrs,
 *  so every yuno inherits it.  Includes BOTH the yuno's own APP_VERSION
 *  ("version") and the framework YUNETA_VERSION ("yuneta_version").
 *
 *  SAME fields, SAME order as the CLI --print-role (entry_point.c): the two
 *  answer the same question and a reader compares them. The build `date`
 *  was missing here.
 ***************************************************************************/
PRIVATE json_t *cmd_print_role(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    json_t *jn_data = json_pack("{s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:O, s:O, s:O, s:O, s:o}",
        "role",              gobj_read_str_attr(gobj, "yuno_role"),
        "name",              gobj_read_str_attr(gobj, "yuno_name"),
        "alias",             gobj_read_str_attr(gobj, "yuno_tag"),
        "version",           gobj_read_str_attr(gobj, "yuno_version"),
        "date",              gobj_read_str_attr(gobj, "appDate"),
        "description",       gobj_read_str_attr(gobj, "appDesc"),
        "yuneta_version",    gobj_read_str_attr(gobj, "yuneta_version"),
        "tags",              gobj_read_json_attr(gobj, "tags"),
        "required_services", gobj_read_json_attr(gobj, "required_services"),
        "public_services",   gobj_read_json_attr(gobj, "public_services"),
        "service_descriptor",gobj_read_json_attr(gobj, "service_descriptor"),
        "build",             yuneta_build_facts()
    );

    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s %s (yuneta %s)",
            gobj_read_str_attr(gobj, "yuno_role"),
            gobj_read_str_attr(gobj, "yuno_version"),
            gobj_read_str_attr(gobj, "yuneta_version")
        ),
        0,
        jn_data,
        kw  // owned
    );
}

/***************************************************************************
 *  Shutdown this yuno, orderly.
 *
 *  The dying is NOT done here: the answer travels over the same event loop
 *  that is about to stop, so leaving it inside this handler would take the
 *  socket down with the response still in it. This arms the timer and the
 *  periodic action does the shutdown, the same way `timeout_restart` has
 *  always deferred its exit.
 *
 *  It exits with code 0, so the ydaemon watcher does not relaunch the yuno:
 *  asking for a shutdown and getting a restart would be a surprise.
 ***************************************************************************/
PRIVATE json_t *cmd_shutdown(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->t_must_die) {
        return msg_iev_build_response(
            gobj,
            0,
            json_sprintf("%s: shutdown already asked for, dying",
                gobj_yuno_role_plus_name()
            ),
            0,
            0,
            kw  // owned
        );
    }

    gobj_log_info(gobj, 0,
        "msgset",       "%s", MSGSET_STARTUP,
        "msg",          "%s", "Shutdown asked by command",
        "src",          "%s", gobj_short_name(src),
        NULL
    );

    priv->t_must_die = start_msectimer(MUST_DIE_GRACE_MS);
    daemon_mark_stop_asked();

    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: shutting down", gobj_yuno_role_plus_name()),
        0,
        0,
        kw  // owned
    );
}

/***************************************************************************
 *  Show register
 ***************************************************************************/
PRIVATE json_t *cmd_view_gclass_register(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    json_t *jn_response = build_command_response(
        gobj,
        0,
        0,
        0,
        gclass_gclass_register()
    );
    JSON_DECREF(kw)
    return jn_response;
}

/***************************************************************************
 *  Show register
 ***************************************************************************/
static const json_desc_t services_desc[] = { // HACK must match with gobj_services()
// Name             Type        Defaults    Fillspace
{"service",         "string",   "",         "40"},  // First item is the pkey
{"gclass",          "string",   "",         "20"},
{"top-service",     "boolean",  "",         "11"},
{"priority",        "int",      "",         "10"},
{"cmds",            "boolean",  "",         "10"},
{0}
};
PRIVATE json_t *cmd_view_services(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    json_t *jn_schema = json_desc_to_schema(services_desc);
    json_t *jn_response = build_command_response(
        gobj,
        0,
        0,
        jn_schema,
        gobj_services()
    );
    JSON_DECREF(kw)
    return jn_response;
}

/***************************************************************************
 *  Show register
 ***************************************************************************/
static const json_desc_t top_services_desc[] = { // HACK must match with gobj_services()
// Name             Type        Defaults    Fillspace
{"service",         "string",   "",         "40"},  // First item is the pkey
{"gclass",          "string",   "",         "20"},
{"priority",        "int",      "",         "10"},
{0}
};
PRIVATE json_t *cmd_view_top_services(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    json_t *jn_schema = json_desc_to_schema(top_services_desc);
    json_t *jn_response = build_command_response(
        gobj,
        0,
        0,
        jn_schema,
        gobj_top_services()
    );
    JSON_DECREF(kw)
    return jn_response;
}

/***************************************************************************
 *  Write a boolean attribute
 ***************************************************************************/
PRIVATE json_t *cmd_write_attr(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *gobj_name_ = kw_get_str( // __default_service__
        gobj,
        kw,
        "gobj_name",
        kw_get_str(gobj, kw, "gobj", "", 0),
        0
    );
    if(empty_string(gobj_name_)) {
        json_t *kw_response = build_command_response(
            gobj,
            -1,     // result
            json_sprintf("%s: what gobj?", gobj_yuno_role_plus_name()),
            0,      // jn_schema
            0       // jn_data
        );
        JSON_DECREF(kw)
        return kw_response;
    }

    hgobj gobj2write = gobj_find_service(gobj_name_, FALSE);
    if(!gobj2write) {
        gobj2write = gobj_find_gobj(gobj_name_);
        if (!gobj2write) {
            json_t *kw_response = build_command_response(
                gobj,
                -1,     // result
                json_sprintf("%s: gobj not found: '%s'",
                    gobj_yuno_role_plus_name(),
                    gobj_name_
                ),
                0,      // jn_schema
                0       // jn_data
            );
            JSON_DECREF(kw)
            return kw_response;
        }
    }

    const char *attribute = kw_get_str(gobj, kw, "attribute", 0, 0);
    if(empty_string(attribute)) {
        json_t *kw_response = build_command_response(
            gobj,
            -1,     // result
            json_sprintf("%s: what attribute?", gobj_yuno_role_plus_name()),
            0,      // jn_schema
            0       // jn_data
        );
        JSON_DECREF(kw)
        return kw_response;
    }

    if(!gobj_has_attr(gobj2write, attribute)) {
        json_t *kw_response = build_command_response(
            gobj,
            -1,     // result
            json_sprintf(
                "%s: attr not found: '%s'",
                gobj_short_name(gobj2write),
                attribute
            ),
            0,      // jn_schema
            0       // jn_data
        );
        JSON_DECREF(kw)
        return kw_response;
    }

    if(!gobj_is_writable_attr(gobj2write, attribute)) {
        json_t *kw_response = build_command_response(
            gobj,
            -1,     // result
            json_sprintf(
                "%s: attr not writable: '%s'",
                gobj_short_name(gobj2write),
                attribute
            ),
            0,      // jn_schema
            0       // jn_data
        );
        JSON_DECREF(kw)
        return kw_response;
    }

    const char *svalue = kw_get_str(gobj, kw, "value", 0, 0);
    if(!svalue) {
        json_t *kw_response = build_command_response(
            gobj,
            -1,     // result
            json_sprintf("%s: what value?", gobj_yuno_role_plus_name()),
            0,      // jn_schema
            0       // jn_data
        );
        JSON_DECREF(kw)
        return kw_response;
    }

    int ret = -1;
    int type = gobj_attr_type(gobj2write, attribute);
    switch(type) {
        case DTP_STRING:
            {
                ret = gobj_write_str_attr(gobj2write, attribute, svalue);
            }
            break;

        case DTP_BOOLEAN:
        case DTP_INTEGER:
        case DTP_REAL:
        case DTP_DICT:
        case DTP_LIST:
        case DTP_JSON:
            {
                /*
                 *  The text read AS the attribute's type, as the command
                 *  parser reads a parameter of that type: atoi() and
                 *  strtoll() wrote "yes" as FALSE, "abc" as 0 and "12abc"
                 *  as 12; a json took no bare word, and
                 *  a dict or a list could not be written. The
                 *  refusal never repeats the value: it may be a secret's,
                 *  and a json one was echoed whole.
                 */
                const char *why = NULL;
                json_t *jn_value = command_parameter_from_text((data_type_t)type, svalue, &why);
                if(!jn_value) {
                    const char *takes = "a json";
                    if(DTP_IS_BOOLEAN(type)) {
                        takes = "a boolean (true/false, yes/no, on/off, or an integer)";
                    } else if(DTP_IS_INTEGER(type)) {
                        takes = "an integer";
                    } else if(DTP_IS_REAL(type)) {
                        takes = "a number";
                    } else if(DTP_IS_DICT(type)) {
                        takes = "a json object";
                    } else if(DTP_IS_LIST(type)) {
                        takes = "a json array";
                    }
                    json_t *kw_response = build_command_response(
                        gobj,
                        -1,     // result
                        json_sprintf(
                            "%s: attr '%s' takes %s, not %s",
                            gobj_short_name(gobj2write),
                            attribute,
                            takes,
                            why
                        ),
                        0,      // jn_schema
                        0       // jn_data
                    );
                    JSON_DECREF(kw)
                    return kw_response;
                }
                if(DTP_IS_BOOLEAN(type)) {
                    ret = gobj_write_bool_attr(gobj2write, attribute, json_is_true(jn_value));
                    JSON_DECREF(jn_value)
                } else if(DTP_IS_INTEGER(type)) {
                    ret = gobj_write_integer_attr(gobj2write, attribute, json_integer_value(jn_value));
                    JSON_DECREF(jn_value)
                } else if(DTP_IS_REAL(type)) {
                    ret = gobj_write_real_attr(gobj2write, attribute, json_real_value(jn_value));
                    JSON_DECREF(jn_value)
                } else {
                    ret = gobj_write_new_json_attr(gobj2write, attribute, jn_value);
                }
            }
            break;

        case DTP_POINTER:
            {
                json_t *kw_response = build_command_response(
                    gobj,
                    -1,     // result
                    json_sprintf(
                        "%s: attr '%s' is a pointer: no command writes it",
                        gobj_short_name(gobj2write),
                        attribute
                    ),
                    0,      // jn_schema
                    0       // jn_data
                );
                JSON_DECREF(kw)
                return kw_response;
            }

        default:
            {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_INTERNAL,
                    "msg",          "%s", "write-attr of an attr of no known type",
                    "gobj2write",   "%s", gobj_full_name(gobj2write),
                    "attribute",    "%s", attribute,
                    "type",         "%d", type,
                    NULL
                );
            }
            break;
    }

    if(ret<0) {
        json_t *kw_response = build_command_response(
            gobj,
            -1,     // result
            json_sprintf(
                "%s: Can't write attr: '%s'",
                gobj_short_name(gobj2write),
                attribute
            ),
            0,      // jn_schema
            0       // jn_data
        );
        JSON_DECREF(kw)
        return kw_response;
    }
    /*
     *  A persistent attr is saved, and a save that fails is the answer: up
     *  to 7.25.20 the result was ignored and the command answered "done"
     *  with nothing on disk. Only a service saves (gobj_save_persistent_attrs()
     *  refuses any other gobj, with a warning, at every write).
     */
    const sdata_desc_t *desc = gobj_attr_desc(gobj2write, attribute, FALSE);
    BOOL secret = desc && (desc->flag & SDF_SECRET);
    BOOL not_persisted = FALSE;
    if(desc && (desc->flag & SDF_PERSIST) && !gobj_is_service(gobj2write)) {
        /*
         *  Written, and it says so: only a service persists its attrs.
         *  Before the save was asked anyway, and refused with a warning.
         */
        not_persisted = TRUE;
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "write-attr of a persistent attr of a gobj that is no service: not persisted",
            "gobj2write",   "%s", gobj_full_name(gobj2write),
            "attribute",    "%s", attribute,
            NULL
        );
    }
    if(desc && (desc->flag & SDF_PERSIST) && gobj_is_service(gobj2write)) {
        if(gobj_save_persistent_attrs(gobj2write, json_string(attribute)) < 0) {
            json_t *kw_response = build_command_response(
                gobj,
                -1,     // result
                json_sprintf(
                    "%s: %s written, but NOT saved (see the log)",
                    gobj_short_name(gobj2write),
                    attribute
                ),
                0,      // jn_schema
                0       // jn_data
            );
            JSON_DECREF(kw)
            return kw_response;
        }
    }
    json_t *jn_attrs = gobj_read_attrs(gobj2write, SDF_PERSIST|SDF_RD|SDF_WR|SDF_STATS|SDF_RSTATS|SDF_PSTATS, gobj);
    gobj_mask_secret_attrs(gobj2write, jn_attrs);

    json_t *kw_response = build_command_response(
        gobj,
        0,     // result
        json_sprintf(
            "%s: %s=%s done%s",
            gobj_short_name(gobj2write),
            attribute,
            secret? "********" : svalue,
            not_persisted? ", NOT persisted (only a service persists its attrs)" : ""
        ),
        0,      // jn_schema
        jn_attrs
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *  In what view-attrs answers -- {<gobj short name>: {attrs} or the value
 *  of the one attr asked} -- show the SDF_SECRET attrs of `g` masked.
 ***************************************************************************/
PRIVATE void mask_shown_attrs(hgobj g, json_t *jn_data, const char *attribute)
{
    json_t *jn_shown = json_object_get(jn_data, gobj_short_name(g));
    if(!jn_shown) {
        return;
    }
    if(empty_string(attribute)) {
        gobj_mask_secret_attrs(g, jn_shown);
        return;
    }
    /*
     *  Masked whatever its json type: empty_json() is TRUE for every number
     *  and boolean, and a "pin": 1234 was shown. Only a null or an empty
     *  string stays, as gobj_mask_secret_attrs() does.
     */
    const sdata_desc_t *desc = gobj_attr_desc(g, attribute, FALSE);
    BOOL not_set = json_is_null(jn_shown) ||
        (json_is_string(jn_shown) && json_string_length(jn_shown) == 0);
    if(desc && (desc->flag & SDF_SECRET) && !not_set) {
        json_object_set_new(jn_data, gobj_short_name(g), json_string("********"));
    }
}

/***************************************************************************
 *  The value of ONE own attr of `g`, as gobj_read_attrs() gives it with the
 *  others: asked to its mt_reading() first. gobj_read_attr() answers the
 *  stored value, that a counter kept in priv never writes. Return is yours
 ***************************************************************************/
PRIVATE json_t *read_live_attr(hgobj g, const char *attribute, hgobj src)
{
    json_t *jn_attrs = gobj_read_attrs(g, (sdata_flag_t)-1, src);
    json_t *jn_value = json_incref(json_object_get(jn_attrs, attribute));
    JSON_DECREF(jn_attrs)
    return jn_value;
}

/***************************************************************************
 *  Show a gobj's attrs
 ***************************************************************************/
PRIVATE json_t *cmd_view_attrs(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *gobj_name_ = kw_get_str( // __default_service__
        gobj,
        kw,
        "gobj_name",
        kw_get_str(gobj, kw, "gobj", "", 0),
        0
    );
    if(empty_string(gobj_name_)) {
        json_t *kw_response = build_command_response(
            gobj,
            -1,     // result
            json_sprintf("%s: what gobj?", gobj_yuno_role_plus_name()),
            0,      // jn_schema
            0       // jn_data
        );
        JSON_DECREF(kw)
        return kw_response;
    }

    hgobj gobj2read = gobj_find_service(gobj_name_, FALSE);
    if(!gobj2read) {
        gobj2read = gobj_find_gobj(gobj_name_);
        if (!gobj2read) {
            json_t *kw_response = build_command_response(
                gobj,
                -1,     // result
                json_sprintf("%s: gobj not found: '%s'",
                    gobj_yuno_role_plus_name(),
                    gobj_name_
                ),
                0,      // jn_schema
                0       // jn_data
            );
            JSON_DECREF(kw)
            return kw_response;
        }
    }

    const char *attribute = kw_get_str(gobj, kw, "attribute", 0, 0);

    json_t *jn_data = json_object();

    if(empty_string(attribute)) {
        json_object_set_new(
            jn_data,
            gobj_short_name(gobj2read),
            gobj_read_attrs(gobj2read, SDF_PERSIST|SDF_RD|SDF_WR|SDF_STATS|SDF_RSTATS|SDF_PSTATS, gobj)
        );
    } else {
        if(gobj_has_attr(gobj2read, attribute)) {
            json_object_set_new(
                jn_data,
                gobj_short_name(gobj2read),
                read_live_attr(gobj2read, attribute, gobj)
            );
        }
    }

    hgobj gobj_bottom = gobj_bottom_gobj(gobj2read);
    while(gobj_bottom) {
        if(empty_string(attribute)) {
            json_object_set_new(
                jn_data,
                gobj_short_name(gobj_bottom),
                gobj_read_attrs(gobj_bottom, SDF_PERSIST|SDF_RD|SDF_WR|SDF_STATS|SDF_RSTATS|SDF_PSTATS, gobj)
            );
        } else {
            if(gobj_has_attr(gobj_bottom, attribute)) {
                json_object_set_new(
                    jn_data,
                    gobj_short_name(gobj_bottom),
                    read_live_attr(gobj_bottom, attribute, gobj)
                );
            }
        }
        gobj_bottom = gobj_bottom_gobj(gobj_bottom);
    }

    mask_shown_attrs(gobj2read, jn_data, attribute);
    for(hgobj b = gobj_bottom_gobj(gobj2read); b; b = gobj_bottom_gobj(b)) {
        mask_shown_attrs(b, jn_data, attribute);
    }

    json_t *kw_response = build_command_response(
        gobj,
        0,      // result
        0,      // jn_comment
        0,      // jn_schema
        jn_data
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *  Show a gobj's attrs with detail
 ***************************************************************************/
PRIVATE json_t *cmd_attrs_schema(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *gobj_name_ = kw_get_str( // __default_service__
        gobj,
        kw,
        "gobj_name",
        kw_get_str(gobj, kw, "gobj", "", 0),
        0
    );
    if(empty_string(gobj_name_)) {
        json_t *kw_response = build_command_response(
            gobj,
            -1,     // result
            json_sprintf("%s: what gobj?", gobj_yuno_role_plus_name()),
            0,      // jn_schema
            0       // jn_data
        );
        JSON_DECREF(kw)
        return kw_response;
    }

    hgobj gobj2read = gobj_find_service(gobj_name_, FALSE);
    if(!gobj2read) {
        gobj2read = gobj_find_gobj(gobj_name_);
        if (!gobj2read) {
            json_t *kw_response = build_command_response(
                gobj,
                -1,     // result
                json_sprintf("%s: gobj not found: '%s'",
                    gobj_yuno_role_plus_name(),
                    gobj_name_
                ),
                0,      // jn_schema
                0       // jn_data
            );
            JSON_DECREF(kw)
            return kw_response;
        }
    }

    json_t *kw_response = build_command_response(
        gobj,
        0,      // result
        0,      // jn_comment
        0,      // jn_schema
        get_attrs_schema(gobj2read)
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_authzs(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    json_t *kw_response = build_command_response(
        gobj,
        -1,     // result
        json_sprintf("%s: Not yet implemented", gobj_yuno_role_plus_name()),
        0,      // jn_schema
        0       // jn_data
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_view_config(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    json_t *jn_data = json_deep_copy(yuneta_json_config());
    gobj_mask_secret_config(jn_data);

    json_t *kw_response = build_command_response(
        gobj,
        0,          // result
        0,          // jn_comment
        0,          // jn_schema
        jn_data     // jn_data
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_info_mem(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    json_t *jn_data = json_object();
#ifdef ESP_PLATFORM
    #include <esp_system.h>
    size_t size = esp_get_free_heap_size();
    json_add_integer(hgen, "HEAP free", size);
    json_object_set_new(jn_data, "HEAP free", json_integer(size));
#endif

    json_object_set_new(jn_data, "yuno max_system_memory", json_integer((json_int_t)get_max_system_memory()));
    json_object_set_new(jn_data, "yuno cur_system_memory", json_integer((json_int_t)get_cur_system_memory()));

    json_object_set_new(jn_data, "process_memory", get_process_memory_info());
    json_object_set_new(jn_data, "machine_memory", get_machine_memory_info());

    json_object_set_new(jn_data, "machine free mem in kb", json_integer((json_int_t)free_ram_in_kb()));

    json_t *kw_response = build_command_response(
        gobj,
        0,          // result
        0,          // jn_comment
        0,          // jn_schema
        jn_data     // jn_data
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *  Command: publish-stats
 *  The yuno sends the stats of one of its services to the requester every
 *  period, from its own periodic timer, instead of the requester asking for
 *  them again and again (the agent's watch-yuno-stats did). Each one goes
 *  as the answer to a stats request (EV_MT_STATS_ANSWER) with the routing
 *  of THIS request, so it reaches the requester as its own answers do.
 *
 *  One publication per requester and service: a new call replaces it (and
 *  renews it), stop=1 ends it, and so do its `ttl` passing without a new
 *  call (0 or -1: never) and the requester going -- a service that is no
 *  more, or a link (C_IEVENT_CLI) out of its session. The requester must be
 *  a service, found again by its name at each publication.
 *
 *      publish-stats stats_service=__yuno__ period=2000 ttl=60000
 *      publish-stats stats_service=__yuno__ stop=1
 ***************************************************************************/
#define MAX_PUBLICATIONS 64

PRIVATE json_t *cmd_publish_stats(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *stats_service = kw_get_str(gobj, kw, "stats_service", "", 0);
    const char *stats = kw_get_str(gobj, kw, "stats", "", 0);
    BOOL stop = kw_get_bool(gobj, kw, "stop", 0, 0);

    if(!src || !gobj_is_service(src)) {
        json_t *kw_response = build_command_response(
            gobj,
            -1,     // result
            json_sprintf("%s: publish-stats needs a requester that is a service",
                gobj_yuno_role_plus_name()),
            0,      // jn_schema
            0       // jn_data
        );
        JSON_DECREF(kw)
        return kw_response;
    }

    if(strlen(stats_service) > NAME_MAX) {
        json_t *kw_response = build_command_response(
            gobj,
            -1,     // result
            json_sprintf("%s: stats_service too long: '%.*s...'", gobj_yuno_role_plus_name(),
                utf8_prefix_len(stats_service, 60), stats_service),
            0,      // jn_schema
            0       // jn_data
        );
        JSON_DECREF(kw)
        return kw_response;
    }

    char key[2*NAME_MAX + 2];   // "<requester> <service>", both service names
    int key_len = snprintf(key, sizeof(key), "%s %s", gobj_name(src), stats_service);
    if(key_len < 0 || (size_t)key_len >= sizeof(key)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "the key of a publication does not fit",
            "requester",    "%s", gobj_name(src),
            NULL
        );
        json_t *kw_response = build_command_response(
            gobj,
            -1,     // result
            json_sprintf("%s: the key of the publication does not fit", gobj_yuno_role_plus_name()),
            0,      // jn_schema
            0       // jn_data
        );
        JSON_DECREF(kw)
        return kw_response;
    }

    if(stop) {
        BOOL had = json_object_get(priv->publications, key)? TRUE : FALSE;
        json_object_del(priv->publications, key);
        json_t *kw_response = build_command_response(
            gobj,
            0,      // result
            json_sprintf("%s: %s", gobj_yuno_role_plus_name(),
                had? "publish-stats stopped" : "no publish-stats to stop"),
            0,      // jn_schema
            0       // jn_data
        );
        JSON_DECREF(kw)
        return kw_response;
    }

    hgobj gobj_service = empty_string(stats_service)?
        gobj_default_service() : gobj_find_service(stats_service, FALSE);
    if(!gobj_service) {
        json_t *kw_response = build_command_response(
            gobj,
            -1,     // result
            json_sprintf("%s: Service not found: '%.*s'", gobj_yuno_role_plus_name(),
                utf8_prefix_len(stats_service, 60), stats_service),
            0,      // jn_schema
            0       // jn_data
        );
        JSON_DECREF(kw)
        return kw_response;
    }

    if(!json_object_get(priv->publications, key) &&
            json_object_size(priv->publications) >= MAX_PUBLICATIONS) {
        json_t *kw_response = build_command_response(
            gobj,
            -1,     // result
            json_sprintf("%s: too many publish-stats: %d", gobj_yuno_role_plus_name(),
                (int)json_object_size(priv->publications)),
            0,      // jn_schema
            0       // jn_data
        );
        JSON_DECREF(kw)
        return kw_response;
    }

    json_int_t period = kw_get_int(gobj, kw, "period", 2000, 0);
    if(period < priv->timeout_periodic) {
        period = priv->timeout_periodic;
    }
    json_int_t ttl = kw_has_key(kw, "ttl")?
        kw_get_int(gobj, kw, "ttl", 0, 0) : gobj_read_integer_attr(gobj, "publish_stats_ttl");

    /*
     *  The routing of this request answers every publication: kept whole,
     *  each one reverses a copy of it (msg_iev_set_back_metadata())
     */
    json_t *jn_md = kw_get_dict(gobj, kw, "__md_iev__", 0, 0);
    json_t *jn_publication = json_pack("{s:s, s:s, s:s, s:I, s:I, s:I, s:I, s:{s:o}}",
        "requester", gobj_name(src),
        "stats_service", stats_service,
        "stats", stats,
        "period", period,
        "ttl", ttl,
        "next", (json_int_t)0,     // the first one at the next tick
        "expires", (json_int_t)(ttl > 0? start_msectimer(ttl) : 0),
        "request",
            "__md_iev__", jn_md? json_incref(jn_md) : json_object()
    );
    if(!jn_publication) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "cannot build the publication",
            "key",          "%s", key,
            NULL
        );
        json_t *kw_response = build_command_response(
            gobj,
            -1,     // result
            json_sprintf("%s: cannot build the publication", gobj_yuno_role_plus_name()),
            0,      // jn_schema
            0       // jn_data
        );
        JSON_DECREF(kw)
        return kw_response;
    }
    json_object_set_new(priv->publications, key, jn_publication);

    json_t *kw_response = build_command_response(
        gobj,
        0,      // result
        json_sprintf("%s: publishing the stats of '%s' every %d ms, ttl %d ms",
            gobj_yuno_role_plus_name(),
            gobj_name(gobj_service),
            (int)period,
            (int)ttl
        ),
        0,      // jn_schema
        0       // jn_data
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *  Command: reload-certs
 *  Walk all descendant TLS listeners and invoke their 'reload-certs' command.
 ***************************************************************************/
PRIVATE json_t *cmd_reload_certs(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    int ok = 0;
    int ko = 0;
    json_t *report = json_array();

    gobj_walk_gobj_children_tree(
        gobj_yuno(),
        WALK_TOP2BOTTOM,
        cb_walk_reload_certs,
        &ok,
        &ko,
        report
    );

    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    if(priv->timeout_cert_check > 0) {
        check_cert_expiry(gobj);    // the alert of a renewed certificate is over now
    }

    json_t *jn_data = json_pack("{s:i, s:i, s:o}",
        "reloaded", ok,
        "failed",   ko,
        "details",  report
    );

    json_t *kw_response = build_command_response(
        gobj,
        ko > 0 ? -1 : 0,
        json_sprintf("%s: reloaded %d TLS listener(s), %d failed",
            gobj_yuno_role_plus_name(),
            ok,
            ko
        ),
        0,
        jn_data
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *  Command: cert-expiry-status
 *  Report cert metadata for every TLS listener in this yuno.
 ***************************************************************************/
PRIVATE json_t *cmd_cert_expiry_status(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *report = json_array();
    int min_days = 999999;

    gobj_walk_gobj_children_tree(
        gobj_yuno(),
        WALK_TOP2BOTTOM,
        cb_walk_cert_expiry,
        report,
        &min_days,
        gobj_yuno()
    );

    json_t *data = json_pack("{s:i, s:I, s:I, s:o}",
        "listeners",          (int)json_array_size(report),
        "min_days_remaining", (json_int_t)(min_days == 999999 ? -1 : min_days),
        "warn_threshold",     (json_int_t)priv->cert_warn_days,
        "details",            report
    );

    json_t *kw_response = build_command_response(gobj, 0, 0, 0, data);
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *  Show a gclass description
 ***************************************************************************/
PRIVATE json_t *cmd_view_gclass(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *gclass_name_ = kw_get_str(
        gobj,
        kw,
        "gclass_name",
        kw_get_str(gobj, kw, "gclass", "", 0),
        0
    );
    if(empty_string(gclass_name_)) {
        json_t *kw_response = build_command_response(
            gobj,
            -1,     // result
            json_sprintf("%s: what gclass?", gobj_yuno_role_plus_name()),
            0,      // jn_schema
            0       // jn_data
        );
        JSON_DECREF(kw)
        return kw_response;
    }

    hgclass gclass = 0;
    if(!empty_string(gclass_name_)) {
        gclass = gclass_find_by_name(gclass_name_);
        if(!gclass) {
            gclass = get_gclass_from_gobj(gclass_name_);
        }
    }

    if(!gclass) {
        json_t *kw_response = build_command_response(
            gobj,
            -1,     // result
            json_sprintf("%s: what gclass is '%s'?",
                gobj_yuno_role_plus_name(),
                gclass_name_
            ),
            0,      // jn_schema
            0       // jn_data
        );
        JSON_DECREF(kw)
        return kw_response;
    }

    json_t *jn_data = gclass2json(gclass);

    json_t *kw_response = build_command_response(
        gobj,
        0,          // result
        0,          // jn_comment
        0,          // jn_schema
        jn_data     // jn_data
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *  Show a gobj
 ***************************************************************************/
PRIVATE json_t *cmd_view_gobj(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *gobj_name_ = kw_get_str( // __default_service__
        gobj,
        kw,
        "gobj_name",
        kw_get_str(gobj, kw, "gobj", "", 0),
        0
    );
    if(empty_string(gobj_name_)) {
        json_t *kw_response = build_command_response(
            gobj,
            -1,     // result
            json_sprintf("%s: what gobj?", gobj_yuno_role_plus_name()),
            0,      // jn_schema
            0       // jn_data
        );
        JSON_DECREF(kw)
        return kw_response;
    }

    hgobj gobj2read = gobj_find_service(gobj_name_, FALSE);
    if(!gobj2read) {
        gobj2read = gobj_find_gobj(gobj_name_);
        if (!gobj2read) {
            json_t *kw_response = build_command_response(
                gobj,
                -1,     // result
                json_sprintf("%s: gobj not found: '%s'",
                    gobj_yuno_role_plus_name(),
                    gobj_name_
                ),
                0,      // jn_schema
                0       // jn_data
            );
            JSON_DECREF(kw)
            return kw_response;
        }
    }

    json_t *jn_data = gobj2json(gobj2read, json_object());

    json_t *kw_response = build_command_response(
        gobj,
        0,          // result
        0,          // jn_comment
        0,          // jn_schema
        jn_data     // jn_data
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_view_gobj_tree(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *gobj_name_ = kw_get_str( // __default_service__
        gobj,
        kw,
        "gobj_name",
        kw_get_str(gobj, kw, "gobj", "", 0),
        0
    );
    if(empty_string(gobj_name_)) {
        json_t *kw_response = build_command_response(
            gobj,
            -1,     // result
            json_sprintf("%s: what gobj?", gobj_yuno_role_plus_name()),
            0,      // jn_schema
            0       // jn_data
        );
        JSON_DECREF(kw)
        return kw_response;
    }

    hgobj gobj2read = gobj_find_service(gobj_name_, FALSE);
    if(!gobj2read) {
        gobj2read = gobj_find_gobj(gobj_name_);
        if (!gobj2read) {
            json_t *kw_response = build_command_response(
                gobj,
                -1,     // result
                json_sprintf("%s: gobj not found: '%s'",
                    gobj_yuno_role_plus_name(),
                    gobj_name_
                ),
                0,      // jn_schema
                0       // jn_data
            );
            JSON_DECREF(kw)
            return kw_response;
        }
    }

    json_t *jn_options = kw_get_list(gobj, kw, "options", 0, 0);
    json_t *jn_data = gobj_view_tree(gobj2read, json_incref(jn_options));

    json_t *kw_response = build_command_response(
        gobj,
        0,          // result
        0,          // jn_comment
        0,          // jn_schema
        jn_data     // jn_data
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_enable_gobj(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *gobj_name_ = kw_get_str( // __default_service__
        gobj,
        kw,
        "gobj_name",
        kw_get_str(gobj, kw, "gobj", "", 0),
        0
    );
    if(empty_string(gobj_name_)) {
        json_t *kw_response = build_command_response(
            gobj,
            -1,     // result
            json_sprintf("%s: what gobj?", gobj_yuno_role_plus_name()),
            0,      // jn_schema
            0       // jn_data
        );
        JSON_DECREF(kw)
        return kw_response;
    }

    hgobj gobj2read = gobj_find_service(gobj_name_, FALSE);
    if(!gobj2read) {
        gobj2read = gobj_find_gobj(gobj_name_);
        if (!gobj2read) {
            json_t *kw_response = build_command_response(
                gobj,
                -1,     // result
                json_sprintf("%s: gobj not found: '%s'",
                    gobj_yuno_role_plus_name(),
                    gobj_name_
                ),
                0,      // jn_schema
                0       // jn_data
            );
            JSON_DECREF(kw)
            return kw_response;
        }
    }

    gobj_enable(gobj2read);

    json_t *kw_response = build_command_response(
        gobj,
        0,          // result
        json_sprintf("%s enabled.", gobj_short_name(gobj2read)),
        0,          // jn_schema
        0       // jn_data
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_disable_gobj(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *gobj_name_ = kw_get_str( // __default_service__
        gobj,
        kw,
        "gobj_name",
        kw_get_str(gobj, kw, "gobj", "", 0),
        0
    );
    if(empty_string(gobj_name_)) {
        json_t *kw_response = build_command_response(
            gobj,
            -1,     // result
            json_sprintf("%s: what gobj?", gobj_yuno_role_plus_name()),
            0,      // jn_schema
            0       // jn_data
        );
        JSON_DECREF(kw)
        return kw_response;
    }

    hgobj gobj2read = gobj_find_service(gobj_name_, FALSE);
    if(!gobj2read) {
        gobj2read = gobj_find_gobj(gobj_name_);
        if (!gobj2read) {
            json_t *kw_response = build_command_response(
                gobj,
                -1,     // result
                json_sprintf("%s: gobj not found: '%s'",
                    gobj_yuno_role_plus_name(),
                    gobj_name_
                ),
                0,      // jn_schema
                0       // jn_data
            );
            JSON_DECREF(kw)
            return kw_response;
        }
    }

    char short_name[NAME_MAX];  // a copy: a volatil gobj can go with its stop
    snprintf(short_name, sizeof(short_name), "%s", gobj_short_name(gobj2read));
    gobj_disable(gobj2read);

    json_t *kw_response = build_command_response(
        gobj,
        0,          // result
        json_sprintf("%s disabled.", short_name),
        0,          // jn_schema
        0       // jn_data
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_list_persistent_attrs(hgobj gobj, const char* cmd, json_t* kw, hgobj src)
{
    const char *gobj_name_ = kw_get_str( // __default_service__
        gobj,
        kw,
        "gobj_name",
        kw_get_str(gobj, kw, "gobj", "", 0),
        0
    );

    hgobj gobj2read = gobj_find_service(gobj_name_, FALSE);
    if(!gobj2read) {
        gobj2read = gobj_find_gobj(gobj_name_);
    }

    const char *attribute = kw_get_str(gobj, kw, "attribute", 0, 0);
    json_t *jn_attrs = attribute?json_string(attribute):0;

    /*
     *  Inform
     */
    json_t *jn_data = gobj_list_persistent_attrs(gobj2read, jn_attrs);  // secrets masked
    json_t *kw_response = build_command_response(
        gobj,
        0,      // result
        0,      // jn_comment
        0,      // jn_schema
        jn_data
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_remove_persistent_attrs(hgobj gobj, const char* cmd, json_t* kw, hgobj src)
{
    const char *gobj_name_ = kw_get_str( // __default_service__
        gobj,
        kw,
        "gobj_name",
        kw_get_str(gobj, kw, "gobj", "", 0),
        0
    );
    if(empty_string(gobj_name_)) {
        json_t *kw_response = build_command_response(
            gobj,
            -1,     // result
            json_sprintf("%s: what gobj?", gobj_yuno_role_plus_name()),
            0,      // jn_schema
            0       // jn_data
        );
        JSON_DECREF(kw)
        return kw_response;
    }

    hgobj gobj2read = gobj_find_service(gobj_name_, FALSE);
    if(!gobj2read) {
        gobj2read = gobj_find_gobj(gobj_name_);
        if (!gobj2read) {
            json_t *kw_response = build_command_response(
                gobj,
                -1,     // result
                json_sprintf("%s: gobj not found: '%s'",
                    gobj_yuno_role_plus_name(),
                    gobj_name_
                ),
                0,      // jn_schema
                0       // jn_data
            );
            JSON_DECREF(kw)
            return kw_response;
        }
    }

    const char *attribute = kw_get_str(gobj, kw, "attribute", 0, 0);
    BOOL all = kw_get_bool(gobj, kw, "__all__", 0, KW_WILD_NUMBER);

    if(empty_string(attribute) && !all) {
        json_t *kw_response = build_command_response(
            gobj,
            -1,     // result
            json_sprintf("%s: what attribute?", gobj_yuno_role_plus_name()),
            0,      // jn_schema
            0       // jn_data
        );
        JSON_DECREF(kw)
        return kw_response;
    }
    int ret = gobj_remove_persistent_attrs(gobj2read, all?NULL:json_string(attribute));

    /*
     *  Inform
     */
    json_t *kw_response = build_command_response(
        gobj,
        ret,    // result
        0,      // jn_comment
        0,      // jn_schema
        gobj_list_persistent_attrs(gobj2read, 0) // owned
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *  Get the gclass of a gobj
 ***************************************************************************/
PRIVATE hgclass get_gclass_from_gobj(const char *gobj_name)
{
    hgobj gobj2view = gobj_find_service(gobj_name, FALSE);
    if(!gobj2view) {
        gobj2view = gobj_find_gobj(gobj_name);
        if(!gobj2view) {
            return 0;
        }
    }
    return gclass_find_by_name(gobj_gclass_name(gobj2view));
}

/***************************************************************************
 *  The `set` of a trace command (DTP_JSON): a json boolean, a json integer
 *  (a level of set-deep-trace, a format of set-machine-format), or text --
 *  TRUE / set / yes / on, FALSE / reset / no / off, or a whole integer.
 *  0 and *value; -1 when it is absent or none of them. It was read as text
 *  only, by atoi(): `set=yes` and `set=maybe` were 0 -- a reset -- and a
 *  GUI's `set: 1` was refused for not being a text.
 ***************************************************************************/
PRIVATE int trace_set_value(json_t *kw, int *value)
{
    json_t *jn_set = json_object_get(kw, "set");
    if(json_is_boolean(jn_set)) {
        *value = json_is_true(jn_set)? 1 : 0;
        return 0;
    }

    json_t *jn_read = NULL;
    if(json_is_integer(jn_set)) {
        jn_read = json_incref(jn_set);
    } else if(json_is_string(jn_set) && !empty_string(json_string_value(jn_set))) {
        const char *s = json_string_value(jn_set);
        if(strcasecmp(s, "set")==0) {
            *value = 1;
            return 0;
        }
        if(strcasecmp(s, "reset")==0) {
            *value = 0;
            return 0;
        }
        jn_read = command_parameter_from_text(DTP_INTEGER, s, NULL);
        if(!jn_read) {
            jn_read = command_parameter_from_text(DTP_BOOLEAN, s, NULL);
        }
    }
    if(!jn_read) {
        return -1;
    }
    json_int_t n = json_is_integer(jn_read)?
        json_integer_value(jn_read) : (json_is_true(jn_read)? 1 : 0);
    JSON_DECREF(jn_read)
    if(n < INT_MIN || n > INT_MAX) {
        return -1;
    }
    *value = (int)n;
    return 0;
}

/***************************************************************************
 *  Save the global trace scope WHOLE, from the levels in force.
 *
 *  A saved scope REPLACES, at start up, what main() set by default (see
 *  set_user_gclass_traces()), so it has to carry everything that must be
 *  in force, not only the level just touched -- and an empty scope is
 *  kept, because "none" is also something the user can ask for.
 ***************************************************************************/
PRIVATE int save_global_trace(
    hgobj gobj,
    BOOL persistent
)
{
    json_t *jn_trace_levels = gobj_read_json_attr(gobj, "trace_levels");
    json_object_set_new(jn_trace_levels, "__global_trace__", gobj_get_global_trace_level());

    if(persistent) {
        return gobj_save_persistent_attrs(gobj, json_string("trace_levels"));
    } else {
        return 0;
    }
}

/***************************************************************************
 *  Save the global no-trace scope WHOLE, see save_global_trace()
 ***************************************************************************/
PRIVATE int save_global_no_trace(
    hgobj gobj,
    BOOL persistent
)
{
    json_t *jn_no_trace_levels = gobj_read_json_attr(gobj, "no_trace_levels");
    json_object_set_new(jn_no_trace_levels, "__global_no_trace__", gobj_get_global_trace_no_level());

    if(persistent) {
        return gobj_save_persistent_attrs(gobj, json_string("no_trace_levels"));
    } else {
        return 0;
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int save_trace_filter(hgobj gobj, hgclass gclass_)
{
    json_t *jn_trace_levels = gobj_read_json_attr(gobj, "trace_levels");
    json_t *jn_trace_filters = gobj_get_trace_filter(gclass_);

    if(jn_trace_filters) {
        kw_set_subdict_value(
            gobj,
            jn_trace_levels,
            "__trace_filter__",
            gclass_gclass_name(gclass_),
            json_incref(jn_trace_filters)
        );
    } else {
        kw_delete_subkey(
            gobj,
            jn_trace_levels,
            "__trace_filter__",
            gclass_gclass_name(gclass_)
        );
    }

    return gobj_save_persistent_attrs(gobj, json_string("trace_levels"));
}

/***************************************************************************
 *  Save the trace scope of `name`.
 *
 *  A gclass is saved WHOLE, from its own levels in force, for the reason
 *  given in save_global_trace(). Any other name (a gobj, from
 *  reset-all-traces) keeps the level-by-level list it always had.
 ***************************************************************************/
PRIVATE int save_user_trace(
    hgobj gobj,
    const char *name,
    const char *level,
    BOOL set,
    BOOL persistent
)
{
    json_t *jn_trace_levels = gobj_read_json_attr(gobj, "trace_levels");

    hgclass gclass = gclass_find_by_name(name);
    if(gclass) {
        json_object_set_new(jn_trace_levels, name, gobj_get_gclass_trace_level2(gclass));

    } else if(!kw_has_key(jn_trace_levels, name)) {
        if(set) {
            json_object_set_new(jn_trace_levels, name, json_array());
            json_t *jn_levels = json_object_get(jn_trace_levels, name);
            json_array_append_new(jn_levels, json_string(level));
        }
    } else {
        json_t *jn_levels = json_object_get(jn_trace_levels, name);
        int idx = json_list_str_index(jn_levels, level, FALSE);
        if(!set) {
            if(idx != -1) {
                json_array_remove(jn_levels, idx);
            }
        } else {
            if(idx == -1) {
                json_array_append_new(jn_levels, json_string(level));
            }
        }
    }

    if(persistent) {
        return gobj_save_persistent_attrs(gobj, json_string("trace_levels"));
    } else {
        return 0;
    }
}

/***************************************************************************
 *  Save the no-trace scope of `name`, see save_user_trace()
 ***************************************************************************/
PRIVATE int save_user_no_trace(
    hgobj gobj,
    const char *name,
    const char *level,
    BOOL set,
    BOOL persistent
)
{
    json_t *jn_trace_no_levels = gobj_read_json_attr(gobj, "no_trace_levels");

    hgclass gclass = gclass_find_by_name(name);
    if(gclass) {
        json_object_set_new(jn_trace_no_levels, name, gobj_get_gclass_trace_no_level(gclass));

    } else if(!kw_has_key(jn_trace_no_levels, name)) {
        if(set) {
            json_object_set_new(jn_trace_no_levels, name, json_array());
            json_t *jn_levels = json_object_get(jn_trace_no_levels, name);
            json_array_append_new(jn_levels, json_string(level));
        }
    } else {
        json_t *jn_no_levels = json_object_get(jn_trace_no_levels, name);
        int idx = json_list_str_index(jn_no_levels, level, FALSE);
        if(!set) {
            if(idx != -1) {
                json_array_remove(jn_no_levels, idx);
            }
        } else {
            if(idx == -1) {
                json_array_append_new(jn_no_levels, json_string(level));
            }
        }
    }

    if(persistent) {
        return gobj_save_persistent_attrs(gobj, json_string("no_trace_levels"));
    } else {
        return 0;
    }
}

/***************************************************************************
 *  Info of global gclass' trace levels
 ***************************************************************************/
PRIVATE json_t *cmd_info_global_trace(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    /*
     *  Inform
     */
    json_t *kw_response = build_command_response(
        gobj,
        0,      // result
        0,      // jn_comment
        0,      // jn_schema
        gobj_repr_global_trace_levels()
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *  View global gclass' trace levels
 ***************************************************************************/
PRIVATE json_t *cmd_get_global_trace(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    /*
     *  Inform
     */
    json_t *kw_response = build_command_response(
        gobj,
        0,      // result
        0,      // jn_comment
        0,      // jn_schema
        gobj_get_global_trace_level()
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *  Set glocal trace level
 ***************************************************************************/
PRIVATE json_t *cmd_set_global_trace(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *level = kw_get_str(gobj, kw, "level", 0, 0);
    if(empty_string(level)) {
        json_t *kw_response = build_command_response(
            gobj,
            -1,     // result
            json_sprintf(
                "%s: what level?", gobj_yuno_role_plus_name()
            ),
            0,      // jn_schema
            0       // jn_data
        );
        JSON_DECREF(kw)
        return kw_response;
    }

    int trace;
    if(trace_set_value(kw, &trace) < 0) {
        json_t *kw_response = build_command_response(
            gobj,
            -1,     // result
            json_sprintf(
                "%s: bitmask set or re-set?", gobj_yuno_role_plus_name()
            ),
            0,      // jn_schema
            0       // jn_data
        );
        JSON_DECREF(kw)
        return kw_response;
    }

    int ret = gobj_set_global_trace(level, trace);
    if(ret==0) {
        save_global_trace(gobj, TRUE);
    }

    json_t *jn_data = gobj_get_global_trace_level();

    json_t *kw_response = build_command_response(
        gobj,
        ret,
        json_sprintf("%s: %s",
            gobj_yuno_role_plus_name(),
            (ret<0)? gobj_log_last_message():""
        ),
        0,      // jn_schema
        jn_data
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *  View global no-trace levels
 ***************************************************************************/
PRIVATE json_t *cmd_get_global_no_trace(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    json_t *kw_response = build_command_response(
        gobj,
        0,      // result
        0,      // jn_comment
        0,      // jn_schema
        gobj_get_global_trace_no_level()
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *  Set global no-trace level
 *
 *  What main() silences by default -- `timer_periodic` above all -- has
 *  to be something the user can undo, and keep undone: the scope is
 *  saved, and a saved scope replaces main()'s at the next start up.
 ***************************************************************************/
PRIVATE json_t *cmd_set_global_no_trace(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *level = kw_get_str(gobj, kw, "level", 0, 0);
    if(empty_string(level)) {
        json_t *kw_response = build_command_response(
            gobj,
            -1,     // result
            json_sprintf(
                "%s: what level?", gobj_yuno_role_plus_name()
            ),
            0,      // jn_schema
            0       // jn_data
        );
        JSON_DECREF(kw)
        return kw_response;
    }

    int trace;
    if(trace_set_value(kw, &trace) < 0) {
        json_t *kw_response = build_command_response(
            gobj,
            -1,     // result
            json_sprintf(
                "%s: bitmask set or re-set?", gobj_yuno_role_plus_name()
            ),
            0,      // jn_schema
            0       // jn_data
        );
        JSON_DECREF(kw)
        return kw_response;
    }

    int ret = gobj_set_global_no_trace(level, trace);
    if(ret==0) {
        save_global_no_trace(gobj, TRUE);
    }

    json_t *jn_data = gobj_get_global_trace_no_level();

    json_t *kw_response = build_command_response(
        gobj,
        ret,
        json_sprintf("%s: %s",
            gobj_yuno_role_plus_name(),
            (ret<0)? "global no-trace level not found":""
        ),
        0,      // jn_schema
        jn_data
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *  Info of gclass' trace levels
 ***************************************************************************/
PRIVATE json_t *cmd_info_gclass_trace(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *gclass_name_ = kw_get_str(
        gobj,
        kw,
        "gclass_name",
        kw_get_str(gobj, kw, "gclass", "", 0),
        0
    );
    if(!empty_string(gclass_name_)) {
        hgclass gclass_ = gclass_find_by_name(gclass_name_);
        if(!gclass_) {
            gclass_ = get_gclass_from_gobj(gclass_name_);
            if(!gclass_) {
                json_t *kw_response = build_command_response(
                    gobj,
                    -1,     // result
                    json_sprintf("%s: what gclass is '%s'?",
                        gobj_yuno_role_plus_name(),
                        gclass_name_
                    ),
                    0,      // jn_schema
                    0       // jn_data
                );
                JSON_DECREF(kw)
                return kw_response;
            }
            gclass_name_ = gclass_gclass_name(gclass_);
        }
    }

    /*
     *  Inform
     */
    json_t *kw_response = build_command_response(
        gobj,
        0,      // result
        0,      // jn_comment
        0,      // jn_schema
        gobj_repr_gclass_trace_levels(gclass_name_)
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *  View gclass trace
 ***************************************************************************/
PRIVATE json_t *cmd_get_gclass_trace(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *gclass_name_ = kw_get_str(
        gobj,
        kw,
        "gclass_name",
        kw_get_str(gobj, kw, "gclass", "", 0),
        0
    );

    hgclass gclass = 0;
    if(!empty_string(gclass_name_)) {
        gclass = gclass_find_by_name(gclass_name_);
        if(!gclass) {
            gclass = get_gclass_from_gobj(gclass_name_);
            if(!gclass) {
                json_t *kw_response = build_command_response(
                    gobj,
                    -1,     // result
                    json_sprintf("%s: what gclass is '%s'?",
                        gobj_yuno_role_plus_name(),
                        gclass_name_
                    ),
                    0,      // jn_schema
                    0       // jn_data
                );
                JSON_DECREF(kw)
                return kw_response;
            }
        }
    }

    /*
     *  Inform
     */
    json_t *jn_data = gobj_get_gclass_trace_level_list(gclass);
    json_t *kw_response = build_command_response(
        gobj,
        0,      // result
        json_sprintf("%s: %d gclass with some trace",
            gobj_yuno_role_plus_name(),
            (int)json_array_size(jn_data)
        ),
        0,      // jn_schema
        jn_data
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *  View gclass no-trace
 ***************************************************************************/
PRIVATE json_t *cmd_get_gclass_no_trace(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *gclass_name_ = kw_get_str(
        gobj,
        kw,
        "gclass_name",
        kw_get_str(gobj, kw, "gclass", "", 0),
        0
    );

    hgclass gclass = 0;
    if(!empty_string(gclass_name_)) {
        gclass = gclass_find_by_name(gclass_name_);
        if(!gclass) {
            gclass = get_gclass_from_gobj(gclass_name_);
            if(!gclass) {
                json_t *kw_response = build_command_response(
                    gobj,
                    -1,     // result
                    json_sprintf("%s: what gclass is '%s'?",
                        gobj_yuno_role_plus_name(),
                        gclass_name_
                    ),
                    0,      // jn_schema
                    0       // jn_data
                );
                JSON_DECREF(kw)
                return kw_response;
            }
        }
    }

    /*
     *  Inform
     */
    json_t *jn_data = gobj_get_gclass_trace_no_level_list(gclass);
    json_t *kw_response = build_command_response(
        gobj,
        0,      // result
        json_sprintf("%s: %d gclass with some no trace",
            gobj_yuno_role_plus_name(),
            (int)json_array_size(jn_data)
        ),
        0,      // jn_schema
        jn_data
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *  Set gclass trace level
 ***************************************************************************/
PRIVATE json_t *cmd_set_gclass_trace(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *gclass_name_ = kw_get_str(
        gobj,
        kw,
        "gclass_name",
        kw_get_str(gobj, kw, "gclass", "", 0),
        0
    );
    hgclass gclass = gclass_find_by_name(gclass_name_);
    if(!gclass) {
        gclass = get_gclass_from_gobj(gclass_name_);
        if(!gclass) {
            json_t *kw_response = build_command_response(
                gobj,
                -1,     // result
                json_sprintf("%s: what gclass is '%s'?",
                    gobj_yuno_role_plus_name(),
                    gclass_name_
                ),
                0,      // jn_schema
                0       // jn_data
            );
            JSON_DECREF(kw)
            return kw_response;
        }
    }

    const char *level = kw_get_str(gobj, kw, "level", 0, 0);
    if(empty_string(level)) {
        json_t *kw_response = build_command_response(
            gobj,
            -1,     // result
            json_sprintf(
                "%s: what level?", gobj_yuno_role_plus_name()
            ),
            0,      // jn_schema
            0       // jn_data
        );
        JSON_DECREF(kw)
        return kw_response;
    }

    int trace;
    if(trace_set_value(kw, &trace) < 0) {
        json_t *kw_response = build_command_response(
            gobj,
            -1,     // result
            json_sprintf(
                "%s: bitmask set or re-set?", gobj_yuno_role_plus_name()
            ),
            0,      // jn_schema
            0       // jn_data
        );
        JSON_DECREF(kw)
        return kw_response;
    }

    int ret = gobj_set_gclass_trace(gclass, level, trace);
    if(ret == 0 || trace == 0) {
        save_user_trace(gobj, gclass_gclass_name(gclass), level, trace?1:0, TRUE);
    }

    json_t *jn_data = gobj_get_gclass_trace_level(gclass);

    json_t *kw_response = build_command_response(
        gobj,
        ret,
        json_sprintf("%s: %s",
            gobj_yuno_role_plus_name(),
            (ret<0)? gobj_log_last_message():""
        ),
        0,      // jn_schema
        jn_data
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *  Set no gclass trace level
 ***************************************************************************/
PRIVATE json_t *cmd_set_no_gclass_trace(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *gclass_name_ = kw_get_str(
        gobj,
        kw,
        "gclass_name",
        kw_get_str(gobj, kw, "gclass", "", 0),
        0
    );
    hgclass gclass = gclass_find_by_name(gclass_name_);
    if(!gclass) {
        gclass = get_gclass_from_gobj(gclass_name_);
        if(!gclass) {
            json_t *kw_response = build_command_response(
                gobj,
                -1,     // result
                json_sprintf("%s: what gclass is '%s'?",
                    gobj_yuno_role_plus_name(),
                    gclass_name_
                ),
                0,      // jn_schema
                0       // jn_data
            );
            JSON_DECREF(kw)
            return kw_response;
        }
    }

    const char *level = kw_get_str(gobj, kw, "level", 0, 0);
    if(empty_string(level)) {
        json_t *kw_response = build_command_response(
            gobj,
            -1,     // result
            json_sprintf(
                "%s: what level?", gobj_yuno_role_plus_name()
            ),
            0,      // jn_schema
            0       // jn_data
        );
        JSON_DECREF(kw)
        return kw_response;
    }

    int trace;
    if(trace_set_value(kw, &trace) < 0) {
        json_t *kw_response = build_command_response(
            gobj,
            -1,     // result
            json_sprintf(
                "%s: bitmask set or re-set?", gobj_yuno_role_plus_name()
            ),
            0,      // jn_schema
            0       // jn_data
        );
        JSON_DECREF(kw)
        return kw_response;
    }

    int ret = gobj_set_gclass_no_trace(gclass, level, trace);
    if(ret == 0 || trace == 0) {
        save_user_no_trace(gobj, gclass_gclass_name(gclass), level, trace?1:0, TRUE);
    }

    json_t *jn_data = gobj_get_gclass_trace_no_level(gclass);
    json_t *kw_response = build_command_response(
        gobj,
        ret,
        0,
        0,
        jn_data
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *  View gobj trace
 ***************************************************************************/
PRIVATE json_t *cmd_get_gobj_trace(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *gobj_name_ = kw_get_str( // __default_service__
        gobj,
        kw,
        "gobj_name",
        kw_get_str(gobj, kw, "gobj", "", 0),
        0
    );
    if(empty_string(gobj_name_)) {
        json_t *kw_response = build_command_response(
            gobj,
            -1,     // result
            json_sprintf("%s: what gobj?", gobj_yuno_role_plus_name()),
            0,      // jn_schema
            0       // jn_data
        );
        JSON_DECREF(kw)
        return kw_response;
    }

    hgobj gobj2read = gobj_find_service(gobj_name_, FALSE);
    if(!gobj2read) {
        gobj2read = gobj_find_gobj(gobj_name_);
        if (!gobj2read) {
            json_t *kw_response = build_command_response(
                gobj,
                -1,     // result
                json_sprintf("%s: gobj not found: '%s'",
                    gobj_yuno_role_plus_name(),
                    gobj_name_
                ),
                0,      // jn_schema
                0       // jn_data
            );
            JSON_DECREF(kw)
            return kw_response;
        }
    }

    /*
     *  Inform
     */
    json_t *jn_data = gobj_get_gobj_trace_level_tree(gobj2read);
    json_t *kw_response = build_command_response(
        gobj,
        0,      // result
        json_sprintf("%s: %d gobjs with some trace",
            gobj_yuno_role_plus_name(),
            (int)json_array_size(jn_data)
        ),
        0,      // jn_schema
        jn_data
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *  View gobj no-trace
 ***************************************************************************/
PRIVATE json_t *cmd_get_gobj_no_trace(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *gobj_name_ = kw_get_str( // __default_service__
        gobj,
        kw,
        "gobj_name",
        kw_get_str(gobj, kw, "gobj", "", 0),
        0
    );
    if(empty_string(gobj_name_)) {
        json_t *kw_response = build_command_response(
            gobj,
            -1,     // result
            json_sprintf("%s: what gobj?", gobj_yuno_role_plus_name()),
            0,      // jn_schema
            0       // jn_data
        );
        JSON_DECREF(kw)
        return kw_response;
    }

    hgobj gobj2read = gobj_find_service(gobj_name_, FALSE);
    if(!gobj2read) {
        gobj2read = gobj_find_gobj(gobj_name_);
        if (!gobj2read) {
            json_t *kw_response = build_command_response(
                gobj,
                -1,     // result
                json_sprintf("%s: gobj not found: '%s'",
                    gobj_yuno_role_plus_name(),
                    gobj_name_
                ),
                0,      // jn_schema
                0       // jn_data
            );
            JSON_DECREF(kw)
            return kw_response;
        }
    }

    /*
     *  Inform
     */
    json_t *jn_data = gobj_get_gobj_trace_no_level_tree(gobj2read);
    json_t *kw_response = build_command_response(
        gobj,
        0,      // result
        json_sprintf("%s: %d gobjs with some no trace",
            gobj_yuno_role_plus_name(),
            (int)json_array_size(jn_data)
        ),
        0,      // jn_schema
        jn_data
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *  Set gobj trace level
 ***************************************************************************/
PRIVATE json_t *cmd_set_gobj_trace(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *gobj_name_ = kw_get_str(
        gobj,
        kw,
        "gobj_name",
        kw_get_str(gobj, kw, "gobj", "", 0),
        0
    );
    hgobj gobj2read = gobj_find_service(gobj_name_, FALSE);
    if(!gobj2read) {
        gobj2read = gobj_find_gobj(gobj_name_);
        if (!gobj2read) {
            json_t *kw_response = build_command_response(
                gobj,
                -1,     // result
                json_sprintf("%s: gobj not found: '%s'",
                    gobj_yuno_role_plus_name(),
                    gobj_name_
                ),
                0,      // jn_schema
                0       // jn_data
            );
            JSON_DECREF(kw)
            return kw_response;
        }
    }

    const char *level = kw_get_str(gobj, kw, "level", 0, 0);
    if(empty_string(level)) {
        json_t *kw_response = build_command_response(
            gobj,
            -1,     // result
            json_sprintf(
                "%s: what level?", gobj_yuno_role_plus_name()
            ),
            0,      // jn_schema
            0       // jn_data
        );
        JSON_DECREF(kw)
        return kw_response;
    }

    int trace;
    if(trace_set_value(kw, &trace) < 0) {
        json_t *kw_response = build_command_response(
            gobj,
            -1,     // result
            json_sprintf(
                "%s: bitmask set or re-set?", gobj_yuno_role_plus_name()
            ),
            0,      // jn_schema
            0       // jn_data
        );
        JSON_DECREF(kw)
        return kw_response;
    }

    KW_INCREF(kw);
    int ret = gobj_set_gobj_trace(gobj2read, level, trace?1:0, kw);
    // Only a named service is found again at start up (set_user_gobj_traces)
    if((ret == 0 || trace == 0) && gobj_is_service(gobj2read)) {
        save_user_trace(gobj, gobj_name(gobj2read), level, trace?1:0, TRUE);
    }

    json_t *jn_data = gobj_get_gobj_trace_level(gobj2read);
    json_t *kw_response = build_command_response(
        gobj,
        ret,
        json_sprintf("%s: %s",
            gobj_yuno_role_plus_name(),
            (ret<0)? gobj_log_last_message():""
        ),
        0,
        jn_data
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *  Set no gobj trace level
 ***************************************************************************/
PRIVATE json_t *cmd_set_no_gobj_trace(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *gobj_name_ = kw_get_str(
        gobj,
        kw,
        "gobj_name",
        kw_get_str(gobj, kw, "gobj", "", 0),
        0
    );
    hgobj gobj2read = gobj_find_service(gobj_name_, FALSE);
    if(!gobj2read) {
        gobj2read = gobj_find_gobj(gobj_name_);
        if (!gobj2read) {
            json_t *kw_response = build_command_response(
                gobj,
                -1,     // result
                json_sprintf("%s: gobj not found: '%s'",
                    gobj_yuno_role_plus_name(),
                    gobj_name_
                ),
                0,      // jn_schema
                0       // jn_data
            );
            JSON_DECREF(kw)
            return kw_response;
        }
    }

    const char *level = kw_get_str(gobj, kw, "level", 0, 0);
    if(empty_string(level)) {
        json_t *kw_response = build_command_response(
            gobj,
            -1,     // result
            json_sprintf(
                "%s: what level?", gobj_yuno_role_plus_name()
            ),
            0,      // jn_schema
            0       // jn_data
        );
        JSON_DECREF(kw)
        return kw_response;
    }

    int trace;
    if(trace_set_value(kw, &trace) < 0) {
        json_t *kw_response = build_command_response(
            gobj,
            -1,     // result
            json_sprintf(
                "%s: bitmask set or re-set?", gobj_yuno_role_plus_name()
            ),
            0,      // jn_schema
            0       // jn_data
        );
        JSON_DECREF(kw)
        return kw_response;
    }

    int ret = gobj_set_gobj_no_trace(gobj2read, level, trace);
    // Only a named service is found again at start up (set_user_gobj_no_traces)
    if((ret == 0 || trace == 0) && gobj_is_service(gobj2read)) {
        save_user_no_trace(gobj, gobj_name(gobj2read), level, trace?1:0, TRUE);
    }

    json_t *jn_data = gobj_get_gobj_trace_no_level(gobj2read);
    json_t *kw_response = build_command_response(
        gobj,
        ret,
        json_sprintf("%s: %s",
            gobj_yuno_role_plus_name(),
            (ret<0)? gobj_log_last_message():""
        ),
        0,
        jn_data
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_set_trace_filter(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *attr = kw_get_str(gobj, kw, "attr", 0, 0);
    const char *value = kw_get_str(gobj, kw, "value", 0, 0);
    BOOL all = kw_get_bool(gobj, kw, "all", 0, KW_WILD_NUMBER);

    int set;
    if(trace_set_value(kw, &set) < 0) {
        json_t *kw_response = build_command_response(
            gobj,
            -1,     // result
            json_sprintf(
                "%s: set or re-set?", gobj_yuno_role_plus_name()
            ),
            0,      // jn_schema
            0       // jn_data
        );
        JSON_DECREF(kw)
        return kw_response;
    }

    const char *gclass_name_ = kw_get_str(
        gobj,
        kw,
        "gclass_name",
        kw_get_str(gobj, kw, "gclass", "", 0),
        0
    );
    hgclass gclass = gclass_find_by_name(gclass_name_);
    if(!gclass) {
        gclass = get_gclass_from_gobj(gclass_name_);
        if(!gclass) {
            json_t *kw_response = build_command_response(
                gobj,
                -1,     // result
                json_sprintf("%s: what gclass is '%s'?",
                    gobj_yuno_role_plus_name(),
                    gclass_name_
                ),
                0,      // jn_schema
                0       // jn_data
            );
            JSON_DECREF(kw)
            return kw_response;
        }
    }

    if(empty_string(attr) && (set || !all)) {
        json_t *kw_response = build_command_response(
            gobj,
            -1,
            json_sprintf("%s: what attr?", gobj_yuno_role_plus_name()),
            0,
            0
        );
        JSON_DECREF(kw)
        return kw_response;
    }
    if(empty_string(value) && (set || !all)) {
        json_t *kw_response = build_command_response(
            gobj,
            -1,
            json_sprintf("%s: what value?", gobj_yuno_role_plus_name()),
            0,
            0
        );
        JSON_DECREF(kw)
        return kw_response;
    }

    int ret;
    if(set) {
        ret = gobj_add_trace_filter(gclass, attr, value);
    } else {
        // If attr is empty then remove all filters, if value is empty then remove all values of attr
        ret = gobj_remove_trace_filter(gclass, attr, value);
    }
    if(ret == 0) {
        save_trace_filter(gobj, gclass);
    }

    json_t *jn_filters = gobj_get_trace_filter(gclass); // Return is not YOURS

    json_t *kw_response = build_command_response(
        gobj,
        ret,
        json_sprintf("%s: %s",
            gobj_yuno_role_plus_name(),
            (ret<0)? gobj_log_last_message():""
        ),
        0,      // jn_schema
        json_incref(jn_filters)
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_get_trace_filter(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *gclass_name_ = kw_get_str(
        gobj,
        kw,
        "gclass_name",
        kw_get_str(gobj, kw, "gclass", "", 0),
        0
    );
    hgclass gclass = gclass_find_by_name(gclass_name_);
    if(!gclass) {
        gclass = get_gclass_from_gobj(gclass_name_);
        if(!gclass) {
            json_t *kw_response = build_command_response(
                gobj,
                -1,     // result
                json_sprintf("%s: what gclass is '%s'?",
                    gobj_yuno_role_plus_name(),
                    gclass_name_
                ),
                0,      // jn_schema
                0       // jn_data
            );
            JSON_DECREF(kw)
            return kw_response;
        }
    }

    json_t *jn_filters = gobj_get_trace_filter(gclass);

    json_t *kw_response = build_command_response(
        gobj,
        0,
        0,
        0,      // jn_schema
        json_incref(jn_filters)
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *  Reset all gclass or gobj trace levels
 ***************************************************************************/
PRIVATE json_t *cmd_reset_all_traces(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *gclass_name_ = kw_get_str(gobj, kw, "gclass", "", 0);
    const char *gobj_name_ = kw_get_str(gobj, kw, "gobj", "", 0);

    hgclass gclass = NULL;
    if(!empty_string(gclass_name_)) {
        gclass = gclass_find_by_name(gclass_name_);
        if(!gclass) {
            gclass = get_gclass_from_gobj(gclass_name_);
            if(!gclass) {
                json_t *kw_response = build_command_response(
                    gobj,
                    -1,     // result
                    json_sprintf("%s: what gclass is '%s'?",
                        gobj_yuno_role_plus_name(),
                        gclass_name_
                    ),
                    0,      // jn_schema
                    0       // jn_data
                );
                JSON_DECREF(kw)
                return kw_response;
            }
        }

        json_t *levels = gobj_get_gclass_trace_level(gclass);
        size_t idx; json_t *jn_level;
        json_array_foreach(levels, idx, jn_level) {
            const char *level = json_string_value(jn_level);
            gobj_set_gclass_trace(gclass, level, 0);
            save_user_trace(gobj, gclass_gclass_name(gclass), level, 0, FALSE);
        }
        json_decref(levels);

        gobj_save_persistent_attrs(gobj, json_string("trace_levels"));

        json_t *jn_data = gobj_get_gclass_trace_level(gclass);
        json_t *kw_response = build_command_response(
            gobj,
            0,
            0,
            0,
            jn_data
        );
        JSON_DECREF(kw)
        return kw_response;
    }

    if(!empty_string(gobj_name_)) {
        hgobj gobj2read = gobj_find_service(gobj_name_, FALSE);
        if(!gobj2read) {
            gobj2read = gobj_find_gobj(gobj_name_);
            if (!gobj2read) {
                json_t *kw_response = build_command_response(
                    gobj,
                    -1,     // result
                    json_sprintf("%s: gobj not found: '%s'",
                        gobj_yuno_role_plus_name(),
                        gobj_name_
                    ),
                    0,      // jn_schema
                    0       // jn_data
                );
                JSON_DECREF(kw)
                return kw_response;
            }
        }
        json_t *levels = gobj_get_gobj_trace_level(gobj2read);
        size_t idx; json_t *jn_level;
        json_array_foreach(levels, idx, jn_level) {
            const char *level = json_string_value(jn_level);
            gobj_set_gobj_trace(gobj2read, level, 0, 0);
            gobj_set_gclass_trace(gobj_gclass(gobj2read), level, 0);
            save_user_trace(gobj, gobj_name_, level, 0, FALSE);
        }
        json_decref(levels);
        save_user_trace(gobj, gclass_gclass_name(gobj_gclass(gobj2read)), "", 0, FALSE);

        gobj_save_persistent_attrs(gobj, json_string("trace_levels"));

        json_t *jn_data = gobj_get_gobj_trace_level(gobj2read);
        json_t *kw_response = build_command_response(
            gobj,
            0,
            0,
            0,
            jn_data
        );
        JSON_DECREF(kw)
        return kw_response;
    }

    json_t *kw_response = build_command_response(
        gobj,
        -1,
        json_sprintf("%s: What gclass or gobj?", gobj_yuno_role_plus_name()),
        0,
        0
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t* cmd_set_deep_trace(hgobj gobj, const char* cmd, json_t* kw, hgobj src)
{
    int trace;
    if(trace_set_value(kw, &trace) < 0) {
        json_t *kw_response = build_command_response(
            gobj,
            -1,     // result
            json_sprintf(
                "%s: bitmask set or re-set?", gobj_yuno_role_plus_name()
            ),
            0,      // jn_schema
            0       // jn_data
        );
        JSON_DECREF(kw)
        return kw_response;
    }

    gobj_write_integer_attr(gobj, "deep_trace", trace);
    gobj_set_deep_tracing(trace);
    gobj_save_persistent_attrs(gobj, json_string("deep_trace"));

    json_t *kw_response = build_command_response(
        gobj,
        0,
        json_sprintf(
            "%s: daemon debug set to %d", gobj_yuno_role_plus_name(), trace
        ),
        0,
        0
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t* cmd_set_trace_machine_format(hgobj gobj, const char* cmd, json_t* kw, hgobj src)
{
    int trace;
    if(trace_set_value(kw, &trace) < 0) {
        json_t *kw_response = build_command_response(
            gobj,
            -1,     // result
            json_sprintf(
                "%s: bitmask set or re-set?", gobj_yuno_role_plus_name()
            ),
            0,      // jn_schema
            0       // jn_data
        );
        JSON_DECREF(kw)
        return kw_response;
    }

    gobj_write_integer_attr(gobj, "trace_machine_format", trace);
    gobj_set_trace_machine_format(trace);
    gobj_save_persistent_attrs(gobj, json_string("trace_machine_format"));

    json_t *kw_response = build_command_response(
        gobj,
        0,
        json_sprintf(
            "%s: daemon debug set to %d", gobj_yuno_role_plus_name(), trace
        ),
        0,
        0
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_truncate_log_file(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    rotatory_truncate(0); // WARNING truncate all files
    json_t *kw_response = build_command_response(
        gobj,
        0,
        json_sprintf("%s: Truncate current log done.", gobj_yuno_role_plus_name()),
        0,
        0
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_reset_log_counters(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    gobj_log_clear_counters();
    json_t *kw_response = build_command_response(
        gobj,
        0,
        json_sprintf("%s: Log counters reset.", gobj_yuno_role_plus_name()),
        0,
        0
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_view_log_counters(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    json_t *jn_data = gobj_get_log_data();
    json_t *kw_response = build_command_response(
        gobj,
        0,
        0,
        0,
        jn_data
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_add_log_handler(hgobj gobj, const char* cmd, json_t* kw, hgobj src)
{
    const char *handler_name = kw_get_str(gobj, kw, "name", "", KW_REQUIRED);
    const char *handler_type = kw_get_str(gobj, kw, "type", "", KW_REQUIRED);
    const char *handler_options_ = kw_get_str(gobj, kw, "options", "", 0);
    log_handler_opt_t handler_options = atoi(handler_options_);
    if(!handler_options) {
        handler_options = LOG_OPT_ALL;
    }

    int added = 0;

    if(empty_string(handler_name)) {
        json_t *kw_response = build_command_response(
            gobj,
            -1,
            json_sprintf("%s: What name?", gobj_yuno_role_plus_name()),
            0,
            0
        );
        JSON_DECREF(kw)
        return kw_response;
    }

    /*-------------------------------------*
     *      Check if already exists
     *-------------------------------------*/
    if(gobj_log_exist_handler(handler_name)) {
        json_t *kw_response = build_command_response(
            gobj,
            -1,
            json_sprintf("%s: Handler already exists: %s",
                gobj_yuno_role_plus_name(),
                handler_name
            ),
            0,
            0
        );
        JSON_DECREF(kw)
        return kw_response;
    }

    if(strcmp(handler_type, "file")==0) {
        json_t *kw_response = build_command_response(
            gobj,
            -1,
            json_sprintf("%s: Handler 'file' type not allowed",
                gobj_yuno_role_plus_name()
            ),
            0,
            0
        );
        JSON_DECREF(kw)
        return kw_response;

    } else if(strcmp(handler_type, "udp")==0) {
        const char *url = kw_get_str(gobj, kw, "url", "", KW_REQUIRED);
        if(empty_string(url)) {
            json_t *kw_response = build_command_response(
                gobj,
                -1,
                json_sprintf("%s: What url?", gobj_yuno_role_plus_name()),
                0,
                0
            );
            JSON_DECREF(kw)
            return kw_response;
        }
        json_int_t bf_size = 0;                 // 0 = default 256K
        json_int_t udp_frame_size = 0;          // 0 = default 1500
        output_format_t output_format = 0;       // 0 = default OUTPUT_FORMAT_YUNETA
        const char *bindip = 0;

        KW_GET(bindip, bindip, kw_get_str)
        KW_GET(bf_size, bf_size, kw_get_int)
        KW_GET(udp_frame_size, udp_frame_size, kw_get_int)
        KW_GET(output_format, output_format, kw_get_int)

        /*
         *  Read as signed: a negative size given to a size_t is a huge one
         *  (up to 7.33.0 bf_size=-1 reserved 0 bytes, see udpc_open())
         */
        if(bf_size < 0 || bf_size > UDPC_MAX_BUFFER_SIZE ||
                udp_frame_size < 0 || udp_frame_size > UDPC_MAX_UDP_FRAME_SIZE) {
            json_t *kw_response = build_command_response(
                gobj,
                -1,
                json_sprintf(
                    "%s: bf_size (0..%d) or udp_frame_size (0..%d) out of range",
                    gobj_yuno_role_plus_name(),
                    (int)UDPC_MAX_BUFFER_SIZE,
                    (int)UDPC_MAX_UDP_FRAME_SIZE
                ),
                0,
                0
            );
            JSON_DECREF(kw)
            return kw_response;
        }

        udpc_t udpc = udpc_open(
            url,
            bindip,
            NULL,   // if_name,
            (size_t)bf_size,
            (size_t)udp_frame_size,
            output_format,
            TRUE    // exit on failure
        );
        if(udpc) {
            if(gobj_log_add_handler(handler_name, handler_type, handler_options, udpc)==0) {
                added++;
            } else {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_PARAMETER,
                    "msg",          "%s", "log_add_handler() FAILED",
                    "handler_type", "%s", handler_type,
                    "url",          "%s", url,
                    NULL
                );
                udpc_close(udpc);
            }
        } else {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "udpc_open() FAILED",
                "handler_type", "%s", handler_type,
                "url",          "%s", url,
                NULL
            );
        }
    } else {
        json_t *kw_response = build_command_response(
            gobj,
            -1,
            json_sprintf("%s: Unknown '%s' handler type.",
                gobj_yuno_role_plus_name(),
                handler_type
            ),
            0,
            0
        );
        JSON_DECREF(kw)
        return kw_response;
    }

    /*
     *  Inform
     */
    json_t *kw_response = build_command_response(
        gobj,
        added>0?0:-1,
        json_sprintf("%s: %d handlers added.", gobj_yuno_role_plus_name(), added),
        0,
        0
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_del_log_handler(hgobj gobj, const char* cmd, json_t* kw, hgobj src)
{
    const char *handler_name = kw_get_str(gobj, kw, "name", "", KW_REQUIRED);
    if(empty_string(handler_name)) {
        json_t *kw_response = build_command_response(
            gobj,
            -1,
            json_sprintf("%s: what name?", gobj_yuno_role_plus_name()),
            0,
            0
        );
        JSON_DECREF(kw)
        return kw_response;
    }
    int deletions = gobj_log_del_handler(handler_name);

    /*
     *  Inform
     */
    json_t *kw_response = build_command_response(
        gobj,
        deletions>0?0:-1,
        json_sprintf("%s: %d handlers deleted.", gobj_yuno_role_plus_name(), deletions),
        0,
        0
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_list_log_handlers(hgobj gobj, const char* cmd, json_t* kw, hgobj src)
{
    /*
     *  Inform
     */
    json_t *kw_response = build_command_response(
        gobj,
        0,
        0,
        0,
        gobj_log_list_handlers() // owned
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *  get_cpu_info()
 *
 *  Returns a json array with info about CPU cores.
 *
 *  Each object contains all fields from /proc/cpuinfo for the core.
 *
 *  Example:
 *  [
 *    {
 *      "processor": 0,
 *      "vendor_id": "GenuineIntel",
 *      "cpu family": "6",
 *      "model": "158",
 *      "model name": "Intel(R) Core(TM) i7-9700 CPU @ 3.00GHz",
 *      "stepping": "13",
 *      "microcode": "0xde",
 *      "cpu MHz": "3700.000",
 *      "cache size": "12288 KB",
 *      ...
 *    },
 *    ...
 *  ]
 ***************************************************************************/
PRIVATE json_t *cmd_info_cpus(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    json_t *jn_list = get_cpus();
    json_t *kw_response = build_command_response(
        gobj,
        0,
        json_sprintf("%s: %d cores",
            gobj_yuno_role_plus_name(),
            (int)json_array_size(jn_list)
        ),
        0,
        jn_list
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *  get_network_interfaces()
 *
 *  Returns a json array with info about network interfaces.
 *
 *  Example return:
 *  [
 *    {
 *      "name": "lo",
 *      "flags": 73,
 *      "addresses": [
 *        {
 *          "family": "AF_INET",
 *          "address": "127.0.0.1",
 *          "netmask": "255.0.0.0"
 *        },
 *        {
 *          "family": "AF_INET6",
 *          "address": "::1",
 *          "netmask": "ffff:ffff:ffff:ffff:ffff:ffff:ffff:ffff"
 *        }
 *      ]
 *    },
 *    ...
 *  ]
 ***************************************************************************/
PRIVATE json_t *cmd_info_ifs(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    json_t *jn_list = get_network_interfaces(gobj);
    json_t *kw_response = build_command_response(
        gobj,
        jn_list? 0 : -1,
        jn_list? 0 : json_sprintf("%s: cannot read the network interfaces",
            gobj_yuno_role_plus_name()),
        0,
        jn_list
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *  OS's info
 ***************************************************************************/
PRIVATE json_t *cmd_info_os(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    json_t *jn_data = json_object();

    struct utsname buf;
    if(uname(&buf) == 0) {
        json_object_set_new(jn_data, "sysname", json_string(buf.sysname));
        json_object_set_new(jn_data, "nodename", json_string(buf.nodename));
        json_object_set_new(jn_data, "release", json_string(buf.release));
        json_object_set_new(jn_data, "version", json_string(buf.version));
        json_object_set_new(jn_data, "machine", json_string(buf.machine));
    }

    json_object_set_new(jn_data, "os", get_os_info());

    json_t *kw_response = build_command_response(
        gobj,
        0,
        0,
        0,
        jn_data
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *  Uptime of the machine and of this yuno.
 *  The machine's is CLOCK_BOOTTIME, which counts a suspend (as /proc/uptime
 *  does); the yuno's is its `uptime` attr, seconds since its mt_create.
 ***************************************************************************/
PRIVATE json_t *cmd_info_uptime(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    struct timespec ts;
    if(clock_gettime(CLOCK_BOOTTIME, &ts) < 0) {
        int err = errno;    // the log may change errno
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "clock_gettime(CLOCK_BOOTTIME) FAILED",
            "errno",        "%d", err,
            "serrno",       "%s", strerror(err),
            NULL
        );
        json_t *kw_response = build_command_response(
            gobj,
            -1,
            json_sprintf("%s: cannot read the machine's uptime: %s",
                gobj_yuno_role_plus_name(), strerror(err)
            ),
            0,
            0
        );
        JSON_DECREF(kw)
        return kw_response;
    }

    time_t boot_time = time(NULL) - ts.tv_sec;
    char boot_date[90];
    t2timestamp(boot_date, sizeof(boot_date), boot_time, TRUE);

    json_t *jn_data = json_pack("{s:I, s:I, s:s, s:I, s:I, s:s}",
        "machine_uptime",       (json_int_t)ts.tv_sec,
        "machine_boot_time",    (json_int_t)boot_time,
        "machine_boot_date",    boot_date,
        "yuno_uptime",          yuno_uptime(gobj),
        "yuno_start_time",      gobj_read_integer_attr(gobj, "start_time"),
        "yuno_start_date",      gobj_read_str_attr(gobj, "start_date")
    );

    json_t *kw_response = build_command_response(
        gobj,
        0,
        0,
        0,
        jn_data
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *  The machine at once, what an operator asks of a node it does not know:
 *  its os, cpu, memory, disks, network interfaces and uptime. Sizes in
 *  bytes. A part that cannot be read is null (logged).
 ***************************************************************************/
PRIVATE json_t *cmd_info_machine(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    json_t *jn_os = get_os_info();

    json_t *jn_cpus = get_cpus();
    const char *model = "";
    json_t *jn_cpu0 = json_array_get(jn_cpus, 0);
    const char *model_keys[] = {"model name", "uarch", "cpu model", "Processor", "isa", 0};
    for(int i=0; model_keys[i] && empty_string(model); i++) {
        const char *v = json_string_value(json_object_get(jn_cpu0, model_keys[i]));
        if(v) {
            model = v;
        }
    }
    json_t *jn_cpu = json_pack("{s:s, s:i}",
        "model", model,
        "logical_cpus", (int)json_array_size(jn_cpus)
    );
    JSON_DECREF(jn_cpus)

    json_t *jn_meminfo = get_machine_memory_info();
    json_t *jn_memory = json_pack("{s:I, s:I, s:I, s:I}",
        "total",        meminfo_bytes(jn_meminfo, "MemTotal"),
        "available",    meminfo_bytes(jn_meminfo, "MemAvailable"),
        "swap_total",   meminfo_bytes(jn_meminfo, "SwapTotal"),
        "swap_free",    meminfo_bytes(jn_meminfo, "SwapFree")
    );
    JSON_DECREF(jn_meminfo)

    json_t *jn_uptime = json_null();
    struct timespec ts;
    if(clock_gettime(CLOCK_BOOTTIME, &ts) < 0) {
        int err = errno;    // the log may change errno
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "clock_gettime(CLOCK_BOOTTIME) FAILED",
            "errno",        "%d", err,
            "serrno",       "%s", strerror(err),
            NULL
        );
    } else {
        time_t boot_time = time(NULL) - ts.tv_sec;
        char boot_date[90];
        t2timestamp(boot_date, sizeof(boot_date), boot_time, TRUE);
        jn_uptime = json_pack("{s:I, s:s}",
            "seconds",      (json_int_t)ts.tv_sec,
            "boot_date",    boot_date
        );
    }

    json_t *jn_disks = get_mounted_disks(gobj);
    json_t *jn_ifs = get_network_interfaces(gobj);

    /*
     *  json_pack() frees the `o` values when it fails (a hostname that is
     *  not utf-8): what the comment needs is read before
     */
    char *pretty_name = gbmem_strdup(kw_get_str(gobj, jn_os, "pretty_name", "", 0));

    json_t *jn_data = json_pack("{s:s, s:s, s:o, s:o, s:o, s:o, s:o, s:o}",
        "hostname",     get_hostname(),
        "node_uuid",    node_uuid(),
        "os",           jn_os,
        "cpu",          jn_cpu,
        "memory",       jn_memory,
        "disks",        jn_disks? jn_disks : json_null(),
        "ifs",          jn_ifs? jn_ifs : json_null(),
        "uptime",       jn_uptime
    );
    if(!jn_data) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "info-machine: cannot build the answer",
            "hint",         "%s", "a hostname or node_uuid that is not utf-8?",
            NULL
        );
        json_t *kw_response = build_command_response(
            gobj,
            -1,
            json_sprintf("%s: cannot build the answer of info-machine (a hostname or node_uuid that is not utf-8?)",
                gobj_yuno_role_plus_name()
            ),
            0,
            0
        );
        GBMEM_FREE(pretty_name)
        JSON_DECREF(kw)
        return kw_response;
    }

    json_t *kw_response = build_command_response(
        gobj,
        0,
        json_sprintf("%s: %s, %s",
            gobj_yuno_role_plus_name(),
            get_hostname(),
            pretty_name? pretty_name : ""
        ),
        0,
        jn_data
    );
    GBMEM_FREE(pretty_name)
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *  Read a single integer from a /proc/sys sysctl file.
 *  Returns the value, or -1 if the file cannot be read.
 ***************************************************************************/
PRIVATE long read_sysctl_long(const char *path)
{
    int fd = open(path, O_RDONLY|O_CLOEXEC);
    if(fd < 0) {
        return -1;
    }
    char buf[64] = {0};
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if(n <= 0) {
        return -1;
    }
    buf[n] = 0;
    return strtol(buf, NULL, 10);
}

/***************************************************************************
 *  inotify limits + this yuno's own usage.
 *
 *  There is no kernel API to query the per-UID instance/watch counters
 *  (they only surface as EMFILE on exhaustion), so we report:
 *      - the system limits under /proc/sys/fs/inotify/
 *      - this process's own usage (get_inotify_self_usage).
 ***************************************************************************/
PRIVATE json_t *cmd_info_inotify(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    json_t *jn_data = json_object();

    json_object_set_new(jn_data, "max_user_instances",
        json_integer(read_sysctl_long("/proc/sys/fs/inotify/max_user_instances")));
    json_object_set_new(jn_data, "max_user_watches",
        json_integer(read_sysctl_long("/proc/sys/fs/inotify/max_user_watches")));
    json_object_set_new(jn_data, "max_queued_events",
        json_integer(read_sysctl_long("/proc/sys/fs/inotify/max_queued_events")));

    int self_instances = 0;
    int self_watches = 0;
    if(get_inotify_self_usage(&self_instances, &self_watches) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "get_inotify_self_usage() FAILED",
            NULL
        );
    }

    json_t *jn_self = json_object();
    json_object_set_new(jn_self, "instances", json_integer(self_instances));
    json_object_set_new(jn_self, "watches", json_integer(self_watches));
    json_object_set_new(jn_data, "self", jn_self);

    json_t *kw_response = build_command_response(
        gobj,
        0,
        json_sprintf("%s: inotify instances=%d watches=%d (max_user_instances=%ld)",
            gobj_yuno_role_plus_name(),
            self_instances,
            self_watches,
            read_sysctl_long("/proc/sys/fs/inotify/max_user_instances")
        ),
        0,
        jn_data
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t* cmd_list_allowed_ips(hgobj gobj, const char* cmd, json_t* kw, hgobj src)
{
    /*
     *  Inform
     */
    json_t *kw_response = build_command_response(
        gobj,
        0,
        0,
        0,
        json_incref(gobj_read_json_attr(gobj_yuno(), "allowed_ips"))
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t* cmd_add_allowed_ip(hgobj gobj, const char* cmd, json_t* kw, hgobj src)
{
    const char *ip = kw_get_str(gobj, kw, "ip", "", 0);
    BOOL allowed = kw_get_bool(gobj, kw, "allowed", 0, KW_WILD_NUMBER);

    if(empty_string(ip)) {
        JSON_DECREF(kw)
        return build_command_response(
            gobj,
            -1,     // result
            json_sprintf("%s: What ip?", gobj_yuno_role_plus_name()),
            0,      // jn_schema
            0       // jn_data
        );
    }
    if(!kw_has_key(kw, "allowed")) {
        JSON_DECREF(kw)
        return build_command_response(
            gobj,
            -1,     // result
            json_sprintf("%s: Allowed, TRUE or FALSE?", gobj_yuno_role_plus_name()),
            0,      // jn_schema
            0       // jn_data
        );
    }

    char canonical[NAME_MAX];
    char cause[NAME_MAX];
    if(canonical_ip(canonical, sizeof(canonical), cause, sizeof(cause), ip, TRUE)<0) {
        json_t *kw_response = build_command_response(
            gobj,
            -1,     // result
            json_sprintf("%s: %s", gobj_yuno_role_plus_name(), cause),
            0,      // jn_schema
            0       // jn_data
        );
        JSON_DECREF(kw)
        return kw_response;
    }

    add_allowed_ip(canonical, allowed);

    /*
     *  Inform
     */
    json_t *kw_response = build_command_response(
        gobj,
        0,
        strcmp(canonical, ip)!=0?
            json_sprintf("%s: '%s' stored as '%s'", gobj_yuno_role_plus_name(), ip, canonical):0,
        0,
        json_incref(gobj_read_json_attr(gobj_yuno(), "allowed_ips"))
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t* cmd_remove_allowed_ip(hgobj gobj, const char* cmd, json_t* kw, hgobj src)
{
    const char *ip = kw_get_str(gobj, kw, "ip", "", 0);
    if(empty_string(ip)) {
        JSON_DECREF(kw)
        return build_command_response(
            gobj,
            -1,     // result
            json_sprintf("%s: What ip?", gobj_yuno_role_plus_name()),
            0,      // jn_schema
            0       // jn_data
        );
    }

    char canonical[NAME_MAX];
    char cause[NAME_MAX];
    if(canonical_ip(canonical, sizeof(canonical), cause, sizeof(cause), ip, FALSE)<0) {
        json_t *kw_response = build_command_response(
            gobj,
            -1,     // result
            json_sprintf("%s: %s", gobj_yuno_role_plus_name(), cause),
            0,      // jn_schema
            0       // jn_data
        );
        JSON_DECREF(kw)
        return kw_response;
    }

    if(!json_object_get(gobj_read_json_attr(gobj_yuno(), "allowed_ips"), canonical)) {
        json_t *kw_response = build_command_response(
            gobj,
            -1,     // result
            json_sprintf("%s: ip '%s' is not in allowed_ips", gobj_yuno_role_plus_name(), canonical),
            0,      // jn_schema
            json_incref(gobj_read_json_attr(gobj_yuno(), "allowed_ips"))
        );
        JSON_DECREF(kw)
        return kw_response;
    }

    remove_allowed_ip(canonical);

    /*
     *  Inform
     */
    json_t *kw_response = build_command_response(
        gobj,
        0,
        0,
        0,
        json_incref(gobj_read_json_attr(gobj_yuno(), "allowed_ips"))
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t* cmd_list_denied_ips(hgobj gobj, const char* cmd, json_t* kw, hgobj src)
{
    /*
     *  Inform
     */
    json_t *kw_response = build_command_response(
        gobj,
        0,
        0,
        0,
        json_incref(gobj_read_json_attr(gobj_yuno(), "denied_ips"))
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t* cmd_add_denied_ip(hgobj gobj, const char* cmd, json_t* kw, hgobj src)
{
    const char *ip = kw_get_str(gobj, kw, "ip", "", 0);
    BOOL denied = kw_get_bool(gobj, kw, "denied", 0, KW_WILD_NUMBER);

    if(empty_string(ip)) {
        JSON_DECREF(kw)
        return build_command_response(
            gobj,
            -1,     // result
            json_sprintf("%s: What ip?", gobj_yuno_role_plus_name()),
            0,      // jn_schema
            0       // jn_data
        );
    }
    if(!kw_has_key(kw, "denied")) {
        JSON_DECREF(kw)
        return build_command_response(
            gobj,
            -1,     // result
            json_sprintf("%s: Denied, TRUE or FALSE?", gobj_yuno_role_plus_name()),
            0,      // jn_schema
            0       // jn_data
        );
    }

    char canonical[NAME_MAX];
    char cause[NAME_MAX];
    if(canonical_ip(canonical, sizeof(canonical), cause, sizeof(cause), ip, FALSE)<0) {
        json_t *kw_response = build_command_response(
            gobj,
            -1,     // result
            json_sprintf("%s: %s", gobj_yuno_role_plus_name(), cause),
            0,      // jn_schema
            0       // jn_data
        );
        JSON_DECREF(kw)
        return kw_response;
    }

    add_denied_ip(canonical, denied);

    /*
     *  Inform
     */
    json_t *kw_response = build_command_response(
        gobj,
        0,
        strcmp(canonical, ip)!=0?
            json_sprintf("%s: '%s' stored as '%s'", gobj_yuno_role_plus_name(), ip, canonical):0,
        0,
        json_incref(gobj_read_json_attr(gobj_yuno(), "denied_ips"))
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t* cmd_remove_denied_ip(hgobj gobj, const char* cmd, json_t* kw, hgobj src)
{
    const char *ip = kw_get_str(gobj, kw, "ip", "", 0);
    if(empty_string(ip)) {
        JSON_DECREF(kw)
        return build_command_response(
            gobj,
            -1,     // result
            json_sprintf("%s: What ip?", gobj_yuno_role_plus_name()),
            0,      // jn_schema
            0       // jn_data
        );
    }

    char canonical[NAME_MAX];
    char cause[NAME_MAX];
    if(canonical_ip(canonical, sizeof(canonical), cause, sizeof(cause), ip, FALSE)<0) {
        json_t *kw_response = build_command_response(
            gobj,
            -1,     // result
            json_sprintf("%s: %s", gobj_yuno_role_plus_name(), cause),
            0,      // jn_schema
            0       // jn_data
        );
        JSON_DECREF(kw)
        return kw_response;
    }

    if(!json_object_get(gobj_read_json_attr(gobj_yuno(), "denied_ips"), canonical)) {
        json_t *kw_response = build_command_response(
            gobj,
            -1,     // result
            json_sprintf("%s: ip '%s' is not in denied_ips", gobj_yuno_role_plus_name(), canonical),
            0,      // jn_schema
            json_incref(gobj_read_json_attr(gobj_yuno(), "denied_ips"))
        );
        JSON_DECREF(kw)
        return kw_response;
    }

    remove_denied_ip(canonical);

    /*
     *  Inform
     */
    json_t *kw_response = build_command_response(
        gobj,
        0,
        0,
        0,
        json_incref(gobj_read_json_attr(gobj_yuno(), "denied_ips"))
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t* cmd_system_schema(hgobj gobj, const char* cmd, json_t* kw, hgobj src)
{
    json_t *jn_schema = treedb_create_system_schema();

    /*
     *  Inform
     */
    json_t *kw_response = build_command_response(
        gobj,
        jn_schema?0:-1,
        jn_schema?0:json_sprintf(
            "%s: cannot parse the treedb meta-schema",
            gobj_yuno_role_plus_name()
        ),
        0,
        jn_schema
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t* cmd_global_variables(hgobj gobj, const char* cmd, json_t* kw, hgobj src)
{
    /*
     *  Inform
     */
    json_t *kw_response = build_command_response(
        gobj,
        0,
        0,
        0,
        gobj_global_variables()
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *  subs schema
 ***************************************************************************/
static const json_desc_t subs_desc[] = {
// Name             Type        Defaults    Fillspace
{"event",           "string",   "",         "28"},  // First item is the pkey
{"publisher",       "string",   "",         "30"},
{"subscriber",      "string",   "",         "30"},
{"__service__",     "string",   "",         "20"},
{"__filter__",      "json",     "",         "10"},
{"__global__",      "json",     "",         "10"},
{"flag",            "int",      "",         "6"},
{"__local__",       "json",     "",         "10"},
{"__config__",      "json",     "",         "10"},
{"renamed_ev",      "string",   "",         "10"},
{0}
};

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int cb_list_subscriptions(hgobj child, void *user_data, void *user_data2, void *user_data3)
{
    json_t *jn_list = user_data;
    gobj_event_t event = user_data2;

    json_t *jn_data = gobj_list_subscriptions(child, event, NULL, NULL);
    if(json_array_size(jn_data)) {
        json_array_extend(jn_list, jn_data);
    }
    JSON_DECREF(jn_data)
    return 0;
}

PRIVATE json_t* cmd_list_subscriptions(hgobj gobj, const char* cmd, json_t* kw, hgobj src)
{
    const char *gobj_name_ = kw_get_str( // __default_service__
        gobj,
        kw,
        "gobj_name",
        kw_get_str(gobj, kw, "gobj", "", 0),
        0
    );
    gobj_event_t event = NULL;
    json_t *kw_subs = NULL;
    hgobj subscriber = NULL;

    hgobj gobj2view = gobj_find_service(gobj_name_, FALSE);
    if(!gobj2view) {
        gobj2view = gobj_find_gobj(gobj_name_);
        if(!gobj2view) {
            json_t *kw_response = build_command_response(
                gobj,
                -1,
                json_sprintf(
                    "%s: gobj '%s' not found.", gobj_yuno_role_plus_name(), gobj_name_
                ),
                0,
                0
            );
            JSON_DECREF(kw)
            return kw_response;
        }
    }

    const char *event_name = kw_get_str(gobj, kw, "event", 0, 0); // from parameter, not a gobj_event_t
    if(!empty_string(event_name)) {
        event_type_t *event_type = gobj_find_event_type(event_name, 0, FALSE);
        if(event_type) {
            event = event_type->event_name;
        } else {
            json_t *kw_response = build_command_response(
                gobj,
                -1,
                json_sprintf(
                    "%s: event '%s' not found.", gobj_yuno_role_plus_name(), event_name
                ),
                0,
                NULL
            );
            JSON_DECREF(kw)
            return kw_response;
        }
    }

    json_t *jn_data = gobj_list_subscriptions(gobj2view, event, kw_subs, subscriber);

    BOOL tree = kw_get_bool(gobj, kw, "tree", 0, KW_WILD_NUMBER);
    if(tree) {
        gobj_walk_gobj_children_tree(
            gobj2view, WALK_TOP2BOTTOM, cb_list_subscriptions, jn_data, (void *)event, 0
        );
    }

    /*
     *  Inform
     */
    json_t *kw_response = build_command_response(
        gobj,
        0,
        0,
        json_desc_to_schema(subs_desc),
        jn_data
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *  list subscribings
 ***************************************************************************/
PRIVATE int cb_list_subscribings(hgobj child, void *user_data, void *user_data2, void *user_data3)
{
    json_t *jn_list = user_data;
    gobj_event_t event = user_data2;

    json_t *jn_data = gobj_list_subscribings(child, event, NULL, NULL);
    if(json_array_size(jn_data)) {
        json_array_extend(jn_list, jn_data);
    }
    JSON_DECREF(jn_data)
    return 0;
}

PRIVATE json_t* cmd_list_subscribings(hgobj gobj, const char* cmd, json_t* kw, hgobj src)
{
    const char *gobj_name_ = kw_get_str( // __default_service__
        gobj,
        kw,
        "gobj_name",
        kw_get_str(gobj, kw, "gobj", "", 0),
        0
    );
    gobj_event_t event = NULL;
    json_t *kw_subs = NULL;
    hgobj subscriber = NULL;

    hgobj gobj2view = gobj_find_service(gobj_name_, FALSE);
    if(!gobj2view) {
        gobj2view = gobj_find_gobj(gobj_name_);
        if(!gobj2view) {
            json_t *kw_response = build_command_response(
                gobj,
                -1,
                json_sprintf(
                    "%s: gobj '%s' not found.", gobj_yuno_role_plus_name(), gobj_name_
                ),
                0,
                NULL
            );
            JSON_DECREF(kw)
            return kw_response;
        }
    }

    const char *event_name = kw_get_str(gobj, kw, "event", 0, 0); // from parameter, not a gobj_event_t
    if(!empty_string(event_name)) {
        event_type_t *event_type = gobj_find_event_type(event_name, 0, FALSE);
        if(event_type) {
            event = event_type->event_name;
        } else {
            json_t *kw_response = build_command_response(
                gobj,
                -1,
                json_sprintf(
                    "%s: event '%s' not found.", gobj_yuno_role_plus_name(), event_name
                ),
                0,
                0
            );
            JSON_DECREF(kw)
            return kw_response;
        }
    }

    json_t *jn_data = gobj_list_subscribings(gobj2view, event, kw_subs, subscriber);

    BOOL tree = kw_get_bool(gobj, kw, "tree", 0, KW_WILD_NUMBER);
    if(tree) {
        gobj_walk_gobj_children_tree(
            gobj2view, WALK_TOP2BOTTOM, cb_list_subscribings, jn_data, (void *)event, 0
        );
    }

    /*
     *  Inform
     */
    json_t *kw_response = build_command_response(
        gobj,
        0,
        0,
        json_desc_to_schema(subs_desc),
        jn_data
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *  list commands
 ***************************************************************************/
PRIVATE json_t *get_command_info(hgobj gobj, hgclass gclass, BOOL details)
{
    json_t *gclass_desc = gclass2json(gclass);

    json_t *jn_commands = kw_get_dict_value(gobj, gclass_desc, "commands", 0, KW_REQUIRED);
    if(details) {
        json_incref(jn_commands);
        JSON_DECREF(gclass_desc)
        return jn_commands;

    } else {
        json_t *jn_data = json_array();

        int idx2; json_t *jn_command;
        json_array_foreach(jn_commands, idx2, jn_command) {
            const char *command = kw_get_str(gobj, jn_command, "command", "", KW_REQUIRED);
            if(empty_string(command)) {
                continue;
            }
            json_array_append_new(
                jn_data,
                json_string(command)
            );
        }
        JSON_DECREF(gclass_desc)
        return jn_data;
    }
}

/***************************************************************************
 *  list commands
 ***************************************************************************/
PRIVATE json_t *cmd_list_gclass_commands(hgobj gobj, const char* cmd, json_t* kw, hgobj src)
{
    const char *gclass_name = kw_get_str(
        gobj,
        kw,
        "gclass_name",
        kw_get_str(gobj, kw, "gclass", "", 0),
        0
    );
    int details = (int)kw_get_int(gobj, kw, "details", 0, 0);

    json_t *jn_data = NULL;

    if(!empty_string(gclass_name)) {
        /*
         *  Explicit gclass
         */
        hgclass gclass = gclass_find_by_name(gclass_name);
        if(!gclass) {
            gclass = get_gclass_from_gobj(gclass_name);
            if(!gclass) {
                json_t *kw_response = build_command_response(
                    gobj,
                    -1,     // result
                    json_sprintf("%s: what gclass is '%s'?",
                        gobj_yuno_role_plus_name(),
                        gclass_name
                    ),
                    0,      // jn_schema
                    0       // jn_data
                );
                JSON_DECREF(kw)
                return kw_response;
            }
        }
        json_t *jn_commands = get_command_info(gobj, gclass, details);
        jn_data = json_pack("{s:s, s:o}",
            "gclass", gclass_name,
            "commands", jn_commands
        );

    } else {
        /*
         *  All gclass
         */
        json_t *jn_gclasses = gclass_gclass_register();
        jn_data = json_array();

        int idx; json_t *jn_gclass;
        json_array_foreach(jn_gclasses, idx, jn_gclass) {
            gclass_name = kw_get_str(gobj,jn_gclass, "gclass_name", "", KW_REQUIRED);
            hgclass gclass = gclass_find_by_name(gclass_name);
            if(gclass) {
                json_t *jn_commands = get_command_info(gobj, gclass, details);
                if(json_array_size(jn_commands)) {
                    json_array_append_new(
                        jn_data,
                        json_pack("{s:s, s:o}",
                            "gclass", gclass_name,
                            "commands", jn_commands
                        )
                    );

                } else {
                    JSON_DECREF(jn_commands)
                }
            }
        }
        JSON_DECREF(jn_gclasses)
    }

    /*
     *  Inform
     */
    json_t *kw_response = build_command_response(
        gobj,
        0,      // result
        0,      // jn_comment
        0,      // jn_schema
        jn_data
    );
    JSON_DECREF(kw)
    return kw_response;
}

/***************************************************************************
 *  list commands
 ***************************************************************************/
PRIVATE json_t *cmd_list_gobj_commands(hgobj gobj, const char* cmd, json_t* kw, hgobj src)
{
    int details = (int)kw_get_int(gobj, kw, "details", 0, 0);
    BOOL bottoms = kw_get_bool(gobj, kw, "bottoms", 0, 0);

    const char *gobj_name_ = kw_get_str( // __default_service__
        gobj,
        kw,
        "gobj_name",
        kw_get_str(gobj, kw, "gobj", "", 0),
        0
    );
    if(empty_string(gobj_name_)) {
        json_t *kw_response = build_command_response(
            gobj,
            -1,     // result
            json_sprintf("%s: what gobj?", gobj_yuno_role_plus_name()),
            0,      // jn_schema
            0       // jn_data
        );
        JSON_DECREF(kw)
        return kw_response;
    }

    hgobj gobj2cmd = gobj_find_service(gobj_name_, FALSE);
    if(!gobj2cmd) {
        gobj2cmd = gobj_find_gobj(gobj_name_);
        if (!gobj2cmd) {
            json_t *kw_response = build_command_response(
                gobj,
                -1,     // result
                json_sprintf("%s: gobj not found: '%s'",
                    gobj_yuno_role_plus_name(),
                    gobj_name_
                ),
                0,      // jn_schema
                0       // jn_data
            );
            JSON_DECREF(kw)
            return kw_response;
        }
    }

    hgclass gclass = gobj_gclass(gobj2cmd);

    json_t *jn_data = json_array();

    json_t *jn_commands = get_command_info(gobj, gclass, details);
    json_array_append_new(
        jn_data,
        json_pack("{s:s, s:o}",
            "gclass", gclass_gclass_name(gclass),
            "commands", jn_commands
        )
    );

    if(bottoms) {
        hgobj gobj_bottom = gobj_bottom_gobj(gobj2cmd);
        while(gobj_bottom) {
            gclass = gobj_gclass(gobj_bottom);
            json_t *jn_commands2 = get_command_info(gobj, gclass, details);
            json_array_append_new(
                jn_data,
                json_pack("{s:s, s:o}",
                    "gclass", gclass_gclass_name(gclass),
                    "commands", jn_commands2
                )
            );

            gobj_bottom = gobj_bottom_gobj(gobj_bottom);
        }
    }

    /*
     *  Inform
     */
    json_t *kw_response = build_command_response(
        gobj,
        0,      // result
        0,      // jn_comment
        0,      // jn_schema
        jn_data
    );
    JSON_DECREF(kw)
    return kw_response;
}




                    /***************************
                     *      Local methods
                     ***************************/




/***************************************************************************
 *
 ***************************************************************************/
/***************************************************************************
 *  The network interfaces of the machine: name, flags (and `up`,
 *  `running`, `loopback`), `mac` (from AF_PACKET, when it has one) and
 *  the IPv4/IPv6 `addresses`. NULL, logged, when getifaddrs() fails.
 ***************************************************************************/
PRIVATE json_t *get_network_interfaces(hgobj gobj)
{
    struct ifaddrs *ifaddr, *ifa;

    if(getifaddrs(&ifaddr) == -1) {
        int err = errno;    // the log may change errno
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "getifaddrs() FAILED",
            "errno",        "%d", err,
            "serrno",       "%s", strerror(err),
            NULL
        );
        return NULL;
    }

    json_t *jn_list = json_array();
    json_t *jn_by_name = json_object();     // the entries of jn_list by name (a second reference)
    for(ifa = ifaddr; ifa != NULL; ifa = ifa->ifa_next) {
        if(!ifa->ifa_name) {
            continue;
        }

        json_t *jn_iface = json_object_get(jn_by_name, ifa->ifa_name);
        if(!jn_iface) {
            jn_iface = json_object();
            json_object_set_new(jn_iface, "name", json_string(ifa->ifa_name));
            json_object_set_new(jn_iface, "flags", json_integer(ifa->ifa_flags));
            json_object_set_new(jn_iface, "up", json_boolean(ifa->ifa_flags & IFF_UP));
            json_object_set_new(jn_iface, "running", json_boolean(ifa->ifa_flags & IFF_RUNNING));
            json_object_set_new(jn_iface, "loopback", json_boolean(ifa->ifa_flags & IFF_LOOPBACK));
            json_object_set_new(jn_iface, "mac", json_string(""));
            json_object_set_new(jn_iface, "addresses", json_array());
            json_array_append_new(jn_list, jn_iface);
            json_object_set(jn_by_name, ifa->ifa_name, jn_iface);  // a name not utf-8: none, as before
        }

        if(!ifa->ifa_addr) {
            continue;
        }

        if(ifa->ifa_addr->sa_family == AF_PACKET) {
            struct sockaddr_ll *ll = (struct sockaddr_ll *)ifa->ifa_addr;
            if(ll->sll_halen == 6) {
                char mac[sizeof("00:00:00:00:00:00")];
                snprintf(mac, sizeof(mac), "%02x:%02x:%02x:%02x:%02x:%02x",
                    ll->sll_addr[0], ll->sll_addr[1], ll->sll_addr[2],
                    ll->sll_addr[3], ll->sll_addr[4], ll->sll_addr[5]
                );
                json_object_set_new(jn_iface, "mac", json_string(mac));
            }
            continue;
        }

        char addr_buf[INET6_ADDRSTRLEN] = {0};
        char netmask_buf[INET6_ADDRSTRLEN] = {0};
        char broadcast_buf[INET6_ADDRSTRLEN] = {0};
        const char *family = NULL;

        if(ifa->ifa_addr->sa_family == AF_INET) {
            struct sockaddr_in *sa = (struct sockaddr_in *)ifa->ifa_addr;
            inet_ntop(AF_INET, &(sa->sin_addr), addr_buf, sizeof(addr_buf));
            family = "AF_INET";

            if(ifa->ifa_netmask) {
                struct sockaddr_in *nm = (struct sockaddr_in *)ifa->ifa_netmask;
                inet_ntop(AF_INET, &(nm->sin_addr), netmask_buf, sizeof(netmask_buf));
            }
            if(ifa->ifa_broadaddr && (ifa->ifa_flags & IFF_BROADCAST)) {
                struct sockaddr_in *ba = (struct sockaddr_in *)ifa->ifa_broadaddr;
                inet_ntop(AF_INET, &(ba->sin_addr), broadcast_buf, sizeof(broadcast_buf));
            }
        } else if(ifa->ifa_addr->sa_family == AF_INET6) {
            struct sockaddr_in6 *sa6 = (struct sockaddr_in6 *)ifa->ifa_addr;
            inet_ntop(AF_INET6, &(sa6->sin6_addr), addr_buf, sizeof(addr_buf));
            family = "AF_INET6";

            if(ifa->ifa_netmask) {
                struct sockaddr_in6 *nm6 = (struct sockaddr_in6 *)ifa->ifa_netmask;
                inet_ntop(AF_INET6, &(nm6->sin6_addr), netmask_buf, sizeof(netmask_buf));
            }
        } else {
            continue; // other families
        }

        json_t *jn_addr = json_object();
        json_object_set_new(jn_addr, "family", json_string(family));
        json_object_set_new(jn_addr, "address", json_string(addr_buf));
        if(netmask_buf[0]) {
            json_object_set_new(jn_addr, "netmask", json_string(netmask_buf));
        }
        if(broadcast_buf[0]) {
            json_object_set_new(jn_addr, "broadcast", json_string(broadcast_buf));
        }
        json_array_append_new(json_object_get(jn_iface, "addresses"), jn_addr);
    }

    JSON_DECREF(jn_by_name)
    freeifaddrs(ifaddr);
    return jn_list;
}

/***************************************************************************
 *  The disks mounted: one entry per block device (/dev/...), at the
 *  first place it is mounted (a bind mount or a btrfs subvolume is the
 *  same disk), squashfs left out (snaps). Sizes in bytes; `used` and
 *  `use_percent` as df counts them. A mount that cannot be read says why
 *  in its `error`. NULL, logged, when the mount table cannot be read.
 ***************************************************************************/
PRIVATE json_t *get_mounted_disks(hgobj gobj)
{
    FILE *fp = setmntent("/proc/self/mounts", "r");
    if(!fp) {
        int err = errno;    // the log may change errno
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "setmntent(/proc/self/mounts) FAILED",
            "errno",        "%d", err,
            "serrno",       "%s", strerror(err),
            NULL
        );
        return NULL;
    }

    json_t *jn_list = json_array();
    json_t *jn_seen = json_object();
    struct mntent mnt;
    char buf[2*PATH_MAX];
    while(getmntent_r(fp, &mnt, buf, sizeof(buf))) {
        if(strncmp(mnt.mnt_fsname, "/dev/", 5) != 0 || strcmp(mnt.mnt_type, "squashfs") == 0) {
            continue;
        }
        if(json_object_get(jn_seen, mnt.mnt_fsname)) {
            continue;   // the same disk mounted again
        }
        json_object_set_new(jn_seen, mnt.mnt_fsname, json_true());

        json_t *jn_disk = json_pack("{s:s, s:s, s:s}",
            "device", mnt.mnt_fsname,
            "mountpoint", mnt.mnt_dir,
            "fstype", mnt.mnt_type
        );
        struct statvfs st;
        if(statvfs(mnt.mnt_dir, &st) != 0) {
            json_object_set_new(jn_disk, "error", json_string(strerror(errno)));
        } else {
            json_int_t size = (json_int_t)st.f_blocks * (json_int_t)st.f_frsize;
            json_int_t available = (json_int_t)st.f_bavail * (json_int_t)st.f_frsize;
            json_int_t used = (json_int_t)(st.f_blocks - st.f_bfree) * (json_int_t)st.f_frsize;
            json_int_t usable = used + available;
            json_object_set_new(jn_disk, "size", json_integer(size));
            json_object_set_new(jn_disk, "used", json_integer(used));
            json_object_set_new(jn_disk, "available", json_integer(available));
            json_object_set_new(jn_disk, "use_percent",
                json_integer(usable > 0? (used * 100 + usable - 1) / usable : 0));
        }
        json_array_append_new(jn_list, jn_disk);
    }
    endmntent(fp);
    JSON_DECREF(jn_seen)
    return jn_list;
}

/***************************************************************************
 *  A field of get_machine_memory_info() ("32765092 kB") in bytes; 0 when
 *  it is not there.
 ***************************************************************************/
PRIVATE json_int_t meminfo_bytes(json_t *jn_meminfo, const char *key)
{
    const char *value = json_string_value(json_object_get(jn_meminfo, key));
    if(!value) {
        return 0;
    }
    return (json_int_t)strtoll(value, NULL, 10) * 1024;
}

PRIVATE json_t *get_cpus(void)
{
    json_t *jn_list = json_array();

    FILE *fp = fopen("/proc/cpuinfo", "r");
    if(!fp) {
        return jn_list;
    }

    json_t *jn_cpu = NULL;

    char line[1024];
    while(fgets(line, sizeof(line), fp)) {
        // Blank line signals end of one processor block
        if(line[0] == '\n' || line[0] == '\0') {
            if(jn_cpu) {
                json_array_append_new(jn_list, jn_cpu);
                jn_cpu = NULL;
            }
            continue;
        }

        char *saveptr = NULL;
        char *key = strtok_r(line, ":", &saveptr);
        char *value = strtok_r(NULL, "\n", &saveptr);

        if(!key || !value) {
            continue;
        }

        left_justify(key);
        left_justify(value);

        // If "processor", start a new object
        if(strcmp(key, "processor") == 0) {
            if(jn_cpu) {
                json_array_append_new(jn_list, jn_cpu);
            }
            jn_cpu = json_object();
            json_object_set_new(jn_cpu, "processor", json_integer((json_int_t)atoi(value)));
            continue;
        }

        // Add other fields as strings
        if(jn_cpu) {
            json_object_set_new(jn_cpu, key, json_string(value));
        }
    }

    // In case last processor did not end with blank line
    if(jn_cpu) {
        json_array_append_new(jn_list, jn_cpu);
    }

    fclose(fp);

    return jn_list;
}

/***************************************************************************
 *  Is the capability in the EFFECTIVE set of this process?
 *
 *  Not the bounding set (prctl PR_CAPBSET_READ): that one says what the
 *  process could ever be given, and it holds almost every capability, so a
 *  plain user passed the check and then failed the call (EPERM) on every
 *  start (up to 7.27.9).
 ***************************************************************************/
PRIVATE BOOL has_effective_capability(int cap)
{
    struct __user_cap_header_struct hdr = {
        .version = _LINUX_CAPABILITY_VERSION_3,
        .pid = 0
    };
    struct __user_cap_data_struct data[_LINUX_CAPABILITY_U32S_3];
    memset(data, 0, sizeof(data));
    if(syscall(SYS_capget, &hdr, data) < 0) {
        return FALSE;
    }
    return (data[CAP_TO_INDEX(cap)].effective & CAP_TO_MASK(cap))? TRUE : FALSE;
}

/***************************************************************************
 *  Pin the process to `cpu_core`, and, when the process has the
 *  capabilities, give it a real-time priority (SCHED_RR `priority`,
 *  CAP_SYS_NICE) and lock its memory (mlockall, CAP_IPC_LOCK). Without
 *  them only the pin applies: it is the normal case of a yuno run by a
 *  plain user, not a failure, and one INFO says what was applied.
 *
 *  A cpu that this machine does not have is a configuration error: logged,
 *  and nothing is pinned (up to 7.27.9 it was silent, and the bound let one
 *  cpu past the last through to a failing sched_setaffinity).
 ***************************************************************************/
PRIVATE void boost_process_performance(hgobj gobj, int priority, int cpu_core)
{
    /*-----------------------------*
     *  1. The cpu must exist
     *-----------------------------*/
    BOOL found = FALSE;
    json_t *jn_cpus = get_cpus();
    size_t idx; json_t *jn_cpu;
    json_array_foreach(jn_cpus, idx, jn_cpu) {
        if(kw_get_int(gobj, jn_cpu, "processor", -1, 0) == cpu_core) {
            found = TRUE;
            break;
        }
    }
    size_t n_cpus = json_array_size(jn_cpus);
    JSON_DECREF(jn_cpus)
    if(!found) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "cpu_core is not a cpu of this machine: the yuno is NOT pinned",
            "cpu_core",     "%d", cpu_core,
            "cpus",         "%d", (int)n_cpus,
            NULL
        );
        return;
    }

    /*-----------------------------*
     *  2. Set CPU affinity
     *-----------------------------*/
    cpu_set_t cpuset;
    CPU_ZERO(&cpuset);
    CPU_SET(cpu_core, &cpuset);
    if(sched_setaffinity(0, sizeof(cpu_set_t), &cpuset) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "sched_setaffinity() FAILED",
            "cpu_core",     "%d", cpu_core,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return;
    }

    /*-----------------------------*
     *  3. Real-time priority
     *-----------------------------*/
    const char *realtime = "not applied: no CAP_SYS_NICE";
    if(priority <= 0) {
        realtime = "not asked (sched_priority <= 0)";
    } else if(has_effective_capability(CAP_SYS_NICE)) {
        struct sched_param param = { .sched_priority = priority };
        if(sched_setscheduler(0, SCHED_RR, &param) < 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "sched_setscheduler() FAILED",
                "sched_priority","%d", priority,
                "errno",        "%d", errno,
                "serrno",       "%s", strerror(errno),
                NULL
            );
            realtime = "FAILED";
        } else {
            realtime = "SCHED_RR";
        }
    }

    /*-----------------------------*
     *  4. Lock the memory
     *-----------------------------*/
    const char *memlock = "not applied: no CAP_IPC_LOCK";
    if(has_effective_capability(CAP_IPC_LOCK)) {
        if(mlockall(MCL_CURRENT | MCL_FUTURE) < 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "mlockall() FAILED",
                "errno",        "%d", errno,
                "serrno",       "%s", strerror(errno),
                NULL
            );
            memlock = "FAILED";
        } else {
            memlock = "mlockall";
        }
    }

    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_STARTUP,
        "msg",          "%s", "Yuno pinned to a cpu",
        "cpu_core",     "%d", cpu_core,
        "realtime",     "%s", realtime,
        "sched_priority","%d", priority,
        "memory_lock",  "%s", memlock,
        NULL
    );
}

/***************************************************************************
 *  Seconds since the yuno's mt_create, on the monotonic clock
 ***************************************************************************/
PRIVATE json_int_t yuno_uptime(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    return (json_int_t)((time_in_milliseconds_monotonic() - priv->start_ms) / 1000);
}

/***************************************************************************
 *  get_process_memory_info()
 *
 *  Returns json object:
 *  {
 *    "VmSize": N,   // virtual size in KB
 *    "VmRSS":  N    // resident size in KB
 *  }
 ***************************************************************************/
PRIVATE json_t *get_process_memory_info(void)
{
    FILE *fp = fopen("/proc/self/status", "r");
    if(!fp) {
        return json_object();
    }

    json_t *jn_info = json_object();
    char line[512];

    while(fgets(line, sizeof(line), fp)) {
        if(strncmp(line, "VmSize:", 7) == 0) {
            left_justify(line+7);
            json_object_set_new(jn_info, "VmSize", json_string(line + 7));
        } else if(strncmp(line, "VmRSS:", 6) == 0) {
            left_justify(line+6);
            json_object_set_new(jn_info, "VmRSS", json_string(line + 6));
        }
    }

    fclose(fp);
    return jn_info;
}

/***************************************************************************
 *  get_machine_memory_info()
 *
 *  Returns json object:
 *  {
 *    "MemTotal":      N,   // total memory in KB
 *    "MemFree":       N,
 *    "MemAvailable":  N,
 *    "Buffers":       N,
 *    "Cached":        N,
 *    "SwapTotal":     N,
 *    "SwapFree":      N
 *  }
 ***************************************************************************/
PRIVATE json_t *get_machine_memory_info(void)
{
    FILE *fp = fopen("/proc/meminfo", "r");
    if(!fp) {
        return json_object();
    }

    json_t *jn_info = json_object();
    char line[512];

    while(fgets(line, sizeof(line), fp)) {
        char *p = strchr(line, ':');
        if(!p) {
            continue;
        }
        *p = 0;
        char *key = line;
        char *value = p+1;
        left_justify(key);
        left_justify(value);

        if(strcmp(key, "MemTotal") == 0) {
            json_object_set_new(jn_info, "MemTotal", json_string(value));
        } else if(strcmp(key, "MemFree") == 0) {
            json_object_set_new(jn_info, "MemFree", json_string(value));
        } else if(strcmp(key, "MemAvailable") == 0) {
            json_object_set_new(jn_info, "MemAvailable", json_string(value));
        } else if(strcmp(key, "Buffers") == 0) {
            json_object_set_new(jn_info, "Buffers", json_string(value));
        } else if(strcmp(key, "Cached") == 0) {
            json_object_set_new(jn_info, "Cached", json_string(value));
        } else if(strcmp(key, "SwapTotal") == 0) {
            json_object_set_new(jn_info, "SwapTotal", json_string(value));
        } else if(strcmp(key, "SwapFree") == 0) {
            json_object_set_new(jn_info, "SwapFree", json_string(value));
        }
    }

    fclose(fp);
    return jn_info;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int catch_signals(hgobj gobj)
{
    sigset_t mask;
    int sfd;

    // Block signals so they aren’t handled via default signal handlers
    get_yuno_signal_set(&mask);     // the set the yuno has blocked from its start

    if(sigprocmask(SIG_BLOCK, &mask, NULL) == -1) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "sigprocmask() FAILED",
            "errno",        "%d", errno,
            "strerror",     "%s", strerror(errno),
            NULL
        );
        return -1;
    }

    // Create the signalfd
    sfd = signalfd(-1, &mask, SFD_NONBLOCK | SFD_CLOEXEC);
    if(sfd == -1) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "signalfd() FAILED",
            "errno",        "%d", errno,
            "strerror",     "%s", strerror(errno),
            NULL
        );
        return -1;
    }

    // Now the caller should monitor `sfd` (e.g., with poll()/epoll()/io_uring)
    return sfd;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int capture_signals(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    int sfd = catch_signals(gobj);

    /*
     *  Alloc buffer to read
     */
    size_t len = sizeof(struct signalfd_siginfo); // signalfd_siginfo is 128 bytes
    gbuffer_t *gbuf = gbuffer_create(len, len);

    priv->yev_signal = yev_create_read_event(
        yev_loop,
        yev_loop_callback,
        gobj,
        sfd,
        gbuf
    );

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void start_reading_signals(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->t_signal_read_at_once = start_msectimer(SIGNAL_READ_AT_ONCE_MSEC);
    yev_start_event(priv->yev_signal);
}

/***************************************************************************
 *  The read of the signals ended while the yuno runs: nobody stopped it
 *  (mt_stop() stops it after the yuno is no longer running). Up to 7.28.1 it
 *  was not read again, and said nothing: from then on the yuno was deaf to
 *  every signal, a SIGQUIT did nothing, and the stop of an agent's unit
 *  timed out into a SIGKILL. Now it is said, with the cause, and read again:
 *  on the same fd while it is still a signalfd; on a new one when its fd was
 *  closed under it (that number may be another file by now, so it is not
 *  closed here). Ten failures in a row and it is no longer read, said: a
 *  read that fails at once must not loop.
 *
 *  An EAGAIN that did not come at once is no failure. system() blocks
 *  SIGCHLD, so each child it waits for wakes up the read with no signal to
 *  give, and io_uring ends the read with EAGAIN after 128 of those. Up to
 *  7.44.5 each one counted, and a yuno that called system() 1408 times with
 *  no signal between them was deaf to its signals.
 ***************************************************************************/
PRIVATE void read_signals_again(hgobj gobj, yev_event_h yev_event)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    int fd = yev_get_fd(yev_event);
    int result = yev_get_result(yev_event);

    char proc_fd[64];
    snprintf(proc_fd, sizeof(proc_fd), "/proc/self/fd/%d", fd);
    char fd_is[PATH_MAX];
    ssize_t n = readlink(proc_fd, fd_is, sizeof(fd_is) - 1);
    if(n < 0) {
        snprintf(fd_is, sizeof(fd_is), "closed");
    } else {
        fd_is[n] = 0;
    }
    BOOL is_signalfd = strstr(fd_is, "signalfd")? TRUE : FALSE;

    if(is_signalfd && result == -EAGAIN && test_msectimer(priv->t_signal_read_at_once)) {
        gbuffer_t *gbuf = yev_get_gbuf(yev_event);
        if(gbuf) {
            gbuffer_clear(gbuf);
        }
        start_reading_signals(gobj);
        return;     // not an error, see above
    }

    priv->signal_read_failures++;
    if(priv->signal_read_failures > 10) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "the read of the signals keeps failing: not read again, the yuno is deaf to its signals (stop it with SIGKILL)",
            "result",       "%d", result,
            "serrno",       "%s", (result < 0)? strerror(-result) : "",
            "fd",           "%d", fd,
            "fd_is",        "%s", fd_is,
            NULL
        );
        return;
    }

    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_SYSTEM,
        "msg",          "%s", "the read of the signals ended while the yuno runs: read again",
        "result",       "%d", result,
        "serrno",       "%s", (result < 0)? strerror(-result) : "",
        "fd",           "%d", fd,
        "fd_is",        "%s", fd_is,
        "failures",     "%d", priv->signal_read_failures,
        NULL
    );

    if(is_signalfd) {
        gbuffer_t *gbuf = yev_get_gbuf(yev_event);
        if(gbuf) {
            gbuffer_clear(gbuf);
        }
        start_reading_signals(gobj);
        return;
    }

    yev_destroy_event(yev_event);   // a read event does not close its fd
    priv->yev_signal = 0;
    capture_signals(gobj);
    if(priv->yev_signal) {
        start_reading_signals(gobj);
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void remove_pid_file(void)
{
    if(!empty_string(pidfile)) {
        unlink(pidfile);
        pidfile[0] = 0;
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int save_pid_in_file(hgobj gobj)
{
    /*
     *  Let it create the bin_path. Can exist some zombi yuno.
     */
    unsigned int pid = getpid();
    yuneta_bin_file(pidfile, sizeof(pidfile), "yuno.pid", TRUE);
    FILE *file = open_file_to_write(pidfile, 0644);    // yshutdown kills the pid that it says
    if(!file) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot write the pid file",
            "path",         "%s", pidfile,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        pidfile[0] = 0;     // nothing to remove at exit
        return -1;
    }
    fprintf(file, "%d\n", pid);
    fclose(file);
    return 0;
}

/***************************************************************************
 *  A level of a saved list of traces. Only a name is a level: the setters
 *  of the kernel read a NULL as "all of them".
 ***************************************************************************/
PRIVATE const char *saved_trace_level(hgobj gobj, const char *name, json_t *jn_level)
{
    if(!json_is_string(jn_level)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Saved trace level is not a string: ignored",
            "name",         "%s", name,
            NULL
        );
        return NULL;
    }
    return json_string_value(jn_level);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int set_user_gclass_traces(hgobj gobj)
{
    json_t *jn_trace_levels = gobj_read_json_attr(gobj, "trace_levels");
    if(!jn_trace_levels) {
        jn_trace_levels = json_object();
        gobj_write_json_attr(gobj, "trace_levels", jn_trace_levels);
        json_decref(jn_trace_levels);
    }

    /*
     *  A saved scope REPLACES what is in force. main() sets its defaults
     *  (gobj_set_global_no_trace("timer_periodic"), a gclass it wants
     *  quiet) before the yuno is created, and what the user persisted
     *  with the trace commands is what must win over them: a default the
     *  user turned off stays off. A scope is saved whole, empty included
     *  (see save_global_trace()); a scope never saved keeps main()'s.
     */
    json_t *jn_global = json_object_get(jn_trace_levels, "__global_trace__");
    if(jn_global) {
        gobj_set_global_trace2((uint32_t)-1, FALSE);
        size_t idx;
        json_t *jn_level;
        json_array_foreach(jn_global, idx, jn_level) {
            const char *level = saved_trace_level(gobj, "__global_trace__", jn_level);
            if(!level) {
                continue; // Error already logged
            }
            gobj_set_global_trace(level, TRUE);
        }
    }

    const char *key;
    json_t *jn_name;
    json_object_foreach(jn_trace_levels, key, jn_name) {
        const char *name = key;
        hgclass gclass = gclass_find_by_name(name);
        if(!gclass) {
            /*
             *  Deliberately NOT logged, against the usual no-silent-errors
             *  rule. Gclass names are typed by hand into set-gclass-trace,
             *  misspelling one is the common case rather than the exception,
             *  and logging every one on each start up buries the log in noise
             *  nobody acts on. The symptom is visible where it matters: the
             *  trace does not turn on.
             */
            continue;
        }
        if(!json_is_array(jn_name)) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "value MUST be a json list",
                "name",         "%s", name,
                NULL
            );
            continue;
        }

        gobj_set_gclass_trace(gclass, NULL, FALSE);
        size_t idx;
        json_t *jn_level;
        json_array_foreach(jn_name, idx, jn_level) {
            const char *level = saved_trace_level(gobj, name, jn_level);
            if(!level) {
                continue; // Error already logged
            }
            gobj_set_gclass_trace(gclass, level, TRUE);
        }
    }

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int set_user_gclass_no_traces(hgobj gobj)
{
    json_t *jn_trace_no_levels = gobj_read_json_attr(gobj, "no_trace_levels");
    if(!jn_trace_no_levels) {
        jn_trace_no_levels = json_object();
        gobj_write_json_attr(gobj, "no_trace_levels", jn_trace_no_levels);
        json_decref(jn_trace_no_levels);
    }

    // A saved scope REPLACES what is in force, see set_user_gclass_traces()
    json_t *jn_global = json_object_get(jn_trace_no_levels, "__global_no_trace__");
    if(jn_global) {
        gobj_set_global_no_trace2((uint32_t)-1, FALSE);
        size_t idx;
        json_t *jn_level;
        json_array_foreach(jn_global, idx, jn_level) {
            const char *level = saved_trace_level(gobj, "__global_no_trace__", jn_level);
            if(!level) {
                continue; // Error already logged
            }
            gobj_set_global_no_trace(level, TRUE);
        }
    }

    const char *key;
    json_t *jn_name;
    json_object_foreach(jn_trace_no_levels, key, jn_name) {
        const char *name = key;
        hgclass gclass = gclass_find_by_name(name);
        if(!gclass) {
            // Unknown gclass ignored on purpose, see set_user_gclass_traces()
            continue;
        }
        if(!json_is_array(jn_name)) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "value MUST be a json list",
                "name",         "%s", name,
                NULL
            );
            continue;
        }

        gobj_set_gclass_no_trace(gclass, "", FALSE);
        size_t idx;
        json_t *jn_level;
        json_array_foreach(jn_name, idx, jn_level) {
            const char *level = saved_trace_level(gobj, name, jn_level);
            if(!level) {
                continue; // Error already logged
            }
            gobj_set_gclass_no_trace(gclass, level, TRUE);
        }
    }

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int set_user_trace_filter(hgobj gobj)
{
    json_t *jn_trace_levels = gobj_read_json_attr(gobj, "trace_levels");
    if(!jn_trace_levels) {
        jn_trace_levels = json_object();
        gobj_write_json_attr(gobj, "trace_levels", jn_trace_levels);
        json_decref(jn_trace_levels);
    }

    json_t *jn_trace_filters = kw_get_dict(
        gobj,
        jn_trace_levels, "__trace_filter__", 0, 0
    );

    const char *key;
    json_t *jn_trace_filter;
    json_object_foreach(jn_trace_filters, key, jn_trace_filter) {
        const char *name = key;
        hgclass gclass = gclass_find_by_name(name);
        if(!gclass) {
            // Unknown gclass ignored on purpose, see set_user_gclass_traces()
            continue;
        }
        if(!json_is_object(jn_trace_filter)) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "filter MUST be a json object",
                "name",         "%s", name,
                NULL
            );
            continue;
        }

        gobj_load_trace_filter(gclass, json_incref(jn_trace_filter));
    }

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int set_user_gobj_traces(hgobj gobj)
{
    json_t *jn_trace_levels = gobj_read_json_attr(gobj, "trace_levels");
    if(!jn_trace_levels) {
        jn_trace_levels = json_object();
        gobj_write_json_attr(gobj, "trace_levels", jn_trace_levels);
        json_decref(jn_trace_levels);
    }

    json_t *jn_global = json_object_get(jn_trace_levels, "__global_trace__");
    if(jn_global) {
        size_t idx;
        json_t *jn_level;
        json_array_foreach(jn_global, idx, jn_level) {
            const char *level = saved_trace_level(gobj, "__global_trace__", jn_level);
            if(!level) {
                continue; // Error already logged
            }
            gobj_set_global_trace(level, TRUE);
        }
    }

    BOOL save = FALSE;
    const char *key;
    json_t *jn_name;
    void *n;
    json_object_foreach_safe(jn_trace_levels, n, key, jn_name) {
        const char *name = key;
        if(empty_string(name)) {
            continue;
        }
        if(strcmp(name, "__yuno__")==0) {
            continue;
        }
        if(strcmp(name, "__root__")==0) {
            continue;
        }
        if(strcmp(name, "__global_trace__")==0) {
            continue;
        }
        if(strcmp(name, "__trace_filter__")==0) {
            continue;
        }

        hgclass gclass = 0;
        hgobj namedgobj = 0;
        gclass = gclass_find_by_name(name);
        if(!gclass) { // Check gclass to check if no gclass and no gobj
            namedgobj = gobj_find_service(name, FALSE);
            if(!namedgobj) {
                // A name saved before 7.27.3 (a full name), or a service that is gone
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_PARAMETER,
                    "msg",          "%s", "Saved trace of no gclass and no named gobj: dropped",
                    "name",         "%s", name,
                    NULL
                );
                json_object_del(jn_trace_levels, name);
                save = TRUE;
                continue;
            }
        }
        if(!namedgobj) {
            // Must be gclass, already set
            continue;
        }

        if(!json_is_array(jn_name)) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "value MUST be a json list",
                "name",         "%s", name,
                NULL
            );
            continue;
        }

        size_t idx;
        json_t *jn_level;
        json_array_foreach(jn_name, idx, jn_level) {
            const char *level = saved_trace_level(gobj, name, jn_level);
            if(!level) {
                continue; // Error already logged
            }
            if(namedgobj) {
                gobj_set_gobj_trace(namedgobj, level, TRUE, 0); // Se pierden los "channel_name"!!!
            }
        }
    }

    if(save) {
        gobj_save_persistent_attrs(gobj, json_string("trace_levels"));
    }

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int set_user_gobj_no_traces(hgobj gobj)
{
    json_t *jn_trace_no_levels = gobj_read_json_attr(gobj, "no_trace_levels");
    if(!jn_trace_no_levels) {
        jn_trace_no_levels = json_object();
        gobj_write_json_attr(gobj, "no_trace_levels", jn_trace_no_levels);
        json_decref(jn_trace_no_levels);
    }

    BOOL save = FALSE;
    const char *key;
    json_t *jn_name;
    void *n;
    json_object_foreach_safe(jn_trace_no_levels, n, key, jn_name) {
        const char *name = key;
        if(empty_string(name)) {
            continue;
        }
        if(strcmp(name, "__yuno__")==0) {
            continue;
        }
        if(strcmp(name, "__root__")==0) {
            continue;
        }
        if(strcmp(name, "__global_trace__")==0) {
            continue;
        }
        if(strcmp(name, "__trace_filter__")==0) {
            continue;
        }

        hgclass gclass = 0;
        hgobj namedgobj = 0;
        gclass = gclass_find_by_name(name);
        if(!gclass) { // Check gclass to check if no gclass and no gobj
            namedgobj = gobj_find_service(name, FALSE);
            if(!namedgobj) {
                // A name saved before 7.27.3 (a full name), or a service that is gone
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_PARAMETER,
                    "msg",          "%s", "Saved trace of no gclass and no named gobj: dropped",
                    "name",         "%s", name,
                    NULL
                );
                json_object_del(jn_trace_no_levels, name);
                save = TRUE;
                continue;
            }
        }
        if(!namedgobj) {
            // Must be gclass, already set
            continue;
        }
        if(!json_is_array(jn_name)) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "value MUST be a json list",
                "name",         "%s", name,
                NULL
            );
            continue;
        }

        size_t idx;
        json_t *jn_level;
        json_array_foreach(jn_name, idx, jn_level) {
            const char *level = saved_trace_level(gobj, name, jn_level);
            if(!level) {
                continue; // Error already logged
            }
            if(namedgobj) {
                gobj_set_gobj_no_trace(namedgobj, level, TRUE);
            }
        }
    }

    if(save) {
        gobj_save_persistent_attrs(gobj, json_string("no_trace_levels"));
    }

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int set_limit_open_files(hgobj gobj, json_int_t limit_open_files)
{
    struct rlimit rl;

    /*
     *  A hard limit above fs.nr_open, first of all, down to it: with such a
     *  limit Linux refuses every setrlimit() of this process and of all it
     *  launches (the yunos of an agent, the shells of its consoles), also
     *  the one that only lowers the soft limit. An agent got it from its
     *  unit: LimitNOFILE=infinity is the limit of systemd itself, the
     *  fs.nr_open it raised at boot (2147483584), not the one the package's
     *  sysctl sets afterwards (4000000). Up to 7.33.0 the limit stayed, and
     *  `limit_open_files_done` said a number nobody could reach or change.
     */
    unsigned long long hard_was = 0;
    unsigned long long nr_open = 0;
    if(cap_open_files_limit_to_nr_open(gobj, &hard_was, &nr_open) > 0) {
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "Hard limit of open files above fs.nr_open: lowered to it",
            "was",          "%llu", hard_was,
            "nr_open",      "%llu", nr_open,
            NULL
        );
    }

    /*
     *  Verify the current limit
     */
    if(getrlimit(RLIMIT_NOFILE, &rl) != 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "getrlimit() FAILED",
            "limit",        "%lu", (unsigned long)limit_open_files,
            "errno",        "%d", errno,
            "strerror",     "%s", strerror(errno),
            NULL
        );
        gobj_write_integer_attr(gobj, "limit_open_files_done", -1);
        return -1;  // up to 7.25.21 it went on with rl unset
    }

    gobj_log_debug(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INFO,
        "msg",          "%s", "getrlimit()",
        "rlim_cur",     "%lu", (unsigned long)rl.rlim_cur,
        "rlim_max",     "%lu", (unsigned long)rl.rlim_max,
        "limit",        "%lu", (unsigned long)limit_open_files,
        NULL
    );

    if(limit_open_files <= 0) {
        /*
         *  0 (the default): as many as the system lets the process have,
         *  its soft limit up to its hard one. A yuno started from a desktop
         *  session got the soft 1024 of systemd --user, and a timeranger2
         *  follower holds a descriptor per key directory of each feed: it
         *  ran out of them. Up to 7.25.21 0 left the limit as it came.
         */
        if(rl.rlim_cur < rl.rlim_max) {
            rlim_t soft = rl.rlim_cur;
            rl.rlim_cur = rl.rlim_max;
            if(setrlimit(RLIMIT_NOFILE, &rl) < 0) {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_SYSTEM,
                    "msg",          "%s", "setrlimit() FAILED: the soft limit of open files stays",
                    "rlim_cur",     "%lu", (unsigned long)soft,
                    "rlim_max",     "%lu", (unsigned long)rl.rlim_max,
                    "errno",        "%d", errno,
                    "strerror",     "%s", strerror(errno),
                    NULL
                );
                gobj_write_integer_attr(gobj, "limit_open_files_done", (json_int_t)soft);
                return -1;
            }
            gobj_log_debug(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INFO,
                "msg",          "%s", "soft limit of open files raised to the hard one",
                "was",          "%lu", (unsigned long)soft,
                "now",          "%lu", (unsigned long)rl.rlim_cur,
                NULL
            );
        }
        gobj_write_integer_attr(gobj, "limit_open_files_done", (json_int_t)rl.rlim_cur);
        return 0;
    }

    if(rl.rlim_cur >= (rlim_t)limit_open_files) {
        // Valid limit for us
        gobj_write_integer_attr(gobj, "limit_open_files_done", (json_int_t)rl.rlim_cur);
        return 0;
    }

    gobj_write_integer_attr(gobj, "limit_open_files_done", -1); // Set fail by default

    /*
     *  Set new limit. It's common for all app's of yuneta user
     */
    rl.rlim_cur = (rlim_t)limit_open_files;  // Set soft limit
    rl.rlim_max = (rlim_t)limit_open_files;  // Set hard limit
    if(setrlimit(RLIMIT_NOFILE, &rl)<0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "setrlimit() FAILED",
            "rlim_cur",     "%lu", (unsigned long)rl.rlim_cur,
            "rlim_max",     "%lu", (unsigned long)rl.rlim_max,
            "limit",        "%lu", (unsigned long)limit_open_files,
            "errno",        "%d", errno,
            "strerror",     "%s", strerror(errno),
            NULL
        );
    }

    // Verify the new limit
    if(getrlimit(RLIMIT_NOFILE, &rl) != 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "getrlimit() FAILED",
            "limit",        "%lu", (unsigned long)limit_open_files,
            "errno",        "%d", errno,
            "strerror",     "%s", strerror(errno),
            NULL
        );
    }

    if(rl.rlim_cur < limit_open_files) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "setrlimit() limit doesn't comply",
            "rlim_cur",     "%lu", (unsigned long)rl.rlim_cur,
            "rlim_max",     "%lu", (unsigned long)rl.rlim_max,
            "limit",        "%lu", (unsigned long)limit_open_files,
            NULL
        );
        return -1;
    }

    gobj_write_integer_attr(gobj, "limit_open_files_done", (json_int_t)rl.rlim_cur);

    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INFO,
        "msg",          "%s", "setrlimit() limit complies",
        "rlim_cur",     "%lu", (unsigned long)rl.rlim_cur,
        "rlim_max",     "%lu", (unsigned long)rl.rlim_max,
        "limit",        "%lu", (unsigned long)limit_open_files,
        NULL
    );

    return 0;
}

/***************************************************************************
 *  The publications of publish-stats that are due: each one is the answer
 *  of a stats request, sent to its requester along the routing of the
 *  request that asked for it. A publication whose ttl passed, whose
 *  requester or service is gone, or whose link left its session, ends
 *  (INFO); the requester asks again if it still wants it.
 ***************************************************************************/
PRIVATE void publish_stats_tick(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *key; json_t *jn_publication; void *n;
    json_object_foreach_safe(priv->publications, n, key, jn_publication) {
        const char *requester = kw_get_str(gobj, jn_publication, "requester", "", KW_REQUIRED);
        const char *stats_service = kw_get_str(gobj, jn_publication, "stats_service", "", KW_REQUIRED);

        const char *why = NULL;
        uint64_t expires = (uint64_t)kw_get_int(gobj, jn_publication, "expires", 0, KW_REQUIRED);
        hgobj gobj_requester = gobj_find_service(requester, FALSE);
        hgobj gobj_service = empty_string(stats_service)?
            gobj_default_service() : gobj_find_service(stats_service, FALSE);
        if(expires && test_msectimer(expires)) {
            why = "not renewed, expired";
        } else if(!gobj_requester || gobj_is_destroying(gobj_requester)) {
            why = "its requester is gone";
        } else if(gobj_typeof_gclass(gobj_requester, C_IEVENT_CLI) &&
                gobj_current_state(gobj_requester) != ST_SESSION) {
            why = "the link of its requester is out of session";
        } else if(!gobj_service) {
            why = "its service is gone";
        } else if((gobj_typeof_gclass(gobj_service, C_IEVENT_CLI) ||
                gobj_typeof_gclass(gobj_service, C_IEVENT_SRV)) &&
                gobj_current_state(gobj_service) != ST_SESSION) {
            // It answers -1 "not in session", with a WARNING, every period
            why = "its service is a link out of session";
        }
        if(why) {
            gobj_log_info(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INFO,
                "msg",          "%s", "publish-stats ended",
                "why",          "%s", why,
                "requester",    "%s", requester,
                "stats_service","%s", stats_service,
                NULL
            );
            json_object_del(priv->publications, key);
            continue;
        }

        uint64_t next = (uint64_t)kw_get_int(gobj, jn_publication, "next", 0, KW_REQUIRED);
        if(next && !test_msectimer(next)) {
            continue;
        }
        json_int_t period = kw_get_int(gobj, jn_publication, "period", 0, KW_REQUIRED);
        json_object_set_new(jn_publication, "next", json_integer((json_int_t)start_msectimer(period)));

        json_t *kw_response = gobj_stats(
            gobj_service,
            kw_get_str(gobj, jn_publication, "stats", "", 0),
            json_object(),
            gobj
        );
        if(!kw_response) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "publish-stats ended: the service answers its stats later, not published",
                "requester",    "%s", requester,
                "stats_service","%s", stats_service,
                NULL
            );
            json_object_del(priv->publications, key);
            continue;
        }
        kw_response = msg_iev_set_back_metadata(
            gobj,
            json_incref(json_object_get(jn_publication, "request")), // owned, used to extract ONLY __md_iev__
            kw_response,    // like owned, is returned!
            TRUE            // reverse_dst
        );
        gobj_send_event(
            gobj_requester,
            EV_SEND_IEV,
            iev_create(gobj, EV_MT_STATS_ANSWER, kw_response),
            gobj
        );
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void load_stats(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*---------------------------------------*
     *      cpu
     *---------------------------------------*/
    {
        double cpu_percent = cpu_usage_percent(&priv->last_cpu_ticks, &priv->last_ms);
        gobj_write_integer_attr(gobj, "cpu", (uint32_t)cpu_percent);
        gobj_write_integer_attr(gobj, "publications", (json_int_t)json_object_size(priv->publications));
    }

    /*---------------------------------------*
     *      uptime
     *---------------------------------------*/
    {
        gobj_write_integer_attr(
            gobj,
            "uptime",
            yuno_uptime(gobj)
        );
    }

    /*---------------------------------------*
     *      Disk
     *---------------------------------------*/
    {
        struct statvfs st;

        if(statvfs("/yuneta", &st)==0 && st.f_blocks>0) {
            int free_percent = (int)((st.f_bavail * 100)/st.f_blocks);
            uint64_t total_size = (uint64_t)st.f_frsize * st.f_blocks;
            total_size = total_size/(1024LL*1024LL*1024LL);
            gobj_write_integer_attr(
                gobj,
                "disk_size_in_gigas",
                (json_int_t)total_size
            );
            gobj_write_integer_attr(
                gobj,
                "disk_free_percent",
                free_percent
            );
        }
    }

    load_memory_stats(gobj);
    load_disk_stats(gobj);
}

/***************************************************************************
 *  The memory of the yuno (its resident size) and of its node (total and
 *  what is still available): a node short of memory slows every yuno on
 *  it, and a ramdisk full of queues takes it from the node, not from disk.
 ***************************************************************************/
PRIVATE void load_memory_stats(hgobj gobj)
{
    unsigned long total_kb = total_ram_in_kb();
    unsigned long available_kb = free_ram_in_kb();
    gobj_write_integer_attr(gobj, "mem_node_total_mb", (json_int_t)(total_kb / 1024));
    if(total_kb > 0) {
        gobj_write_integer_attr(
            gobj,
            "mem_node_available_percent",
            (json_int_t)((available_kb * 100) / total_kb)
        );
    }

    FILE *fp = fopen("/proc/self/status", "r");
    if(!fp) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "cannot open /proc/self/status",
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return;
    }
    char line[256];
    while(fgets(line, sizeof(line), fp)) {
        unsigned long rss_kb;
        if(strncmp(line, "VmRSS:", 6) == 0 && sscanf(line + 6, "%lu", &rss_kb) == 1) {
            gobj_write_integer_attr(gobj, "mem_rss_kb", (json_int_t)rss_kb);
            break;
        }
    }
    fclose(fp);
}

/***************************************************************************
 *  A path on a filesystem not seen yet joins the list, keyed by its device
 ***************************************************************************/
PRIVATE void add_disk_path(json_t *disk_paths, const char *path)
{
    if(empty_string(path)) {
        return;
    }
    struct stat st;
    if(stat(path, &st) != 0) {
        return;     // a store not created yet, or removed: looked for again at the next refresh
    }
    char dev[64];
    snprintf(dev, sizeof(dev), "%llu", (unsigned long long)st.st_dev);
    if(!json_object_get(disk_paths, dev)) {
        json_object_set_new(disk_paths, dev, json_string(path));
    }
}

/***************************************************************************
 *  The fullest filesystem the yuno writes to. disk_free_percent tells only
 *  of /yuneta, and a yuno may keep its stores elsewhere: the queues of a
 *  simulator on a ramdisk filled it, and each of them died on a message it
 *  could not save, while /yuneta had room. The filesystems are /yuneta and
 *  the one of the store of each C_TRANGER of the yuno, looked for once a
 *  minute (a yuno may have thousands of stores, on a handful of devices);
 *  each one is measured at every reading.
 ***************************************************************************/
#define DISK_PATHS_REFRESH_MS   (60 * 1000)

PRIVATE void load_disk_stats(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->disk_paths || test_msectimer(priv->t_disk_paths)) {
        priv->t_disk_paths = start_msectimer(DISK_PATHS_REFRESH_MS);
        JSON_DECREF(priv->disk_paths)
        priv->disk_paths = json_object();
        add_disk_path(priv->disk_paths, "/yuneta");
        json_t *dl_trangers = gobj_match_children_tree(gobj, json_pack("{s:s}",
            "__gclass_name__", "C_TRANGER"
        ));
        int idx; json_t *jn_tranger;
        json_array_foreach(dl_trangers, idx, jn_tranger) {
            hgobj gobj_tranger = (hgobj)(size_t)json_integer_value(jn_tranger);
            add_disk_path(priv->disk_paths, gobj_read_str_attr(gobj_tranger, "path"));
        }
        gobj_free_iter(dl_trangers);
    }

    int min_free_percent = 101;
    const char *min_path = "";
    uint64_t min_size_gigas = 0;
    const char *dev; json_t *jn_path;
    json_object_foreach(priv->disk_paths, dev, jn_path) {
        const char *path = json_string_value(jn_path);
        struct statvfs st;
        if(statvfs(path, &st) != 0 || st.f_blocks == 0) {
            continue;   // removed since the last refresh: it leaves the list at the next one
        }
        int free_percent = (int)((st.f_bavail * 100) / st.f_blocks);
        if(free_percent < min_free_percent) {
            min_free_percent = free_percent;
            min_path = path;
            min_size_gigas = ((uint64_t)st.f_frsize * st.f_blocks) / (1024LL * 1024LL * 1024LL);
        }
    }
    if(min_free_percent > 100) {
        return;     // nothing measured: the attrs keep their last reading
    }
    gobj_write_integer_attr(gobj, "disk_min_free_percent", min_free_percent);
    gobj_write_str_attr(gobj, "disk_min_free_path", min_path);
    gobj_write_integer_attr(gobj, "disk_min_free_size_gigas", (json_int_t)min_size_gigas);
}




                    /***************************
                     *      Local Methods
                     ***************************/




/***************************************************************************
 *  Walk callback: invoke 'reload-certs' on every descendant TLS listener.
 *  user_data : int*  — success count
 *  user_data2: int*  — failure count
 *  user_data3: json_t* — array of {"gobj": name, "result": int, "comment": string}
 ***************************************************************************/
PRIVATE int cb_walk_reload_certs(hgobj child, void *user_data, void *user_data2, void *user_data3)
{
    const char *gclass = gobj_gclass_name(child);
    if(!gclass) {
        return 0;
    }
    if(strcmp(gclass, "C_TCP_S") != 0 && strcmp(gclass, "C_UDP_S") != 0) {
        return 0;
    }
    if(!gobj_is_running(child)) {
        return 0;
    }
    if(!gobj_read_bool_attr(child, "use_ssl")) {
        return 0;
    }

    int *ok = (int *)user_data;
    int *ko = (int *)user_data2;
    json_t *report = (json_t *)user_data3;

    json_t *resp = gobj_command(child, "reload-certs", json_object(), child);
    int result = (int)kw_get_int(0, resp, "result", -1, 0);
    const char *comment = kw_get_str(0, resp, "comment", "", 0);

    json_array_append_new(report, json_pack("{s:s, s:i, s:s}",
        "gobj",   gobj_short_name(child),
        "result", result,
        "comment", comment ? comment : ""
    ));

    if(result == 0) {
        (*ok)++;
    } else {
        (*ko)++;
    }

    JSON_DECREF(resp);
    return 0;
}

/***************************************************************************
 *  Walk callback: collect cert info from every TLS listener.
 *  user_data : json_t*  array of {gobj, subject, issuer, not_after, days_remaining, ...}
 *  user_data2: int*     min_days_remaining across all listeners
 *  user_data3: hgobj    yuno, used only for log context
 ***************************************************************************/
PRIVATE int cb_walk_cert_expiry(hgobj child, void *user_data, void *user_data2, void *user_data3)
{
    const char *gclass = gobj_gclass_name(child);
    if(!gclass) {
        return 0;
    }
    if(strcmp(gclass, "C_TCP_S") != 0 && strcmp(gclass, "C_UDP_S") != 0) {
        return 0;
    }
    if(!gobj_is_running(child)) {
        return 0;
    }
    if(!gobj_read_bool_attr(child, "use_ssl")) {
        return 0;
    }

    json_t *report = (json_t *)user_data;
    int *min_days = (int *)user_data2;

    json_t *resp = gobj_command(child, "view-cert", json_object(), child);
    if(!resp) {
        JSON_DECREF(resp);
        return 0;
    }

    /* view-cert returns the cert info under the "data" key of the
     * build_command_response envelope. Be lenient about both shapes.
     */
    json_t *data = json_object_get(resp, "data");
    if(!data) {
        data = resp;
    }
    if(json_is_object(data)) {
        json_t *entry = json_deep_copy(data);
        json_object_set_new(entry, "gobj", json_string(gobj_short_name(child)));
        json_array_append_new(report, entry);

        json_int_t days = kw_get_int(0, data, "days_remaining", 999999, 0);
        if(days < *min_days) {
            *min_days = (int)days;
        }
    }

    JSON_DECREF(resp);
    return 0;
}

/***************************************************************************
 *  Periodic cert expiry check. Invoked from ac_timeout_periodic every
 *  timeout_cert_check seconds. Walks every TLS listener, asks for cert
 *  info, and logs a WARNING (if days <= cert_warn_days) or CRITICAL (if
 *  days <= cert_critical_days). Does NOT attempt auto-reload here — the
 *  agent's cert_sync_timer already does that; this path is for alerting.
 ***************************************************************************/
PRIVATE int check_cert_expiry(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_seen = json_object();    // the listeners with a certificate that expires
    json_t *report = json_array();
    int min_days = 999999;

    gobj_walk_gobj_children_tree(
        gobj_yuno(),
        WALK_TOP2BOTTOM,
        cb_walk_cert_expiry,
        report,
        &min_days,
        gobj_yuno()
    );

    size_t idx; json_t *entry;
    json_array_foreach(report, idx, entry) {
        const char *subject   = kw_get_str(0, entry, "subject", "", 0);
        const char *gobj_name = kw_get_str(0, entry, "gobj", "", 0);
        json_int_t not_after  = kw_get_int(0, entry, "not_after", 0, 0);
        json_int_t days       = kw_get_int(0, entry, "days_remaining", 999999, 0);

        if(priv->cert_critical_days > 0 && days <= priv->cert_critical_days) {
            gobj_log_critical(gobj, 0,
                "msgset",       "%s", MSGSET_INFO,
                "msg",          "%s", "TLS certificate EXPIRING (critical)",
                "listener",     "%s", gobj_name,
                "subject",      "%s", subject,
                "not_after",    "%ld", (long)not_after,
                "days_remaining","%d", (int)days,
                NULL
            );
        } else if(priv->cert_warn_days > 0 && days <= priv->cert_warn_days) {
            gobj_log_warning(gobj, 0,
                "msgset",       "%s", MSGSET_INFO,
                "msg",          "%s", "TLS certificate expiring soon",
                "listener",     "%s", gobj_name,
                "subject",      "%s", subject,
                "not_after",    "%ld", (long)not_after,
                "days_remaining","%d", (int)days,
                NULL
            );
        }
        if(priv->cert_warn_days > 0 && days <= priv->cert_warn_days) {
            char date[32] = "";
            time_t t = (time_t)not_after;
            struct tm tm;
            if(gmtime_r(&t, &tm)) {
                strftime(date, sizeof(date), "%Y-%m-%dT%H:%M:%SZ", &tm);
            }
            json_object_set_new(jn_seen, gobj_name, json_true());
            gobj_send_event(gobj, EV_YUNO_ALERT, json_pack("{s:b, s:s, s:s, s:o}",
                "alert", 1,
                "why", "certificate_expires",
                "id", gobj_name,
                "detail", json_sprintf("the certificate %s expires on %s", subject, date)
            ), gobj);
        }
    }

    /*
     *  Over: a certificate renewed, or a listener that is not there any more
     */
    json_t *jn_alerts = json_incref(gobj_read_json_attr(gobj, "alerts"));
    json_t *jn_alert;
    json_array_foreach(jn_alerts, idx, jn_alert) {
        const char *id = kw_get_str(gobj, jn_alert, "id", "", 0);
        if(strcmp(kw_get_str(gobj, jn_alert, "why", "", 0), "certificate_expires")==0 &&
                strcmp(kw_get_str(gobj, jn_alert, "gobj", "", 0), gobj_full_name(gobj))==0 &&
                !json_object_get(jn_seen, id)) {
            gobj_send_event(gobj, EV_YUNO_ALERT, json_pack("{s:b, s:s, s:s}",
                "alert", 0,
                "why", "certificate_expires",
                "id", id
            ), gobj);
        }
    }
    JSON_DECREF(jn_alerts)

    JSON_DECREF(jn_seen)
    JSON_DECREF(report);
    return 0;
}

/***************************************************************************
 *  The alert of a disk with little room, on its transitions. It is over 2
 *  points above the limit, so a disk that moves around it is said once.
 ***************************************************************************/
PRIVATE void say_disk_low(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_int_t limit = priv->disk_alert_percent;
    json_int_t percent = gobj_read_integer_attr(gobj, "disk_min_free_percent");
    BOOL low = limit > 0 && percent < (priv->disk_alert_said? limit + 2 : limit);
    if(low == priv->disk_alert_said) {
        return;
    }
    priv->disk_alert_said = low;
    gobj_send_event(gobj, EV_YUNO_ALERT, json_pack("{s:b, s:s, s:o}",
        "alert", low,
        "why", "disk_low",
        "detail", json_sprintf("less than %d%% free in the filesystem of %s, of %d GB",
            (int)limit,
            gobj_read_str_attr(gobj, "disk_min_free_path"),
            (int)gobj_read_integer_attr(gobj, "disk_min_free_size_gigas")
        )
    ), gobj);
}

/***************************************************************************
 *  The yuno is degraded because its default service does not play, or not
 *  any more (`detail` NULL). On the transitions only.
 ***************************************************************************/
PRIVATE void say_default_service_health(hgobj gobj, const char *detail)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(detail) {
        priv->default_service_fault_said = TRUE;
        gobj_send_event(gobj, EV_YUNO_HEALTH, json_pack("{s:s, s:s, s:s}",
            "health", "degraded",
            "why", "default_service_not_playing",
            "detail", detail
        ), gobj);
    } else if(priv->default_service_fault_said) {
        priv->default_service_fault_said = FALSE;
        gobj_send_event(gobj, EV_YUNO_HEALTH, json_pack("{s:s}", "health", "ok"), gobj);
    }
}

/***************************************************************************
 *  What the first gobj of `jn_said` (busy_gobjs or degraded_gobjs) said
 ***************************************************************************/
PRIVATE json_t *first_said(json_t *jn_said)   // not owned, NULL if none
{
    return json_object_iter_value(json_object_iter(jn_said));
}

PRIVATE const char *said_text(json_t *jn_first, const char *key)    // "" with nothing said
{
    const char *text = json_string_value(json_object_get(jn_first, key));
    return text? text : "";
}

/***************************************************************************
 *  Write in the attributes what the gobjs of the yuno said, and publish it
 *  (EV_YUNO_STATUS, the link to the agent sends it) when it changed
 ***************************************************************************/
PRIVATE void update_yuno_status(hgobj gobj, BOOL tell)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_busy = first_said(priv->busy_gobjs);
    json_t *jn_degraded = first_said(priv->degraded_gobjs);
    json_t *kw_status = json_pack("{s:b, s:s, s:s, s:I, s:s, s:s, s:s, s:I}",
        "busy", jn_busy? 1:0,
        "busy_why", said_text(jn_busy, "why"),
        "busy_detail", said_text(jn_busy, "detail"),
        "busy_since", json_integer_value(json_object_get(jn_busy, "since")),
        "health", jn_degraded? "degraded":"ok",
        "health_why", said_text(jn_degraded, "why"),
        "health_detail", said_text(jn_degraded, "detail"),
        "health_since", json_integer_value(json_object_get(jn_degraded, "since"))
    );
    json_t *jn_alerts = json_array();
    const char *key; json_t *jn_alert;
    json_object_foreach(priv->alert_gobjs, key, jn_alert) {
        json_array_append_new(jn_alerts, json_pack("{s:s, s:s, s:s, s:s, s:I}",
            "gobj", said_text(jn_alert, "full_name"),
            "why", said_text(jn_alert, "why"),
            "id", said_text(jn_alert, "id"),
            "detail", said_text(jn_alert, "detail"),
            "since", json_integer_value(json_object_get(jn_alert, "since"))
        ));
    }
    json_object_set_new(kw_status, "alerts", jn_alerts);
    json_object_set(kw_status, "min_sdk_version", gobj_read_attr(gobj, "min_sdk_version", gobj));
    json_object_set(kw_status, "stores", gobj_read_attr(gobj, "stores", gobj));
    json_object_set(kw_status, "saved_secrets", gobj_read_attr(gobj, "saved_secrets", gobj));
    json_object_set(kw_status, "persistent_attrs_keys_file", gobj_read_attr(gobj, "persistent_attrs_keys_file", gobj));

    BOOL changed = FALSE;
    const char *attr; json_t *jn_value;
    json_object_foreach(kw_status, attr, jn_value) {
        json_t *jn_attr = gobj_read_attr(gobj, attr, gobj);     // not owned
        if(!json_equal(jn_attr, jn_value)) {
            changed = TRUE;
            break;
        }
    }
    if(!changed) {
        KW_DECREF(kw_status)
        return;
    }
    gobj_write_attrs(gobj, json_incref(kw_status), -1, gobj);

    priv->status_to_tell = !tell;
    if(tell) {
        gobj_publish_event(gobj, EV_YUNO_STATUS, kw_status);
    } else {
        KW_DECREF(kw_status)
    }
}

/***************************************************************************
 *  One of its stores, new or changed: the agent knows it in the next tick (a
 *  yuno can open many in its start)
 ***************************************************************************/
PRIVATE void note_store(hgobj gobj, const char *path, json_t *jn_store) // jn_store owned
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_stores = json_copy(gobj_read_json_attr(gobj, "stores"));  // the old one can be in a status on its way
    json_object_set_new(jn_stores, path, jn_store);
    gobj_write_new_json_attr(gobj, "stores", jn_stores);
    priv->status_to_tell = TRUE;
}

/***************************************************************************
 *  Callback of tranger2_set_store_opened_callback(): this process has a
 *  store open as its master. Only a C_TRANGER has the attributes of a copy,
 *  of a journal and of the keys: a store that another code opens has nobody
 *  to copy it, nor to give it keys.
 ***************************************************************************/
PRIVATE void store_opened(json_t *tranger, hgobj gobj_store)
{
    hgobj gobj = gobj_yuno();
    const char *path = json_string_value(json_object_get(tranger, "directory"));
    const char *database = json_string_value(json_object_get(tranger, "database"));

    BOOL copies = gobj_store && gobj_has_attr(gobj_store, "copy_directory");
    json_t *jn_store = json_pack("{s:s, s:s, s:s, s:s, s:I, s:s, s:s, s:s, s:I, s:s, s:s, s:s}",
        "database", database,
        "gobj", !copies? "" :
            gobj_is_service(gobj_store)? gobj_name(gobj_store) : gobj_full_name(gobj_store),
        "copy_directory", copies? gobj_read_str_attr(gobj_store, "copy_directory") : "",
        "copy_at", copies? gobj_read_str_attr(gobj_store, "copy_at") : "",
        "copies_kept", copies? (json_int_t)gobj_read_integer_attr(gobj_store, "copies_kept") : 0,
        "journal_directory", copies? gobj_read_str_attr(gobj_store, "journal_directory") : "",
        "last_try", "",
        "last_try_cause", "",
        "last_try_t", (json_int_t)0,
        "keys_file", copies? gobj_read_str_attr(gobj_store, "keys_file") : "",
        "groups_keys_dir", copies? gobj_read_str_attr(gobj_store, "groups_keys_dir") : "",
        "keys_fingerprint", ""      // it says them when it loads them (EV_YUNO_STORE)
    );
    note_store(gobj, path, jn_store);
}

/***************************************************************************
 *  The status that changed only in its alerts, once in each tick: a control
 *  center that loses its network says one alert for each of its nodes, and
 *  the status has the whole list
 ***************************************************************************/
PRIVATE void tell_yuno_status(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->status_to_tell = FALSE;
    const char *attrs[] = {
        "busy", "busy_why", "busy_detail", "busy_since",
        "health", "health_why", "health_detail", "health_since", "alerts",
        "min_sdk_version", "stores", "saved_secrets", "persistent_attrs_keys_file", 0
    };
    json_t *kw_status = json_object();
    for(int i = 0; attrs[i]; i++) {
        json_object_set(kw_status, attrs[i], gobj_read_attr(gobj, attrs[i], gobj));
    }
    gobj_publish_event(gobj, EV_YUNO_STATUS, kw_status);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int cb_is_that_gobj(hgobj child, void *user_data, void *user_data2, void *user_data3)
{
    if(child == user_data && strcmp(gobj_full_name(child), (const char *)user_data2)==0) {
        *((BOOL *)user_data3) = TRUE;
        return -1;  // stop the walk
    }
    return 0;
}

/***************************************************************************
 *  Is `src`, a pointer that nobody promises, a gobj of the yuno yet? A full
 *  name can be of several gobjs (brothers with one name), and the search by
 *  name gives the first one: the tree is walked only then.
 ***************************************************************************/
PRIVATE BOOL is_gobj_alive(hgobj gobj, hgobj src, const char *full_name)
{
    hgobj found = gobj_find_gobj(full_name);
    if(!found || found == src) {
        return found? TRUE : FALSE;
    }
    BOOL alive = FALSE;
    gobj_walk_gobj_children_tree(gobj, WALK_TOP2BOTTOM, cb_is_that_gobj, src, (void *)full_name, &alive);
    return alive;
}

/***************************************************************************
 *  A gobj destroyed with its work or its fault said, and never said over:
 *  said for it, or the yuno would be busy or degraded until its end
 ***************************************************************************/
PRIVATE void forget_status_of_gone_gobjs(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    BOOL gone = FALSE;
    json_t *jn_lists[3] = {priv->busy_gobjs, priv->degraded_gobjs, priv->alert_gobjs};
    const char *msgs[3] = {
        "a gobj ended without saying that its work is over: not busy any more",
        "a gobj ended without saying that its fault is over: not degraded any more",
        "a gobj ended without saying that its alert is over: no alert any more"
    };
    for(int i = 0; i < 3; i++) {
        const char *key; json_t *jn_said; void *n;
        json_object_foreach_safe(jn_lists[i], n, key, jn_said) {
            const char *full_name = said_text(jn_said, "full_name");
            hgobj src = (hgobj)(size_t)json_integer_value(json_object_get(jn_said, "gobj"));
            if(is_gobj_alive(gobj, src, full_name)) {
                continue;
            }
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_OPERATIONAL,
                "msg",          "%s", msgs[i],
                "gobj_gone",    "%s", full_name,
                "why",          "%s", kw_get_str(gobj, jn_said, "why", "", 0),
                "detail",       "%s", kw_get_str(gobj, jn_said, "detail", "", 0),
                NULL
            );
            json_object_del(jn_lists[i], key);
            gone = TRUE;
        }
    }
    if(gone) {
        update_yuno_status(gobj, TRUE);
    }
}

/***************************************************************************
 *  The key of what `src` says (yours): several gobjs can have one full name
 ***************************************************************************/
PRIVATE json_t *said_key(hgobj src)
{
    return json_sprintf("%s`%p", gobj_full_name(src), (void *)src);
}

/***************************************************************************
 *  `src` says (`on`) or says over a work or a fault, `jn_said` being the
 *  list where it goes. One per gobj: the last one said stays, with the time
 *  of the first.
 ***************************************************************************/
PRIVATE void note_said(
    hgobj gobj,
    json_t *jn_said,    // not owned
    const char *key,
    BOOL on,
    json_t *kw,         // not owned
    hgobj src
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_before = json_object_get(jn_said, key);
    if(!on) {
        if(jn_before) {
            json_object_del(jn_said, key);
        }
    } else {
        time_t now;
        time(&now);
        json_object_set_new(jn_said, key, json_pack("{s:I, s:s, s:s, s:s, s:s, s:I}",
            "gobj", (json_int_t)(uintptr_t)src,
            "full_name", gobj_full_name(src),
            "why", kw_get_str(gobj, kw, "why", "", 0),
            "id", kw_get_str(gobj, kw, "id", "", 0),
            "detail", kw_get_str(gobj, kw, "detail", "", 0),
            "since", jn_before?
                json_integer_value(json_object_get(jn_before, "since")) : (json_int_t)now
        ));
    }
    update_yuno_status(gobj, jn_said != priv->alert_gobjs);
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  The loop turns: told to the watcher (daemon_mark_loop()), which says a
 *  loop that does not. When it was blocked, its end is said here, by the only
 *  one that knows it. Up to one tick of the block is not seen.
 ***************************************************************************/
PRIVATE void mark_turn_of_the_loop(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(gobj_is_shutdowning()) {
        return;     // yuno_shutdown() took the mark off
    }
    json_int_t limit_ms = priv->timeout_loop_blocked > 0?
        priv->timeout_loop_blocked + priv->timeout_periodic : 0;
    uint64_t now = time_in_milliseconds_monotonic();
    if(priv->t_last_turn > 0) {
        json_int_t delay_ms = (json_int_t)(now - priv->t_last_turn) - priv->timeout_periodic;
        if(delay_ms > gobj_read_integer_attr(gobj, "loop_longest_delay_ms")) {
            gobj_write_integer_attr(gobj, "loop_longest_delay_ms", delay_ms);
        }
    }
    if(limit_ms > 0 && priv->t_last_turn > 0 && now - priv->t_last_turn > (uint64_t)limit_ms) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "The event loop was blocked, and turns again",
            "blocked_ms",   "%ld", (long)(now - priv->t_last_turn),
            "limit_ms",     "%ld", (long)limit_ms,
            NULL
        );
    }
    priv->t_last_turn = now;
    daemon_mark_loop((uint32_t)MIN(limit_ms, INT32_MAX), priv->restart_loop_blocked);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_timeout_periodic(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    mark_turn_of_the_loop(gobj);

    if(priv->timeout_flush > 0 && test_msectimer(priv->t_flush)) {
        rotatory_flush(0);
        priv->t_flush = start_msectimer(priv->timeout_flush);
    }

    if(priv->timeout_restart > 0 && test_sectimer(priv->t_restart)) {
        gobj_log_info(gobj, 0,
            "msgset",       "%s", MSGSET_STARTUP,
            "msg",          "%s", "Exit to restart",
            NULL
        );
        rotatory_flush(0);
        gobj_set_exit_code(-1);
        JSON_DECREF(kw)
        yuno_shutdown();
        return 0;
    }

    /*
     *  Somebody asked for a shutdown and the answer has had its tick to
     *  leave. Same shape as the restart above: the dying happens HERE, in
     *  the periodic, never inside the command handler.
     */
    if(test_msectimer(priv->t_must_die)) {
        priv->t_must_die = 0;
        JSON_DECREF(kw)
        set_yuno_must_die();
        return 0;
    }

    if(priv->timeout_stats > 0 && test_msectimer(priv->t_stats)) {
        load_stats(gobj);
        priv->t_stats = start_msectimer(priv->timeout_stats);
    }

    if(json_object_size(priv->publications) > 0) {
        publish_stats_tick(gobj);
    }

    if(json_object_size(priv->busy_gobjs) > 0 ||
            json_object_size(priv->degraded_gobjs) > 0 ||
            json_object_size(priv->alert_gobjs) > 0) {
        forget_status_of_gone_gobjs(gobj);
    }
    say_disk_low(gobj);
    if(priv->status_to_tell) {
        tell_yuno_status(gobj);
    }

    if(priv->timeout_cert_check > 0 && test_msectimer(priv->t_cert_check)) {
        check_cert_expiry(gobj);
        priv->t_cert_check = start_msectimer(priv->timeout_cert_check * 1000);
    }

    // Let others uses the periodic timer, WARNING: avoid a lot of C_TIMER's, bad performance!
    gobj_publish_event(gobj, EV_TIMEOUT_PERIODIC, kw_incref(kw));

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  A gobj of the yuno does a work that a stop would lose, or ended it:
 *      {"busy": true, "why": "job", "detail": "building the package"}
 *      {"busy": false}
 ***************************************************************************/
PRIVATE int ac_yuno_busy(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_key = said_key(src);
    note_said(
        gobj, priv->busy_gobjs, json_string_value(jn_key), kw_get_bool(gobj, kw, "busy", 0, KW_REQUIRED), kw, src
    );

    JSON_DECREF(jn_key)
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  A gobj of the yuno has a fault and the yuno goes on, or it is over:
 *      {"health": "degraded", "why": "db_down", "detail": "no answer of the database"}
 *      {"health": "ok"}
 ***************************************************************************/
PRIVATE int ac_yuno_health(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *health = kw_get_str(gobj, kw, "health", "", KW_REQUIRED);
    BOOL degraded = strcmp(health, "degraded")==0;
    if(!degraded && strcmp(health, "ok")!=0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "health must be ok or degraded",
            "health",       "%s", health,
            "src",          "%s", gobj_full_name(src),
            NULL
        );
        KW_DECREF(kw)
        return -1;
    }

    json_t *jn_key = said_key(src);
    note_said(gobj, priv->degraded_gobjs, json_string_value(jn_key), degraded, kw, src);

    JSON_DECREF(jn_key)
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The yuno works, and somebody has to look at something (a disk with little
 *  room, a certificate that expires), or not any more:
 *      {"alert": true, "why": "disk_low", "id": "", "detail": "..."}
 *      {"alert": false, "why": "disk_low", "id": ""}
 *  A gobj has one alert for each (why, id).
 ***************************************************************************/
PRIVATE int ac_yuno_alert(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    BOOL on = kw_get_bool(gobj, kw, "alert", 0, KW_REQUIRED);
    const char *why = kw_get_str(gobj, kw, "why", "", KW_REQUIRED);
    const char *id = kw_get_str(gobj, kw, "id", "", 0);

    json_t *jn_key = json_sprintf("%s`%p`%s`%s", gobj_full_name(src), (void *)src, why, id);
    const char *key = json_string_value(jn_key);
    if(!key) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "why or id of an alert is not UTF-8",
            "src",          "%s", gobj_full_name(src),
            NULL
        );
        KW_DECREF(kw)
        return -1;
    }
    BOOL before = json_object_get(priv->alert_gobjs, key)? TRUE : FALSE;
    if(on && !before) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_OPERATIONAL,
            "msg",          "%s", "Alert: somebody has to look at it",
            "why",          "%s", why,
            "id",           "%s", id,
            "detail",       "%s", kw_get_str(gobj, kw, "detail", "", 0),
            "src",          "%s", gobj_full_name(src),
            NULL
        );
    } else if(!on && before) {
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_OPERATIONAL,
            "msg",          "%s", "Alert over",
            "why",          "%s", why,
            "id",           "%s", id,
            "src",          "%s", gobj_full_name(src),
            NULL
        );
    }
    note_said(gobj, priv->alert_gobjs, key, on, kw, src);

    JSON_DECREF(jn_key)
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  A gobj says which SDK its binary needs from now on. It only goes up.
 ***************************************************************************/
PRIVATE int ac_yuno_min_sdk(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    const char *min_sdk_version = kw_get_str(gobj, kw, "min_sdk_version", "", KW_REQUIRED);
    if(version_cmp(min_sdk_version, gobj_read_str_attr(gobj, "min_sdk_version")) > 0) {
        gobj_write_str_attr(gobj, "min_sdk_version", min_sdk_version);
        tell_yuno_status(gobj);
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  A C_TRANGER says how the last work of a copy of its store ended, or which
 *  keys the store loaded
 ***************************************************************************/
PRIVATE int ac_yuno_store(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    const char *path = kw_get_str(gobj, kw, "path", "", KW_REQUIRED);
    json_t *jn_store = json_object_get(gobj_read_json_attr(gobj, "stores"), path); // a key: the path is data
    if(!jn_store) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "EV_YUNO_STORE of a store that this yuno did not open as its master",
            "path",         "%s", path,
            "src",          "%s", gobj_full_name(src),
            NULL
        );
        KW_DECREF(kw)
        return -1;
    }
    jn_store = json_copy(jn_store);
    json_object_update_existing(jn_store, kw);
    note_store(gobj, path, jn_store);

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  A service says which secrets the file of its persistent attributes has,
 *  and if they are encrypted (dbsimple.c)
 ***************************************************************************/
PRIVATE int ac_yuno_secrets(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *service = kw_get_str(gobj, kw, "service", "", KW_REQUIRED);
    json_t *jn_secrets = kw_get_dict(gobj, kw, "secrets", 0, KW_REQUIRED);
    json_t *jn_saved = json_copy(gobj_read_json_attr(gobj, "saved_secrets"));   // the old one can be in a status on its way
    if(json_object_size(jn_secrets) > 0) {
        json_object_set(jn_saved, service, jn_secrets);
    } else {
        json_object_del(jn_saved, service);
    }
    if(json_equal(jn_saved, gobj_read_json_attr(gobj, "saved_secrets"))) {
        JSON_DECREF(jn_saved)
    } else {
        gobj_write_new_json_attr(gobj, "saved_secrets", jn_saved);
        priv->status_to_tell = TRUE;
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  This event comes from timer0
 ***************************************************************************/
PRIVATE int ac_stopped(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    JSON_DECREF(kw)

    if(gobj_is_volatil(src)) {
        gobj_destroy(src);
    }

    return 0;
}




/***************************************************************************
 *                          FSM
 ***************************************************************************/
/*---------------------------------------------*
 *          Global methods table
 *---------------------------------------------*/
PRIVATE const GMETHODS gmt = {
    .mt_create = mt_create,
    .mt_destroy = mt_destroy,
    .mt_writing = mt_writing,
    .mt_start = mt_start,
    .mt_stop = mt_stop,
    .mt_play = mt_play,
    .mt_pause = mt_pause,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_YUNO);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/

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
        {EV_TIMEOUT_PERIODIC,       ac_timeout_periodic,    0},
        {EV_YUNO_BUSY,              ac_yuno_busy,           0},
        {EV_YUNO_HEALTH,            ac_yuno_health,         0},
        {EV_YUNO_ALERT,             ac_yuno_alert,          0},
        {EV_YUNO_MIN_SDK,           ac_yuno_min_sdk,        0},
        {EV_YUNO_STORE,             ac_yuno_store,          0},
        {EV_YUNO_SECRETS,           ac_yuno_secrets,        0},
        {EV_STOPPED,                ac_stopped,             0},
        {0,0,0}
    };
    states_t states[] = {
        {ST_IDLE,       st_idle},
        {0, 0}
    };

    event_type_t event_types[] = {
        {EV_TIMEOUT_PERIODIC,       EVF_OUTPUT_EVENT|EVF_NO_WARN_SUBS},
        {EV_YUNO_STATUS,            EVF_OUTPUT_EVENT|EVF_NO_WARN_SUBS},
        {EV_YUNO_BUSY,              0},     // of a gobj of this yuno, never of a peer
        {EV_YUNO_HEALTH,            0},     // the same
        {EV_YUNO_ALERT,             0},     // the same
        {EV_YUNO_MIN_SDK,           0},     // the same
        {EV_YUNO_STORE,             0},     // the same
        {EV_YUNO_SECRETS,           0},     // the same
        {EV_STOPPED,                0},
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
        0, //lmt,
        attrs_table,
        sizeof(PRIVATE_DATA),
        authz_table,
        command_table,
        s_user_trace_level,
        0   // gclass_flag
    );
    if(!__gclass__) {
        // Error already logged
        return -1;
    }

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int register_c_yuno(void)
{
    return create_gclass(C_YUNO);
}

/***************************************************************************
 *  Return void * to hide #include <yev_loop.h> dependency
 ***************************************************************************/
PUBLIC void *yuno_event_loop(void)
{
    return yev_loop;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC void yuno_event_destroy(void)
{
    if(yev_loop) {
        yev_loop_destroy(yev_loop);
        yev_loop = NULL;
    }
}

/***************************************************************************
 *  Stop the yuno, with exit code 0. "Exit to die" is said once: a stop
 *  that comes again while the yuno stops (a daemon gets its SIGQUIT from
 *  its watcher, which passes it on, and from whoever stops it) asks the
 *  same stop.
 ***************************************************************************/
PUBLIC void set_yuno_must_die(void)
{
    static BOOL said = FALSE;
    hgobj gobj = gobj_yuno();

    if(!said) {
        said = TRUE;
        gobj_log_info(gobj, 0,
            "msgset",       "%s", MSGSET_STARTUP,
            "msg",          "%s", "Exit to die",
            "msg2",         "%s", "❌❌❌❌ Exit to die ❌❌❌❌",
            NULL
        );
    }
    gobj_set_exit_code(0);
    rotatory_flush(0);
    yuno_shutdown();
}

/***************************************************************************
 *  The ip of a peername, the key of the allowed/denied lists:
 *      "1.2.3.4:5678"          -> "1.2.3.4"
 *      "[2001:db8::1]:5678"    -> "2001:db8::1"
 *      "[::ffff:1.2.3.4]:5678" -> "1.2.3.4"    (an ipv4 on a dual-stack socket)
 *      "1.2.3.4", "2001:db8::1" (no port)      -> the same
 *  Up to 7.25.4 the port was cut at the FIRST ':', so every ipv6 peer was
 *  looked up as "[" and no list could name it.
 ***************************************************************************/
PRIVATE void peername_to_ip(char *ip, size_t ip_size, const char *peername)
{
    if(peername[0] == '[') {
        snprintf(ip, ip_size, "%s", peername + 1);
        char *p = strchr(ip, ']');
        if(p) {
            *p = 0;
        }
    } else {
        snprintf(ip, ip_size, "%s", peername);
        char *p = strchr(ip, ':');
        if(p && !strchr(p + 1, ':')) {
            *p = 0; // one ':' is the port of an ipv4; more is a bare ipv6
        }
    }

    const char *v4_mapped = "::ffff:";
    size_t len = strlen(v4_mapped);
    if(strncasecmp(ip, v4_mapped, len)==0 && strchr(ip + len, '.')) {
        memmove(ip, ip + len, strlen(ip + len) + 1);
    }
}

/***************************************************************************
 *  The form of an ip that the lists are looked up by: the text inet_ntop()
 *  gives, the one peername_to_ip() takes from a peername. An ipv6 in
 *  lowercase and compressed (2001:DB8:0:0::1 -> 2001:db8::1), an ipv4 in
 *  dotted decimal, and an ipv4-mapped ipv6 as its ipv4 (::ffff:203.0.113.7
 *  -> 203.0.113.7). A link-local address (fe80::/10, ff02::/16) is named
 *  with its interface, by name or index (fe80::1%eth0, fe80::1%2), and is
 *  stored with the index -- what the kernel puts in the peername.
 *
 *  `scope_required`: the allowed list needs the interface of a link-local
 *  address, because the same address on another link is another host and
 *  must not be let in by it. The denied list takes one without it, and it
 *  then denies the address on every interface (is_ip_denied): a deny that
 *  is broader than asked is the safe side.
 *
 *  Refused, with the cause: text that is not a numeric address (a host
 *  name, an address with a port or in brackets), and an interface on an
 *  address that is not link-local.
 *
 *  Up to 7.25.4 the commands stored the text as typed, answered success,
 *  and an entry that was not in this form never matched a peer.
 ***************************************************************************/
PRIVATE int canonical_ip(
    char *ip, size_t ip_size,
    char *cause, size_t cause_size,
    const char *text,
    BOOL scope_required
)
{
    char addr[INET6_ADDRSTRLEN + IF_NAMESIZE + 2];
    if(strlen(text) >= sizeof(addr)) {
        snprintf(cause, cause_size, "ip '%.*s...' is too long", utf8_prefix_len(text, 60), text);
        return -1;
    }
    snprintf(addr, sizeof(addr), "%s", text);

    char *scope = strchr(addr, '%');
    if(scope) {
        *scope = 0;
        scope++;
    }

    struct in_addr a4;
    struct in6_addr a6;
    char ntop[INET6_ADDRSTRLEN];

    if(inet_pton(AF_INET, addr, &a4) == 1) {
        if(scope) {
            snprintf(cause, cause_size,
                "ip '%s': an interface (%%) only goes with an ipv6 link-local address", text
            );
            return -1;
        }
        inet_ntop(AF_INET, &a4, ntop, sizeof(ntop));
        snprintf(ip, ip_size, "%s", ntop);
        return 0;
    }

    if(inet_pton(AF_INET6, addr, &a6) != 1) {
        snprintf(cause, cause_size,
            "ip '%s' is not a numeric ipv4 or ipv6 address (no host name, port or brackets)",
            text
        );
        return -1;
    }

    if(IN6_IS_ADDR_V4MAPPED(&a6)) {
        if(scope) {
            snprintf(cause, cause_size,
                "ip '%s': an interface (%%) only goes with an ipv6 link-local address", text
            );
            return -1;
        }
        inet_ntop(AF_INET, &a6.s6_addr[12], ntop, sizeof(ntop));
        snprintf(ip, ip_size, "%s", ntop);
        return 0;
    }

    inet_ntop(AF_INET6, &a6, ntop, sizeof(ntop));

    BOOL link_local = IN6_IS_ADDR_LINKLOCAL(&a6) || IN6_IS_ADDR_MC_LINKLOCAL(&a6);
    if(!link_local) {
        if(scope) {
            snprintf(cause, cause_size,
                "ip '%s': an interface (%%) only goes with an ipv6 link-local address", text
            );
            return -1;
        }
        snprintf(ip, ip_size, "%s", ntop);
        return 0;
    }

    if(!scope || !*scope) {
        if(scope_required) {
            snprintf(cause, cause_size,
                "ip '%s' is link-local: name its interface, like %s%%eth0 or %s%%2",
                text, ntop, ntop
            );
            return -1;
        }
        snprintf(ip, ip_size, "%s", ntop);
        return 0;
    }

    unsigned int index = 0;
    if(all_numbers(scope)) {
        index = (unsigned int)strtoul(scope, NULL, 10);
    } else {
        index = if_nametoindex(scope);
    }
    if(index == 0) {
        snprintf(cause, cause_size, "ip '%s': no interface '%s' in this host", text, scope);
        return -1;
    }
    snprintf(ip, ip_size, "%s%%%u", ntop, index);
    return 0;
}

/***************************************************************************
 *  Rewrite each entry of a list (allowed_ips, denied_ips) in its canonical
 *  form, as the add- commands store it now. An entry stored by 7.25.4 or
 *  earlier as typed never matched a peer: it is renamed, or dropped when it
 *  cannot be read as an ip, and either is logged, once, and saved.
 ***************************************************************************/
PRIVATE int normalize_ip_list(hgobj gobj, const char *attr, BOOL scope_required)
{
    json_t *jn_list = gobj_read_json_attr(gobj, attr);
    if(!json_is_object(jn_list)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "ip list is not a dict",
            "attr",         "%s", attr,
            NULL
        );
        return -1;
    }

    json_t *jn_new = json_object();
    int changes = 0;
    const char *key; json_t *jn_value;
    json_object_foreach(jn_list, key, jn_value) {
        char canonical[NAME_MAX];
        char cause[NAME_MAX];
        if(canonical_ip(canonical, sizeof(canonical), cause, sizeof(cause), key, scope_required)<0) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_OPERATIONAL,
                "msg",          "%s", "ip list entry dropped, it never matched a peer",
                "attr",         "%s", attr,
                "entry",        "%s", key,
                "value",        "%j", jn_value,
                "cause",        "%s", cause,
                NULL
            );
            changes++;
            continue;
        }
        if(strcmp(canonical, key)!=0) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_OPERATIONAL,
                "msg",          "%s", "ip list entry renamed to the form a peer is looked up by",
                "attr",         "%s", attr,
                "entry",        "%s", key,
                "canonical",    "%s", canonical,
                "value",        "%j", jn_value,
                NULL
            );
            changes++;
        }

        json_t *jn_prev = json_object_get(jn_new, canonical);
        if(jn_prev) {
            /*
             *  Two entries that name one ip: a deny wins in denied_ips, a
             *  refusal wins in allowed_ips.
             */
            BOOL deny_list = scope_required?FALSE:TRUE;
            BOOL merged = deny_list?
                (json_is_true(jn_prev) || json_is_true(jn_value)):
                (json_is_true(jn_prev) && json_is_true(jn_value));
            json_object_set_new(jn_new, canonical, json_boolean(merged));
        } else {
            json_object_set(jn_new, canonical, jn_value);
        }
    }

    if(changes) {
        json_object_clear(jn_list);
        json_object_update(jn_list, jn_new);
        gobj_save_persistent_attrs(gobj, json_string(attr));
    }
    JSON_DECREF(jn_new)
    return changes;
}

/***************************************************************************
 *  Is ip or peername allowed?
 *  IP's must be numeric
 ***************************************************************************/
PUBLIC BOOL is_ip_allowed(const char *peername)
{
    char ip[NAME_MAX];
    peername_to_ip(ip, sizeof(ip), peername);
    /*
     *  Exact: a link-local peer carries its interface (fe80::1%2), and so
     *  does every link-local entry of this list (canonical_ip).
     */
    json_t *b = json_object_get(gobj_read_json_attr(gobj_yuno(), "allowed_ips"), ip);
    return json_is_true(b)?TRUE:FALSE;
}

/***************************************************************************
 * allowed: TRUE to allow, FALSE to deny
 ***************************************************************************/
PRIVATE int add_allowed_ip(const char *ip, BOOL allowed)
{
    if(json_object_set_new(
        gobj_read_json_attr(gobj_yuno(), "allowed_ips"),
        ip,
        allowed?json_true(): json_false()
    )==0) {
        return gobj_save_persistent_attrs(gobj_yuno(), json_string("allowed_ips"));
    } else {
        return -1;
    }
}

/***************************************************************************
 *  Remove from interna list (dict)
 ***************************************************************************/
PRIVATE int remove_allowed_ip(const char *ip)
{
    if(json_object_del(gobj_read_json_attr(gobj_yuno(), "allowed_ips"), ip)==0) {
        return gobj_save_persistent_attrs(gobj_yuno(), json_string("allowed_ips"));
    } else {
        return -1;
    }
}

/***************************************************************************
 *  Is ip or peername denied?
 ***************************************************************************/
PUBLIC BOOL is_ip_denied(const char *peername)
{
    char ip[NAME_MAX];
    peername_to_ip(ip, sizeof(ip), peername);
    json_t *denied_ips = gobj_read_json_attr(gobj_yuno(), "denied_ips");
    json_t *b = json_object_get(denied_ips, ip);
    if(json_is_true(b)) {
        return TRUE;
    }

    /*
     *  A link-local entry without its interface denies the address on
     *  every interface: the peer fe80::1%2 is denied by fe80::1 too.
     */
    char *scope = strchr(ip, '%');
    if(scope) {
        *scope = 0;
        b = json_object_get(denied_ips, ip);
        if(json_is_true(b)) {
            return TRUE;
        }
    }
    return FALSE;
}

/***************************************************************************
 * denied: TRUE to deny, FALSE to deny
 ***************************************************************************/
PRIVATE int add_denied_ip(const char *ip, BOOL denied)
{
    if(json_object_set_new(
        gobj_read_json_attr(gobj_yuno(), "denied_ips"),
        ip,
        denied?json_true(): json_false()
    )==0) {
        return gobj_save_persistent_attrs(gobj_yuno(), json_string("denied_ips"));
    } else {
        return -1;
    }
}

/***************************************************************************
 *  Remove from interna list (dict)
 ***************************************************************************/
PRIVATE int remove_denied_ip(const char *ip)
{
    if(json_object_del(gobj_read_json_attr(gobj_yuno(), "denied_ips"), ip)==0) {
        return gobj_save_persistent_attrs(gobj_yuno(), json_string("denied_ips"));
    } else {
        return -1;
    }
}
