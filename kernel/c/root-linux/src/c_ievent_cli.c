/****************************************************************************
 *          c_ievent_cli.c
 *          Ievent_cli GClass.
 *
 *          Inter-event (client side)
 *          Simulate a remote service like a local gobj.
 *
 *          Copyright (c) 2016-2023 Niyamaka.
 *          Copyright (c) 2024-2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include <gobj.h>
#include <g_ev_kernel.h>
#include <g_st_kernel.h>
#include <helpers.h>
#include <yuneta_version.h>

#include "c_timer.h"
#include "c_authz.h"
#include "msg_ievent.h"
#include "c_ievent_cli.h"
#ifdef __linux__
#include "c_iogate.h"
#include "c_channel.h"
#endif

/***************************************************************
 *              Constants
 ***************************************************************/
#define PEER_NAME_SHOWN     129     // a name the server wrote, as a log shows it: masked, capped
#define ROLE_OF_THE_AGENT   "yuneta_agent"  // the role of the agent that launches and plays the yunos
#define REFUSED_LOG_INTERVAL_MS (10*1000)   // see refuse_server_event(), ac_subscription_refused()

/***************************************************************
 *              Prototypes
 ***************************************************************/
PRIVATE int send_static_iev(
    hgobj gobj,
    gobj_event_t event,
    json_t *kw, // owned and serialized,
    hgobj src
);
PRIVATE json_t *own_kw_to_send(hgobj gobj, json_t *kw, BOOL message);
PRIVATE BOOL transport_closing(hgobj gobj);
PRIVATE void link_is_down(hgobj gobj);
PRIVATE void link_is_well(hgobj gobj);
PRIVATE json_t *build_cli_ievent_request(
    hgobj gobj,
    const char *src_service,
    const char *dst_service
);
PRIVATE int send_remote_subscription(
    hgobj gobj,
    json_t *subs
);
PRIVATE BOOL is_local_subscription(hgobj gobj, gobj_event_t event);
PRIVATE int set_operator_of_request(
    hgobj gobj,
    json_t *iev_kw,
    char *refusal,
    size_t refusal_size
);
PRIVATE int refuse_request(
    hgobj gobj,
    gobj_event_t iev_event,
    json_t *iev_kw,
    const char *refusal
);
PRIVATE void refuse_server_event(
    hgobj gobj,
    gobj_event_t iev_event,
    hgobj subscriber
);
PRIVATE void end_refused_server_events(hgobj gobj);
PRIVATE const char *get_text_of_server(hgobj gobj, json_t *kw, const char *key);
PRIVATE BOOL is_link_to_my_agent(hgobj gobj);
PRIVATE int refuse_play_pause(
    hgobj gobj,
    gobj_event_t event,
    gobj_event_t ack_event,
    json_t *kw,
    hgobj src
);

/***************************************************************
 *              Data
 ***************************************************************/
/*---------------------------------------------*
 *          Attributes
 *---------------------------------------------*/
PRIVATE const sdata_desc_t attrs_table[] = {
/*-ATTR-type--------name----------------flag------------default-----description---------- */
SDATA (DTP_STRING,  "wanted_yuno_role", SDF_RD,         "",         "wanted yuno role"),
SDATA (DTP_STRING,  "wanted_yuno_name", SDF_RD,         "",         "wanted yuno name"),
SDATA (DTP_STRING,  "wanted_yuno_service",SDF_RD,       "",         "wanted yuno service"),
SDATA (DTP_STRING,  "remote_yuno_role", SDF_RD,         "",         "confirmed remote yuno role"),
SDATA (DTP_STRING,  "remote_yuno_name", SDF_RD,         "",         "confirmed remote yuno name"),
SDATA (DTP_STRING,  "remote_yuno_service",SDF_RD,       "",         "confirmed remote yuno service"),
SDATA (DTP_STRING,  "url",              SDF_PERSIST,    "",         "Url to connect"),
SDATA (DTP_STRING,  "jwt",              SDF_PERSIST|SDF_SECRET,    "",         "JWT"),// TODO persist???!!!
SDATA (DTP_STRING,  "cert_pem",         SDF_PERSIST,    "",         "SSL server certification, PEM str format"),
SDATA (DTP_JSON,    "extra_info",       SDF_RD,         "{}",       "dict data set by user, added to the identity card msg."),
SDATA (DTP_INTEGER, "timeout_idack",    SDF_RD,         "5000",     "timeout waiting idAck"),
SDATA (DTP_INTEGER, "timeout_link_lost",SDF_WR|SDF_PERSIST,"0",     "Milliseconds with no session with the remote yuno, from the start too, to say the alert link_lost of this yuno (the agent of the node lists it and mails it). It is over when the session is open. 0: no alert"),
SDATA (DTP_BOOLEAN, "verify_operator",  SDF_RD,         "0",        "Verify the operator of each request of the server: its __operator_assertion__, a token the server signed for THIS node (aud = its node uuid), verified by this yuno's C_AUTHZ (assertion_jwks); its sub becomes the __username__ (refused if invalid); a request without one is of service_principal. Off: the __username__ the server says is taken, as up to 7.30.5"),
SDATA (DTP_STRING,  "service_principal",SDF_RD,         "",         "With verify_operator, the __username__ of a request of the server that carries no operator assertion (a request of the server itself, a scheduled one). Empty: such a request is refused"),
SDATA (DTP_BOOLEAN, "refuse_server_requests",SDF_RD,     "0",        "This link serves no command and no stats request of its server (EV_MT_COMMAND, EV_MT_STATS): each is answered with the refusal, ONE warning per session. False (default): the server of the link runs any command, and reads and resets the stats, of any service of this yuno, which the link to the yuno's agent and the agent's link to its control center need. Set it true in the kw of a link to a yuno that must not command this one (a gate's link to a central). Set in the config only"),
SDATA (DTP_POINTER, "subscriber",       0,              0,          "subscriber of output-events. If null then subscriber is the parent"),
SDATA_END()
};

/*---------------------------------------------*
 *      GClass trace levels
 *  HACK strict ascendant value!
 *  required paired correlative strings
 *  in s_user_trace_level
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
    const char *remote_yuno_name;
    const char *remote_yuno_role;
    const char *remote_yuno_service;
    hgobj gobj_timer;
    BOOL verify_operator;
    BOOL inform_on_close;
    BOOL tells_yuno_status; // subscribed to EV_YUNO_STATUS of the yuno, in this session
    BOOL tells_log_errors;  // the same, to EV_LOG_ERRORS of its default service
    BOOL inside_on_open;    // TODO review,not used
                            // avoid duplicates, no subscriptions while in on_open,
                            // they will send in resend_subscriptions
    BOOL closing_logged;    // "Transport closing" was logged in this session
    BOOL play_pause_refusal_logged; // a play/pause of the yuno was refused in this session
    BOOL refuse_server_requests;
    BOOL server_request_refusal_logged; // a command or a stats of the server was refused in this session
    uint64_t t_event_refused;       // msectimer, the brake of refuse_server_event()
    unsigned long events_refused;   // refused and not said since the last warning
    uint64_t t_subscription_refused;        // msectimer, the brake of ac_subscription_refused()
    unsigned long subscriptions_refused;    // refused and not said since the last warning
    char *id_refusal;       // why the remote refused the identity card, said at the close
    hgobj gobj_timer_lost;  // of timeout_link_lost, made when it is set
    time_t link_down_since; // no session since then, 0: in session, or stopped
    BOOL link_lost_said;    // the alert link_lost of the yuno is on

} PRIVATE_DATA;





                    /******************************
                     *      Framework Methods
                     ******************************/




/***************************************************************************
 *      Framework Method
 ***************************************************************************/
PRIVATE void mt_create(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->gobj_timer = gobj_create_pure_child(gobj_name(gobj), C_TIMER, 0, gobj);

    SET_PRIV(remote_yuno_name,          gobj_read_str_attr)
    SET_PRIV(remote_yuno_role,          gobj_read_str_attr)
    SET_PRIV(remote_yuno_service,       gobj_read_str_attr)
    SET_PRIV(verify_operator,           gobj_read_bool_attr)
    SET_PRIV(refuse_server_requests,    gobj_read_bool_attr)
    gobj_write_str_attr(gobj, "wanted_yuno_name", priv->remote_yuno_name?priv->remote_yuno_name:"");
    gobj_write_str_attr(gobj, "wanted_yuno_role", priv->remote_yuno_role?priv->remote_yuno_role:"");
    gobj_write_str_attr(gobj, "wanted_yuno_service", priv->remote_yuno_service?priv->remote_yuno_service:"");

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
}

/***************************************************************************
 *      Framework Method writing
 ***************************************************************************/
PRIVATE void mt_writing(hgobj gobj, const char *path)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    IF_EQ_SET_PRIV(remote_yuno_name,        gobj_read_str_attr)
    ELIF_EQ_SET_PRIV(remote_yuno_role,      gobj_read_str_attr)
    ELIF_EQ_SET_PRIV(remote_yuno_service,   gobj_read_str_attr)
    END_EQ_SET_PRIV()

    if(strcmp(path, "timeout_link_lost")==0 && priv->link_down_since) {
        time_t since = priv->link_down_since;
        link_is_well(gobj);
        link_is_down(gobj);     // the new time counts from now
        priv->link_down_since = since;
    }
}

/***************************************************************************
 *      Framework Method
 ***************************************************************************/
PRIVATE int mt_start(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_start(priv->gobj_timer);

    hgobj bottom_gobj = gobj_bottom_gobj(gobj);
    if(!bottom_gobj) {
        char schema[32];
        get_url_schema(gobj, gobj_read_str_attr(gobj, "url"), schema, sizeof(schema));
        gclass_name_t gclass_name = comm_prot_get_gclass(schema);

        json_t *kw_prot = json_pack("{s:s, s:s, s:s}",
            "cert_pem", gobj_read_str_attr(gobj, "cert_pem"),
            "url", gobj_read_str_attr(gobj, "url"),
            "jwt", gobj_read_str_attr(gobj, "jwt")
        );

        #ifdef ESP_PLATFORM
            hgobj gobj_bottom = gobj_create_pure_child(
                gobj_name(gobj),
                gclass_name, // C_ESP_TRANSPORT,
                kw_prot,
                gobj
            );
        #endif
        #ifdef __linux__
            hgobj gobj_bottom = gobj_create_pure_child(
                gobj_name(gobj),
                gclass_name,
                kw_prot,
                gobj
            );
        #endif
        gobj_set_bottom_gobj(gobj, gobj_bottom);
    }

    link_is_down(gobj);
    gobj_start(gobj_bottom_gobj(gobj));

    return 0;
}

/***************************************************************************
 *      Framework Method
 ***************************************************************************/
PRIVATE int mt_stop(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    clear_timeout(priv->gobj_timer);
    end_refused_server_events(gobj);    // a yuno that ends hears no close
    link_is_well(gobj);     // a link that is stopped is not lost

    gobj_stop(gobj_bottom_gobj(gobj));

    return 0;
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    GBMEM_FREE(priv->id_refusal)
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
         *  The link is down, or closing (see transport_closing()): answered
         *  at once, as mt_command() does (up to 7.30.26 NULL, "the answer
         *  will come", and none came: the agent's stats-agent
         *  service=controlcenter waited for its timeout, after an ERROR with
         *  a stack).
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
    json_t *jn_ievent_id = build_cli_ievent_request(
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
         *  The link is down, or closing: a state, not a broken contract,
         *  and a peer with a session in this yuno can ask it (command-agent
         *  service=controlcenter). Answered at once: NULL is "the answer will
         *  come", and none would (up to 7.30.26 the caller waited for ever,
         *  after an ERROR with a stack).
         *  The name only (the line carries the parameters), masked: the first
         *  word can be a secret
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
    json_t *jn_ievent_id = build_cli_ievent_request(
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
    if(gobj_current_state(gobj) != ST_SESSION) {
        // The link is down: a state, not a broken contract (up to 7.30.26 an ERROR with a stack)
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_OPERATIONAL,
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
        json_t *jn_ievent_id = build_cli_ievent_request(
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

/***************************************************************************
 *      Framework Method subscription_added
 ***************************************************************************/
PRIVATE int mt_subscription_added(
    hgobj gobj,
    json_t *subs)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    // return 0; // TODO hay algo mal, las subscripciones locales se interpretan como remotas

    if(gobj_current_state(gobj) != ST_SESSION) {
        // on_open will send all subscriptions
        return 0;
    }

    if(!gobj_is_running(gobj)) {
        /*
         *  Stopped, and the close of the transport has not arrived yet (it
         *  keeps the FSM in ST_SESSION so EV_ON_CLOSE is still published):
         *  the transport is stopping and takes nothing. The subscription is
         *  kept, and on_open sends it if this gobj starts again.
         */
        return 0;
    }

    if(priv->inside_on_open) {
        // avoid duplicates of subscriptions
        return 0;
    }

    return send_remote_subscription(gobj, subs);
}

/***************************************************************************
 *      Framework Method subscription_deleted
 ***************************************************************************/
PRIVATE int mt_subscription_deleted(
    hgobj gobj,
    json_t *subs)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(gobj_current_state(gobj) != ST_SESSION) {
        // Nothing to do. On open this subscription will be not sent.
        return 0;
    }

    if(!gobj_is_running(gobj)) {
        /*
         *  Stopped, and the close of the transport has not arrived yet (it
         *  keeps the FSM in ST_SESSION so EV_ON_CLOSE is still published).
         *  Nothing to send: the transport is stopping and takes nothing
         *  ("Event NOT DEFINED in state" from C_WEBSOCKET or C_TCP, up to
         *  7.25.4), and the peer's C_IEVENT_SRV drops every subscription of
         *  the channel when it closes. Same as gobj-js.
         */
        return 0;
    }

    if(priv->inside_on_open) {
        // avoid duplicates of subscriptions
        return 0;
    }

    gobj_event_t event = (gobj_event_t)(size_t)kw_get_int(gobj, subs, "event", 0, KW_REQUIRED);
    if(is_local_subscription(gobj, event)) {
        return 0;
    }

    /*
     *  The three of them are OPTIONAL, and a subscription that set none
     *  carries json_null() in each (subscription_desc declares them
     *  DTP_JSON with a null default), so KW_REQUIRED logged an error per
     *  key per subscription. And `__filter__` is ANY json -- the callers
     *  pass a LIST of alternatives -- so reading it with the dict-only
     *  reader dropped it silently and the resent subscription lost its
     *  filter.
     */
    json_t *__config__ = kw_get_dict(gobj, subs, "__config__", 0, 0);
    json_t *__global__ = kw_get_dict(gobj, subs, "__global__", 0, 0);
    json_t *__filter__ = kw_get_dict_value(gobj, subs, "__filter__", 0, 0);
    const char *__service__ = kw_get_str(gobj, subs, "__service__", "", 0);
    hgobj subscriber = (hgobj)(size_t)kw_get_int(gobj, subs, "subscriber", 0, KW_REQUIRED);

    /*
     *      __REQUEST__ __MESSAGE__
     */
    json_t *kw = json_object();
    if(!empty_json(__config__)) {
        json_object_set(kw, "__config__", __config__);
    }
    if(!empty_json(__global__)) {
        json_object_set(kw, "__global__", __global__);
    }
    if(!empty_json(__filter__)) {
        json_object_set(kw, "__filter__", __filter__);
    }
    json_t *jn_ievent_id = build_cli_ievent_request(
        gobj,
        gobj_name(subscriber),
        __service__
    );

    msg_iev_push_stack(
        gobj,
        kw,         // not owned
        IEVENT_STACK_ID,
        jn_ievent_id   // owned
    );

    msg_iev_set_msg_type(gobj, kw, "__unsubscribing__");

    return send_static_iev(gobj, event, kw, gobj);
}




                    /***************************
                     *      Local methods
                     ***************************/




/***************************************************************************
 *  __MESSAGE__
 ***************************************************************************/
PRIVATE json_t *build_cli_ievent_request(
    hgobj gobj,
    const char *src_service,
    const char *dst_service
)
{
    if(empty_string(dst_service)) {
        dst_service = gobj_read_str_attr(gobj, "wanted_yuno_service");
    }
    json_t *jn_ievent_chain = json_pack("{s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s}",
        "dst_yuno", gobj_read_str_attr(gobj, "wanted_yuno_name"),
        "dst_role", gobj_read_str_attr(gobj, "wanted_yuno_role"),
        "dst_service", dst_service,

        "src_yuno", gobj_yuno_name(),
        "src_role", gobj_yuno_role(),
        "src_service", src_service,

        "user", gobj_read_str_attr(gobj_yuno(), "__username__"),
        "host", get_hostname()
    );
    return jn_ievent_chain;
}

/***************************************************************************
 *  send our identity card if iam client
 *  we only send the identity card in static routes!
 ***************************************************************************/
PRIVATE int send_identity_card(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    BOOL playing = gobj_is_playing(gobj_yuno());
    const char *yuno_version = gobj_read_str_attr(gobj_yuno(), "yuno_version");
    const char *yuno_release = gobj_read_str_attr(gobj_yuno(), "yuno_release");
    const char *yuno_tag = gobj_read_str_attr(gobj_yuno(), "yuno_tag");
    json_int_t launch_id = gobj_read_integer_attr(gobj_yuno(), "launch_id");
    json_t *kw_identity_card = json_pack(
        "{s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:b, s:i, s:i, s:s, s:s, s:I, s:s, s:s, s:b, s:b, s:b}",
        "yuno_role", gobj_yuno_role(),
        "yuno_id", gobj_yuno_id(),
        "yuno_name", gobj_yuno_name(),
        "yuno_tag", yuno_tag?yuno_tag:"",
        "yuno_version", yuno_version?yuno_version:"",
        "yuno_release", yuno_release?yuno_release:"",
        "yuneta_version", YUNETA_VERSION,
        "playing", playing,
        "pid", (int)getpid(),
        "watcher_pid", (int)gobj_read_integer_attr(gobj_yuno(), "watcher_pid"),
        "jwt", gobj_read_str_attr(gobj, "jwt"),
        "username", gobj_read_str_attr(gobj_yuno(), "__username__"),
        "launch_id", launch_id,
        "yuno_startdate", gobj_read_str_attr(gobj_yuno(), "start_date"),
        "id", node_uuid(),
        "knows_operator_identity", 1,   // takes __operator_jwt__ out of each request (7.30.6+)
        "knows_operator_assertion", 1,  // and __operator_assertion__, verified for this node (7.30.9+)
        "takes_subscription_refusals", 1    // EV_SUBSCRIPTION_REFUSED (7.45.0+)
    );

    json_t *jn_required_services = gobj_read_json_attr(gobj_yuno(), "required_services");
    if(jn_required_services) {
        json_object_set(kw_identity_card, "required_services", jn_required_services);
    } else {
        json_object_set_new(kw_identity_card, "required_services", json_array());
    }

    json_t *jn_extra_info = gobj_read_json_attr(gobj, "extra_info");
    if(jn_extra_info) {
        // Additional information that can be added by the user,
        // to attach to the business card.
        // I am not going to allow modifying the yuno's own data
        // Only update missing
        json_object_update_missing(kw_identity_card, jn_extra_info);
    }

    /*
     *      __REQUEST__ __MESSAGE__
     */
    json_t *jn_ievent_id = build_cli_ievent_request(
        gobj,
        gobj_name(gobj),
        0
    );
    msg_iev_push_stack(
        gobj,
        kw_identity_card,         // not owned
        IEVENT_STACK_ID,
        jn_ievent_id   // owned
    );

    msg_iev_set_msg_type(gobj, kw_identity_card, "__identity__");

    set_timeout(priv->gobj_timer, gobj_read_integer_attr(gobj, "timeout_idack"));

    return send_static_iev(
        gobj,
        EV_IDENTITY_CARD,
        kw_identity_card,
        gobj
    );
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
 *  No session from now: the alert link_lost comes after timeout_link_lost
 ***************************************************************************/
PRIVATE void link_is_down(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    time(&priv->link_down_since);
    json_int_t timeout = gobj_read_integer_attr(gobj, "timeout_link_lost");
    if(timeout <= 0) {
        return;
    }
    if(!priv->gobj_timer_lost) {
        priv->gobj_timer_lost = gobj_create_pure_child("link_lost", C_TIMER, 0, gobj);
    }
    set_timeout(priv->gobj_timer_lost, timeout);
}

/***************************************************************************
 *  In session, or stopped: the alert is over
 ***************************************************************************/
PRIVATE void link_is_well(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->link_down_since = 0;
    if(priv->gobj_timer_lost) {
        clear_timeout(priv->gobj_timer_lost);
    }
    if(priv->link_lost_said) {
        priv->link_lost_said = FALSE;
        gobj_send_event(gobj_yuno(), EV_YUNO_ALERT, json_pack("{s:b, s:s, s:s}",
            "alert", 0,
            "why", "link_lost",
            "id", gobj_name(gobj)
        ), gobj);
    }
}

/***************************************************************************
 *  TRUE when the transport below can carry nothing more: the server closed
 *  (a WebSocket Close, or a protocol error, puts C_WEBSOCKET in
 *  ST_DISCONNECTED at once, and so does C_PROT_TCP4H's), while the
 *  EV_ON_CLOSE that ends this session comes when the connection ends: a
 *  client waits for the server to end it, or for its `timeout_close`. Up to
 *  7.30.26 what was sent in between was "Event NOT DEFINED in state" in the
 *  transport, an ERROR with a stack, and lost.
 ***************************************************************************/
PRIVATE BOOL transport_closing(hgobj gobj)
{
    hgobj below_gobj = gobj_bottom_gobj(gobj);
    if(!below_gobj) {
        return FALSE;
    }
#ifdef __linux__
    if(gobj_typeof_gclass(below_gobj, C_IOGATE)) {
        /*
         *  A C_IOGATE stays in ST_IDLE: it sends through an opened channel,
         *  and the transport is the bottom of that channel (the agent's link
         *  to the control center). Closing when every opened channel's is.
         */
        BOOL closing = FALSE;
        hgobj channel = gobj_first_child(below_gobj);
        while(channel) {
            if(gobj_typeof_gclass(channel, C_CHANNEL) &&
                    !gobj_is_disabled(channel) &&
                    gobj_read_bool_attr(channel, "opened")) {
                hgobj transport = gobj_bottom_gobj(channel);
                if(!transport || !gobj_in_this_state(transport, ST_DISCONNECTED)) {
                    return FALSE;
                }
                closing = TRUE;
            }
            channel = gobj_next_child(channel);
        }
        return closing;
    }
#endif
    return gobj_in_this_state(below_gobj, ST_DISCONNECTED);
}

/***************************************************************************
 *  Route must be connected
 *  A transport that is closing takes nothing: what goes to it is dropped
 *  with one WARNING per session (see transport_closing())
 ***************************************************************************/
PRIVATE int send_static_iev(
    hgobj gobj,
    gobj_event_t event,
    json_t *kw, // owned and serialized,
    hgobj src
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    hgobj below_gobj = gobj_bottom_gobj(gobj);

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
        kw  // owned and serialized
    );
    if(!gbuf) {
        // error already logged
        return -1;
    }
    if(event == EV_IDENTITY_CARD) {
        gbuffer_set_secret(gbuf, TRUE);     // it carries the jwt: no dump of the traffic shows it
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

/***************************************************************************
 *  A subscription that does not go to the remote yuno: to all the events, or
 *  to an event of the link itself (EV_ON_OPEN, EV_ON_CLOSE...). Only this
 *  gobj publishes those: one that comes from the server is refused.
 *
 *  Up to 7.44.5 a subscription to all the events was refused when the
 *  session was open (gobj_subscribe_event() gave NULL, with no log), and not
 *  when the link was down. And one to EV_ON_OPEN went to the server.
 ***************************************************************************/
PRIVATE BOOL is_local_subscription(hgobj gobj, gobj_event_t event)
{
    return empty_string(event) || gobj_has_output_event(gobj, event, 0);
}

/***************************************************************************
 *  send subscription
 ***************************************************************************/
PRIVATE int send_remote_subscription(
    hgobj gobj,
    json_t *subs
)
{
    // const char *event
    gobj_event_t event = (gobj_event_t)(size_t)kw_get_int(gobj, subs, "event", 0, KW_REQUIRED);
    if(is_local_subscription(gobj, event)) {
        return 0;
    }
    /*
     *  The three of them are OPTIONAL, and a subscription that set none
     *  carries json_null() in each (subscription_desc declares them
     *  DTP_JSON with a null default), so KW_REQUIRED logged an error per
     *  key per subscription. And `__filter__` is ANY json -- the callers
     *  pass a LIST of alternatives -- so reading it with the dict-only
     *  reader dropped it silently and the resent subscription lost its
     *  filter.
     */
    json_t *__config__ = kw_get_dict(gobj, subs, "__config__", 0, 0);
    json_t *__global__ = kw_get_dict(gobj, subs, "__global__", 0, 0);
    json_t *__filter__ = kw_get_dict_value(gobj, subs, "__filter__", 0, 0);
    const char *__service__ = kw_get_str(gobj, subs, "__service__", "", 0);
    hgobj subscriber = (hgobj)(size_t)kw_get_int(gobj, subs, "subscriber", 0, KW_REQUIRED);

    /*
     *      __REQUEST__ __MESSAGE__
     */
    json_t *kw = json_object();
    if(!empty_json(__config__)) {
        json_object_set(kw, "__config__", __config__);
    }
    if(!empty_json(__global__)) {
        json_object_set(kw, "__global__", __global__);
    }
    if(!empty_json(__filter__)) {
        json_object_set(kw, "__filter__", __filter__);
    }
    json_t *jn_ievent_id = build_cli_ievent_request(
        gobj,
        gobj_name(subscriber),
        __service__
    );

    msg_iev_push_stack(
        gobj,
        kw,         // not owned
        IEVENT_STACK_ID,
        jn_ievent_id   // owned
    );

    msg_iev_set_msg_type(gobj, kw, "__subscribing__");

    return send_static_iev(gobj, event, kw, gobj);
}

/***************************************************************************
 *  The operator of a request of the server, in its `__username__`.
 *
 *  A controlcenter that forwards a command of an operator to an agent says
 *  who asks in `__username__`, and the agent's authz reads it: so the agent
 *  trusts the controlcenter to tell the truth. With `verify_operator` it
 *  is told by a signature instead: the request carries an operator
 *  assertion (`__operator_assertion__`), a short token the controlcenter
 *  signs for THIS node -- its `aud` is this node's uuid -- naming the
 *  operator it authenticated. This yuno's C_AUTHZ verifies it (the keys of
 *  `assertion_jwks`, never those of a login; the audience; a short life),
 *  and its `sub` is the `__username__`, whatever the request said. The
 *  operator's own login token never leaves the controlcenter, and an
 *  assertion taken from one node is good on no other. A request with no
 *  assertion is of `service_principal` (a command of the controlcenter
 *  itself, a step of a scenario); with no `service_principal`, it is
 *  refused. A bad assertion is refused, never taken as "none".
 *
 *  The assertion is taken out of the request in every case, verified or
 *  not, and so is the `__operator_jwt__` of 7.30.6-7.30.8 (an operator's
 *  login token, never sent: it would be valid at the controlcenter too):
 *  they are credentials, and nothing below this gobj (a command, its
 *  audit) has to see them.
 *
 *  Returns 0, or -1 with the reason in `refusal` (said here, a WARNING).
 ***************************************************************************/
PRIVATE int set_operator_of_request(
    hgobj gobj,
    json_t *iev_kw,
    char *refusal,
    size_t refusal_size
) {
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_object_del(iev_kw, "__operator_jwt__");

    json_t *jn_assertion = json_object_get(iev_kw, "__operator_assertion__");
    if(jn_assertion) {
        json_incref(jn_assertion);
        json_object_del(iev_kw, "__operator_assertion__");
    }

    if(!priv->verify_operator) {
        JSON_DECREF(jn_assertion)
        return 0;
    }

    int ret = 0;
    if(!jn_assertion) {
        const char *principal = gobj_read_str_attr(gobj, "service_principal");
        if(empty_string(principal)) {
            snprintf(refusal, refusal_size, "%s", "A request without the assertion of its operator");
            ret = -1;
        } else {
            json_object_set_new(iev_kw, "__username__", json_string(principal));
        }
    } else if(!json_is_string(jn_assertion) || empty_string(json_string_value(jn_assertion))) {
        snprintf(refusal, refusal_size, "%s", "The assertion of the operator is not a string");
        ret = -1;
    } else {
#ifdef ESP_PLATFORM
        hgobj gobj_authz = NULL;    // the ESP32 port has no C_AUTHZ
#else
        hgobj gobj_authz = gobj_find_service_by_gclass(C_AUTHZ, FALSE);
#endif
        const char *audience = node_uuid();
        if(!gobj_authz) {
            snprintf(refusal, refusal_size, "%s", "No C_AUTHZ to verify the assertion of the operator");
            ret = -1;
        } else if(empty_string(audience)) {
            // without one, verify_jwt would check a login token instead
            snprintf(refusal, refusal_size, "%s", "No node uuid to verify the assertion of the operator for");
            ret = -1;
        } else {
            json_t *jn_resp = gobj_local_method(
                gobj_authz,
                "verify_jwt",
                json_pack("{s:O, s:s}",
                    "jwt", jn_assertion,
                    "audience", audience
                ),
                gobj
            );
            if(kw_get_int(gobj, jn_resp, "result", -1, 0) < 0) {
                snprintf(refusal, refusal_size, "The assertion of the operator is refused: %s",
                    kw_get_str(gobj, jn_resp, "comment", "", 0)
                );
                ret = -1;
            } else {
                json_object_set_new(iev_kw, "__username__",
                    json_string(kw_get_str(gobj, jn_resp, "username", "", 0))
                );
            }
            JSON_DECREF(jn_resp)
        }
    }
    JSON_DECREF(jn_assertion)

    if(ret < 0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_AUTH,
            "msg",          "%s", "Request of the server refused: its operator is not verified",
            "refusal",      "%s", refusal,
            "username",     "%s", kw_get_str(gobj, iev_kw, "__username__", "", 0),
            NULL
        );
    }
    return ret;
}

/***************************************************************************
 *  Only the link to the yuno's own agent plays and pauses the yuno.
 *  It is told apart by the role it was CONFIGURED to reach
 *  (wanted_yuno_role, taken from the config's remote_yuno_role at create),
 *  never by the peer's: the identity card ack overwrites remote_yuno_role
 *  with what the server says. The agent writes this role in the link it
 *  gives every yuno it launches. Any other link configured to reach a
 *  yuneta_agent passes too (a tool that links to the agent of a node): it
 *  is an agent all the same.
 ***************************************************************************/
PRIVATE BOOL is_link_to_my_agent(hgobj gobj)
{
    const char *wanted_role = gobj_read_str_attr(gobj, "wanted_yuno_role");
    return (wanted_role && strcmp(wanted_role, ROLE_OF_THE_AGENT)==0)? TRUE:FALSE;
}

/***************************************************************************
 *  A play/pause of the yuno by a link that is not the one to its agent:
 *  refused, the ack answered with result -1, ONE warning per session
 ***************************************************************************/
PRIVATE int refuse_play_pause(
    hgobj gobj,
    gobj_event_t event,
    gobj_event_t ack_event,
    json_t *kw,
    hgobj src
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->play_pause_refusal_logged) {
        priv->play_pause_refusal_logged = TRUE;
        const char *role = gobj_read_str_attr(gobj, "remote_yuno_role");
        const char *name = gobj_read_str_attr(gobj, "remote_yuno_name");
        role = role?role:"";
        name = name?name:"";
        char shown_role[PEER_NAME_SHOWN];
        char shown_name[PEER_NAME_SHOWN];
        mask_secrets_inline_capped(shown_role, sizeof(shown_role), role, strlen(role));
        mask_secrets_inline_capped(shown_name, sizeof(shown_name), name, strlen(name));
        gobj_log_warning(gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_AUTH,
            "msg",              "%s", "play/pause of the yuno refused: only the link to its agent plays or pauses it",
            "event",            "%s", event,
            "remote_yuno_role", "%s", shown_role,
            "remote_yuno_name", "%s", shown_name,
            "url",              "%s", gobj_read_str_attr(gobj, "url"),
            NULL
        );
    }

    json_t *jn_result = json_pack("{s:i, s:o}",
        "result", -1,
        "comment", json_sprintf(
            "%s: only the link to the yuno's agent plays or pauses the yuno",
            gobj_yuno_role_plus_name()
        )
    );
    json_t *kw2resp = msg_iev_set_back_metadata(
        gobj,
        kw,             // owned, kw request, used to extract ONLY __md_iev__
        jn_result,      // like owned, is returned!
        TRUE            // reverse_dst
    );
    send_static_iev(gobj, ack_event, kw2resp, src);
    return -1;
}

/***************************************************************************
 *  A request whose operator is refused: a command or a stats is answered
 *  with the refusal (the operator reads it), anything else is dropped (the
 *  WARNING is already said). iev_kw owned.
 ***************************************************************************/
PRIVATE int refuse_request(
    hgobj gobj,
    gobj_event_t iev_event,
    json_t *iev_kw,
    const char *refusal
) {
    gobj_event_t answer = NULL;
    if(iev_event == EV_MT_COMMAND) {
        answer = EV_MT_COMMAND_ANSWER;
    } else if(iev_event == EV_MT_STATS) {
        answer = EV_MT_STATS_ANSWER;
    }
    if(!answer) {
        KW_DECREF(iev_kw)
        return -1;  // Error already logged
    }

    json_t *kw_response = build_command_response(
        gobj,
        -1,
        json_sprintf("%s: %s", gobj_yuno_role_plus_name(), refusal),
        0,
        0
    );
    kw_response = msg_iev_set_back_metadata(
        gobj,
        iev_kw,         // owned, used to extract ONLY __md_iev__
        kw_response,    // like owned, is returned
        TRUE            // reverse_dst
    );
    send_static_iev(gobj, answer, kw_response, gobj);
    return -1;
}

/***************************************************************************
 *  An event of the server that no subscriber of this link takes in its
 *  current state: the event is dropped, and the channel stays. Said at
 *  most once per REFUSED_LOG_INTERVAL_MS,
 *  `suppressed` the ones not said since; the rest are said at the end.
 *  The same rule as C_IOGATE. Up to 7.44.5 each one was an "Event NOT
 *  DEFINED in state", an ERROR with a stack, in the subscriber.
 ***************************************************************************/
PRIVATE void refuse_server_event(
    hgobj gobj,
    gobj_event_t iev_event,
    hgobj subscriber
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->t_event_refused && !test_msectimer(priv->t_event_refused)) {
        priv->events_refused++;
        return;
    }

    gobj_log_warning(gobj, 0,
        "function",         "%s", __FUNCTION__,
        "msgset",           "%s", MSGSET_PROTOCOL,
        "msg",              "%s", "event of the server the yuno does not take now, dropped",
        "event",            "%s", iev_event,
        "subscriber",       "%s", gobj_short_name(subscriber),
        "subscriber_state", "%s", gobj_current_state(subscriber),
        "url",              "%s", gobj_read_str_attr(gobj, "url"),
        "suppressed",       "%lu", priv->events_refused,
        NULL
    );
    priv->t_event_refused = start_msectimer(REFUSED_LOG_INTERVAL_MS);
    priv->events_refused = 0;
}

/***************************************************************************
 *  The session ended, or the link stops: the refusals that were not said
 *  are said, once, and the next session starts again. The same for the
 *  subscriptions the server refused
 ***************************************************************************/
PRIVATE void end_refused_server_events(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->events_refused > 0) {
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", "Events of the server dropped, not said",
            "not_said",     "%lu", priv->events_refused,
            NULL
        );
    }
    priv->t_event_refused = 0;
    priv->events_refused = 0;

    if(priv->subscriptions_refused > 0) {
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", "Subscriptions refused by the server, not said",
            "not_said",     "%lu", priv->subscriptions_refused,
            NULL
        );
    }
    priv->t_subscription_refused = 0;
    priv->subscriptions_refused = 0;
}

/***************************************************************************
 *  A text of a frame of the server, "" if there is none. Another type is
 *  the fault of the server: a WARNING, not the ERROR with a stack of
 *  kw_get_str()
 ***************************************************************************/
PRIVATE const char *get_text_of_server(hgobj gobj, json_t *kw, const char *key)
{
    json_t *jn_text = json_object_get(kw, key);
    if(json_is_string(jn_text)) {
        return json_string_value(jn_text);
    }
    if(!json_absent(jn_text)) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", "A field of the server is not a string, ignored",
            "field",        "%s", key,
            "url",          "%s", gobj_read_str_attr(gobj, "url"),
            NULL
        );
    }
    return "";
}

/***************************************************************************
 *  resend subscriptions
 ***************************************************************************/
PRIVATE int resend_subscriptions(hgobj gobj)
{
    json_t *dl_subs = gobj_find_subscriptions(gobj, NULL, NULL, NULL);

    size_t idx; json_t *subs;
    json_array_foreach(dl_subs, idx, subs) {
        if(gobj_current_state(gobj) != ST_SESSION) {
            break;  // a send closed the session: the next one sends them all
        }
        send_remote_subscription(gobj, subs);
    }
    json_decref(dl_subs);
    return 0;
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_on_open(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    /*
     *  Static route
     *  Send our identity card as iam client
     */
    send_identity_card(gobj);

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_on_close(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    clear_timeout(priv->gobj_timer);    // closed before the answer to the identity card
    priv->closing_logged = FALSE;
    priv->play_pause_refusal_logged = FALSE;
    priv->server_request_refusal_logged = FALSE;
    end_refused_server_events(gobj);
    if(priv->tells_yuno_status) {
        priv->tells_yuno_status = FALSE;
        gobj_unsubscribe_event(gobj_yuno(), EV_YUNO_STATUS, 0, gobj);
    }
    if(priv->tells_log_errors) {
        priv->tells_log_errors = FALSE;
        if(gobj_default_service()) {    // destroyed, its subscriptions went with it
            gobj_unsubscribe_event(gobj_default_service(), EV_LOG_ERRORS, 0, gobj);
        }
    }

    /*
     *  Route (channel) close.
     */
    if(priv->inform_on_close) {
        /*
         *  We had a real session (EV_ON_OPEN was published) and the
         *  channel just dropped.  Tell the subscribers — backend FSMs
         *  need this to reset their state.  inform_on_close is
         *  one-shot: re-armed by ac_identity_card_ack on the next
         *  successful open.
         */
        priv->inform_on_close = FALSE;
        if(gobj_is_running(gobj)) {
            link_is_down(gobj);
        }
        json_t *kw_on_close = json_pack("{s:s, s:s, s:s}",
            "remote_yuno_name", gobj_read_str_attr(gobj, "remote_yuno_name"),
            "remote_yuno_role", gobj_read_str_attr(gobj, "remote_yuno_role"),
            "remote_yuno_service", gobj_read_str_attr(gobj, "remote_yuno_service")
        );

        gobj_publish_event(gobj, EV_ON_CLOSE, kw_on_close);
    } else {
        /*
         *  Channel closed BEFORE EV_ON_OPEN ever fired — typical
         *  causes: bad TLS cert, port closed, backend not running,
         *  firewall.  Framework policy is to keep retrying forever
         *  while the gobj is running (the operator may fix the issue
         *  at any time, the retry counter ends up in the logs and
         *  triggers monitors), so we do NOT stop and we do NOT
         *  publish EV_ON_CLOSE (would break the EV_ON_OPEN→EV_ON_CLOSE
         *  FSM contract on subscribers that only handle close in
         *  their connected state).  Instead we publish EV_ON_OPEN_ERROR,
         *  declared with EVF_NO_WARN_SUBS so backend FSMs that don't
         *  care don't trip the no-subscribers warning.  Interactive
         *  frontends (e.g. browser GUIs) opt in.  Mirrors the
         *  WebSocket browser API split: .onopen / .onclose / .onerror.
         *
         *  log_warning leaves a precise per-attempt trace so monitors
         *  (logcenter et al.) can alert on it — the framework retries
         *  forever, and without this line a misconfigured backend
         *  would be silent in the operational logs.
         */
        json_t *kw_on_open_error = json_pack("{s:s, s:s, s:s}",
            "remote_yuno_name", gobj_read_str_attr(gobj, "remote_yuno_name"),
            "remote_yuno_role", gobj_read_str_attr(gobj, "remote_yuno_role"),
            "remote_yuno_service", gobj_read_str_attr(gobj, "remote_yuno_service")
        );

        if(priv->id_refusal) {
            /*
             *  The remote answered and refused us: its reason says what
             *  to do (e.g. accept-node in the control center), and a
             *  bare "cannot open connection" sends the reader to the
             *  network instead.
             */
            gobj_log_warning(gobj, 0,
                "msgset",               "%s", MSGSET_CONNECT_DISCONNECT,
                "msg",                  "%s", "EV_ON_OPEN_ERROR: the remote yuno REFUSED this one, the reason in 'refusal'",
                "refusal",              "%s", priv->id_refusal,
                "remote_yuno_name",     "%s", gobj_read_str_attr(gobj, "remote_yuno_name"),
                "remote_yuno_role",     "%s", gobj_read_str_attr(gobj, "remote_yuno_role"),
                "remote_yuno_service",  "%s", gobj_read_str_attr(gobj, "remote_yuno_service"),
                "url",                  "%s", gobj_read_str_attr(gobj, "url"),
                NULL
            );
            json_object_set_new(kw_on_open_error, "comment", json_string(priv->id_refusal));
            GBMEM_FREE(priv->id_refusal)
        } else {
            gobj_log_warning(gobj, 0,
                "msgset",               "%s", MSGSET_CONNECT_DISCONNECT,
                "msg",                  "%s", "EV_ON_OPEN_ERROR: cannot open connection",
                "remote_yuno_name",     "%s", gobj_read_str_attr(gobj, "remote_yuno_name"),
                "remote_yuno_role",     "%s", gobj_read_str_attr(gobj, "remote_yuno_role"),
                "remote_yuno_service",  "%s", gobj_read_str_attr(gobj, "remote_yuno_service"),
                "url",                  "%s", gobj_read_str_attr(gobj, "url"),
                NULL
            );
        }

        gobj_publish_event(gobj, EV_ON_OPEN_ERROR, kw_on_open_error);
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  timeout_link_lost with no session
 ***************************************************************************/
PRIVATE int ac_link_lost(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(src == priv->gobj_timer_lost && priv->link_down_since && !priv->link_lost_said &&
            gobj_has_event(gobj_yuno(), EV_YUNO_ALERT, 0)) {
        const char *role = gobj_read_str_attr(gobj, "wanted_yuno_role");
        char since[90];
        t2timestamp(since, sizeof(since), priv->link_down_since, TRUE);
        priv->link_lost_said = TRUE;
        gobj_send_event(gobj_yuno(), EV_YUNO_ALERT, json_pack("{s:b, s:s, s:s, s:o}",
            "alert", 1,
            "why", "link_lost",
            "id", gobj_name(gobj),
            "detail", json_sprintf("no session with '%s' since %s",
                empty_string(role)? gobj_name(gobj) : role, since)
        ), gobj);
    }
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_timeout_wait_idAck(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(src == priv->gobj_timer_lost) {
        return ac_link_lost(gobj, event, kw, src);
    }

    // TODO by here it fails
    gobj_send_event(gobj_bottom_gobj(gobj), EV_DROP, 0, gobj);

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_identity_card_ack(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*---------------------------------------*
     *  Clear timeout
     *---------------------------------------*/
    clear_timeout(priv->gobj_timer);

    /*---------------------------------------*
     *  Update remote values
     *---------------------------------------*/
    /*
     *  Here is the end point of the request.
     *  Don't pop the request, because in the
     *  the event can be publishing to more users.
     */
    /*
     *      __RESPONSE__ __MESSAGE__
     */
    json_t *jn_ievent_id = msg_iev_get_stack(gobj, kw, IEVENT_STACK_ID, TRUE);
    const char *src_yuno = kw_get_str(gobj, jn_ievent_id, "src_yuno", "", 0);
    const char *src_role = kw_get_str(gobj, jn_ievent_id, "src_role", "", 0);
    const char *src_service = kw_get_str(gobj, jn_ievent_id, "src_service", "", 0);
    gobj_write_str_attr(gobj, "remote_yuno_name", src_yuno);
    gobj_write_str_attr(gobj, "remote_yuno_role", src_role);
    gobj_write_str_attr(gobj, "remote_yuno_service", src_service);

    // WARNING comprueba result, ahora puede venir negativo
    int result = kw_get_int(gobj, kw, "result", -1, 0);
    if(result < 0) {
        /*
         *  The reason is the peer's text, logged at every retry: capped.
         *  gbmem_strndup() copies exactly n bytes (it is not libc's
         *  strndup), so n is the length of the text, at most the cap.
         */
        const char *comment = get_text_of_server(gobj, kw, "comment");
        const char *reason = empty_string(comment)? "the remote gave no reason" : comment;
        GBMEM_FREE(priv->id_refusal)
        priv->id_refusal = gbmem_strndup(reason, strnlen(reason, 256));
        gobj_send_event(gobj_bottom_gobj(gobj), EV_DROP, 0, gobj);

        gobj_publish_event(gobj, EV_ON_ID_NAK, kw_incref(kw));

    } else {
        json_t *jn_data = kw_get_dict_value(gobj, kw, "data", 0, 0);

        gobj_change_state(gobj, ST_SESSION);

        priv->inform_on_close = TRUE;
        link_is_well(gobj);

        json_t *kw_on_open = json_pack("{s:s, s:s, s:s, s:O}",
            "remote_yuno_name", gobj_read_str_attr(gobj, "remote_yuno_name"),
            "remote_yuno_role", gobj_read_str_attr(gobj, "remote_yuno_role"),
            "remote_yuno_service", gobj_read_str_attr(gobj, "remote_yuno_service"),
            "data", jn_data?jn_data:json_null()
        );
        if(kw_get_bool(gobj, kw, "takes_node_alerts", 0, 0)) {
            json_object_set_new(kw_on_open, "takes_node_alerts", json_true());
        }
        if(kw_get_bool(gobj, kw, "takes_log_errors", 0, 0)) {
            json_object_set_new(kw_on_open, "takes_log_errors", json_true());
        }
        if(kw_get_bool(gobj, kw, "takes_store_key_copies", 0, 0)) {
            json_object_set_new(kw_on_open, "takes_store_key_copies", json_true());
        }

        gobj_publish_event(gobj, EV_ON_OPEN, kw_on_open);

        if(gobj_current_state(gobj) != ST_SESSION) {
            KW_DECREF(kw);
            return 0;   // closed by who was told of the session: nothing to send in it
        }

        /*
         *  Resend subscriptions
         */
        resend_subscriptions(gobj);

        /*
         *  The agent takes the status of its yunos: the one of now, and each
         *  change from now on. A program with no yuno_id is not a yuno of
         *  the agent (ycommand, ystats, ybatch...): it has nothing to tell
         */
        if(is_link_to_my_agent(gobj) &&
                !empty_string(gobj_yuno_id()) &&
                kw_get_bool(gobj, kw, "takes_yuno_status", 0, 0) &&
                gobj_current_state(gobj) == ST_SESSION) {
            gobj_subscribe_event(gobj_yuno(), EV_YUNO_STATUS, 0, gobj);
            priv->tells_yuno_status = TRUE;
            json_t *kw_status = json_object();
            const char *attrs[] = {
                "busy", "busy_why", "busy_detail", "busy_since",
                "health", "health_why", "health_detail", "health_since", "alerts",
                "min_sdk_version", "stores", "saved_secrets", "persistent_attrs_keys_file", 0
            };
            for(int i = 0; attrs[i]; i++) {
                json_object_set(kw_status, attrs[i], gobj_read_attr(gobj_yuno(), attrs[i], gobj));
            }
            gobj_send_event(gobj, EV_YUNO_STATUS, kw_status, gobj);
        }

        /*
         *  And the errors of its node, from the yuno that has them (logcenter)
         */
        if(is_link_to_my_agent(gobj) &&
                !empty_string(gobj_yuno_id()) &&
                kw_get_bool(gobj, kw, "takes_log_errors", 0, 0) &&
                gobj_default_service() &&
                gobj_has_output_event(gobj_default_service(), EV_LOG_ERRORS, EVF_PUBLIC_EVENT) &&
                gobj_current_state(gobj) == ST_SESSION) {
            gobj_subscribe_event(gobj_default_service(), EV_LOG_ERRORS, 0, gobj);
            priv->tells_log_errors = TRUE;
        }
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_on_message(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    gbuffer_t *gbuf = (gbuffer_t *)(uintptr_t)kw_get_int(gobj, kw, "gbuffer", 0, FALSE);

    /*---------------------------------------*
     *  Create inter_event from gbuf
     *---------------------------------------*/
    gbuffer_incref(gbuf);

    gobj_event_t iev_event;
    json_t *iev_kw = iev_create_from_gbuffer(gobj, &iev_event, gbuf, 1);
    if(!iev_kw) {
        // Error already logged: iev_create_from_gbuffer() says what the frame got wrong
        gobj_send_event(gobj_bottom_gobj(gobj), EV_DROP, 0, gobj);
        KW_DECREF(kw)
        return -1;
    }
    if(empty_string(iev_event)) {
        /*
         *  An event no gclass has as public: iev_create_from_gbuffer() said
         *  it, a WARNING with the name and the kw masked, capped -- the only
         *  one that knows the name the frame gave. Up to 7.26.9 the whole kw
         *  was traced here raw. The channel goes.
         */
        gobj_send_event(gobj_bottom_gobj(gobj), EV_DROP, 0, gobj);
        KW_DECREF(iev_kw)
        KW_DECREF(kw)
        return -1;
    }

    /*---------------------------------------*
     *          trace inter_event
     *---------------------------------------*/
    uint32_t trace_level = gobj_trace_level(gobj);
    char prefix[256] = "";  // the faults below trace with it, trace levels or not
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
     *  Before the session the server says one
     *  thing only: EV_IDENTITY_CARD_ACK.
     *  Anything else is the server's fault: a
     *  WARNING, and the channel goes. Up to
     *  7.26.9 a session event went to
     *  mt_inject_event() ("Not in session", an
     *  ERROR) and then here, an ERROR too.
     *-----------------------------------------*/
    if(gobj_current_state(gobj) != ST_SESSION) {
        if(iev_event == EV_IDENTITY_CARD_ACK) {
            int ret = gobj_send_event(gobj, iev_event, iev_kw, gobj);  // iev_kw owned
            KW_DECREF(kw)
            return ret;
        }
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", "event UNKNOWN in not-session state",
            "event",        "%s", iev_event,
            NULL
        );
        trace_inter_event(gobj, prefix, iev_event, iev_kw);
        gobj_send_event(gobj_bottom_gobj(gobj), EV_DROP, 0, gobj);
        KW_DECREF(iev_kw)
        KW_DECREF(kw)
        return -1;
    }

    /*------------------------------------*
     *   Analyze inter_event
     *------------------------------------*/
    const char *msg_type = msg_iev_get_msg_type(gobj, iev_kw);

    /*----------------------------------------*
     *  Get inter-event routing information.
     *----------------------------------------*/
    // C_IEVENT_SRV pushes the stack on every request it sends (EV_PLAY_YUNO too): without it, the peer's fault
    json_t *jn_ievent_id = msg_iev_get_stack(gobj, iev_kw, IEVENT_STACK_ID, TRUE);

    /*----------------------------------------*
     *  Check dst role^name
     *----------------------------------------*/
    /*
     *  The names below are the server's text: masked and capped (a name can
     *  carry what is not a name). Its faults are WARNINGs, as C_IEVENT_SRV
     *  says those of its clients.
     */
    char shown[PEER_NAME_SHOWN];
    const char *iev_dst_role = kw_get_str(gobj, jn_ievent_id, "dst_role", "", 0);
    if(!empty_string(iev_dst_role)) {
        if(strcasecmp(iev_dst_role, gobj_yuno_role())!=0) {
            mask_secrets_inline_capped(shown, sizeof(shown), iev_dst_role, strlen(iev_dst_role));
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PROTOCOL,
                "msg",          "%s", "It's not my role",
                "yuno_role",    "%s", shown,
                "my_role",      "%s", gobj_yuno_role(),
                "event",        "%s", iev_event,
                NULL
            );
            trace_inter_event(gobj, prefix, iev_event, iev_kw);
            gobj_send_event(gobj_bottom_gobj(gobj), EV_DROP, 0, gobj);
            KW_DECREF(iev_kw)
            KW_DECREF(kw)
            return -1;
        }
    }
    const char *iev_dst_yuno = kw_get_str(gobj, jn_ievent_id, "dst_yuno", "", 0);
    if(!empty_string(iev_dst_yuno)) {
        if(strcasecmp(iev_dst_yuno, gobj_yuno_name())!=0) {
            mask_secrets_inline_capped(shown, sizeof(shown), iev_dst_yuno, strlen(iev_dst_yuno));
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PROTOCOL,
                "msg",          "%s", "It's not my name",
                "yuno_name",    "%s", shown,
                "my_name",      "%s", gobj_yuno_name(),
                "event",        "%s", iev_event,
                NULL
            );
            trace_inter_event(gobj, prefix, iev_event, iev_kw);
            gobj_send_event(gobj_bottom_gobj(gobj), EV_DROP, 0, gobj);
            KW_DECREF(iev_kw)
            KW_DECREF(kw)
            return -1;
        }
    }

    /*----------------------------------------*
     *  Check dst service
     *----------------------------------------*/
    const char *iev_dst_service = kw_get_str(gobj, jn_ievent_id, "dst_service", "", 0);
    // TODO de momento pasa todo, multi-servicio.
    // Obligado al servicio acordado en el identity_card.
    // (priv->gobj_service)
    // Puede venir empty si se autoriza a buscar el evento publico en otros servicios

    /*------------------------------------*
     *   Set channel info
     *------------------------------------*/
    json_object_set_new(
        jn_ievent_id,
        "input_service",
        json_string(gobj_name(gobj_parent(gobj)))
    );
    json_object_set_new(
        jn_ievent_id,
        "input_channel",
        json_string(gobj_name(gobj))
    );

    /*------------------------------------*
     *   What this link serves
     *   A command or a stats request of the server runs in the service
     *   the frame names, any of this yuno (__yuno__: shutdown, write-attr,
     *   the traces), for the server of ANY link: the link to the yuno's
     *   agent and the agent's link to its control center are made of that.
     *   A link whose server must not command this yuno (a gate's link to
     *   a central) is configured with `refuse_server_requests`: both
     *   requests are answered with the refusal, whatever service they
     *   name, ONE warning per session. Up to 7.33.0 no link could refuse.
     *------------------------------------*/
    if(priv->refuse_server_requests &&
            (iev_event == EV_MT_COMMAND || iev_event == EV_MT_STATS)) {
        if(!priv->server_request_refusal_logged) {
            priv->server_request_refusal_logged = TRUE;
            const char *role = gobj_read_str_attr(gobj, "remote_yuno_role");
            const char *name = gobj_read_str_attr(gobj, "remote_yuno_name");
            role = role?role:"";
            name = name?name:"";
            char shown_role[PEER_NAME_SHOWN];
            char shown_name[PEER_NAME_SHOWN];
            mask_secrets_inline_capped(shown_role, sizeof(shown_role), role, strlen(role));
            mask_secrets_inline_capped(shown_name, sizeof(shown_name), name, strlen(name));
            gobj_log_warning(gobj, 0,
                "function",         "%s", __FUNCTION__,
                "msgset",           "%s", MSGSET_AUTH,
                "msg",              "%s", "command or stats of the server refused: this link serves none (refuse_server_requests)",
                "event",            "%s", iev_event,
                "remote_yuno_role", "%s", shown_role,
                "remote_yuno_name", "%s", shown_name,
                "url",              "%s", gobj_read_str_attr(gobj, "url"),
                NULL
            );
        }
        refuse_request(
            gobj,
            iev_event,
            iev_kw,     // owned
            "this link serves no command and no stats of its server"
        );
        KW_DECREF(kw)
        return -1;
    }

    /*------------------------------------*
     *   Who asks: the operator
     *------------------------------------*/
    char refusal[256];
    if(set_operator_of_request(gobj, iev_kw, refusal, sizeof(refusal)) < 0) {
        refuse_request(gobj, iev_event, iev_kw, refusal);   // iev_kw owned
        KW_DECREF(kw)
        return -1;
    }

    /*---------------------------------------*
     *          trace inter_event
     *---------------------------------------*/
    if(trace_level) {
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

    /*------------------------------------*
     *   Dispatch event
     *------------------------------------*/
    if(strcasecmp(msg_type, "__subscribing__")==0) {
        /*-----------------------------------*
         *  It's a external subscription
         *-----------------------------------*/
        mask_secrets_inline_capped(shown, sizeof(shown), iev_dst_service, strlen(iev_dst_service));
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", "subscription event ignored, I'm client",
            "service",      "%s", shown,
            "event",        "%s", iev_event,
            NULL
        );
        gobj_send_event(gobj_bottom_gobj(gobj), EV_DROP, 0, gobj);
        KW_DECREF(iev_kw)
        KW_DECREF(kw)
        return -1;

    } else if(strcasecmp(msg_type, "__unsubscribing__")==0) {
        /*-----------------------------------*
         *  It's a external unsubscription
         *-----------------------------------*/
        mask_secrets_inline_capped(shown, sizeof(shown), iev_dst_service, strlen(iev_dst_service));
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", "unsubscription event ignored, I'm client",
            "service",      "%s", shown,
            "event",        "%s", iev_event,
            NULL
        );
        gobj_send_event(gobj_bottom_gobj(gobj), EV_DROP, 0, gobj);
        KW_DECREF(iev_kw)
        KW_DECREF(kw)
        return -1;
    }

    /*-------------------------------------------------------*
     *  The events of this gobj the server may send: its public
     *  ones, and in session not the ack. What the transport says
     *  ITSELF (EV_ON_OPEN, EV_ON_CLOSE, EV_DROP...) is resolved
     *  too when another gclass declares it public (C_PROT_HTTP_SR,
     *  C_POSTGRES), and was published to the subscribers as if it
     *  came from here, with the kw the server chose; the ack in
     *  session was "Event NOT DEFINED in state", an ERROR the
     *  server provoked. The channel stays: a WARNING, the frame
     *  dropped.
     *-------------------------------------------------------*/
    if(gobj_has_event(gobj, iev_event, 0) &&
            (!gobj_has_event(gobj, iev_event, EVF_PUBLIC_EVENT) ||
            iev_event == EV_IDENTITY_CARD_ACK)) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", "event of the transport itself, or out of its place, refused",
            "event",        "%s", iev_event,
            NULL
        );
        KW_DECREF(iev_kw)
        KW_DECREF(kw)
        return -1;
    }

    /*-------------------------------------------------------*
     *  Filter public events of this gobj
     *-------------------------------------------------------*/
    if(gobj_has_event(gobj, iev_event, EVF_PUBLIC_EVENT)) {
        /*
         *  It's mine (I manage inter-command and inter-stats)
         */
        gobj_send_event(
            gobj,
            iev_event,
            iev_kw,
            gobj
        );
        KW_DECREF(kw)
        return 0;
    }

    /*-------------------------*
     *  Dispatch the event
     *-------------------------*/
    /*
     *  An empty dst_service names no service: the event belongs to whoever
     *  subscribed to this transport, and is published. So does the name of
     *  this transport: it is the service its identity card gave, which the
     *  server addresses everything it sends on its own to (C_IEVENT_SRV with
     *  no `__service__`). A name that is no service (a view gone with its
     *  frames still on the wire), or a service that does not have the event
     *  as public, is the server's mistake: a WARNING with the names masked,
     *  the event dropped, the channel kept -- as gobj-js does. Up to 7.26.9
     *  both were published to the subscribers (the unknown name with an
     *  ERROR and a stack, the other silently).
     */
    if(!empty_string(iev_dst_service)) {
        hgobj gobj_service = gobj_find_service(iev_dst_service, FALSE);
        if(!gobj_service && strcasecmp(iev_dst_service, gobj_name(gobj))==0) {
            gobj_service = gobj;    // a transport that is no service; case-blind, as gobj_find_service()
        }
        if(!gobj_service) {
            mask_secrets_inline_capped(shown, sizeof(shown), iev_dst_service, strlen(iev_dst_service));
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PROTOCOL,
                "msg",          "%s", "service of the event not found, event dropped",
                "service",      "%s", shown,
                "event",        "%s", iev_event,
                NULL
            );
            KW_DECREF(iev_kw)
            KW_DECREF(kw)
            return -1;
        }
        if(gobj_service != gobj) {
            if(!gobj_has_event(gobj_service, iev_event, EVF_PUBLIC_EVENT)) {
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_PROTOCOL,
                    "msg",          "%s", "event not public in its service, event dropped",
                    "service",      "%s", gobj_short_name(gobj_service),
                    "event",        "%s", iev_event,
                    NULL
                );
                KW_DECREF(iev_kw)
                KW_DECREF(kw)
                return -1;
            }
            gobj_send_event(gobj_service, iev_event, iev_kw, gobj);
            KW_DECREF(kw)
            return 0;
        }
    }

    /*
     *  The event is the server's: one that no subscriber takes now is the
     *  server's fault, not the yuno's
     */
    hgobj subscriber = gobj_find_subscriber_refusing_event(gobj, iev_event);
    if(subscriber) {
        refuse_server_event(gobj, iev_event, subscriber);
        KW_DECREF(iev_kw)
        KW_DECREF(kw)
        return -1;  // the event dropped, the channel stays
    }

    gobj_publish_event(gobj, iev_event, iev_kw);

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  remote asking for stats
 ***************************************************************************/
PRIVATE int ac_mt_stats(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    /*
     *      __RESPONSE__ __MESSAGE__
     */

    /*----------------------------------*
     *  Check AUTHZ
     *----------------------------------*/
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
    const char *service = get_text_of_server(gobj, kw, "service");

    hgobj gobj_service;
    if(empty_string(service)) {
        gobj_service = gobj_default_service();
    } else {
        gobj_service = gobj_find_service(service, FALSE);
        if(!gobj_service) {
            char shown[PEER_NAME_SHOWN];
            mask_secrets_inline_capped(shown, sizeof(shown), service, strlen(service));
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "Service not found",
                "service",      "%s", shown,
                "event",        "%s", event,
                NULL
            );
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

    /*------------------------------------*
     *   Dispatch stats
     *------------------------------------*/
    const char *stats = kw_get_str(gobj, kw, "__stats__", 0, 0); // v6
    if(!stats) {
        // v7
        json_t *__stats__ = msg_iev_get_stack(gobj, kw, "__stats__", TRUE);
        stats = kw_get_str(gobj, __stats__, "stats", "", 0);   // a frame without it: warned above
    }

    KW_INCREF(kw);
    json_t *kw_response = gobj_stats(
        gobj_service,
        stats,
        kw,
        src
    );
    if(!kw_response) {
       // Asynchronous response
    } else {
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

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  remote asking for command
 ***************************************************************************/
PRIVATE int ac_mt_command(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    /*
     *      __RESPONSE__ __MESSAGE__
     */

    /*----------------------------------*
     *  Check AUTHZ
     *----------------------------------*/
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
    const char *service = get_text_of_server(gobj, kw, "service");

    hgobj gobj_service;
    if(empty_string(service)) {
        gobj_service = gobj_default_service();
    } else {
        gobj_service = gobj_find_service(service, FALSE);
        if(!gobj_service) {
            char shown[PEER_NAME_SHOWN];
            mask_secrets_inline_capped(shown, sizeof(shown), service, strlen(service));
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "Service not found",
                "service",      "%s", shown,
                "event",        "%s", event,
                NULL
            );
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
                EV_MT_COMMAND_ANSWER,   // up to 7.26.9 it went as EV_MT_STATS_ANSWER
                kw_response,
                src
            );
        }
    }

    /*------------------------------------*
     *   Dispatch command
     *------------------------------------*/
    const char *command = kw_get_str(gobj, kw, "__command__", 0, 0); // v6
    if(!command) {
        // v7
        json_t *__command__ = msg_iev_get_stack(gobj, kw, "__command__", TRUE);
        command = kw_get_str(gobj, __command__, "command", "", 0);   // a frame without it: warned above
    }

    KW_INCREF(kw);
    json_t *kw_response = gobj_command(
        gobj_service,
        command,
        kw,
        src
    );
    if(!kw_response) {
        // Asynchronous response
    } else {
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

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  remote asking for play yuno
 ***************************************************************************/
PRIVATE int ac_play_yuno(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    /*
     *      __RESPONSE__ __MESSAGE__
     */
    if(!is_link_to_my_agent(gobj)) {
        return refuse_play_pause(gobj, event, EV_PLAY_YUNO_ACK, kw, src);
    }

    int ret = gobj_play(gobj_yuno());
    json_t *jn_result = json_pack("{s:i}",
        "result",
        ret
    );
    json_t *kw2resp = msg_iev_set_back_metadata(
        gobj,
        kw,             // owned, kw request, used to extract ONLY __md_iev__
        jn_result,      // like owned, is returned!, created if null, the body of answer message
        TRUE            // reverse_dst
    );

    return send_static_iev(gobj,
        EV_PLAY_YUNO_ACK,
        kw2resp,
        src
    );
}

/***************************************************************************
 *  remote asking for pause yuno
 ***************************************************************************/
PRIVATE int ac_pause_yuno(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    /*
     *      __RESPONSE__ __MESSAGE__
     */
    if(!is_link_to_my_agent(gobj)) {
        return refuse_play_pause(gobj, event, EV_PAUSE_YUNO_ACK, kw, src);
    }

    int ret = gobj_pause(gobj_yuno());
    json_t *jn_result = json_pack("{s:i}",
        "result",
        ret
    );
    json_t *kw2resp = msg_iev_set_back_metadata(
        gobj,
        kw,
        jn_result,
        TRUE            // reverse_dst
    );

    return send_static_iev(gobj,
        EV_PAUSE_YUNO_ACK,
        kw2resp,
        src
    );
}

/***************************************************************************
 *  The server refused a subscription of this link, and says why
 *  (EV_SUBSCRIPTION_REFUSED in msg_ievent.h): its events will not come.
 *  Said at most once per REFUSED_LOG_INTERVAL_MS (a yuno can hold
 *  thousands), and handed to the service that subscribed, if it has the
 *  event: a view can say which data will not update. The subscription is
 *  kept, and asked again in the next session.
 ***************************************************************************/
PRIVATE int ac_subscription_refused(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_ievent_id = msg_iev_get_stack(gobj, kw, IEVENT_STACK_ID, FALSE);
    const char *subscriber = get_text_of_server(gobj, jn_ievent_id, "dst_service");

    if(priv->t_subscription_refused && !test_msectimer(priv->t_subscription_refused)) {
        priv->subscriptions_refused++;
    } else {
        const char *keys[] = {"event", "service", "cause"};
        char shown[ARRAY_SIZE(keys)][PEER_NAME_SHOWN];
        for(size_t i=0; i<ARRAY_SIZE(keys); i++) {
            const char *text = get_text_of_server(gobj, kw, keys[i]);
            mask_secrets_inline_capped(shown[i], sizeof(shown[i]), text, strlen(text));
        }
        char shown_subscriber[PEER_NAME_SHOWN];
        mask_secrets_inline_capped(
            shown_subscriber, sizeof(shown_subscriber), subscriber, strlen(subscriber)
        );
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", "The server refused a subscription, its events will not come",
            "event",        "%s", shown[0],
            "service",      "%s", shown[1],
            "cause",        "%s", shown[2],
            "subscriber",   "%s", shown_subscriber,
            "url",          "%s", gobj_read_str_attr(gobj, "url"),
            "suppressed",   "%lu", priv->subscriptions_refused,
            NULL
        );
        priv->t_subscription_refused = start_msectimer(REFUSED_LOG_INTERVAL_MS);
        priv->subscriptions_refused = 0;
    }

    /*
     *  Never to a transport: the event is public in all of them
     */
    hgobj gobj_subscriber = empty_string(subscriber)? NULL: gobj_find_service(subscriber, FALSE);
    if(gobj_subscriber &&
            gobj_gclass_name(gobj_subscriber) != C_IEVENT_CLI &&
            gobj_has_event(gobj_subscriber, event, EVF_PUBLIC_EVENT)) {
        return gobj_send_event(gobj_subscriber, event, kw, gobj);
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The status of this yuno (busy, health) changed: told to its agent
 ***************************************************************************/
PRIVATE int ac_yuno_status(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    return mt_inject_event(gobj, event, kw, gobj);
}

/***************************************************************************
 *  The errors of this node: of my default service for my agent, or of my
 *  agent for its control center
 ***************************************************************************/
PRIVATE int ac_log_errors(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    return mt_inject_event(gobj, event, kw, src);
}

/***************************************************************************
 *  For asynchronous responses
 ***************************************************************************/
PRIVATE int ac_send_command_answer(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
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
 *  Serialize and send an inter-event UP the link (reverse reply).
 *
 *  On this stack the C_IEVENT_CLI is the ievent serializer (below the channel
 *  is a raw C_PROT_TCP4H, not a C_IEVENT_SRV), so unwrap the inner event and
 *  serialize it here — the same job C_CHANNEL.ac_send_iev delegates to the
 *  C_IEVENT_SRV beneath it on the server side.  This lets a cascaded command/
 *  stats answer be routed back with a uniform gobj_send_event(cli, EV_SEND_IEV)
 *  regardless of whether the requester link is server- or client-initiated.
 ***************************************************************************/
PRIVATE int ac_send_iev(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    gobj_event_t iev_event = (gobj_event_t)(uintptr_t)kw_get_int(
        gobj, kw, "__iev_event__", 0, KW_REQUIRED|KW_EXTRACT
    );
    return send_static_iev(gobj, iev_event, kw, src);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_drop(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    gobj_send_event(gobj_bottom_gobj(gobj), EV_DROP, 0, gobj);

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Child stopped
 ***************************************************************************/
PRIVATE int ac_stopped(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    if(gobj_is_volatil(src)) {
        gobj_destroy(src);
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
    .mt_create = mt_create,
    .mt_writing = mt_writing,
    .mt_destroy = mt_destroy,
    .mt_start = mt_start,
    .mt_stop = mt_stop,
    .mt_subscription_added = mt_subscription_added,
    .mt_subscription_deleted = mt_subscription_deleted,
    .mt_stats = mt_stats,
    .mt_command_parser = mt_command,
    .mt_inject_event = mt_inject_event,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_IEVENT_CLI);

/*------------------------*
 *      States
 *------------------------*/
GOBJ_DEFINE_STATE(ST_WAIT_IDENTITY_CARD_ACK);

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
    ev_action_t st_disconnected[] = {
        {EV_ON_OPEN,            ac_on_open,             ST_WAIT_IDENTITY_CARD_ACK},
        {EV_TIMEOUT,            ac_link_lost,           0},
        {EV_STOPPED,            ac_stopped,             0},
        {0,0,0}
    };
    ev_action_t st_wait_identity_card_ack[] = {
        {EV_ON_MESSAGE,         ac_on_message,          0},
        {EV_IDENTITY_CARD_ACK,  ac_identity_card_ack,   0},
        {EV_ON_CLOSE,           ac_on_close,            ST_DISCONNECTED},
        {EV_TIMEOUT,            ac_timeout_wait_idAck,  0},
        {0,0,0}
    };
    ev_action_t st_session[] = {
        {EV_ON_MESSAGE,         ac_on_message,          0},
        {EV_MT_COMMAND,         ac_mt_command,          0},
        {EV_MT_STATS,           ac_mt_stats,            0},
        {EV_SEND_COMMAND_ANSWER,ac_send_command_answer, 0},
        {EV_SEND_IEV,           ac_send_iev,            0},
        {EV_PLAY_YUNO,          ac_play_yuno,           0},
        {EV_PAUSE_YUNO,         ac_pause_yuno,          0},
        {EV_YUNO_STATUS,        ac_yuno_status,         0},
        {EV_LOG_ERRORS,         ac_log_errors,          0},
        {EV_SUBSCRIPTION_REFUSED, ac_subscription_refused, 0},
        {EV_ON_CLOSE,           ac_on_close,            ST_DISCONNECTED},
        {EV_DROP,               ac_drop,                0},
        {0,0,0}
    };

    states_t states[] = {
        {ST_DISCONNECTED,           st_disconnected},
        {ST_WAIT_IDENTITY_CARD_ACK, st_wait_identity_card_ack},
        {ST_SESSION,                st_session},
        {0, 0}
    };

    event_type_t event_types[] = {
        {EV_ON_MESSAGE,             0},
        {EV_MT_COMMAND,             EVF_PUBLIC_EVENT},
        {EV_MT_STATS,               EVF_PUBLIC_EVENT},
        {EV_SEND_COMMAND_ANSWER,    EVF_PUBLIC_EVENT},
        {EV_SEND_IEV,               0},     // internal: local reverse-reply, never from the wire
        {EV_IDENTITY_CARD_ACK,      EVF_PUBLIC_EVENT},
        {EV_PLAY_YUNO,              EVF_PUBLIC_EVENT},  // Extra events to let agent
        {EV_PAUSE_YUNO,             EVF_PUBLIC_EVENT},  // request clients
        {EV_YUNO_STATUS,            0},     // of my yuno, for the agent: never from the wire
        {EV_LOG_ERRORS,             0},     // the same
        {EV_SUBSCRIPTION_REFUSED,   EVF_PUBLIC_EVENT},  // the answer to a subscription refused

        {EV_ON_OPEN,                EVF_OUTPUT_EVENT|EVF_NO_WARN_SUBS},
        {EV_ON_CLOSE,               EVF_OUTPUT_EVENT|EVF_NO_WARN_SUBS},
        {EV_ON_OPEN_ERROR,          EVF_OUTPUT_EVENT|EVF_NO_WARN_SUBS},
        {EV_ON_ID_NAK,              EVF_OUTPUT_EVENT},

        {EV_TIMEOUT,                0},
        {EV_DROP,                   0},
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
PUBLIC int register_c_ievent_cli(void)
{
    return create_gclass(C_IEVENT_CLI);
}
