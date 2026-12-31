/***********************************************************************
 *          C_MQTT_BROKER.C
 *          Mqtt_broker GClass.
 *
 *          Mqtt broker
 *
 *          Copyright (c) 2025-2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <limits.h>

#include <gobj.h>
#include <g_ev_kernel.h>
#include <g_st_kernel.h>
#include <helpers.h>
#include "c_prot_mqtt2.h"

#include "treedb_schema_mqtt_broker.c"
#include "msg2db_schema_alarms.c"
#include "c_mqtt_broker.h"


/***************************************************************************
 *              Constants
 ***************************************************************************/
/*
 *  Key of the dict of subscribers in a node of the subscription trees. It
 *  lives beside the keys of the node's child levels, which a client chooses,
 *  so it has a '/': no topic level can have one. Up to 7.33.0 it was "@subs",
 *  and the filter `T/@subs/X` went into the subscribers of `T`
 */
#define SUBS_KEY    "/subs"
#define FOREIGN_TREEDB_LOG_INTERVAL_MS  (10*1000)   // one WARNING per interval, see treedb_event_is_mine()
#define SESSION_QUOTA_LOG_INTERVAL_MS   (10*1000)   // one WARNING per interval, see say_session_quota()
#define RETAIN_QUOTA_LOG_INTERVAL_MS    (10*1000)   // one WARNING per interval, see say_retain_quota()
#define SHARE_PUBLISH_LOG_INTERVAL_MS   (10*1000)   // one WARNING per interval, see say_share_publish()
#define MAX_REMOVED_SUBSCRIPTIONS_SAID  20          // named in the WARNING of ac_check_subscriptions()

/***************************************************************************
 *              Structures
 ***************************************************************************/

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE int broadcast_tranger_queues(hgobj gobj);
PRIVATE int open_database(hgobj gobj);
PRIVATE void close_treedb_mqtt_broker(hgobj gobj);
PRIVATE int close_database(hgobj gobj);
PRIVATE size_t sub__messages_queue(hgobj gobj, json_t *kw_mqtt_msg);
PRIVATE int sub__remove_client(hgobj gobj, const char *client_id);
PRIVATE void shared_group_remove(hgobj gobj, const char *sharename);
PRIVATE int subs__restore(hgobj gobj);
PRIVATE int sessions__close_orphans(hgobj gobj);
PRIVATE BOOL session_subscription_set(json_t *session, const char *topic_filter, json_t *jn_entry);
PRIVATE int will__send(hgobj gobj, json_t *session);
PRIVATE BOOL mqtt_acl_check(hgobj gobj, const char *client_id, const char *topic, const char *access);
PRIVATE int will__clear(hgobj gobj, json_t *session);
PRIVATE BOOL treedb_event_is_mine(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src);
PRIVATE BOOL client_acl_allows(hgobj gobj, json_t *client, const char *client_id, const char *topic, const char *access);
PRIVATE int post_check_subscriptions(hgobj gobj, const char *client_id);

GOBJ_DECLARE_EVENT(EV_CHECK_SUBSCRIPTIONS);     // internal: the read ACL of a client changed

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
PRIVATE json_t *cmd_help(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_authzs(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_list_channels(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_normal_subscribers(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_shared_subscribers(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_flatten_subscribers(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_list_retains(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_remove_retains(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_list_sessions(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_list_queues(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_clean_queues(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE BOOL has_database(hgobj gobj);
PRIVATE json_t *answer_broker_not_playing(hgobj gobj, json_t *kw);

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
PRIVATE sdata_desc_t pm_device[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "device_id",    0,              0,          "Device ID (client ID)"),
SDATAPM (DTP_BOOLEAN,   "opened",       0,              "0",        "List only connected devices"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_subscribers[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_BOOLEAN,   "shared",       0,              "0",        "List shared subscribers, else normal"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_retain[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "topic",        0,              0,          "Retain Topic (remember: '#' is '/')"),
SDATAPM (DTP_STRING,    "client_id",    0,              0,          "Client id"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_sessions[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "client_id",    0,              0,          "Client id"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_queues[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "queue",        0,              0,          "Queue name"),
SDATAPM (DTP_INTEGER,   "level",        0,              "1",        "Print level"),
SDATAPM (DTP_BOOLEAN,   "pending",      0,              "1",        "Get pending messages"),
SDATAPM (DTP_INTEGER,   "qos",          0,              "",         "QoS Quality of Service"),
SDATAPM (DTP_BOOLEAN,   "local_time",   0,              "1",        "Print tm/t in local time"),
SDATA_END()
};

PRIVATE const char *a_help[] = {"h", "?", 0};

PRIVATE sdata_desc_t command_table[] = {
/*-CMD---type-----------name------------alias---items-------json_fn-------------description---------- */
SDATACM (DTP_SCHEMA,    "help",         a_help, pm_help,    cmd_help,           "Command's help"),
SDATACM (DTP_SCHEMA,    "list-channels", 0,     pm_device,  cmd_list_channels,   "List input channels of devices"),
SDATACM (DTP_SCHEMA,    "list-sessions",0,      pm_sessions,cmd_list_sessions,  "List sessions"),
SDATACM (DTP_SCHEMA,    "list-queues",  0,      pm_queues,  cmd_list_queues,    "List queues"),
SDATACM (DTP_SCHEMA,    "normal-subs",  0,      0,          cmd_normal_subscribers, "List normal subscribers"),
SDATACM (DTP_SCHEMA,    "shared-subs",  0,      0,          cmd_shared_subscribers, "List shared subscribers"),
SDATACM (DTP_SCHEMA,    "flatten-subs", 0,      pm_subscribers, cmd_flatten_subscribers, "Flatten subscribers"),
SDATACM (DTP_SCHEMA,    "list-retains", 0,      pm_retain,  cmd_list_retains,   "List retain messages (remember: '#' is '/')"),
SDATACM (DTP_SCHEMA,    "remove-retains", 0,    pm_retain,  cmd_remove_retains, "Remove retain messages (remember: '#' is '/')"),
SDATACM (DTP_SCHEMA,    "clean-queues", 0,      0,          cmd_clean_queues,    "Clean queues and sessions (not persistent sessions and not in use"),

/*-CMD2---type----------name----------------flag----alias---items---------------json_fn-------------description--*/
SDATACM2 (DTP_SCHEMA,   "authzs",           0,      0,      pm_authzs,          cmd_authzs,         "Authorization's help"),
SDATA_END()
};

/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type--------name----------------flag--------default-----description---------- */
SDATA (DTP_BOOLEAN, "enable_new_clients",0,         "0",        "Set true if you want auto-create new clients if they don't exist"),
SDATA (DTP_BOOLEAN, "enable_acl",        SDF_WR|SDF_PERSIST, "0", "Enforce per-group publish/subscribe ACLs (client_groups.publish_acl/subscribe_acl), the will included. Default off = no ACL enforcement (allow-all). A group with no patterns also allows all. NOT a boundary between users: the ACL is keyed by the client_id the client chooses, and no client is bound to the user that authenticated it"),

SDATA (DTP_BOOLEAN, "mqtt_persistent_db",0,         "1",        "Must be true: the broker keeps its clients, sessions, retained and queued messages in its treedb and queues, and has no mode without them. False is refused at start-up (a critical log, exit as on_critical_error says) and the broker does not play"),
SDATA (DTP_STRING,  "mqtt_service",     SDF_RD,     "",         "Mqtt service name, if it's empty then it'll be used the yuno_role"),
SDATA (DTP_STRING,  "mqtt_tenant",      SDF_RD,     "",         "Used for multi-tenant service, if it's empty then it'll be used the yuno_name"),

// TODO a 0 cuando funcionen bien los out schemas

SDATA (DTP_JSON,    "deny_subscribes",  0,          0,          "JSON list of topic filters whose SUBSCRIBE is refused, each compared exactly, also as the filter of a $share subscription. It protects no topic: a wildcard that covers one is another filter, see enable_acl"),
SDATA (DTP_INTEGER, "max_retained_messages",SDF_WR, "0",        "Retained messages (topics) the broker keeps, 0 no limit (the default). With a limit, a retained PUBLISH (or a retained will) to a topic that holds none, once the broker keeps that many, is NOT kept: it is delivered to the subscribers it has, as a message that is not retained would be, and its QoS flow ends as usual. The retained message of a topic that holds one is always replaced, and always deleted by an empty payload. The messages kept before the limit was set or lowered stay. Said with one WARNING every 10 s. To choose a number: each retained topic costs the broker about 6 KB of memory and 12 KB of disk plus its payload (4/3 of it, in memory and on disk), two open files, about 4 microseconds of the 1 s timer and about 60 ns of each filter of each SUBSCRIBE; 10000 topics of a few bytes are about 63 MB of memory, 122 MB of disk and 20000 open files"),
SDATA (DTP_INTEGER, "max_retained_payload", SDF_WR, "0",        "Largest payload, in bytes, of a retained message the broker keeps, 0 no limit (the default). With a limit, a retained PUBLISH (or a retained will) with a larger payload is NOT kept: it is delivered to the subscribers it has, and the retained message the topic held, if any, stays. Said with the WARNING of max_retained_messages. Without a limit a retained payload is bounded by message_size_limit and max_packet_size of C_PROT_MQTT2 (0 by default) and by the largest memory block of the yuno. Only the two limits together bound what the store holds"),

SDATA (DTP_INTEGER, "on_critical_error",SDF_RD,     "2",        "Log options of a critical error of the broker (mqtt_persistent_db false, a database that cannot be opened, or keys_file with keys that do not read all of it): 2 = LOG_OPT_EXIT_ZERO, exit 0 so the agent does not restart it; 0 = stay up, not playing, and the commands that need the treedb answer -1 \"broker not playing\""),
SDATA (DTP_STRING,  "keys_file",        SDF_RD,     "",         "Encryption at rest of the two stores of the broker: the treedb (clients, sessions, retained messages) and the queues of the sessions. The keys_file of its C_TREEDB and of its C_TRANGER: the path of the file with the keys, never the keys. A store that is encrypted and has no keys exits the yuno with code 0. With keys that lack a version of the ones it was written with, the broker does not play (on_critical_error). Empty: plain stores"),
SDATA (DTP_STRING,  "__username__",     SDF_RD,     "",         "Username of the yuno: the authz of the commands this service sends to its C_TREEDB is asked with it (set before the open)"),
SDATA (DTP_POINTER, "subscriber",       0,          0,          "Subscriber of output-events. If it's null then the subscriber is the parent."),
SDATA (DTP_INTEGER, "timeout",          SDF_RD,     "1000",     "Timeout"),
SDATA (DTP_POINTER, "user_data",        0,          0,          "user data"),
SDATA (DTP_POINTER, "user_data2",       0,          0,          "more user data"),
SDATA_END()
};

/*---------------------------------------------*
 *      GClass trace levels
 *---------------------------------------------*/
enum {
    TRACE_MESSAGES  = 0x0001,
    TRACE_MESSAGES2 = 0x0002,
};
PRIVATE const trace_level_t s_user_trace_level[16] = {
{"messages",        "Trace messages"},
{"messages2",       "Trace messages more simple (with icons)"},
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
    hgobj timer;
    int32_t timeout;
    BOOL enable_new_clients;
    BOOL enable_acl;
    int32_t max_retained_messages;
    int32_t max_retained_payload;

    hgobj gobj_authz;
    hgobj gobj_input_side;
    hgobj gobj_top_side;
    hgobj gobj_bff_side;

    hgobj gobj_tranger_queues;
    json_t *tranger_queues;

    hgobj gobj_treedbs;
    hgobj gobj_treedb_mqtt_broker;      // service of treedb_mqtt_broker (create in gobj_treedbs)
    json_t *tranger_treedb_mqtt_broker;
    BOOL database_open;                 // FALSE: the broker was refused at the start

    json_t *normal_subs;
    json_t *shared_subs;
    json_t *shared_rr;      // {<share name>: the turn of the group, round robin}
    json_t *client_subs;    // {<client id>: {<filter as subscribed>: true}}, what sub__remove_client() removes
    json_t *deny_subscribes;

    char treedb_mqtt_broker_name[80];
    char msg2db_alarms_name[80]; // TODO review, is used?

    char treedb_name[NAME_MAX];

    uint64_t foreign_treedb_t_next;     // brake of the WARNING of treedb_event_is_mine()
    uint32_t foreign_treedb_suppressed;

    uint64_t session_quota_t_next;      // brake of the WARNING of say_session_quota()
    uint32_t session_quota_suppressed;

    uint64_t retain_quota_t_next;       // brake of the WARNING of say_retain_quota()
    uint32_t retain_quota_suppressed;

    uint64_t share_publish_t_next;      // brake of the WARNING of say_share_publish()
    uint32_t share_publish_suppressed;

    uint32_t shared_publishing;         // depth of the loops of sub__messages_queue() over shared_subs
    BOOL shared_prune_pending;          // a share group emptied during one of them, removed at its end

    json_t *acl_changed_clients;        // {<client id>: true}, their subscriptions wait for EV_CHECK_SUBSCRIPTIONS
    BOOL acl_changed_all;               // and those of every client
    BOOL acl_check_posted;              // EV_CHECK_SUBSCRIPTIONS is on its way
    json_t *acl_groups;                 // {<group id>: <its subscribe_acl, the last seen>}, acl_group_changed()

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

    priv->normal_subs = json_object();
    priv->shared_subs = json_object();
    priv->shared_rr = json_object();
    priv->client_subs = json_object();
    priv->acl_changed_clients = json_object();
    priv->acl_groups = json_object();

    /*
     *  Do copy of heavy used parameters, for quick access.
     *  HACK The writable attributes must be repeated in mt_writing method.
     */
    SET_PRIV(timeout,                   gobj_read_integer_attr)
    SET_PRIV(enable_new_clients,        gobj_read_bool_attr)
    SET_PRIV(enable_acl,                gobj_read_bool_attr)
    SET_PRIV(deny_subscribes,           gobj_read_json_attr)
    SET_PRIV(max_retained_messages,     gobj_read_integer_attr)
    SET_PRIV(max_retained_payload,      gobj_read_integer_attr)
}

/***************************************************************************
 *      Framework Method writing
 ***************************************************************************/
PRIVATE void mt_writing(hgobj gobj, const char *path)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    IF_EQ_SET_PRIV(timeout,                 gobj_read_integer_attr)
    ELIF_EQ_SET_PRIV(enable_new_clients,    gobj_read_bool_attr)
    ELIF_EQ_SET_PRIV(enable_acl,            gobj_read_bool_attr)
    ELIF_EQ_SET_PRIV(deny_subscribes,       gobj_read_json_attr)
    ELIF_EQ_SET_PRIV(max_retained_messages, gobj_read_integer_attr)
    ELIF_EQ_SET_PRIV(max_retained_payload,  gobj_read_integer_attr)
    END_EQ_SET_PRIV()

    if(strcmp(path, "enable_acl")==0) {
        post_check_subscriptions(gobj, NULL);   // what was granted with no ACL is asked now
    }
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    JSON_DECREF(priv->normal_subs)
    JSON_DECREF(priv->shared_subs)
    JSON_DECREF(priv->shared_rr)
    JSON_DECREF(priv->client_subs)
    JSON_DECREF(priv->acl_changed_clients)
    JSON_DECREF(priv->acl_groups)
}

/***************************************************************************
 *      Framework Method start
 ***************************************************************************/
PRIVATE int mt_start(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*
     *  The clients, sessions and retained messages live only in the
     *  treedb: without it every CONNECT was refused and the timer logged
     *  two ERRORs per tick (up to 7.30.26). The broker IS its database, so
     *  false is refused here and nothing else starts (mt_play refuses too)
     */
    if(!gobj_read_bool_attr(gobj, "mqtt_persistent_db")) {
        gobj_log_critical(gobj, (log_opt_t)gobj_read_integer_attr(gobj, "on_critical_error"),
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "mqtt_persistent_db false is not supported: the broker keeps its clients, sessions and retained messages in its treedb",
            "attribute",    "%s", "mqtt_persistent_db",
            NULL
        );
        return -1;
    }

    /*-----------------------------*
     *      Get Authzs service
     *-----------------------------*/
    priv->gobj_authz =  gobj_find_service("authz", TRUE);
    gobj_subscribe_event(priv->gobj_authz, 0, 0, gobj);

    /*
     *  The input side holds the queues of the database (handed to it at
     *  the play, taken back by close_database() at the stop): it is known
     *  from the start, as the database is. Up to 7.30.26 it was found at
     *  the play, and a broker that ran and never played logged the ERROR
     *  "gobj NULL" at its stop
     */
    priv->gobj_input_side = gobj_find_service("__input_side__", TRUE);

    /*-----------------------------------------*
     *  Persistent DB
     *  open_database cannot be in play/pause,
     *  EV_ON_CLOSE events are important
     *  to clear sessions/clients: yuno crash
     *-----------------------------------------*/
    if(open_database(gobj) < 0) {
        return -1;  // Error already logged
    }
    priv->database_open = TRUE;

    return 0;
}

/***************************************************************************
 *      Framework Method stop
 ***************************************************************************/
PRIVATE int mt_stop(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*-----------------------------------------*
     *  Persistent DB
     *  close_database cannot be in play/pause,
     *  EV_ON_CLOSE events are important
     *  to clear sessions/clients: yuno crash
     *-----------------------------------------*/
    if(priv->database_open) {   // else refused at the start
        priv->database_open = FALSE;
        close_database(gobj);
    }
    if(priv->gobj_authz) {
        gobj_unsubscribe_event(priv->gobj_authz, 0, 0, gobj);
    }

    return 0;
}

/***************************************************************************
 *      Framework Method play
 ***************************************************************************/
PRIVATE int mt_play(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->database_open) {
        return -1;  // Error already logged: refused at the start, no half-mode
    }

    /*-------------------------*
     *      Get services
     *-------------------------*/
    gobj_subscribe_event(priv->gobj_input_side, 0, 0, gobj);

    priv->gobj_top_side = gobj_find_service("__top_side__", TRUE);
    gobj_subscribe_event(priv->gobj_top_side, 0, 0, gobj);

    priv->gobj_bff_side = gobj_find_service("__bff_side__", FALSE);
    if(priv->gobj_bff_side) {
        gobj_subscribe_event(priv->gobj_bff_side, 0, 0, gobj);
    }

    /*-----------------------------*
     *  Broadcast timeranger
     *-----------------------------*/
    broadcast_tranger_queues(gobj);

    /*--------------------------------*
     *      Start
     *--------------------------------*/
    gobj_start_tree(priv->gobj_input_side);
    gobj_start_tree(priv->gobj_top_side);
    if(priv->gobj_bff_side) {
        gobj_start_tree(priv->gobj_bff_side);
    }

    /*
     *  Periodic timer for tasks
     */
    set_timeout_periodic(priv->timer, priv->timeout); // La verdadera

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
    if(priv->gobj_bff_side) {
        gobj_stop_tree(priv->gobj_bff_side);
    }
    gobj_stop_tree(priv->gobj_top_side);
    gobj_stop_tree(priv->gobj_input_side);

    clear_timeout(priv->timer);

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
static const json_desc_t devices_desc[] = { // HACK must match with gobj_services()
// Name             Type        Defaults    Fillspace
{"client_id",       "string",   "",         "44"},  // First item is the pkey
{"peername",        "string",   "",         "24"},
{"clean_start",     "boolean",  "",         "7"},
{"protocol_name",   "string",   "",         "10"},
{"protocol_version","integer",  "",         "10"},
{0}
};

PRIVATE json_t *cmd_list_channels(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    if(!has_database(gobj)) {
        return answer_broker_not_playing(gobj, kw);
    }
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    const char *device_id = kw_get_str(gobj, kw, "device_id", "", 0);
    BOOL opened = kw_get_bool(gobj, kw, "opened", 0, KW_WILD_NUMBER);
    json_t *jn_schema = json_desc_to_schema(devices_desc);

    json_t *jn_data = json_array();

    json_t *jn_filter = json_pack("{s:s}",
        "__gclass_name__", C_CHANNEL
    );
    if(opened) {
        json_object_set_new(jn_filter, "__state__", json_string(ST_OPENED));
    }

    json_t *dl_children = gobj_match_children_tree(priv->gobj_input_side, jn_filter);
    int idx; json_t *jn_child;
    json_array_foreach(dl_children, idx, jn_child) {
        hgobj child = (hgobj)(size_t)json_integer_value(jn_child);
        const char *id = gobj_read_str_attr(child, "client_id");
        if(empty_string(device_id) || strcmp(device_id, id)==0) {
            json_t *record = json_object();
            for(int i=0; devices_desc[i].name!=NULL; i++) {
                const char *name = devices_desc[i].name;
                json_object_set(
                    record,
                    name,
                    gobj_read_attr(child, name, gobj)
                );
            }

            json_array_append_new(jn_data, record);
        }
    }

    gobj_free_iter(dl_children);

    return msg_iev_build_response(gobj,
        0,
        0,
        jn_schema,
        jn_data,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_normal_subscribers(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    if(!has_database(gobj)) {
        return answer_broker_not_playing(gobj, kw);
    }
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    return msg_iev_build_response(gobj,
        0,
        0,
        0,
        json_incref(priv->normal_subs),
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_shared_subscribers(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    if(!has_database(gobj)) {
        return answer_broker_not_playing(gobj, kw);
    }
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    return msg_iev_build_response(gobj,
        0,
        0,
        0,
        json_incref(priv->shared_subs),
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_flatten_subscribers(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    if(!has_database(gobj)) {
        return answer_broker_not_playing(gobj, kw);
    }
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    BOOL shared = kw_get_bool(gobj, kw, "shared", 0, 0);

    json_t *flatten = NULL;
    if(shared) {
        flatten = json_flatten_dict(priv->shared_subs);
    } else {
        flatten = json_flatten_dict(priv->normal_subs);
    }

    return msg_iev_build_response(gobj,
        0,
        0,
        0,
        flatten,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_list_retains(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    if(!has_database(gobj)) {
        return answer_broker_not_playing(gobj, kw);
    }
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    const char *topic = kw_get_str(gobj, kw, "topic", "", 0);
    const char *client_id = kw_get_str(gobj, kw, "client_id", "", 0);

    json_t *jn_filter = NULL;
    if(!empty_string(topic) || !empty_string(client_id)) {
        jn_filter = json_object();
        if(!empty_string(topic)) {
            json_object_set_new(jn_filter, "id", json_string(topic));
        }
        if(!empty_string(client_id)) {
            json_object_set_new(jn_filter, "client_id", json_string(client_id));
        }
    }
    json_t *retains = gobj_list_nodes(
        priv->gobj_treedb_mqtt_broker,
        "retained_msgs",
        jn_filter,
        NULL,
        gobj
    );

    return msg_iev_build_response(gobj,
        0,
        0,
        tranger2_list_topic_desc_cols(
            priv->tranger_treedb_mqtt_broker,
            "retained_msgs"
        ),
        retains,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_remove_retains(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    if(!has_database(gobj)) {
        return answer_broker_not_playing(gobj, kw);
    }
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    const char *topic = kw_get_str(gobj, kw, "topic", "", 0);
    const char *client_id = kw_get_str(gobj, kw, "client_id", "", 0);

    json_t *jn_filter = NULL;
    if(!empty_string(topic) || !empty_string(client_id)) {
        jn_filter = json_object();
        if(!empty_string(topic)) {
            json_object_set_new(jn_filter, "id", json_string(topic));
        }
        if(!empty_string(client_id)) {
            json_object_set_new(jn_filter, "client_id", json_string(client_id));
        }
    }

    json_t *retains = gobj_list_nodes(
        priv->gobj_treedb_mqtt_broker,
        "retained_msgs",
        jn_filter,
        NULL,
        gobj
    );

    int idx; json_t *retain;
    json_array_foreach(retains, idx, retain) {
        gobj_delete_node(
            priv->gobj_treedb_mqtt_broker,
            "retained_msgs",
            json_incref(retain),
            NULL,
            gobj
        );
    }
    JSON_DECREF(retains)

    retains = gobj_list_nodes(
        priv->gobj_treedb_mqtt_broker,
        "retained_msgs",
        NULL,
        NULL,
        gobj
    );

    return msg_iev_build_response(gobj,
        0,
        json_sprintf("Delete %d retained messages", idx),
        tranger2_list_topic_desc_cols(
            priv->tranger_treedb_mqtt_broker,
            "retained_msgs"
        ),
        retains,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_list_sessions(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    if(!has_database(gobj)) {
        return answer_broker_not_playing(gobj, kw);
    }
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    const char *client_id = kw_get_str(gobj, kw, "client_id", "", 0);

    json_t *jn_filter = NULL;
    if(!empty_string(client_id)) {
        jn_filter = json_object();
        if(!empty_string(client_id)) {
            json_object_set_new(jn_filter, "client_id", json_string(client_id));
        }
    }
    json_t *sessions = gobj_list_nodes(
        priv->gobj_treedb_mqtt_broker,
        "sessions",
        jn_filter,
        NULL,
        gobj
    );

    return msg_iev_build_response(gobj,
        0,
        0,
        tranger2_list_topic_desc_cols(
            priv->tranger_treedb_mqtt_broker,
            "sessions"
        ),
        sessions,
        kw  // owned
    );
}

/***************************************************************************
 *  Callback to collect queue records for cmd_list_queues
 ***************************************************************************/
PRIVATE int list_queue_record_callback(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list,       // iterator or rt_list/rt_disk id, don't own
    json_int_t rowid,
    md2_record_ex_t *md_record,
    json_t *jn_record   // must be owned, can be null if only_md
) {
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));
    json_t *jn_data = (json_t *)(uintptr_t)kw_get_int(gobj, list, "jn_data", 0, KW_REQUIRED);
    json_int_t level = kw_get_int(gobj, list, "level", 0, 0);
    BOOL local_time = kw_get_bool(gobj, list, "local_time", 0, 0);

    mqtt_msg_state_t state_ = md_record->user_flag & TR2Q_STATE_MASK;
    const char *state = msg_flag_state_to_str(state_);

    if(level == 3) {
        json_object_set_new(jn_record, "state_name", json_string(state));
        json_array_append_new(jn_data, jn_record);
    } else {
        char bf[PATH_MAX];
        switch(level) {
            case 0:
                tranger2_print_md0_record(bf, sizeof(bf), key, rowid, md_record, local_time);
                break;
            case 2:
                tranger2_print_md2_record(
                    bf, sizeof(bf), tranger, topic, key, rowid, md_record, local_time
                );
                break;
            case 1:
            default:
                tranger2_print_md1_record(bf, sizeof(bf), key, rowid, md_record, local_time);
                break;
        }
        json_array_append_new(jn_data, json_string(bf));
        JSON_DECREF(jn_record)
    }
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
static const json_desc_t queues_desc[] = {
// Name             Type        Defaults    Fillspace
{"topic",           "string",   "",         "30"},  // First item is the pkey
{"state_name",      "string",   "",         "17"},
{"client_id",       "string",   "",         "20"},
{"tm",              "time",     "",         "10"},
{"mid",             "integer",  "",         "6"},
{"qos",             "integer",  "",         "3"},
{"expiry_interval", "integer",  "",         "10"},
{"retain",          "boolean",  "",         "6"},
{"dup",             "boolean",  "",         "5"},
{"properties",      "dict",     "",         "10"},
{0}
};

PRIVATE json_t *cmd_list_queues(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    if(!has_database(gobj)) {
        return answer_broker_not_playing(gobj, kw);
    }
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    const char *queue_name = kw_get_str(gobj, kw, "queue", "", 0);
    json_int_t level = kw_get_int(gobj, kw, "level", 1, KW_WILD_NUMBER);
    BOOL pending = kw_get_bool(gobj, kw, "pending", 1, KW_WILD_NUMBER);
    json_int_t qos = kw_get_int(gobj, kw, "qos", 0, KW_WILD_NUMBER);
    BOOL local_time = kw_get_bool(gobj, kw, "local_time", 1, KW_WILD_NUMBER);
    json_t *jn_schema = NULL;

    const char *directory = kw_get_str(
        gobj, priv->tranger_queues, "directory", "", KW_REQUIRED
    );

    json_t *jn_data = NULL;
    if(empty_string(queue_name)) {
        // Get list of queue names (topic directories on disk)
        jn_data = tranger2_list_topic_names(priv->tranger_queues);
        if(!jn_data) {
            /*
             *  Error already logged, the cause there. Not read back from
             *  gobj_log_last_message(): a process-global buffer, not a
             *  return value of the function that failed.
             */
            return msg_iev_build_response(gobj,
                -1,
                json_sprintf("%s: cannot list the topics of the store, see the log",
                    gobj_yuno_role_plus_name()),
                0,
                0,
                kw  // owned
            );
        }
    } else {
        if(!subdir_exists(directory, queue_name)) {
            return msg_iev_build_response(gobj,
                -1,
                json_sprintf("Queue not found: %s", queue_name),
                jn_schema,
                jn_data,
                kw  // owned
            );
        }

        jn_data = json_array();

        json_t *match_cond = json_object();
        json_object_set_new(
            match_cond,
            "load_record_callback",
            json_integer((json_int_t)(uintptr_t)list_queue_record_callback)
        );

        /*
         *  Both conditions in one mask: up to 7.25.4 `qos=` replaced the
         *  pending bit of `pending=1`, and listed the delivered messages too
         */
        json_int_t mask_set = pending? TR2Q_MSG_PENDING : 0;
        if(qos) {
            mask_set |= (qos==1)? mqtt_m_qos1 : mqtt_m_qos2;
        }
        if(mask_set) {
            json_object_set_new(match_cond, "user_flag_mask_set", json_integer(mask_set));
        }
        if(!pending) {
            json_object_set_new(match_cond, "user_flag_mask_notset", json_integer(TR2Q_MSG_PENDING));
        }

        if(level < 3) {
            json_object_set_new(match_cond, "only_md", json_true());
        } else {
            jn_schema = json_desc_to_schema(queues_desc);
        }

        json_t *jn_extra = json_pack("{s:I, s:I, s:b}",
            "jn_data", (json_int_t)(uintptr_t)jn_data,
            "level", level,
            "local_time", local_time
        );

        json_t *tr_list = tranger2_open_list( // WARNING the topic will be opened if not yet.
            priv->tranger_queues,
            queue_name,
            match_cond,     // owned
            jn_extra,       // owned
            NULL,           // rt_id
            FALSE,          // rt_by_disk
            NULL            // creator
        );

        /*
         *  A queue that cannot be opened, or whose messages cannot all be
         *  read, is not an empty (or a short) queue: up to 7.25.4 both
         *  answered 0 with the list they got
         */
        if(!tr_list) {
            // Error already logged
            JSON_DECREF(jn_schema)
            JSON_DECREF(jn_data)
            return msg_iev_build_response(gobj,
                -1,
                json_sprintf("%s: cannot open the queue '%s', see the log",
                    gobj_yuno_role_plus_name(), queue_name),
                0,
                0,
                kw  // owned
            );
        }
        BOOL load_failed = json_is_true(json_object_get(tr_list, "load_failed"));
        tranger2_close_list(priv->tranger_queues, tr_list);
        if(load_failed) {
            // Error already logged
            return msg_iev_build_response(gobj,
                -1,
                json_sprintf("%s: the messages of the queue '%s' cannot all be read, "
                    "the list is PARTIAL, see the log",
                    gobj_yuno_role_plus_name(), queue_name),
                jn_schema,
                jn_data,
                kw  // owned
            );
        }
    }

    return msg_iev_build_response(gobj,
        0,
        0,
        jn_schema,
        jn_data,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_clean_queues(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    if(!has_database(gobj)) {
        return answer_broker_not_playing(gobj, kw);
    }
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_queues = tranger2_list_topic_names(priv->tranger_queues);
    if(!jn_queues) {
        // Error already logged, the cause there (see cmd_list_queues)
        return msg_iev_build_response(gobj,
            -1,
            json_sprintf("%s: cannot list the topics of the store, nothing cleaned, see the log",
                gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    json_t *jn_data = json_object();
    json_t *jn_data_queues = json_array();
    json_t *jn_data_sessions = json_array();
    json_object_set_new(jn_data, "sessions", jn_data_sessions);
    json_object_set_new(jn_data, "queues", jn_data_queues);

    int idx; json_t *topic;
    json_array_foreach(jn_queues, idx, topic) {
        char client_id[NAME_MAX];

        /*
         *  Find the name of the client removing suffix "-IN" or "-OUT"
         */
        const char *topic_name = json_string_value((topic));
        snprintf(client_id, sizeof(client_id), "%s", topic_name);
        int len = (int)strlen(client_id);
        if(len > 4 && strcmp(client_id + len - 4, "-OUT") == 0) {
            client_id[len - 4] = '\0';
        } else if(len > 3 && strcmp(client_id + len - 3, "-IN") == 0) {
            client_id[len - 3] = '\0';
        }

        json_t *session = gobj_get_node(
            priv->gobj_treedb_mqtt_broker,
            "sessions",
            json_pack("{s:s}", "id", client_id),
            NULL,
            gobj
        );

        BOOL delete_queue = FALSE;
        if(session) {
            /*
             * If not persistent session and not in session: remove queue and session
             */
            BOOL in_session = kw_get_bool(gobj, session, "in_session", FALSE, 0);
            if(!in_session) {
                int protocol_version = (int)kw_get_int(gobj, session, "protocol_version", 0, 0);
                uint32_t session_expiry_interval = (uint32_t)kw_get_int(gobj, session, "session_expiry_interval", 0, 0);
                BOOL clean_start = kw_get_bool(gobj, session, "clean_start", TRUE, 0);

                BOOL non_persistent =
                    (protocol_version == mqtt_p_mqtt5 && session_expiry_interval == 0) ||
                    (protocol_version != mqtt_p_mqtt5 && clean_start == TRUE);

                if(non_persistent) {
                    delete_queue = TRUE;
                    gobj_delete_node(
                        priv->gobj_treedb_mqtt_broker,
                        "sessions",
                        json_incref(session),  // owned
                        json_pack("{s:b}", "force", 1),
                        gobj
                    );
                    json_array_append_new(jn_data_sessions, json_string(topic_name));
                    sub__remove_client(gobj, client_id);
                }
            }
            JSON_DECREF(session)
        } else {
            /*
             *  If client doesn't exist then remove queue
             */
            delete_queue = TRUE;
        }

        if(delete_queue) {
            tranger2_delete_topic(priv->tranger_queues, topic_name);
            json_array_append_new(jn_data_queues, json_string(topic_name));
        }
    }

    JSON_DECREF(jn_queues)

    return msg_iev_build_response(gobj,
        0,
        json_sprintf("Cleaned queues: %d, cleaned sessions: %d",
            (int)json_array_size(jn_data_queues),
            (int)json_array_size(jn_data_sessions)
        ),
        0,
        jn_data,
        kw  // owned
    );
}


                    /***************************
                     *      Local Methods
                     ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE BOOL has_database(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    return priv->database_open;
}

/***************************************************************************
 *  The answer of a command that needs the treedb, the input side or the
 *  subscriptions, when the broker refused to start (mqtt_persistent_db
 *  false, or a database that cannot be opened or that its keys do not
 *  read, with on_critical_error 0): it has none of them and never plays.
 *  Up to 7.30.26 those commands answered as an empty broker, after ERRORs
 ***************************************************************************/
PRIVATE json_t *answer_broker_not_playing(hgobj gobj, json_t *kw)
{
    return msg_iev_build_response(gobj,
        -1,
        json_sprintf("%s: broker not playing (%s)",
            gobj_yuno_role_plus_name(),
            gobj_read_bool_attr(gobj, "mqtt_persistent_db")?
                "its database is not open, see the log" : "mqtt_persistent_db false is refused at start"
        ),
        0,
        0,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int open_database(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*--------------------------------------------------------------*
     *      Path of Treedb/Timeranger System
     *
     *  {yuneta_root_dir}/"store"/
     *      {C_MQTT_BROKER.mqtt_service}/
     *          {agent.environment.node_owner}/
     *              {agent.realm_id}/
     *                  {C_MQTT_BROKER.mqtt_tenant}
     *
     *  Example:
     *  "/yuneta/store/mqtt-broker-db/cia/demo.sample.com/tenant"
     *--------------------------------------------------------------*/

    /*---------------------------------------*
     *      Get Path
     *---------------------------------------*/
    const char *mqtt_service = gobj_read_str_attr(gobj, "mqtt_service");
    const char *mqtt_tenant = gobj_read_str_attr(gobj, "mqtt_tenant");
    if(empty_string(mqtt_service)) {
        mqtt_service = gobj_yuno_role();
    }
    if(empty_string(mqtt_tenant)) {
        mqtt_tenant = gobj_yuno_name();
    }

    char path[PATH_MAX];
    if(!yuneta_realm_store_dir(
        path,
        sizeof(path),
        mqtt_service,
        gobj_yuno_realm_owner(),
        gobj_yuno_realm_id(),
        mqtt_tenant,  // tenant
        "",  // gclass-treedb controls the directories
        TRUE
    )) {
        gobj_log_critical(gobj, LOG_OPT_EXIT_ZERO,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot build or create the store directory",
            "mqtt_service", "%s", mqtt_service,
            "mqtt_tenant",  "%s", mqtt_tenant,
            NULL
        );
        return -1;
    }

    /*-------------------------------------------*
     *          Create Treedb System
     *-------------------------------------------*/
    json_t *kw_treedbs = json_pack("{s:s, s:s, s:b, s:i, s:i, s:i, s:s}",
        "path", path,
        "filename_mask", "%Y",  // to management treedbs we don't need multi-files (per day)
        "master", 1,
        "xpermission", 02770,
        "rpermission", 0660,
        "exit_on_error", LOG_OPT_EXIT_ZERO,
        "keys_file", gobj_read_str_attr(gobj, "keys_file")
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
    gobj_subscribe_event(priv->gobj_treedbs, 0, 0, gobj);
    gobj_start_tree(priv->gobj_treedbs);

    /*-------------------------------------------*
     *      Open treedb_mqtt_broker service
     *-------------------------------------------*/
    helper_quote2doublequote(treedb_schema_mqtt_broker);
    json_t *jn_treedb_schema_mqtt_broker = legalstring2json(treedb_schema_mqtt_broker, TRUE);
    if(parse_schema(jn_treedb_schema_mqtt_broker)<0) {
        /*
         *  Exit if schema fails
         */
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_APP,
            "msg",          "%s", "Parse schema fails",
            NULL
        );
        exit(-1);
    }


    const char *treedb_name_ = kw_get_str(gobj,
        jn_treedb_schema_mqtt_broker,
        "id",
        "treedb_mqtt_broker",
        KW_REQUIRED
    );
    snprintf(priv->treedb_mqtt_broker_name, sizeof(priv->treedb_mqtt_broker_name), "%s", treedb_name_);

    /*
     *  The authz of these commands is asked with the yuno's user, read from
     *  this gobj (their `src`), as the agent and the controlcenter do. It
     *  was stamped in the kw, which makes a command a PEER's: C_TREEDB
     *  refuses a peer's impose_c_schema, and asks a peer's open what it
     *  does not ask the code's.
     */
    gobj_write_str_attr(gobj, "__username__", gobj_read_str_attr(gobj_yuno(), "__username__"));

    json_t *jn_resp = gobj_command(priv->gobj_treedbs,
        "open-treedb",
        json_pack("{s:s, s:i, s:s, s:o, s:b}",
            "filename_mask", "%Y",
            "exit_on_error", 0,
            "treedb_name", priv->treedb_mqtt_broker_name,
            "treedb_schema", jn_treedb_schema_mqtt_broker,
            "impose_c_schema", 1    // the binary imposes its schema, whatever the attribute says
        ),
        gobj
    );
    int result = (int)kw_get_int(gobj, jn_resp, "result", -1, KW_REQUIRED);
    if(result < 0) {
        const char *comment = kw_get_str(gobj, jn_resp, "comment", "", KW_REQUIRED);
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_APP,
            "msg",          "%s", comment,
            NULL
        );
    }
    json_decref(jn_resp);

    /*
     *  Get timeranger of treedb_mqtt_broker, it'll be used for alarms too.
     *  An open that failed can leave its service: it is not a database.
     */
    priv->gobj_treedb_mqtt_broker = result < 0?
        NULL: gobj_find_service(priv->treedb_mqtt_broker_name, FALSE);
    if(priv->gobj_treedb_mqtt_broker) {
        priv->tranger_treedb_mqtt_broker = gobj_read_pointer_attr(priv->gobj_treedb_mqtt_broker, "tranger");
    }
    if(!priv->tranger_treedb_mqtt_broker) {
        gobj_log_critical(gobj, (log_opt_t)gobj_read_integer_attr(gobj, "on_critical_error"),
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "The database of the broker cannot be opened: the broker does not play",
            "path",         "%s", path,
            "treedb_name",  "%s", priv->treedb_mqtt_broker_name,
            NULL
        );
        close_treedb_mqtt_broker(gobj);
        return -1;
    }
    gobj_subscribe_event(priv->gobj_treedb_mqtt_broker, EV_TREEDB_NODE_CREATED, 0, gobj);
    gobj_subscribe_event(priv->gobj_treedb_mqtt_broker, EV_TREEDB_NODE_UPDATED, 0, gobj);
    gobj_subscribe_event(priv->gobj_treedb_mqtt_broker, EV_TREEDB_NODE_DELETED, 0, gobj);
    gobj_subscribe_event(priv->gobj_treedb_mqtt_broker, EV_TREEDB_NODE_LINKED, 0, gobj);
    gobj_subscribe_event(priv->gobj_treedb_mqtt_broker, EV_TREEDB_NODE_UNLINKED, 0, gobj);

    /*
     *  A client or a group whose last record is not read is not in the
     *  treedb, and what it was denied is not known. The queues have the
     *  same keys, and what is not read there is a message.
     */
    json_t *jn_keys_info = tranger2_keys_info(priv->tranger_treedb_mqtt_broker);
    BOOL reads_all = kw_get_bool(gobj, jn_keys_info, "reads_all", 0, KW_REQUIRED);
    JSON_DECREF(jn_keys_info)
    if(!reads_all) {
        gobj_log_critical(gobj, (log_opt_t)gobj_read_integer_attr(gobj, "on_critical_error"),
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TRANGER,
            "msg",          "%s", "The database of the broker is encrypted, and its keys do not read all of it (keys_file): the broker does not play",
            "path",         "%s", path,
            NULL
        );
        close_treedb_mqtt_broker(gobj);
        return -1;
    }

    /*
     *  The subscriptions of the persistent sessions: they live in the trees
     *  only while the broker runs
     */
    subs__restore(gobj);

    /*---------------------------------------*
     *      Open Msg2db (ALARMS)
     *---------------------------------------*/
    helper_quote2doublequote(msg2db_schema_alarms);
    json_t *jn_msg2db_schema_alarms = legalstring2json(msg2db_schema_alarms, TRUE);
    if(parse_schema(jn_msg2db_schema_alarms)<0) {
        /*
         *  Exit if schema fails
         */
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_APP,
            "msg",          "%s", "Parse schema fails",
            NULL
        );
        exit(-1);
    }

    /*
     *  Use the same tranger as the broker's treedb, a "%Y" based.
     */
    const char *msg2db_name_ = kw_get_str(gobj,
        jn_msg2db_schema_alarms,
        "id",
        "msg2db_alarms",
        KW_REQUIRED
    );
    snprintf(priv->msg2db_alarms_name, sizeof(priv->msg2db_alarms_name), "%s", msg2db_name_);

    msg2db_open_db(
        priv->tranger_treedb_mqtt_broker,
        priv->msg2db_alarms_name,   // msg2db_name, got from jn_schema
        jn_msg2db_schema_alarms,    // owned
        "persistent"
    );

    /*---------------------------------------*
     *      Open qmsgs Timeranger
     *---------------------------------------*/
    if(!yuneta_realm_store_dir(
        path,
        sizeof(path),
        mqtt_service,
        gobj_yuno_realm_owner(),
        gobj_yuno_realm_id(),
        mqtt_tenant,  // tenant
        "qmsgs",
        TRUE
    )) {
        gobj_log_critical(gobj, LOG_OPT_EXIT_ZERO,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot build or create the store directory",
            "mqtt_service", "%s", mqtt_service,
            "mqtt_tenant",  "%s", mqtt_tenant,
            NULL
        );
        return -1;
    }

    json_t *kw_tranger_qmsgs = json_pack("{s:s, s:b, s:i, s:s}",
        "path", path,
        "master", 1,
        "on_critical_error", (int)(LOG_OPT_EXIT_ZERO),
        "keys_file", gobj_read_str_attr(gobj, "keys_file")
    );
    priv->gobj_tranger_queues = gobj_create_service(
        "tranger_queues",
        C_TRANGER,
        kw_tranger_qmsgs,
        gobj
    );
    gobj_start(priv->gobj_tranger_queues);

    priv->tranger_queues = gobj_read_pointer_attr(priv->gobj_tranger_queues, "tranger");

    /*
     *  The sessions whose connection the broker never closed (it died):
     *  with the queues open, a will published here reaches them
     */
    sessions__close_orphans(gobj);

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void close_treedb_mqtt_broker(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->gobj_treedbs) {
        /*---------------------------------------*
         *      Close treedb
         *---------------------------------------*/
        json_decref(gobj_command(priv->gobj_treedbs,
            "close-treedb",
            json_pack("{s:s}",
                "treedb_name", priv->treedb_mqtt_broker_name
            ),
            gobj
        ));

        /*-------------------------*
         *      Stop treedbs
         *-------------------------*/
        gobj_unsubscribe_event(priv->gobj_treedbs, 0, 0, gobj);
        gobj_stop_tree(priv->gobj_treedbs);
        EXEC_AND_RESET(gobj_destroy, priv->gobj_treedbs)
    }

    /*
     *  The treedb and its timeranger went with the close: their pointers go
     *  too, and what comes after the stop finds no database (ac_on_close()).
     *  Up to 7.30.26 they were kept, and a close that came late used the
     *  destroyed treedb
     */
    priv->gobj_treedb_mqtt_broker = 0;
    priv->tranger_treedb_mqtt_broker = 0;
    json_object_clear(priv->acl_groups);    // the next open can bring other groups
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int close_database(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*---------------------------------------*
     *      Close Msg2db Alarms
     *---------------------------------------*/
    msg2db_close_db(
        priv->tranger_treedb_mqtt_broker,
        priv->msg2db_alarms_name
    );

    close_treedb_mqtt_broker(gobj);

    /*-------------------------*
     *  Stop tranger_queues
     *-------------------------*/
    gobj_stop(priv->gobj_tranger_queues);
    EXEC_AND_RESET(gobj_destroy, priv->gobj_tranger_queues)
    priv->tranger_queues = 0;

    /*-----------------------------*
     *  Broadcast timeranger
     *-----------------------------*/
    broadcast_tranger_queues(gobj);

    return 0;
}

/***************************************************************************
 *  Broadcast htopic frame
 ***************************************************************************/
PRIVATE int cb_set_htopic_frame(
    hgobj child,
    void *user_data,
    void *user_data2,
    void *user_data3)
{
    const char *attr = user_data;
    void *value = user_data2;

    if(gobj_has_attr(child, attr)) {
        gobj_write_pointer_attr(child, attr, value);
    }
    return 0;
}
PRIVATE int broadcast_tranger_queues(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_walk_gobj_children_tree(
        priv->gobj_input_side,
        WALK_TOP2BOTTOM,
        cb_set_htopic_frame,
        "tranger_queues",
        priv->tranger_queues,
        NULL
    );

    return 0;
}

/***************************************************************************
 *  MQTT Subscription Management for Yunetas
 ***************************************************************************
 *  Local functions for managing MQTT subscriptions using JSON trees.
 *  Provides add, remove, and search operations with wildcard support.
 *
 *  Tree structure:
 *  {
 *    "topic_level": {
 *      "subtopic": {
 *        "/subs": {
 *          "client_id_1": {"qos": 1, "ids": [123], "options": 0},
 *          "client_id_2": {"qos": 2, "ids": [100,200], "options": 1}
 *      }
 *    }
 *  }
 ***************************************************************************/
// PRIVATE void print_levels(char *prefix, char **levels) // For debugging
// {
//     printf("==> %s\n", prefix);
//     for(int i = 0; levels[i] != NULL; i++) {
//         printf("level %d: %s\n", i, levels[i]);
//     }
// }

/***************************************************************************
 *  strtok_hier - Hierarchical Topic Tokenizer
 *
 *  Splits strings by '/' (MQTT topic separator).
 *  Modifies the original string by inserting '\0' at '/' positions.
 ***************************************************************************/
PRIVATE char *strtok_hier(char *str, char **saveptr)
{
    if(str != NULL) {
        *saveptr = str;
    }

    if(*saveptr == NULL) {
        return NULL;
    }

    char *c = strchr(*saveptr, '/');

    if(c) {
        str = *saveptr;
        *saveptr = c + 1;
        c[0] = '\0';
    } else if(*saveptr) {
        str = *saveptr;
        *saveptr = NULL;
    }

    return str;
}

/***************************************************************************
 *  topic_tokenize - Parse MQTT topic into array of levels
 *
 *  Parameters:
 *      topic       - Input topic string (e.g., "sport/tennis/#")
 *      local_topic - Output: duplicated string (caller must free with gbmem_free)
 *      levels      - Output: NULL-terminated array (caller must free with gbmem_free)
 *      sharename   - Output: shared subscription name (NULL if not shared)
 *
 *  Returns:
 *      0 on success, -1 on error
 *
 *  Output Examples:
 *  +-----------------------------+--------------------------------+-----------+
 *  | Input subtopic              | topics[] array                 | sharename |
 *  +-----------------------------+--------------------------------+-----------+
 *  | "sport/tennis"              | ["", "sport", "tennis", NULL]  | NULL      |
 *  | "sport/tennis/#"            | ["", "sport", "tennis", "#",   | NULL      |
 *  |                             |  NULL]                         |           |
 *  | "$SYS/broker/load"          | ["$SYS", "broker", "load",     | NULL      |
 *  |                             |  NULL]                         |           |
 *  | "$share/group1/sport/tennis"| ["", "sport", "tennis", NULL]  | "group1"  |
 *  +-----------------------------+--------------------------------+-----------+
 *
 *  Key Design Notes:
 *  - Regular topics get an empty string "" prefix for uniform tree traversal
 *  - System topics ($SYS, etc.) do NOT get the prefix (start with '$')
 *  - Shared subscriptions ($share/name/topic) extract the group name and
 *    return the actual topic with the "" prefix
 *
 *  Memory Management:
 *  - Caller must free both *local_sub and *topics on success
 *  - topics[] pointers reference memory inside local_sub (don't free individually)
 ***************************************************************************/
PRIVATE int topic_tokenize(
    const char *topic,
    char **local_topic,
    char ***levels,
    const char **sharename
)
{
    size_t len = strlen(topic);
    if(len == 0) {
        return -1;
    }

    /*----------------------------------------------------------------------*
     *  Duplicate the input string
     *  We need a working copy because strtok_hier modifies it
     *  in-place by inserting '\0' characters at '/' positions
     *----------------------------------------------------------------------*/
    *local_topic = gbmem_strdup(topic);
    if((*local_topic) == NULL) {
        // Error already logged
        return -1;
    }

    /*----------------------------------------------------------------------*
     *  Count topic levels
     *          Count '/' separators to determine array size needed
     *
     *          Example: "sport/tennis/player"
     *                         ^      ^
     *                         |      +-- 2nd '/'
     *                         +-- 1st '/'
     *                   count = 3 (two separators + 1)
     *----------------------------------------------------------------------*/
    int count = 0;
    char *saveptr = *local_topic;
    while(saveptr) {
        saveptr = strchr(&saveptr[1], '/'); /* Start search from position 1 */
        count++;
    }

    /*----------------------------------------------------------------------*
     *  Allocate levels array
     *          Size = count + 3 to accommodate:
     *            - Potential empty string prefix for regular topics
     *            - Potential $share and sharename slots
     *            - NULL terminator
     *----------------------------------------------------------------------*/
    *levels = gbmem_malloc((size_t)(count + 3) * sizeof(char *));
    if((*levels) == NULL) {
        // Error already logged
        gbmem_free(*local_topic);
        *local_topic = NULL;
        return -1;
    }
    memset(*levels, 0, (size_t)(count + 3) * sizeof(char *));

    /*----------------------------------------------------------------------*
     *  Add empty string prefix for regular topics
     *          Regular topics (not starting with '$') get an empty string
     *          prepended. This normalizes the array structure so that
     *          subscription tree traversal works uniformly.
     *
     *          Why? The subscription tree root has children for:
     *            - "" (empty) -> regular topics branch
     *            - "$SYS"     -> system topics branch
     *            - "$share"   -> shared subscriptions (processed later)
     *
     *          Example results:
     *            "sport/tennis"    -> ["", "sport", "tennis", NULL]
     *            "$SYS/broker"     -> ["$SYS", "broker", NULL]
     *----------------------------------------------------------------------*/
    int level_index = 0;
    if((*local_topic)[0] != '$') {
        (*levels)[level_index] = "";
        level_index++;
    }

    /*----------------------------------------------------------------------*
     *  Tokenize the topic string
     *          Split by '/' and store pointers in the topics array
     *
     *          After this loop for "sport/tennis/player":
     *            topics[0] = ""        (from step 5)
     *            topics[1] = "sport"
     *            topics[2] = "tennis"
     *            topics[3] = "player"
     *            topics[4] = NULL      (from calloc initialization)
     *----------------------------------------------------------------------*/
    char *token = strtok_hier((*local_topic), &saveptr);
    while(token) {
        (*levels)[level_index] = token;
        level_index++;
        token = strtok_hier(NULL, &saveptr);
    }

    /*----------------------------------------------------------------------*
     *  Handle shared subscriptions ($share/groupname/topic/...)
     *
     *          MQTT 5.0 shared subscriptions format:
     *            $share/{ShareName}/{TopicFilter}
     *
     *          Example: "$share/consumer-group/sport/tennis/#"
     *            - ShareName: "consumer-group"
     *            - TopicFilter: "sport/tennis/#"
     *
     *          Processing:
     *            1. Validate format (minimum 3 levels, non-empty topic)
     *            2. Extract sharename
     *            3. Remove $share and sharename from array
     *            4. Add empty prefix (treat as regular topic)
     *
     *          Before: ["$share", "consumer-group", "sport", "tennis", "#"]
     *          After:  ["", "sport", "tennis", "#", NULL]
     *                  sharename = "consumer-group"
     *----------------------------------------------------------------------*/
    if(strcmp((*levels)[0], "$share") == 0) {
        /*
         *  Validate shared subscription format:
         *  - Must have at least 3 parts: $share, sharename, topic
         *  - Topic filter cannot be empty (count==3 with empty [2])
         */
        if(count < 3 || (count == 3 && strlen((*levels)[2]) == 0)) {
            gbmem_free(*local_topic);
            gbmem_free(*levels);
            *local_topic = NULL;
            *levels = NULL;
            return -1;
        }

        /*
         *  Extract the share group name if caller wants it
         */
        if(sharename) {
            (*sharename) = (*levels)[1];
        }

        /*
         *  Shift array to remove $share and sharename:
         *
         *  Before: [0]="$share" [1]="group" [2]="sport" [3]="tennis" [4]=NULL
         *
         *  Shift loop (i from 1 to count-2):
         *    i=1: [1] = [2] -> [1]="sport"
         *    i=2: [2] = [3] -> [2]="tennis"
         *    i=3: [3] = [4] -> [3]=NULL
         *
         *  After:  [0]="$share" [1]="sport" [2]="tennis" [3]=NULL
         *
         *  Then fix [0] and ensure NULL termination:
         *  Final:  [0]="" [1]="sport" [2]="tennis" [3]=NULL
         */
        for(int i = 1; i < count - 1; i++) {
            (*levels)[i] = (*levels)[i + 1];
        }
        (*levels)[0] = "";
        (*levels)[count - 1] = NULL;
    }

    return 0;
}

/***************************************************************************
 *  get_or_create_node - Navigate/create tree path
 *
 *  Traverses the JSON tree following the levels array.
 *  Creates intermediate nodes if they don't exist.
 *
 *  Parameters:
 *      root   - Root JSON object of the tree
 *      levels - NULL-terminated array of topic levels
 *
 *  Returns:
 *      JSON object at the leaf node, or NULL on error
 ***************************************************************************/
PRIVATE json_t *get_or_create_node(json_t *root, char **levels)
{
    json_t *current = root;

    /*
     *  Skip levels[0] for regular topics (empty string prefix "")
     *  Start at levels[0] for $ topics ($SYS, $TopicA, etc.) since
     *  they don't have the empty prefix and levels[0] is the actual first level
     */
    int start = (levels[0][0] == '$') ? 0 : 1;
    for(int i = start; levels[i] != NULL; i++) {
        json_t *child = json_object_get(current, levels[i]);
        if(!child) {
            /*
             *  Node doesn't exist, create it
             */
            child = json_object();
            if(!child) {
                return NULL;
            }
            if(json_object_set_new(current, levels[i], child) < 0) {
                return NULL;    // child is already released: json_object_set_new() owns it also when it fails
            }
        }
        current = child;
    }

    return current;
}

/***************************************************************************
 *  collect_subscribers - Collect client_ids from /subs dict
 *
 *  Parameters:
 *      node        - JSON node that may contain /subs
 *      subscribers - JSON dict to append client_ids to
 ***************************************************************************/
PRIVATE void collect_subscribers(hgobj gobj, json_t *node, json_t *subscribers)
{
    json_t *subs = json_object_get(node, SUBS_KEY);
    if(!subs) {
        // Normal case: intermediate nodes in the subscription tree don't have /subs
        return;
    }

    const char *client_id;
    json_t *sub_info;
    json_object_foreach(subs, client_id, sub_info) {
        json_t *existing = json_object_get(subscribers, client_id);
        if(!existing) {
            /*
             *  First match for this client, and for most the only one: the
             *  subscription of the tree itself ({qos, id, options}), with a
             *  reference, not a copy. Up to 7.33.0 an entry of its own was
             *  built for each subscriber of each PUBLISH (a dict, two
             *  integers and a list: 11% of what the broker runs to deliver
             *  to one subscriber). subs__send() reads both forms.
             */
            json_object_set(subscribers, client_id, sub_info);
            continue;
        }

        /*
         *  Client already matched another subscription
         *  - Keep the highest QoS
         *  - Append subscription ID to list
         */
        json_t *ids = json_object_get(existing, "ids");
        if(!ids) {
            /*
             *  Second match: its entry, {qos, options, ids}, made of the
             *  subscription matched first
             */
            json_t *entry = json_object();
            int qos = (int)json_integer_value(json_object_get(existing, "qos"));
            int options = (int)json_integer_value(json_object_get(existing, "options"));
            json_object_set_new(entry, "qos", json_integer(qos));
            json_object_set_new(entry, "options", json_integer(options));
            ids = json_array();
            json_object_set_new(entry, "ids", ids);

            int id = (int)json_integer_value(json_object_get(existing, "id"));
            if(id > 0) {
                json_array_append_new(ids, json_integer(id));
            }
            json_object_set_new(subscribers, client_id, entry);
            existing = entry;
        }
        int existing_qos = (int)json_integer_value(json_object_get(existing, "qos"));
        int new_qos = (int)json_integer_value(json_object_get(sub_info, "qos"));
        if(new_qos > existing_qos) {
            json_object_set_new(existing, "qos", json_integer(new_qos));
        }
        json_int_t new_id = json_integer_value(json_object_get(sub_info, "id"));
        if(new_id > 0) {
            json_array_append_new(ids, json_integer(new_id));
        }
    }
}

/***************************************************************************
 *  What subs__send() reads of the message of a PUBLISH, read once for all
 *  its subscribers (up to 7.33.0, seven lookups for each one)
 ***************************************************************************/
typedef struct {
    const char *topic;
    BOOL retain;
    int qos;
    json_int_t tm;
    json_int_t expiry_interval;
    gbuffer_t *gbuf;
    json_t *properties;     // not yours
} publish_fields_t;

/***************************************************************************
 *  search_recursive - Recursive wildcard-aware search
 *
 *  Searches the subscription tree matching against published topic levels.
 *  Handles '+' (single-level) and '#' (multi-level) wildcards.
 *
 *  Parameters:
 *      node        - Current JSON node in subscription tree
 *      pub_levels  - Array of published topic levels (NOT wildcards)
 *      level_index - Current index in pub_levels
 *      subscribers - Collect the subscribers
 ***************************************************************************/
PRIVATE void search_recursive( // sub__search
    hgobj gobj,
    json_t *node,
    char **pub_levels,
    int level_index,
    json_t *subscribers
)
{
    const char *current_level = pub_levels[level_index];

    /*-----------------------------------------------------------*
     *  Check '#' wildcard (matches rest of topic at any point)
     *-----------------------------------------------------------*/
    json_t *multi_wildcard = json_object_get(node, "#");
    if(multi_wildcard) {
        collect_subscribers(gobj, multi_wildcard, subscribers);
    }

    /*------------------------------------------------------------------*
     *  End of published topic - collect subscribers from current node
     *------------------------------------------------------------------*/
    if(current_level == NULL) {
        collect_subscribers(gobj, node, subscribers);
        return;
    }

    /*---------------------------------------------*
     *  Check '+' wildcard (matches single level)
     *---------------------------------------------*/
    json_t *wildcard_child = json_object_get(node, "+");
    if(wildcard_child) {
        search_recursive(gobj, wildcard_child, pub_levels, level_index + 1, subscribers);
    }

    /*---------------------*
     *  Check exact match
     *---------------------*/
    json_t *child = json_object_get(node, current_level);
    if(child) {
        search_recursive(gobj, child, pub_levels, level_index + 1, subscribers);
    }
}

/***************************************************************************
 *  The topic tree of a shared subscription group: shared_subs is
 *  {<share name>: <tree like normal_subs>}, so each group of a filter gets
 *  its copy of a message [MQTT 5 4.8.2]. The share name comes from the
 *  client: a key, never a path. Up to 7.31.1 the share name was not kept,
 *  and every group of a filter was one: only one of them received
 ***************************************************************************/
PRIVATE json_t *shared_group_tree(hgobj gobj, const char *sharename, BOOL create)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *tree = json_object_get(priv->shared_subs, sharename);
    if(!tree && create) {
        tree = json_object();
        if(!tree || json_object_set_new(priv->shared_subs, sharename, tree) < 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MEMORY,
                "msg",          "%s", "Failed to create the tree of a share group",
                "sharename",    "%s", sharename,
                NULL
            );
            return NULL;
        }
    }
    return tree;
}

/***************************************************************************
 *  A share group left with no subscription leaves shared_subs, and its
 *  turn with it. Not while sub__messages_queue() walks shared_subs: a
 *  delivery can end a connection inside it (the close of a temporary
 *  session removes its subscriptions), and that loop holds the group and
 *  the next one. Then the empty tree stays, matches nothing, and the loop
 *  removes it when it ends (shared_groups_prune()).
 ***************************************************************************/
PRIVATE void shared_group_remove(hgobj gobj, const char *sharename)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->shared_publishing > 0) {
        priv->shared_prune_pending = TRUE;
        return;
    }
    json_object_del(priv->shared_rr, sharename);
    json_object_del(priv->shared_subs, sharename);
}

/***************************************************************************
 *  Remove the share groups emptied while sub__messages_queue() walked them
 ***************************************************************************/
PRIVATE void shared_groups_prune(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->shared_prune_pending = FALSE;
    const char *sharename; json_t *tree; void *tmp;
    json_object_foreach_safe(priv->shared_subs, tmp, sharename, tree) {
        if(json_object_size(tree) == 0) {
            json_object_del(priv->shared_rr, sharename);
            json_object_del(priv->shared_subs, sharename);   // last: sharename is its key
        }
    }
}

/***************************************************************************
 *  sub__add - Add a subscription to the tree
 *  Parameters:
 *      gobj                    - GObj instance (for PRIVATE_DATA access)
 *      topic                   - Subscription topic (may contain wildcards)
 *      client_id               - Client identifier
 *      qos                     - Quality of Service level (0, 1, or 2)
 *      subscription_id         - MQTT 5.0 subscription identifier (0 if not used)
 *      subscription_options    - MQTT 5.0 subscription options:
 *                                  Bit 0-1: Max QoS
 *                                  Bit 2:   No Local
 *                                  Bit 3:   Retain As Published
 *                                  Bit 4-5: Retain Handling
 *
 *  Returns:
 *      0 on success,
 *      1 already exists,
 *      -1 on error
 *
 *  Example:
 *      sub__add(gobj, "home/+/temperature", "client_001", 1, 123, 0);
 *
 *  Tree Result:
 *      {
 *        "home": {
 *          "+": {
 *            "temperature": {
 *              "/subs": {
 *                "client_001": {"qos": 1, "id": 123, "options": 0}
 *              }
 *            }
 *          }
 *        }
 *      }
 *
 *  share messages
 *  --------------
 *  The $share/groupname/ prefix is only for subscriptions, never for publishing.
 *
 *  How It Works
 *

    +------------------+----------------------------------------+
    | Action           | Topic                                  |
    +------------------+----------------------------------------+
    | SUBSCRIBE        | $share/sensors/home/+/temperature      |
    | PUBLISH          | home/livingroom/temperature            |
    +------------------+----------------------------------------+

┌─────────────────────────────────────────────────────────────────────────┐
│                            MQTT BROKER                                  │
│                                                                         │
│  shared_subs: one tree per share group, the group first:                │
│    "sensors" ──► "home" ──► "+" ──► "temperature"                       │
│                                         │                               │
│                                         └──► /subs: {client_A, client_B}│
└─────────────────────────────────────────────────────────────────────────┘
         ▲                                           │
         │ SUBSCRIBE                                 │ DELIVER (to ONE)
         │ $share/sensors/home/+/temperature         │
         │                                           ▼
    ┌─────────┐                               ┌─────────────┐
    │Client A │                               │Client A OR B│
    │Client B │                               └─────────────┘
    └─────────┘

         ▲
         │ PUBLISH
         │ home/livingroom/temperature
         │
    ┌─────────┐
    │Publisher│  (knows nothing about $share)
    └─────────┘

    Test Commands

        # Terminal 1: Subscribe (WITH $share)
        mosquitto_sub -h localhost -t "\$share/sensors/home/+/temperature" -v

        # Terminal 2: Subscribe (WITH $share)
        mosquitto_sub -h localhost -t "\$share/sensors/home/+/temperature" -v

        # Terminal 3: Publish (WITHOUT $share - just the actual topic)
        mosquitto_pub -h localhost -t "home/livingroom/temperature" -m "22.5"

    Summary

    Packet Type     Uses $share/group/?     Example
    SUBSCRIBE       Yes                     $share/sensors/home/+/temperature
    UNSUBSCRIBE     Yes                     $share/sensors/home/+/temperature
    PUBLISH         No                      home/livingroom/temperature

 ***************************************************************************/
PRIVATE int sub__add( // WARNING return 1 if subs already exists
    hgobj gobj,
    const char *topic,
    const char *client_id,
    uint8_t qos,
    uint32_t subscription_id,
    uint8_t subscription_options
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*------------------*
     *  Tokenize topic
     *------------------*/
    char *local_topic = NULL;
    char **levels = NULL;
    const char *sharename = NULL;
    if(topic_tokenize(topic, &local_topic, &levels, &sharename) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Failed to tokenize topic",
            "client_id",    "%s", client_id,
            "topic",        "%s", topic,
            NULL
        );
        return -1;
    }

    /*------------------------------------------*
     *  Select root based on subscription type
     *------------------------------------------*/
    json_t *root;
    if(sharename) {
        root = shared_group_tree(gobj, sharename, TRUE);
        if(!root) {
            // Error already logged
            GBMEM_FREE(local_topic)
            GBMEM_FREE(levels)
            return -1;
        }
    } else {
        root = priv->normal_subs;
    }

    /*-----------------------------*
     *  Navigate/create tree path
     *-----------------------------*/
    json_t *node = get_or_create_node(root, levels);
    if(!node) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MEMORY,
            "msg",          "%s", "Failed to create tree node",
            "client_id",    "%s", client_id,
            "topic",        "%s", topic,
            NULL
        );
        GBMEM_FREE(local_topic)
        GBMEM_FREE(levels)
        return -1;
    }

    /*----------------------------*
     *  Get or create /subs dict
     *----------------------------*/
    json_t *subs = json_object_get(node, SUBS_KEY);
    if(!subs) {
        subs = json_object();
        if(!subs) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MEMORY,
                "msg",          "%s", "Failed to create subs dict",
                NULL
            );
            GBMEM_FREE(local_topic)
            GBMEM_FREE(levels)
            return -1;
        }
        if(json_object_set_new(node, SUBS_KEY, subs) < 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MEMORY,
                "msg",          "%s", "Failed to create subs",
                NULL
            );
            GBMEM_FREE(local_topic)
            GBMEM_FREE(levels)
            return -1;
        }
    }

    /*-------------------------------------------------------*
     *  Add or update subscriber (O(1) operation with dict)
     *-------------------------------------------------------*/
    json_t *sub_info = json_pack("{s:i, s:I, s:i}",
        "qos", (int)qos,
        "id", (json_int_t)subscription_id,
        "options", (int)subscription_options
    );
    if(!sub_info) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MEMORY,
            "msg",          "%s", "Failed to create subscription info",
            NULL
        );
        GBMEM_FREE(local_topic)
        GBMEM_FREE(levels)
        return -1;
    }

    /*
     *  json_object_set_new replaces if key exists (update case)
     *  or adds new entry (new subscription case)
     */
    int ret = 0;

    if(json_object_get(subs, client_id)) {
        ret = 1; // already exists
    }
    if(json_object_set_new(subs, client_id, sub_info) < 0) {
        json_decref(sub_info);
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MEMORY,
            "msg",          "%s", "Failed to create sub_info",
            NULL
        );
        GBMEM_FREE(local_topic)
        GBMEM_FREE(levels)
        return -1;
    }

    /*
     *  The filters of each client, as it subscribed them: what the end of
     *  its session removes (sub__remove_client()). The client id and the
     *  filter come from the peer: keys, not paths
     */
    json_t *filters = json_object_get(priv->client_subs, client_id);
    if(!filters) {
        filters = json_object();
        json_object_set_new(priv->client_subs, client_id, filters);
    }
    json_object_set_new(filters, topic, json_true());

    GBMEM_FREE(local_topic);
    GBMEM_FREE(levels);
    return ret;
}

/***************************************************************************
 *  get_node - Navigate tree path (read-only)
 *
 *  Traverses the JSON tree following the levels array.
 *  Does NOT create nodes if they don't exist.
 *
 *  Parameters:
 *      root   - Root JSON object of the tree
 *      levels - NULL-terminated array of topic levels
 *
 *  Returns:
 *      JSON object at the leaf node, or NULL if path doesn't exist
 ***************************************************************************/
PRIVATE json_t *get_node(json_t *root, char **levels)
{
    json_t *current = root;

    int start = (levels[0][0] == '$') ? 0 : 1;
    for(int i = start; levels[i] != NULL; i++) {
        json_t *child = json_object_get(current, levels[i]);
        if(!child) {
            return NULL;
        }
        current = child;
    }

    return current;
}

/***************************************************************************
 *  prune_empty_branches - Remove empty nodes from tree
 *
 *  Walks back up the tree removing nodes that have no children
 *  and no subscribers.
 *
 *  Parameters:
 *      root   - Root JSON object of the tree
 *      levels - NULL-terminated array of topic levels
 ***************************************************************************/
PRIVATE void prune_empty_branches(json_t *root, char **levels)
{
    int start = (levels[0][0] == '$') ? 0 : 1;
    int depth;

    /*
     *  Count depth
     */
    for(depth = start; levels[depth] != NULL; depth++) {
    }

    /*
     *  Walk backwards from leaf to root
     */
    for(int i = depth - 1; i >= start; i--) {
        /*
         *  Get parent node
         */
        json_t *parent = root;
        for(int j = start; j < i; j++) {
            parent = json_object_get(parent, levels[j]);
            if(!parent) {
                return;
            }
        }

        /*
         *  Get current node
         */
        json_t *node = json_object_get(parent, levels[i]);
        if(!node) {
            return;
        }

        /*
         *  Check if node is empty:
         *  - No children except /subs
         *  - /subs is empty or missing
         */
        json_t *subs = json_object_get(node, SUBS_KEY);
        size_t child_count = json_object_size(node);

        if(subs) {
            child_count--;  /* Don't count /subs as a child */
        }

        if(child_count == 0 && (!subs || json_object_size(subs) == 0)) {
            json_object_del(parent, levels[i]);
        } else {
            /*
             *  Node has children or subscribers, stop pruning
             */
            break;
        }
    }
}

/***************************************************************************
 *  sub__remove - Remove a subscription from the tree
 *
 *  Parameters:
 *      gobj        - GObj instance (for PRIVATE_DATA access)
 *      topic       - Subscription topic to remove
 *      client_id   - Client identifier
 *      reason      - MQTT_RC_NO_SUBSCRIPTION_EXISTED if subscription didn't exist,
 *
 *  Returns:
 *      0 on success,
 *      -1 on error
 *
 *  Example:
 *      sub__remove(gobj, "home/+/temperature", "client_001");
 ***************************************************************************/
PRIVATE int sub__remove(
    hgobj gobj,
    const char *topic,
    const char *client_id,
    mqtt5_reason_codes_t *reason
) {
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char *local_topic = NULL;
    char **levels = NULL;
    const char *sharename = NULL;
    json_t *root;

    if(!topic || !client_id) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "topic or client_id is NULL",
            NULL
        );
        return -1;
    }

    /*------------------*
     *  Tokenize topic
     *------------------*/
    if(topic_tokenize(topic, &local_topic, &levels, &sharename) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Failed to tokenize topic",
            "client_id",    "%s", client_id,
            "topic",        "%s", topic,
            NULL
        );
        return -1;
    }

    /*------------------------------------------*
     *  Select root based on subscription type
     *------------------------------------------*/
    if(sharename) {
        root = shared_group_tree(gobj, sharename, FALSE);
        if(!root) {
            *reason = MQTT_RC_NO_SUBSCRIPTION_EXISTED;
            goto cleanup;
        }
    } else {
        root = priv->normal_subs;
    }

    /*--------------------------------------------------*
     *  Navigate to node (don't create if not exists)
     *--------------------------------------------------*/
    json_t *node = get_node(root, levels);
    if(!node) {
        /*
         *  Topic path doesn't exist, nothing to remove
         */
        *reason = MQTT_RC_NO_SUBSCRIPTION_EXISTED;
        goto cleanup;
    }

    /*-------------------*
     *  Get /subs dict
     *-------------------*/
    json_t *subs = json_object_get(node, SUBS_KEY);
    if(!subs || !json_object_get(subs, client_id)) {
        /*
         *  No subscribers at this node
         */
        *reason = MQTT_RC_NO_SUBSCRIPTION_EXISTED;
        goto cleanup;
    }

    /*------------------------------------------------*
     *  Remove subscriber (O(1) operation with dict)
     *------------------------------------------------*/
    json_object_del(subs, client_id);
    json_t *filters = json_object_get(priv->client_subs, client_id);
    if(filters) {
        json_object_del(filters, topic);
        if(json_object_size(filters) == 0) {
            json_object_del(priv->client_subs, client_id);
        }
    }

    /*-----------------------------------------*
     *  If /subs is now empty, remove the key
     *-----------------------------------------*/
    if(json_object_size(subs) == 0) {
        json_object_del(node, SUBS_KEY);
    }

    /*-------------------------*
     *  Prune empty branches
     *-------------------------*/
    prune_empty_branches(root, levels);
    if(sharename && json_object_size(root) == 0) {
        shared_group_remove(gobj, sharename);   // the group's last subscription
    }

cleanup:
    GBMEM_FREE(local_topic)
    GBMEM_FREE(levels)
    return 0;
}

/***************************************************************************
 *  Is this topic filter in deny_subscribes. The list names filters and the
 *  comparison is exact: it refuses a filter, it protects no topic (a
 *  wildcard that covers it is another filter; the ACL is what separates
 *  topics). A shared subscription is compared by the filter it subscribes
 *  too, `$share/<group>/<filter>`: up to 7.33.0 only as it was written,
 *  and any group name got a filter of the list
 ***************************************************************************/
PRIVATE BOOL subscription_denied(hgobj gobj, const char *topic_filter)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!json_is_array(priv->deny_subscribes)) {
        return FALSE;
    }

    const char *shared_filter = NULL;
    if(strncmp(topic_filter, "$share/", strlen("$share/")) == 0) {
        shared_filter = strchr(topic_filter + strlen("$share/"), '/');
        if(shared_filter) {
            shared_filter++;
        }
    }

    size_t idx; json_t *jn_deny;
    json_array_foreach(priv->deny_subscribes, idx, jn_deny) {
        const char *deny_topic = json_string_value(jn_deny);
        if(empty_string(deny_topic)) {
            continue;
        }
        if(strcmp(topic_filter, deny_topic) == 0) {
            return TRUE;
        }
        if(shared_filter && strcmp(shared_filter, deny_topic) == 0) {
            return TRUE;
        }
    }
    return FALSE;
}

/***************************************************************************
 *  May this client hold this topic filter now: not in deny_subscribes, and
 *  granted by the ACL (always, with enable_acl off). The SUBSCRIBE asks the
 *  same, with its own SUBACK reason for each
 ***************************************************************************/
PRIVATE BOOL subscription_allowed(hgobj gobj, const char *client_id, const char *topic_filter)
{
    if(subscription_denied(gobj, topic_filter)) {
        return FALSE;
    }
    return mqtt_acl_check(gobj, client_id, topic_filter, "read");
}

/***************************************************************************
 *  A SUBSCRIBE refused filters past max_subscriptions_per_client of the
 *  session: one WARNING every SESSION_QUOTA_LOG_INTERVAL_MS, with the count
 *  of the ones not said. The client chooses how many SUBSCRIBEs it sends
 ***************************************************************************/
PRIVATE void say_session_quota(hgobj gobj, const char *client_id, int max_subscriptions, int refused)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->session_quota_t_next && !test_msectimer(priv->session_quota_t_next)) {
        priv->session_quota_suppressed++;
        return;
    }
    priv->session_quota_t_next = start_msectimer(SESSION_QUOTA_LOG_INTERVAL_MS);
    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_MQTT,
        "msg",          "%s", "Mqtt: SUBSCRIBE past max_subscriptions_per_client of the session, filters refused",
        "max_subscriptions_per_client", "%d", max_subscriptions,
        "client_id",    "%.64s", client_id,
        "refused",      "%d", refused,
        "suppressed",   "%u", (unsigned)priv->session_quota_suppressed,
        NULL
    );
    priv->session_quota_suppressed = 0;
}

/***************************************************************************
 *  A temporary session (MQTT 5: Session Expiry 0; 3.1.1: clean session) is
 *  deleted at its close: nothing of it outlives the connection
 ***************************************************************************/
PRIVATE BOOL session_is_temporary(hgobj gobj, json_t *session)
{
    int protocol_version = (int)kw_get_int(gobj, session, "protocol_version", 0, 0);
    if(protocol_version == mqtt_p_mqtt5) {
        return kw_get_int(gobj, session, "session_expiry_interval", 0, 0) == 0;
    }
    return kw_get_bool(gobj, session, "clean_start", TRUE, 0);
}

/***************************************************************************
 *  The subscriptions of a session are kept in its record, `subscriptions`:
 *  one entry per topic filter, {topic_filter, qos, identifier, options}.
 *  A session present after a restart of the broker is its subscriptions
 *  too [MQTT-3.2.2-2]: subs__restore() rebuilds the trees from them when the
 *  database opens. Up to 7.31.1 the column existed and nothing wrote it.
 *
 *  The index of the entry of a topic filter in the session, or -1.
 ***************************************************************************/
PRIVATE int session_subscription_index(json_t *session, const char *topic_filter)
{
    json_t *subscriptions = json_object_get(session, "subscriptions");
    size_t idx; json_t *jn_sub;
    json_array_foreach(subscriptions, idx, jn_sub) {
        const char *tf = json_string_value(json_object_get(jn_sub, "topic_filter"));
        if(tf && strcmp(tf, topic_filter) == 0) {
            return (int)idx;
        }
    }
    return -1;
}

/***************************************************************************
 *  Set (jn_entry given, owned) or remove (NULL) the entry of a topic filter
 *  in the session (not owned). Return TRUE when the session changed: the
 *  same entry set again changes nothing, and the session is not written.
 *  Up to 7.31.29 it was: every SUBSCRIBE of a filter held rewrote the whole
 *  record of the session (about 30 KB with 100 filters of 250 bytes)
 ***************************************************************************/
PRIVATE BOOL session_subscription_set(json_t *session, const char *topic_filter, json_t *jn_entry)
{
    json_t *subscriptions = json_object_get(session, "subscriptions");
    if(!json_is_array(subscriptions)) {
        if(!jn_entry) {
            return FALSE;
        }
        subscriptions = json_array();
        json_object_set_new(session, "subscriptions", subscriptions);
    }

    int idx = session_subscription_index(session, topic_filter);
    if(idx >= 0) {
        if(jn_entry) {
            if(json_equal(json_array_get(subscriptions, (size_t)idx), jn_entry)) {
                JSON_DECREF(jn_entry)
                return FALSE;
            }
            json_array_set_new(subscriptions, (size_t)idx, jn_entry);
        } else {
            json_array_remove(subscriptions, (size_t)idx);
        }
        return TRUE;
    }
    if(jn_entry) {
        json_array_append_new(subscriptions, jn_entry);
        return TRUE;
    }
    return FALSE;
}

/***************************************************************************
 *  Rebuild the subscription trees from the persistent sessions, when the
 *  database opens. A temporary session (MQTT 5: Session Expiry 0; 3.1.1:
 *  clean session) left by a crash gets none: it is not resumed.
 ***************************************************************************/
PRIVATE int subs__restore(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int restored = 0;

    json_t *sessions = gobj_list_nodes(
        priv->gobj_treedb_mqtt_broker,
        "sessions",
        NULL,
        NULL,
        gobj
    );

    int idx; json_t *session;
    json_array_foreach(sessions, idx, session) {
        if(session_is_temporary(gobj, session)) {
            continue;
        }
        const char *client_id = kw_get_str(gobj, session, "id", "", 0);
        json_t *subscriptions = json_object_get(session, "subscriptions");
        BOOL session_changed = FALSE;
        size_t i; json_t *jn_sub;
        json_array_foreach(subscriptions, i, jn_sub) {
            const char *topic_filter = json_string_value(json_object_get(jn_sub, "topic_filter"));
            if(empty_string(topic_filter)) {
                continue;
            }

            /*
             *  A restored subscription is a SUBSCRIBE again: it passes the
             *  deny_subscribes and the ACL in force now, which may have
             *  changed since it was saved. Refused, it leaves the session
             */
            if(!subscription_allowed(gobj, client_id, topic_filter)) {
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_MQTT,
                    "msg",          "%s", "Saved subscription refused now (deny_subscribes or ACL), not restored",
                    "client_id",    "%s", client_id,
                    "topic",        "%s", topic_filter,
                    NULL
                );
                json_array_remove(subscriptions, i);
                i--;
                session_changed = TRUE;
                continue;
            }

            if(sub__add(
                gobj,
                topic_filter,
                client_id,
                (int)json_integer_value(json_object_get(jn_sub, "qos")),
                (int)json_integer_value(json_object_get(jn_sub, "identifier")),
                (int)json_integer_value(json_object_get(jn_sub, "options"))
            ) >= 0) {
                restored++;
            }
        }
        if(session_changed) {
            json_decref(gobj_update_node(
                priv->gobj_treedb_mqtt_broker,
                "sessions",
                json_incref(session),  // owned
                json_pack("{}"),
                gobj
            ));
        }
    }
    JSON_DECREF(sessions)

    if(restored) {
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "Subscriptions of the persistent sessions restored",
            "subscriptions","%d", restored,
            NULL
        );
    }
    return restored;
}

/***************************************************************************
 *  sub__remove_client - Remove ALL subscriptions for a client
 *
 *  Used when a client disconnects to clean up all its subscriptions.
 *
 *  Parameters:
 *      gobj        - GObj instance (for PRIVATE_DATA access)
 *      client_id   - Client identifier to remove
 *
 *  Returns:
 *      Number of subscriptions removed, -1 on error
 *
 *  Example:
 *      int removed = sub__remove_client(gobj, "client_001");
 ***************************************************************************/
PRIVATE int sub__remove_client(hgobj gobj, const char *client_id)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int count = 0;

    /*
     *  Each filter the client holds is removed as its UNSUBSCRIBE would
     *  (sub__remove(): the node of the filter, the branches left empty,
     *  the share group left empty). client_subs has every filter of every
     *  client in the trees: sub__add() is the only way into them.
     *  Up to 7.33.0 the end of each session walked every node of
     *  normal_subs and of the tree of every share group looking for the
     *  client: with 5,000 filters in the broker, 200,000 instructions for
     *  each client that left, whatever it had subscribed.
     *  The list is taken out first: sub__remove() edits it.
     */
    json_t *filters = json_incref(json_object_get(priv->client_subs, client_id));
    if(!filters) {
        return 0;
    }
    json_object_del(priv->client_subs, client_id);

    const char *filter; json_t *value;
    json_object_foreach(filters, filter, value) {
        mqtt5_reason_codes_t reason = MQTT_RC_SUCCESS;
        if(sub__remove(gobj, filter, client_id, &reason) == 0 && reason == MQTT_RC_SUCCESS) {
            count++;
        }
    }
    JSON_DECREF(filters)

    return count;
}

/***************************************************************************
 *  The read ACL of a client changed (client_id NULL: that of any client):
 *  the subscriptions it holds are asked again on the next cycle of the
 *  loop. Not now, because one command changes the links of a client in
 *  steps: an `update-node` with autolink unlinks it from its groups and
 *  links it to them again, and what a step refuses the end can grant. The
 *  changes of a cycle make one check.
 ***************************************************************************/
PRIVATE int post_check_subscriptions(hgobj gobj, const char *client_id)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->enable_acl || json_object_size(priv->client_subs) == 0) {
        return 0;
    }

    if(client_id) {
        if(!json_object_get(priv->client_subs, client_id)) {
            return 0;
        }
        json_object_set_new(priv->acl_changed_clients, client_id, json_true());
    } else {
        priv->acl_changed_all = TRUE;
    }

    if(priv->acl_check_posted) {
        return 0;
    }
    if(gobj_post_event(gobj, EV_CHECK_SUBSCRIPTIONS, json_object(), gobj) < 0) {
        return -1;  // Error already logged
    }
    priv->acl_check_posted = TRUE;
    return 0;
}

/***************************************************************************
 *  A client_groups changed: does it change the read ACL of its clients.
 *  Only its `subscribe_acl` does, and most writes of a group are of another
 *  column (its place in the graph, its description): the one it had is kept
 *  in `acl_groups`, by the id of the group. The links of its clients arrive
 *  in their own event, but with `with_link_events` off, when a link arrives
 *  as the update of its group and does not say of whom: then all the clients
 *  are asked. All too when a group is deleted: its clients are out of it.
 ***************************************************************************/
PRIVATE int acl_group_changed(
    hgobj gobj,
    gobj_event_t event,
    json_t *node    // NOT owned, its hooks as lists of {id, topic_name, hook_name}
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *group_id = json_string_value(json_object_get(node, "id"));
    json_t *subscribe_acl = json_object_get(node, "subscribe_acl");

    if(event == EV_TREEDB_NODE_DELETED || !group_id) {
        if(group_id) {
            json_object_del(priv->acl_groups, group_id);
        }
        return post_check_subscriptions(gobj, NULL);
    }

    json_t *previous = json_object_get(priv->acl_groups, group_id);
    BOOL same_acl = previous && json_equal(previous, subscribe_acl);
    if(!same_acl) {
        json_object_set_new(priv->acl_groups, group_id,
            subscribe_acl? json_deep_copy(subscribe_acl) : json_null()
        );
    }

    if(!gobj_read_bool_attr(priv->gobj_treedb_mqtt_broker, "with_link_events")) {
        return post_check_subscriptions(gobj, NULL);
    }
    if(same_acl) {
        return 0;
    }

    int ret = 0;
    int idx; json_t *jn_client;
    json_array_foreach(json_object_get(node, "clients"), idx, jn_client) {
        const char *client_id = json_string_value(json_object_get(jn_client, "id"));
        if(client_id) {
            ret += post_check_subscriptions(gobj, client_id);
        }
    }
    return ret;
}

/***************************************************************************
 *  A client_groups or clients of the treedb changed: does it change the
 *  read ACL of somebody.
 ***************************************************************************/
PRIVATE int acl_node_changed(
    hgobj gobj,
    gobj_event_t event,
    const char *topic_name,
    json_t *node    // NOT owned
)
{
    if(strcmp(topic_name, "client_groups")==0) {
        return acl_group_changed(gobj, event, node);
    }
    if(strcmp(topic_name, "clients")==0 && event == EV_TREEDB_NODE_DELETED) {
        const char *client_id = json_string_value(json_object_get(node, "id"));
        return post_check_subscriptions(gobj, client_id? client_id : "");
    }
    return 0;
}

/***************************************************************************
 *  Remove the subscriptions of a client that its read ACL refuses now, from
 *  the trees and from its session. The connection stays, and the messages
 *  already in its queue are sent. Return how many. `jn_said` gets the first
 *  MAX_REMOVED_SUBSCRIPTIONS_SAID, "<client id> <filter>".
 ***************************************************************************/
PRIVATE int subs__remove_refused(hgobj gobj, const char *client_id, json_t *jn_said)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *held = json_object_get(priv->client_subs, client_id);
    if(!held) {
        return 0;   // it left meanwhile
    }
    json_t *filters = json_copy(held);  // sub__remove() edits it

    json_t *client = gobj_get_node(
        priv->gobj_treedb_mqtt_broker,
        "clients",
        json_pack("{s:s}", "id", client_id),
        json_pack("{s:b, s:b}",
            "fkey_only_id", 1,
            "hook_size", 1
        ),
        gobj
    );

    int removed = 0;
    json_t *session = NULL;
    BOOL session_changed = FALSE;

    const char *filter; json_t *value;
    json_object_foreach(filters, filter, value) {
        if(client_acl_allows(gobj, client, client_id, filter, "read")) {
            continue;
        }
        mqtt5_reason_codes_t reason = MQTT_RC_SUCCESS;
        if(sub__remove(gobj, filter, client_id, &reason) < 0) {
            continue;   // Error already logged
        }
        if(reason != MQTT_RC_SUCCESS) {
            /*
             *  client_subs and the trees say the same, always: sub__add()
             *  and sub__remove() write the two
             */
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "A filter of the client is not in the subscription trees",
                "client_id",    "%s", client_id,
                "filter",       "%s", filter,
                NULL
            );
            json_object_del(json_object_get(priv->client_subs, client_id), filter);
            continue;
        }
        if(removed == 0) {
            session = gobj_get_node(
                priv->gobj_treedb_mqtt_broker,
                "sessions",
                json_pack("{s:s}", "id", client_id),
                NULL,
                gobj
            );
            if(session && session_is_temporary(gobj, session)) {
                JSON_DECREF(session)    // its subscriptions die with it: not saved
            }
        }
        if(session && session_subscription_set(session, filter, NULL)) {
            session_changed = TRUE;
        }
        if(json_array_size(jn_said) < MAX_REMOVED_SUBSCRIPTIONS_SAID) {
            json_array_append_new(jn_said, json_sprintf("%.64s %.128s", client_id, filter));
        }
        removed++;
    }

    if(session_changed) {
        json_decref(gobj_update_node(
            priv->gobj_treedb_mqtt_broker,
            "sessions",
            json_incref(session),  // owned
            json_pack("{}"),
            gobj
        ));
    }
    JSON_DECREF(session)
    JSON_DECREF(client)
    JSON_DECREF(filters)

    return removed;
}

/***************************************************************************
 *  topic_matches_sub - Check if exact topic matches subscription pattern
 *
 *  Parameters:
 *      sub_levels      - Tokenized subscription pattern (may have '+' or '#')
 *      topic_levels    - Tokenized exact topic (no wildcards)
 *
 *  Returns:
 *      TRUE if topic matches subscription pattern, FALSE otherwise
 *
 *  Examples:
 *      sub: "sport/+/player"  topic: "sport/tennis/player" -> TRUE
 *      sub: "sport/#"         topic: "sport/tennis/player" -> TRUE
 *      sub: "sport/tennis"    topic: "sport/tennis"        -> TRUE
 *      sub: "sport/+"         topic: "sport/tennis/player" -> FALSE
 ***************************************************************************/
PRIVATE BOOL topic_matches_sub(
    char **sub_levels,
    char **topic_levels
)
{
    int si = 0;  // subscription index
    int ti = 0;  // topic index

    while(sub_levels[si] != NULL) {
        const char *sub_level = sub_levels[si];

        /*---------------------------------------------------*
         *  '#' wildcard matches everything from here on
         *---------------------------------------------------*/
        if(strcmp(sub_level, "#") == 0) {
            return TRUE;
        }

        /*---------------------------------------------------*
         *  Topic ended but subscription still has levels
         *---------------------------------------------------*/
        if(topic_levels[ti] == NULL) {
            return FALSE;
        }

        /*---------------------------------------------------*
         *  '+' wildcard matches any single level
         *---------------------------------------------------*/
        if(strcmp(sub_level, "+") == 0) {
            si++;
            ti++;
            continue;
        }

        /*---------------------------------------------------*
         *  Exact match required
         *---------------------------------------------------*/
        if(strcmp(sub_level, topic_levels[ti]) != 0) {
            return FALSE;
        }

        si++;
        ti++;
    }

    /*---------------------------------------------------*
     *  Both must end at the same point for exact match
     *---------------------------------------------------*/
    return (topic_levels[ti] == NULL);
}

/***************************************************************************
 *  acl_pattern_covers - Does a pattern of an ACL grant this topic or filter
 *
 *  Parameters:
 *      pattern_levels  - Tokenized pattern of the ACL (may have '+' or '#')
 *      levels          - Tokenized topic of a PUBLISH, or filter of a
 *                        SUBSCRIBE (may have '+' or '#')
 *
 *  For a topic it answers what topic_matches_sub() answers. A filter is
 *  granted when the pattern covers every topic the filter can match: a '#'
 *  asked is covered only by a '#' of the pattern, and a '+' asked by a '+'
 *  or a '#'. topic_matches_sub() reads its second argument as a topic,
 *  where '#' and '+' would be the names of two levels: up to 7.33.0 the
 *  filter was given to it, and the pattern "room/+" granted "room/#".
 *
 *  Examples:
 *      pattern: "room/+"   asked: "room/a"     -> TRUE
 *      pattern: "room/+"   asked: "room/+"     -> TRUE
 *      pattern: "room/+"   asked: "room/#"     -> FALSE
 *      pattern: "room/#"   asked: "room/+/x"   -> TRUE
 *      pattern: "room/a"   asked: "room/+"     -> FALSE
 ***************************************************************************/
PRIVATE BOOL acl_pattern_covers(
    char **pattern_levels,
    char **levels
)
{
    int i = 0;

    while(pattern_levels[i] != NULL) {
        const char *pattern_level = pattern_levels[i];

        if(strcmp(pattern_level, "#") == 0) {
            return TRUE;
        }
        if(levels[i] == NULL) {
            return FALSE;
        }
        if(strcmp(levels[i], "#") == 0) {
            return FALSE;   // every level from here on is asked: only a '#' grants that
        }
        if(strcmp(pattern_level, "+") != 0 && strcmp(pattern_level, levels[i]) != 0) {
            return FALSE;   // also a '+' asked where the pattern names one level
        }
        i++;
    }

    return (levels[i] == NULL);
}

/***************************************************************************
 *  retain_topic_may_match - Can this stored retained topic match the
 *  subscription? The stored topic is read as it is in the treedb (its '/'
 *  written as '#'), with no copy and no allocation.
 *
 *  It answers what topic_matches_sub() answers for the tokenized topic,
 *  for every topic that does not start with '$'. One that does is always
 *  TRUE: topic_tokenize() has rules of its own for them ($share), and
 *  the caller asks it.
 *
 *  Parameters:
 *      sub_levels  - Tokenized subscription pattern (may have '+' or '#')
 *      stored      - The id of the retained message ("sport#tennis")
 ***************************************************************************/
PRIVATE BOOL retain_topic_may_match(
    char **sub_levels,
    const char *stored
)
{
    if(stored[0] == '$') {
        return TRUE;
    }

    /*
     *  Level 0 of a topic that does not start with '$' is "" (see
     *  topic_tokenize()); the others are what '#' (or '/') separates
     */
    const char *level = "";
    size_t level_len = 0;
    const char *next = stored;
    int si = 0;

    while(sub_levels[si] != NULL) {
        const char *sub_level = sub_levels[si];

        if(strcmp(sub_level, "#") == 0) {
            return TRUE;
        }
        if(level == NULL) {
            return FALSE;
        }
        if(strcmp(sub_level, "+") != 0) {
            if(strlen(sub_level) != level_len || memcmp(sub_level, level, level_len) != 0) {
                return FALSE;
            }
        }
        si++;

        level = next;
        if(next) {
            level_len = strcspn(next, "#/");
            next = next[level_len]? next + level_len + 1 : NULL;
        }
    }

    return (level == NULL);
}

/***************************************************************************
 *  The retained messages a subscription can match: a list, yours, of the
 *  nodes of the treedb themselves (NOT to be written), in the order of
 *  its index, which is the order gobj_list_nodes() gives.
 *
 *  Up to 7.33.0 retain__queue() asked gobj_list_nodes() for ALL of them,
 *  for each filter of each SUBSCRIBE: a view (a copy) of every retained
 *  message, then a copy and a tokenization of every topic, whatever the
 *  filter was. With 10,000 retained messages one filter held the loop
 *  more than 20 ms and made 130,000 allocations; with 50,000, more than
 *  200 ms.
 *  Here the index is walked in place and nothing is copied: only the
 *  messages retain_topic_may_match() lets through reach the caller, which
 *  goes on checking each one as it did.
 *  A treedb on its way out still answers through gobj_list_nodes(), and
 *  logs as it did.
 ***************************************************************************/
PRIVATE json_t *retain__search(
    hgobj gobj,
    char **sub_levels
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->tranger_treedb_mqtt_broker || gobj_is_destroying(priv->gobj_treedb_mqtt_broker)) {
        return gobj_list_nodes(
            priv->gobj_treedb_mqtt_broker,
            "retained_msgs",
            NULL,   // no filter - get all
            NULL,
            gobj
        );
    }

    json_t *retains = json_array();
    json_t *indexx = treedb_get_id_index( // NOT YOURS
        priv->tranger_treedb_mqtt_broker,
        priv->treedb_mqtt_broker_name,
        "retained_msgs"
    );

    /*
     *  The key of the index is the id of the node, which the caller reads,
     *  cut at the longest key of the treedb: a key that long goes to the
     *  caller, which checks the whole id
     */
    const char *key; json_t *node;
    json_object_foreach(indexx, key, node) {
        if(retain_topic_may_match(sub_levels, key) || strlen(key) >= RECORD_KEY_VALUE_MAX - 1) {
            json_array_append(retains, node);
        }
    }

    return retains;
}

/***************************************************************************
 *  A message to a session with no connection does not fit in the limits of
 *  its queue: counted, and said once until the next connection
 ***************************************************************************/
PRIVATE void say_queue_full(
    hgobj gobj,
    tr2_queue_t *trq,
    const char *client_id,
    const char *topic,
    int qos
)
{
    if(tr2q_count_dropped(trq) == 1) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt: messages to a session with no connection past max_queued_messages or max_queued_bytes, dropped",
            "client_id",    "%.64s", client_id,
            "topic",        "%.64s", topic,
            "qos",          "%d", qos,
            "max_queued_messages", "%ld", (long)trq->max_queued_messages,
            "max_queued_bytes", "%ld", (long)trq->max_queued_bytes,
            NULL
        );
    }
}

/***************************************************************************
 *  Queue retained messages matching subscription pattern to client. The
 *  connection of the client can end while it gets the ones of an earlier
 *  filter of the same SUBSCRIBE: then they go to the queue of its session
 ***************************************************************************/
PRIVATE int retain__queue(
    hgobj gobj,
    const char *client_id,
    const char *sub,
    uint8_t sub_qos,
    uint32_t subscription_identifier
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*---------------------------------------------------*
     *  Shared subscriptions don't receive retained msgs
     *---------------------------------------------------*/
    if(strncmp(sub, "$share/", strlen("$share/")) == 0) {
        return 0;
    }

    /*------------------------------------------*
     *  Tokenize subscription pattern
     *------------------------------------------*/
    char *local_sub = NULL;
    char **sub_levels = NULL;
    const char *sharename = NULL;
    if(topic_tokenize(sub, &local_sub, &sub_levels, &sharename) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Failed to tokenize subscription",
            "sub",          "%s", sub,
            NULL
        );
        return -1;
    }

    /*------------------------------------------*
     *  Get the client's session
     *
     *  Only its `_gobj_channel` is read here: the node
     *  is read in place, NOT YOURS and not to be
     *  written, as subs__send() reads it. Up to 7.33.0
     *  gobj_get_node() made a view of the whole session
     *  for every filter of every SUBSCRIBE. A treedb on
     *  its way out still answers through gobj_get_node()
     *------------------------------------------*/
    json_t *session_view = NULL;    // a copy, yours: only from gobj_get_node()
    json_t *session = NULL;
    if(!priv->tranger_treedb_mqtt_broker || gobj_is_destroying(priv->gobj_treedb_mqtt_broker)) {
        session_view = gobj_get_node(
            priv->gobj_treedb_mqtt_broker,
            "sessions",
            json_pack("{s:s}", "id", client_id),
            NULL,
            gobj
        );
        session = session_view;
    } else {
        session = treedb_get_node(
            priv->tranger_treedb_mqtt_broker,
            priv->treedb_mqtt_broker_name,
            "sessions",
            client_id
        );
    }
    if(!session) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Session not found for retain queue",
            "client_id",    "%s", client_id,
            NULL
        );
        GBMEM_FREE(local_sub)
        GBMEM_FREE(sub_levels)
        return -1;
    }

    /*------------------------------------------*
     *  Get the channel (NULL if disconnected)
     *------------------------------------------*/
    hgobj _gobj_channel = (hgobj)(uintptr_t)kw_get_int(
        gobj, session, "_gobj_channel", 0, KW_REQUIRED
    );

    /*------------------------------------------*
     *  Get the retained messages the filter can
     *  match: the nodes themselves, not to be
     *  written. The list is made before the first
     *  delivery: a delivery can change the store
     *------------------------------------------*/
    json_t *retains = retain__search(gobj, sub_levels);

    /*------------------------------------------*
     *  Iterate through retained messages
     *------------------------------------------*/
    int idx; json_t *retain;
    json_array_foreach(retains, idx, retain) {
        /*
         *  Get stored topic (with '/' converted to '#')
         */
        const char *retain_topic_stored = kw_get_str(gobj, retain, "id", "", KW_REQUIRED);

        /*
         *  Convert back to original topic format
         */
        char *retain_topic = gbmem_strdup(retain_topic_stored);
        change_char(retain_topic, '#', '/');

        /*
         *  Tokenize the retained message topic
         */
        char *local_retain = NULL;
        char **retain_levels = NULL;
        const char *retain_sharename = NULL;
        if(topic_tokenize(retain_topic, &local_retain, &retain_levels, &retain_sharename) < 0 ||
                retain_sharename) {     // stored by a broker of before: no topic has it now
            GBMEM_FREE(local_retain)
            GBMEM_FREE(retain_levels)
            GBMEM_FREE(retain_topic)
            continue;
        }

        /*
         *  Check if retained topic matches subscription pattern
         */
        if(topic_matches_sub(sub_levels, retain_levels)) {
            /*------------------------------------------*
             *  Match found - send retained message
             *------------------------------------------*/
            int qos = (int)kw_get_int(gobj, retain, "qos", 0, 0);
            json_int_t tm = kw_get_int(gobj, retain, "tm", 0, 0);
            json_int_t expiry_interval = kw_get_int(gobj, retain, "expiry_interval", 0, 0);

            /*
             *  Skip expired retained messages.
             *  For non-expired ones, adjust expiry_interval to the remaining
             *  time per [MQTT-3.3.2-18]: the broker MUST NOT send a value
             *  larger than the time the message has already waited.
             *  NOTE: the disconnected+queued path is covered by
             *  message__release_to_inflight() in c_prot_mqtt2.c.
             */
            if(expiry_interval > 0) {
                time_t elapsed = mqtt_time() - (time_t)tm;
                if(elapsed >= (time_t)expiry_interval) {
                    GBMEM_FREE(local_retain)
                    GBMEM_FREE(retain_levels)
                    GBMEM_FREE(retain_topic)
                    continue;
                }
                expiry_interval = expiry_interval - (json_int_t)elapsed;
            }

            /*
             *  Adjust QoS to minimum of message and subscription QoS
             */
            uint8_t msg_qos = (qos > sub_qos) ? sub_qos : qos;

            /*
             *  Deserialize the payload
             */
            json_t *jn_payload = kw_get_dict_value(gobj, retain, "payload", 0, 0);
            gbuffer_t *gbuf = gbuffer_deserialize(gobj, jn_payload);

            if(gbuf) {
                /*
                 *  Retrieve stored properties and add subscription identifier if present
                 */
                json_t *stored_props = kw_get_dict(gobj, retain, "properties", 0, 0);
                json_t *properties = NULL;
                if(stored_props && json_object_size(stored_props) > 0) {
                    properties = json_deep_copy(stored_props);
                }
                if(subscription_identifier > 0) {
                    if(!properties) {
                        properties = json_object();
                    }
                    json_object_set_new(properties,
                        "subscription-identifier",
                        json_integer(subscription_identifier)
                    );
                }

                /*
                 *  Create the MQTT message for retain
                 */
                json_t *new_msg = new_mqtt_message(
                    gobj,
                    client_id,
                    retain_topic,       // original topic
                    gbuf,               // owned
                    msg_qos,
                    0,
                    TRUE,               // retain flag is TRUE for retained messages
                    FALSE,              // dup
                    properties,         // owned
                    expiry_interval,
                    tm
                );

                if(_gobj_channel) {
                    /*
                     *  Client is connected - send directly
                     */
                    kw_set_subdict_value(
                        gobj,
                        new_msg,
                        "__temp__",
                        "channel_gobj",
                        json_integer((json_int_t)(uintptr_t)_gobj_channel)
                    );

                    if(gobj_trace_level(gobj) & TRACE_MESSAGES2) {
                        trace_machine2("🔶🔷 ==> SEND RETAIN cause a subscription, session '%s', topic '%s', qos %d, retain %d %s",
                            client_id,
                            retain_topic,
                            msg_qos,
                            1,
                            "🔀🔀"
                        ); // ♥🔵🔴💙🔷🔶🔀💾
                    }

                    // Sending a retained message
                    gobj_send_event(priv->gobj_input_side, EV_SEND_MESSAGE, new_msg, gobj);

                } else if(msg_qos > 0) {
                    /*
                     *  Client is disconnected and QoS > 0 - queue the message
                     */
                    char queue_name[NAME_MAX];
                    build_queue_name(
                        queue_name,
                        sizeof(queue_name),
                        client_id,
                        mqtt_md_out
                    );

                    if(gobj_trace_level(gobj) & TRACE_MESSAGES2) {
                        trace_machine2("🔶🔷 ==> SEND/SAVE RETAIN cause a subscription, session '%s', topic '%s', qos %d, retain %d %s",
                            client_id,
                            retain_topic,
                            msg_qos,
                            1,
                            "🔀🔀💾💾"
                        ); // ♥🔵🔴💙🔷🔶🔀💾
                    }

                    tr2_queue_t *trq_out_msgs = tr2q_open(
                        priv->tranger_queues,
                        queue_name,
                        "tm",
                        0,  // system_flag
                        0,  // max_inflight_messages
                        0   // backup_queue_size
                    );

                    if(!trq_out_msgs) {
                        // Error already logged
                        KW_DECREF(new_msg)

                    } else if(!tr2q_ready_for_queue(trq_out_msgs)) {
                        /*
                         *  Past the limits of the session: dropped, as in
                         *  subs__send()
                         */
                        say_queue_full(gobj, trq_out_msgs, client_id, retain_topic, (int)msg_qos);
                        tr2q_close(trq_out_msgs);
                        KW_DECREF(new_msg)

                    } else {
                        uint16_t user_flag = mqtt_mo_client | mqtt_md_out | mqtt_m_retain;
                        if(msg_qos == 1) {
                            user_flag |= mqtt_m_qos1;
                        } else if(msg_qos == 2) {
                            user_flag |= mqtt_m_qos2;
                        }

                        tr2q_append(
                            trq_out_msgs,
                            tm,             // __t__
                            new_msg,        // owned
                            user_flag
                        );

                        tr2q_close(trq_out_msgs);
                    }
                } else {
                    /*
                     *  QoS 0 and disconnected - discard
                     */
                    KW_DECREF(new_msg)
                }
            }
        }

        GBMEM_FREE(local_retain)
        GBMEM_FREE(retain_levels)
        GBMEM_FREE(retain_topic)
    }

    JSON_DECREF(retains)
    JSON_DECREF(session_view)
    GBMEM_FREE(local_sub)
    GBMEM_FREE(sub_levels)
    return 0;
}

/***************************************************************************
 *  A retained message was not kept, by max_retained_messages or by
 *  max_retained_payload: one WARNING every RETAIN_QUOTA_LOG_INTERVAL_MS,
 *  with the count of the ones not said. The client chooses how many it
 *  sends. The peer is the one of the session of the publisher, when it is
 *  connected (a will is published after its close)
 ***************************************************************************/
PRIVATE void say_retain_quota(
    hgobj gobj,
    const char *limit,
    const char *topic,
    size_t payloadlen,
    size_t retained,
    json_t *kw_mqtt_msg // not owned
) {
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->retain_quota_t_next && !test_msectimer(priv->retain_quota_t_next)) {
        priv->retain_quota_suppressed++;
        return;
    }
    priv->retain_quota_t_next = start_msectimer(RETAIN_QUOTA_LOG_INTERVAL_MS);

    const char *client_id = kw_get_str(gobj, kw_mqtt_msg, "client_id", "", 0);
    const char *peername = NULL;
    if(!empty_string(client_id)) {
        json_t *session = treedb_get_node( // NOT YOURS, read in place
            priv->tranger_treedb_mqtt_broker,
            priv->treedb_mqtt_broker_name,
            "sessions",
            client_id
        );
        hgobj gobj_channel = (hgobj)(uintptr_t)json_integer_value(
            json_object_get(session, "_gobj_channel")
        );
        if(gobj_channel && gobj_has_bottom_attr(gobj_channel, "peername")) {
            peername = gobj_read_str_attr(gobj_channel, "peername");
        }
    }

    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_MQTT,
        "msg",          "%s", "Mqtt: retained message not kept, past the limit of the broker",
        "limit",        "%s", limit,
        "max_retained_messages", "%d", (int)priv->max_retained_messages,
        "max_retained_payload", "%d", (int)priv->max_retained_payload,
        "retained",     "%lu", (unsigned long)retained,
        "size",         "%lu", (unsigned long)payloadlen,
        "client_id",    "%.64s", client_id,
        "peername",     "%s", peername? peername : "",
        "topic",        "%.128s", topic,
        "suppressed",   "%u", (unsigned)priv->retain_quota_suppressed,
        NULL
    );
    priv->retain_quota_suppressed = 0;
}

/***************************************************************************
 *  Store the message in retain store
    {
        "topic": "pepe/juan",           // "id"
        "tm": 1768892301,               // "tm"
        "client_id": "",
        "qos": 0,                       // "qos"
        "expiry_interval": 0,           // "expiry_interval"
        "retain": false,
        "properties": {},               // "properties"
        "gbuffer": 97153787810752,      // "payload"
        "dup": false,
        "state": 0,
        "__temp__": {
            "channel": "input-2",
            "channel_gobj": 97153785925984
        }
    }

 ***************************************************************************/
PRIVATE int retain__store(
    hgobj gobj,
    const char *topic,
    json_t *kw_mqtt_msg // not owned
) {
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(strncmp(topic, "$SYS", 4)==0) {
        /*
         *  Don't save $SYS messages
         */
        return 0;
    }

    /*----------------------------------*
     *      Get payload
     *----------------------------------*/
    gbuffer_t *gbuf = (gbuffer_t *)(uintptr_t)kw_get_int(
        gobj, kw_mqtt_msg, "gbuffer", 0, KW_REQUIRED
    );
    char *topic2disk = gbmem_strdup(topic);
    change_char(topic2disk, '/', '#');

    /*-----------------------------------*
     *  No payload -> delete retain msg
     *-----------------------------------*/
    size_t payloadlen = gbuf?gbuffer_leftbytes(gbuf):0;
    if(payloadlen == 0) {
        gobj_delete_node(
            priv->gobj_treedb_mqtt_broker,
            "retained_msgs",
            json_pack("{s:s}", "id", topic2disk),
            json_pack("{s:b}", "no_verbose", 1), // ignore if node doesn't exist
            gobj
        );
        GBMEM_FREE(topic2disk)
        return 0;
     }

    /*--------------------------------------------------------------------*
     *  The bounds of the store, when the broker has them (0, the default,
     *  is no limit, as up to 7.33.0): each retained topic costs the broker
     *  memory, disk and two open files for good, and any client that may
     *  publish chooses how many there are.
     *  A message past them is not kept, and that is all: the caller has
     *  delivered it to the subscribers it had, and its QoS flow goes on.
     *  A topic that holds a retained message is always replaced (the
     *  count does not grow), and the delete above is never refused.
     *  The count is the size of the index of the topic in the treedb, the
     *  truth whoever writes it (an expiry, remove-retains, a command).
     *--------------------------------------------------------------------*/
    if(priv->tranger_treedb_mqtt_broker) {
        size_t retained = treedb_topic_size(
            priv->tranger_treedb_mqtt_broker,
            priv->treedb_mqtt_broker_name,
            "retained_msgs"
        );
        const char *limit = NULL;
        if(strlen(topic2disk) > NAME_MAX) {
            limit = "a topic of 255 bytes";         // its id in the treedb: the name of a directory
        } else if(topic2disk[0] == '.') {
            limit = "a topic that does not start with '.'";     // the same
        } else if(priv->max_retained_payload > 0 && payloadlen > (size_t)priv->max_retained_payload) {
            limit = "max_retained_payload";
        } else if(priv->max_retained_messages > 0 &&
                retained >= (size_t)priv->max_retained_messages &&
                !treedb_get_node( // by key: the topic comes from the client
                    priv->tranger_treedb_mqtt_broker,
                    priv->treedb_mqtt_broker_name,
                    "retained_msgs",
                    topic2disk
                )) {
            limit = "max_retained_messages";
        }
        if(limit) {
            say_retain_quota(gobj, limit, topic, payloadlen, retained, kw_mqtt_msg);
            GBMEM_FREE(topic2disk)
            return -1;  // Error already logged (or braked)
        }
    }

    /*----------------------------*
     *      Save retain msg
     *----------------------------*/
    json_object_set_new(kw_mqtt_msg, "id", json_string(topic2disk));
    json_object_set_new(kw_mqtt_msg, "payload", gbuffer_serialize(gobj, gbuf));
    json_t *retain_node = gobj_update_node(
        priv->gobj_treedb_mqtt_broker,
        "retained_msgs",
        kw_incref(kw_mqtt_msg),
        json_pack("{s:b}", "create", 1),
        gobj
    );

    json_decref(retain_node);

    GBMEM_FREE(topic2disk)
    return 0;
}

/***************************************************************************
 *  The nodes of a topic that the 1 second timer has something to do with,
 *  as gobj_list_nodes() gives them (views, yours), in the order of the
 *  topic.
 *  Up to 7.33.0 each tick asked the treedb for a view of EVERY retained
 *  message and, twice, of EVERY session, the connected ones too, to read
 *  two or three plain columns of each and go on: 8,600 instructions a
 *  node, 18 million each second with 2,000 retained messages and nothing
 *  to expire.
 *  Here the index of the topic is walked in place (the columns `is_due`
 *  reads are plain: they read the same in the node as in its view) and a
 *  view is built only of the nodes that are due, which the caller checks
 *  again as it did.
 *  A treedb on its way out still answers through gobj_list_nodes(), and
 *  logs as it did.
 ***************************************************************************/
typedef BOOL (*node_is_due_fn)(hgobj gobj, json_t *node, time_t now);

PRIVATE json_t *list_due_nodes(
    hgobj gobj,
    const char *topic_name,
    node_is_due_fn is_due,
    time_t now
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->tranger_treedb_mqtt_broker || gobj_is_destroying(priv->gobj_treedb_mqtt_broker)) {
        return gobj_list_nodes(
            priv->gobj_treedb_mqtt_broker,
            topic_name,
            NULL,
            NULL,
            gobj
        );
    }

    json_t *due = json_array();
    json_t *indexx = treedb_get_id_index( // NOT YOURS
        priv->tranger_treedb_mqtt_broker,
        priv->treedb_mqtt_broker_name,
        topic_name
    );

    const char *key; json_t *node;
    json_object_foreach(indexx, key, node) {
        if(is_due(gobj, node, now)) {
            json_array_append_new(
                due,
                node_collapsed_view(priv->tranger_treedb_mqtt_broker, node, json_object())
            );
        }
    }

    return due;
}

/***************************************************************************
 *  A retained message whose Message Expiry Interval has passed
 *  (the test of retain__expire())
 ***************************************************************************/
PRIVATE BOOL retain_is_due(hgobj gobj, json_t *node, time_t now)
{
    json_int_t expiry_interval = kw_get_int(gobj, node, "expiry_interval", 0, 0);
    if(expiry_interval == 0) {
        return FALSE;
    }
    json_int_t tm = kw_get_int(gobj, node, "tm", 0, 0);
    if(tm == 0) {
        return FALSE;
    }
    return ((now - (time_t)tm) < (time_t)expiry_interval)? FALSE : TRUE;
}

/***************************************************************************
 *  A session with no connection whose Session Expiry Interval has passed
 *  (the test of session_expiry__check())
 ***************************************************************************/
PRIVATE BOOL session_is_due(hgobj gobj, json_t *node, time_t now)
{
    if(kw_get_int(gobj, node, "_gobj_channel", 0, 0)) {
        return FALSE;
    }
    uint32_t session_expiry_interval = (uint32_t)kw_get_int(
        gobj, node, "session_expiry_interval", 0, 0
    );
    if(session_expiry_interval == 0 || session_expiry_interval == UINT32_MAX) {
        return FALSE;
    }
    json_int_t disconnect_time = kw_get_int(gobj, node, "will_delay_time", 0, 0);
    if(disconnect_time == 0) {
        return FALSE;
    }
    return ((now - disconnect_time) < session_expiry_interval)? FALSE : TRUE;
}

/***************************************************************************
 *  A session with no connection whose Will Delay Interval has passed
 *  (the test of will_delay__check())
 ***************************************************************************/
PRIVATE BOOL will_is_due(hgobj gobj, json_t *node, time_t now)
{
    if(kw_get_int(gobj, node, "_gobj_channel", 0, 0)) {
        return FALSE;
    }
    if(empty_string(kw_get_str(gobj, node, "will_topic", "", 0))) {
        return FALSE;
    }
    uint32_t will_delay_interval = (uint32_t)kw_get_int(
        gobj, node, "will_delay_interval", 0, 0
    );
    if(will_delay_interval == 0) {
        return FALSE;
    }
    json_int_t will_delay_time = kw_get_int(gobj, node, "will_delay_time", 0, 0);
    if(will_delay_time == 0) {
        return FALSE;
    }
    return ((now - will_delay_time) > will_delay_interval)? TRUE : FALSE;
}

/***************************************************************************
 *  Remove expired retained messages from the store.
 *
 *  Called periodically from ac_timeout(). Scans all retained_msgs in treedb
 *  and deletes those whose message-expiry-interval has elapsed.
 *
 *  MQTT spec [MQTT-3.3.2-5]: if the Message Expiry Interval has passed and
 *  no Client has received the message, the Server MUST delete the copy of
 *  the message.
 ***************************************************************************/
PRIVATE void retain__expire(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->gobj_treedb_mqtt_broker) {
        return;
    }

    time_t now = mqtt_time();

    json_t *retains = list_due_nodes(gobj, "retained_msgs", retain_is_due, now);

    int idx; json_t *retain;
    json_array_foreach(retains, idx, retain) {
        json_int_t expiry_interval = kw_get_int(gobj, retain, "expiry_interval", 0, 0);
        if(expiry_interval == 0) {
            continue;
        }
        json_int_t tm = kw_get_int(gobj, retain, "tm", 0, 0);
        if(tm == 0) {
            continue;
        }
        time_t elapsed = now - (time_t)tm;
        if(elapsed < (time_t)expiry_interval) {
            continue;
        }
        const char *topic = kw_get_str(gobj, retain, "id", "", KW_REQUIRED);
        if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
            gobj_log_info(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INFO,
                "msg",          "%s", "Retained message expired, deleting",
                "topic",        "%s", topic,
                "elapsed",      "%ld", (long)elapsed,
                "expiry",       "%ld", (long)expiry_interval,
                NULL
            );
        }
        gobj_delete_node(
            priv->gobj_treedb_mqtt_broker,
            "retained_msgs",
            json_incref(retain),            // owned
            json_pack("{s:b}", "no_verbose", 1),
            gobj
        );
    }

    JSON_DECREF(retains)
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void session_expiry__check(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    time_t now = mqtt_time();

    /*
     *  Get the sessions that expired
     */
    json_t *sessions = list_due_nodes(gobj, "sessions", session_is_due, now);

    int idx; json_t *session;
    json_array_foreach(sessions, idx, session) {
        /*
         *  Skip sessions that are currently connected
         */
        hgobj channel = (hgobj)(uintptr_t)kw_get_int(
            gobj, session, "_gobj_channel", 0, 0
        );
        if(channel) {
            continue;
        }

        /*
         *  Only check sessions with a finite expiry interval:
         *  - session_expiry_interval == 0       → non-persistent, already deleted at disconnect
         *  - session_expiry_interval == UINT32_MAX → never expires (MQTT v3 persistent)
         */
        uint32_t session_expiry_interval = (uint32_t)kw_get_int(
            gobj, session, "session_expiry_interval", 0, 0
        );
        if(session_expiry_interval == 0 || session_expiry_interval == UINT32_MAX) {
            continue;
        }

        /*
         *  will_delay_time is also used as disconnect timestamp for persistent sessions
         *  (set at disconnect in ac_on_close_channel, line "Store disconnect time").
         *  If 0, the disconnect time is unknown — skip.
         */
        json_int_t disconnect_time = kw_get_int(gobj, session, "will_delay_time", 0, 0);
        if(disconnect_time == 0) {
            continue;
        }

        /*
         *  Session has not yet expired
         */
        if((now - disconnect_time) < session_expiry_interval) {
            continue;
        }

        const char *client_id = kw_get_str(gobj, session, "id", "", KW_REQUIRED);

        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "Session expired",
            "client_id",    "%s", client_id,
            "elapsed",      "%ld", (long)(now - disconnect_time),
            "expiry",       "%ld", (long)session_expiry_interval,
            NULL
        );

        /*
         *  Send will if still pending
         *  (will_delay__check may have already sent and cleared it — will__send
         *  returns immediately if will_topic is empty, so this is safe)
         */
        will__send(gobj, session);
        will__clear(gobj, session);

        /*
         *  Delete the session from treedb and remove in-memory subscriptions
         */
        gobj_delete_node(
            priv->gobj_treedb_mqtt_broker,
            "sessions",
            json_incref(session),  // owned
            json_pack("{s:b}", "force", 1),
            gobj
        );
        sub__remove_client(gobj, client_id);

        /*
         *  Delete the client's queues
         */
        if(priv->tranger_queues) {
            char queue_name[NAME_MAX];
            build_queue_name(queue_name, sizeof(queue_name), client_id, mqtt_md_in);
            tranger2_delete_topic(priv->tranger_queues, queue_name);
            build_queue_name(queue_name, sizeof(queue_name), client_id, mqtt_md_out);
            tranger2_delete_topic(priv->tranger_queues, queue_name);
        }
    }

    JSON_DECREF(sessions)
}

/***************************************************************************
 *  will__send - Publish the will message to subscribers
 *
 *  Called when:
 *  - Client disconnects unexpectedly (without DISCONNECT)
 *  - Client sends DISCONNECT with reason code 0x04 (Disconnect with Will Message)
 *  - Session expires with pending will
 *  - Will delay interval expires
 *
 *  Parameters:
 *      gobj    - GObj instance
 *      session - Session containing will data (not owned)
 *
 *  Returns:
 *      0 on success or if no will, -1 on error
 ***************************************************************************/
PRIVATE int will__send(hgobj gobj, json_t *session)
{
    const char *client_id = kw_get_str(gobj, session, "id", "", KW_REQUIRED);
    const char *will_topic = kw_get_str(gobj, session, "will_topic", "", 0);

    /*
     *  No will topic means no will to send
     */
    if(empty_string(will_topic)) {
        return 0;
    }

    /*
     *  A will is a publish of the client, made by the broker for it: the
     *  same ACL. Asked when it is sent, not at the CONNECT that carried it,
     *  so it obeys the ACL in force. Up to 7.25.22 it bypassed the ACL: a
     *  client could publish, as its will, to a topic it was refused
     */
    if(!mqtt_acl_check(gobj, client_id, will_topic, "write")) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Will message refused by the ACL: not published",
            "client_id",    "%s", client_id,
            "will_topic",   "%s", will_topic,
            NULL
        );
        return 0;
    }

    int will_qos = (int)kw_get_int(gobj, session, "will_qos", 0, 0);
    BOOL will_retain = kw_get_bool(gobj, session, "will_retain", FALSE, 0);
    json_t *will_properties = kw_get_dict(gobj, session, "will_properties", 0, 0);
    uint32_t will_expiry_interval = (uint32_t)kw_get_int(
        gobj, session, "will_expiry_interval", 0, 0
    );

    /*
     *  Deserialize the will payload
     */
    json_t *jn_will_payload = kw_get_dict_value(gobj, session, "will_payload", 0, 0);
    gbuffer_t *gbuf = NULL;
    if(jn_will_payload) {
        gbuf = gbuffer_deserialize(gobj, jn_will_payload);
    }

    if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "Sending will message",
            "client_id",    "%s", client_id,
            "will_topic",   "%s", will_topic,
            "will_qos",     "%d", will_qos,
            "will_retain",  "%d", (int)will_retain,
            NULL
        );
    }

    /*
     *  Create the MQTT message for will
     */
    json_t *kw_mqtt_msg = new_mqtt_message(
        gobj,
        client_id,
        will_topic,
        gbuf,                           // owned
        will_qos,
        0,
        will_retain,
        FALSE,                          // dup
        json_incref(will_properties),   // owned
        will_expiry_interval,           // [MQTT 5 3.1.3.2.4] its Publication Expiry Interval
        mqtt_time()
    );

    if(!kw_mqtt_msg) {
        return -1;
    }

    /*
     *  Publish the will message to all matching subscribers
     */
    sub__messages_queue(gobj, kw_mqtt_msg);

    KW_DECREF(kw_mqtt_msg) // HACK if it has gbuffer then it must use kw_decref, not json_decref
    return 0;
}

/***************************************************************************
 *  will__clear - Clear will data from session
 *
 *  Called when:
 *  - Client sends a normal DISCONNECT (MQTT 3.1.1)
 *  - Client sends DISCONNECT with reason code 0x00 (Normal disconnection, MQTT 5.0)
 *  - After will message is sent
 *
 *  Parameters:
 *      gobj    - GObj instance
 *      session - Session to clear will from (not owned)
 *
 *  Returns:
 *      0 on success, -1 on error
 ***************************************************************************/
PRIVATE int will__clear(hgobj gobj, json_t *session)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *will_topic = kw_get_str(gobj, session, "will_topic", "", 0);
    if(empty_string(will_topic)) {
        /*
         *  No will to clear
         */
        return 0;
    }

    /*
     *  Clear will fields
     */
    json_object_set_new(session, "will_topic", json_string(""));
    json_object_set_new(session, "will_payload", json_object());
    json_object_set_new(session, "will_qos", json_integer(0));
    json_object_set_new(session, "will_retain", json_false());
    json_object_set_new(session, "will_delay_interval", json_integer(0));
    json_object_set_new(session, "will_expiry_interval", json_integer(0));
    json_object_set_new(session, "will_properties", json_object());
    /*
     *  `will_delay_time` stays: it is the time of the disconnect, and the
     *  Session Expiry Interval is counted from it too (session_is_due(),
     *  and the CONNECT that resumes the session). Up to 7.33.0 it was
     *  zeroed here, and a session whose delayed will had been published
     *  never expired
     */

    /*
     *  Update session in database to persist cleared will data
     */
    json_decref(gobj_update_node(
        priv->gobj_treedb_mqtt_broker,
        "sessions",
        json_incref(session),
        json_pack("{}"),
        gobj
    ));

    return 0;
}

/***************************************************************************
 *  will__process_disconnect - Process will on client disconnect
 *
 *  Determines whether to send the will message based on:
 *  - Protocol version
 *  - Reason for disconnect
 *  - Will delay interval (MQTT 5.0)
 *
 *  Parameters:
 *      gobj            - GObj instance
 *      session         - Session data (not owned)
 *      send_will       - TRUE if will should be sent (unexpected disconnect)
 *
 *  Returns:
 *      0 on success, -1 on error
 ***************************************************************************/
PRIVATE int will__process_disconnect(hgobj gobj, json_t *session, BOOL send_will)
{
    const char *will_topic = kw_get_str(gobj, session, "will_topic", "", 0);
    if(empty_string(will_topic)) {
        /*
         *  No will configured
         */
        return 0;
    }

    if(!send_will) {
        /*
         *  Normal disconnect - clear will without sending
         */
        will__clear(gobj, session);
        return 0;
    }

    /*
     *  Check for will delay (MQTT 5.0)
     */
    uint32_t will_delay_interval = (uint32_t)kw_get_int(
        gobj, session, "will_delay_interval", 0, 0
    );

    /*
     *  [MQTT-3.1.3.9.2] If the Will Delay Interval is greater than the
     *  Session Expiry Interval, the will message is published when the
     *  session expires. Clamp will_delay to session_expiry.
     */
    uint32_t session_expiry_interval = (uint32_t)kw_get_int(
        gobj, session, "session_expiry_interval", 0, 0
    );
    if(session_expiry_interval > 0 && will_delay_interval > session_expiry_interval) {
        will_delay_interval = session_expiry_interval;
        json_object_set_new(session, "will_delay_interval",
            json_integer(will_delay_interval));
    }

    if(will_delay_interval > 0) {
        /*
         *  Will is delayed - don't send now
         *  The will_delay__check() function will send it later
         *  Store the disconnect time in session for later check
         */
        json_object_set_new(session, "will_delay_time", json_integer((json_int_t)mqtt_time()));
        return 0;
    }

    /*
     *  Send will immediately
     */
    will__send(gobj, session);
    will__clear(gobj, session);

    return 0;
}

/***************************************************************************
 *  Close, when the database opens, the sessions that no connection of the
 *  broker closed. The record of a session has `will_delay_time` 0 while it
 *  is connected and the time of its close from then on, and
 *  `_gobj_channel` is not persistent: so a record that comes from the disk
 *  with time 0 is a session that was CONNECTED when the broker died (a
 *  crash, a SIGKILL, a power cut), and nothing ever closed it. It is also
 *  a session whose delayed will a broker up to 7.33.0 published
 *  (will__clear() zeroed the time): the checks of the timer skip a session
 *  with no time, and it never expired.
 *
 *  Up to 7.33.0 the record of a connected session kept the time of its
 *  previous close, or of its creation. After a death of the broker its
 *  Session Expiry was counted from that time (a session connected for
 *  longer than its Session Expiry was deleted at the first tick, with what
 *  it had queued), a will with no delay was not published, and a session
 *  that ends with its connection stayed in the store, with its will, until
 *  its client id came back. Such records of an older broker cannot be told
 *  from those of a session it closed, and are left as they are.
 *
 *  For a session the stop of the server is the close of its connection,
 *  and the time of that close is not known: it is taken as NOW, the
 *  latest it can be. So a session is never ended before its time:
 *      - a session that ends with its connection (MQTT 5: Session Expiry
 *        0; 3.1.1: clean session) ends here: its will is published, and
 *        the session, its queues and its assigned client id are deleted;
 *      - any other gets its will published here, or after its Will Delay
 *        counted from now, and its Session Expiry counts from now.
 *  [MQTT 3.1.1 and 5, 3.1.2.5] "In the case of a Server shutdown or
 *  failure, the Server MAY defer publication of Will Messages until a
 *  subsequent restart".
 *
 *  Return the number of sessions closed.
 ***************************************************************************/
PRIVATE int sessions__close_orphans(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int kept = 0;
    int ended = 0;

    json_t *sessions = gobj_list_nodes(
        priv->gobj_treedb_mqtt_broker,
        "sessions",
        NULL,
        NULL,
        gobj
    );

    int idx; json_t *session;
    json_array_foreach(sessions, idx, session) {
        if(kw_get_int(gobj, session, "will_delay_time", 0, 0) != 0) {
            continue;   // closed by its broker, at that time
        }
        const char *client_id = kw_get_str(gobj, session, "id", "", 0);
        if(empty_string(client_id)) {
            continue;
        }

        if(session_is_temporary(gobj, session)) {
            will__send(gobj, session);

            gobj_delete_node(
                priv->gobj_treedb_mqtt_broker,
                "sessions",
                json_pack("{s:s}", "id", client_id),  // owned
                json_pack("{s:b}", "force", 1), // owned
                gobj
            );

            json_t *client = gobj_get_node(
                priv->gobj_treedb_mqtt_broker,
                "clients",
                json_pack("{s:s}", "id", client_id),
                NULL,
                gobj
            );
            if(client) {
                if(kw_get_bool(gobj, client, "assigned_id", FALSE, 0)) {
                    gobj_delete_node(
                        priv->gobj_treedb_mqtt_broker,
                        "clients",
                        json_pack("{s:s}", "id", client_id),  // owned
                        json_pack("{s:b}", "force", 1), // owned
                        gobj
                    );
                }
                JSON_DECREF(client)
            }

            sub__remove_client(gobj, client_id);

            if(priv->tranger_queues) {
                char queue_name[NAME_MAX];
                build_queue_name(queue_name, sizeof(queue_name), client_id, mqtt_md_in);
                tranger2_delete_topic(priv->tranger_queues, queue_name);
                build_queue_name(queue_name, sizeof(queue_name), client_id, mqtt_md_out);
                tranger2_delete_topic(priv->tranger_queues, queue_name);
            }
            ended++;

        } else {
            will__process_disconnect(gobj, session, TRUE);

            json_object_set_new(session, "will_delay_time", json_integer((json_int_t)mqtt_time()));
            json_decref(gobj_update_node(
                priv->gobj_treedb_mqtt_broker,
                "sessions",
                json_incref(session),  // owned
                json_pack("{}"),
                gobj
            ));
            kept++;
        }
    }
    JSON_DECREF(sessions)

    if(kept || ended) {
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "Sessions with no time of close (connected when the broker died): closed now",
            "kept",         "%d", kept,
            "ended",        "%d", ended,
            NULL
        );
    }
    return kept + ended;
}

/***************************************************************************
 *  will_delay__check - Check for expired will delays and send will messages
 *
 *  Called periodically from ac_timeout to check if any disconnected sessions
 *  have will delays that have expired.
 *
 *  Parameters:
 *      gobj - GObj instance
 ***************************************************************************/
PRIVATE void will_delay__check(hgobj gobj)
{
    time_t now = mqtt_time();

    /*
     *  Get the sessions that are disconnected (no channel) with a will due
     */
    json_t *sessions = list_due_nodes(gobj, "sessions", will_is_due, now);

    int idx; json_t *session;
    json_array_foreach(sessions, idx, session) {
        /*
         *  Skip sessions that are connected
         */
        hgobj channel = (hgobj)(uintptr_t)kw_get_int(
            gobj, session, "_gobj_channel", 0, 0
        );
        if(channel) {
            continue;
        }

        /*
         *  Check if session has a pending will with delay
         */
        const char *will_topic = kw_get_str(gobj, session, "will_topic", "", 0);
        if(empty_string(will_topic)) {
            continue;
        }

        uint32_t will_delay_interval = (uint32_t)kw_get_int(
            gobj, session, "will_delay_interval", 0, 0
        );
        if(will_delay_interval == 0) {
            continue;
        }

        json_int_t will_delay_time = kw_get_int(gobj, session, "will_delay_time", 0, 0);
        if(will_delay_time == 0) {
            continue;
        }

        /*
         *  Check if will delay has expired
         *  Use > instead of >= to ensure at least will_delay_interval
         *  full seconds have elapsed (time_t has 1-second resolution,
         *  so >= can fire up to 1 second too early)
         */
        if((now - will_delay_time) > will_delay_interval) {
            const char *client_id = kw_get_str(gobj, session, "id", "", KW_REQUIRED);
            if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
                gobj_log_info(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_INFO,
                    "msg",          "%s", "Will delay expired, sending will",
                    "client_id",    "%s", client_id,
                    NULL
                );
            }

            will__send(gobj, session);
            will__clear(gobj, session);
        }
    }

    JSON_DECREF(sessions)
}

/***************************************************************************
 *  Send a message to client because his subscription

    Example of sub:
        {
            "qos": 2,
            "options": 0,
            "ids": [
                123
            ]
        }

    Example of msg:
        {
            "topic": "home/DEV/temperature",
            "tm": 1768037018,
            "client_id": "client1",
            "qos": 1,
            "expiry_interval": 0,
            "retain": false,
            "properties": {},
            "gbuffer": 107924988703504,
            "dup": false,
            "state": 0,
            "__temp__": {
                "channel": "input-2",
                "channel_gobj": 107924988772496
            }
        }


    Return:
        0  given to its connection, or saved in its queue
        1  its client does not get it: it is the publisher, and its
           subscription is noLocal; or it is not connected, and the message
           is of QoS 0 or its queue is full
        -1 error (already logged): not delivered
 ***************************************************************************/
PRIVATE int subs__send(
    hgobj gobj,
    const char *client_id,
    json_t *sub,        // not owned: the subscription of the tree, or the entry of collect_subscribers()
    json_t *kw_mqtt_msg,// not owned
    const publish_fields_t *msg // kw_mqtt_msg, read
) {
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*--------------------------------------------------------*
     *  Dispatch the message:
     *  If a client is in a subscription, possibilities are:
     *      - not connected and with a persistent session
     *      - connected, with or without a persistent session
     *
     *  Solution:
     *      - if session does not exit, it's an internal error
     *      - if session exists and disconnected: open the queue and append the message
     *      - if session exists and connected: send the message through an event
     *--------------------------------------------------------*/

    /*----------------------------*
     *  Find the client session
     *
     *  Only its `_gobj_channel` is read here, and it reads
     *  the same in the node of the treedb as in a view of it
     *  (a plain column: no hook, no fkey, not hidden). So the
     *  node is read in place, NOT YOURS and not to be written:
     *  up to 7.27.7 gobj_get_node() made a view of the whole
     *  session for every message delivered (19% of an MQTT
     *  publication). A treedb on its way out still answers
     *  through gobj_get_node(), and logs as it did.
     *----------------------------*/
    json_t *session_view = NULL;    // a copy, yours: only from gobj_get_node()
    json_t *session = NULL;
    if(gobj_is_destroying(priv->gobj_treedb_mqtt_broker)) {
        session_view = gobj_get_node(
            priv->gobj_treedb_mqtt_broker,
            "sessions",
            json_pack("{s:s}", "id", client_id),
            NULL,
            gobj
        );
        session = session_view;
    } else if(client_id) {
        session = treedb_get_node(
            priv->tranger_treedb_mqtt_broker,
            priv->treedb_mqtt_broker_name,
            "sessions",
            client_id
        );
    }
    if(!session) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Session of subs's client not found",
            "client",       "%s", client_id,
            NULL
        );
        return -1;
    }

    /*----------------------------------------------*
     *  Get parameters of message and subscription
     *----------------------------------------------*/
    const char *topic = msg->topic;
    BOOL retain = msg->retain;
    int qos = msg->qos;
    json_int_t tm = msg->tm;
    json_int_t expiry_interval = msg->expiry_interval;
    gbuffer_t *gbuf = msg->gbuf;

    int options = (int)kw_get_int(gobj, sub, "options", 0, KW_REQUIRED);
    BOOL retain_as_published = options & 0x08;
    uint8_t client_qos = (int)kw_get_int(gobj, sub, "qos", 0, KW_REQUIRED);
    json_t *ids = json_object_get(sub, "ids");  // only a client matched by several filters
    json_int_t one_id = ids? 0 : json_integer_value(json_object_get(sub, "id"));

    /*-------------------------------------------------*
     *  [MQTT-3.8.3-3] noLocal: if set, the Server
     *  MUST NOT forward messages to a connection
     *  with a ClientID equal to the publishing one
     *-------------------------------------------------*/
    if(options & MQTT_SUB_OPT_NO_LOCAL) {
        const char *publisher_client_id = kw_get_str(
            gobj, kw_mqtt_msg, "client_id", "", KW_REQUIRED
        );
        if(strcmp(client_id, publisher_client_id) == 0) {
            JSON_DECREF(session_view)
            return 1; // Skip: noLocal prevents self-delivery
        }
    }

    /*
     *  The read ACL is not asked here: it was at the SUBSCRIBE, and it is
     *  asked again when it changes (ac_check_subscriptions())
     */

    /*---------------------------------*
     *  Fix parameters of msg to send
     *---------------------------------*/
    BOOL client_retain;
    uint8_t msg_qos;

    if(qos > client_qos) {
        msg_qos = client_qos;
    } else {
        msg_qos = qos;
    }

    if(retain_as_published) {
        /*
         *  Subscription option RETAIN_AS_PUBLISHED
         *  It controls whether the broker preserves the original retain flag
         *  when forwarding to subscribers, or clears it
         */
        client_retain = retain;
    } else {
        client_retain = FALSE;
    }

    /*-----------------------*
     *  Create the message
     *-----------------------*/
    json_t *properties;
    if(json_array_size(ids) || one_id > 0) {
        /*
         *  Copy properties and add subscription identifiers
         *  [MQTT-3.3.4-3] Each subscriber may have different subscription IDs,
         *  so we must make a copy before adding them.
         */
        json_t *orig_properties = msg->properties;
        properties = orig_properties ? json_copy(orig_properties) : json_object();
        if(ids) {
            json_object_set(properties, "subscription-identifier", ids);
        } else {
            json_object_set_new(properties, "subscription-identifier", json_pack("[I]", one_id));
        }
    } else {
        properties = json_incref(msg->properties);
    }

    /*
     *  Create the MQTT message for subscription matched
     */
    json_t *new_msg = new_mqtt_message(
        gobj,
        client_id,
        topic,
        gbuf ? gbuffer_incref(gbuf) : NULL,    // owned
        msg_qos,
        0,
        client_retain,
        FALSE, // dup,
        properties,         // owned
        expiry_interval,
        tm
    );

    /*------------------------------------------------------------*
     *  Get the channel, if NULL then the client is disconnected
     *------------------------------------------------------------*/
    hgobj _gobj_channel = (hgobj)(uintptr_t)kw_get_int(
        gobj, session, "_gobj_channel", 0, KW_REQUIRED
    );

    if(!_gobj_channel) {
        /*------------------------------------------------*
         *  client/session is disconnected
         *      open queue, append message, close queue
         *------------------------------------------------*/
        if(msg_qos == 0) {
            /*
             *  If qos is 0 and client is disconnected, the message is lost
             */
            KW_DECREF(new_msg)
            JSON_DECREF(session_view)
            return 1;
        }

        /*
         *  Output messages
         */
        char queue_name[NAME_MAX];
        build_queue_name(
            queue_name,
            sizeof(queue_name),
            client_id,
            mqtt_md_out
        );

        if(gobj_trace_level(gobj) & TRACE_MESSAGES2) {
            trace_machine2("🔶🔷 ==> SEND/SAVE SUBSCRIPTION session '%s', topic '%s', qos %d, retain %d %s",
                client_id,
                topic,
                qos,
                retain,
                retain?"🔀🔀💾💾":""
            ); // ♥🔵🔴💙🔷🔶🔀💾
        }

        tr2_queue_t *trq_out_msgs = tr2q_open(
            priv->tranger_queues,
            queue_name,
            "tm",
            0,  // system_flag
            0,  // max_inflight_messages
            0   // backup_queue_size
        );
        if(!trq_out_msgs) {
            // Error already logged
            KW_DECREF(new_msg)
            JSON_DECREF(session_view)
            return -1;
        }

        /*
         *  The queue of a session with no connection has the limits of its
         *  last connection (max_queued_messages, max_queued_bytes of its
         *  C_PROT_MQTT2, saved with the queue), and nothing of it is in
         *  flight: they bound every message that waits. Past them the
         *  message is dropped (mosquitto's db__message_insert), said once
         *  per session until its next connection, and counted. With no
         *  limit (the default, and a queue that saved none) nothing is
         *  asked: a persistent session that never comes back (an MQTT
         *  3.1.1 one never expires) takes every QoS 1 and 2 message of its
         *  filters to the disk, as up to 7.33.0.
         */
        if(!tr2q_ready_for_queue(trq_out_msgs)) {
            say_queue_full(gobj, trq_out_msgs, client_id, topic, (int)msg_qos);
            tr2q_close(trq_out_msgs);
            KW_DECREF(new_msg)
            JSON_DECREF(session_view)
            return 1;
        }

        uint16_t user_flag = mqtt_mo_client | mqtt_md_out;
        if(msg_qos == 1) {
            user_flag |= mqtt_m_qos1;
        } else if(msg_qos == 2) {
            user_flag |= mqtt_m_qos2;
        }
        if(client_retain) {
            user_flag |= mqtt_m_retain;
        }

        q2_msg_t *qmsg = tr2q_append(
            trq_out_msgs,
            tm,             // __t__ if 0 then the time it'll be set by TimeRanger with now time
            new_msg,        // owned
            user_flag       // extra flags in addition to TRQ_MSG_PENDING
        );

        if(gobj_trace_level(gobj) & TRACE_MESSAGES2) {
            tr2q_list_msgs(trq_out_msgs);
        }

        tr2q_close(trq_out_msgs);
        JSON_DECREF(session_view)
        return qmsg? 0 : -1;    // Error already logged
    }

    /*---------------------------------*
     *  client/session is connected
     *      Send it the message
     *---------------------------------*/
    kw_set_subdict_value(
        gobj,
        new_msg,
        "__temp__",
        "channel_gobj",
        json_integer((json_int_t)(uintptr_t)_gobj_channel)
    );

    if(gobj_trace_level(gobj) & TRACE_MESSAGES2) {
        trace_machine2("🔶🔷 ==> SEND SUBSCRIPTION session '%s', topic '%s', qos %d, retain %d %s",
            client_id,
            topic,
            qos,
            retain,
            retain?"🔀🔀":""
        ); // ♥🔵🔴💙🔷🔶🔀💾
    }

    // Sending a subscribed message
    gobj_send_event(priv->gobj_input_side, EV_SEND_MESSAGE, new_msg, gobj);

    JSON_DECREF(session_view)
    return 0;
}

/***************************************************************************
 *  A PUBLISH to a share group ($share/...): one WARNING every
 *  SHARE_PUBLISH_LOG_INTERVAL_MS, with the count of the ones not said. The
 *  client chooses how many it sends, and its connection goes on
 ***************************************************************************/
PRIVATE void say_share_publish(hgobj gobj, const char *client_id, const char *topic)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->share_publish_t_next && !test_msectimer(priv->share_publish_t_next)) {
        priv->share_publish_suppressed++;
        return;
    }
    priv->share_publish_t_next = start_msectimer(SHARE_PUBLISH_LOG_INTERVAL_MS);
    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_MQTT,
        "msg",          "%s", "Mqtt: PUBLISH to a share group, it has no subscribers",
        "client_id",    "%.64s", client_id,
        "topic",        "%.64s", topic,
        "suppressed",   "%u", (unsigned)priv->share_publish_suppressed,
        NULL
    );
    priv->share_publish_suppressed = 0;
}

/***************************************************************************
 *  Enqueue message to subscribers
 *
 *  Searches for all subscriptions that match the given published topic.
 *  The published topic must NOT contain wildcards.
 *  Subscription wildcards ('+' and '#') are matched appropriately.
 *
 *  Return # of subscribers. A topic that nobody can subscribe to has 0: it
 *  is never an error, because a negative says that the message was not
 *  taken, and C_PROT_MQTT2 then closes with no acknowledgement. A client
 *  with a persistent session would send it again at each connection.
 ***************************************************************************/
PRIVATE size_t sub__messages_queue(
    hgobj gobj,
    json_t *kw_mqtt_msg // not owned
) {
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    const char *topic = kw_get_str(gobj, kw_mqtt_msg, "topic", "", KW_REQUIRED);
    BOOL retain = kw_get_bool(gobj, kw_mqtt_msg, "retain", 0, KW_REQUIRED);
    int qos = (int)kw_get_int(gobj, kw_mqtt_msg, "qos", 0, KW_REQUIRED);

    if(empty_string(topic)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "topic is NULL",
            NULL
        );
        return 0;
    }

    /*------------------------------------------------*
     *  Published topics must not contain wildcards
     *------------------------------------------------*/
    if(strchr(topic, '+') || strchr(topic, '#')) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Published topic cannot contain wildcards",
            "topic",        "%s", topic,
            NULL
        );
        return 0;
    }

    /*-------------------*
     *  Tokenize topic
     *-------------------*/
    char *local_topic = NULL;
    char **levels = NULL;
    const char *sharename = NULL;
    if(topic_tokenize(topic, &local_topic, &levels, &sharename) < 0 || sharename) {
        /*
         *  $share/<group>/ is of a filter, never of a topic: with it off, the
         *  message reached the subscribers of another topic
         */
        say_share_publish(gobj, kw_get_str(gobj, kw_mqtt_msg, "client_id", "", 0), topic);
        GBMEM_FREE(local_topic)
        GBMEM_FREE(levels)
        return 0;
    }

    /*---------------------------*
     *  Count the messages sent
     *---------------------------*/
    size_t total_sent = 0;

    gbuffer_t *gbuf = (gbuffer_t *)(uintptr_t)kw_get_int(
        gobj, kw_mqtt_msg, "gbuffer", 0, KW_REQUIRED
    );
    int msg_len = gbuf?(int)gbuffer_leftbytes(gbuf):0;

    if(gobj_trace_level(gobj) & TRACE_MESSAGES2) {
        const char *client_id = kw_get_str(gobj, kw_mqtt_msg, "client_id", "0", KW_REQUIRED);
        trace_machine2("🔶🔶 <== RECEIVE PUBLISH session '%s', topic '%s', qos %d, retain %d %s, msg_len %d",
            client_id,
            topic,
            qos,
            retain,
            retain?(msg_len?"🔀📘":"🔀📕"):"",
            msg_len
        ); // ♥🔵🔴💙🔷🔶🔀💾
    }

    /*--------------------------------------------------------------------*
     *  A retain message with empty payload is only to clear the retain
     *  store, don't forward to subscribers.
     *--------------------------------------------------------------------*/
    if(retain && msg_len == 0) {
        retain__store(gobj, topic, kw_mqtt_msg);
        GBMEM_FREE(local_topic)
        GBMEM_FREE(levels)
        return 0;
    }

    /*----------------------------------------------------*
     *  Search in normal_subs (non-shared subscriptions)
     *----------------------------------------------------*/
    json_t *normal_subscribers = json_object();

    if(topic[0] == '$') {
        /*------------------------------------------------------------------*
         *  MQTT-4.7.2-1: The Server MUST NOT match Topic Filters starting
         *  with a wildcard character (# or +) with Topic Names beginning
         *  with a $ character.
         *
         *  For $ topics: do exact match on first level (the $ prefix),
         *  then search recursively from there. This avoids wildcard
         *  matching at the root level.
         *------------------------------------------------------------------*/
        json_t *dollar_branch = json_object_get(priv->normal_subs, levels[0]);
        if(dollar_branch) {
            search_recursive(gobj, dollar_branch, levels, 1, normal_subscribers);
        }
    } else {
        search_recursive(gobj, priv->normal_subs, levels, 1, normal_subscribers);
    }

    publish_fields_t msg = {
        .topic = topic,
        .retain = retain,
        .qos = qos,
        .tm = kw_get_int(gobj, kw_mqtt_msg, "tm", 0, KW_REQUIRED),
        .expiry_interval = kw_get_int(gobj, kw_mqtt_msg, "expiry_interval", 0, KW_REQUIRED),
        .gbuf = gbuf,
        .properties = kw_get_dict(gobj, kw_mqtt_msg, "properties", 0, 0)
    };

    const char *client_id; json_t *sub;
    json_object_foreach(normal_subscribers, client_id, sub) {
        if(subs__send(gobj, client_id, sub, kw_mqtt_msg, &msg) >= 0) {
            total_sent++;   // a subscriber, also the one that does not get this message
        }
    }

    /*----------------------------------------------------------------------*
     *  Search in shared_subs (shared subscriptions): each share group of a
     *  matching filter gets the message, delivered to ONE of its members
     *  [MQTT 5 4.8.2], in turn (round robin, as Mosquitto): the member whose
     *  turn it is, or the next one that takes it. Up to 7.44.5 a member with
     *  no connection kept its turn for a message of QoS 0, or with its queue
     *  full, and no member got it.
     *  A delivery can end a connection inside this loop, and with it
     *  subscriptions and groups: shared_publishing keeps the groups (and
     *  the keys this loop holds) in shared_subs until the loop ends. One
     *  dict of matches for every group, created at the first group and
     *  emptied after each one that matched: up to 7.31.29 every group made
     *  and freed one for each PUBLISH, matching or not
     *----------------------------------------------------------------------*/
    json_t *shared_subscribers = NULL;
    priv->shared_publishing++;
    const char *group; json_t *group_tree;
    json_object_foreach(priv->shared_subs, group, group_tree) {
        if(!shared_subscribers) {
            shared_subscribers = json_object();
        }
        if(topic[0] == '$') {
            json_t *dollar_branch = json_object_get(group_tree, levels[0]);
            if(dollar_branch) {
                search_recursive(gobj, dollar_branch, levels, 1, shared_subscribers);
            }
        } else {
            search_recursive(gobj, group_tree, levels, 1, shared_subscribers);
        }

        size_t n = json_object_size(shared_subscribers);
        if(n > 0) {
            json_int_t turn = json_integer_value(json_object_get(priv->shared_rr, group));
            size_t first = (size_t)(turn % (json_int_t)n);
            BOOL has_subscriber = FALSE;    // the message has one, also if no member gets it
            for(size_t k = 0; k < n; k++) {
                size_t pos = (first + k) % n;
                const char *member = NULL;
                json_t *member_sub = NULL;
                size_t i = 0;
                json_object_foreach(shared_subscribers, client_id, sub) {
                    if(i++ == pos) {
                        member = client_id;
                        member_sub = sub;
                        break;
                    }
                }
                if(!member) {
                    gobj_log_error(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_INTERNAL,
                        "msg",          "%s", "Shared subscriber not found at its turn",
                        "group",        "%s", group,
                        "pos",          "%d", (int)pos,
                        NULL
                    );
                    continue;
                }
                int sent = subs__send(gobj, member, member_sub, kw_mqtt_msg, &msg);
                if(sent >= 0) {
                    has_subscriber = TRUE;
                }
                if(sent == 0) {
                    json_object_set_new(priv->shared_rr, group, json_integer((json_int_t)(pos + 1)));
                    break; // one member of the group
                }
            }
            if(has_subscriber) {
                total_sent++;
            }
            json_object_clear(shared_subscribers);
        }
    }
    JSON_DECREF(shared_subscribers)
    priv->shared_publishing--;
    if(priv->shared_publishing == 0 && priv->shared_prune_pending) {
        shared_groups_prune(gobj);
    }

    JSON_DECREF(normal_subscribers)

    if(retain) {
        retain__store(gobj, topic, kw_mqtt_msg);
    }

    GBMEM_FREE(local_topic)
    GBMEM_FREE(levels)
    return total_sent;
}

/***************************************************************************
 *  Is this EV_TREEDB_NODE_* of the treedb this broker subscribed to?
 *  The three names are public (C_NODE), so a peer of a gate of the broker
 *  (an ievent session of __top_side__, whatever its role) can send them
 *  and C_IOGATE publishes them again as its own. Up to 7.30.26 they were
 *  obeyed: one frame disabled any user of authz (`admin` too, persistent,
 *  its sessions cut), re-enabled one, or created one. Refused with a
 *  WARNING said once every FOREIGN_TREEDB_LOG_INTERVAL_MS, with the count
 *  of the ones not said.
 ***************************************************************************/
PRIVATE BOOL treedb_event_is_mine(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(src && src == priv->gobj_treedb_mqtt_broker) {
        return TRUE;
    }

    if(priv->foreign_treedb_t_next && !test_msectimer(priv->foreign_treedb_t_next)) {
        priv->foreign_treedb_suppressed++;
        return FALSE;
    }
    priv->foreign_treedb_t_next = start_msectimer(FOREIGN_TREEDB_LOG_INTERVAL_MS);
    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_AUTH,
        "msg",          "%s", "treedb event not published by the treedb of the broker, refused",
        "event",        "%s", event,
        "src",          "%s", src? gobj_short_name(src) : "",
        "channel",      "%s", kw_get_str(gobj, kw, "__temp__`channel", "", 0),
        "username",     "%s", kw_get_str(gobj, kw, "__username__", "", 0),
        "suppressed",   "%u", (unsigned)priv->foreign_treedb_suppressed,
        NULL
    );
    priv->foreign_treedb_suppressed = 0;
    return FALSE;
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  Identity_card on from
 *      mqtt clients (__input_side__)
 *      top clients (__top_side__)
 *

    {
        "id": "DVES_40AC66",
        "assigned_id": false, #^^ if assigned_id is true the client_id is temporary.
        "clean_start": true,
        "username": "DVES_USER",
        "services_roles": {
            "treedb_mqtt_broker": [
                "device"
            ]
        },
        "session_id": "2107a4a7-1ebb-4aba-85e8-a8ce9310528e",
        "peername": "127.0.0.1:44990",
        "protocol_version": 4,
        "session_expiry_interval": 0,
        "keep_alive": 30,
        "will": true,
        "will_retain": true,
        "will_qos": 1,
        "will_topic": "tele/tasmota_40AC66/LWT",
        "will_delay_interval": 0,
        "will_expiry_interval": 0,
        "gbuffer": 104300976196336,  #^^ it contents the will payload
        "__temp__": {
            "channel": "input-1",
            "channel_gobj": 104300975960288
        }
    }

    {
        "id": "client1",
        "assigned_id": false,
        "clean_start": false,
        "username": "yuneta",
        "services_roles": {
            "treedb_mqtt_broker": []
        },
        "session_id": "",
        "peername": "127.0.0.1:56770",
        "protocol_version": 5,
        "session_expiry_interval": -1,
        "keep_alive": 60,
        "will": false,
        "connect_properties": {
            "session-expiry-interval": {
                "identifier": 17,
                "name": "session-expiry-interval",
                "type": 3,
                "value": 4294967295
            },
            "receive-maximum": {
                "identifier": 33,
                "name": "receive-maximum",
                "type": 2,
                "value": 20
            }
        },
        "__temp__": {
            "channel": "input-1",
            "channel_gobj": 107416771591136
        }
    }


 *
 ***************************************************************************/
/***************************************************************************
 *  Per-group publish/subscribe ACL check (model A: group-based ACL in treedb).
 *  Returns TRUE = allowed, FALSE = denied.
 *
 *  Backward-compatible by design — allows when:
 *    - `enable_acl` is off (default), OR
 *    - the client's groups define no patterns for this access (allow-all),
 *      and every one of them is there.
 *  Otherwise one of the group patterns (MQTT +/# wildcards) must cover the
 *  topic of the publish, or the whole filter of the subscribe
 *  (acl_pattern_covers). An unknown client with ACL on is denied.
 ***************************************************************************/
PRIVATE BOOL mqtt_acl_check(
    hgobj gobj,
    const char *client_id,
    const char *topic,
    const char *access   // "write" (publish) or "read" (subscribe)
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->enable_acl) {
        return TRUE;    // enforcement off -> allow all (historical behaviour)
    }
    if(empty_string(topic)) {
        return FALSE;   // defensive: no topic, nothing to authorize
    }

    json_t *client = gobj_get_node(
        priv->gobj_treedb_mqtt_broker,
        "clients",
        json_pack("{s:s}", "id", client_id?client_id:""),
        json_pack("{s:b, s:b}",
            "fkey_only_id", 1,  // client_groups as plain id strings
            "hook_size", 1      // its sessions are not needed
        ),
        gobj
    );
    BOOL allowed = client_acl_allows(gobj, client, client_id, topic, access);
    JSON_DECREF(client)
    return allowed;
}

/***************************************************************************
 *  The same, with enable_acl on and the client already read (NULL, an
 *  unknown one), its `client_groups` as plain ids: for who asks several
 *  topics of a client.
 ***************************************************************************/
PRIVATE BOOL client_acl_allows(
    hgobj gobj,
    json_t *client,      // NOT owned
    const char *client_id,
    const char *topic,
    const char *access   // "write" (publish) or "read" (subscribe)
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!client) {
        return FALSE;   // ACL on + unknown client -> no group grants it
    }

    const char *acl_col = (strcmp(access?access:"", "read")==0)
        ? "subscribe_acl"
        : "publish_acl";

    char *local_topic = NULL;
    char **topic_levels = NULL;
    const char *topic_sharename = NULL;
    if(topic_tokenize(topic, &local_topic, &topic_levels, &topic_sharename) < 0) {
        return FALSE;
    }

    BOOL any_pattern = FALSE;
    BOOL group_lost = FALSE;
    BOOL allowed = FALSE;

    json_t *groups = json_object_get(client, "client_groups");  // array of group ids
    size_t gidx; json_t *jn_group_id;
    json_array_foreach(groups, gidx, jn_group_id) {
        const char *group_id = json_string_value(jn_group_id);
        if(empty_string(group_id)) {
            continue;
        }
        json_t *group = gobj_get_node(
            priv->gobj_treedb_mqtt_broker,
            "client_groups",
            json_pack("{s:s}", "id", group_id),
            json_pack("{s:b}", "hook_size", 1), // not the list of its clients, which can be long
            gobj
        );
        if(!group) {
            /*
             *  A client references a client_groups id that no longer exists:
             *  a misconfiguration the operator should see. What it granted, or
             *  that it had no patterns, is not known: it grants nothing, and
             *  only a pattern of another group does.
             */
            group_lost = TRUE;
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "ACL: client references unknown client_group",
                "client_id",    "%s", client_id?client_id:"",
                "group_id",     "%s", group_id,
                NULL
            );
            continue;
        }
        json_t *patterns = json_object_get(group, acl_col);     // array of topic filters
        size_t pidx; json_t *jn_pat;
        json_array_foreach(patterns, pidx, jn_pat) {
            const char *pattern = json_string_value(jn_pat);
            if(empty_string(pattern)) {
                continue;
            }
            any_pattern = TRUE;
            char *local_sub = NULL;
            char **sub_levels = NULL;
            const char *sub_sharename = NULL;
            if(topic_tokenize(pattern, &local_sub, &sub_levels, &sub_sharename) >= 0) {
                if(acl_pattern_covers(sub_levels, topic_levels)) {
                    allowed = TRUE;
                }
                GBMEM_FREE(local_sub)
                GBMEM_FREE(sub_levels)
            }
            if(allowed) {
                break;
            }
        }
        JSON_DECREF(group)
        if(allowed) {
            break;
        }
    }

    GBMEM_FREE(local_topic)
    GBMEM_FREE(topic_levels)

    if(!any_pattern && !group_lost) {
        return TRUE;    // no ACL patterns defined for this client -> allow-all
    }
    return allowed;
}

/***************************************************************************
 *  EV_MQTT_ACL_CHECK from c_prot_mqtt2: 0 = allowed, -1 = denied.
 ***************************************************************************/
PRIVATE int ac_mqtt_acl_check(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    const char *client_id = kw_get_str(gobj, kw, "client_id", "", 0);
    const char *topic = kw_get_str(gobj, kw, "topic", "", 0);
    const char *access = kw_get_str(gobj, kw, "access", "write", 0);

    BOOL allowed = mqtt_acl_check(gobj, client_id, topic, access);

    KW_DECREF(kw)
    return allowed ? 0 : -1;
}

PRIVATE int ac_on_open(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    hgobj gobj_channel = (hgobj)(uintptr_t)kw_get_int(
        gobj, kw, "__temp__`channel_gobj", 0, KW_REQUIRED
    );

    if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
        gobj_trace_json(
            gobj,
            kw, // not own
            "ON OPEN %s", gobj_short_name(src)
        );
    }

    if(src == priv->gobj_top_side) {
        KW_DECREF(kw);
        return 0;
    }

    if(src != priv->gobj_input_side) {
         gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "on_open NOT from input_size",
            "src",          "%s", gobj_full_name(src),
            NULL
        );
        KW_DECREF(kw);
        return -1;
    }

    /*--------------------------------------*
     *  From here it's a mqtt2 connection
     *--------------------------------------*/

    /*--------------------------------------------------------------*
     *              Open/Create CLIENT
     *
     *  This must be done *after* any security checks.
     *  With assigned_id the id is random!, not a persistent id
     *  MQTT Client ID <==> topic in Timeranger
     *  (HACK client_id is really a device_id in mqtt IoT devices)
     *--------------------------------------------------------------*/
    const char *client_id = kw_get_str(gobj, kw, "id", "", KW_REQUIRED);
    BOOL assigned_id = kw_get_bool(gobj, kw, "assigned_id", 0, KW_REQUIRED);
    if(strncmp(client_id, "auto-", strlen("auto-"))==0) {
        /*
         *  Particular case: Mosquito client without client_id
         */
        assigned_id = TRUE;
        json_object_set_new(kw, "assigned_id", json_true());
    }

    json_t *client = gobj_get_node(
        priv->gobj_treedb_mqtt_broker,
        "clients",
        json_pack("{s:s}", "id", client_id),
        NULL,
        gobj
    );
    if(!client) {
        /*
         *  Client NOT exist, refuse or create it if enable_new_clients is true
         */
        if(!priv->enable_new_clients) {
            gobj_log_info(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INFO,
                "msg",          "%s", "Client not exist and no auto-create",
                "client_id",    "%s", client_id,
                NULL
            );
            KW_DECREF(kw);
            return -1;
        }

        /*
         *  Create new client as auto-create
         */
        json_object_set_new(kw, "auto_created", json_true());

        client = gobj_create_node(
            priv->gobj_treedb_mqtt_broker,
            "clients",
            kw_incref(kw),
            NULL,
            gobj
        );
        if(!client) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INFO,
                "msg",          "%s", "Cannot create new client",
                "client_id",    "%s", client_id,
                NULL
            );
            KW_DECREF(kw);
            return -1;
        }
    }

    /*----------------------------------------------------------------*
     *              Open/Create SESSION
     *----------------------------------------------------------------*/
    int result = 0;
    BOOL clean_start = kw_get_bool(gobj, kw, "clean_start", TRUE, KW_REQUIRED);
    int protocol_version = (int)kw_get_int(gobj, kw, "protocol_version", 0, KW_REQUIRED);
    if(assigned_id) {
        clean_start = TRUE;
    }

    json_t *session = gobj_get_node(
        priv->gobj_treedb_mqtt_broker,
        "sessions",
        json_pack("{s:s}", "id", client_id),
        NULL,
        gobj
    );

    /*-------------------------------------------------------------------*
     *  Process WILL data from CONNECT packet
     *  If client has will=true, serialize the will payload for storage
     *-------------------------------------------------------------------*/
    BOOL has_will = kw_get_bool(gobj, kw, "will", FALSE, 0);
    if(has_will) {
        /*
         *  Serialize will payload gbuffer for persistent storage
         */
        gbuffer_t *gbuf_will = (gbuffer_t *)(uintptr_t)kw_get_int(gobj, kw, "gbuffer", 0, 0);
        if(gbuf_will) {
            json_object_set_new(kw, "will_payload", gbuffer_serialize(gobj, gbuf_will));
        }
    } else {
        /*
         *  No will - ensure will fields are cleared
         */
        json_object_set_new(kw, "will_topic", json_string(""));
        json_object_set_new(kw, "will_payload", json_object());
        json_object_set_new(kw, "will_qos", json_integer(0));
        json_object_set_new(kw, "will_retain", json_false());
        json_object_set_new(kw, "will_delay_interval", json_integer(0));
        json_object_set_new(kw, "will_expiry_interval", json_integer(0));
        json_object_set_new(kw, "will_properties", json_object());
    }

    if(session) {
        /*-------------------------------------------------------------*
         *              Exists a previous session
         *-------------------------------------------------------------*/
        int prev_protocol_version = (int)kw_get_int(
            gobj,
            session,
            "protocol_version",
            0,
            KW_REQUIRED
        );
        uint32_t prev_session_expiry_interval = (uint32_t)kw_get_int(
            gobj,
            session,
            "session_expiry_interval",
            0,
            KW_REQUIRED
        );
        BOOL prev_clean_start = (int)kw_get_bool(
            gobj,
            session,
            "clean_start",
            TRUE,
            KW_REQUIRED
        );
        hgobj prev_gobj_channel = (hgobj)(uintptr_t)kw_get_int(
            gobj,
            session,
            "_gobj_channel",
            0,
            KW_REQUIRED
        );

        if(prev_gobj_channel) {
            /*
             *  The previous connection is still open, after its DISCONNECT
             *  maybe: what that DISCONNECT said is in its channel, and reaches
             *  the session record only at its close (ac_on_close()). A client
             *  that reconnects at once finds it applied: its Session Expiry
             *  (MQTT 5), and its will discarded when it was a normal one.
             *  Up to 7.31.1 it found the session it had just expired
             */
            if(prev_protocol_version == mqtt_p_mqtt5) {
                prev_session_expiry_interval = (uint32_t)gobj_read_integer_attr(
                    prev_gobj_channel, "session_expiry_interval"
                );
            }
            if(!gobj_read_bool_attr(prev_gobj_channel, "will")) {
                will__clear(gobj, session);
            }
        }

        if((prev_protocol_version == mqtt_p_mqtt5 && prev_session_expiry_interval == 0) ||
            (prev_protocol_version != mqtt_p_mqtt5 && prev_clean_start == TRUE) ||
            (clean_start == TRUE)
        ) {
            /*
             *  Session is being replaced - send will from previous session
             *  This handles session takeover scenario per MQTT spec
             */
            will__send(gobj, session);
            will__clear(gobj, session);
        }

        BOOL delete_prev_session = TRUE;

        if(!clean_start) {
            /*-----------------------------------*
             *      Reuse the session
             *-----------------------------------*/
            if(prev_session_expiry_interval > 0) {
                /*
                 *  Check if session has expired since disconnect
                 *  Read will_delay_time before it gets cleared below
                 */
                json_int_t disconnect_time = kw_get_int(
                    gobj, session, "will_delay_time", 0, 0
                );
                time_t now = mqtt_time();
                BOOL session_expired = (disconnect_time > 0 &&
                    (now - disconnect_time) >= prev_session_expiry_interval);

                if(!session_expired) {
                    if(protocol_version == mqtt_p_mqtt311 || protocol_version == mqtt_p_mqtt5) {
                        result = 1; // ack=1 Resume existing session
                        delete_prev_session = FALSE;
                    }
                } else {
                    if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
                        gobj_log_info(gobj, 0,
                            "function",     "%s", __FUNCTION__,
                            "msgset",       "%s", MSGSET_INFO,
                            "msg",          "%s", "Session expired",
                            "client_id",    "%s", client_id,
                            "elapsed",      "%ld", (long)(now - disconnect_time),
                            "expiry",       "%ld", (long)prev_session_expiry_interval,
                            NULL
                        );
                    }
                }
            }
        }

        /*
         *  Clear will delay timer since session is being replaced/reused
         */
        json_object_set_new(session, "will_delay_time", json_integer(0));

        /*
         *  Disconnect previous session before close session
         */
        if(prev_gobj_channel) {
            /*
             *  Always a take-over, told 0x8E in MQTT 5 [MQTT-3.1.4-3]; the
             *  queues of the session go with it only when it is deleted. Up
             *  to 7.30.26 a deleted session was told 0x00
             */
            json_t *kw_disconnect = json_pack("{s:b, s:b}",
                "session_take_over", 1,
                "delete_session", delete_prev_session
            );
            gobj_send_event(prev_gobj_channel, EV_DROP, kw_disconnect, gobj); // will close queues
        }

        if(delete_prev_session) {
            /*-----------------------------------*
             *  Delete it if clean_start TRUE
             *-----------------------------------*/
            if(gobj_trace_level(gobj) & TRACE_MESSAGES2) {
                trace_machine2("🔴 session take over '%s', clean %d", client_id, clean_start); // ♥🔵🔴💙🔷🔶🔀💾
            }
            gobj_delete_node(
                priv->gobj_treedb_mqtt_broker,
                "sessions",
                json_incref(session),  // owned
                json_pack("{s:b}", "force", 1),
                gobj
            );
            sub__remove_client(gobj, client_id);

            /*-------------------------------------------*
             *  Delete queued messages of prev session
             *  if not connected
             *-------------------------------------------*/
            if(priv->tranger_queues && !prev_gobj_channel) {
                char queue_name[NAME_MAX];
                build_queue_name(queue_name, sizeof(queue_name), client_id, mqtt_md_in);
                tranger2_delete_topic(priv->tranger_queues, queue_name);
                build_queue_name(queue_name, sizeof(queue_name), client_id, mqtt_md_out);
                tranger2_delete_topic(priv->tranger_queues, queue_name);
            }
        }

        JSON_DECREF(session);
    }

    /*-----------------------------*
     *  Check acl acl__find_acls
     *-----------------------------*/
    // rc = acl__find_acls(context);
    // TODO acl return -2 if not AUTHORIZED to prot_mqtt2 will send right reason code
    //connection_check_acl(context, &context->msgs_in.inflight);
    //connection_check_acl(context, &context->msgs_in.queued);
    //connection_check_acl(context, &context->msgs_out.inflight);
    //connection_check_acl(context, &context->msgs_out.queued);

    /*
     *  A session with a connection has no time of close: 0, in its record
     *  too. It was zeroed above only in a view that nobody saved, so the
     *  record of a connected session kept the time of its previous close,
     *  and a new one the time of its creation (a `time` column with no
     *  value): a take-over of a connection older than its Session Expiry
     *  found the session expired, and after a death of the broker the
     *  Session Expiry and the Will Delay were counted from that time
     *  (sessions__close_orphans())
     */
    json_object_set_new(kw, "will_delay_time", json_integer(0));

    json_object_set_new(kw, "_gobj_channel", json_integer((json_int_t)gobj_channel));
    json_object_set_new(kw, "in_session", json_true());

    session = gobj_update_node(
        priv->gobj_treedb_mqtt_broker,
        "sessions",
        kw_incref(kw),
        json_pack("{s:b}", "create", 1),
        gobj
    );

    if(!session) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "Cannot create new session",
            "client_id",    "%s", client_id,
            NULL
        );
        JSON_DECREF(client)
        KW_DECREF(kw);
        return -1;
    }

    /*
     *  Restore last_mid from persistent session
     */
    uint16_t last_mid = (uint16_t)kw_get_int(gobj, session, "last_mid", 0, KW_REQUIRED);
    gobj_write_integer_attr(gobj_channel, "last_mid", last_mid);

    if(gobj_trace_level(gobj) & TRACE_MESSAGES2) {
        trace_machine2("🔵 session '%s', clean %d", client_id, clean_start); // ♥🔵🔴💙🔷🔶🔀💾
    }

    JSON_DECREF(session)
    JSON_DECREF(client)
    KW_DECREF(kw);
    return result;
}

/***************************************************************************
 *  Identity_card off from
 *      mqtt clients (__input_side__)
 *      top clients (__top_side__)
 ***************************************************************************/
PRIVATE int ac_on_close(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    hgobj gobj_channel = (hgobj)(uintptr_t)kw_get_int(
        gobj, kw, "__temp__`channel_gobj", 0, KW_REQUIRED
    );

    if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
        gobj_trace_json(
            gobj,
            kw, // not own
            "ON CLOSE %s", gobj_short_name(src)
        );
    }

    if(src == priv->gobj_top_side) {
        KW_DECREF(kw);
        return 0;
    }

    if(src != priv->gobj_input_side) {
        gobj_log_error(gobj, 0,
           "function",     "%s", __FUNCTION__,
           "msgset",       "%s", MSGSET_INTERNAL,
           "msg",          "%s", "event NOT from input_side",
           "src",          "%s", gobj_full_name(src),
           NULL
       );
        KW_DECREF(kw);
        return -1;
    }

    if(!priv->gobj_treedb_mqtt_broker) {
        /*
         *  The database is closed: the broker stopped while this connection
         *  was still closing (a peer that does not take what is written to
         *  it holds its transport up to timeout_stop_tx). Nothing of its
         *  session can be done: it stays in the store as the stop left it,
         *  as after a crash (not in session, the next CONNECT of the client
         *  id finds it so). Up to 7.30.26 the destroyed treedb was read
         *  here, a use after free that ended the process at its stop
         */
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "Mqtt connection closed after the broker stopped, its session left as it is",
            "client_id",    "%s", gobj_read_str_attr(gobj_channel, "client_id"),
            NULL
        );
        KW_DECREF(kw);
        return 0;
    }

    /*------------------------------*
     *  Recover client and session
     *------------------------------*/
    const char *client_id = gobj_read_str_attr(gobj_channel, "client_id");
    json_t *client = gobj_get_node(
        priv->gobj_treedb_mqtt_broker,
        "clients",
        json_pack("{s:s}", "id", client_id),
        NULL,
        gobj
    );
    if(!client) {
        /*
         *  Client not found: connection was rejected before session was created
         *  (e.g., invalid client_id, too long, or containing invalid characters).
         *  Nothing to clean up.
         */
        KW_DECREF(kw);
        return 0;
    }

    BOOL assigned_id = kw_get_bool(gobj, client, "assigned_id", FALSE, KW_REQUIRED);

    json_t *session = gobj_get_node(
        priv->gobj_treedb_mqtt_broker,
        "sessions",
        json_pack("{s:s}", "id", client_id),
        NULL,
        gobj
    );
    if(!session) {
        /*
         *  No session of this client id: a newer connection took it over
         *  and has ended it already (a session not kept), while this one
         *  was still closing (its DISCONNECT waiting timeout_close, or, in
         *  MQTT 3.1.1, its answers being written). As when the session is
         *  another connection's (below), nothing here is this one's to
         *  clean. Up to 7.30.26 it was the ERROR "session NULL"
         */
        JSON_DECREF(client)
        KW_DECREF(kw);
        return 0;
    }

    /*----------------------------------------------------------*
     *  Check if this session belongs to the closing connection.
     *  If the session was taken over by a new connection,
     *  _gobj_channel will point to the new channel.
     *  In that case, don't touch the session.
     *----------------------------------------------------------*/
    hgobj prev_gobj_channel = (hgobj)(uintptr_t)kw_get_int(
        gobj,
        session,
        "_gobj_channel",
        0,
        KW_REQUIRED
    );

    if(prev_gobj_channel != gobj_channel) {
        JSON_DECREF(session)
        JSON_DECREF(client)
        KW_DECREF(kw)
        return 0;
    }

    BOOL clean_start = (int)kw_get_bool(
        gobj,
        session,
        "clean_start",
        TRUE,
        KW_REQUIRED
    );
    int protocol_version = (int)kw_get_int(
        gobj,
        session,
        "protocol_version",
        0,
        KW_REQUIRED
    );
    uint32_t session_expiry_interval = (uint32_t)kw_get_int(
        gobj,
        session,
        "session_expiry_interval",
        0,
        KW_REQUIRED
    );

    /*
     *  MQTT 5.0: DISCONNECT packet may override session_expiry_interval.
     *  Read the current value from the channel (protocol layer) which
     *  reflects any DISCONNECT property updates, and sync to session.
     */
    if(protocol_version == mqtt_p_mqtt5) {
        uint32_t channel_session_expiry = (uint32_t)gobj_read_integer_attr(
            gobj_channel, "session_expiry_interval"
        );
        if(channel_session_expiry != session_expiry_interval) {
            session_expiry_interval = channel_session_expiry;
            json_object_set_new(session, "session_expiry_interval",
                json_integer(session_expiry_interval));
        }
    }

    /*
     *  Determine if session is temporary (should be deleted on close):
     *  - MQTT 5.0: session is temporary if session_expiry_interval == 0
     *    (clean_start only controls clearing old state at CONNECT time)
     *  - MQTT 3.1.x: session is temporary if clean_start (clean_session) is set
     */
    BOOL session_is_temporary;
    if(protocol_version == mqtt_p_mqtt5) {
        session_is_temporary = (session_expiry_interval == 0);
    } else {
        session_is_temporary = clean_start;
    }

    /*
     *  A normal DISCONNECT discards the will [MQTT-3.1.2-10], [MQTT 5 3.14.4]: the
     *  protocol cleared the `will` of the connection, the session keeps it until
     *  here. Up to 7.31.1 the will of the session was published all the same
     */
    BOOL will_wanted = gobj_read_bool_attr(gobj_channel, "will");

    if(gobj_trace_level(gobj) & TRACE_MESSAGES2) {
        trace_machine2("🔴 session '%s', clean %d", client_id, session_is_temporary); // ♥🔵🔴💙🔷🔶🔀💾
    }

    /*-----------------------------------------*
     *  If not persistent session delete it
     *  and if it's dynamic client delete too
     *-----------------------------------------*/
    if(session_is_temporary) {
        /*
         *  Non-persistent session: send will before deleting session
         *
         *  The will is sent on unexpected disconnect, and on DISCONNECT 0x04
         */
        if(will_wanted) {
            will__send(gobj, session);
        }

        /*
         *  Delete not persistent session
         */
        gobj_delete_node(
            priv->gobj_treedb_mqtt_broker,
            "sessions",
            json_pack("{s:s}", "id", client_id),  // owned
            json_pack("{s:b}", "force", 1), // owned
            gobj
        );

        /*
         *  Dynamic client
         */
        if(assigned_id) {
            /*
             *  Delete volatil client
             */
            gobj_delete_node(
                priv->gobj_treedb_mqtt_broker,
                "clients",
                json_pack("{s:s}", "id", client_id),  // owned
                json_pack("{s:b}", "force", 1), // owned
                gobj
            );
        }

        sub__remove_client(gobj, client_id);

        /*
         *  Delete the client's queues. close_queues() of c_prot_mqtt2 has
         *  deleted them at its close, before this EV_ON_CLOSE, by the same
         *  rule (MQTT 5: Session Expiry 0 at the close; MQTT 3.1.1: clean
         *  session). Up to 7.30.26 it deleted them only with the wire's
         *  clean_start, and those of a temporary session without it were
         *  deleted here; a deletion of a topic already deleted does nothing.
         */
        BOOL wire_clean_start = gobj_read_bool_attr(gobj_channel, "clean_start");
        if(priv->tranger_queues && !wire_clean_start) {
            char queue_name[NAME_MAX];
            build_queue_name(queue_name, sizeof(queue_name), client_id, mqtt_md_in);
            tranger2_delete_topic(priv->tranger_queues, queue_name);
            build_queue_name(queue_name, sizeof(queue_name), client_id, mqtt_md_out);
            tranger2_delete_topic(priv->tranger_queues, queue_name);
        }

    } else {
        /*
         *  Persistent session: process will based on will_delay_interval
         *
         *  The will is sent on unexpected disconnect, and on DISCONNECT 0x04.
         *
         *  If will_delay_interval > 0 (MQTT 5.0), the will is delayed.
         *  will_delay__check() will send it later if the client doesn't reconnect.
         */
        if(!will_wanted) {
            will__clear(gobj, session);
        }
        will__process_disconnect(gobj, session, TRUE);

        if(gobj_channel == prev_gobj_channel) {
            /*
             *  Save last_mid, disconnect time, and mark session as disconnected
             */
            uint16_t last_mid = (uint16_t)gobj_read_integer_attr(gobj_channel, "last_mid");
            json_object_set_new(session, "last_mid", json_integer(last_mid));
            json_object_set_new(session, "_gobj_channel", json_integer((json_int_t)0));
            json_object_set_new(session, "in_session", json_false());

            /*
             *  Store disconnect time for session expiry checking on reconnect
             */
            json_object_set_new(session, "will_delay_time", json_integer((json_int_t)mqtt_time()));
            json_decref(gobj_update_node(
                priv->gobj_treedb_mqtt_broker,
                "sessions",
                json_incref(session),  // owned
                json_pack("{}"),
                gobj
            ));
        }
    }

    JSON_DECREF(session)
    JSON_DECREF(client)
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Message from
 *      mqtt clients (__input_side__)
 ***************************************************************************/
PRIVATE int ac_mqtt_subscribe(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
        gobj_trace_json(
            gobj,
            kw, // not own
            "MQTT SUBSCRIBE %s", gobj_short_name(src)
        );
    }

    if(src != priv->gobj_input_side) {
        gobj_log_error(gobj, 0,
           "function",     "%s", __FUNCTION__,
           "msgset",       "%s", MSGSET_INTERNAL,
           "msg",          "%s", "event NOT from input_side",
           "src",          "%s", gobj_full_name(src),
           NULL
       );
        KW_DECREF(kw);
        return -1;
    }

    const char *client_id = kw_get_str(gobj, kw, "client_id", "", KW_REQUIRED);
    mqtt_protocol_t protocol_version = kw_get_int(
        gobj, kw, "protocol_version", 0, KW_REQUIRED
    );
    json_t *jn_list = kw_get_list(gobj, kw, "subs", NULL, KW_REQUIRED);
    gbuffer_t *gbuf_payload = (gbuffer_t *)(uintptr_t)kw_get_int(
        gobj, kw, "gbuffer", 0, KW_REQUIRED
    );
    int max_subscriptions = (int)kw_get_int(gobj, kw, "max_subscriptions_per_client", 0, 0);
    json_t *session = gobj_get_node(
        priv->gobj_treedb_mqtt_broker,
        "sessions",
        json_pack("{s:s}", "id", client_id),
        NULL,
        gobj
    );
    if(session && session_is_temporary(gobj, session)) {
        JSON_DECREF(session)    // its subscriptions die with it: not saved
    }
    BOOL session_changed = FALSE;
    int quota_refused = 0;

    int idx; json_t *jn_sub;
    json_array_foreach(jn_list, idx, jn_sub) {
        const char *sub = kw_get_str(gobj, jn_sub, "sub", NULL, KW_REQUIRED);
        int subscription_identifier = (int)kw_get_int(
            gobj, jn_sub, "subscription_identifier", 0, KW_REQUIRED
        );
        int qos = (int)kw_get_int(gobj, jn_sub, "qos", 0, KW_REQUIRED);
        int subscription_options = (int)kw_get_int(
            gobj, jn_sub, "subscription_options", 0, KW_REQUIRED
        );
        int retain_handling = (int)kw_get_int(gobj, jn_sub, "retain_handling", 0, KW_REQUIRED);

        mqtt5_reason_codes_t reason = qos;
        BOOL allowed = TRUE;

        /*
         *  Check deny_subscribes list
         */
        if(subscription_denied(gobj, sub)) {
            allowed = FALSE;
        }
        if(!allowed) {
            /*
             *  0x80: Unspecified error in MQTT 5, Failure in 3.1.1 and 3.1.
             *  Up to 7.30.26 a 3.1 client kept the QoS it asked for: granted
             */
            reason = MQTT_RC_UNSPECIFIED;
        }

        /*
         *  Per-group subscribe ACL (model A) — symmetric with the publish gate
         *  in c_prot_mqtt2, but enforced here because the per-topic SUBACK reason
         *  is built in this handler. mqtt_acl_check() returns TRUE when enable_acl
         *  is off or the client's groups grant the topic, so the default posture
         *  is unchanged. A denied subscribe gets a NOT_AUTHORIZED (v5) / 0x80
         *  (v3.x) SUBACK reason and is logged (never silently dropped).
         */
        if(allowed && !mqtt_acl_check(gobj, client_id, sub, "read")) {
            allowed = FALSE;
            reason = (protocol_version == mqtt_p_mqtt5)
                ? MQTT_RC_NOT_AUTHORIZED
                : 0x80;
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "Mqtt: Denied SUBSCRIBE (ACL)",
                "client_id",    "%s", client_id,
                "topic",        "%s", sub,
                NULL
            );
        }

        /*
         *  max_subscriptions_per_client of the protocol counts the filters
         *  of the connection. A persistent session keeps the filters of its
         *  earlier connections, so here the limit is of the SESSION: a new
         *  filter past it is refused as the protocol refuses it. Up to
         *  7.31.29 every reconnection could add as many again, saved in the
         *  record of the session and restored at each start
         */
        if(allowed && session && max_subscriptions > 0 &&
                session_subscription_index(session, sub) < 0 &&
                (int)json_array_size(json_object_get(session, "subscriptions"))
                    >= max_subscriptions) {
            allowed = FALSE;
            reason = (protocol_version == mqtt_p_mqtt5)
                ? MQTT_RC_QUOTA_EXCEEDED
                : 0x80;
            quota_refused++;
        }

        if(allowed) {
            int rc = sub__add( // WARNING return 1 if subs already exists
                gobj,
                sub,
                client_id,
                qos,
                subscription_identifier,
                subscription_options
            );
            if(rc<0) {
                JSON_DECREF(session)
                KW_DECREF(kw);
                return -1;
            }
            if(session && session_subscription_set(session, sub, json_pack("{s:s, s:i, s:i, s:i}",
                    "topic_filter", sub,
                    "qos", qos,
                    "identifier", subscription_identifier,
                    "options", subscription_options
                ))) {
                session_changed = TRUE;
            }

            if(gobj_trace_level(gobj) & TRACE_MESSAGES2) {
                trace_machine2("💙 session '%s', sub '%s'", client_id, sub); // ♥🔵🔴💙🔷🔶🔀💾
            }

            if(protocol_version == mqtt_p_mqtt311 || protocol_version == mqtt_p_mqtt31) {
                retain__queue(gobj, client_id, sub, qos, 0);
            } else {
                if((retain_handling == MQTT_SUB_OPT_SEND_RETAIN_ALWAYS) ||
                    (rc == 0 && retain_handling == MQTT_SUB_OPT_SEND_RETAIN_NEW)
                ) {
                    retain__queue(gobj, client_id, sub, qos, subscription_identifier);
                }
            }
        }

        /*
         *  Add the reason code to response
         */
        gbuffer_append_char(gbuf_payload, reason);
    }

    if(quota_refused > 0) {
        say_session_quota(gobj, client_id, max_subscriptions, quota_refused);
    }

    if(session_changed) {
        json_decref(gobj_update_node(
            priv->gobj_treedb_mqtt_broker,
            "sessions",
            json_incref(session),  // owned
            json_pack("{}"),
            gobj
        ));
    }
    JSON_DECREF(session)

    if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
        gobj_trace_json(gobj, priv->normal_subs, "subs-normal");
        gobj_trace_json(gobj, priv->shared_subs, "subs-shared");
    }

    /*
     *  In mosquitto, db__message_write_queued_out() and
     *  db__message_write_inflight_out_latest() are called here to flush
     *  retained messages into the outgoing queue after a SUBSCRIBE.
     *  In Yuneta this is not needed: retain__queue() already sends directly
     *  via EV_SEND_MESSAGE → c_prot_mqtt2::ac_send_message() →
     *  message__queue() → message__release_to_inflight() for connected
     *  clients, and appends straight to the timeranger queue for disconnected
     *  ones (drained on reconnect by message__release_to_inflight()).
     */

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  Message from
 *      mqtt clients (__input_side__)
 ***************************************************************************/
PRIVATE int ac_mqtt_unsubscribe(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
        gobj_trace_json(
            gobj,
            kw, // not own
            "MQTT UNSUBSCRIBE %s", gobj_short_name(src)
        );
    }

    if(src != priv->gobj_input_side) {
        gobj_log_error(gobj, 0,
           "function",     "%s", __FUNCTION__,
           "msgset",       "%s", MSGSET_INTERNAL,
           "msg",          "%s", "event NOT from input_side",
           "src",          "%s", gobj_full_name(src),
           NULL
       );
        KW_DECREF(kw);
        return -1;
    }

    const char *client_id = kw_get_str(gobj, kw, "client_id", "", KW_REQUIRED);
    json_t *jn_list = kw_get_list(gobj, kw, "subs", NULL, KW_REQUIRED);
    gbuffer_t *gbuf_payload = (gbuffer_t *)(uintptr_t)kw_get_int(gobj, kw, "gbuffer", 0, KW_REQUIRED);
    json_t *session = gobj_get_node(
        priv->gobj_treedb_mqtt_broker,
        "sessions",
        json_pack("{s:s}", "id", client_id),
        NULL,
        gobj
    );
    if(session && session_is_temporary(gobj, session)) {
        JSON_DECREF(session)    // its subscriptions die with it: not saved
    }
    BOOL session_changed = FALSE;

    int idx; json_t *jn_sub;
    json_array_foreach(jn_list, idx, jn_sub) {
        const char *sub = kw_get_str(gobj, jn_sub, "sub", NULL, KW_REQUIRED);

        // /* ACL check */
        mqtt5_reason_codes_t reason = 0;
        BOOL allowed = TRUE;
        // TODO acl
        // allowed = mosquitto_acl_check(context, sub, 0, NULL, 0, FALSE, MOSQ_ACL_UNSUBSCRIBE);
        if(!allowed) {
            reason = MQTT_RC_NOT_AUTHORIZED;
        } else {
            if(gobj_trace_level(gobj) & TRACE_MESSAGES2) {
                trace_machine2("♥ session '%s', sub '%s'", client_id, sub); // ♥🔵🔴💙🔷🔶🔀💾
            }

            if(sub__remove(gobj, sub, client_id, &reason)<0) {
                // Error already logged
                JSON_DECREF(session)
                KW_DECREF(kw);
                return -1;
            }
            if(session && session_subscription_set(session, sub, NULL)) {
                session_changed = TRUE;
            }
        }

        /*
         *  Add the reason code to response, but it will be used only in mqtt5 version
         */
        gbuffer_append_char(gbuf_payload, reason);
    }

    if(session_changed) {
        json_decref(gobj_update_node(
            priv->gobj_treedb_mqtt_broker,
            "sessions",
            json_incref(session),  // owned
            json_pack("{}"),
            gobj
        ));
    }
    JSON_DECREF(session)

    if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
        gobj_trace_json(gobj, priv->normal_subs, "subs-normal");
        gobj_trace_json(gobj, priv->shared_subs, "subs-shared");
    }

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  Message from
 *      top clients (__top_side__)
 ***************************************************************************/
PRIVATE int ac_on_message(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
        gobj_trace_json(
            gobj,
            kw, // not own
            "TOP MESSAGE %s", gobj_short_name(src)
        );
    }

    if(src != priv->gobj_top_side) {
        gobj_log_error(gobj, 0,
           "function",     "%s", __FUNCTION__,
           "msgset",       "%s", MSGSET_INTERNAL,
           "msg",          "%s", "event NOT from input_side",
           "src",          "%s", gobj_full_name(src),
           NULL
       );
        KW_DECREF(kw);
        return -1;
    }

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  Broker, message from
 *      mqtt clients (__input_side__)
 *  It returns the number of subscribers found
 *      or -1 if error

    {
        "topic": "pepe/juan",
        "tm": 1768892301,
        "client_id": "client1",
        "qos": 0,
        "expiry_interval": 0,
        "retain": false,
        "properties": {},
        "gbuffer": 97153787810752,
        "dup": false,
        "state": 0,
        "__temp__": {
            "channel": "input-2",
            "channel_gobj": 97153785925984
        }
    }

 ***************************************************************************/
PRIVATE int ac_mqtt_message(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(src != priv->gobj_input_side) {
        gobj_log_error(gobj, 0,
           "function",     "%s", __FUNCTION__,
           "msgset",       "%s", MSGSET_INTERNAL,
           "msg",          "%s", "event NOT from input_side",
           "src",          "%s", gobj_full_name(src),
           NULL
       );
        KW_DECREF(kw);
        return -1;
    }

    if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
        gobj_trace_json(
            gobj,
            kw, // not own
            "MQTT MESSAGE %s", gobj_short_name(src)
        );
    }

    /*-----------------------------------*
     *      Mqtt message
     *-----------------------------------*/
    int subscribers_found = (int)sub__messages_queue(
        gobj,
        kw // not owned
    );

    /*-----------------------------------*
     *      Publish to yuneta gobjs
     *-----------------------------------*/
    gobj_publish_event(
        gobj,
        EV_MQTT_MESSAGE,
        kw // owned
    );

    return subscribers_found;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_treedb_node_create(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!treedb_event_is_mine(gobj, event, kw, src)) {
        KW_DECREF(kw);
        return -1;  // Error already logged (or braked)
    }

    const char *treedb_name = kw_get_str(gobj, kw, "treedb_name", "", KW_REQUIRED);
    const char *topic_name = kw_get_str(gobj, kw, "topic_name", "", KW_REQUIRED);
    json_t *node_ = kw_get_dict(gobj, kw, "node", 0, KW_REQUIRED);

    if(strcmp(treedb_name, priv->treedb_mqtt_broker_name)==0 &&
        strcmp(topic_name, "users")==0) {
        /*------------------------------------------------*
         *  User managed through topic 'users' of treedb
         *  Sync with 'users' of authzs
         *------------------------------------------------*/
        const char *username = kw_get_str(gobj, node_, "id", "", KW_REQUIRED);
        json_t *webix = gobj_command(
            priv->gobj_authz,
            "user-roles",
            json_pack("{s:s}",
                "username", username
            ),
            gobj
        );
        if(json_array_size(kw_get_dict_value(gobj, webix, "data", 0, KW_REQUIRED))==0) {
            const char *mqtt_service = gobj_read_str_attr(gobj, "mqtt_service");
            if(empty_string(mqtt_service)) {
                mqtt_service = gobj_yuno_role();
            }
            char role_path[256];
            snprintf(role_path, sizeof(role_path), "roles^user-%s^users", mqtt_service);
            gobj_send_event(
                priv->gobj_authz,
                EV_ADD_USER,
                json_pack("{s:s, s:s}",
                    "username", username,
                    "role", role_path
                ),
                gobj
            );
        }
        json_decref(webix);
    }
    acl_node_changed(gobj, event, topic_name, node_);

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_treedb_node_updated(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!treedb_event_is_mine(gobj, event, kw, src)) {
        KW_DECREF(kw);
        return -1;  // Error already logged (or braked)
    }

    const char *treedb_name = kw_get_str(gobj, kw, "treedb_name", "", KW_REQUIRED);
    const char *topic_name = kw_get_str(gobj, kw, "topic_name", "", KW_REQUIRED);
    json_t *node_ = kw_get_dict(gobj, kw, "node", 0, KW_REQUIRED);

    if(strcmp(treedb_name, priv->treedb_mqtt_broker_name)==0 &&
        strcmp(topic_name, "users")==0) {
        /*------------------------------------------------*
         *  User managed through topic 'users' of treedb
         *  Sync with 'users' of authzs
         *------------------------------------------------*/
        BOOL enabled = kw_get_bool(gobj, node_, "enabled", 0, KW_REQUIRED);
        const char *username = kw_get_str(gobj, node_, "id", "", KW_REQUIRED);
        json_t *webix = gobj_command(
            priv->gobj_authz,
            "user-roles",
            json_pack("{s:s}",
                "username", username
            ),
            gobj
        );

        if(json_array_size(kw_get_list(gobj, webix, "data", 0, KW_REQUIRED))==0) {
            const char *mqtt_service = gobj_read_str_attr(gobj, "mqtt_service");
            if(empty_string(mqtt_service)) {
                mqtt_service = gobj_yuno_role();
            }
            char role_path[256];
            snprintf(role_path, sizeof(role_path), "roles^user-%s^users", mqtt_service);
            gobj_send_event(
                priv->gobj_authz,
                EV_ADD_USER,
                json_pack("{s:s, s:s, s:b}",
                    "username", username,
                    "role", role_path,
                    "disabled", enabled?0:1
                ),
                gobj
            );
        } else {
            gobj_send_event(
                priv->gobj_authz,
                EV_ADD_USER,
                json_pack("{s:s, s:b}",
                    "username", username,
                    "disabled", enabled?0:1
                ),
                gobj
            );
        }
        json_decref(webix);
    }
    acl_node_changed(gobj, event, topic_name, node_);

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_treedb_node_deleted(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!treedb_event_is_mine(gobj, event, kw, src)) {
        KW_DECREF(kw);
        return -1;  // Error already logged (or braked)
    }

    // TODO search sessions of a client deleted, disconnect and delete session, client and queues?
    // TODO and avoid delete a client if it has a session active?
    const char *treedb_name = kw_get_str(gobj, kw, "treedb_name", "", KW_REQUIRED);
    const char *topic_name = kw_get_str(gobj, kw, "topic_name", "", KW_REQUIRED);
    json_t *node_ = kw_get_dict(gobj, kw, "node", 0, KW_REQUIRED);

    if(strcmp(treedb_name, priv->treedb_mqtt_broker_name)==0 &&
        strcmp(topic_name, "users")==0) {
        /*------------------------------------------------*
         *  User managed through topic 'users' of treedb
         *  Sync with 'users' of authzs
         *------------------------------------------------*/
        const char *username = kw_get_str(gobj, node_, "id", "", KW_REQUIRED);
        gobj_send_event(
            priv->gobj_authz,
            EV_REJECT_USER,
            json_pack("{s:s, s:b}",
                "username", username,
                "disabled", 1
            ),
            gobj
        );
    }
    acl_node_changed(gobj, event, topic_name, node_);

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  A client joined or left a group: its ACL is another. The other links of
 *  the treedb (a session with its client, at every CONNECT) change no ACL
 ***************************************************************************/
PRIVATE int ac_treedb_node_linked(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    if(!treedb_event_is_mine(gobj, event, kw, src)) {
        KW_DECREF(kw);
        return -1;  // Error already logged (or braked)
    }

    const char *parent_topic_name = kw_get_str(gobj, kw, "parent_topic_name", "", KW_REQUIRED);
    const char *child_topic_name = kw_get_str(gobj, kw, "child_topic_name", "", KW_REQUIRED);

    if(strcmp(parent_topic_name, "client_groups")==0 && strcmp(child_topic_name, "clients")==0) {
        post_check_subscriptions(gobj, kw_get_str(gobj, kw, "child_id", "", KW_REQUIRED));
    }

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  Posted to itself by post_check_subscriptions(): the ACL of some clients
 *  changed, and what they hold is asked again. The read ACL is asked at the
 *  SUBSCRIBE, not at each delivery, which would cost several times the
 *  delivery: up to 7.44.5 a pattern taken from a group went on delivering
 *  until the session ended or the broker started again.
 ***************************************************************************/
PRIVATE int ac_check_subscriptions(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *clients = priv->acl_changed_clients;
    if(priv->acl_changed_all) {
        JSON_DECREF(clients)
        clients = json_copy(priv->client_subs);     // for its keys: the check edits client_subs
    }
    priv->acl_changed_clients = json_object();
    priv->acl_changed_all = FALSE;
    priv->acl_check_posted = FALSE;

    if(!priv->enable_acl || !priv->gobj_treedb_mqtt_broker) {
        JSON_DECREF(clients)    // the ACL went off, or the database closed, meanwhile
        KW_DECREF(kw);
        return 0;
    }

    int removed = 0;
    int n_clients = 0;
    json_t *jn_said = json_array();
    const char *client_id; json_t *value;
    json_object_foreach(clients, client_id, value) {
        int n = subs__remove_refused(gobj, client_id, jn_said);
        if(n > 0) {
            removed += n;
            n_clients++;
        }
    }
    if(removed > 0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Subscriptions refused now by the ACL, which changed: removed",
            "clients",      "%d", n_clients,
            "subscriptions","%d", removed,
            "first",        "%j", jn_said,
            NULL
        );
    }
    JSON_DECREF(jn_said)
    JSON_DECREF(clients)

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_user_login(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    // PRIVATE_DATA *priv = gobj_priv_data(gobj);
    //
    // const char *username = kw_get_str(gobj, kw, "username", "", KW_REQUIRED);

    /*--------------------------------*
     *  Get user
     *  Create it if not exist
     *--------------------------------*/
    // json_t *user = gobj_get_node(
    //     priv->gobj_treedb_controlcenter,
    //     "users",
    //     json_pack("{s:s}",
    //         "id", username
    //     ),
    //     0,
    //     gobj
    // );
    // if(!user) {
    //     time_t t;
    //     time(&t);
    //     BOOL enabled_new_users = gobj_read_bool_attr(gobj, "enabled_new_users");
    //     json_t *jn_user = json_pack("{s:s, s:b, s:I}",
    //         "id", username,
    //         "enabled", enabled_new_users,
    //         "time", (json_int_t)t
    //     );
    //
    //     user = gobj_create_node(
    //         priv->gobj_treedb_controlcenter,
    //         "users",
    //         jn_user,
    //         0,
    //         gobj
    //     );
    // }
    // json_decref(user);

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_user_logout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
//     PRIVATE_DATA *priv = gobj_priv_data(gobj);
//
//     const char *username = kw_get_str(gobj, kw, "username", "", KW_REQUIRED);
//     json_t *user_ = kw_get_dict(gobj, kw, "user", 0, KW_REQUIRED);
//     json_t *session_ = kw_get_dict(gobj, kw, "session", 0, KW_REQUIRED);

    //print_json(kw);

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_user_new(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    // PRIVATE_DATA *priv = gobj_priv_data(gobj);

    // const char *username = kw_get_str(gobj, kw, "username", "", KW_REQUIRED);
    // const char *dst_service = kw_get_str(gobj, kw, "dst_service", "", KW_REQUIRED);
    //
    // if(strcmp(dst_service, gobj_name(gobj))==0) {
    //     time_t t;
    //     time(&t);
    //     BOOL enabled_new_users = gobj_read_bool_attr(gobj, "enabled_new_users");
    //     if(enabled_new_users) {
    //         json_t *jn_user = json_pack("{s:s, s:b, s:I}",
    //             "id", username,
    //             "enabled", enabled_new_users,
    //             "time", (json_int_t)t
    //         );
    //
    //         json_decref(gobj_create_node(
    //             priv->gobj_treedb_controlcenter,
    //             "users",
    //             jn_user,
    //             0,
    //             gobj
    //         ));
    //     }
    // }

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    retain__expire(gobj);       // Remove expired retained messages (keepalive is per-connection in c_prot_mqtt2)
    session_expiry__check(gobj);
    will_delay__check(gobj);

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
    .mt_create                  = mt_create,
    .mt_destroy                 = mt_destroy,
    .mt_start                   = mt_start,
    .mt_stop                    = mt_stop,
    .mt_play                    = mt_play,
    .mt_pause                   = mt_pause,
    .mt_writing                 = mt_writing,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_MQTT_BROKER);

/*------------------------*
 *      Events
 *------------------------*/
GOBJ_DEFINE_EVENT(EV_CHECK_SUBSCRIPTIONS);      // internal: posted to itself (post_check_subscriptions())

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
        {EV_MQTT_MESSAGE,           ac_mqtt_message,        0},
        {EV_MQTT_ACL_CHECK,         ac_mqtt_acl_check,      0},
        {EV_MQTT_SUBSCRIBE,         ac_mqtt_subscribe,      0},
        {EV_MQTT_UNSUBSCRIBE,       ac_mqtt_unsubscribe,    0},
        {EV_ON_MESSAGE,             ac_on_message,          0},
        {EV_ON_OPEN,                ac_on_open,             0},
        {EV_ON_CLOSE,               ac_on_close,            0},
        {EV_TREEDB_NODE_CREATED,    ac_treedb_node_create,  0},
        {EV_TREEDB_NODE_UPDATED,    ac_treedb_node_updated, 0},
        {EV_TREEDB_NODE_DELETED,    ac_treedb_node_deleted, 0},
        {EV_TREEDB_NODE_LINKED,     ac_treedb_node_linked,  0},
        {EV_TREEDB_NODE_UNLINKED,   ac_treedb_node_linked,  0},
        {EV_CHECK_SUBSCRIPTIONS,    ac_check_subscriptions, 0},

        {EV_AUTHZ_USER_LOGIN,       ac_user_login,          0},
        {EV_AUTHZ_USER_LOGOUT,      ac_user_logout,         0},
        {EV_AUTHZ_USER_NEW,         ac_user_new,            0},
        {EV_TIMEOUT_PERIODIC,       ac_timeout,             0},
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
        {EV_ON_MESSAGE,             0},
        {EV_MQTT_MESSAGE,           EVF_OUTPUT_EVENT|EVF_NO_WARN_SUBS},
        {EV_MQTT_ACL_CHECK,         0},
        {EV_MQTT_SUBSCRIBE,         0},
        {EV_ON_OPEN,                0},
        {EV_ON_CLOSE,               0},
        {EV_MQTT_UNSUBSCRIBE,       0},
        {EV_TREEDB_NODE_UPDATED,    0},
        {EV_TREEDB_NODE_CREATED,    0},
        {EV_TREEDB_NODE_DELETED,    0},
        {EV_TREEDB_NODE_LINKED,     0},
        {EV_TREEDB_NODE_UNLINKED,   0},
        {EV_CHECK_SUBSCRIPTIONS,    0},     // internal: posted to itself
        {EV_AUTHZ_USER_LOGIN,       0},
        {EV_AUTHZ_USER_LOGOUT,      0},
        {EV_AUTHZ_USER_NEW,         0},
        {EV_TIMEOUT_PERIODIC,       0},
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
PUBLIC int register_c_mqtt_broker(void)
{
    return create_gclass(C_MQTT_BROKER);
}
