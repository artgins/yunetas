/***********************************************************************
 *          C_IEVENT_SRV.C
 *          Ievent_srv GClass.
 *
 *          Inter-event server side
 *
 *          Copyright (c) 2016 Niyamaka.
 *          Copyright (c) 2024-2026, ArtGins.
 *          All Rights Reserved.
***********************************************************************/
#include <string.h>
#include <stdio.h>
#include <limits.h>

#include <gobj.h>
#include <g_ev_kernel.h>
#include <g_st_kernel.h>
#include <helpers.h>
#include <tr_treedb.h>

#include "c_authz.h"
#include "c_timer.h"
#include "msg_ievent.h"
#include "c_ievent_srv.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define MAX_LOG_DUMP_SIZE (256)     // Cap the data dump added to logs, for very large packets
#define MAX_REMOTE_LOG_SIZE (1024)  // Cap the text of a log line the peer's app sends (EV_REMOTE_LOG)

/*
 *  The `__config__` keys a remote peer may set in its subscription. The
 *  framework reads three more (__hard_subscription__, __own_event__,
 *  __rename_event_name__), and they belong to the owner of the subscriber,
 *  never to a peer: see filter_peer_subscription_config().
 */
PRIVATE const char *peer_subscription_config_keys[] = {
    "__first_shot__",   // the publisher sends its current state on subscription
    0
};

/*
 *  Of what a peer can repeat frame after frame (keys it may not set, a
 *  subscription over the size cap, the withdrawal of one it does not hold),
 *  one log of each kind per channel and interval; the next one written says
 *  how many were not.
 */
#define PEER_LOG_INTERVAL_MS    (10*1000)

/***************************************************************************
 *              Structures
 ***************************************************************************/
typedef enum {
    PEER_LOG_CONFIG_KEYS = 0,
    PEER_LOG_SUBSCRIPTION_KEYS,
    PEER_LOG_OVERSIZE,
    PEER_LOG_ROUTING_OVERSIZE,
    PEER_LOG_REPEATED,
    PEER_LOG_NO_MATCH,
    PEER_LOG_REFUSED_WITHDRAWN,
    PEER_LOG_NO_ROUTING,
    PEER_LOG_BAD_REQUEST,
    PEER_LOG_UNROUTED,
    PEER_LOG_CARD_IN_SESSION,
    PEER_LOG_TRANSPORT_EVENT,
    PEER_LOG_TREEDB_EVENT,
    PEER_LOG_STATS_AUTHZ,
    PEER_LOG_KINDS
} peer_log_kind_t;

typedef struct {
    uint64_t t_next;        // msectimer: no log of this kind before it
    json_int_t suppressed;  // logs of this kind not written since the last one
} peer_log_t;

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
GOBJ_DECLARE_EVENT(EV_GOODBYE);     // defined with the gclass, below
PRIVATE int send_static_iev(
    hgobj gobj,
    const char *event,
    json_t *kw, // owned and serialized,
    hgobj src
);
PRIVATE json_t *own_kw_to_send(hgobj gobj, json_t *kw, BOOL message);
PRIVATE BOOL transport_closing(hgobj gobj);
PRIVATE json_t *build_srv_ievent_request(
    hgobj gobj,
    const char *src_service,
    const char *dst_service
);
PRIVATE BOOL is_service_authorized(hgobj gobj, hgobj gobj_service);
PRIVATE void record_asker(hgobj gobj, hgobj src);
PRIVATE BOOL is_answer_to_asker(
    hgobj gobj,
    const char *msg_type,
    gobj_event_t event,
    hgobj gobj_service
);
PRIVATE void filter_peer_subscription_config(
    hgobj gobj,
    json_t *iev_kw,     // not owned
    gobj_event_t event,
    BOOL warn
);
PRIVATE BOOL user_may_subscribe(
    hgobj gobj,
    hgobj gobj_service,
    gobj_event_t event,
    json_t *kw_subs     // not owned
);
PRIVATE BOOL is_subscription_authorized(
    hgobj gobj,
    hgobj gobj_service,
    gobj_event_t event,
    json_t *kw_subs,    // not owned
    BOOL log_refusal
);
PRIVATE const char *stats_permission_refused(
    hgobj gobj,
    hgobj gobj_service,
    const char *stats,
    json_t *kw
);
PRIVATE BOOL peer_log_allowed(
    hgobj gobj,
    peer_log_kind_t kind,
    json_int_t *suppressed
);
PRIVATE size_t peer_json_dump(json_t *jn, char *bf, size_t bfsize);
PRIVATE size_t peer_kw_dump(json_t *kw, char *bf, size_t bfsize);
PRIVATE void log_identity_card_refused(
    hgobj gobj,
    json_t *kw,     // not owned
    const char *msg,
    const char *key,
    const char *value
);
PRIVATE json_t *cookie_allowed_origins(hgobj gobj);
PRIVATE BOOL cookie_origin_allowed(hgobj gobj);
PRIVATE BOOL opened_by_foreign_page(hgobj gobj);
PRIVATE json_int_t count_refused_subscription(
    hgobj gobj,
    hgobj gobj_service,
    gobj_event_t event,
    int add
);
PRIVATE const char *cause_of_not_public(
    hgobj gobj,
    hgobj gobj_service,
    json_t *iev_kw,         // not owned
    gobj_event_t event
);
PRIVATE void tell_refused_subscription(
    hgobj gobj,
    json_t *iev_kw,         // not owned
    json_t *jn_ievent_id,   // not owned, the routing of the frame
    gobj_event_t event,
    const char *cause,
    hgobj src
);
PRIVATE json_t *peer_subscription_kw(
    hgobj gobj,
    json_t *iev_kw,     // not owned
    gobj_event_t event,
    BOOL warn
);
PRIVATE json_t *peer_frame_routing(json_t *iev_kw);
PRIVATE const char *peer_request_name(json_t *kw, const char *stack, const char *key);
PRIVATE int answer_bad_request(
    hgobj gobj,
    gobj_event_t answer_event,
    json_t *kw,     // owned
    hgobj src
);
PRIVATE json_t *peer_subscription_routing(
    hgobj gobj,
    json_t *jn_ievent_id,   // not owned
    gobj_event_t event
);
PRIVATE void tell_close_to_authz(hgobj gobj);
PRIVATE json_t *find_peer_repeated_subscriptions(
    hgobj gobj,
    hgobj gobj_service,
    gobj_event_t event,
    json_t *kw_subs,    // not owned
    BOOL *identical
);
PRIVATE BOOL peer_has_subscription_room(
    hgobj gobj,
    gobj_event_t event
);
PRIVATE json_t *find_peer_subscriptions(
    hgobj gobj,
    hgobj gobj_service,
    gobj_event_t event,
    json_t *kw_subs,        // not owned
    json_t *jn_ievent_id    // not owned, the routing of the frame
);
PRIVATE int reject_unrouted_iev(
    hgobj gobj,
    gobj_event_t iev_event,
    json_t *iev_kw,     // owned
    json_t *kw,         // owned
    const char *comment,
    hgobj src
);
PRIVATE BOOL is_transport_event(gobj_event_t event);
PRIVATE BOOL is_treedb_event(gobj_event_t event);
PRIVATE size_t count_frame_values(const char *bf, size_t len, size_t max_values);

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/

/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type------------name--------------------flag---------default-description---------- */

// HACK set by c_authz, this gclass is an external entry gate!
SDATA (DTP_STRING,      "__username__",         SDF_VOLATIL, "", "Username, WARNING set by c_authz"),
SDATA (DTP_STRING,      "__session_id__",       SDF_VOLATIL, "", "Session ID, WARNING set by c_authz"),
SDATA (DTP_JSON,        "jwt_payload",          SDF_VOLATIL, 0, "JWT payload (decoded user data) of authenticated user, WARNING set by c_authz"),

// Cookie header captured from the HTTP Upgrade request.
// Used as a JWT source when no jwt field is present in IDENTITY_CARD.
SDATA (DTP_STRING,      "http_cookie",          SDF_VOLATIL|SDF_SECRET, "", "Cookie header from HTTP Upgrade (the auth BFF token cookie)"),

// The cookie is an ambient credential: the browser sends it with the upgrade
// whatever page opened the websocket, and SameSite=Strict says same SITE, not
// same origin (a sibling subdomain sends it too). So a card with no jwt takes
// its token from the cookie only when the Origin of the upgrade is allowed
// (cookie_origin_allowed()). A card that carries its jwt is not checked: its
// sender held the token.
SDATA (DTP_STRING,      "http_origin",          SDF_VOLATIL, "", "Origin header from HTTP Upgrade"),
SDATA (DTP_STRING,      "http_host",            SDF_VOLATIL, "", "Host header from HTTP Upgrade"),

// The address of a browser is an ambient credential too: a page of any web
// opens a websocket to 127.0.0.1 of the machine that shows it, and an upgrade
// has no CORS preflight. C_AUTHZ reads this before it trusts the address of a
// card with no token and no password.
SDATA (DTP_BOOLEAN,     "foreign_page",         SDF_VOLATIL, 0, "The websocket was opened by a web page that cannot log in by its address: its Origin is not one of the allowed_origins, or, with none, it is not a page of this machine (opened_by_foreign_page())"),
SDATA (DTP_LIST,        "allowed_origins",      SDF_RD, "[]", "Origins (scheme://host[:port], exact) whose websocket may open a session with the cookie of its upgrade. Empty: the allowed_origins of the yuno; both empty: this gate's own host name, at any port. A page of a listed origin can also log in by its address, with no token (foreign_page): list only origins that you trust with that. Set in the config only: here in the kw of this gate, or for every gate in the yuno's (yuno.allowed_origins)"),

SDATA (DTP_STRING,      "client_yuno_role",     SDF_VOLATIL, 0, "yuno role of connected client"),
SDATA (DTP_STRING,      "client_yuno_name",     SDF_VOLATIL, 0, "yuno name of connected client"),
SDATA (DTP_STRING,      "client_yuno_service",  SDF_VOLATIL, 0, "yuno service of connected client"),
SDATA (DTP_STRING,      "this_service",         SDF_VOLATIL, 0, "dst_service at identity_card"),
SDATA (DTP_POINTER,     "gobj_service",         SDF_VOLATIL, 0, "gobj of identity_card dst_service"),
SDATA (DTP_BOOLEAN,     "authenticated",        SDF_VOLATIL, 0, "True if entry was authenticated"),
SDATA (DTP_JSON,        "identity_card",        SDF_VOLATIL, "", "Identity Card of clisrv"),
SDATA (DTP_DICT,        "peer_cert",            SDF_VOLATIL, "{}", "The certificate the client presented to the TLS of its transport (C_TCP's peer_cert: subject, spki_sha256, verified, ...), {} if none; also in the EV_ON_OPEN published"),

// Services this channel is authorized to reach: the keys of the
// services_roles dict returned by gobj_authenticate() at identity_card time.
// That set is derived from the user's real roles in treedb (append_role in
// c_authz.c), NOT from the client-supplied required_services, so it cannot be
// spoofed. A single authentication against the primary dst_service can grant
// several services (required_services) — see the multi-service GUI frontends.
SDATA (DTP_JSON,        "authorized_services",  SDF_VOLATIL, "[]", "Service names this channel may reach (keys of services_roles)"),

// Superuser channel: the authenticated user holds a role with service="*"
// (root). Set by c_authz at identity_card time (the "superuser" field of the
// authenticate response, computed from real treedb roles, not client-supplied).
// A superuser bypasses the per-service routing gate (is_service_authorized):
// any realm/service/permission, so it reaches __yuno__ and any sibling service.
SDATA (DTP_BOOLEAN,     "is_superuser",         SDF_VOLATIL, 0, "Channel user holds a wildcard (root) role; bypasses the service gate"),

SDATA (DTP_INTEGER,     "timeout_idgot",        SDF_RD, "5000", "timeout waiting Identity Card"),
SDATA (DTP_INTEGER,     "max_pre_session_frame",SDF_RD, "65536", "Maximum size, in bytes, of a frame received before the session (the identity card, a few KB), 0 no limit. A bigger one is not parsed: the channel is closed"),

// What a frame may cost to parse. Its bytes are bounded by the transport
// (C_WEBSOCKET's max_payload_size, the max block of the yuno), and a string
// costs its bytes: the 48 MB of a binary sent as `content64` are one value.
// The json values are what costs: each one is an allocation, an empty dict
// 232 bytes for the 3 of its text (measured), so 15 MB of lists of `{}`
// took 1.16 GB, sent by a peer with a session and no role at all.
SDATA (DTP_INTEGER,     "max_frame_values",     SDF_RD, "1000000", "Maximum json values (dicts, lists, strings, numbers, true, false, null; the key of a dict is not one) of a frame of the peer, counted in its text before it is parsed, 0 no limit. A frame with more is not parsed: the channel is closed. The default bounds the parse of a frame to some 240 MB over its bytes"),

// What one peer may hold. Every subscription costs a scan of the publisher's
// subscriptions, when it is made and on every publish, and a peer could make
// them without end (20000 of them blocked the loop for 80 s).
SDATA (DTP_INTEGER,     "max_subscriptions",    SDF_RD, "5000", "Maximum subscriptions a peer may hold on this channel, 0 no limit. Above it a subscription is refused, logged once until the peer is under it again"),
SDATA (DTP_INTEGER,     "max_subscription_size",SDF_RD, "16384", "Maximum size, in bytes of compact json, of the __config__, of the __filter__, of the __global__ and of the routing back (__md_iev__) of a peer's subscription, each one, 0 no limit. A bigger one is refused"),

SDATA (DTP_POINTER,     "user_data",            0, 0, "user data"),
SDATA (DTP_POINTER,     "user_data2",           0, 0, "more user data"),
SDATA (DTP_POINTER,     "subscriber",           0, 0, "subscriber of output-events. Not a child gobj."),
SDATA_END()
};

/*---------------------------------------------*
 *      GClass trace levels
 *---------------------------------------------*/
enum {
    TRACE_IEVENTS       = 0x0001,
    TRACE_IEVENTS2      = 0x0002,
    TRACE_IDENTITY_CARD = 0x0004,
};
PRIVATE const trace_level_t s_user_trace_level[16] = {
{"ievents",        "Trace inter-events with metadata of kw"},
{"ievents2",       "Trace inter-events with full kw"},
{"identity-card",  "Trace identity_card messages"},
{0, 0},
};


/*---------------------------------------------*
 *              Private data
 *---------------------------------------------*/
typedef struct _PRIVATE_DATA {
    int32_t timeout; //TODO
    BOOL inform_on_close;

    const char *client_yuno_name;
    BOOL client_yuno_anonymous;     // client_yuno_name is a label of this gate, the client gave none
    const char *client_yuno_role;
    const char *client_yuno_service;
    const char *this_service;
    hgobj gobj_service;
    hgobj subscriber;

    hgobj timer;

    json_t *refused_subscriptions;  // "service`event" -> subscriptions refused (authz, size, cap) (not a kw path)
    json_t *askers;                 // services of this yuno that asked the peer something in this session
    BOOL subscriptions_capped;      // max_subscriptions was logged, until the peer is under it again
    BOOL takes_subscription_refusals;   // its identity card says it: EV_SUBSCRIPTION_REFUSED
    peer_log_t peer_log[PEER_LOG_KINDS];
    BOOL closing_logged;            // "Transport closing" was logged in this session
    BOOL card_refused;              // the card of this connection was refused: it takes no other
    BOOL card_after_refused_logged; // a card after the refused one was logged in this connection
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
    priv->refused_subscriptions = json_object();
    priv->askers = json_object();

    /*
     *  CHILD subscription model
     */
    hgobj subscriber = (hgobj)gobj_read_pointer_attr(gobj, "subscriber");
    if(!subscriber) {
        subscriber = gobj_parent(gobj);
    }
    gobj_subscribe_event(gobj, NULL, NULL, subscriber);

    /*
     *  Do copy of heavy-used parameters, for quick access.
     *  HACK The writable attributes must be repeated in mt_writing method.
     */
    SET_PRIV(client_yuno_name,          gobj_read_str_attr)
    SET_PRIV(client_yuno_role,          gobj_read_str_attr)
    SET_PRIV(client_yuno_service,       gobj_read_str_attr)
    SET_PRIV(this_service,              gobj_read_str_attr)
    SET_PRIV(subscriber,                gobj_read_pointer_attr)
}

/***************************************************************************
 *      Framework Method writing
 ***************************************************************************/
PRIVATE void mt_writing(hgobj gobj, const char *path)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    IF_EQ_SET_PRIV(client_yuno_name,        gobj_read_str_attr)
    ELIF_EQ_SET_PRIV(client_yuno_role,      gobj_read_str_attr)
    ELIF_EQ_SET_PRIV(client_yuno_service,   gobj_read_str_attr)
    ELIF_EQ_SET_PRIV(this_service,          gobj_read_str_attr)
    ELIF_EQ_SET_PRIV(gobj_service,          gobj_read_pointer_attr)
    END_EQ_SET_PRIV()
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    JSON_DECREF(priv->refused_subscriptions)
    JSON_DECREF(priv->askers)
}

/***************************************************************************
 *      Framework Method start
 ***************************************************************************/
PRIVATE int mt_start(hgobj gobj)
{
    /*
     *  The mirror of mt_stop: the protocol gobj (C_WEBSOCKET, C_PROT_TCP4H)
     *  is started with its gate. Since mt_stop stops it, a channel that is
     *  disabled and enabled again (C_IOGATE disable-channel, enable-channel)
     *  came back with its protocol gobj stopped, and every later client was
     *  accepted, its handshake answered, and then never read.
     */
    hgobj gobj_bottom = gobj_bottom_gobj(gobj);
    if(gobj_bottom && !gobj_is_running(gobj_bottom)) {
        gobj_start(gobj_bottom);
    }
    return 0;
}

/***************************************************************************
 *      Framework Method stop
 ***************************************************************************/
PRIVATE int mt_stop(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    clear_timeout(priv->timer);

    /*
     *  Each layer of a channel stops the one below it (C_CHANNEL, C_IEVENT_CLI,
     *  C_WEBSOCKET, C_PROT_TCP4H), so a plain gobj_stop() of the gate reaches
     *  the transport. This one did not: the protocol gobj (C_WEBSOCKET,
     *  C_PROT_TCP4H) stayed running after its gate was stopped with
     *  gobj_stop() -- the way the yuno stops an autostart service -- and the
     *  yuno died with "Destroying a RUNNING gobj".
     *
     *  NOT when the peer leaves: the protocol gobj of a static channel tree
     *  lives as long as its gate, and serves every connection accepted on it.
     */
    hgobj gobj_bottom = gobj_bottom_gobj(gobj);
    if(gobj_bottom && gobj_is_running(gobj_bottom)) {
        gobj_stop(gobj_bottom);
    }
    return 0;
}

/***************************************************************************
 *      Framework Method stats
 ***************************************************************************/
PRIVATE json_t *mt_stats(hgobj gobj, const char *stats, json_t *kw, hgobj src)
{
    if(!stats) {
        stats = "";     // all of them: a NULL left the request without its stack, and no answer came back
    }

    if(gobj_current_state(gobj) != ST_SESSION || transport_closing(gobj)) {
        /*
         *  The peer is gone, or closing (see transport_closing()): a state,
         *  not a broken contract. Answered at once, as C_IEVENT_CLI does (up
         *  to 7.30.26 NULL, "the answer will come", and none came: out of
         *  session after an ERROR with a stack, closing after "Event NOT
         *  DEFINED in state" in the transport).
         */
        char name[65];  // the caller's text: masked, then capped (a cap first can unshape a token)
        mask_secrets_inline_capped(name, sizeof(name), stats, strlen(stats));
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_OPERATIONAL,
            "msg",          "%s", "Not in session",
            "stats",        "%s", name,
            NULL
        );
        KW_DECREF(kw)
        return build_command_response(
            gobj,
            -1,
            json_sprintf("%s: service '%s' not in session",
                gobj_yuno_role_plus_name(), gobj_name(gobj)
            ),
            0,
            0
        );
    }

    kw = own_kw_to_send(gobj, kw, FALSE);
    if(!kw) {
        // Error already logged
        return NULL;
    }

    /*
     *      __REQUEST__ __MESSAGE__
     */
    record_asker(gobj, src);
    json_t *jn_ievent_id = build_srv_ievent_request(
        gobj,
        gobj_name(src),
        kw_get_str(gobj, kw, "service", "", 0)
    );

    json_t *__md_stats__ = kw_get_dict_value(gobj, kw, "__md_stats__", NULL, KW_EXTRACT);
    if(!__md_stats__) {
        __md_stats__ = json_object();
    }

    msg_iev_push_stack(
        gobj,
        kw,         // not owned
        STATS_STACK_ID,
        json_pack("{s:s, s:o}",   // owned
            "stats", stats,
            "kw", __md_stats__
        )
    );

    msg_iev_push_stack(
        gobj,
        kw,         // not owned
        IEVENT_STACK_ID,
        jn_ievent_id   // owned
    );

    json_object_set_new(kw, "__stats__", json_string(stats));
    msg_iev_set_msg_type(gobj, kw, "__stats__");

    send_static_iev(gobj, EV_MT_STATS, kw, src);

    return NULL;   // return NULL on asynchronous response.
}

/***************************************************************************
 *      Framework Method command
 ***************************************************************************/
PRIVATE json_t *mt_command(hgobj gobj, const char *command, json_t *kw, hgobj src)
{
    if(gobj_current_state(gobj) != ST_SESSION || transport_closing(gobj)) {
        /*
         *  The peer is gone, or closing: answered at once, as mt_stats().
         *  The name only (the line carries the parameters), masked: the
         *  first word can be a secret
         */
        const char *line = command? command : "";
        char name[65];
        mask_secrets_inline_capped(name, sizeof(name), line, strcspn(line, " \t\r\n"));
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_OPERATIONAL,
            "msg",          "%s", "Not in session",
            "command",      "%s", name,
            NULL
        );
        KW_DECREF(kw)
        return build_command_response(
            gobj,
            -1,
            json_sprintf("%s: service '%s' not in session",
                gobj_yuno_role_plus_name(), gobj_name(gobj)
            ),
            0,
            0
        );
    }

    kw = own_kw_to_send(gobj, kw, FALSE);
    if(!kw) {
        // Error already logged
        return NULL;
    }

    /*
     *      __REQUEST__ __MESSAGE__
     */
    record_asker(gobj, src);
    json_t *jn_ievent_id = build_srv_ievent_request(
        gobj,
        gobj_name(src),
        kw_get_str(gobj, kw, "service", "", 0)
    );

    json_t *__md_command__ = kw_get_dict_value(gobj, kw, "__md_command__", NULL, KW_EXTRACT);
    if(!__md_command__) {
        __md_command__ = json_object();
    }

    msg_iev_push_stack(
        gobj,
        kw,         // not owned
        COMMAND_STACK_ID,
        json_pack("{s:o, s:o}",   // owned
            "command", msg_iev_stack_command_line(command),   // every answer carries it back
            "kw", __md_command__
        )
    );

    msg_iev_push_stack(
        gobj,
        kw,         // not owned
        IEVENT_STACK_ID,
        jn_ievent_id   // owned
    );

    json_object_set_new(kw, "__command__", json_string(command));
    msg_iev_set_msg_type(gobj, kw, "__command__");

    send_static_iev(gobj, EV_MT_COMMAND, kw, src);

    return NULL;   // return NULL on asynchronous response.
}

/***************************************************************************
 *      Framework Method inject_event
 ***************************************************************************/
PRIVATE int mt_inject_event(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    /*
     *  This path carries to the peer what comes from OUTSIDE this gate: the
     *  events of a service that the peer subscribed, an answer of a service
     *  to a request of the peer, what an app or the agent sends to it (by
     *  its channel, EV_SEND_IEV). An event of the gate's own tree (its
     *  timer, its transport) that its FSM does not take in this state is a
     *  broken FSM, not a message: up to 7.30.14 it went to the peer as one
     *  (the EV_TIMEOUT of a card refused in a session).
     */
    for(hgobj g = src; g; g = gobj_parent(g)) {
        if(g == gobj) {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "Event of the gate's own tree not taken in this state, not sent to the peer",
                "event",        "%s", event,
                "src",          "%s", gobj_short_name(src),
                NULL
            );
            KW_DECREF(kw)
            return -1;
        }
    }

    if(gobj_current_state(gobj) != ST_SESSION) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Not in session",
            "event",        "%s", event,
            NULL
        );
        KW_DECREF(kw)
        return -1;
    }
    kw = own_kw_to_send(gobj, kw, TRUE);
    if(!kw) {
        // Error already logged
        return -1;
    }

    /*
     *      __MESSAGE__
     *  Put the ievent if it doesn't come with it,
     *  if it does come with it, it's because it will be a response
     */
    json_t *jn_request = msg_iev_get_stack(gobj, kw, IEVENT_STACK_ID, FALSE);
    if(jn_request) {
        /*
         *      __RESPONSE__
         */
    } else {
        /*
         *      __REQUEST__
         */
        json_t *jn_ievent_id = build_srv_ievent_request(
            gobj,
            gobj_name(src),
            kw_get_str(gobj, kw, "__service__", 0, 0)
        );
        json_object_del(kw, "__service__");

        msg_iev_push_stack(
            gobj,
            kw,         // not owned
            IEVENT_STACK_ID,
            jn_ievent_id   // owned
        );

        msg_iev_push_stack(
            gobj,
            kw,         // not owned
            "__message__",
            json_string(event)   // owned
        );
    }

    msg_iev_set_msg_type(gobj, kw, "__message__");

    return send_static_iev(gobj, event, kw, src);
}




            /***************************
             *      Commands
             ***************************/




            /***************************
             *      Local Methods
             ***************************/




/***************************************************************************
 *  __MESSAGE__
 *
 *  The routing of what this gate sends on its own (not an answer): to the
 *  client as its identity card named it. Its `src_service` when no service
 *  is asked (the transport of a C client, which publishes the event to its
 *  subscribers); and no yuno name when the client gave none: the "^peer-
 *  sock" name of an anonymous client is this gate's label for it, and a
 *  client refuses a `dst_yuno` that is not its own name (up to 7.26.9 an
 *  anonymous client dropped the channel, "It's not my name").
 ***************************************************************************/
PRIVATE json_t *build_srv_ievent_request(
    hgobj gobj,
    const char *src_service,
    const char *dst_service
) {
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    if(empty_string(dst_service)) {
        dst_service = priv->client_yuno_service;
    }
    json_t *jn_ievent_chain = json_pack("{s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s}",
        "dst_yuno", priv->client_yuno_anonymous? "" : priv->client_yuno_name,
        "dst_role", priv->client_yuno_role,
        "dst_service", dst_service,

        "src_yuno", gobj_yuno_name(),
        "src_role", gobj_yuno_role(),
        "src_service", src_service,

        "user", gobj_read_str_attr(gobj, "__username__"),
        "host", get_hostname()
    );
    return jn_ievent_chain;
}

/***************************************************************************
 *  Get bottom level gobj
 ***************************************************************************/
PRIVATE hgobj get_bottom_gobj(hgobj gobj)
{
    hgobj bottom_gobj = gobj_bottom_gobj(gobj);
    if(bottom_gobj) {
        return bottom_gobj;
    } else {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "NOT below gobj",
            NULL
        );
    }
    return 0;
}

/***************************************************************************
 *  Drop
 ***************************************************************************/
PRIVATE int drop(hgobj gobj)
{
    hgobj below_gobj = get_bottom_gobj(gobj);
    if(!below_gobj) {
        // Error already logged
        return -1;
    }

    gobj_send_event(below_gobj, EV_DROP, 0, gobj);
    return 0;
}

/***************************************************************************
 *  The kw a method sends (owned, returned; NULL with the error logged):
 *  the ievent stack, the message type and the binary fields serialized by
 *  send_static_iev() are written in it, so it must be a kw of our own. A
 *  kw somebody else holds too -- a published one, which
 *  gobj_publish_event() hands the SAME to every subscriber that does not
 *  rewrite it, or the kw_incref() of a caller of gobj_command() or
 *  gobj_stats() -- is twinned: its top level is enough (kw_twin(), which
 *  takes a reference of its gbuffer). The one nested value changed in
 *  place, __md_iev__, is copied when anybody else holds it (the kw this
 *  one was twinned from, or the __global__ of the subscription that put
 *  it). Up to 7.25.4 what this gobj wrote in a published kw reached every
 *  subscriber after it; up to 7.30.17 mt_command() and mt_stats() wrote
 *  in the caller's kw, and took away its gbuffer, whose reference was then
 *  never released.
 *
 *  The copy of __md_iev__ is of its top level when that is all that is
 *  written: a `message` (mt_inject_event()) that carries its routing back
 *  -- a publication to a subscription of the peer, every one of them -- is
 *  sent as a response, which pushes nothing in its stacks and only sets
 *  `__msg_type__`. The stacks stay those of the holder, read and never
 *  written. Any other kw gets a deep copy: a request pushes in its stacks.
 ***************************************************************************/
PRIVATE json_t *own_kw_to_send(hgobj gobj, json_t *kw, BOOL message)
{
    if(!kw) {
        return json_object();
    }
    if(kw->refcount > 1) {
        json_t *kw_own = kw_twin(gobj, kw);
        KW_DECREF(kw)
        if(!kw_own) {
            // Error already logged
            return NULL;
        }
        kw = kw_own;
    }
    json_t *md_iev = json_object_get(kw, "__md_iev__");
    if(md_iev && md_iev->refcount > 1) {
        if(message && msg_iev_get_stack(gobj, kw, IEVENT_STACK_ID, FALSE)) {
            json_object_set_new(kw, "__md_iev__", json_copy(md_iev));
        } else {
            json_object_set_new(kw, "__md_iev__", json_deep_copy(md_iev));
        }
    }
    return kw;
}

/***************************************************************************
 *  TRUE when the transport below can carry nothing more: its peer closed.
 *  A WebSocket Close (or a protocol error) puts C_WEBSOCKET in
 *  ST_DISCONNECTED at once, and so does C_PROT_TCP4H's, while the
 *  EV_ON_CLOSE that ends this session comes when the connection ends, on a
 *  later turn of the loop. Up to 7.30.26 what was sent in between --
 *  a command or a stats of a caller, an answer, a publication -- was
 *  "Event NOT DEFINED in state" in the transport, an ERROR with a stack,
 *  and lost.
 ***************************************************************************/
PRIVATE BOOL transport_closing(hgobj gobj)
{
    hgobj below_gobj = gobj_bottom_gobj(gobj);
    return below_gobj && gobj_in_this_state(below_gobj, ST_DISCONNECTED);
}

/***************************************************************************
 *  Route must be connected
 *  A transport that is closing takes nothing: what goes to it is dropped
 *  with one WARNING per session (see transport_closing())
 ***************************************************************************/
PRIVATE int send_static_iev(
    hgobj gobj,
    const char *event,
    json_t *kw, // owned and serialized,
    hgobj src
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    hgobj below_gobj = get_bottom_gobj(gobj);
    if(!below_gobj) {
        // Error already logged
        KW_DECREF(kw)
        return -1;
    }

    if(transport_closing(gobj)) {
        if(!priv->closing_logged) {
            priv->closing_logged = TRUE;
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_OPERATIONAL,
                "msg",          "%s", "Transport closing, nothing sent",
                "event",        "%s", event,
                NULL
            );
        }
        KW_DECREF(kw)
        return -1;
    }

    uint32_t trace_level = gobj_trace_level(gobj);
    if(trace_level) {
        char prefix[256];
        snprintf(prefix, sizeof(prefix),
            "INTRA-EVENT(%s^%s) %s ==> %s",
            gobj_yuno_role(),
            gobj_yuno_name(),
            gobj_short_name(src),
            gobj_short_name(below_gobj)
        );
        if((trace_level & TRACE_IEVENTS2)) {
            trace_inter_event2(gobj, prefix, event, kw);
        } else if((trace_level & TRACE_IEVENTS)) {
            trace_inter_event(gobj, prefix, event, kw);
        } else if((trace_level & TRACE_IDENTITY_CARD)) {
            if(event == EV_IDENTITY_CARD ||
                event == EV_IDENTITY_CARD_ACK ||
                event == EV_PLAY_YUNO ||
                event == EV_PLAY_YUNO_ACK ||
                event == EV_PAUSE_YUNO ||
                event == EV_PAUSE_YUNO_ACK
               ) {
                trace_inter_event2(gobj, prefix, event, kw);
            }
        }
    }

    gbuffer_t *gbuf = iev_create_to_gbuffer(
        gobj,
        event,
        kw     // own
    );
    if(!gbuf) {
        // error already logged
        return -1;
    }
    json_t *kw_send = json_pack("{s:I}",
        "gbuffer", (json_int_t)(uintptr_t)gbuf
    );
    return gobj_send_event(below_gobj,
        EV_SEND_MESSAGE,
        kw_send,
        gobj
    );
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

    /*-------------------------------*
     *      Reset "client data"
     *-------------------------------*/
    gobj_reset_volatil_attrs(gobj);

    /*
     *  Save the Cookie header forwarded by c_websocket.c during
     *  the HTTP Upgrade.  ac_identity_card will use it as a JWT source
     *  when the IDENTITY_CARD message carries no explicit jwt field,
     *  which is the case for browser clients using the BFF/httpOnly-cookie
     *  authentication flow.
     */
    const char *http_cookie = kw_get_str(gobj, kw, "http_cookie", "", 0);
    if(!empty_string(http_cookie)) {
        gobj_write_str_attr(gobj, "http_cookie", http_cookie);
    }
    gobj_write_str_attr(gobj, "http_origin", kw_get_str(gobj, kw, "http_origin", "", 0));
    gobj_write_str_attr(gobj, "http_host", kw_get_str(gobj, kw, "http_host", "", 0));
    gobj_write_bool_attr(gobj, "foreign_page", opened_by_foreign_page(gobj));

    /*
     *  Who the client is to the TLS of its transport, if it presented a
     *  certificate: for a service that binds an identity to it
     */
    json_t *peer_cert = json_object_get(kw, "peer_cert");
    if(json_is_object(peer_cert)) {
        gobj_write_json_attr(gobj, "peer_cert", peer_cert);
    }

    /*
     *  Route (channel) open.
     *  Wait Identity card
     */
    set_timeout(priv->timer, gobj_read_integer_attr(gobj, "timeout_idgot"));

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_on_close(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*---------------------------------------*
     *  Clear timeout
     *---------------------------------------*/
    clear_timeout(priv->timer);

    /*
     *  Delete external subscriptions
     */
    json_t *kw2match = json_object();

    kw_set_subdict_value(
        gobj,
        kw2match,
        "__local__", "__subscription_reference__",
        json_integer((json_int_t)(uintptr_t)gobj)
    );

    json_t *dl_s = gobj_find_subscribings(gobj, 0, kw2match, 0);

    /*
     *  Forced: nothing a peer subscribed may outlive its session. Up to
     *  7.25.4 a peer could ask `__hard_subscription__`, the cleanup did not
     *  force, and the subscription stayed on this channel -- which is
     *  static, and serves the next user who connects to it.
     */
    gobj_unsubscribe_list(gobj, dl_s, TRUE);
    json_object_clear(priv->refused_subscriptions);
    json_object_clear(priv->askers);
    priv->subscriptions_capped = FALSE;
    priv->takes_subscription_refusals = FALSE;
    memset(priv->peer_log, 0, sizeof(priv->peer_log));
    priv->closing_logged = FALSE;
    priv->card_refused = FALSE;
    priv->card_after_refused_logged = FALSE;

    /*
     *  Route (channel) close.
     */
    if(priv->inform_on_close) {
        priv->inform_on_close = FALSE;
        json_t *kw_on_close = json_pack("{s:s, s:s, s:s}",
            "client_yuno_name", gobj_read_str_attr(gobj, "client_yuno_name"),
            "client_yuno_role", gobj_read_str_attr(gobj, "client_yuno_role"),
            "client_yuno_service", gobj_read_str_attr(gobj, "client_yuno_service")
        );
        kw_update_missing(gobj, kw_on_close, kw);

        gobj_publish_event(gobj, EV_ON_CLOSE, kw_on_close);
    } else {
        tell_close_to_authz(gobj);
    }

    /*-------------------------------*
     *      Reset "client data"
     *-------------------------------*/
    gobj_reset_volatil_attrs(gobj);

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_timeout_wait_idGot(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_CONNECT_DISCONNECT,
        "msg",          "%s", "Timeout waiting identity card",
        NULL
    );
    drop(gobj);

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  remote ask
 *  Somebody wants our services.
 *
 *  What the card carries is the peer's: its routing is read with
 *  peer_frame_routing() (plain json calls, no log), and a card this yuno
 *  cannot serve is refused with log_identity_card_refused().
 *
 *  ONE card per connection. A card the authentication refuses (or whose
 *  cookie comes from an Origin not allowed) is answered with its negative
 *  ACK, and the connection is closed timeout_idgot later, when the ACK has
 *  gone: a client (C_IEVENT_CLI, gobj-js) closes it itself when it reads
 *  the ACK, and logs in again on a new connection. A card that follows a
 *  refused one closes the connection at once, not authenticated. Up to
 *  7.33.0 each card was authenticated and the wait started again, so one
 *  connection tried passwords without end (a PBKDF2 of the loop each) and
 *  a peer with no credentials held its channel for ever with a card every
 *  few seconds.
 ***************************************************************************/
PRIVATE int ac_identity_card(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->card_refused) {
        if(!priv->card_after_refused_logged) {
            priv->card_after_refused_logged = TRUE;
            log_identity_card_refused(gobj, kw,
                "Identity card after a refused one, channel closed",
                "event", EV_IDENTITY_CARD
            );
        }
        KW_DECREF(kw)
        return -1;  // Warning already logged, once per connection
    }

    /*
     *      __MESSAGE__
     */
    /*
     *  Final point of the request
     */
    json_t *jn_request = peer_frame_routing(kw);
    if(!jn_request) {
        log_identity_card_refused(gobj, kw,
            "Identity card without its routing (__md_iev__ ievent stack), refused",
            "event", EV_IDENTITY_CARD
        );
        KW_DECREF(kw)
        return -1;
    }
    const char *iev_dst_yuno = kw_get_str(gobj, jn_request, "dst_yuno", "", 0);
    const char *iev_dst_role = kw_get_str(gobj, jn_request, "dst_role", "", 0);
    const char *iev_dst_service = kw_get_str(gobj, jn_request, "dst_service", "", 0);
    const char *iev_src_yuno = kw_get_str(gobj, jn_request, "src_yuno", "", 0);
    const char *iev_src_role = kw_get_str(gobj, jn_request, "src_role", "", 0);
    const char *iev_src_service = kw_get_str(gobj, jn_request, "src_service", "", 0);

    /*---------------------------------------*
     *  Clear timeout
     *---------------------------------------*/
    clear_timeout(priv->timer);

    /*------------------------------------*
     *  Analyze
     *------------------------------------*/
    const char *peername = gobj_read_str_attr(src, "peername");
    const char *sockname = gobj_read_str_attr(src, "sockname");

    /*------------------------------------*
     *  Match wanted yuno role. Required.
     *------------------------------------*/
    if(strcasecmp(iev_dst_role, gobj_yuno_role())!=0) {
        log_identity_card_refused(gobj, kw,
            "Identity card refused, dst_role NOT MATCH",
            "dst_role", iev_dst_role
        );
        KW_DECREF(kw)
        return -1;
    }

    /*--------------------------------*
     *  Match wanted yuno name
     *--------------------------------*/
    if(!empty_string(iev_dst_yuno)) {
        if(strcasecmp(iev_dst_yuno, gobj_yuno_name())!=0) {
            log_identity_card_refused(gobj, kw,
                "Identity card refused, dst_yuno NOT MATCH",
                "dst_yuno", iev_dst_yuno
            );
            KW_DECREF(kw)
            return -1;
        }
    }

    /*------------------------------------*
     *  Save client yuno role. Required.
     *------------------------------------*/
    if(empty_string(iev_src_role)) {
        log_identity_card_refused(gobj, kw,
            "Identity card refused, without yuno role",
            "src_role", iev_src_role
        );
        KW_DECREF(kw)
        return -1;
    }

    /*---------------------------------------*
     *  Save client yuno service. Required.
     *---------------------------------------*/
    if(empty_string(iev_src_service)) {
        log_identity_card_refused(gobj, kw,
            "Identity card refused, without yuno service",
            "src_service", iev_src_service
        );
        KW_DECREF(kw)
        return -1;
    }

    /*-----------------------------------*
     *  Find wanted service. Required.
     *-----------------------------------*/
    hgobj gobj_service = gobj_find_service(iev_dst_service, FALSE);
    if (!gobj_service) {
        log_identity_card_refused(gobj, kw,
            "Identity card refused, dst_service NOT FOUND in this yuno",
            "dst_service", iev_dst_service
        );
        KW_DECREF(kw)
        return -1;
    }

    /*
     *  The credentials are handed to the authentication, which reads them as
     *  strings
     */
    static const struct {
        const char *key;
        const char *refusal;
    } credentials[] = {
        {"jwt",         "Identity card refused, its jwt is not a string"},
        {"username",    "Identity card refused, its username is not a string"},
        {"password",    "Identity card refused, its password is not a string"},
    };
    for(size_t i=0; i<ARRAY_SIZE(credentials); i++) {
        json_t *jn_credential = json_object_get(kw, credentials[i].key);
        if(jn_credential && !json_is_string(jn_credential) && !json_is_null(jn_credential)) {
            log_identity_card_refused(gobj, kw,
                credentials[i].refusal,
                credentials[i].key, "(not a string)"
            );
            KW_DECREF(kw)
            return -1;
        }
    }

    /*-------------------------*
     *  Do authentication
     *-------------------------*/
    /*
     *  The address of the peer is the one of its transport. C_AUTHZ reads it
     *  there, and in the kw when the transport has none: what the peer says
     *  of itself must not get to it (127.0.0.* is a trusted address).
     */
    json_object_del(kw, "peername");
    json_object_del(kw, "sockname");

    /*
     *  If no jwt was supplied in the IDENTITY_CARD message (browser
     *  clients using the BFF/httpOnly-cookie flow send an empty string),
     *  try to extract the access_token from the Cookie header that was
     *  captured during the HTTP Upgrade and stored in "http_cookie".
     *
     *  Cookie string format: "name1=val1; name2=val2; …"
     *  We look for the "access_token" cookie set by the BFF.
     *
     *  The cookie is taken only from an Origin allowed
     *  (cookie_origin_allowed()): else the card is refused, with a
     *  negative ack that says why, and the authentication is not asked.
     */
    BOOL cookie_origin_refused = FALSE;
    const char *jwt_in_card = kw_get_str(gobj, kw, "jwt", NULL, 0);
    if(empty_string(jwt_in_card)) {
        const char *http_cookie = gobj_read_str_attr(gobj, "http_cookie");
        if(!empty_string(http_cookie)) {
            const char *search = "access_token=";
            size_t search_len = strlen(search);
            const char *p = strstr(http_cookie, search);
            /*
             *  Verify we matched the exact cookie name, not a
             *  substring (e.g. "xaccess_token=").  The match must be at
             *  the start of the string or preceded by "; " / " ".
             */
            while(p) {
                if(p == http_cookie || *(p - 1) == ' ' || *(p - 1) == ';') {
                    break;  /* exact cookie name match */
                }
                p = strstr(p + search_len, search);
            }
            if(p) {
                p += search_len;
                const char *end = strpbrk(p, "; ");
                size_t jwt_len = end ? (size_t)(end - p) : strlen(p);
                if(jwt_len > 0 && jwt_len < 8192) {
                    if(!cookie_origin_allowed(gobj)) {
                        gobj_log_warning(gobj, 0,
                            "function",     "%s", __FUNCTION__,
                            "msgset",       "%s", MSGSET_AUTH,
                            "msg",          "%s", "Identity card refused: the Origin of the upgrade is not allowed to use the session cookie",
                            "origin",       "%.128s", gobj_read_str_attr(gobj, "http_origin"),
                            "host",         "%.128s", gobj_read_str_attr(gobj, "http_host"),
                            "allowed_origins", "%j", cookie_allowed_origins(gobj),
                            "service",      "%s", iev_dst_service,
                            "peername",     "%s", peername,
                            "sockname",     "%s", sockname,
                            NULL
                        );
                        cookie_origin_refused = TRUE;
                    } else {
                        char jwt_buf[8192];
                        memcpy(jwt_buf, p, jwt_len);
                        jwt_buf[jwt_len] = '\0';
                        json_object_set_new(kw, "jwt", json_string(jwt_buf));
                    }
                }
            }
        }
    }

    /*
     *  WARNING if not a localhost connection the authentication must be required!
     *  See mt_authenticate of c_authz.c
     */
    json_t *jn_resp;
    if(cookie_origin_refused) {
        jn_resp = json_pack("{s:i, s:s, s:s}",
            "result", -1,
            "comment", "Origin not allowed to use the session cookie",
            "service", iev_dst_service
        );
    } else {
        KW_INCREF(kw)
        jn_resp = gobj_authenticate(gobj_service, kw, gobj);
    }
    json_object_del(kw, "password");    // used: the card is kept and published
    if(kw_get_int(gobj, jn_resp, "result", -1, KW_REQUIRED|KW_CREATE)<0) {
        /*
         *  Don't log a warning here — every code path inside
         *  c_authz.c:mt_authenticate that returns result < 0 already
         *  emits its own gobj_log_warning with the precise reason
         *  ("Invalid token", "JWT expired", ...).  Logging again
         *  here just produced a duplicate ("Authentication
         *  rejected") with less detail, two lines per failed
         *  authentication, which inflates the warning counters
         *  monitors use to detect attacks.
         */

        /*
         *      __RESPONSE__ __MESSAGE__
         */
        KW_INCREF(kw)   // a kw: KW_DECREF()'d by msg_iev_set_back_metadata() and below
        json_t *kw_answer = msg_iev_set_back_metadata(
            gobj,
            kw,
            jn_resp,
            TRUE
        );

        // TODO why don't send a mark in the message, the when transmit is done, drop the connection?
        //      so we avoid create a timer with each ievent_srv (could it be millions)
        send_static_iev(
            gobj,
            EV_IDENTITY_CARD_ACK,
            kw_answer,      // own
            src
        );

        /*
         *  The connection takes no other card (see above): this wait is
         *  its last one. Closed inside the ack, there is nothing to wait
         *  for, and the mark would refuse the card of the next connection
         *  of this channel
         */
        if(gobj_current_state(gobj) != ST_DISCONNECTED) {
            priv->card_refused = TRUE;
            set_timeout(priv->timer, gobj_read_integer_attr(gobj, "timeout_idgot"));
        }

        KW_DECREF(kw)
        return 0; // Don't return -1, don't drop connection, let send negative ack. Drop by timeout.
    }

    /*------------------------*
     *  Gate authenticated
     *------------------------*/
    /*----------------------------------------------*
     *      Save "client data"
     *      Set connection name if name is empty
     *----------------------------------------------*/
    gobj_write_bool_attr(gobj, "authenticated", TRUE);
    gobj_write_str_attr(gobj, "client_yuno_role", iev_src_role);
    gobj_write_str_attr(gobj, "client_yuno_service", iev_src_service);
    priv->client_yuno_anonymous = empty_string(iev_src_yuno);
    if(priv->client_yuno_anonymous) {
        // anonymous yuno name
        char temp[80];
        snprintf(temp, sizeof(temp), "^%s-%s", peername, sockname);
        gobj_write_str_attr(gobj, "client_yuno_name", temp);
    } else {
        gobj_write_str_attr(gobj, "client_yuno_name", iev_src_yuno);
    }

    gobj_write_str_attr(gobj, "this_service", iev_dst_service);
    gobj_write_pointer_attr(gobj, "gobj_service", gobj_service);

    /*----------------------------------------------------------*
     *  Record the services this channel is authorized to reach.
     *  gobj_authenticate() returns services_roles: a dict keyed by every
     *  service the user holds a role in (the primary dst_service plus any
     *  required_services granted by real treedb roles — see append_role in
     *  c_authz.c). Storing the key set lets ac_on_message / ac_mt_stats
     *  authorize a per-message dst_service without trusting the client's
     *  routing stack. The no-treedb path returns {dst_service:[]}, so the
     *  set degrades to the single primary service (unchanged behavior).
     *----------------------------------------------------------*/
    json_t *jn_authorized = json_array();
    json_t *services_roles = kw_get_dict(gobj, jn_resp, "services_roles", NULL, 0);
    if(services_roles) {
        const char *svc_name; json_t *jn_roles;
        json_object_foreach(services_roles, svc_name, jn_roles) {
            json_array_append_new(jn_authorized, json_string(svc_name));
        }
    }
    gobj_write_new_json_attr(gobj, "authorized_services", jn_authorized); // owned

    /*
     *  Superuser (root) bypasses the per-service gate. Computed by c_authz from
     *  the user's real treedb roles (a role with service="*"), never from the
     *  client-supplied routing stack.
     */
    gobj_write_bool_attr(gobj, "is_superuser",
        kw_get_bool(gobj, jn_resp, "superuser", 0, 0)
    );

    // HACK comment next sentence, already set by gobj_authenticate(), 24-Oct-2023
    // gobj_write_str_attr(gobj, "__username__", kw_get_str(jn_resp, "username", "", KW_REQUIRED));

    // json_object_set(kw, "jwt", kw_get_dict_value(jn_resp, "jwt_payload", json_null(), KW_REQUIRED)); // HACK delete original jwt

    json_t *jwt_payload = gobj_read_json_attr(gobj, "jwt_payload");
    json_object_set(kw, "jwt", jwt_payload?jwt_payload:json_null()); // HACK delete original jwt

    /*
     *  The card kept and published is a copy without the binary field of
     *  the frame: kw_deserialize() made a gbuffer of a "__gbuffer___" the
     *  peer wrote, released with the frame. Up to 7.30.15 the card kept its
     *  "gbuffer", a pointer to freed memory, which the controlcenter's list
     *  of agents showed to an operator.
     */
    json_t *identity_card = json_copy(kw);
    json_object_del(identity_card, "gbuffer");
    gobj_write_json_attr(gobj, "identity_card", identity_card);
    priv->takes_subscription_refusals = json_is_true(
        json_object_get(identity_card, "takes_subscription_refusals")
    );

    /*----------------------------------------------*
     *  Change to state SESSION,
     *  send answer and inform.
     *----------------------------------------------*/
    gobj_change_state(gobj, ST_SESSION);

    /*
     *      __RESPONSE__ __MESSAGE__
     */
    if(gobj_has_event(gobj_service, EV_YUNO_STATUS, EVF_PUBLIC_EVENT)) {
        /*
         *  Its yunos may tell this service their status (7.38.0+): a server
         *  that does not say it closes the channel of an event it does not know
         */
        json_object_set_new(jn_resp, "takes_yuno_status", json_true());
    }
    if(gobj_has_event(gobj_service, EV_NODE_ALERTS, EVF_PUBLIC_EVENT)) {
        json_object_set_new(jn_resp, "takes_node_alerts", json_true());  // the same
    }
    if(gobj_has_event(gobj_service, EV_LOG_ERRORS, EVF_PUBLIC_EVENT)) {
        json_object_set_new(jn_resp, "takes_log_errors", json_true());   // the same
    }
    if(gobj_has_event(gobj_service, EV_STORE_KEY_COPY, EVF_PUBLIC_EVENT)) {
        json_object_set_new(jn_resp, "takes_store_key_copies", json_true());     // the same
    }
    KW_INCREF(kw)   // a kw: KW_DECREF()'d by msg_iev_set_back_metadata() and at the end
    json_t *kw_answer = msg_iev_set_back_metadata(
        gobj,
        kw,
        jn_resp,
        TRUE
    );

    send_static_iev(
        gobj,
        EV_IDENTITY_CARD_ACK,
        kw_answer,      // own
        src
    );

    if(gobj_current_state(gobj) != ST_SESSION) {
        /*
         *  Closed inside the ack: nobody is told of a client that is gone
         *  (its close was not told either)
         */
        JSON_DECREF(identity_card)
        KW_DECREF(kw)
        return 0;
    }

    /*-----------------------------------------------------------*
     *  Publish the new client
     *-----------------------------------------------------------*/
    priv->inform_on_close = TRUE;

    json_t *kw_on_open = json_pack("{s:s, s:s, s:s, s:O}",
        "client_yuno_name", gobj_read_str_attr(gobj, "client_yuno_name"),
        "client_yuno_role", gobj_read_str_attr(gobj, "client_yuno_role"),
        "client_yuno_service", gobj_read_str_attr(gobj, "client_yuno_service"),
        "identity_card", identity_card // REQUIRED for controlcenter, agent!!
    );
    kw_set_dict_value(
        gobj,
        kw_on_open,
        "__username__",
        json_string(gobj_read_str_attr(gobj, "__username__"))
    );
    json_t *peer_cert = gobj_read_json_attr(gobj, "peer_cert");
    if(json_size(peer_cert) > 0) {
        json_object_set(kw_on_open, "peer_cert", peer_cert);
    }

    gobj_publish_event(gobj, EV_ON_OPEN, kw_on_open);

    JSON_DECREF(identity_card)
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  remote ask
 *  An identity card in a session: refused, the session keeps its identity.
 *
 *  The services above this gate checked the FIRST card, in the EV_ON_OPEN
 *  it published (the agent registers the yuno, the controlcenter binds the
 *  node to its key), and C_CHANNEL does not pass a second EV_ON_OPEN up (it
 *  takes none in ST_OPENED). Up to 7.30.14 a second card was authenticated
 *  again and replaced the user, the services the channel may reach, the
 *  superuser flag and the identity card the services read later, without
 *  those checks. A client sends one card per connection; a second one is a
 *  client that sent its card again before the ACK of the first arrived, so
 *  the channel is not closed.
 ***************************************************************************/
PRIVATE int ac_identity_card_in_session(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    json_int_t suppressed = 0;
    if(peer_log_allowed(gobj, PEER_LOG_CARD_IN_SESSION, &suppressed)) {
        log_identity_card_refused(gobj, kw,
            "Identity card in a session, refused: the session keeps its identity",
            "username", gobj_read_str_attr(gobj, "__username__")
        );
    }

    /*
     *      __RESPONSE__ __MESSAGE__
     */
    json_t *kw_answer = msg_iev_set_back_metadata(
        gobj,
        kw,     // owned
        json_pack("{s:i, s:s}",
            "result", -1,
            "comment", "Identity card refused: the session has its identity already"
        ),
        TRUE
    );
    return send_static_iev(gobj, EV_IDENTITY_CARD_ACK, kw_answer, src);
}

/***************************************************************************
 *  `src` sends a command or a stats request to the peer: the answer comes
 *  back routed to it by its name. Only a service has a name to route to.
 ***************************************************************************/
PRIVATE void record_asker(hgobj gobj, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(src && gobj_is_service(src)) {
        json_object_set_new(priv->askers, gobj_name(src), json_true());
    }
}

/***************************************************************************
 *  Is this event what the peer sends back to a service of this yuno that
 *  asked it something in this session (record_asker())? The peer has no
 *  role in that service, and needs none to answer it. Not a request nor a
 *  subscription: those are what the peer asks, and is_service_authorized()
 *  decides them.
 ***************************************************************************/
PRIVATE BOOL is_answer_to_asker(
    hgobj gobj,
    const char *msg_type,
    gobj_event_t event,
    hgobj gobj_service
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!gobj_service || event == EV_MT_COMMAND || event == EV_MT_STATS) {
        return FALSE;
    }
    if(strcasecmp(msg_type, "__subscribing__")==0 || strcasecmp(msg_type, "__unsubscribing__")==0) {
        return FALSE;
    }
    return json_object_get(priv->askers, gobj_name(gobj_service))? TRUE : FALSE;
}

/***************************************************************************
 *  Is this channel authorized to reach gobj_service?
 *
 *  Authentication is per-service, but a single identity_card can grant
 *  several services (the primary dst_service plus required_services the user
 *  has roles in). The authorized set was captured from services_roles at
 *  identity_card time (see ac_identity_card). The primary gobj_service is
 *  always allowed; before the identity_card it is NULL, in which case the
 *  caller (a pre-session message) is not subject to this gate.
 ***************************************************************************/
PRIVATE BOOL is_service_authorized(hgobj gobj, hgobj gobj_service)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*
     *  A superuser (root: a role with service="*") reaches any service of the
     *  node, including __yuno__ and sibling services. This is not a cross-service
     *  escalation: root means any realm/service/permission by definition. The
     *  flag is set by c_authz from the user's real treedb roles, so it cannot be
     *  spoofed by the client's routing stack. What a command may actually DO is
     *  still governed by the per-command authz layer (c_authz), not this gate.
     */
    if(gobj_read_bool_attr(gobj, "is_superuser")) {
        return TRUE;
    }

    if(!priv->gobj_service || gobj_service == priv->gobj_service) {
        return TRUE;
    }

    const char *service_name = gobj_name(gobj_service);
    json_t *jn_authorized = gobj_read_json_attr(gobj, "authorized_services"); // not mine
    size_t idx; json_t *jn_svc;
    json_array_foreach(jn_authorized, idx, jn_svc) {
        const char *authorized_name = json_string_value(jn_svc);
        if(!authorized_name) {
            // ac_identity_card fills the list from json_object_foreach keys,
            // always strings: a non-string entry is a broken invariant.
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "authorized_services entry is not a string",
                "idx",          "%d", (int)idx,
                NULL
            );
            continue;
        }
        if(strcasecmp(authorized_name, service_name)==0) {
            return TRUE;
        }
    }
    return FALSE;
}

/***************************************************************************
 *  The permission that guards a subscription to `gobj_service`: the one of
 *  its gclass whose alias is `__subscribe_event__`, so a subscription asks
 *  what a read of the same data asks (C_NODE: `read`), or the global
 *  `__subscribe_event__` when the gclass names none.
 ***************************************************************************/
PRIVATE const char *subscription_permission(hgobj gobj_service)
{
    const char *global_authz = "__subscribe_event__";
    const sdata_desc_t *it = gclass_authz_desc(gobj_gclass(gobj_service));
    while(it && it->name) {
        const char **alias = it->alias;
        while(alias && *alias) {
            if(strcmp(*alias, global_authz)==0) {
                return it->name;
            }
            alias++;
        }
        it++;
    }
    return global_authz;
}

/***************************************************************************
 *  Has the principal of this channel the permission to subscribe events of
 *  `gobj_service`? TRUE when the yuno does not gate the subscriptions.
 ***************************************************************************/
PRIVATE BOOL user_may_subscribe(
    hgobj gobj,
    hgobj gobj_service,
    gobj_event_t event,
    json_t *kw_subs     // not owned
)
{
    hgobj yuno = gobj_yuno();
    BOOL authz_enabled = yuno &&
        gobj_has_attr(yuno, "enable_subscription_authz") &&
        gobj_read_bool_attr(yuno, "enable_subscription_authz");
    if(!authz_enabled) {
        return TRUE;
    }

    const char *username = gobj_read_str_attr(gobj, "__username__");
    json_t *kw_authz = json_pack("{s:s, s:s, s:O}",
        "event", event,
        "__username__", username?username:"",
        "kw", kw_subs
    );
    return gobj_user_has_authz(
        gobj_service, subscription_permission(gobj_service), kw_authz, gobj
    );
}

/***************************************************************************
 *  May the principal of this channel subscribe `event` of `gobj_service`?
 *
 *  Gated opt-in, like the per-command check of command_parser(): it runs
 *  only when the yuno sets `enable_subscription_authz`, and only for an
 *  event its gclass declares EVF_AUTHZ_SUBSCRIBE. This gobj is the external
 *  entry gate, so every subscription arriving here is external and carries
 *  the authenticated `__username__` (set by C_AUTHZ, never by the peer);
 *  an internal gobj_subscribe_event() never comes through here and is never
 *  gated. A refusal is logged here (MSGSET_AUTH) when `log_refusal`: the
 *  caller asks it for the first refusal of the service and event on this
 *  channel, not for a peer that repeats it frame after frame. A WARNING:
 *  the peer asked for what its user may not have (up to 7.30.15 an ERROR).
 *
 *  Up to 7.25.4 the check was commented out (here since v6, and in
 *  gobj_subscribe_event()), so the EV_TREEDB_NODE_* feed of a treedb was
 *  open to any authenticated user, `read` or not.
 ***************************************************************************/
PRIVATE BOOL is_subscription_authorized(
    hgobj gobj,
    hgobj gobj_service,
    gobj_event_t event,
    json_t *kw_subs,    // not owned
    BOOL log_refusal
)
{
    if(!gobj_has_output_event(gobj_service, event, EVF_AUTHZ_SUBSCRIBE)) {
        return TRUE;
    }
    if(user_may_subscribe(gobj, gobj_service, event, kw_subs)) {
        return TRUE;
    }

    if(log_refusal) {
        const char *username = gobj_read_str_attr(gobj, "__username__");
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_AUTH,
            "msg",          "%s", "No permission to subscribe event",
            "service",      "%s", gobj_short_name(gobj_service),
            "event",        "%s", event,
            "permission",   "%s", subscription_permission(gobj_service),
            "username",     "%s", username?username:"",
            NULL
        );
    }
    return FALSE;
}

/***************************************************************************
 *  May the principal of this channel ask the stats `stats` of
 *  `gobj_service`? NULL when it may, else the permission it lacks.
 *
 *  Gated opt-in, like the per-command check of command_parser() and the
 *  subscription check above: it runs only when the yuno sets
 *  `enable_stats_authz`. This gobj is the external entry gate, so every
 *  stats request arriving here is external and is asked with the
 *  authenticated `__username__` (set by C_AUTHZ, never by the peer); an
 *  internal gobj_stats() never comes through here and is never gated.
 *
 *  A read asks the global `__read_stats__`. A reset (`stats` is
 *  "__reset__") asks `__reset_stats__` too: it writes the counters, and
 *  answers them. The checker is asked with the `stats` name and the kw of
 *  the request, what the two permissions declare.
 *
 *  Up to 7.33.0 nothing asked them (two TODO in stats_parser.c): any
 *  session of a service read and RESET its counters, also with
 *  `enable_command_authz` on, which gates the commands only.
 ***************************************************************************/
PRIVATE const char *stats_permission_refused(
    hgobj gobj,
    hgobj gobj_service,
    const char *stats,
    json_t *kw  // not owned
)
{
    hgobj yuno = gobj_yuno();
    BOOL authz_enabled = yuno &&
        gobj_has_attr(yuno, "enable_stats_authz") &&
        gobj_read_bool_attr(yuno, "enable_stats_authz");
    if(!authz_enabled) {
        return NULL;
    }

    const char *permissions[] = {"__read_stats__", "__reset_stats__", NULL};
    if(strcmp(stats, "__reset__")!=0) {
        permissions[1] = NULL;
    }

    const char *username = gobj_read_str_attr(gobj, "__username__");
    for(int i=0; permissions[i]; i++) {
        json_t *kw_authz = json_pack("{s:s, s:s, s:O}",
            "stats", stats,
            "__username__", username?username:"",
            "kw", kw
        );
        if(!gobj_user_has_authz(gobj_service, permissions[i], kw_authz, gobj)) {
            return permissions[i];
        }
    }
    return NULL;
}

/***************************************************************************
 *  Keep, of the `__config__` of a remote (un)subscription, only the keys a
 *  peer may set (peer_subscription_config_keys).
 *
 *  The framework reads three keys of `__config__` in gobj_subscribe_event(),
 *  and each one hands the peer a power over the publisher that it must
 *  never have:
 *    - `__hard_subscription__`: the subscription survives the close of the
 *      channel, so it goes to the NEXT user of this static channel -- who
 *      gets the feed without asking, past the subscription authz;
 *    - `__own_event__`: a failed delivery to this subscription stops the
 *      publish loop, and every subscriber after it misses the event (with
 *      the channel closed, every publish fails with "Not in session");
 *    - `__rename_event_name__`: the event is delivered to this gobj under
 *      another name, one of its own inputs among them.
 *  Up to 7.25.4 the peer's `__config__` went through whole. The keys the
 *  framework owns are dropped, and so is any key not in the list: a key a
 *  publisher reads is added to the list, and documented, on purpose.
 *
 *  A key of the list is kept only with the value of a flag: a boolean, or
 *  an integer. Up to 7.33.0 it was kept with whatever value the peer gave
 *  it, which nobody read as more than a flag and nobody measured
 *  (`max_subscription_size` did not look at `__config__`): a string of
 *  1 MB in `__first_shot__` was stored with each subscription, and two
 *  subscriptions that differ in it are two subscriptions.
 *
 *  `warn`: the subscription logs what it drops; the unsubscription repeats
 *  the same `__config__`, so it filters it the same way, quietly.
 ***************************************************************************/
PRIVATE void filter_peer_subscription_config(
    hgobj gobj,
    json_t *iev_kw,     // not owned
    gobj_event_t event,
    BOOL warn
)
{
    json_t *__config__ = kw_get_dict_value(gobj, iev_kw, "__config__", 0, 0);
    if(!__config__) {
        return;
    }
    if(!json_is_object(__config__)) {
        if(warn) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PROTOCOL,
                "msg",          "%s", "SUBSCRIBING __config__ is not a dict, ignored",
                "event",        "%s", event,
                "username",     "%s", gobj_read_str_attr(gobj, "__username__"),
                NULL
            );
        }
        json_object_del(iev_kw, "__config__");
        return;
    }

    json_t *jn_config = json_object();
    json_t *jn_dropped = json_array();
    const char *key; json_t *jn_value;
    json_object_foreach(__config__, key, jn_value) {
        BOOL allowed = FALSE;
        for(int i=0; peer_subscription_config_keys[i]; i++) {
            if(strcmp(key, peer_subscription_config_keys[i])==0) {
                allowed = TRUE;
                break;
            }
        }
        if(!allowed) {
            json_array_append_new(jn_dropped, json_string(key));
        } else if(!json_is_boolean(jn_value) && !json_is_integer(jn_value)) {
            json_array_append_new(
                jn_dropped,
                json_sprintf("%s (its value is not a boolean)", key)
            );
        } else {
            json_object_set(jn_config, key, jn_value);
        }
    }

    json_int_t suppressed = 0;
    if(warn && json_array_size(jn_dropped) > 0 &&
            peer_log_allowed(gobj, PEER_LOG_CONFIG_KEYS, &suppressed)) {
        char dump[MAX_LOG_DUMP_SIZE];
        peer_json_dump(jn_dropped, dump, sizeof(dump));
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", "SUBSCRIBING __config__ keys a peer may not set, ignored",
            "event",        "%s", event,
            "username",     "%s", gobj_read_str_attr(gobj, "__username__"),
            "keys",         "%s", dump,
            "suppressed",   "%ld", (long)suppressed,
            NULL
        );
    }
    JSON_DECREF(jn_dropped)

    if(json_object_size(jn_config) > 0) {
        json_object_set_new(iev_kw, "__config__", jn_config);
    } else {
        JSON_DECREF(jn_config)
        json_object_del(iev_kw, "__config__");
    }
}

/***************************************************************************
 *  May a log caused by the peer be written now? One of each kind per
 *  PEER_LOG_INTERVAL_MS: a peer that repeats a frame must not write a log
 *  line per frame. `suppressed` returns how many of this kind were not
 *  written since the last one.
 ***************************************************************************/
PRIVATE BOOL peer_log_allowed(
    hgobj gobj,
    peer_log_kind_t kind,
    json_int_t *suppressed
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    peer_log_t *pl = &priv->peer_log[kind];

    if(pl->t_next && !test_msectimer(pl->t_next)) {
        pl->suppressed++;
        return FALSE;
    }
    pl->t_next = start_msectimer(PEER_LOG_INTERVAL_MS);
    *suppressed = pl->suppressed;
    pl->suppressed = 0;
    return TRUE;
}

/***************************************************************************
 *  A json of the peer as a log field: compact, capped to `bfsize`-1 bytes.
 *  Return its whole size.
 ***************************************************************************/
PRIVATE size_t peer_json_dump(json_t *jn, char *bf, size_t bfsize)
{
    /*
     *  json_dumpb() copies the chunks that fit and skips the rest, leaving
     *  what it skipped as it was: the zeros end the string there.
     */
    memset(bf, 0, bfsize);
    return json_dumpb(jn, bf, bfsize-1, JSON_COMPACT|JSON_ENCODE_ANY);
}

/***************************************************************************
 *  A kw of the peer, as peer_json_dump(): what it carries as a credential
 *  is never written to a log -- its jwt, any key named like one
 *  (is_secret_name()) at any depth, and a "name=value" secret inside a
 *  string (the line of a command): a frame carries the parameters of a
 *  command, and no command table is asked here which one is SDF_SECRET.
 *  Up to 7.25.20 the whole kw before the session was written, credentials
 *  with it; up to 7.26.9 the kw of a frame refused IN session too.
 *
 *  Return the size of the KW, as compact json: the `kw_size` of the logs.
 *  It was the size of the masked, capped copy (a kw of 900 KB said
 *  101). One more walk of the kw, linear, as its parse was.
 ***************************************************************************/
PRIVATE size_t peer_kw_dump(json_t *kw, char *bf, size_t bfsize)
{
    /*
     *  Capped BEFORE it is masked: a peer with no session sends up to the
     *  maximum block, and the dump shows bfsize bytes. A string is masked
     *  whole or not shown at all, so no secret is cut in half.
     */
    json_t *kw_shown = json_mask_secrets_capped(kw, 4*bfsize);  // the kernel's rule
    if(!kw_shown) {
        // Error already logged
        return peer_json_dump(json_null(), bf, bfsize);
    }
    peer_json_dump(kw_shown, bf, bfsize);
    JSON_DECREF(kw_shown)
    size_t size = json_dumpb(kw, NULL, 0, JSON_COMPACT|JSON_ENCODE_ANY);
    return size;
}

/***************************************************************************
 *  The close of a login whose open was not published (the connection ended
 *  inside its ACK). C_AUTHZ keeps its session, with the pointer of this
 *  channel, and waits for its EV_ON_CLOSE; nobody else heard of the client.
 *  Without this the session counted for max_sessions for ever, and its
 *  EV_DROP reached the next client of this channel, which is static.
 ***************************************************************************/
PRIVATE void tell_close_to_authz(hgobj gobj)
{
    if(empty_string(gobj_read_str_attr(gobj, "__session_id__"))) {
        return;     // no login
    }
    hgobj gobj_authz = gobj_find_service_by_gclass(C_AUTHZ, FALSE);
    if(!gobj_authz) {
        return;     // the login is of another authenticator
    }
    json_t *dl_subs = gobj_find_subscriptions(gobj, EV_ON_CLOSE, 0, gobj_authz);
    BOOL waiting = json_array_size(dl_subs) > 0;
    JSON_DECREF(dl_subs)
    if(waiting) {
        gobj_send_event(gobj_authz, EV_ON_CLOSE, json_object(), gobj);
    }
}

/***************************************************************************
 *  An identity card refused for what the peer put in it: a warning, the kw
 *  capped, no stack. The channel is dropped after it, so it is written once
 *  per connection. Up to 7.25.20 each one was an error with the whole kw
 *  dumped, and a second error ("event UNKNOWN in not-session state") with
 *  the whole kw again.
 ***************************************************************************/
PRIVATE void log_identity_card_refused(
    hgobj gobj,
    json_t *kw,     // not owned
    const char *msg,
    const char *key,    // the field of the card that is refused
    const char *value
)
{
    char dump[MAX_LOG_DUMP_SIZE];
    size_t size = peer_kw_dump(kw, dump, sizeof(dump));
    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PROTOCOL,
        "msg",          "%s", msg,
        "my_role",      "%s", gobj_yuno_role(),
        "my_yuno",      "%s", gobj_yuno_name(),
        key,            "%s", value,
        "peername",     "%s", gobj_has_bottom_attr(gobj, "peername")?gobj_read_str_attr(gobj, "peername"):"",
        "sockname",     "%s", gobj_has_bottom_attr(gobj, "sockname")?gobj_read_str_attr(gobj, "sockname"):"",
        "kw",           "%s", dump,
        "kw_size",      "%lu", (unsigned long)size,
        NULL
    );
}

/***************************************************************************
 *  The length of the host of "host[:port]" (an IPv6 literal with its
 *  brackets), or 0 when what follows the host is not a port, or nothing
 ***************************************************************************/
PRIVATE size_t host_length(const char *hostport)
{
    size_t len;
    if(*hostport == '[') {
        const char *end = strchr(hostport, ']');
        if(!end) {
            return 0;
        }
        len = (size_t)(end - hostport) + 1;
    } else {
        len = strcspn(hostport, ":");
    }
    const char *port = hostport + len;
    if(*port) {
        if(*port != ':') {
            return 0;
        }
        port++;
        if(!*port || strspn(port, "0123456789") != strlen(port)) {
            return 0;
        }
    }
    return len;
}

/***************************************************************************
 *  The origins that may use the cookie: the list of this gate, or, when it
 *  is empty, the one of the yuno (a gate is no service, so no global
 *  setting reaches it, and its tree is often compiled into the yuno).
 *  Not owned.
 ***************************************************************************/
PRIVATE json_t *cookie_allowed_origins(hgobj gobj)
{
    json_t *allowed_origins = gobj_read_json_attr(gobj, "allowed_origins");
    if(json_array_size(allowed_origins) == 0) {
        hgobj yuno = gobj_yuno();
        if(yuno && gobj_has_attr(yuno, "allowed_origins")) {
            allowed_origins = gobj_read_json_attr(yuno, "allowed_origins");
        }
    }
    return allowed_origins;
}

/***************************************************************************
 *  May the page that opened this websocket use the cookie of its upgrade?
 *  The cookie is an ambient credential: the browser sends it whatever page
 *  opens the websocket, an upgrade has no CORS preflight, and
 *  SameSite=Strict says same SITE, not same origin, so a page of a sibling
 *  subdomain would open a session as its visitor.
 *    - A list of origins (cookie_allowed_origins()): the Origin must be
 *      exactly one of them, as in C_AUTH_BFF (request_origin_allowed()).
 *    - No list: the gate serves its own host only, and the Origin must be
 *      "https://" and the host of the Host of the upgrade, or "http://" and
 *      it on a connection known not to be TLS (behind a proxy that ends TLS
 *      the gate cannot tell the scheme of the browser: set the list).
 *      WIDER than the BFF's rule, which compares the whole Host: here the
 *      PORT is not compared, because the SPA and its gate are two ports of
 *      one host name and a cookie is not scoped by port. So a page served
 *      from another port of this host name can use the cookie; the list
 *      pins scheme, host and port.
 *  A missing Origin, "null" (listed or not), two Origin lines (joined by
 *  the parser) or a Host that is a list is not allowed. The caller logs
 *  the refusal.
 ***************************************************************************/
PRIVATE BOOL cookie_origin_allowed(hgobj gobj)
{
    const char *origin = gobj_read_str_attr(gobj, "http_origin");
    const char *host = gobj_read_str_attr(gobj, "http_host");
    json_t *allowed_origins = cookie_allowed_origins(gobj);

    if(empty_string(origin) || strcmp(origin, "null") == 0) {
        return FALSE;
    }

    if(json_array_size(allowed_origins) > 0) {
        size_t idx;
        json_t *jn_allowed;
        json_array_foreach(allowed_origins, idx, jn_allowed) {
            const char *allowed = json_string_value(jn_allowed);
            if(!empty_string(allowed) && strcmp(origin, allowed) == 0) {
                return TRUE;
            }
        }
        return FALSE;
    }

    BOOL plain = gobj_has_bottom_attr(gobj, "use_ssl") &&
        !gobj_read_bool_attr(gobj, "use_ssl");
    const char *rest = NULL;
    if(strncmp(origin, "https://", 8) == 0) {
        rest = origin + 8;
    } else if(plain && strncmp(origin, "http://", 7) == 0) {
        rest = origin + 7;
    }
    if(!rest || empty_string(host) || strpbrk(host, ", \t")) {
        return FALSE;
    }
    size_t origin_host_len = host_length(rest);
    size_t host_len = host_length(host);
    if(origin_host_len == 0 || origin_host_len != host_len) {
        return FALSE;
    }
    return strncasecmp(rest, host, host_len) == 0? TRUE : FALSE;
}

/***************************************************************************
 *  Is it a name of the local host, with a port or not?
 ***************************************************************************/
PRIVATE BOOL is_loopback_host(const char *hostport)
{
    size_t len = host_length(hostport);
    if(len == 9 && strncasecmp(hostport, "localhost", len) == 0) {
        return TRUE;
    }
    if(len == 5 && strncmp(hostport, "[::1]", len) == 0) {
        return TRUE;
    }
    const char *net = "127.0.0.";
    size_t net_len = strlen(net);
    return len > net_len && strncmp(hostport, net, net_len) == 0 &&
        strspn(hostport + net_len, "0123456789") == len - net_len;
}

/***************************************************************************
 *  Was this websocket opened by a web page that cannot log in by its address
 *  (attr foreign_page, read by C_AUTHZ)?
 *    - No Origin, or one with no scheme (a C_WEBSOCKET client sends its
 *      sockname): not a browser, which always sends "scheme://host" or
 *      "null".
 *    - A list of origins (cookie_allowed_origins()): the Origin must be one.
 *    - No list: only a page of this same machine. That the Origin is the
 *      host of the Host is not enough here: a page whose own name resolves
 *      to 127.0.0.1 the second time it is asked (DNS rebinding) has both.
 ***************************************************************************/
PRIVATE BOOL opened_by_foreign_page(hgobj gobj)
{
    const char *origin = gobj_read_str_attr(gobj, "http_origin");
    if(empty_string(origin) || (!strstr(origin, "://") && strcmp(origin, "null") != 0)) {
        return FALSE;
    }
    if(!cookie_origin_allowed(gobj)) {
        return TRUE;
    }
    if(json_array_size(cookie_allowed_origins(gobj)) > 0) {
        return FALSE;
    }
    return is_loopback_host(gobj_read_str_attr(gobj, "http_host"))? FALSE : TRUE;
}

/***************************************************************************
 *  The subscriptions of this channel to `event` of `gobj_service` that were
 *  refused (authz, size, cap): the peer still holds them, and its
 *  withdrawal of one is not an error. `add` is +1 or -1; return the count
 *  before it.
 ***************************************************************************/
PRIVATE json_int_t count_refused_subscription(
    hgobj gobj,
    hgobj gobj_service,
    gobj_event_t event,
    int add
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char key[NAME_MAX];
    snprintf(key, sizeof(key), "%s`%s", gobj_name(gobj_service), event);
    json_int_t refused = json_integer_value(
        json_object_get(priv->refused_subscriptions, key)
    );
    if(refused + add > 0) {
        json_object_set_new(
            priv->refused_subscriptions, key, json_integer(refused + add)
        );
    } else {
        json_object_del(priv->refused_subscriptions, key);
    }
    return refused;
}

/***************************************************************************
 *  The cause to tell of a subscription to an event that `gobj_service` does
 *  not publish as public. A user with no permission is told that, the same
 *  as of an event that is public: it does not learn which ones are.
 ***************************************************************************/
PRIVATE const char *cause_of_not_public(
    hgobj gobj,
    hgobj gobj_service,
    json_t *iev_kw,         // not owned
    gobj_event_t event
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->takes_subscription_refusals) {
        return "not_public";    // nobody is told
    }
    json_t *kw_subs = peer_subscription_kw(gobj, iev_kw, event, FALSE);
    if(!kw_subs) {
        return "max_subscription_size";     // its filter is not sent back
    }
    BOOL may = user_may_subscribe(gobj, gobj_service, event, kw_subs);
    KW_DECREF(kw_subs)
    return may? "not_public" : "authz";
}

/***************************************************************************
 *  Tell the peer that its subscription is refused, and why (see
 *  EV_SUBSCRIPTION_REFUSED in msg_ievent.h): a subscription has no other
 *  answer, and up to 7.44.5 the peer never knew that its events would not
 *  come. An older client closes the channel of an event it does not know,
 *  so only one that says it takes it is told. `service` is the name the
 *  peer asked, for the peer to know which subscription it was: if this yuno
 *  has no service of that name, it is the main service that refused it.
 ***************************************************************************/
PRIVATE void tell_refused_subscription(
    hgobj gobj,
    json_t *iev_kw,         // not owned
    json_t *jn_ievent_id,   // not owned, the routing of the frame
    gobj_event_t event,
    const char *cause,
    hgobj src
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->takes_subscription_refusals) {
        return;
    }

    json_t *jn_filter = NULL;
    if(strcmp(cause, "max_subscription_size")!=0) {
        jn_filter = json_object_get(iev_kw, "__filter__");
    }
    const char *service = kw_get_str(gobj, jn_ievent_id, "dst_service", "", 0);
    json_t *kw_refused = json_pack("{s:s, s:s, s:s, s:O?}",
        "event", event,
        "service", empty_string(service)? gobj_name(priv->gobj_service): service,
        "cause", cause,
        "filter", jn_filter
    );

    json_t *kw_request = json_object();
    msg_iev_push_stack(
        gobj,
        kw_request,     // not owned
        IEVENT_STACK_ID,
        json_deep_copy(jn_ievent_id)    // owned
    );
    kw_refused = msg_iev_set_back_metadata(
        gobj,
        kw_request,     // owned
        kw_refused,     // like owned, is returned
        TRUE            // reverse_dst
    );
    msg_iev_set_msg_type(gobj, kw_refused, "__message__");
    send_static_iev(gobj, EV_SUBSCRIPTION_REFUSED, kw_refused, src);
}

/***************************************************************************
 *  The kw of a subscription, built from the (un)subscription a peer sent:
 *  its `__filter__`, and of its `__config__` and `__global__` only the keys
 *  a peer may set. The rest is dropped:
 *    - `__local__`: the keys removed from each event before it is sent.
 *      The one `__local__` of a remote subscription is the reference to
 *      this channel, set by the caller.
 *    - of `__global__`, the keys of the framework (a leading `_`: the
 *      routing `__md_iev__`, the `__md_yuno__` and `__service__` read when
 *      the event is sent back...) and `gbuffer`, the binary field of every
 *      kw (gobj_start_up()): an integer this gate would take for a pointer
 *      when it serializes the event. A key of the peer's own comes back to
 *      the peer in every event of the subscription, and to nobody else
 *      (gobj_publish_event() gives such a subscription a kw of its own).
 *    - any other key of the frame (`__md_iev__` is the routing of the
 *      frame, read by the caller).
 *  Up to 7.25.4 only `__config__` was filtered, and the publish shared ONE
 *  kw with every subscriber: a peer's `__global__` forged, and its
 *  `__local__` stripped, the event of every subscriber after it.
 *
 *  `warn`: the subscription logs what it drops (rate-limited); the
 *  unsubscription repeats the same frame, and is filtered the same way,
 *  quietly.
 *
 *  Return NULL when the `__config__`, the `__filter__` or the `__global__`
 *  is bigger than `max_subscription_size` (logged when `warn`,
 *  rate-limited). The `__config__` is measured as it is stored, after its
 *  filter: today one flag, so this is the cap of whatever key is added to
 *  peer_subscription_config_keys.
 ***************************************************************************/
PRIVATE json_t *peer_subscription_kw(
    hgobj gobj,
    json_t *iev_kw,     // not owned
    gobj_event_t event,
    BOOL warn
)
{
    filter_peer_subscription_config(gobj, iev_kw, event, warn);

    json_t *kw_subs = json_object();
    json_t *jn_dropped = json_array();

    const char *key; json_t *jn_value;
    json_object_foreach(iev_kw, key, jn_value) {
        if(strcmp(key, "__config__")==0 || strcmp(key, "__filter__")==0) {
            json_object_set(kw_subs, key, jn_value);

        } else if(strcmp(key, "__global__")==0) {
            if(!json_is_object(jn_value)) {
                if(!json_is_null(jn_value)) {
                    json_array_append_new(jn_dropped, json_string(key));
                }
                continue;
            }
            json_t *jn_global = json_object();
            const char *gkey; json_t *jn_gvalue;
            json_object_foreach(jn_value, gkey, jn_gvalue) {
                if(gkey[0] == '_' || strcmp(gkey, "gbuffer")==0) {
                    json_array_append_new(
                        jn_dropped, json_sprintf("__global__`%s", gkey)
                    );
                } else {
                    json_object_set(jn_global, gkey, jn_gvalue);
                }
            }
            if(json_object_size(jn_global) > 0) {
                json_object_set_new(kw_subs, "__global__", jn_global);
            } else {
                JSON_DECREF(jn_global)
            }

        } else if(strcmp(key, "__md_iev__")==0) {
            // The routing of the frame, the caller reads it

        } else {
            json_array_append_new(jn_dropped, json_string(key));
        }
    }

    json_int_t suppressed = 0;
    if(warn && json_array_size(jn_dropped) > 0 &&
            peer_log_allowed(gobj, PEER_LOG_SUBSCRIPTION_KEYS, &suppressed)) {
        char dump[MAX_LOG_DUMP_SIZE];
        peer_json_dump(jn_dropped, dump, sizeof(dump));
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", "SUBSCRIBING keys a peer may not set, ignored",
            "event",        "%s", event,
            "username",     "%s", gobj_read_str_attr(gobj, "__username__"),
            "keys",         "%s", dump,
            "suppressed",   "%ld", (long)suppressed,
            NULL
        );
    }
    JSON_DECREF(jn_dropped)

    json_int_t max_size = gobj_read_integer_attr(gobj, "max_subscription_size");
    if(max_size > 0) {
        const char *fields[] = {"__config__", "__filter__", "__global__", 0};
        for(int i=0; fields[i]; i++) {
            json_t *jn_field = json_object_get(kw_subs, fields[i]);
            if(!jn_field) {
                continue;
            }
            size_t size = json_dumpb(jn_field, NULL, 0, JSON_COMPACT|JSON_ENCODE_ANY);
            if(size <= (size_t)max_size) {
                continue;
            }
            if(warn && peer_log_allowed(gobj, PEER_LOG_OVERSIZE, &suppressed)) {
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_PROTOCOL,
                    "msg",          "%s", "SUBSCRIBING refused, bigger than max_subscription_size",
                    "event",        "%s", event,
                    "username",     "%s", gobj_read_str_attr(gobj, "__username__"),
                    "field",        "%s", fields[i],
                    "size",         "%lu", (unsigned long)size,
                    "max_subscription_size", "%ld", (long)max_size,
                    "suppressed",   "%ld", (long)suppressed,
                    NULL
                );
            }
            KW_DECREF(kw_subs)
            return NULL;
        }
    }

    return kw_subs;
}

/***************************************************************************
 *  The routing of a frame of the peer: the top record of the ievent stack
 *  in its `__md_iev__`, NULL (not logged) when it is missing or malformed.
 *  Read with plain json calls: the kw_get_*() readers log an error with a
 *  stack and a dump of the kw for a value of the wrong type, and the value
 *  is the peer's.
 *
 *  Well formed: `__md_iev__` a dict, its `__msg_type__` a string if any,
 *  its stack a list whose first item is a dict with `src_yuno`, `src_role`
 *  and `src_service` strings (msg_iev_set_back_metadata() reverses them),
 *  and `dst_yuno`, `dst_role`, `dst_service` strings if present.
 ***************************************************************************/
PRIVATE json_t *peer_frame_routing(json_t *iev_kw)
{
    json_t *md_iev = json_object_get(iev_kw, "__md_iev__");
    if(!json_is_object(md_iev)) {
        return NULL;
    }
    json_t *jn_msg_type = json_object_get(md_iev, "__msg_type__");
    if(jn_msg_type && !json_is_string(jn_msg_type)) {
        return NULL;
    }
    json_t *jn_ievent_id = json_array_get(json_object_get(md_iev, IEVENT_STACK_ID), 0);
    if(!json_is_object(jn_ievent_id)) {
        return NULL;
    }

    const char *required[] = {"src_yuno", "src_role", "src_service", 0};
    for(int i=0; required[i]; i++) {
        if(!json_is_string(json_object_get(jn_ievent_id, required[i]))) {
            return NULL;
        }
    }
    const char *optional[] = {"dst_yuno", "dst_role", "dst_service", 0};
    for(int i=0; optional[i]; i++) {
        json_t *jn = json_object_get(jn_ievent_id, optional[i]);
        if(jn && !json_is_string(jn)) {
            return NULL;
        }
    }
    return jn_ievent_id;
}

/***************************************************************************
 *  The name a command or stats request of the peer asks: the string `stack`
 *  at the top of the kw (v6), or `key` of the top record of the `stack` of
 *  its `__md_iev__` (v7). NULL, not logged, when there is none: read with
 *  plain json calls, for the reason of peer_frame_routing().
 ***************************************************************************/
PRIVATE const char *peer_request_name(json_t *kw, const char *stack, const char *key)
{
    json_t *jn_v6 = json_object_get(kw, stack);
    if(json_is_string(jn_v6)) {
        return json_string_value(jn_v6);
    }
    json_t *md_iev = json_object_get(kw, "__md_iev__");
    json_t *jn_record = json_array_get(json_object_get(md_iev, stack), 0);
    return json_string_value(json_object_get(jn_record, key));
}

/***************************************************************************
 *  A command or stats request of the peer that names nothing: answered
 *  with an error, the channel stays, and logged at most once per
 *  PEER_LOG_INTERVAL_MS, capped. Up to 7.25.4 each one logged errors with a
 *  stack and the whole kw (a verbose lookup and a KW_REQUIRED read of the
 *  missing record), and ran the command "".
 ***************************************************************************/
PRIVATE int answer_bad_request(
    hgobj gobj,
    gobj_event_t answer_event,
    json_t *kw,     // owned
    hgobj src
)
{
    json_int_t suppressed = 0;
    if(peer_log_allowed(gobj, PEER_LOG_BAD_REQUEST, &suppressed)) {
        char dump[MAX_LOG_DUMP_SIZE];
        size_t size = peer_kw_dump(kw, dump, sizeof(dump));
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", "Request without the command or stats it asks, refused",
            "event",        "%s", answer_event,
            "username",     "%s", gobj_read_str_attr(gobj, "__username__"),
            "kw",           "%s", dump,
            "kw_size",      "%lu", (unsigned long)size,
            "suppressed",   "%ld", (long)suppressed,
            NULL
        );
    }
    json_t *kw_response = build_command_response(
        gobj,
        -1,     // result
        json_sprintf("%s: request without the command or stats it asks", gobj_yuno_role_plus_name()),
        0,      // jn_schema
        0       // jn_data
    );
    kw_response = msg_iev_set_back_metadata(
        gobj,
        kw,             // owned, kw request, used to extract ONLY __md_iev__
        kw_response,    // like owned, is returned!
        TRUE            // reverse_dst
    );
    return send_static_iev(gobj, answer_event, kw_response, src);
}

/***************************************************************************
 *  The back-metadata of a peer's subscription: what this gate adds to its
 *  `__global__` so that every event of the subscription finds its way back
 *  to the peer (mt_inject_event() takes it as the routing of a response).
 *  It is built from `jn_ievent_id`, the TOP record of the frame's ievent
 *  stack -- the hop of this peer, already stamped by the gate -- reversed,
 *  and from nothing else of the frame's `__md_iev__`: no other key, no
 *  deeper hop. C_IEVENT_CLI (C and JS) sends one record and `__msg_type__`,
 *  which mt_inject_event() writes again anyway.
 *
 *  Up to 7.25.4 the frame's whole `__md_iev__` was copied, keys chosen by
 *  the peer included, and nothing was measured: a peer stored as much as a
 *  frame holds in each subscription, and got it back with every event.
 *
 *  Return the back-metadata ({__md_iev__, __md_yuno__}), yours, or NULL
 *  when its `__md_iev__` is bigger than `max_subscription_size` (logged,
 *  rate-limited): the record still carries strings of the peer.
 ***************************************************************************/
PRIVATE json_t *peer_subscription_routing(
    hgobj gobj,
    json_t *jn_ievent_id,   // not owned
    gobj_event_t event
)
{
    json_t *kw_request = json_object();
    msg_iev_push_stack(
        gobj,
        kw_request,     // not owned
        IEVENT_STACK_ID,
        json_deep_copy(jn_ievent_id)    // owned
    );
    json_t *kw_back = msg_iev_set_back_metadata(
        gobj,
        kw_request,     // owned
        0,
        TRUE            // reverse_dst
    );

    json_int_t max_size = gobj_read_integer_attr(gobj, "max_subscription_size");
    if(max_size > 0) {
        size_t size = json_dumpb(
            json_object_get(kw_back, "__md_iev__"), NULL, 0, JSON_COMPACT
        );
        if(size > (size_t)max_size) {
            json_int_t suppressed = 0;
            if(peer_log_allowed(gobj, PEER_LOG_ROUTING_OVERSIZE, &suppressed)) {
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_PROTOCOL,
                    "msg",          "%s", "SUBSCRIBING refused, its routing is bigger than max_subscription_size",
                    "event",        "%s", event,
                    "username",     "%s", gobj_read_str_attr(gobj, "__username__"),
                    "size",         "%lu", (unsigned long)size,
                    "max_subscription_size", "%ld", (long)max_size,
                    "suppressed",   "%ld", (long)suppressed,
                    NULL
                );
            }
            JSON_DECREF(kw_back)
            return NULL;
        }
    }

    return kw_back;
}

/***************************************************************************
 *  The subscriptions of this channel to `event` of `gobj_service` that a
 *  new one, `kw_subs`, would override: the ones gobj_subscribe_event()
 *  matches (an absent `__filter__`, `__global__`... matches any). Return
 *  them, yours; `identical` is TRUE when one of them IS `kw_subs`.
 *
 *  Only this channel's own subscriptions are scanned (at most
 *  `max_subscriptions`), not every subscription of the publisher.
 ***************************************************************************/
PRIVATE json_t *find_peer_repeated_subscriptions(
    hgobj gobj,
    hgobj gobj_service,
    gobj_event_t event,
    json_t *kw_subs,    // not owned
    BOOL *identical
)
{
    const char *fields[] = {"__config__", "__global__", "__local__", "__filter__", 0};

    *identical = FALSE;
    json_t *dl_subs = gobj_find_subscribings(gobj, event, kw_incref(kw_subs), gobj_service);

    size_t idx; json_t *subs;
    json_array_foreach(dl_subs, idx, subs) {
        BOOL same = TRUE;
        for(int i=0; fields[i] && same; i++) {
            json_t *jn_stored = json_object_get(subs, fields[i]);
            json_t *jn_new = json_object_get(kw_subs, fields[i]);
            if(json_size(jn_stored) == 0 && json_size(jn_new) == 0) {
                continue;   // an empty one is not stored (_create_subscription())
            }
            if(!json_equal(jn_stored, jn_new)) {
                same = FALSE;
            }
        }
        if(same) {
            *identical = TRUE;
            break;
        }
    }
    return dl_subs;
}

/***************************************************************************
 *  Has the peer room on this channel for one more subscription
 *  (`max_subscriptions`)? The caller has already taken out any
 *  subscription the new one overrides, so it takes no room. The refusal
 *  is logged on the transition: the first one, and not again until the
 *  peer is under the cap again.
 ***************************************************************************/
PRIVATE BOOL peer_has_subscription_room(
    hgobj gobj,
    gobj_event_t event
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_int_t max_subscriptions = gobj_read_integer_attr(gobj, "max_subscriptions");
    if(max_subscriptions <= 0) {
        return TRUE;
    }

    json_t *kw2match = json_object();
    kw_set_subdict_value(
        gobj,
        kw2match,
        "__local__", "__subscription_reference__",
        json_integer((json_int_t)(uintptr_t)gobj)
    );
    json_t *dl_s = gobj_find_subscribings(gobj, 0, kw2match, 0);
    json_int_t held = (json_int_t)json_array_size(dl_s);
    JSON_DECREF(dl_s)
    if(held < max_subscriptions) {
        priv->subscriptions_capped = FALSE;
        return TRUE;
    }

    if(!priv->subscriptions_capped) {
        priv->subscriptions_capped = TRUE;
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", "SUBSCRIBING refused, the peer holds max_subscriptions",
            "event",        "%s", event,
            "username",     "%s", gobj_read_str_attr(gobj, "__username__"),
            "max_subscriptions", "%ld", (long)max_subscriptions,
            NULL
        );
    }
    return FALSE;
}

/***************************************************************************
 *  The subscriptions of this channel that an unsubscription of the peer
 *  withdraws: `event` of `gobj_service` with its `__config__` and
 *  `__filter__`, and the `__global__` the PEER sent. The stored
 *  `__global__` carries the back-metadata this gate adds to it
 *  (`__md_iev__`, `__md_yuno__`, keys a peer may not set), which the peer
 *  never repeats: up to 7.25.4 it was compared whole, and a subscription
 *  with a `__global__` could not be withdrawn until the channel closed.
 *
 *  And only those of the service of the peer that asks it: two views of one
 *  page have the same subscription, each one its own. Up to 7.34.57 the
 *  first one that closed took both, and the other got no more events.
 ***************************************************************************/
PRIVATE json_t *find_peer_subscriptions(
    hgobj gobj,
    hgobj gobj_service,
    gobj_event_t event,
    json_t *kw_subs,        // not owned
    json_t *jn_ievent_id    // not owned, the routing of the frame
)
{
    json_t *kw_find = json_object();
    json_t *jn_config = json_object_get(kw_subs, "__config__");
    if(jn_config) {
        json_object_set(kw_find, "__config__", jn_config);
    }
    json_t *jn_filter = json_object_get(kw_subs, "__filter__");
    if(jn_filter) {
        json_object_set(kw_find, "__filter__", jn_filter);
    }
    json_t *dl_subs = gobj_find_subscriptions(gobj_service, event, kw_find, gobj);

    json_t *peer_global = json_object_get(kw_subs, "__global__");
    json_t *jn_empty = json_object();
    if(!peer_global) {
        peer_global = jn_empty;
    }

    json_t *jn_peer_service = json_object_get(jn_ievent_id, "src_service");

    json_t *dl_matched = json_array();
    size_t idx; json_t *subs;
    json_array_foreach(dl_subs, idx, subs) {
        json_t *stored_global = kw_get_dict(gobj, subs, "__global__", 0, 0);
        json_t *jn_back = msg_iev_get_stack(gobj, stored_global, IEVENT_STACK_ID, FALSE);
        if(!json_equal(json_object_get(jn_back, "dst_service"), jn_peer_service)) {
            continue;   // the events of this one go to another service of the peer
        }
        json_t *stored_peer_global = json_object();
        const char *key; json_t *jn_value;
        json_object_foreach(stored_global, key, jn_value) {
            if(key[0] != '_') {
                json_object_set(stored_peer_global, key, jn_value);
            }
        }
        if(json_equal(stored_peer_global, peer_global)) {
            json_array_append(dl_matched, subs);
        }
        JSON_DECREF(stored_peer_global)
    }

    JSON_DECREF(jn_empty)
    JSON_DECREF(dl_subs)
    return dl_matched;
}

/***************************************************************************
 *  The events a transport publishes on its own (C_IOGATE, C_CHANNEL, this
 *  session): a channel that opens, closes, identifies itself or receives.
 *  Compared by pointer, events are interned. EV_ON_COMMAND is not one of
 *  them: no transport emits it and the agent takes it as an answer.
 ***************************************************************************/
PRIVATE BOOL is_transport_event(gobj_event_t event)
{
    return (event == EV_ON_OPEN ||
        event == EV_ON_CLOSE ||
        event == EV_ON_MESSAGE ||
        event == EV_ON_IEV_MESSAGE ||
        event == EV_ON_ID ||
        event == EV_ON_ID_NAK)? TRUE:FALSE;
}

/***************************************************************************
 *  The events a treedb publishes (C_NODE) when one of its nodes changes.
 *  Who has them as actions subscribed to its own treedb and takes them as
 *  the truth of the store (a yuno's main gclass turns them into the
 *  administration of its users). A remote subscription to them arrives at
 *  the CLIENT (C_IEVENT_CLI), never here.
 ***************************************************************************/
PRIVATE BOOL is_treedb_event(gobj_event_t event)
{
    return (event == EV_TREEDB_NODE_CREATED ||
        event == EV_TREEDB_NODE_UPDATED ||
        event == EV_TREEDB_NODE_DELETED ||
        event == EV_TREEDB_NODE_LINKED ||
        event == EV_TREEDB_NODE_UNLINKED)? TRUE:FALSE;
}

/***************************************************************************
 *  How many json values the text of a frame holds, without parsing it:
 *  what its parse will allocate (see `max_frame_values`). The counting
 *  stops, and returns what it has, as soon as it is above `max_values`
 *  (0: count them all).
 *
 *  A value is the root, the first thing in a container that is not empty,
 *  or what follows a comma; the commas, brackets and braces inside a string
 *  are text. For a well formed json that is exactly its values (the keys of
 *  a dict are not values), and for any other text a number that the parser
 *  does not exceed before it refuses it: it makes no value without one of
 *  those marks.
 *
 *  A string is skipped from quote to quote with memchr(), so the megabytes
 *  of a `content64` cost a scan of memory; a quote after an odd number of
 *  backslashes is inside the string.
 ***************************************************************************/
PRIVATE size_t count_frame_values(const char *bf, size_t len, size_t max_values)
{
    const char *p = bf;
    const char *end = bf + len;
    size_t values = 1;      // the root
    BOOL opened = FALSE;    // a container was opened and nothing of it seen yet

    while(p < end) {
        char c = *p++;
        switch(c) {
            case ' ':
            case '\t':
            case '\n':
            case '\r':
                break;

            case '[':
            case '{':
                if(opened) {
                    values++;
                }
                opened = TRUE;
                break;

            case ']':
            case '}':
                opened = FALSE;
                break;

            case ',':
                values++;
                opened = FALSE;
                break;

            case '"':
                if(opened) {
                    values++;
                    opened = FALSE;
                }
                while(p < end) {
                    const char *quote = memchr(p, '"', (size_t)(end - p));
                    if(!quote) {
                        p = end;
                        break;
                    }
                    const char *backslash = quote;
                    while(backslash > p && backslash[-1] == '\\') {
                        backslash--;
                    }
                    p = quote + 1;
                    if(((quote - backslash) & 1) == 0) {
                        break;
                    }
                }
                break;

            default:
                if(opened) {
                    values++;
                    opened = FALSE;
                }
                break;
        }
        if(max_values && values > max_values) {
            break;
        }
    }
    return values;
}

/***************************************************************************
 *  Reject a per-message ievent that cannot be routed (unauthorized service,
 *  or service not found) WITHOUT leaving the channel in a zombie state.
 *
 *  The socket read is only re-armed by c_tcp when the EV_RX_DATA publish
 *  chain returns 0 (see c_tcp.c: "If it's in idle then re-arm", gated on
 *  ret==0). A bare `return -1` here both skips the answer AND leaves the read
 *  un-rearmed: the channel stays connected but deaf, and the peer waits
 *  forever. So we never return -1 silently:
 *    - command / stats have a natural answer channel: reply with a negative
 *      EV_MT_*_ANSWER and return 0 (channel stays alive, read re-arms).
 *    - an EV_MT_*_ANSWER is itself an answer: nobody waits for more. The
 *      frame is dropped and the channel stays. Up to 7.34.55 it was closed,
 *      and a late answer cut the link of a whole node.
 *    - subscribe / unsubscribe / inject have no answer: drop() the channel so
 *      the peer sees a clean disconnect (the read is intentionally not
 *      re-armed because drop() is closing it).
 *  Consumes iev_kw and kw.
 ***************************************************************************/
PRIVATE int reject_unrouted_iev(
    hgobj gobj,
    gobj_event_t iev_event,
    json_t *iev_kw,     // owned
    json_t *kw,         // owned
    const char *comment,
    hgobj src
)
{
    gobj_event_t answer_event = 0;
    if(iev_event == EV_MT_COMMAND) {
        answer_event = EV_MT_COMMAND_ANSWER;
    } else if(iev_event == EV_MT_STATS) {
        answer_event = EV_MT_STATS_ANSWER;
    }

    if(answer_event) {
        json_t *kw_response = build_command_response(
            gobj,
            -1,                             // result
            json_sprintf("%s", comment),    // jn_comment
            0,                              // jn_schema
            0                               // jn_data
        );
        kw_response = msg_iev_set_back_metadata(
            gobj,
            iev_kw,         // owned, consumed (only __md_iev__ is used)
            kw_response,    // like owned, is returned
            TRUE            // reverse_dst
        );
        send_static_iev(gobj, answer_event, kw_response, src);
        KW_DECREF(kw)
        return 0;   // channel stays alive: c_tcp re-arms the read only on ret==0
    }

    if(iev_event == EV_MT_COMMAND_ANSWER || iev_event == EV_MT_STATS_ANSWER) {
        KW_DECREF(iev_kw)
        KW_DECREF(kw)
        return 0;   // the frame dropped, the channel stays
    }

    /*
     *  No natural answer channel (subscribe/unsubscribe/inject): close the
     *  channel so the peer sees a clean disconnect instead of a silent stall.
     */
    drop(gobj);
    KW_DECREF(iev_kw)
    KW_DECREF(kw)
    return -1;
}

/***************************************************************************
 *
TODO now the tube is C_IEVENT_SRV -> C_CHANNEL -> C_WEBSOCKET -> C_TCP
     Wouldn't be more logical to be channel->ievent_srv?
     Review too EV_ON_ID,EV_ON_ID_NAK when refactoring authz

 ***************************************************************************/
PRIVATE int ac_on_message(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    gbuffer_t *gbuf = (gbuffer_t *)(uintptr_t)kw_get_int(gobj, kw, "gbuffer", 0, FALSE);
    if(!gbuf) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "gbuffer NULL, expected gbuf with inter-event",
            "peername",     "%s", gobj_has_bottom_attr(gobj, "peername")?gobj_read_str_attr(gobj, "peername"):"",
            "sockname",     "%s", gobj_has_bottom_attr(gobj, "sockname")?gobj_read_str_attr(gobj, "sockname"):"",
            NULL
        );
        drop(gobj);
        KW_DECREF(kw)
        return -1;
    }

    /*
     *  Before its session a peer may send only its identity card, or leave:
     *  a bigger frame is not even parsed. Parsed, a frame of `[{},...]`
     *  takes ~100 times its size (16 MB: 1.7 GB), so the max block of a
     *  yuno (200 MB) let a peer nobody authenticated ask for ~20 GB. Its
     *  bytes are not dumped: unparsed they cannot be masked, and a card
     *  carries a jwt.
     */
    json_int_t max_pre_session = gobj_read_integer_attr(gobj, "max_pre_session_frame");
    if(gobj_current_state(gobj) != ST_SESSION && max_pre_session > 0 &&
            (json_int_t)gbuffer_leftbytes(gbuf) > max_pre_session) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", "Frame before the identity card too big, channel closed",
            "peername",     "%s", gobj_has_bottom_attr(gobj, "peername")?gobj_read_str_attr(gobj, "peername"):"",
            "sockname",     "%s", gobj_has_bottom_attr(gobj, "sockname")?gobj_read_str_attr(gobj, "sockname"):"",
            "size",         "%lu", (unsigned long)gbuffer_leftbytes(gbuf),
            "max",          "%ld", (long)max_pre_session,
            NULL
        );
        drop(gobj);
        KW_DECREF(kw)
        return -1;
    }

    /*
     *  In its session too a frame is measured before it is parsed, by what
     *  its parse costs: its json values, not its bytes (a binary travels
     *  as one string of tens of MB). Up to 7.33.0 a frame of a session was
     *  parsed whole, whatever it held: 15 MB of lists of `{}` took 1.16 GB,
     *  sent by a peer with no role. Its bytes are not dumped, as above:
     *  unparsed they cannot be masked, and a command carries passwords.
     *  The text of N values is 2N-1 bytes at least (`[0,0,...]`), so a
     *  frame under twice the maximum is not even counted: with the
     *  default, none under 2 MB.
     */
    json_int_t max_frame_values = gobj_read_integer_attr(gobj, "max_frame_values");
    if(max_frame_values > 0 &&
            (gbuffer_leftbytes(gbuf) + 1) / 2 > (size_t)max_frame_values) {
        size_t values = count_frame_values(
            gbuffer_cur_rd_pointer(gbuf),
            gbuffer_leftbytes(gbuf),
            (size_t)max_frame_values
        );
        if(values > (size_t)max_frame_values) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PROTOCOL,
                "msg",          "%s", "Frame with more json values than max_frame_values, channel closed",
                "peername",     "%s", gobj_has_bottom_attr(gobj, "peername")?gobj_read_str_attr(gobj, "peername"):"",
                "sockname",     "%s", gobj_has_bottom_attr(gobj, "sockname")?gobj_read_str_attr(gobj, "sockname"):"",
                "username",     "%s", gobj_read_str_attr(gobj, "__username__"),
                "size",         "%lu", (unsigned long)gbuffer_leftbytes(gbuf),
                "max_frame_values", "%ld", (long)max_frame_values,
                NULL
            );
            drop(gobj);
            KW_DECREF(kw)
            return -1;
        }
    }

    /*---------------------------------------*
     *  Create inter_event from gbuf
     *---------------------------------------*/
    gbuffer_incref(gbuf);

    gobj_event_t iev_event;
    json_t *iev_kw = iev_create_from_gbuffer(gobj, &iev_event, gbuf, 1);
    if(!iev_kw) {
        // Error already logged: iev_create_from_gbuffer() says what the frame got wrong
        drop(gobj);
        KW_DECREF(kw)
        return -1;
    }
    if(empty_string(iev_event)) {
        /*
         *  An event no gclass has as public: iev_create_from_gbuffer() said
         *  it, a WARNING with the name and the kw masked, capped -- the only
         *  one that knows the name the frame gave. The whole kw was traced
         *  here raw, a jwt and a password before the session among it.
         *  The channel goes, so it is one per connection.
         */
        drop(gobj);
        KW_DECREF(iev_kw)
        KW_DECREF(kw)
        return -1;
    }

    /*---------------------------------------*
     *          trace inter_event
     *---------------------------------------*/
    uint32_t trace_level = gobj_trace_level(gobj);
    char prefix[256];
    if(trace_level) {
        snprintf(prefix, sizeof(prefix),
            "INTRA-EVENT(%s^%s) %s <== %s",
            gobj_yuno_role(),
            gobj_yuno_name(),
            gobj_short_name(gobj),
            gobj_short_name(src)
        );
        if((trace_level & TRACE_IEVENTS2)) {
            trace_inter_event2(gobj, prefix, iev_event, iev_kw);
        } else if((trace_level & TRACE_IEVENTS)) {
            trace_inter_event(gobj, prefix, iev_event, iev_kw);
        } else if((trace_level & TRACE_IDENTITY_CARD)) {
            if(iev_event == EV_IDENTITY_CARD ||
                iev_event == EV_IDENTITY_CARD_ACK ||
                iev_event == EV_PLAY_YUNO ||
                iev_event == EV_PLAY_YUNO_ACK ||
                iev_event == EV_PAUSE_YUNO ||
                iev_event == EV_PAUSE_YUNO_ACK
               ) {
                trace_inter_event2(gobj, prefix, iev_event, iev_kw);
            }
        }
    }

    /*-----------------------------------------*
     *  If state is not SESSION send self.
     *  Before its session a peer may send only its identity card, or leave.
     *  Anything else is the peer's, not ours: a warning, capped, and the
     *  channel dropped. Up to 7.25.20 it was an error with the whole kw,
     *  also after a refused card, whose own log had said it already.
     *-----------------------------------------*/
    if(gobj_current_state(gobj) != ST_SESSION) {
        if(iev_event != EV_IDENTITY_CARD && iev_event != EV_GOODBYE) {
            char dump[MAX_LOG_DUMP_SIZE];
            size_t size = peer_kw_dump(iev_kw, dump, sizeof(dump));
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PROTOCOL,
                "msg",          "%s", "Event before the identity card, channel closed",
                "event",        "%s", iev_event,
                "peername",     "%s", gobj_has_bottom_attr(gobj, "peername")?gobj_read_str_attr(gobj, "peername"):"",
                "kw",           "%s", dump,
                "kw_size",      "%lu", (unsigned long)size,
                NULL
            );
            drop(gobj);
            KW_DECREF(iev_kw)
            KW_DECREF(kw)
            return -1;
        }
        kw_incref(iev_kw);
        int ret = gobj_send_event(gobj, iev_event, iev_kw, gobj);
        if(ret < 0) {
            // Error already logged
            drop(gobj);
        }
        KW_DECREF(iev_kw)
        KW_DECREF(kw)
        return ret;
    }

    /*------------------------------------*
     *   Analyze inter_event
     *------------------------------------*/
    /*-----------------------------------------------------------*
     *  Get inter-event routing information.
     *-----------------------------------------------------------*/
    /*
     *  Every frame of a session carries its routing: C_IEVENT_CLI (C and
     *  JS) pushes it on every request, and an answer copies the request's.
     *  A frame without it, or with it malformed, cannot be answered nor
     *  routed back (msg_iev_set_back_metadata() reverses its hop): it is
     *  refused, and the channel closed, as a frame that is not json is.
     *  Up to 7.25.4 each one logged an error with a stack and the whole kw
     *  (the lookup was verbose, "TODO check"), and was processed anyway.
     */
    json_t *jn_ievent_id = peer_frame_routing(iev_kw);
    if(!jn_ievent_id) {
        json_int_t suppressed = 0;
        if(peer_log_allowed(gobj, PEER_LOG_NO_ROUTING, &suppressed)) {
            char dump[MAX_LOG_DUMP_SIZE];
            size_t size = peer_kw_dump(iev_kw, dump, sizeof(dump));
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PROTOCOL,
                "msg",          "%s", "Frame without its routing (__md_iev__ ievent stack), channel closed",
                "event",        "%s", iev_event,
                "username",     "%s", gobj_read_str_attr(gobj, "__username__"),
                "peername",     "%s", gobj_has_bottom_attr(gobj, "peername")?gobj_read_str_attr(gobj, "peername"):"",
                "kw",           "%s", dump,
                "kw_size",      "%lu", (unsigned long)size,
                "suppressed",   "%ld", (long)suppressed,
                NULL
            );
        }
        drop(gobj);
        KW_DECREF(iev_kw)
        KW_DECREF(kw)
        return -1;
    }

    const char *msg_type = msg_iev_get_msg_type(gobj, iev_kw);

    /*----------------------------------------*
     *  Check dst role^name
     *----------------------------------------*/
    const char *iev_dst_role = kw_get_str(gobj, jn_ievent_id, "dst_role", "", 0);
    if(!empty_string(iev_dst_role)) {
        if(strcasecmp(iev_dst_role, gobj_yuno_role())!=0) {
            char dump[MAX_LOG_DUMP_SIZE];
            peer_json_dump(jn_ievent_id, dump, sizeof(dump));
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PROTOCOL,
                "msg",          "%s", "It's not my role, channel closed",
                "yuno_role",    "%.128s", iev_dst_role,
                "my_role",      "%s", gobj_yuno_role(),
                "event",        "%s", iev_event,
                "routing",      "%s", dump,
                NULL
            );
            drop(gobj);
            KW_DECREF(iev_kw)
            KW_DECREF(kw)
            return -1;
        }
    }
    const char *iev_dst_yuno = kw_get_str(gobj, jn_ievent_id, "dst_yuno", "", 0);
    if(!empty_string(iev_dst_yuno)) {
        if(strcasecmp(iev_dst_yuno, gobj_yuno_name())!=0) {
            char dump[MAX_LOG_DUMP_SIZE];
            peer_json_dump(jn_ievent_id, dump, sizeof(dump));
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PROTOCOL,
                "msg",          "%s", "It's not my name, channel closed",
                "yuno_name",    "%.128s", iev_dst_yuno,
                "my_name",      "%s", gobj_yuno_name(),
                "event",        "%s", iev_event,
                "routing",      "%s", dump,
                NULL
            );
            drop(gobj);
            KW_DECREF(iev_kw)
            KW_DECREF(kw)
            return -1;
        }
    }

    /*----------------------------------------*
     *  Check dst service
     *----------------------------------------*/
    const char *iev_dst_service = kw_get_str(gobj, jn_ievent_id, "dst_service", "", 0);
    hgobj gobj_service = gobj_find_service(iev_dst_service, FALSE);
    if(!gobj_service) {
        gobj_service = priv->gobj_service;
    }
    /*
     *  AUTHZ: the per-message dst_service must be one this channel is
     *  authorized to reach (the primary authenticated service, or one granted
     *  via services_roles at identity_card time). Authentication is per-service
     *  (see c_authz.c mt_authenticate), so a peer must not be able to route
     *  subscribe / unsubscribe / inject at an unauthorized service B by naming
     *  it in the attacker-controlled routing stack. What it sends back to a
     *  service that asked it something is the exception: the control center
     *  relays by its link to its own agent, and its nodes answer to that link.
     */
    /*
     *  Both refusals are the peer's to repeat, frame after frame (a command
     *  is answered and the channel stays): one log per PEER_LOG_INTERVAL_MS,
     *  capped. Up to 7.25.4 each frame logged an error with the whole kw,
     *  the authorized services and the routing.
     */
    if(!is_service_authorized(gobj, gobj_service) &&
            !is_answer_to_asker(gobj, msg_type, iev_event, gobj_service)) {
        json_int_t suppressed = 0;
        if(peer_log_allowed(gobj, PEER_LOG_UNROUTED, &suppressed)) {
            char dump[MAX_LOG_DUMP_SIZE];
            size_t size = peer_kw_dump(iev_kw, dump, sizeof(dump));
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_AUTH,
                "msg",          "%s", "event ignored, dst_service not authorized for this channel",
                "service",      "%.128s", iev_dst_service,
                "this_service", "%s", priv->this_service?priv->this_service:"",
                "event",        "%s", iev_event,
                "username",     "%s", gobj_read_str_attr(gobj, "__username__"),
                "kw",           "%s", dump,
                "kw_size",      "%lu", (unsigned long)size,
                "suppressed",   "%ld", (long)suppressed,
                NULL
            );
        }
        char comment[120];
        snprintf(comment, sizeof(comment),
            "Service not authorized for this channel: '%.*s'",
                utf8_prefix_len(iev_dst_service, 60), iev_dst_service);
        return reject_unrouted_iev(gobj, iev_event, iev_kw, kw, comment, src);
    }
    if(!gobj_service) {
        json_int_t suppressed = 0;
        if(peer_log_allowed(gobj, PEER_LOG_UNROUTED, &suppressed)) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PROTOCOL,
                "msg",          "%s", "event ignored, service not found",
                "service",      "%.128s", iev_dst_service,
                "event",        "%s", iev_event,
                "username",     "%s", gobj_read_str_attr(gobj, "__username__"),
                "suppressed",   "%ld", (long)suppressed,
                NULL
            );
        }
        char comment[120];
        snprintf(comment, sizeof(comment), "Service not found: '%.*s'",
            utf8_prefix_len(iev_dst_service, 60), iev_dst_service);
        return reject_unrouted_iev(gobj, iev_event, iev_kw, kw, comment, src);
    }

    /*------------------------------------*
     *   Set channel info
     *------------------------------------*/
    /*
     *  The nearest SERVICE ancestor, and not the immediate parent.
     *
     *  `input_service` is read back to route a DEFERRED answer, with
     *  gobj_find_service(), so it has to name a service. The immediate
     *  parent is one in the agent's topology, and it is the CHANNEL when a
     *  browser connects straight to this yuno through an iogate
     *  (C_IOGATE^__top_side__ -> C_CHANNEL^tcps-N -> C_IEVENT_SRV^tcps-N).
     *  There the answer was looked up under a name that is not a service,
     *  found nothing, and was dropped -- which is why register-idp-user
     *  never answered a SPA, while the same command through the agent did.
     */
    hgobj input_service_gobj = gobj_parent(gobj);
    while(input_service_gobj && !gobj_is_service(input_service_gobj)) {
        input_service_gobj = gobj_parent(input_service_gobj);
    }
    if(!input_service_gobj) {
        input_service_gobj = gobj_parent(gobj);
    }
    json_object_set_new(
        jn_ievent_id,
        "input_service",
        json_string(gobj_name(input_service_gobj))
    );
    json_object_set_new(
        jn_ievent_id,
        "input_channel",
        json_string(gobj_name(gobj))
    );
    json_object_set_new(
        jn_ievent_id,
        "__username__",
        json_string(gobj_read_str_attr(gobj, "__username__"))
    );

    /*------------------------------------*
     *   Dispatch event
     *------------------------------------*/
    if(strcasecmp(msg_type, "__subscribing__")==0) {
        /*-----------------------------------*
         *  It's a external subscription
         *-----------------------------------*/

        /*
         *   Protect: only public events
         */
        if(!gobj_has_output_event(gobj_service, iev_event, EVF_PUBLIC_EVENT)) {
            /*
             *  Up to 7.25.4 an error per frame, and a return of -1 without
             *  closing: the read was not re-armed, and the channel stayed
             *  connected but deaf (see reject_unrouted_iev()).
             */
            json_int_t suppressed = 0;
            if(peer_log_allowed(gobj, PEER_LOG_UNROUTED, &suppressed)) {
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_PROTOCOL,
                    "msg",          "%s", "SUBSCRIBING event ignored, not PUBLIC or PUBLIC event",
                    "service",      "%.128s", iev_dst_service,
                    "gobj_service", "%s", gobj_short_name(gobj_service),
                    "event",        "%s", iev_event,
                    "username",     "%s", gobj_read_str_attr(gobj, "__username__"),
                    "suppressed",   "%ld", (long)suppressed,
                    NULL
                );
            }
            tell_refused_subscription(gobj, iev_kw, jn_ievent_id, iev_event,
                cause_of_not_public(gobj, gobj_service, iev_kw, iev_event), src
            );
            KW_DECREF(iev_kw)
            KW_DECREF(kw)
            return 0;   // the channel stays open: only this subscription is refused
        }

        /*-------------------------------------------------*
         *  What a peer may ask
         *-------------------------------------------------*/
        json_t *kw_subs = peer_subscription_kw(gobj, iev_kw, iev_event, TRUE);
        if(!kw_subs) {
            // Error already logged
            count_refused_subscription(gobj, gobj_service, iev_event, +1);
            tell_refused_subscription(
                gobj, iev_kw, jn_ievent_id, iev_event, "max_subscription_size", src
            );
            KW_DECREF(iev_kw)
            KW_DECREF(kw)
            return 0;   // the channel stays open: only this subscription is refused
        }

        /*-------------------------------------------------*
         *  Check AUTHZ
         *-------------------------------------------------*/
        char key[NAME_MAX];
        snprintf(key, sizeof(key), "%s`%s", gobj_name(gobj_service), iev_event);
        BOOL first_refusal = json_integer_value(
            json_object_get(priv->refused_subscriptions, key)
        ) == 0;
        if(!is_subscription_authorized(gobj, gobj_service, iev_event, kw_subs, first_refusal)) {
            // Error already logged (the first refusal of this event)
            count_refused_subscription(gobj, gobj_service, iev_event, +1);
            tell_refused_subscription(gobj, iev_kw, jn_ievent_id, iev_event, "authz", src);
            KW_DECREF(kw_subs)
            KW_DECREF(iev_kw)
            KW_DECREF(kw)
            return 0;   // the channel stays open: only this subscription is refused
        }

        // Set locals to remove on publishing
        kw_set_subdict_value(
            gobj,
            kw_subs,
            "__local__", "__subscription_reference__",
            json_integer((json_int_t)(uintptr_t)gobj)
        );

        /*-------------------------------------------------*
         *  The return of the events, measured
         *-------------------------------------------------*/
        json_t *kw_back = peer_subscription_routing(gobj, jn_ievent_id, iev_event);
        if(!kw_back) {
            // Error already logged (rate-limited)
            count_refused_subscription(gobj, gobj_service, iev_event, +1);
            tell_refused_subscription(
                gobj, iev_kw, jn_ievent_id, iev_event, "max_subscription_size", src
            );
            KW_DECREF(kw_subs)
            KW_DECREF(iev_kw)
            KW_DECREF(kw)
            return 0;   // the channel stays open: only this subscription is refused
        }
        json_t *__global__ = json_object_get(kw_subs, "__global__");
        if(__global__) {
            json_object_update_new(__global__, kw_back);
        } else {
            json_object_set_new(kw_subs, "__global__", kw_back);
        }

        /*-------------------------------------------------*
         *  A repeat of one it holds
         *-------------------------------------------------*/
        /*
         *  gobj_subscribe_event() would delete the one it matches and make
         *  it again: mt_subscription_deleted/added and the __first_shot__
         *  once more, and a warning with a stack and the whole kw, for
         *  each frame of a peer that repeats itself. A client does not:
         *  C_IEVENT_CLI withdraws the one it replaces first. The same
         *  subscription is left as it is; one that it overrides (the new
         *  one has no __filter__, say) is taken out here, quietly, and the
         *  new one made.
         */
        BOOL identical = FALSE;
        json_t *dl_repeated = find_peer_repeated_subscriptions(
            gobj, gobj_service, iev_event, kw_subs, &identical
        );
        if(json_array_size(dl_repeated) > 0) {
            json_int_t suppressed = 0;
            if(peer_log_allowed(gobj, PEER_LOG_REPEATED, &suppressed)) {
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_PROTOCOL,
                    "msg",          "%s", identical?
                        "SUBSCRIBING repeated, the one held is kept":
                        "SUBSCRIBING overrides one held, it is replaced",
                    "event",        "%s", iev_event,
                    "username",     "%s", gobj_read_str_attr(gobj, "__username__"),
                    "suppressed",   "%ld", (long)suppressed,
                    NULL
                );
            }
            if(identical) {
                JSON_DECREF(dl_repeated)
                KW_DECREF(kw_subs)
                KW_DECREF(iev_kw)
                KW_DECREF(kw)
                return 0;
            }
            gobj_unsubscribe_list(gobj_service, json_incref(dl_repeated), FALSE);
        }
        JSON_DECREF(dl_repeated)

        /*-------------------------------------------------*
         *  Room for it
         *-------------------------------------------------*/
        if(!peer_has_subscription_room(gobj, iev_event)) {
            // Error already logged (on the transition)
            count_refused_subscription(gobj, gobj_service, iev_event, +1);
            tell_refused_subscription(
                gobj, iev_kw, jn_ievent_id, iev_event, "max_subscriptions", src
            );
            KW_DECREF(kw_subs)
            KW_DECREF(iev_kw)
            KW_DECREF(kw)
            return 0;   // the channel stays open: only this subscription is refused
        }

        if(!gobj_subscribe_event(gobj_service, iev_event, kw_subs, gobj)) {
            // The service refused it, and said why
            count_refused_subscription(gobj, gobj_service, iev_event, +1);
            tell_refused_subscription(
                gobj, iev_kw, jn_ievent_id, iev_event, "refused_by_service", src
            );
        }
        KW_DECREF(iev_kw)

    } else if(strcasecmp(msg_type, "__unsubscribing__")==0) {

        /*-----------------------------------*
         *  It's a external unsubscription
         *-----------------------------------*/
        /*
         *  No AUTHZ: it removes only this channel's own subscriptions (the
         *  subscriber is this gobj), which the subscribe already authorized.
         */

        /*
         *   Protect: only public events
         */
        if(!gobj_has_output_event(gobj_service, iev_event, EVF_PUBLIC_EVENT)) {
            json_int_t suppressed = 0;
            if(peer_log_allowed(gobj, PEER_LOG_UNROUTED, &suppressed)) {
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_PROTOCOL,
                    "msg",          "%s", "UNSUBSCRIBING event ignored, not PUBLIC or PUBLIC event",
                    "service",      "%.128s", iev_dst_service,
                    "gobj_service", "%s", gobj_short_name(gobj_service),
                    "event",        "%s", iev_event,
                    "username",     "%s", gobj_read_str_attr(gobj, "__username__"),
                    "suppressed",   "%ld", (long)suppressed,
                    NULL
                );
            }
            KW_DECREF(iev_kw)
            KW_DECREF(kw)
            return 0;   // the channel stays open, the read re-armed
        }
        /*
         *  Filtered the same way as the subscription, so what the peer
         *  repeats is compared with what was stored.
         */
        json_t *kw_subs = peer_subscription_kw(gobj, iev_kw, iev_event, FALSE);
        json_t *dl_subs = kw_subs?
            find_peer_subscriptions(gobj, gobj_service, iev_event, kw_subs, jn_ievent_id) :
            json_array();   // refused at the subscription, over the size cap
        KW_DECREF(kw_subs)

        if(json_array_size(dl_subs) == 0) {
            JSON_DECREF(dl_subs)
            /*
             *  Nothing to remove. A subscription that was refused (authz,
             *  size, cap) was never made, but the peer still holds it and
             *  withdraws it: not an error, the refusal was logged when it
             *  was asked. Anything else is a withdrawal of something this
             *  channel never had. Both are the peer's to repeat: logged at
             *  most once per PEER_LOG_INTERVAL_MS, and the kw capped.
             */
            json_int_t suppressed = 0;
            json_int_t refused = count_refused_subscription(
                gobj, gobj_service, iev_event, -1
            );
            if(refused > 0) {
                if(peer_log_allowed(gobj, PEER_LOG_REFUSED_WITHDRAWN, &suppressed)) {
                    gobj_log_info(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_AUTH,
                        "msg",          "%s", "UNSUBSCRIBING event never subscribed, its subscription was refused",
                        "service",      "%.128s", iev_dst_service,
                        "event",        "%s", iev_event,
                        "username",     "%s", gobj_read_str_attr(gobj, "__username__"),
                        "suppressed",   "%ld", (long)suppressed,
                        NULL
                    );
                }
            } else {
                if(peer_log_allowed(gobj, PEER_LOG_NO_MATCH, &suppressed)) {
                    char dump[MAX_LOG_DUMP_SIZE];
                    size_t size = peer_kw_dump(iev_kw, dump, sizeof(dump));
                    gobj_log_warning(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_PROTOCOL,
                        "msg",          "%s", "UNSUBSCRIBING event matches no subscription of this channel",
                        "service",      "%.128s", iev_dst_service,
                        "event",        "%s", iev_event,
                        "username",     "%s", gobj_read_str_attr(gobj, "__username__"),
                        "kw",           "%s", dump,
                        "kw_size",      "%lu", (unsigned long)size,
                        "suppressed",   "%ld", (long)suppressed,
                        NULL
                    );
                }
            }
            KW_DECREF(iev_kw)
            KW_DECREF(kw)
            return 0;
        }

        gobj_unsubscribe_list(gobj_service, dl_subs, FALSE);
        KW_DECREF(iev_kw)

    } else {
        /*----------------------*
         *      Inject event
         *----------------------*/
        /*-------------------------------------------------------*
         *  What the transport says ITSELF is never a peer's: its
         *  subscriber (a C_IOGATE, which publishes it again as its
         *  own) cannot tell it from the real one. Those names are
         *  public in other gclasses (C_PROT_HTTP_SR, C_POSTGRES), so
         *  the frame reads. Up to 7.30.26 an EV_ON_OPEN of a peer
         *  reached the agent and the control center as a channel that
         *  opened, an EV_ON_CLOSE as one that closed.
         *-------------------------------------------------------*/
        if(is_transport_event(iev_event)) {
            json_int_t suppressed = 0;
            if(peer_log_allowed(gobj, PEER_LOG_TRANSPORT_EVENT, &suppressed)) {
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_PROTOCOL,
                    "msg",          "%s", "event of the transport itself sent by a peer, refused",
                    "event",        "%s", iev_event,
                    "peername",     "%s", gobj_has_bottom_attr(gobj, "peername")?gobj_read_str_attr(gobj, "peername"):"",
                    "username",     "%s", gobj_read_str_attr(gobj, "__username__"),
                    "suppressed",   "%ld", (long)suppressed,
                    NULL
                );
            }
            KW_DECREF(iev_kw)
            KW_DECREF(kw)
            return 0;   // the frame dropped, the channel stays
        }

        /*-------------------------------------------------------*
         *  Nor what a treedb says of its nodes: the subscriber of
         *  the gate is often the yuno's main gclass, subscribed to
         *  its own treedb too, and it cannot tell a peer's from its
         *  store's. Up to 7.30.26 a session of the lowest privilege
         *  disabled, enabled or created users of the yuno's C_AUTHZ
         *  with a forged EV_TREEDB_NODE_DELETED / UPDATED / CREATED.
         *-------------------------------------------------------*/
        if(is_treedb_event(iev_event)) {
            json_int_t suppressed = 0;
            if(peer_log_allowed(gobj, PEER_LOG_TREEDB_EVENT, &suppressed)) {
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_AUTH,
                    "msg",          "%s", "event of a treedb sent by a peer, refused",
                    "event",        "%s", iev_event,
                    "peername",     "%s", gobj_has_bottom_attr(gobj, "peername")?gobj_read_str_attr(gobj, "peername"):"",
                    "username",     "%s", gobj_read_str_attr(gobj, "__username__"),
                    "suppressed",   "%ld", (long)suppressed,
                    NULL
                );
            }
            KW_DECREF(iev_kw)
            KW_DECREF(kw)
            return 0;   // the frame dropped, the channel stays
        }

        /*-------------------------------------------------------*
         *  Filter public events of this gobj
         *-------------------------------------------------------*/

        /*----------------------------------*
         *  Check AUTHZ
         *----------------------------------*/
//         if(ev_desc->authz & EV_AUTHZ_INJECT) {
//             /*
//             *  AUTHZ Required
//             */
//             json_t *kw_authz = json_pack("{s:s}",
//                 "event", event
//             );
//             if(kw) {
//                 json_object_set(kw_authz, "kw", kw);
//             } else {
//                 json_object_set_new(kw_authz, "kw", json_object());
//             }
//             if(!gobj_user_has_authz(
//                     dst, "__inject_event__", kw_authz, src)
//             ) {
//                 gobj_log_error(gobj, 0,
//                     "gobj",         "%s", gobj_full_name(dst),
//                     "function",     "%s", __FUNCTION__,
//                     "msgset",       "%s", MSGSET_AUTH,
//                     "msg",          "%s", "No permission to inject event",
//                     //"user",         "%s", gobj_get_user(src),
//                     "gclass",       "%s", gobj_gclass_name(dst),
//                     "event",        "%s", event?event:"",
//                     NULL
//                 );
//                 KW_DECREF(kw)
//                 return -403;
//             }
//         }

        /*
         *   Set __username__
         */
        kw_set_dict_value(
            gobj,
            iev_kw,
            "__username__",
            json_string(gobj_read_str_attr(gobj, "__username__"))
        );

        if(gobj_has_event(gobj, iev_event, EVF_PUBLIC_EVENT)) {
            /*
            *  It's mine (I manage inter-command and inter-stats)
            */
            int ret = gobj_send_event(
                gobj,
                iev_event,
                iev_kw,
                gobj
            );
            KW_DECREF(kw)
            return ret;
        }

        /*
         *   Send inter-event to subscriber
         */
        json_t *jn_iev = iev_create( // For use within Yuno
            gobj,
            iev_event,
            iev_kw // owned
        );

        gobj_publish_event(gobj, EV_ON_IEV_MESSAGE, jn_iev);
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  remote ask for stats
 ***************************************************************************/
PRIVATE int ac_mt_stats(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*
     *      __RESPONSE__ __MESSAGE__
     */

    /*----------------------------------*
     *  Check AUTHZ
     *----------------------------------*/
    if(!gobj_read_bool_attr(gobj, "authenticated")) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Only authenticated users can request stats",
            NULL
        );
        json_t *kw_response = build_command_response(
            gobj,
            -1,     // result
            json_sprintf("Only authenticated users can request stats"),   // jn_comment
            0,      // jn_schema
            0       // jn_data
        );
        kw_response = msg_iev_set_back_metadata(
            gobj,
            kw,             // owned, kw request, used to extract ONLY __md_iev__
            kw_response,    // like owned, is returned!, created if null, the body of answer message
            TRUE            // reverse_dst
        );

        return send_static_iev(gobj,
            EV_MT_STATS_ANSWER,
            kw_response,
            src
        );
    }

    /*------------------------------------*
     *   Analyze inter_event
     *------------------------------------*/
    /*-----------------------------------------------------------*
     *  Get inter-event routing information.
     *-----------------------------------------------------------*/
    // json_t *jn_ievent_id = msg_iev_get_stack(gobj, kw, IEVENT_STACK_ID, FALSE);

    /*----------------------------------------*
     *  Check dst role^name
     *----------------------------------------*/
    /*----------------------------------------*
     *  Check dst service
     *----------------------------------------*/
    json_t *jn_service = json_object_get(kw, "service");  // the peer's: no kw_get_str() log
    if(jn_service && !json_is_string(jn_service)) {
        return answer_bad_request(gobj, EV_MT_STATS_ANSWER, kw, src);
    }
    const char *service = jn_service? json_string_value(jn_service): "";

    hgobj gobj_service;
    if(empty_string(service)) {
        gobj_service = priv->gobj_service;
    } else {
        gobj_service = gobj_find_service(service, FALSE);
        if(!gobj_service) {
            json_int_t suppressed = 0;
            if(peer_log_allowed(gobj, PEER_LOG_UNROUTED, &suppressed)) {
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_PARAMETER,
                    "msg",          "%s", "Service not found",
                    "service",      "%.128s", service,
                    "event",        "%s", event,
                    "suppressed",   "%ld", (long)suppressed,
                    NULL
                );
            }
            json_t *kw_response = build_command_response(
                gobj,
                -1,     // result
                json_sprintf("Service not found: '%.*s'",
                    utf8_prefix_len(service, 60), service),   // jn_comment
                0,      // jn_schema
                0       // jn_data
            );
            kw_response = msg_iev_set_back_metadata(
                gobj,
                kw,             // owned, kw request, used to extract ONLY __md_iev__
                kw_response,    // like owned, is returned!, created if null, the body of answer message
                TRUE            // reverse_dst
            );

            return send_static_iev(gobj,
                EV_MT_STATS_ANSWER,
                kw_response,
                src
            );
        }
    }

    /*----------------------------------------*
     *  Check AUTHZ: cross-service
     *  The channel may only read/reset stats of a service it is authorized to
     *  reach (the primary authenticated service, or one granted via
     *  services_roles at identity_card time). A named "service" outside that
     *  set is denied. The empty-service fallback above already points at
     *  priv->gobj_service, so it passes.
     *----------------------------------------*/
    if(!is_service_authorized(gobj, gobj_service)) {
        json_int_t suppressed = 0;
        if(peer_log_allowed(gobj, PEER_LOG_UNROUTED, &suppressed)) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_AUTH,
                "msg",          "%s", "Not authorized to request stats of a different service",
                "service",      "%.128s", service,
                "event",        "%s", event,
                "username",     "%s", gobj_read_str_attr(gobj, "__username__"),
                "suppressed",   "%ld", (long)suppressed,
                NULL
            );
        }
        json_t *kw_response = build_command_response(
            gobj,
            -1,     // result
            json_sprintf("Not authorized to request stats of service: '%.*s'",
                utf8_prefix_len(service, 60), service),   // jn_comment
            0,      // jn_schema
            0       // jn_data
        );
        kw_response = msg_iev_set_back_metadata(
            gobj,
            kw,             // owned, kw request, used to extract ONLY __md_iev__
            kw_response,    // like owned, is returned!, created if null, the body of answer message
            TRUE            // reverse_dst
        );

        return send_static_iev(gobj,
            EV_MT_STATS_ANSWER,
            kw_response,
            src
        );
    }

    /*------------------------------------*
     *   Dispatch stats
     *------------------------------------*/
    const char *stats = peer_request_name(kw, "__stats__", "stats");  // v6, or v7
    if(!stats) {
        return answer_bad_request(gobj, EV_MT_STATS_ANSWER, kw, src);
    }

    /*----------------------------------------*
     *  Check AUTHZ: the stats permissions
     *  (only with the yuno's enable_stats_authz)
     *----------------------------------------*/
    const char *permission = stats_permission_refused(gobj, gobj_service, stats, kw);
    if(permission) {
        BOOL reset = strcmp(stats, "__reset__")==0;
        json_int_t suppressed = 0;
        if(peer_log_allowed(gobj, PEER_LOG_STATS_AUTHZ, &suppressed)) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_AUTH,
                "msg",          "%s", reset?
                    "No permission to reset stats":
                    "No permission to read stats",
                "service",      "%s", gobj_short_name(gobj_service),
                "permission",   "%s", permission,
                "username",     "%s", gobj_read_str_attr(gobj, "__username__"),
                "suppressed",   "%ld", (long)suppressed,
                NULL
            );
        }
        json_t *kw_response = build_command_response(
            gobj,
            -403,   // result
            json_sprintf("%s: No permission to %s stats",
                gobj_short_name(gobj_service), reset? "reset":"read"),   // jn_comment
            0,      // jn_schema
            0       // jn_data
        );
        kw_response = msg_iev_set_back_metadata(
            gobj,
            kw,             // owned, kw request, used to extract ONLY __md_iev__
            kw_response,    // like owned, is returned!, created if null, the body of answer message
            TRUE            // reverse_dst
        );

        return send_static_iev(gobj,
            EV_MT_STATS_ANSWER,
            kw_response,
            src
        );
    }

    kw_set_dict_value(
        gobj,
        kw,
        "__username__",
        json_string(gobj_read_str_attr(gobj, "__username__"))
    );

    KW_INCREF(kw)
    json_t *kw_response = gobj_stats(
        gobj_service,
        stats,
        kw,
        src
    );
    if(!kw_response) {
        // Asynchronous response
    } else {
        json_t *kw2 = msg_iev_set_back_metadata(
            gobj,
            kw,
            kw_response,
            TRUE
        );

        return send_static_iev(gobj,
            EV_MT_STATS_ANSWER,
            kw2,
            src
        );
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  remote ask for command
 ***************************************************************************/
PRIVATE int ac_mt_command(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*
     *      __RESPONSE__ __MESSAGE__
     */

    /*----------------------------------*
     *  Check AUTHZ
     *----------------------------------*/
    if(!gobj_read_bool_attr(gobj, "authenticated")) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Only authenticated users can request commands",
            NULL
        );

        json_t *kw_response = build_command_response(
            gobj,
            -1,     // result
            json_sprintf("Only authenticated users can request commands"),   // jn_comment
            0,      // jn_schema
            0       // jn_data
        );
        kw_response = msg_iev_set_back_metadata(
            gobj,
            kw,             // owned, kw request, used to extract ONLY __md_iev__
            kw_response,    // like owned, is returned!, created if null, the body of answer message
            TRUE            // reverse_dst
        );

        return send_static_iev(gobj,
            EV_MT_COMMAND_ANSWER,
            kw_response,
            src
        );
    }

    /*------------------------------------*
     *   Analyze inter_event
     *------------------------------------*/
    /*-----------------------------------------------------------*
     *  Get inter-event routing information.
     *-----------------------------------------------------------*/
    // json_t *jn_ievent_id = msg_iev_get_stack(gobj, kw, IEVENT_STACK_ID, FALSE);

    /*----------------------------------------*
     *  Check dst role^name
     *----------------------------------------*/
    /*----------------------------------------*
     *  Check dst service
     *----------------------------------------*/
    json_t *jn_service = json_object_get(kw, "service");  // the peer's: no kw_get_str() log
    if(jn_service && !json_is_string(jn_service)) {
        return answer_bad_request(gobj, EV_MT_COMMAND_ANSWER, kw, src);
    }
    const char *service = jn_service? json_string_value(jn_service): "";

    hgobj gobj_service;
    if(empty_string(service)) {
        gobj_service = priv->gobj_service;
    } else {
        gobj_service = gobj_find_service(service, FALSE);
        if(!gobj_service) {
            json_int_t suppressed = 0;
            if(peer_log_allowed(gobj, PEER_LOG_UNROUTED, &suppressed)) {
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_PARAMETER,
                    "msg",          "%s", "Service not found",
                    "service",      "%.128s", service,
                    "event",        "%s", event,
                    "suppressed",   "%ld", (long)suppressed,
                    NULL
                );
            }
            json_t *kw_response = build_command_response(
                gobj,
                -1,     // result
                json_sprintf("Service not found: '%.*s'",
                    utf8_prefix_len(service, 60), service),   // jn_comment
                0,      // jn_schema
                0       // jn_data
            );
            kw_response = msg_iev_set_back_metadata(
                gobj,
                kw,             // owned, kw request, used to extract ONLY __md_iev__
                kw_response,    // like owned, is returned!, created if null, the body of answer message
                TRUE            // reverse_dst
            );

            return send_static_iev(gobj,
                EV_MT_COMMAND_ANSWER,
                kw_response,
                src
            );
        }
    }

    /*----------------------------------------*
     *  Check AUTHZ: cross-service
     *  As the stats: a named "service" outside the services this channel
     *  is authorized to reach is denied. Up to 7.30.14 a command was not
     *  checked, and a session authorized for one service reached any
     *  other of the yuno through it (__yuno__: write-attr, shutdown).
     *----------------------------------------*/
    if(!is_service_authorized(gobj, gobj_service)) {
        json_int_t suppressed = 0;
        if(peer_log_allowed(gobj, PEER_LOG_UNROUTED, &suppressed)) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_AUTH,
                "msg",          "%s", "Not authorized to request commands of a different service",
                "service",      "%.128s", service,
                "event",        "%s", event,
                "username",     "%s", gobj_read_str_attr(gobj, "__username__"),
                "suppressed",   "%ld", (long)suppressed,
                NULL
            );
        }
        json_t *kw_response = build_command_response(
            gobj,
            -1,     // result
            json_sprintf("Not authorized to request commands of service: '%.*s'",
                utf8_prefix_len(service, 60), service),   // jn_comment
            0,      // jn_schema
            0       // jn_data
        );
        kw_response = msg_iev_set_back_metadata(
            gobj,
            kw,             // owned, kw request, used to extract ONLY __md_iev__
            kw_response,    // like owned, is returned!, created if null, the body of answer message
            TRUE            // reverse_dst
        );

        return send_static_iev(gobj,
            EV_MT_COMMAND_ANSWER,
            kw_response,
            src
        );
    }

    /*------------------------------------*
     *   Dispatch command
     *------------------------------------*/
    const char *command = peer_request_name(kw, "__command__", "command");    // v6, or v7
    if(!command) {
        return answer_bad_request(gobj, EV_MT_COMMAND_ANSWER, kw, src);
    }

    kw_set_dict_value(
        gobj,
        kw,
        "__username__",
        json_string(gobj_read_str_attr(gobj, "__username__"))
    );

    KW_INCREF(kw)
    json_t *kw_response = gobj_command(
        gobj_service,
        command,
        kw,
        src
    );
    if(!kw_response) {
        // Asynchronous response
    } else {
        json_t *kw2 = msg_iev_set_back_metadata(
            gobj,
            kw,
            kw_response,
            TRUE
        );

        return send_static_iev(gobj,
            EV_MT_COMMAND_ANSWER,
            kw2,
            src
        );
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  remote ask
 *  Somebody wants exit
 ***************************************************************************/
PRIVATE int ac_goodbye(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    uint32_t trace_level = gobj_trace_level(gobj);
    if((trace_level & TRACE_IDENTITY_CARD)) {
        const char *cause = json_string_value(json_object_get(kw, "cause"));    // of the peer: any type
        char prefix[256];
        snprintf(prefix, sizeof(prefix),
            "INTRA-EVENT(%s^%s) %s <== %s (cause: %s)",
            gobj_yuno_role(),
            gobj_yuno_name(),
            gobj_short_name(gobj),
            gobj_short_name(src),
            cause? cause : ""
        );
        trace_inter_event2(gobj, prefix, event, kw);
    }
    drop(gobj);

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  For asynchronous responses
 ***************************************************************************/
PRIVATE int ac_mt_command_answer(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    /*
     *      __RESPONSE__ __MESSAGE__
     */
    return send_static_iev(gobj,
        EV_MT_COMMAND_ANSWER,
        kw,
        src
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_drop(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    drop(gobj);

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_remote_log(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    // The peer app's log line: masked, then capped (a cap first can unshape a token)
    const char *text = json_string_value(json_object_get(kw, "msg"));
    if(!text) {
        text = "";
    }
    char msg[MAX_REMOTE_LOG_SIZE];
    mask_secrets_inline_capped(msg, sizeof(msg), text, strlen(text));

    /*
     *  The level is the peer's word, and it can only lower its line: a
     *  "warning" is logged as one, any other level, or none, is an error
     */
    const char *level = json_string_value(json_object_get(kw, "level"));
    if(level && strcmp(level, "warning")==0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_APP,
            "msg",          "%s", "Remote Warning",
            "remote msg",   "%s", msg,
            "remote_msg_size", "%lu", (unsigned long)strlen(text),
            "username",     "%s", gobj_read_str_attr(gobj, "__username__"),
            NULL
        );
    } else {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_APP,
            "msg",          "%s", "Remote Error",
            "remote msg",   "%s", msg,
            "remote_msg_size", "%lu", (unsigned long)strlen(text),
            "username",     "%s", gobj_read_str_attr(gobj, "__username__"),
            NULL
        );
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_stopped(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    /*
     *  someone or ... has stopped
     */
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
    .mt_create = mt_create,
    .mt_writing = mt_writing,
    .mt_destroy = mt_destroy,
    .mt_start = mt_start,
    .mt_stop = mt_stop,
    .mt_stats = mt_stats,
    .mt_command_parser = mt_command,
    .mt_inject_event = mt_inject_event,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_IEVENT_SRV);

/*------------------------*
 *      States
 *------------------------*/
GOBJ_DEFINE_STATE(ST_WAIT_IDENTITY_CARD);

/*------------------------*
 *      Events
 *------------------------*/
GOBJ_DEFINE_EVENT(EV_GOODBYE);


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
    ev_action_t st_disconnected[] = {
        {EV_ON_OPEN,            ac_on_open,             ST_WAIT_IDENTITY_CARD},
        {EV_STOPPED,            ac_stopped,             0},
        {0,0,0}
    };
    ev_action_t st_wait_identity_card[] = {
        {EV_ON_MESSAGE,         ac_on_message,          0},
        {EV_IDENTITY_CARD,      ac_identity_card,       0},
        {EV_GOODBYE,            ac_goodbye,             0},
        {EV_ON_CLOSE,           ac_on_close,            ST_DISCONNECTED},
        {EV_DROP,               ac_drop,                0},
        {EV_TIMEOUT,            ac_timeout_wait_idGot,  0},
        {0,0,0}
    };
    ev_action_t st_session[] = {
        {EV_ON_MESSAGE,         ac_on_message,          0},
        {EV_MT_COMMAND_ANSWER,  ac_mt_command_answer,   0},
        {EV_MT_COMMAND,         ac_mt_command,          0},
        {EV_MT_STATS,           ac_mt_stats,            0},
        {EV_IDENTITY_CARD,      ac_identity_card_in_session, 0},
        {EV_GOODBYE,            ac_goodbye,             0},
        {EV_ON_CLOSE,           ac_on_close,            ST_DISCONNECTED},
        {EV_DROP,               ac_drop,                0},
        {EV_REMOTE_LOG,         ac_remote_log,          0},
        {EV_STOPPED,            ac_stopped,             0}, // puede llegar por aquí en un gobj_stop_tree()
        {0,0,0}
    };

    states_t states[] = {
        {ST_DISCONNECTED,           st_disconnected},
        {ST_WAIT_IDENTITY_CARD,     st_wait_identity_card},
        {ST_SESSION,                st_session},
        {0, 0}
    };

    event_type_t event_types[] = {
        {EV_ON_MESSAGE,             0},
        {EV_ON_IEV_MESSAGE,         EVF_OUTPUT_EVENT},
        {EV_MT_COMMAND_ANSWER,      0},
        {EV_MT_COMMAND,             EVF_PUBLIC_EVENT},
        {EV_MT_STATS,               EVF_PUBLIC_EVENT},
        {EV_ON_OPEN,                EVF_OUTPUT_EVENT}, // |EVF_NO_WARN_SUBS
        {EV_ON_CLOSE,               EVF_OUTPUT_EVENT}, // |EVF_NO_WARN_SUBS
        {EV_IDENTITY_CARD,          EVF_PUBLIC_EVENT},
        {EV_GOODBYE,                EVF_PUBLIC_EVENT},
        {EV_REMOTE_LOG,             EVF_PUBLIC_EVENT},
        {EV_DROP,                   0},
        // internal
        {EV_TIMEOUT,            0},
        {EV_STOPPED,            0},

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
        0,  // lmt,
        attrs_table,
        sizeof(PRIVATE_DATA),
        0,  // authz_table,
        0,  // command_table,
        s_user_trace_level,
        gcflag_no_check_output_events   // gcflag_t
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
PUBLIC int register_c_ievent_srv(void)
{
    return create_gclass(C_IEVENT_SRV);
}
