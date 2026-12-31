/****************************************************************************
 *          MSG_IEVENT.H
 *
    Inter-Events interchange gobj's events (event,kw) between two yunos.

    Inter-Events messages has the next basic structure:
        {
            "event": "",
            "kw": {
            }
        }

    There is a special field "__temp__" that can be used inside the yuno to transport internal information,
    but "__temp__" will be delete when the iev go out the yuno

    They add "__md_iev__" metadata to provide data of the services interchanging the event:
    HACK: In a request/response pattern the "__md_iev__" metadata is returned in the response
          The sender can put data in the sent "__md_iev__" in order to match the response

        {
            "event": "",
            "kw": {
                "__md_iev__": { #^^ received md will be back in the response
                }
            }
        }

    They add "__md_yuno__" metadata to provide information of source yuno:

        {
            "event": "",
            "kw": {
                "__md_iev__": {
                }
               "__md_yuno__": { #^^ source yuno information
               }
            }
        }

    In "__md_iev__" metadata there is a special field "ievent_gate_stack"
    that contains the source/destination services information:
    The "ievent_gate_stack" field proceeds a LIFO queue,
    when a yuno wants to response they pop the first register, interchange dst/src and re-put it the queue

               "__md_iev__": {
                    "ievent_gate_stack": [
                        {
                            "dst_yuno": "",
                            "dst_role": "yuneta_agent",
                            "dst_service": "agent",
                            "src_yuno": "",
                            "src_role": "yuneta_cli",
                            "src_service": "cli",
                            "user": "yuneta",
                            "host": "dev-laptop"
                        }
                    ]
                }


    In response messages of commands and statistics they provide the next fields:

        {
            "event": "EV_MT_COMMAND_ANSWER",
            "kw": {
                "result": 0,            #^^ negative value is an error
                "comment": "",          #^^ cause of error or some extra information in right cases
                "schema": [],           #^^ schema of "data"
                "data: {} or []         #^^ response data
            }
        }


 *
 *          Copyright (c) 2016,2023 Niyamaka.
 *          Copyright (c) 2024-2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#pragma once

#include <gobj.h>
#include <kwid.h>
#include <command_parser.h>

#ifdef __cplusplus
extern "C"{
#endif

/***************************************************
 *              Constants
 **************************************************/
#define IEVENT_STACK_ID     "ievent_gate_stack" /* old IEVENT_MESSAGE_AREA_ID */
#define COMMAND_STACK_ID    "command_stack"
#define STATS_STACK_ID      "stats_stack"

#define COMMAND_RESULT(gobj, kw)     (kw_get_int((gobj), (kw), "result", -1, KW_REQUIRED))
#define COMMAND_COMMENT(gobj, kw)    (kw_get_str((gobj), (kw), "comment", "", KW_REQUIRED))
#define COMMAND_SCHEMA(gobj, kw)     (kw_get_dict_value((gobj), (kw), "schema", 0, KW_REQUIRED))
#define COMMAND_DATA(gobj, kw)       (kw_get_dict_value((gobj), (kw), "data", 0, KW_REQUIRED))

/***************************************************
 *              FSM
 **************************************************/
/*------------------------*
 *      Events
 *------------------------*/
GOBJ_DECLARE_EVENT(EV_IDENTITY_CARD);
GOBJ_DECLARE_EVENT(EV_IDENTITY_CARD_ACK);
GOBJ_DECLARE_EVENT(EV_PLAY_YUNO);
GOBJ_DECLARE_EVENT(EV_PLAY_YUNO_ACK);
GOBJ_DECLARE_EVENT(EV_PAUSE_YUNO);
GOBJ_DECLARE_EVENT(EV_PAUSE_YUNO_ACK);
GOBJ_DECLARE_EVENT(EV_MT_STATS);
GOBJ_DECLARE_EVENT(EV_MT_STATS_ANSWER);
GOBJ_DECLARE_EVENT(EV_MT_COMMAND);
GOBJ_DECLARE_EVENT(EV_MT_COMMAND_ANSWER);
GOBJ_DECLARE_EVENT(EV_SEND_COMMAND_ANSWER);
/*
 *  What a server (C_IEVENT_SRV) answers to a subscription it refuses, and
 *  the client (C_IEVENT_CLI) hands to the service that subscribed, if it
 *  has the event:
 *      EV_SUBSCRIPTION_REFUSED {
 *          "event": "EV_TREEDB_NODE_UPDATED",
 *          "service": "treedb_devices",
 *          "cause": "max_subscriptions",
 *          "filter": {"topic_name": "devices", "id": "d1"}
 *      }
 *      cause:  "max_subscriptions", "max_subscription_size", "authz",
 *              "not_public" (the service publishes no such public event;
 *              a user with no permission is told "authz") or
 *              "refused_by_service" (its mt_subscription_added() returned
 *              -1: the log of the server says why)
 *      service: the name in the subscription. A yuno with no service of
 *              that name gives the subscription to its main service
 *      filter: the `__filter__` of the subscription, null if it has none
 *              or if the cause is its size
 *  Only a client whose identity card says `takes_subscription_refusals`
 *  gets it: one that does not know the event closes the channel.
 */
GOBJ_DECLARE_EVENT(EV_SUBSCRIPTION_REFUSED);
/*
 *  What a gobj tells its yuno (C_YUNO), local events, never from a peer:
 *      EV_YUNO_BUSY    {"busy": true, "why": "job", "detail": "building the package"}
 *                      {"busy": false}
 *      EV_YUNO_HEALTH  {"health": "degraded", "why": "db_down", "detail": "..."}
 *                      {"health": "ok"}
 *      EV_YUNO_ALERT   {"alert": true, "why": "disk_low", "id": "", "detail": "..."}
 *                      {"alert": false, "why": "disk_low", "id": ""}
 *                      The yuno works, and somebody has to look at something. A
 *                      gobj has one alert for each (why, id).
 *      EV_YUNO_MIN_SDK {"min_sdk_version": "7.36.0"}
 *                      What the yuno wrote needs a binary of that SDK or of a
 *                      later one (C_TRANGER, for its store). The yuno keeps
 *                      the highest one.
 *      EV_YUNO_STORE   {"path": "/yuneta/store/app/tr_tracks", "last_try": "failed",
 *                       "last_try_cause": "...", "last_try_t": 1798201046}
 *                      How the last work of a copy of that store ended
 *                      (C_TRANGER).
 *                      {"path": "...", "keys_fingerprint": "5d0c7a1e94b2f3a8..."}
 *                      The keys that the store loaded (its keys_file), never
 *                      a key. The yuno knows by itself which stores it
 *                      has: timeranger2 says each one that opens as a master.
 *      EV_YUNO_SECRETS {"service": "emailsender", "secrets": {"password": "encrypted"}}
 *                      The secrets that the service has in the file of its
 *                      persistent attributes, all of them, never one: each
 *                      one "plain", "encrypted", or "locked" (encrypted, and
 *                      the keys of the yuno do not open it). Said by the
 *                      code of that file (dbsimple.c).
 *  and what the yuno then tells its agent (public in C_AGENT), when it changes:
 *      EV_YUNO_STATUS  {"busy", "busy_why", "busy_detail", "busy_since",
 *                       "health", "health_why", "health_detail", "health_since",
 *                       "alerts": [{"gobj", "why", "id", "detail", "since"}],
 *                       "min_sdk_version",
 *                       "stores": {path: {"database", "gobj", "copy_directory",
 *                                         "copy_at", "copies_kept", "last_try",
 *                                         "last_try_cause", "last_try_t",
 *                                         "keys_file", "groups_keys_dir",
 *                                         "keys_fingerprint"}},
 *                       "saved_secrets": {service: {attribute: state}},
 *                       "persistent_attrs_keys_file"}
 */
GOBJ_DECLARE_EVENT(EV_YUNO_BUSY);
GOBJ_DECLARE_EVENT(EV_YUNO_HEALTH);
GOBJ_DECLARE_EVENT(EV_YUNO_ALERT);
GOBJ_DECLARE_EVENT(EV_YUNO_MIN_SDK);
GOBJ_DECLARE_EVENT(EV_YUNO_STORE);
GOBJ_DECLARE_EVENT(EV_YUNO_SECRETS);
GOBJ_DECLARE_EVENT(EV_YUNO_STATUS);
/*
 *  The warnings and errors of a node, grouped, on their way to who has to
 *  look at them (events of g_ev_kernel.h):
 *      EV_LOG_ERRORS   {"errors": [{"yuno", "level", "msgset", "msg",
 *                                   "detail", "count", "first_t", "last_t"}],
 *                       "more": 0}
 *                      logcenter publishes it. The link of logcenter to its
 *                      agent subscribes to it, if the agent takes it, and
 *                      the agent sends it to its control center (attribute
 *                      log_errors_to_controlcenter).
 *      EV_NODE_ERRORS  the same with "node_id" and "hostname": the control
 *                      center publishes it, to who has its permission
 *                      read-node-errors.
 */
/*
 *  The safe copies of the keys of the encrypted stores (events of
 *  g_ev_kernel.h). A node sends each file of keys to its holders, wrapped for
 *  the public key of each one. The two agents never talk to each other: the
 *  control center carries both events, and writes who sends each one.
 *      EV_STORE_KEY_COPY   the agent to its control center:
 *                              {"holder_id", "name", "group", "wrapped"}
 *                          the control center to the agent of the holder:
 *                              {"node_id", "hostname", "name", "group", "wrapped"}
 *                          `wrapped`: of tranger2_keys_file_wrap(), no key in
 *                          clear. `group`: "" for the keys of the store.
 *      EV_STORE_KEY_KEPT   the agent of the holder to the control center:
 *                              {"node_id", "name", "group", "keys_fingerprint",
 *                               "recipient_fingerprint", "result", "comment"}
 *                          the control center to the agent of the node:
 *                              {"holder_id", "holder_hostname", "name", "group",
 *                               "keys_fingerprint", "recipient_fingerprint",
 *                               "result", "comment", "delivered"}
 *                          `recipient_fingerprint`: the public key that the
 *                          copy is wrapped for. An answer without it, or with
 *                          the one of another key, is not taken.
 *                          `delivered` false: the control center could not
 *                          give the copy to the holder, and says why.
 */

/***************************************************
 *              Prototypes
 **************************************************/

/*
 *  Return an inter-event object
    {
        __iev_event__: event

        remain of kw
        ...
    }
 */

PUBLIC json_t *iev_create( // For use within Yuno
    hgobj gobj,
    gobj_event_t event,
    json_t *kw // like owned, return same kw
);

PUBLIC json_t *iev_create2( // For use within Yuno
    hgobj gobj,
    gobj_event_t event,
    json_t *kw, // like owned, return same kw
    json_t *kw_request  // owned, used to get ONLY __temp__.
);

/*---------------------------------------------------------*
 *  Useful to send event's messages TO the outside world.
 *---------------------------------------------------------*/
PUBLIC gbuffer_t *iev_create_to_gbuffer( // old iev_create()
    hgobj gobj,
    gobj_event_t event,
    json_t *kw // owned
);

/*---------------------------------------------------------*
 *  Incorporate event's messages FROM the outside world.
 *  The kw (yours), NULL for a frame that is not json or
 *  not an inter-event (said with `verbose`; with 0 the
 *  caller says it). *event is the public event the frame
 *  names, NULL when no gclass has it as public: that one is
 *  logged HERE, a WARNING, whatever `verbose`.
 *---------------------------------------------------------*/
PUBLIC json_t *iev_create_from_gbuffer(
    hgobj gobj,
    const char **event,
    gbuffer_t *gbuf,  // WARNING gbuf own and data consumed
    int verbose     // 1 log, 2 log+dump
);


/*-----------------------------------------------------*
 *  LIFO queue
    With this property you can do a chain (mono-hilo) of messages.
    The request/answer can be go through several yunos.
    '__your_stack__' is a LIFO queue, last input will be first output

        {
            '__md_iev__': {
                '__your_stack__': [         #^^ we use "ievent_gate_stack"
                    {request-msg_id-last},
                    ...
                    {request-msg_id-first}
                ],
                ...
            }
        }

    - Request/Response pattern:

        - client: push request.
        - server: get request, answer it interchanging src/dst.
        - client: pop request.

    - Order pattern
        - client: push request
        - server: pop request

    Examples:

    ###############################################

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

    ###############################################

    msg_iev_push_stack(
        gobj,
        kw,         // not owned
        COMMAND_STACK_ID,
        json_pack("{s:s, s:o}",   // owned
            "command", command,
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

    ###############################################

     //    __MESSAGE__
     //  Put the ievent if it doesn't come with it,
     //  if it does come with it, it's because it will be a response
     //

    json_t *jn_request = msg_iev_get_stack(gobj, kw, IEVENT_STACK_ID, FALSE);
    if(jn_request) {
         // __RESPONSE__
    } else {
        // __REQUEST__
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


    ###############################################

    msg_iev_push_stack(
        gobj,
        kw,         // not owned
        IEVENT_STACK_ID,
        jn_ievent_id   // owned
    );

    msg_iev_set_msg_type(gobj, kw, "__unsubscribing__");


    ###############################################

    msg_iev_push_stack(
        gobj,
        kw_identity_card,         // not owned
        IEVENT_STACK_ID,
        jn_ievent_id   // owned
    );

    msg_iev_set_msg_type(gobj, kw_identity_card, "__identity__");

    ###############################################

    The kw of msg_iev_get_stack() (with `verbose`) and msg_iev_pop_stack()
    is an inter-event that came from a PEER -- an answer to a request this
    yuno sent, the frame of a peer -- and every caller of the SDK and of the
    apps reads it so. A stack it lacks is the peer's to send: a WARNING
    (MSGSET_PROTOCOL, its kw masked and capped), not an ERROR with a stack.
    A kw that is not a dict stays an ERROR: that one is the caller's.

 *-----------------------------------------------------*/
PUBLIC int msg_iev_push_stack( // Push a record in the stack
    hgobj gobj,
    json_t *kw,             // not owned
    const char *stack,
    json_t *jn_data         // owned, data to be pushed in the stack
);

PUBLIC json_t *msg_iev_get_stack( // Get a record without popping from the stack. Return is NOT YOURS!
    hgobj gobj,
    json_t *kw,             // not owned
    const char *stack,
    BOOL verbose
);

PUBLIC json_t * msg_iev_pop_stack( // Pop a record from stack. Return is YOURS, must be FREE!
    hgobj gobj,
    json_t *kw,
    const char *stack
);

/*
 *  The line of a command as the COMMAND_STACK_ID stack carries it, the
 *  stack every answer carries back: a line up to 1 KB as it is, a longer
 *  one as a trace shows it (a parameter value over 1 KB as "<N bytes>").
 *  What C_IEVENT_CLI and C_IEVENT_SRV push there.
 */
PUBLIC json_t *msg_iev_stack_command_line(const char *command); // Return is YOURS, never NULL

/*----------------------------------------------------------*
 *  TODO msg_iev_write_key() msg_iev_read_key() msg_iev_delete_key()
 *-----------------------------------------------------------*/

/*----------------------------------------------------------*
 *  Set iev metadata back in a response reversing src/dst
 *
 *  Implicitly:
 *      - Delete __temp__ key in kw_response
 *      - Set __md_yuno__ key
 *
 *  old msg_iev_answer() with reverse_dst TRUE
 *  old msg_iev_answer_without_answer_filter() with reverse_dst FALSE
 *-----------------------------------------------------------*/
PUBLIC json_t *msg_iev_set_back_metadata(
    hgobj gobj,
    json_t *kw_request,     // owned, kw request, used to get ONLY __md_iev__
    json_t *kw_response,    // like owned, is returned!, created if null, the body of answer message
    BOOL reverse_dst
);

/*----------------------------------------------------------*
 *  Build the answer of a command.
 *
 *  ⚠️  `jn_comment` MUST BE A JSON STRING and `jn_data` is where a
 *  structure goes. The four json_t* arguments look alike to the
 *  compiler, so putting a list or a dict in the comment slot builds
 *  fine and fails at the CLIENT: ycommand reads it with kw_get_str()
 *  and logs "path MUST BE a json str" with a stack trace, printing no
 *  data at all. Eleven `cmd_authzs` shipped that way.
 *
 *  ⚠️  A command handler must ALWAYS come back through here (or
 *  build_command_response()): this is what puts `__md_iev__` back on
 *  the answer, and an answer without it cannot be routed to the
 *  requester -- the caller waits for ever instead of getting an error.
 *-----------------------------------------------------------*/
PUBLIC json_t *msg_iev_build_response( // OLD msg_iev_build_webix()
    hgobj gobj,
    json_int_t result,
    json_t *jn_comment, // owned, MUST BE a json string
    json_t *jn_schema,  // owned
    json_t *jn_data,    // owned, the structure
    json_t *kw_request  // owned, used to get ONLY __md_iev__.
);

PUBLIC json_t *msg_iev_build_response_without_reverse_dst( // OLD msg_iev_build_webix2_without_answer_filter()
    hgobj gobj,
    json_int_t result,
    json_t *jn_comment, // owned
    json_t *jn_schema,  // owned
    json_t *jn_data,    // owned
    json_t *kw_request  // owned, used to get ONLY __md_iev__.
);

/*
 *  Clean next metadata
 *      __md_iev__
 *      __temp__
 *      __md_tranger__
 *      __md_yuno__
 *  TODO shouldn't everything "__" be deleted?
 */
PUBLIC json_t *msg_iev_clean_metadata( // return the same kw, OLD ~ msg_iev_pure_clone()
    json_t *kw // not owned
);

/*
    msg_type_list = [
        "__identity__",         // Used in identity card
        "__command__",          // Used in commands
        "__stats__",            // Used in stats
        "__subscribing__",      // Used in subscribing events
        "__unsubscribing__",    // Used in unsubscribing events
        "__message__",          // Used in messages

        "__publishing__",
        "__query__",
        "__answer__",
        "__request__",
        "__response__",
        "__order__",
        "__poll__",
        "__first_shot__"
    ];
*/
PUBLIC int msg_iev_set_msg_type( // Write "__md_iev__`__msg_type__" value
    hgobj gobj,
    json_t *kw,
    const char *msg_type // empty string to delete the key
);
PUBLIC const char *msg_iev_get_msg_type( // Read "__md_iev__`__msg_type__" value
    hgobj gobj,
    json_t *kw
);

/*
 *  Trace inter-events with metadata of kw
 */
PUBLIC void trace_inter_event(hgobj gobj, const char *prefix, const char *event, json_t *kw);
/*
 *  Trace inter-events with full kw
 */
PUBLIC void trace_inter_event2(hgobj gobj, const char *prefix, const char *event, json_t *kw);


#ifdef __cplusplus
}
#endif
