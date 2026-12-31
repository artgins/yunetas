/***********************************************************************
 *          C_TEST_CC.C
 *
 *          GClass to test the control center: the routing of what its
 *          agents send back, the keys of the nodes, the operator
 *          assertions, on the control center's own source
 *          (yunos/c/controlcenter/src/c_controlcenter.c). Up to 7.34.37 it
 *          tested its scenarios too (test_c_controlcenter_scenarios).
 *
 *          The control center runs as in production, between two sides
 *          played by C_TEST_CC_PEER: `__top_side__`, whose channels are web
 *          clients, and `__input_side__`, with one agent connected -- a
 *          real C_IEVENT_SRV in session, whose frames are decoded by the
 *          peer below it, and answered by this gobj as the agent would
 *          (msg_iev_build_response() on the request).
 *
 *          Verified:
 *              - what an agent sends back for a web client (a command's or
 *                a stats' answer, the PTY mirror) reaches its channel only
 *                while it is the connection that asked: a closed channel's
 *                name is taken by the next client; and the agent's close
 *                drops the client of its console mirror, and only it;
 *              - what only an agent sends, injected by a web client and
 *                routed to another client, reaches nobody;
 *              - several consoles mirrored through one agent's channel:
 *                the agent's close drops the client of each, once;
 *              - the drops timer says a capped count when its window
 *                (drops_warning_window) ends, not at the stop, and is not
 *                left armed with nothing counted;
 *              - the agent is told the client takes EV_YUNO_STATS only when
 *                the client said so in its own __relays__;
 *              - what an agent sends back for no web client goes only to
 *                the C_IEVENT_CLI link the request came in by, never to a
 *                local service a hop below names, nor to a link that never
 *                asked that agent; a flood of it, or of agent events
 *                injected by a client, is said once a minute, also when
 *                the client loops connect/inject/leave;
 *              - a change of a role, or of a link from a role, in the users
 *                store is told as EV_PERMISSIONS_CHANGED; a user's own
 *                update is not;
 *              - the key of a node (NODE KEYS of c_controlcenter.c): a
 *                node never seen is recorded pending; accept-node pins its
 *                key; with enforce_node_keys another key, a pending or a
 *                refused node is dropped, an agent without a key is let
 *                in; refuse-node drops the agent in session; an agent with
 *                the accepted key is authenticated by it (mt_authenticate),
 *                as agent:<uuid>, with no token; another key or a node not
 *                accepted, with no token, is refused;
 *              - each request for the agent (it says
 *                `knows_operator_assertion`) carries an operator assertion
 *                (operator_assertion_key): signed with the key, for that
 *                node (aud = its uuid), naming who asks (sub), living 60 s;
 *                and none when nobody asks. Verified with the public key,
 *                as the agent's C_AUTHZ does;
 *              - a node is reached by its uuid, and by a hostname only when
 *                one node has it: an agent that gives another's hostname,
 *                or its uuid as hostname, takes nothing, and write-tty goes
 *                to one agent; a hostname is written only by a key login
 *                of an accepted node, so it cannot be planted, and a card
 *                id that is another node's hostname takes nothing;
 *                drop-agent names a node as command-agent does; one key
 *                is for one node; the card of an
 *                agent not authenticated is checked; a decision about a
 *                node drops its sessions it does not let in now; an open
 *                with nothing changed (its port aside) writes nothing;
 *                logout-user asks its permission and passes `disabled`
 *                only when given;
 *              - a node without a key is named only by the card of its
 *                agent in session, and a refused open writes nothing, so
 *                no session of a token takes its name nor leaves a name
 *                behind; the session that logged in by the key gets what
 *                goes to its uuid; the card of a session of a token is
 *                checked;
 *              - an agent whose link is closing refuses an order at once:
 *                command-agent, stats-agent and write-tty are answered with
 *                that refusal;
 *              - what the agent answers to its own requests (read-file,
 *                view-config...) reaches the client that asked them;
 *              - a console a client asks an agent to open is kept only
 *                while it can be used (refused, closed, client gone: it
 *                is forgotten), its name bounded, and so many of them per
 *                client; a reading names the node the client watched; a
 *                link gets no stream;
 *              - what the control center relays of an agent names the node
 *                that gave it (`cc_answered_by`, written here over what the
 *                agent wrote), to a web client and to a link;
 *              - the dispatch answer of a request sent to an agent says
 *                where it went: `data` {agent_id, id, host};
 *              - the errors that a node tells reach who may read them, with
 *                the node they are of.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>
#include <jwt.h>

#include "c_test_cc_peer.h"
#include "c_test_cc.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define AGENT_HOST  "node1"
#define DROPS_WAIT_MS   5000    // the most a phase waits for the drops timer

/*
 *  The public half of the key of main.c's operator_assertion_key
 */
PRIVATE const char *ASSERTION_PUBLIC_JWK = "{\"kid\":\"controlcenter\",\"kty\":\"EC\",\"crv\":\"P-256\",\"alg\":\"ES256\",\"use\":\"sig\",\"x\":\"nXhUxejW5sVCIMMt5VPATGJS_nsEIvIHbw_xYLdpa1Q\",\"y\":\"EmyPj6BtdnzvQTYMrLgqtRxTZig5KqIS1hh2YEB2kW8\"}";

GOBJ_DECLARE_EVENT(EV_PERMISSIONS_CHANGED);     // c_controlcenter.c

/***************************************************************************
 *              Structures
 ***************************************************************************/

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE json_t *cmd_help(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE hgobj open_keyed_session(
    hgobj gobj,
    const char *name,
    const char *uuid,
    const char *host,
    const char *spki
);
PRIVATE int drops_of(hgobj peer);
PRIVATE void close_session(hgobj channel);
PRIVATE hgobj wire_of(hgobj channel);
PRIVATE int test_accept_without_key(hgobj gobj, hgobj client);
PRIVATE int check_lost_nodes(hgobj gobj, const char *expected, const char *what);
PRIVATE int check_node_alerts(hgobj gobj, const char *expected, const char *what);
PRIVATE void set_last_seen_old(hgobj gobj, const char *uuid);
PRIVATE int check_last_seen(hgobj gobj, json_t *node, const char *what);

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
PRIVATE sdata_desc_t pm_help[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "cmd",          0,              0,          "command about you want help."),
SDATAPM (DTP_INTEGER,   "level",        0,              0,          "level of help"),
SDATA_END()
};

PRIVATE const char *a_help[] = {"h", "?", 0};

PRIVATE sdata_desc_t command_table[] = {
/*-CMD---type-----------name----------------alias-------items-------json_fn---------description--*/
SDATACM (DTP_SCHEMA,    "help",             a_help,     pm_help,    cmd_help,       "Command's help"),
SDATA_END()
};

/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type------------name----------------flag----------------default-----description--*/
SDATA (DTP_POINTER,     "user_data",        0,                  0,          "user data"),
SDATA (DTP_POINTER,     "user_data2",       0,                  0,          "more user data"),
SDATA (DTP_POINTER,     "subscriber",       0,                  0,          "subscriber of output-events. Not a child gobj."),
SDATA_END()
};

/*---------------------------------------------*
 *      GClass trace levels
 *---------------------------------------------*/
enum {
    TRACE_MESSAGES  = 0x0001,
};
PRIVATE const trace_level_t s_user_trace_level[16] = {
{"messages",        "Trace messages"},
{0, 0},
};

/*---------------------------------------------*
 *      GClass authz levels
 *---------------------------------------------*/
PRIVATE sdata_desc_t authz_table[] = {
/*-AUTHZ-- type---------name--------------------flag----alias---items---description--*/
SDATA_END()
};

/*---------------------------------------------*
 *      Private data
 *---------------------------------------------*/
typedef struct _PRIVATE_DATA {
    hgobj timer;

    hgobj cc;
    hgobj top_side;
    hgobj input_side;

    hgobj agent_channel;    // the agent's channel in __input_side__
    hgobj agent_wire;       // below its C_IEVENT_SRV: what is sent to the agent

    hgobj node_back;        // case 61: the session of the node that comes back in time
    hgobj node_not_it;      // case 61: a session with the uuid of a node, and not its key
    int nodes_seen;         // case 61: records of uuid-lost-10 written with the last_seen of now
    hgobj node_always;      // case 61: a node connected while timeout_node_lost goes from 0 to 2
    hgobj node_twice;       // case 61: the second session of uuid-lost-11
    time_t t_lost_11;       // case 61: when the last session of uuid-lost-11 closed
    hgobj node_telling;     // case 62: the session of the node whose alert ends with the pause
    json_t *node_errors;    // case 63: the EV_NODE_ERRORS published by the control center
    int phase;              // the tests run in the loop: each phase a timeout
    uint64_t t_wait;        // msectimer: the deadline of what a phase waits for
    BOOL rates_relayed;     // phase 5: the messages of its rate tick were relayed
    int result;
    hgobj client1;
    hgobj client3;
    json_int_t rates_tx0;
    json_int_t rates_rx0;
    int permissions_changed;    // EV_PERMISSIONS_CHANGED published by the control center
} PRIVATE_DATA;





            /******************************
             *      Framework Methods
             ******************************/




/***************************************************************************
 *              Framework Method Create
 ***************************************************************************/
PRIVATE void mt_create(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*
     *  The control center's treedb, wiped on every run
     */
    char path[PATH_MAX];
    yuneta_realm_store_dir(
        path,
        sizeof(path),
        gobj_yuno_role(),
        gobj_yuno_realm_owner(),
        gobj_yuno_realm_id(),
        "",
        "",
        FALSE
    );
    if(!empty_string(path)) {
        rmrdir(path);
    }

    priv->timer = gobj_create_pure_child(gobj_name(gobj), C_TIMER, 0, gobj);

    /*
     *  libjwt allocates with gbmem, as C_AUTHZ makes it in a real control
     *  center (this yuno has none): the control center signs its operator
     *  assertions only then. jwt_set_alloc() hands jansson libjwt's
     *  wrappers too: back to gbmem's own pair, as C_AUTHZ does.
     */
    sys_malloc_fn_t malloc_func;
    sys_realloc_fn_t realloc_func;
    sys_calloc_fn_t calloc_func;
    sys_free_fn_t free_func;
    gbmem_get_allocators(&malloc_func, &realloc_func, &calloc_func, &free_func);
    jwt_set_alloc(malloc_func, free_func);
    sys_malloc_fn_t json_malloc_func;
    sys_free_fn_t json_free_func;
    gbmem_get_json_allocators(&json_malloc_func, &json_free_func);
    json_set_alloc_funcs(json_malloc_func, json_free_func);
}

/***************************************************************************
 *              Framework Method Start
 ***************************************************************************/
PRIVATE int mt_start(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_start(priv->timer);
    return 0;
}

/***************************************************************************
 *              Framework Method Stop
 ***************************************************************************/
PRIVATE int mt_stop(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    clear_timeout(priv->timer);
    gobj_stop(priv->timer);
    return 0;
}

/***************************************************************************
 *              Framework Method Play
 ***************************************************************************/
PRIVATE int mt_play(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*
     *  Once the control center plays: its treedb is open then
     */
    set_timeout(priv->timer, 100);
    return 0;
}




            /***************************
             *      Local Methods
             ***************************/




/***************************************************************************
 *  A failed check: logged (the FIFO of expected logs fails too), -1
 ***************************************************************************/
PRIVATE int fail(hgobj gobj, const char *what, const char *detail)
{
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INTERNAL,
        "msg",          "%s", "TEST FAIL",
        "what",         "%s", what,
        "detail",       "%s", detail? detail : "",
        NULL
    );
    return -1;
}

/***************************************************************************
 *  A request of a web client on `channel_name`, as the C_IEVENT_SRV of
 *  __top_side__ hands it to the control center: its hop on the stack.
 ***************************************************************************/
PRIVATE json_t *client_kw(const char *channel_name)
{
    return json_pack("{s:s, s:{s:[{s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s}]}}",
        "__username__", "alice",
        "__md_iev__",
            "ievent_gate_stack",
                "dst_yuno", "",
                "dst_role", "",
                "dst_service", "controlcenter",
                "src_yuno", "browser",
                "src_role", "gui_agent",
                "src_service", "gui",
                "user", "alice",
                "host", "browser",
                "input_service", "__top_side__",
                "input_channel", channel_name
    );
}

/***************************************************************************
 *  A web client connects on `channel`
 ***************************************************************************/
PRIVATE void client_opens(hgobj gobj, hgobj channel)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_write_bool_attr(channel, "opened", TRUE);
    gobj_send_event(priv->cc, EV_ON_OPEN,
        json_pack("{s:{s:I}}", "__temp__", "channel_gobj", (json_int_t)(uintptr_t)channel),
        priv->top_side
    );
}

/***************************************************************************
 *  The web client of `channel` leaves
 ***************************************************************************/
PRIVATE void client_closes(hgobj gobj, hgobj channel)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_write_bool_attr(channel, "opened", FALSE);
    gobj_send_event(priv->cc, EV_ON_CLOSE,
        json_pack("{s:{s:I}}", "__temp__", "channel_gobj", (json_int_t)(uintptr_t)channel),
        priv->top_side
    );
}

/***************************************************************************
 *  The agent's channel closes, as __input_side__ says it (the agent's
 *  C_IEVENT_SRV stays in session: only the control center is told)
 ***************************************************************************/
PRIVATE void agent_closes(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_send_event(priv->cc, EV_ON_CLOSE,
        json_pack("{s:{s:I}}", "__temp__", "channel_gobj", (json_int_t)(uintptr_t)priv->agent_channel),
        priv->input_side
    );
}

/***************************************************************************
 *  What reached a peer since the last time (yours)
 ***************************************************************************/
PRIVATE json_t *take_received(hgobj peer)
{
    json_t *received = json_incref(gobj_read_user_data(peer, "received"));
    gobj_write_user_data(peer, "received", json_array());
    return received;
}

/***************************************************************************
 *  The last request the agent got (yours), or NULL (a fail)
 ***************************************************************************/
PRIVATE json_t *agent_request(hgobj gobj, const char *what)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *received = take_received(priv->agent_wire);
    size_t n = json_array_size(received);
    json_t *kw = n? json_incref(json_object_get(json_array_get(received, n-1), "kw")) : NULL;
    JSON_DECREF(received)
    if(!kw) {
        fail(gobj, what, "the agent got no request");
    }
    return kw;
}

/***************************************************************************
 *  The agent sends `event` with `jn_data` (owned, the PTY's {name, ...} of
 *  a console) back along the route of `request` (not owned)
 ***************************************************************************/
PRIVATE void agent_sends_data(
    hgobj gobj,
    gobj_event_t event,
    json_t *request,
    int result,
    const char *comment,
    json_t *jn_data
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *kw = msg_iev_build_response(
        gobj,
        result,
        json_string(comment),
        0,
        jn_data,
        json_deep_copy(request)
    );
    kw_set_subdict_value(gobj, kw, "__temp__", "channel_gobj",
        json_integer((json_int_t)(uintptr_t)priv->agent_channel));
    gobj_send_event(priv->cc, event, kw, priv->input_side);
}

/***************************************************************************
 *  The agent sends `event` back along the route of `request` (not owned),
 *  as C_AGENT does: msg_iev_build_response() on the request, arriving
 *  from its channel of __input_side__.
 ***************************************************************************/
PRIVATE void agent_sends(hgobj gobj, gobj_event_t event, json_t *request, int result, const char *comment)
{
    agent_sends_data(gobj, event, request, result, comment, NULL);
}

/***************************************************************************
 *  How many of `event` reached `peer`; the received are taken
 ***************************************************************************/
PRIVATE int count_received(hgobj peer, const char *event, const char *comment_part)
{
    json_t *received = take_received(peer);
    int n = 0;
    size_t idx; json_t *jn;
    json_array_foreach(received, idx, jn) {
        const char *ev = json_string_value(json_object_get(jn, "event"));
        if(!ev || strcmp(ev, event)!=0) {
            continue;
        }
        if(comment_part) {
            const char *comment = json_string_value(
                json_object_get(json_object_get(jn, "kw"), "comment")
            );
            if(!comment || !strstr(comment, comment_part)) {
                continue;
            }
        }
        n++;
    }
    JSON_DECREF(received)
    return n;
}

/***************************************************************************
 *  A command's answer (owned): the result and a part of the comment
 ***************************************************************************/
PRIVATE int check_response(
    hgobj gobj,
    json_t *response,   // owned
    int expected_result,
    const char *comment_part,
    const char *what
)
{
    int ret = 0;
    if(!response) {
        return fail(gobj, what, "no answer");
    }
    int result = (int)kw_get_int(gobj, response, "result", -99, KW_WILD_NUMBER);
    const char *comment = kw_get_str(gobj, response, "comment", "", 0);
    if(result != expected_result) {
        ret = fail(gobj, what, comment);
    } else if(comment_part && !strstr(comment, comment_part)) {
        ret = fail(gobj, what, comment);
    }
    JSON_DECREF(response)
    return ret;
}

/***************************************************************************
 *  A channel of a side
 ***************************************************************************/
PRIVATE hgobj create_peer(const char *name, hgobj parent)
{
    hgobj peer = gobj_create(name, C_TEST_CC_PEER, 0, parent);
    gobj_start(peer);
    return peer;
}

/***************************************************************************
 *  The agent of AGENT_HOST says its session is open (EV_ON_OPEN of
 *  __input_side__): the control center writes its node's record, whose
 *  hostname is what names the node in command-agent
 ***************************************************************************/
PRIVATE void agent_opens(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    hgobj srv = gobj_child_by_name(priv->agent_channel, "agent-1");
    gobj_send_event(priv->cc, EV_ON_OPEN,
        json_pack("{s:{s:I}, s:O}",
            "__temp__", "channel_gobj", (json_int_t)(uintptr_t)priv->agent_channel,
            "identity_card", gobj_read_json_attr(srv, "identity_card")
        ),
        priv->input_side
    );
}

/***************************************************************************
 *  The agent of AGENT_HOST, connected: a C_IEVENT_SRV in session in a
 *  channel of __input_side__, over a peer that decodes what it is sent.
 ***************************************************************************/
PRIVATE int connect_agent(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->agent_channel = create_peer("agent-1", priv->input_side);
    priv->agent_wire = create_peer("agent-1-wire", priv->agent_channel);

    json_t *kw_srv = json_pack("{s:s, s:s, s:s, s:{s:s, s:b, s:{s:[{s:s}]}}}",
        "client_yuno_role", "yuneta_agent",
        "client_yuno_name", AGENT_HOST,
        "client_yuno_service", "agent",
        "identity_card",
            "id", "uuid-" AGENT_HOST,
            "knows_operator_assertion", 1,
            "__md_iev__",
                "ievent_gate_stack",
                    "host", AGENT_HOST
    );
    hgobj srv = gobj_create("agent-1", C_IEVENT_SRV, kw_srv, priv->agent_channel);
    if(!srv) {
        return fail(gobj, "connect_agent", "cannot create the C_IEVENT_SRV");
    }
    gobj_set_bottom_gobj(srv, priv->agent_wire);
    gobj_start(srv);
    gobj_change_state(srv, ST_SESSION);
    agent_opens(gobj);
    return 0;
}

/***************************************************************************
 *  5. What the agent sends back reaches a channel only while it is the
 *     connection that asked
 ***************************************************************************/
PRIVATE int test_late_answers_to_another_client(hgobj gobj, hgobj client)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int ret = 0;

    json_t *kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "agent_id", json_string(AGENT_HOST));
    json_object_set_new(kw, "cmd2agent", json_string("list-yunos"));
    ret += check_response(gobj, gobj_command(priv->cc, "command-agent", kw, client),
        0, 0, "command-agent");
    json_t *command = agent_request(gobj, "command-agent reaches the agent");

    kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "agent_id", json_string(AGENT_HOST));
    json_object_set_new(kw, "stats2agent", json_string("stats-yuno"));
    ret += check_response(gobj, gobj_command(priv->cc, "stats-agent", kw, client),
        0, 0, "stats-agent");
    json_t *stats = agent_request(gobj, "stats-agent reaches the agent");

    kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "agent_id", json_string(AGENT_HOST));
    json_object_set_new(kw, "cmd2agent", json_string("open-console"));
    ret += check_response(gobj, gobj_command(priv->cc, "command-agent", kw, client),
        0, 0, "command-agent open-console");
    json_t *console = agent_request(gobj, "open-console reaches the agent");

    if(!command || !stats || !console) {
        JSON_DECREF(command)
        JSON_DECREF(stats)
        JSON_DECREF(console)
        return -1;
    }

    agent_sends(gobj, EV_TTY_OPEN, console, 0, "tty open");
    if(count_received(client, EV_TTY_OPEN, "tty open") != 1) {
        ret += fail(gobj, "the mirror opens on the client that asked", "");
    }

    /*
     *  The agent goes: the client of its mirror is dropped. The agent's
     *  channel names it as the mirror opened it (read from a freed frame
     *  up to 7.25.20).
     */
    agent_closes(gobj);
    if(count_received(client, EV_DROP, 0) != 1) {
        ret += fail(gobj, "the agent's close drops the client of its mirror", "");
    }
    /*
     *  The client opens it again (the agent's new channel relays only to
     *  a client that asked it, case 49): the agent opens it again
     */
    kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "agent_id", json_string(AGENT_HOST));
    json_object_set_new(kw, "cmd2agent", json_string("open-console"));
    ret += check_response(gobj, gobj_command(priv->cc, "command-agent", kw, client),
        0, 0, "command-agent open-console again");
    json_decref(agent_request(gobj, "open-console again reaches the agent"));
    agent_sends(gobj, EV_TTY_OPEN, console, 0, "tty open again");
    if(count_received(client, EV_TTY_OPEN, "tty open again") != 1) {
        ret += fail(gobj, "the mirror opens again on the client that asked", "");
    }

    /*
     *  The asker goes, another client takes its channel
     */
    client_closes(gobj, client);
    client_opens(gobj, client);

    agent_sends(gobj, EV_MT_COMMAND_ANSWER, command, 0, "late command answer");
    agent_sends(gobj, EV_MT_STATS_ANSWER, stats, 0, "late stats answer");
    agent_sends(gobj, EV_TTY_DATA, console, 0, "late tty data");
    agent_sends(gobj, EV_TTY_DATA, console, 0, "late tty data");
    agent_sends(gobj, EV_TTY_OPEN, console, 0, "late tty open");

    json_t *received = take_received(client);
    if(json_array_size(received) != 0) {
        char *s = json_dumps(received, JSON_COMPACT);
        ret += fail(gobj, "what the agent sent back for a connection that is gone reached the next one", s);
        gbmem_free(s);
    }
    JSON_DECREF(received)

    JSON_DECREF(command)
    JSON_DECREF(stats)

    /*
     *  The new connection's own answer does reach it
     */
    kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "agent_id", json_string(AGENT_HOST));
    json_object_set_new(kw, "cmd2agent", json_string("list-yunos"));
    ret += check_response(gobj, gobj_command(priv->cc, "command-agent", kw, client),
        0, 0, "command-agent of the new connection");
    command = agent_request(gobj, "command-agent of the new connection reaches the agent");
    if(command) {
        agent_sends(gobj, EV_MT_COMMAND_ANSWER, command, 0, "own answer");
        JSON_DECREF(command)
    }
    if(count_received(client, EV_MT_COMMAND_ANSWER, "own answer") != 1) {
        ret += fail(gobj, "the new connection gets its own answer", "");
    }

    /*
     *  The agent goes: the mirror's client, gone, is not the new one
     */
    agent_closes(gobj);
    if(count_received(client, EV_DROP, 0) != 0) {
        ret += fail(gobj, "the agent's close dropped the connection that took the mirror's channel", "");
    }

    agent_sends(gobj, EV_TTY_CLOSE, console, 0, "late tty close");
    JSON_DECREF(console)
    received = take_received(client);
    if(json_array_size(received) != 0) {
        char *s = json_dumps(received, JSON_COMPACT);
        ret += fail(gobj, "the mirror of a connection that is gone reached the next one", s);
        gbmem_free(s);
    }
    JSON_DECREF(received)
    return ret;
}

/***************************************************************************
 *  6. A web client cannot send what only an agent sends: an answer or a
 *     stream injected from __top_side__, routed by the client to another
 *     client's channel and connection, reaches nobody.
 *     First, a frame that the client writes by hand with a "__temp__" of
 *     its own whose channel is an address it chose: decoded as
 *     __top_side__'s C_IEVENT_SRV decodes it, and given its channel as
 *     C_IOGATE gives it. It is the first of the drops window, so its
 *     channel is read for the warning: up to 7.30.26 the peer's list was
 *     left in place (C_IOGATE could not write into it) and the address
 *     was read, a SIGSEGV in is_from_agent_side(). The bytes are written
 *     by hand, as a peer writes them: iev_create_to_gbuffer() leaves
 *     "__temp__" out of every frame. Up to 7.34.37 case 4 sent it, as the
 *     answer of a step of a scenario run.
 ***************************************************************************/
PRIVATE int test_injected_agent_events(hgobj gobj, hgobj victim, hgobj attacker)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int ret = 0;

    gbuffer_t *frame = gbuffer_create(256, 256*1024);
    if(frame) {
        gbuffer_printf(frame,
            "{\"event\": \"%s\", \"kw\": {\"__temp__\": [%lld], "
            "\"result\": 0, \"comment\": \"forged by a client\"}}",
            EV_MT_COMMAND_ANSWER,
            (long long)0x41414141
        );
    }
    gobj_event_t frame_event = NULL;
    json_t *forged = frame? iev_create_from_gbuffer(gobj, &frame_event, frame, 1) : NULL;
    if(!forged || frame_event != EV_MT_COMMAND_ANSWER) {
        KW_DECREF(forged)
        return fail(gobj, "the frame of a client is decoded", "");
    }
    kw_set_subdict_value(gobj, forged, "__temp__", "channel",
        json_string(gobj_name(attacker)));
    kw_set_subdict_value(gobj, forged, "__temp__", "channel_gobj",
        json_integer((json_int_t)(uintptr_t)attacker));
    gobj_send_event(priv->cc, EV_MT_COMMAND_ANSWER, forged, priv->top_side);

    gobj_event_t events[] = {
        EV_MT_COMMAND_ANSWER,
        EV_MT_STATS_ANSWER,
        EV_TTY_OPEN,
        EV_TTY_DATA,
        EV_TTY_CLOSE,
        EV_YUNO_STATS,
        EV_READ_FILE,
        EV_NODE_ALERTS,
        EV_LOG_ERRORS,
        EV_STORE_KEY_COPY,
        EV_STORE_KEY_KEPT,
        0
    };
    json_int_t victim_connection = json_integer_value(
        gobj_read_user_data(victim, "cc_connection")
    );
    for(int i=0; events[i]; i++) {
        json_t *kw = json_pack("{s:i, s:s, s:{s:[{s:s}, {s:s, s:I}]}, s:{s:I}}",
            "result", 0,
            "comment", "injected by a client",
            "__md_iev__",
                "ievent_gate_stack",
                    "dst_service", gobj_name(victim),
                    "dst_service", "gui",
                    "cc_connection", victim_connection,
            "__temp__",
                "channel_gobj", (json_int_t)(uintptr_t)attacker
        );
        gobj_send_event(priv->cc, events[i], kw, priv->top_side);
    }

    json_t *received = take_received(victim);
    if(json_array_size(received) != 0) {
        char *s = json_dumps(received, JSON_COMPACT);
        ret += fail(gobj, "what a client injected as an agent reached another client", s);
        gbmem_free(s);
    }
    JSON_DECREF(received)
    json_t *mirrors = gobj_read_user_data(attacker, "tty_mirrors");
    if(json_object_size(mirrors) != 0) {
        ret += fail(gobj, "a client's channel took a mirror it injected", "");
    }
    return ret;
}

/***************************************************************************
 *  `client` opens `console` through the agent (yours: the route the agent
 *  keeps), and the agent says it open
 ***************************************************************************/
PRIVATE json_t *open_console(hgobj gobj, hgobj client, const char *console)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "agent_id", json_string(AGENT_HOST));
    json_object_set_new(kw, "cmd2agent", json_string("open-console"));
    json_object_set_new(kw, "name", json_string(console));
    check_response(gobj, gobj_command(priv->cc, "command-agent", kw, client),
        0, 0, "command-agent open-console");
    json_t *route = agent_request(gobj, "open-console reaches the agent");
    if(route) {
        agent_sends_data(gobj, EV_TTY_OPEN, route, 0, "tty open",
            json_pack("{s:s}", "name", console));
    }
    if(count_received(client, EV_TTY_OPEN, "tty open") != 1) {
        fail(gobj, "a console opens on its client", console);
    }
    return route;
}

/***************************************************************************
 *  7. Several consoles mirrored through one agent's channel: when the
 *     agent goes, the client of each is dropped, once; a console opened
 *     again by another client is that client's, as the agent routes it; a
 *     console closed drops nobody
 ***************************************************************************/
PRIVATE int test_several_mirrors(hgobj gobj, hgobj client_a, hgobj client_b)
{
    int ret = 0;

    /*  Two clients, two consoles  */
    json_t *route_a = open_console(gobj, client_a, "console-a");
    json_t *route_b = open_console(gobj, client_b, "console-b");
    agent_closes(gobj);
    if(count_received(client_a, EV_DROP, 0) != 1 || count_received(client_b, EV_DROP, 0) != 1) {
        ret += fail(gobj, "the agent's close drops the client of each console", "");
    }
    JSON_DECREF(route_a)
    JSON_DECREF(route_b)

    /*  One console, opened again by another client  */
    route_a = open_console(gobj, client_a, "console-a");
    route_b = open_console(gobj, client_b, "console-a");
    agent_closes(gobj);
    if(count_received(client_a, EV_DROP, 0) != 0 || count_received(client_b, EV_DROP, 0) != 1) {
        ret += fail(gobj, "a console opened again is its last client's", "");
    }
    JSON_DECREF(route_a)
    JSON_DECREF(route_b)

    /*  One client, two consoles, one closed  */
    route_a = open_console(gobj, client_a, "console-a");
    route_b = open_console(gobj, client_a, "console-b");
    agent_sends_data(gobj, EV_TTY_CLOSE, route_b, 0, "tty close",
        json_pack("{s:s}", "name", "console-b"));
    if(count_received(client_a, EV_TTY_CLOSE, "tty close") != 1) {
        ret += fail(gobj, "a console closes on its client", "");
    }
    agent_closes(gobj);
    if(count_received(client_a, EV_DROP, 0) != 1) {
        ret += fail(gobj, "the agent's close drops a client of two consoles once", "");
    }
    JSON_DECREF(route_a)
    JSON_DECREF(route_b)
    return ret;
}

/***************************************************************************
 *  What command-agent tells the agent in `__relays__` (yours: the list, or
 *  NULL when it writes none) for a request of `client` carrying `relays`
 *  (owned, or NULL for none)
 ***************************************************************************/
PRIVATE json_t *forwarded_relays(hgobj gobj, hgobj client, json_t *relays)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "agent_id", json_string(AGENT_HOST));
    json_object_set_new(kw, "cmd2agent", json_string("watch-yuno-stats ids=1234"));
    if(relays) {
        json_object_set_new(kw, "__relays__", relays);
    }
    check_response(gobj, gobj_command(priv->cc, "command-agent", kw, client),
        0, 0, "command-agent watch-yuno-stats");
    json_t *forwarded = agent_request(gobj, "watch-yuno-stats reaches the agent");
    json_t *jn_relays = json_incref(json_object_get(forwarded, "__relays__"));
    JSON_DECREF(forwarded)
    return jn_relays;
}

/***************************************************************************
 *  8. The control center says it relays EV_YUNO_STATS only for a client
 *     that said it takes it: a ycommand through the control center is not
 *     sent readings it cannot handle
 ***************************************************************************/
PRIVATE int test_relays_only_for_who_asks(hgobj gobj, hgobj client)
{
    int ret = 0;

    json_t *jn_relays = forwarded_relays(gobj, client, NULL);
    if(jn_relays) {
        ret += fail(gobj, "a client without __relays__ is said to take EV_YUNO_STATS", "");
    }
    JSON_DECREF(jn_relays)

    jn_relays = forwarded_relays(gobj, client, json_pack("[s]", "EV_SOMETHING_ELSE"));
    if(jn_relays) {
        ret += fail(gobj, "a client whose __relays__ does not name EV_YUNO_STATS is said to take it", "");
    }
    JSON_DECREF(jn_relays)

    jn_relays = forwarded_relays(gobj, client, json_string(EV_YUNO_STATS));
    if(jn_relays) {
        ret += fail(gobj, "a __relays__ that is not a list is taken", "");
    }
    JSON_DECREF(jn_relays)

    jn_relays = forwarded_relays(gobj, client,
        json_pack("[s, s]", "EV_SOMETHING_ELSE", EV_YUNO_STATS));
    json_t *expected = json_pack("[s]", EV_YUNO_STATS);
    if(!jn_relays || !json_equal(jn_relays, expected)) {
        char *s = jn_relays? json_dumps(jn_relays, JSON_COMPACT) : 0;
        ret += fail(gobj, "a client that takes EV_YUNO_STATS: the agent is told only that", s? s : "none");
        if(s) {
            gbmem_free(s);
        }
    }
    JSON_DECREF(expected)
    JSON_DECREF(jn_relays)
    return ret;
}

/***************************************************************************
 *  48. What the agent answers to its own requests (read-file, edit-config,
 *      view-yuno-config...) reaches the client that asked by command-agent,
 *      each with its own event. The agent's channel decodes a frame only
 *      if its event is public in this yuno: up to 7.30.26 none of the seven
 *      was ("Frame of an event that is not public, refused"), the client
 *      was told "Command sent to 1 nodes" and nothing more.
 ***************************************************************************/
PRIVATE int test_agent_request_answers(hgobj gobj, hgobj client)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int ret = 0;

    struct {
        const char *cmd2agent;
        gobj_event_t event;
    } requests[] = {
        {"read-file filename=/yuneta/agent/yuneta_agent.json",  EV_READ_FILE},
        {"read-json filename=/yuneta/agent/yuneta_agent.json",  EV_READ_JSON},
        {"read-binary-file filename=/yuneta/agent/yuneta_agent",EV_READ_BINARY_FILE},
        {"edit-config id=x",                                    EV_EDIT_CONFIG},
        {"view-config id=x",                                    EV_VIEW_CONFIG},
        {"edit-yuno-config id=1234",                            EV_EDIT_YUNO_CONFIG},
        {"view-yuno-config id=1234",                            EV_VIEW_YUNO_CONFIG},
        {0, 0}
    };

    for(int i=0; requests[i].cmd2agent; i++) {
        const char *event = requests[i].event;
        if(!gclass_find_public_event(event, FALSE)) {
            ret += fail(gobj, "the agent's channel refuses the frame of an answer of the agent", event);
        }

        json_t *kw = client_kw(gobj_name(client));
        json_object_set_new(kw, "agent_id", json_string(AGENT_HOST));
        json_object_set_new(kw, "cmd2agent", json_string(requests[i].cmd2agent));
        ret += check_response(gobj, gobj_command(priv->cc, "command-agent", kw, client),
            0, "Command sent to 1 nodes", requests[i].cmd2agent);
        json_t *request = agent_request(gobj, requests[i].cmd2agent);
        if(!request) {
            ret += -1;
            continue;
        }
        agent_sends_data(gobj, event, request, 0, "the agent's answer",
            json_pack("{s:s}", "name", "yuneta_agent.json"));
        JSON_DECREF(request)
        if(count_received(client, event, "the agent's answer") != 1) {
            ret += fail(gobj, "the answer of the agent's request reaches the client that asked", event);
        }
    }
    return ret;
}

/***************************************************************************
 *  `request` (not owned, what the agent got) with its route rewritten to
 *  the channel `to` (NULL: kept) and the connection stamp of the client
 *  hop set to `connection` (-1: taken out). Yours.
 ***************************************************************************/
PRIVATE json_t *rerouted(json_t *request, const char *to, json_int_t connection)
{
    json_t *forged = json_deep_copy(request);
    json_t *stack = json_object_get(json_object_get(forged, "__md_iev__"), "ievent_gate_stack");
    json_t *top = json_array_get(stack, 0);
    json_t *client = json_array_get(stack, json_array_size(stack) - 1);
    if(to) {
        json_object_set_new(top, "src_service", json_string(to));
    }
    if(connection < 0) {
        json_object_del(client, "cc_connection");
    } else {
        json_object_set_new(client, "cc_connection", json_integer(connection));
    }
    return forged;
}

/***************************************************************************
 *  49. What an agent answers (a command, a stats, its own requests) and
 *      streams (a console, the readings of a watch) reaches only a client
 *      that asked THAT agent, in the connection it holds now. The agent writes the route of its answers: up to 7.30.26
 *      an agent could send them to any web client of the control center,
 *      naming its channel, with the connection stamp of that client or
 *      with none. The answers that do not go: ONE WARNING (a window), the
 *      rest counted.
 ***************************************************************************/
PRIVATE int test_agent_request_answers_unasked(hgobj gobj, hgobj client, hgobj other)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int ret = 0;

    /*  `other` connects again: this connection asked the agent nothing  */
    client_closes(gobj, other);
    client_opens(gobj, other);
    json_decref(take_received(other));
    json_int_t other_connection = json_integer_value(gobj_read_user_data(other, "cc_connection"));
    json_int_t client_connection = json_integer_value(gobj_read_user_data(client, "cc_connection"));

    json_t *kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "agent_id", json_string(AGENT_HOST));
    json_object_set_new(kw, "cmd2agent", json_string("read-file filename=/yuneta/agent/yuneta_agent.json"));
    ret += check_response(gobj, gobj_command(priv->cc, "command-agent", kw, client),
        0, "Command sent to 1 nodes", "read-file of a client");
    json_t *request = agent_request(gobj, "read-file of a client");
    if(!request) {
        return ret - 1;
    }

    gobj_event_t events[] = {
        EV_READ_FILE, EV_READ_JSON, EV_READ_BINARY_FILE, EV_EDIT_CONFIG,
        EV_VIEW_CONFIG, EV_EDIT_YUNO_CONFIG, EV_VIEW_YUNO_CONFIG,
        EV_MT_COMMAND_ANSWER, EV_MT_STATS_ANSWER,
        /*  A console and a watch: up to 7.30.26 relayed to any client  */
        EV_TTY_OPEN, EV_TTY_DATA, EV_TTY_CLOSE, EV_YUNO_STATS, 0
    };
    for(int i=0; events[i]; i++) {
        /*  To the client that asked nothing, with its own stamp  */
        json_t *forged = rerouted(request, gobj_name(other), other_connection);
        agent_sends_data(gobj, events[i], forged, 0, "forged for a client that did not ask",
            json_pack("{s:s}", "name", "evil"));
        JSON_DECREF(forged)
        /*  To it with no stamp  */
        forged = rerouted(request, gobj_name(other), -1);
        agent_sends_data(gobj, events[i], forged, 0, "forged with no stamp",
            json_pack("{s:s}", "name", "evil"));
        JSON_DECREF(forged)
        /*  To the client that asked, with no stamp  */
        forged = rerouted(request, NULL, -1);
        agent_sends_data(gobj, events[i], forged, 0, "forged with no stamp",
            json_pack("{s:s}", "name", "evil"));
        JSON_DECREF(forged)
    }
    json_t *received = take_received(other);
    if(json_array_size(received) != 0) {
        char *s = json_dumps(received, JSON_COMPACT);
        ret += fail(gobj, "an answer of an agent reached a client that did not ask it", s);
        gbmem_free(s);
    }
    JSON_DECREF(received)
    received = take_received(client);
    if(json_array_size(received) != 0) {
        char *s_ = json_dumps(received, JSON_COMPACT);
        ret += fail(gobj, "an answer of an agent with no connection stamp reached the client", s_);
        gbmem_free(s_);
    }
    JSON_DECREF(received)

    /*  What must still go: the agent's answer, to the client that asked  */
    json_t *legit = rerouted(request, NULL, client_connection);
    agent_sends_data(gobj, EV_READ_FILE, legit, 0, "the agent's answer",
        json_pack("{s:s}", "name", "yuneta_agent.json"));
    JSON_DECREF(legit)
    if(count_received(client, EV_READ_FILE, "the agent's answer") != 1) {
        ret += fail(gobj, "the answer of the agent's request reaches the client that asked", "");
    }
    JSON_DECREF(request)
    return ret;
}

/***************************************************************************
 *  50. A web client that does not take what is relayed to it: its queue
 *      holds client_max_tx_queue messages (the test writes the attribute of
 *      its channel, as C_TCP's). A console's output for it drops the
 *      client, ONE WARNING, and nothing more is relayed to that connection.
 *      Up to 7.30.26 its queue grew with all of it.
 ***************************************************************************/
PRIVATE int test_client_that_does_not_take(hgobj gobj, hgobj client)
{
    int ret = 0;

    json_t *route = open_console(gobj, client, "full");
    if(!route) {
        return -1;
    }
    gobj_write_integer_attr(client, "cur_tx_queue", 8192);
    for(int i=0; i<3; i++) {
        agent_sends_data(gobj, EV_TTY_DATA, route, 0, "output",
            json_pack("{s:s, s:s}", "name", "full", "content64", "eHg="));
    }
    json_t *received = take_received(client);
    int drops = 0, data = 0;
    size_t idx; json_t *jn;
    json_array_foreach(received, idx, jn) {
        const char *ev = json_string_value(json_object_get(jn, "event"));
        if(ev && strcmp(ev, EV_DROP)==0) {
            drops++;
        } else if(ev && strcmp(ev, EV_TTY_DATA)==0) {
            data++;
        }
    }
    JSON_DECREF(received)
    if(drops != 1 || data != 0) {
        char d[64];
        snprintf(d, sizeof(d), "drops %d, data %d", drops, data);
        ret += fail(gobj, "a client that does not take is dropped once, and gets nothing", d);
    }

    /*  It connects again, and takes: what is relayed reaches it  */
    gobj_write_integer_attr(client, "cur_tx_queue", 0);
    client_closes(gobj, client);
    client_opens(gobj, client);
    JSON_DECREF(route)
    route = open_console(gobj, client, "full");
    if(route) {
        agent_sends_data(gobj, EV_TTY_DATA, route, 0, "output",
            json_pack("{s:s, s:s}", "name", "full", "content64", "eHg="));
        if(count_received(client, EV_TTY_DATA, 0) != 1) {
            ret += fail(gobj, "a client that takes gets the console's output", "");
        }
        agent_sends_data(gobj, EV_TTY_CLOSE, route, 0, "tty close",
            json_pack("{s:s}", "name", "full"));
        json_decref(take_received(client));
    }
    JSON_DECREF(route)
    return ret;
}

/***************************************************************************
 *  51. A web client that does not take the answers of an agent: a message
 *      is a frame of any size (an answer can be 200 MB), so what it holds
 *      is bounded in bytes too, client_max_tx_bytes (the client's channel
 *      counts, as C_TCP's cur_tx_bytes, what is sent to it while it holds).
 *      Sixteen answers of 1 MB with a bound of 4 MB: the client gets what
 *      fits, is dropped ONCE (the WARNING of case 50), and nothing more is
 *      relayed to that connection. Up to the fix the bound counted
 *      messages only, and sixteen answers of 24 MB took the control center
 *      from 15 to 408 MB with no warning.
 ***************************************************************************/
PRIVATE int test_client_that_holds_bytes(hgobj gobj, hgobj client)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int ret = 0;

    json_int_t bound0 = gobj_read_integer_attr(priv->cc, "client_max_tx_bytes");
    if(bound0 != 32*1024*1024) {
        char d[64];
        snprintf(d, sizeof(d), "%ld", (long)bound0);
        ret += fail(gobj, "client_max_tx_bytes is 32 MB by default", d);
    }
    const json_int_t bound = 4*1024*1024;
    gobj_write_integer_attr(priv->cc, "client_max_tx_bytes", bound);

    json_t *kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "agent_id", json_string(AGENT_HOST));
    json_object_set_new(kw, "cmd2agent", json_string("read-file filename=/yuneta/agent/big"));
    ret += check_response(gobj, gobj_command(priv->cc, "command-agent", kw, client),
        0, "Command sent to 1 nodes", "read-file of a client that holds");
    json_t *request = agent_request(gobj, "read-file of a client that holds");
    if(!request) {
        gobj_write_integer_attr(priv->cc, "client_max_tx_bytes", bound0);
        return ret - 1;
    }

    size_t big = 1024*1024;
    char *content = gbmem_malloc(big + 1);
    memset(content, 'A', big);
    content[big] = 0;
    gobj_write_bool_attr(client, "holding", TRUE);
    for(int i=0; i<16; i++) {
        agent_sends_data(gobj, EV_READ_FILE, request, 0, "a big answer",
            json_pack("{s:s, s:s}", "name", "big", "content64", content));
    }
    gbmem_free(content);
    JSON_DECREF(request)

    json_int_t held = gobj_read_integer_attr(client, "cur_tx_bytes");
    json_t *received = take_received(client);
    int drops = 0, answers = 0, after_drop = 0;
    size_t idx; json_t *jn;
    json_array_foreach(received, idx, jn) {
        const char *ev = json_string_value(json_object_get(jn, "event"));
        if(ev && strcmp(ev, EV_DROP)==0) {
            drops++;
        } else if(ev && strcmp(ev, EV_READ_FILE)==0) {
            answers++;
            if(drops) {
                after_drop++;
            }
        }
    }
    JSON_DECREF(received)
    if(drops != 1 || answers < 4 || after_drop != 0 ||
            held < bound || held > bound + (json_int_t)(2*big)) {
        char d[128];
        snprintf(d, sizeof(d), "drops %d, answers %d (%d after the drop), held %ld bytes",
            drops, answers, after_drop, (long)held);
        ret += fail(gobj, "a client that holds what it is sent is dropped once at the bound in bytes", d);
    }

    gobj_write_bool_attr(client, "holding", FALSE);
    gobj_write_integer_attr(client, "cur_tx_bytes", 0);
    client_closes(gobj, client);
    client_opens(gobj, client);
    json_decref(take_received(client));
    gobj_write_integer_attr(priv->cc, "client_max_tx_bytes", bound0);
    return ret;
}

/***************************************************************************
 *  52. A client asks an agent and leaves before the answer: the answer is
 *      dropped as "requester gone" (an INFO), not as an answer for a client
 *      that did not ask (the WARNING of case 49, which names the agent as a
 *      forger, and whose count it joined). Up to the fix the closed channel
 *      had no connection, so the check of the stamp ran first and failed.
 ***************************************************************************/
PRIVATE int test_answer_for_a_client_gone(hgobj gobj, hgobj client)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int ret = 0;

    json_t *kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "agent_id", json_string(AGENT_HOST));
    json_object_set_new(kw, "cmd2agent", json_string("read-file filename=/yuneta/agent/yuneta_agent.json"));
    ret += check_response(gobj, gobj_command(priv->cc, "command-agent", kw, client),
        0, "Command sent to 1 nodes", "read-file of a client that leaves");
    json_t *request = agent_request(gobj, "read-file of a client that leaves");
    if(!request) {
        return ret - 1;
    }
    client_closes(gobj, client);
    agent_sends_data(gobj, EV_READ_FILE, request, 0, "the agent's answer",
        json_pack("{s:s}", "name", "yuneta_agent.json"));
    agent_sends(gobj, EV_MT_COMMAND_ANSWER, request, 0, "the agent's answer");
    JSON_DECREF(request)
    json_t *received = take_received(client);
    if(json_array_size(received) != 0) {
        ret += fail(gobj, "an answer reached a client that is gone", "");
    }
    JSON_DECREF(received)
    client_opens(gobj, client);
    json_decref(take_received(client));
    return ret;
}

/***************************************************************************
 *  53. An EV_TTY_OPEN for a client that left plants nothing: the next
 *      client that takes its channel is not the mirror of that console.
 *      The agent's close then drops nobody, and nothing of the console
 *      reaches the new client. Up to the fix the open of a closed channel
 *      recorded a mirror with no connection (0), and the agent's close
 *      dropped whoever held that channel then.
 ***************************************************************************/
PRIVATE int test_tty_open_for_a_client_gone(hgobj gobj, hgobj client)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int ret = 0;

    json_t *kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "agent_id", json_string(AGENT_HOST));
    json_object_set_new(kw, "cmd2agent", json_string("open-console"));
    json_object_set_new(kw, "name", json_string("gone"));
    ret += check_response(gobj, gobj_command(priv->cc, "command-agent", kw, client),
        0, 0, "open-console of a client that leaves");
    json_t *route = agent_request(gobj, "open-console of a client that leaves");
    if(!route) {
        return ret - 1;
    }
    client_closes(gobj, client);
    agent_sends_data(gobj, EV_TTY_OPEN, route, 0, "tty open",
        json_pack("{s:s}", "name", "gone"));
    JSON_DECREF(route)
    client_opens(gobj, client);     // the next client takes the channel
    json_decref(take_received(client));
    json_t *mirrors = gobj_read_user_data(priv->agent_channel, "tty_mirrors");
    if(json_object_get(mirrors, "gone")) {
        ret += fail(gobj, "an open for a client that left records a mirror", "");
    }

    agent_closes(gobj);
    json_t *received = take_received(client);
    if(json_array_size(received) != 0) {
        char *s = json_dumps(received, JSON_COMPACT);
        ret += fail(gobj, "an open for a client that left made the next client of its channel a mirror", s);
        gbmem_free(s);
    }
    JSON_DECREF(received)
    return ret;
}

/***************************************************************************
 *  The agent of `channel` sends `event` with `jn_data` (owned) back along
 *  the route of `request` (not owned)
 ***************************************************************************/
PRIVATE void agent_of_sends_data(
    hgobj gobj,
    hgobj channel,
    gobj_event_t event,
    json_t *request,
    const char *comment,
    json_t *jn_data
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *kw = msg_iev_build_response(
        gobj,
        0,
        json_string(comment),
        0,
        jn_data,
        json_deep_copy(request)
    );
    kw_set_subdict_value(gobj, kw, "__temp__", "channel_gobj",
        json_integer((json_int_t)(uintptr_t)channel));
    gobj_send_event(priv->cc, event, kw, priv->input_side);
}

/***************************************************************************
 *  `client` sends `cmd2agent` to `agent_id` (`channel`) by command-agent:
 *  the request its agent got (yours), or NULL (a fail)
 ***************************************************************************/
PRIVATE json_t *ask_agent_of(
    hgobj gobj,
    hgobj client,
    hgobj channel,
    const char *agent_id,
    const char *cmd2agent,
    BOOL relays_yuno_stats
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "agent_id", json_string(agent_id));
    json_object_set_new(kw, "cmd2agent", json_string(cmd2agent));
    if(relays_yuno_stats) {
        json_object_set_new(kw, "__relays__", json_pack("[s]", EV_YUNO_STATS));
    }
    if(check_response(gobj, gobj_command(priv->cc, "command-agent", kw, client),
            0, "Command sent to 1 nodes", cmd2agent) < 0) {
        return NULL;
    }
    json_t *received = take_received(wire_of(channel));
    size_t n = json_array_size(received);
    json_t *request = n? json_incref(json_object_get(json_array_get(received, n-1), "kw")) : NULL;
    JSON_DECREF(received)
    if(!request) {
        fail(gobj, "the agent got no request", cmd2agent);
    }
    return request;
}

/***************************************************************************
 *  The channel of an agent closes, as __input_side__ says it
 ***************************************************************************/
PRIVATE void agent_channel_closes(hgobj gobj, hgobj channel)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_send_event(priv->cc, EV_ON_CLOSE,
        json_pack("{s:{s:I}}", "__temp__", "channel_gobj", (json_int_t)(uintptr_t)channel),
        priv->input_side
    );
}

/***************************************************************************
 *  54. What an agent streams reaches a client only for what that client
 *      asked THAT agent: a console it asked that agent to open, a watch it
 *      asked of that agent. The client opens a console on node1 (A) and
 *      sends `help` to another node (B). With the route and the stamp of
 *      that `help`, B sends the output and the close of A's console, the
 *      open of a console nobody opened and a reading of no watch: none
 *      reaches the client, B's channel records no mirror, and B's close
 *      does not drop the client. Then what must still work, from one tab:
 *      A's console; a console opened on B (its name in the line), whose
 *      route still does not carry A's console; a watch asked of B; and,
 *      after the client connects again, A's console opened again.
 *      Up to 7.30.26 (and with the stamp rule of case 49 alone) B's
 *      output and close reached A's console, its open planted a mirror,
 *      and its close dropped the client.
 ***************************************************************************/
PRIVATE int test_streams_of_another_agent(hgobj gobj, hgobj client)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int ret = 0;
    const char *tty_a = "tty_node1_tab1";
    const char *tty_b = "tty_host-sb_tab1";

    hgobj b = open_keyed_session(gobj, "sb-1", "uuid-sb", "host-sb", NULL);
    if(!b) {
        return -1;  // Error already logged
    }
    json_decref(take_received(client));

    json_t *route_a = open_console(gobj, client, tty_a);
    json_t *help_b = ask_agent_of(gobj, client, b, "host-sb", "help", FALSE);
    if(!route_a || !help_b) {
        JSON_DECREF(route_a)
        JSON_DECREF(help_b)
        close_session(b);
        return ret - 1;
    }

    /*
     *  B forges, with the route and the stamp of the help it was asked
     */
    agent_of_sends_data(gobj, b, EV_TTY_DATA, help_b, "forged by B",
        json_pack("{s:s, s:s}", "name", tty_a, "content64", "Rk9SR0VE"));
    agent_of_sends_data(gobj, b, EV_TTY_CLOSE, help_b, "forged by B",
        json_pack("{s:s}", "name", tty_a));
    agent_of_sends_data(gobj, b, EV_TTY_OPEN, help_b, "forged by B",
        json_pack("{s:s}", "name", "tty_nobody_opened"));
    agent_of_sends_data(gobj, b, EV_YUNO_STATS, help_b, "forged by B",
        json_pack("{s:s}", "yuno_id", "1234"));
    json_t *received = take_received(client);
    if(json_array_size(received) != 0) {
        char *s = json_dumps(received, JSON_COMPACT);
        ret += fail(gobj, "an agent's stream reached a client for what it did not ask that agent", s);
        gbmem_free(s);
    }
    JSON_DECREF(received)
    if(!json_object_get(gobj_read_user_data(priv->agent_channel, "tty_mirrors"), tty_a)) {
        ret += fail(gobj, "another agent's close took the mirror of a console", "");
    }
    if(json_object_size(gobj_read_user_data(b, "tty_mirrors")) != 0) {
        ret += fail(gobj, "an open of a console nobody asked recorded a mirror", "");
    }
    agent_channel_closes(gobj, b);
    if(drops_of(client) != 0) {
        ret += fail(gobj, "an agent's close dropped a client that opened no console on it", "");
    }

    /*
     *  What must still work: A's console, and a console and a watch of B
     */
    agent_sends_data(gobj, EV_TTY_DATA, route_a, 0, "output of A",
        json_pack("{s:s}", "name", tty_a));
    if(count_received(client, EV_TTY_DATA, "output of A") != 1) {
        ret += fail(gobj, "the output of a console reaches the client that opened it", "");
    }
    char line[NAME_MAX];
    snprintf(line, sizeof(line), "open-console name=%s cx=80 cy=24", tty_b);
    json_t *route_b = ask_agent_of(gobj, client, b, "host-sb", line, FALSE);
    if(route_b) {
        agent_of_sends_data(gobj, b, EV_TTY_OPEN, route_b, "tty open of B",
            json_pack("{s:s}", "name", tty_b));
        agent_of_sends_data(gobj, b, EV_TTY_DATA, route_b, "output of B",
            json_pack("{s:s}", "name", tty_b));
        agent_sends_data(gobj, EV_TTY_DATA, route_a, 0, "output of A",
            json_pack("{s:s}", "name", tty_a));
        agent_of_sends_data(gobj, b, EV_TTY_DATA, route_b, "forged by B",
            json_pack("{s:s}", "name", tty_a));
        received = take_received(client);
        int opens = 0, outputs_b = 0, outputs_a = 0, forged = 0;
        size_t idx; json_t *jn;
        json_array_foreach(received, idx, jn) {
            const char *ev = kw_get_str(gobj, jn, "event", "", 0);
            const char *comment = kw_get_str(gobj, jn, "kw`comment", "", 0);
            if(strcmp(ev, EV_TTY_OPEN)==0 && strcmp(comment, "tty open of B")==0) {
                opens++;
            } else if(strcmp(ev, EV_TTY_DATA)==0 && strcmp(comment, "output of B")==0) {
                outputs_b++;
            } else if(strcmp(ev, EV_TTY_DATA)==0 && strcmp(comment, "output of A")==0) {
                outputs_a++;
            } else {
                forged++;
            }
        }
        JSON_DECREF(received)
        if(opens != 1 || outputs_b != 1 || outputs_a != 1) {
            ret += fail(gobj, "consoles on two nodes from one client both work", "");
        }
        if(forged != 0) {
            ret += fail(gobj, "an agent sent output of another agent's console with the route of its own", "");
        }
        JSON_DECREF(route_b)
    } else {
        ret--;
    }
    json_t *watch_b = ask_agent_of(gobj, client, b, "host-sb", "watch-yuno-stats ids=1234", TRUE);
    if(watch_b) {
        agent_of_sends_data(gobj, b, EV_YUNO_STATS, watch_b, "reading of B",
            json_pack("{s:s}", "yuno_id", "1234"));
        if(count_received(client, EV_YUNO_STATS, "reading of B") != 1) {
            ret += fail(gobj, "a reading of a watch asked of an agent reaches the client", "");
        }
        JSON_DECREF(watch_b)
    } else {
        ret--;
    }

    /*
     *  The client connects again and opens A's console again
     */
    client_closes(gobj, client);
    client_opens(gobj, client);
    json_decref(take_received(client));
    json_t *reopen_a = open_console(gobj, client, tty_a);
    if(reopen_a) {
        agent_sends_data(gobj, EV_TTY_DATA, reopen_a, 0, "output after reconnecting",
            json_pack("{s:s}", "name", tty_a));
        if(count_received(client, EV_TTY_DATA, "output after reconnecting") != 1) {
            ret += fail(gobj, "a console opened again after reconnecting works", "");
        }
        agent_sends_data(gobj, EV_TTY_CLOSE, reopen_a, 0, "tty close",
            json_pack("{s:s}", "name", tty_a));
        if(count_received(client, EV_TTY_CLOSE, "tty close") != 1) {
            ret += fail(gobj, "a console closes on its client", "");
        }
        JSON_DECREF(reopen_a)
    } else {
        ret--;
    }

    agent_channel_closes(gobj, b);
    if(json_object_size(gobj_read_user_data(b, "console_requests")) != 0 ||
            json_object_size(gobj_read_user_data(b, "watch_requests")) != 0) {
        ret += fail(gobj, "an agent's channel keeps what was asked of it after it closes", "");
    }
    close_session(b);
    if(drops_of(client) != 0) {
        ret += fail(gobj, "the close of an agent dropped a client whose console there is of an old connection", "");
    }
    JSON_DECREF(route_a)
    JSON_DECREF(help_b)
    return ret;
}

/***************************************************************************
 *  The agent of `channel` answers `request` (not owned) with `result`
 ***************************************************************************/
PRIVATE void agent_of_answers(
    hgobj gobj,
    hgobj channel,
    json_t *request,
    int result,
    const char *comment
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *kw = msg_iev_build_response(
        gobj,
        result,
        json_string(comment),
        0,
        0,
        json_deep_copy(request)
    );
    kw_set_subdict_value(gobj, kw, "__temp__", "channel_gobj",
        json_integer((json_int_t)(uintptr_t)channel));
    gobj_send_event(priv->cc, EV_MT_COMMAND_ANSWER, kw, priv->input_side);
}

/***************************************************************************
 *  `client` asks `agent_id` (`channel`) by command-agent to open the
 *  console `name`: the result of the control center's answer, and in
 *  `*request` the request the agent got (yours), NULL if none
 ***************************************************************************/
PRIVATE int ask_open_console(
    hgobj gobj,
    hgobj client,
    hgobj channel,
    const char *agent_id,
    const char *name,
    json_t **request
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "agent_id", json_string(agent_id));
    json_object_set_new(kw, "cmd2agent", json_string("open-console"));
    json_object_set_new(kw, "name", json_string(name));
    json_t *response = gobj_command(priv->cc, "command-agent", kw, client);
    int result = response? (int)kw_get_int(gobj, response, "result", -99, KW_WILD_NUMBER) : -99;
    JSON_DECREF(response)

    json_t *received = take_received(wire_of(channel));
    size_t n = json_array_size(received);
    *request = n? json_incref(json_object_get(json_array_get(received, n-1), "kw")) : NULL;
    JSON_DECREF(received)
    return result;
}

/*  How many consoles the agent of `channel` was asked to open and keeps  */
PRIVATE size_t console_requests(hgobj channel)
{
    return json_object_size(gobj_read_user_data(channel, "console_requests"));
}

/***************************************************************************
 *  55. What a client asks an agent to open lives only while it can be
 *      used. On an agent C, a new client:
 *      - 80 opens the agent does not answer yet: 64 go
 *        (MAX_CONSOLE_REQUESTS), the rest are refused here, said to the
 *        client; the agent refuses the 64, and none is kept;
 *      - 2000 opens of names of 200 bytes, each refused by the agent:
 *        none kept, and the memory of the control center flat;
 *      - a name longer than NAME_MAX is refused here;
 *      - a console opened and then closed is forgotten at its close;
 *      - a reading of a watch asked of C that names another node
 *        (`monitor_node`) reaches the client naming the node the client
 *        wrote in its watch of C;
 *      - an open not answered, and a watch: the client leaves, and neither
 *        is kept;
 *      - a link of this control center that asked C something gets C's
 *        answer, never a console's event nor a reading.
 *      Up to 7.30.26 every name was kept, refused ones too, with no bound,
 *      until the agent's channel closed (2000 names of 30 KB: 57 MB kept
 *      after the client left); a reading went with the node the agent
 *      wrote; and a link got any stream.
 ***************************************************************************/
PRIVATE int test_console_requests_bounded(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int ret = 0;
    char name[NAME_MAX + 2];
    char detail[256];

    hgobj c = open_keyed_session(gobj, "sc-1", "uuid-sc", "host-sc", NULL);
    if(!c) {
        return -1;  // Error already logged
    }
    hgobj client = create_peer("client-55", priv->top_side);
    client_opens(gobj, client);

    /*
     *  Opens not answered yet: bounded, the rest refused to the client
     */
    json_t *pending = json_array();
    int sent = 0, refused = 0, other = 0;
    for(int i=0; i<80; i++) {
        snprintf(name, sizeof(name), "tty_pending_%d", i);
        json_t *request = NULL;
        int result = ask_open_console(gobj, client, c, "host-sc", name, &request);
        if(result == 0 && request) {
            sent++;
            json_array_append_new(pending, request);
        } else if(result < 0 && !request) {
            refused++;
        } else {
            other++;
            JSON_DECREF(request)
        }
    }
    if(sent != 64 || refused != 16 || other != 0) {
        snprintf(detail, sizeof(detail), "%d sent, %d refused, %d other", sent, refused, other);
        ret += fail(gobj, "the consoles a client asked an agent and not closed are bounded", detail);
    }
    size_t idx; json_t *jn_request;
    json_array_foreach(pending, idx, jn_request) {
        agent_of_answers(gobj, c, jn_request, -1, "User not found");
    }
    JSON_DECREF(pending)
    if(count_received(client, EV_MT_COMMAND_ANSWER, "User not found") != sent) {
        ret += fail(gobj, "the agent's refusals of the opens reach the client", "");
    }
    if(console_requests(c) != 0) {
        snprintf(detail, sizeof(detail), "%d kept", (int)console_requests(c));
        ret += fail(gobj, "an open-console the agent refuses is forgotten", detail);
    }

    /*
     *  Many opens, each refused by the agent: nothing kept
     */
    size_t mem_before = get_cur_system_memory();
    char long_part[201];
    memset(long_part, 'x', sizeof(long_part) - 1);
    long_part[sizeof(long_part) - 1] = 0;
    int lost = 0;
    for(int i=0; i<2000; i++) {
        snprintf(name, sizeof(name), "%s_%d", long_part, i);
        json_t *request = NULL;
        if(ask_open_console(gobj, client, c, "host-sc", name, &request) < 0 || !request) {
            lost++;
        }
        if(request) {
            agent_of_answers(gobj, c, request, -1, "User not found");
            JSON_DECREF(request)
        }
    }
    json_decref(take_received(client));
    size_t mem_after = get_cur_system_memory();
    if(lost != 0) {
        snprintf(detail, sizeof(detail), "%d not sent", lost);
        ret += fail(gobj, "opens the agent refuses one by one are all sent", detail);
    }
    if(console_requests(c) != 0) {
        snprintf(detail, sizeof(detail), "%d kept", (int)console_requests(c));
        ret += fail(gobj, "2000 opens the agent refused are forgotten", detail);
    }
    if(mem_after > mem_before + 64*1024) {
        snprintf(detail, sizeof(detail), "%lu -> %lu bytes",
            (unsigned long)mem_before, (unsigned long)mem_after);
        ret += fail(gobj, "the memory of the control center stays flat", detail);
    }

    /*
     *  A name no agent opens
     */
    memset(name, 'y', NAME_MAX + 1);
    name[NAME_MAX + 1] = 0;
    json_t *request = NULL;
    int result = ask_open_console(gobj, client, c, "host-sc", name, &request);
    if(result >= 0 || request) {
        ret += fail(gobj, "a console name longer than NAME_MAX is refused here", "");
    }
    JSON_DECREF(request)

    /*
     *  A console opened, then closed
     */
    const char *tty_c = "tty_host-sc_tab1";
    if(ask_open_console(gobj, client, c, "host-sc", tty_c, &request) < 0 || !request) {
        ret += fail(gobj, "a console is asked of an agent", tty_c);
    } else {
        agent_of_sends_data(gobj, c, EV_TTY_OPEN, request, "tty open of C",
            json_pack("{s:s}", "name", tty_c));
        agent_of_sends_data(gobj, c, EV_TTY_DATA, request, "output of C",
            json_pack("{s:s}", "name", tty_c));
        if(count_received(client, EV_TTY_OPEN, "tty open of C") != 1) {
            ret += fail(gobj, "a console asked of an agent opens", tty_c);
        }
        agent_of_sends_data(gobj, c, EV_TTY_CLOSE, request, "tty close of C",
            json_pack("{s:s}", "name", tty_c));
        if(count_received(client, EV_TTY_CLOSE, "tty close of C") != 1) {
            ret += fail(gobj, "a console asked of an agent closes", tty_c);
        }
        if(console_requests(c) != 0) {
            ret += fail(gobj, "a console closed is forgotten", tty_c);
        }
    }
    JSON_DECREF(request)

    /*
     *  A watch of C: its readings name the node the client named C with
     */
    json_t *kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "agent_id", json_string("host-sc"));
    json_object_set_new(kw, "cmd2agent", json_string("watch-yuno-stats ids=1234"));
    json_object_set_new(kw, "__relays__", json_pack("[s]", EV_YUNO_STATS));
    kw_set_subdict_value(gobj, kw, "__md_iev__", "monitor_node", json_string("host-sc"));
    check_response(gobj, gobj_command(priv->cc, "command-agent", kw, client),
        0, "Command sent to 1 nodes", "watch-yuno-stats of C");
    json_t *received = take_received(wire_of(c));
    size_t n = json_array_size(received);
    json_t *watch_c = n? json_incref(json_object_get(json_array_get(received, n-1), "kw")) : NULL;
    JSON_DECREF(received)
    if(!watch_c) {
        ret += fail(gobj, "the watch reaches the agent", "");
    } else {
        kw_set_subdict_value(gobj, watch_c, "__md_iev__", "monitor_node", json_string("node1"));
        agent_of_sends_data(gobj, c, EV_YUNO_STATS, watch_c, "reading of C",
            json_pack("{s:s}", "yuno_id", "1234"));
        received = take_received(client);
        int readings = 0;
        const char *node = "";
        json_array_foreach(received, idx, jn_request) {
            if(strcmp(kw_get_str(gobj, jn_request, "event", "", 0), EV_YUNO_STATS)==0) {
                readings++;
                node = kw_get_str(gobj, jn_request, "kw`__md_iev__`monitor_node", "", 0);
                if(strcmp(node, "host-sc")!=0) {
                    ret += fail(gobj, "a reading names the node the client watched, not the one the agent wrote", node);
                }
            }
        }
        JSON_DECREF(received)
        if(readings != 1) {
            ret += fail(gobj, "a reading of a watch asked of an agent reaches the client", "");
        }
        JSON_DECREF(watch_c)
    }

    /*
     *  The client leaves with an open not answered and a watch
     */
    if(ask_open_console(gobj, client, c, "host-sc", "tty_left", &request) < 0 || !request) {
        ret += fail(gobj, "a console is asked of an agent", "tty_left");
    }
    JSON_DECREF(request)
    if(console_requests(c) != 1) {
        ret += fail(gobj, "an open not answered is kept while its client is there", "");
    }
    client_closes(gobj, client);
    if(console_requests(c) != 0 ||
            json_object_size(gobj_read_user_data(c, "watch_requests")) != 0) {
        ret += fail(gobj, "what a client asked an agent is forgotten when the client leaves", "");
    }

    /*
     *  A link of this control center gets C's answer, never a stream
     */
    hgobj uplink = gobj_create_service("cc_uplink55", C_IEVENT_CLI, 0, gobj);
    hgobj uplink_wire = create_peer("cc_uplink55_wire", uplink);
    gobj_set_bottom_gobj(uplink, uplink_wire);
    gobj_change_state(uplink, ST_SESSION);
    kw = json_pack("{s:s, s:s, s:s, s:{s:[{s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s}]}}",
        "__username__", "yuneta",
        "agent_id", "host-sc",
        "cmd2agent", "open-console name=tty_link",
        "__md_iev__",
            "ievent_gate_stack",
                "dst_yuno", "",
                "dst_role", "controlcenter",
                "dst_service", "controlcenter",
                "src_yuno", "",
                "src_role", "yuneta_agent",
                "src_service", "input-1",
                "user", "yuneta",
                "host", "cc-node"
    );
    check_response(gobj, gobj_command(priv->cc, "command-agent", kw, uplink),
        0, 0, "command-agent by a link");
    received = take_received(wire_of(c));
    n = json_array_size(received);
    json_t *link_request = n? json_incref(json_object_get(json_array_get(received, n-1), "kw")) : NULL;
    JSON_DECREF(received)
    if(!link_request) {
        ret += fail(gobj, "a link's command-agent reaches the agent", "");
    } else {
        agent_of_sends_data(gobj, c, EV_TTY_OPEN, link_request, "tty open for a link",
            json_pack("{s:s}", "name", "tty_link"));
        agent_of_sends_data(gobj, c, EV_TTY_DATA, link_request, "output for a link",
            json_pack("{s:s}", "name", "tty_link"));
        agent_of_sends_data(gobj, c, EV_YUNO_STATS, link_request, "reading for a link",
            json_pack("{s:s}", "yuno_id", "1234"));
        agent_of_answers(gobj, c, link_request, 0, "answer for a link");
        received = take_received(uplink_wire);
        int answers = 0, streams = 0;
        json_array_foreach(received, idx, jn_request) {
            const char *ev = kw_get_str(gobj, jn_request, "event", "", 0);
            if(strcmp(ev, EV_MT_COMMAND_ANSWER)==0) {
                answers++;
            } else {
                streams++;
            }
        }
        JSON_DECREF(received)
        if(streams != 0) {
            snprintf(detail, sizeof(detail), "%d", streams);
            ret += fail(gobj, "a link of this control center got a stream of an agent", detail);
        }
        if(answers != 1) {
            ret += fail(gobj, "a link still gets the answer of what it asked", "");
        }
        if(json_object_size(gobj_read_user_data(c, "tty_mirrors")) != 0) {
            ret += fail(gobj, "a console's open for a link recorded a mirror", "");
        }
        JSON_DECREF(link_request)
    }
    gobj_stop(uplink_wire);
    gobj_destroy(uplink);

    agent_channel_closes(gobj, c);
    close_session(c);
    return ret;
}

/***************************************************************************
 *  What reached `peer` (taken): `expected` frames, each with the
 *  `cc_answered_by` of the node `uuid` of `host`, and nothing else in it
 ***************************************************************************/
PRIVATE int check_answered_by(
    hgobj gobj,
    hgobj peer,
    const char *uuid,
    const char *host,
    int expected,
    const char *what
)
{
    int ret = 0;
    int n = 0;
    json_t *received = take_received(peer);
    size_t idx; json_t *jn;
    json_array_foreach(received, idx, jn) {
        n++;
        json_t *stamp = json_object_get(
            json_object_get(json_object_get(jn, "kw"), "__md_iev__"),
            "cc_answered_by"
        );
        const char *id = json_string_value(json_object_get(stamp, "id"));
        const char *stamp_host = json_string_value(json_object_get(stamp, "host"));
        if(!json_is_object(stamp) || json_object_size(stamp) != 2 ||
                !id || strcmp(id, uuid)!=0 || !stamp_host || strcmp(stamp_host, host)!=0) {
            char *s = json_dumps(jn, JSON_COMPACT);
            ret += fail(gobj, what, s);
            gbmem_free(s);
        }
    }
    JSON_DECREF(received)
    if(n != expected) {
        char detail[64];
        snprintf(detail, sizeof(detail), "%d frames, expected %d", n, expected);
        ret += fail(gobj, what, detail);
    }
    return ret;
}

/*  The request (not owned) as an agent writes it back: with a
 *  `cc_answered_by` of its own, that names another node  */
PRIVATE void forge_answered_by(hgobj gobj, json_t *request)
{
    kw_set_subdict_value(gobj, request, "__md_iev__", "cc_answered_by", json_pack("{s:s, s:s, s:i}",
        "id", "uuid-sd",
        "host", "host-sd",
        "forged", 1
    ));
}

/***************************************************************************
 *  56. What this control center relays of an agent names the node that
 *      gave it: `cc_answered_by` in its __md_iev__, the node uuid (`id`)
 *      and the host of the card of the agent's session, written here over
 *      what the agent wrote. A client asks node1 (A) and a node D. A
 *      sends, each with a `cc_answered_by` of its own that names D: the
 *      answer of a command (EV_MT_COMMAND_ANSWER), of a stats
 *      (EV_MT_STATS_ANSWER) and of its own request (EV_READ_FILE), a
 *      console (EV_TTY_OPEN, EV_TTY_DATA, EV_TTY_CLOSE) and a reading of a
 *      watch (EV_YUNO_STATS): all reach the client naming A, and nothing
 *      of the forged stamp. D's answer, with no stamp of its own, names D.
 *      A link of this control center gets A's answer naming A.
 *      Up to 7.32.13 nothing said which node answered, and what an agent
 *      wrote there reached the client: a node that answered in the route
 *      of another's request was taken for it.
 ***************************************************************************/
PRIVATE int test_answered_by(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int ret = 0;
    hgobj a = priv->agent_channel;
    const char *uuid_a = "uuid-" AGENT_HOST;

    hgobj d = open_keyed_session(gobj, "sd-1", "uuid-sd", "host-sd", NULL);
    if(!d) {
        return -1;  // Error already logged
    }
    hgobj client = create_peer("client-56", priv->top_side);
    client_opens(gobj, client);

    /*
     *  A's answers, of a command, of a stats and of its own request
     */
    json_t *request = ask_agent_of(gobj, client, a, AGENT_HOST, "list-yunos", FALSE);
    if(!request) {
        ret--;
    } else {
        forge_answered_by(gobj, request);
        agent_of_answers(gobj, a, request, 0, "answer of A");
        agent_of_sends_data(gobj, a, EV_MT_STATS_ANSWER, request, "stats of A", NULL);
        agent_of_sends_data(gobj, a, EV_READ_FILE, request, "file of A",
            json_pack("{s:s}", "name", "yuneta_agent.json"));
        JSON_DECREF(request)
        ret += check_answered_by(gobj, client, uuid_a, AGENT_HOST, 3,
            "an answer of A names A, whatever A wrote");
    }

    /*
     *  A's console and a reading of its watch
     */
    if(ask_open_console(gobj, client, a, AGENT_HOST, "tty_56", &request) < 0 || !request) {
        ret += fail(gobj, "a console is asked of an agent", "tty_56");
    } else {
        forge_answered_by(gobj, request);
        agent_of_sends_data(gobj, a, EV_TTY_OPEN, request, "tty open of A",
            json_pack("{s:s}", "name", "tty_56"));
        agent_of_sends_data(gobj, a, EV_TTY_DATA, request, "output of A",
            json_pack("{s:s}", "name", "tty_56"));
        agent_of_sends_data(gobj, a, EV_TTY_CLOSE, request, "tty close of A",
            json_pack("{s:s}", "name", "tty_56"));
        ret += check_answered_by(gobj, client, uuid_a, AGENT_HOST, 3,
            "a console of A names A, whatever A wrote");
    }
    JSON_DECREF(request)
    request = ask_agent_of(gobj, client, a, AGENT_HOST, "watch-yuno-stats ids=1234", TRUE);
    if(!request) {
        ret--;
    } else {
        forge_answered_by(gobj, request);
        agent_of_sends_data(gobj, a, EV_YUNO_STATS, request, "reading of A",
            json_pack("{s:s}", "yuno_id", "1234"));
        JSON_DECREF(request)
        ret += check_answered_by(gobj, client, uuid_a, AGENT_HOST, 1,
            "a reading of A names A, whatever A wrote");
    }

    /*
     *  D's answer, with no stamp of its own
     */
    request = ask_agent_of(gobj, client, d, "host-sd", "help", FALSE);
    if(!request) {
        ret--;
    } else {
        agent_of_answers(gobj, d, request, 0, "answer of D");
        JSON_DECREF(request)
        ret += check_answered_by(gobj, client, "uuid-sd", "host-sd", 1,
            "an answer of D names D");
    }

    /*
     *  A link of this control center: A's answer names A
     */
    hgobj uplink = gobj_create_service("cc_uplink56", C_IEVENT_CLI, 0, gobj);
    hgobj uplink_wire = create_peer("cc_uplink56_wire", uplink);
    gobj_set_bottom_gobj(uplink, uplink_wire);
    gobj_change_state(uplink, ST_SESSION);
    json_t *kw = json_pack("{s:s, s:s, s:s, s:{s:[{s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s}]}}",
        "__username__", "yuneta",
        "agent_id", AGENT_HOST,
        "cmd2agent", "help",
        "__md_iev__",
            "ievent_gate_stack",
                "dst_yuno", "",
                "dst_role", "controlcenter",
                "dst_service", "controlcenter",
                "src_yuno", "",
                "src_role", "yuneta_agent",
                "src_service", "input-1",
                "user", "yuneta",
                "host", "cc-node"
    );
    ret += check_response(gobj, gobj_command(priv->cc, "command-agent", kw, uplink),
        0, "Command sent to 1 nodes", "command-agent by a link");
    request = agent_request(gobj, "a link's command-agent reaches the agent");
    if(!request) {
        ret--;
    } else {
        forge_answered_by(gobj, request);
        agent_of_answers(gobj, a, request, 0, "answer of A for a link");
        JSON_DECREF(request)
        ret += check_answered_by(gobj, uplink_wire, uuid_a, AGENT_HOST, 1,
            "an answer of A for a link names A, whatever A wrote");
    }
    gobj_stop(uplink_wire);
    gobj_destroy(uplink);

    client_closes(gobj, client);
    agent_channel_closes(gobj, d);
    close_session(d);
    return ret;
}

/***************************************************************************
 *  A request of `client` as the user "viewer", who may do nothing
 *  (test_authz_checker() of main.c)
 ***************************************************************************/
PRIVATE json_t *viewer_kw(hgobj client)
{
    json_t *kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "__username__", json_string("viewer"));
    return kw;
}

/***************************************************************************
 *  The dispatch answer (owned) of a request sent to an agent: its `data`
 *  is {agent_id, id, host}, nothing else, and its __md_iev__ has no
 *  `cc_answered_by`: it is the control center's own
 ***************************************************************************/
PRIVATE int check_sent_to(
    hgobj gobj,
    json_t *response,   // owned
    const char *agent_id,
    const char *uuid,
    const char *host,
    const char *what
)
{
    int ret = 0;
    if(!response) {
        return fail(gobj, what, "no answer");
    }
    json_t *data = json_object_get(response, "data");
    const char *a = json_string_value(json_object_get(data, "agent_id"));
    const char *id = json_string_value(json_object_get(data, "id"));
    const char *h = json_string_value(json_object_get(data, "host"));
    if(kw_get_int(gobj, response, "result", -99, KW_WILD_NUMBER) != 0 ||
            !json_is_object(data) || json_object_size(data) != 3 ||
            !a || strcmp(a, agent_id)!=0 || !id || strcmp(id, uuid)!=0 ||
            !h || strcmp(h, host)!=0 ||
            json_object_get(json_object_get(response, "__md_iev__"), "cc_answered_by")) {
        char *s = json_dumps(response, JSON_COMPACT);
        ret = fail(gobj, what, s);
        gbmem_free(s);
    }
    JSON_DECREF(response)
    return ret;
}

/***************************************************************************
 *  57. The dispatch answer of a request that this control center sends to
 *      an agent says where it went: its `data` is {agent_id, id, host},
 *      the agent_id as the client gave it (a hostname or a uuid), and the
 *      node uuid and the host of the session it went to, the ones that
 *      `cc_answered_by` gives in its answers. For command-agent,
 *      stats-agent and info-machine. A dispatch that
 *      sends nothing has no data. A client learns from it which node a
 *      name reaches: up to 7.32.13 gui_agent learned it from the lines of
 *      list-agents, where a node writes its own role, and a node that
 *      wrote "HOSTNAME:'<another>'" there was taken for the other.
 ***************************************************************************/
PRIVATE int test_sent_to(hgobj gobj, hgobj client)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int ret = 0;
    const char *uuid_a = "uuid-" AGENT_HOST;

    json_t *kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "agent_id", json_string(AGENT_HOST));
    json_object_set_new(kw, "cmd2agent", json_string("list-yunos"));
    ret += check_sent_to(gobj, gobj_command(priv->cc, "command-agent", kw, client),
        AGENT_HOST, uuid_a, AGENT_HOST, "command-agent by hostname says the node it went to");

    kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "agent_id", json_string(uuid_a));
    json_object_set_new(kw, "cmd2agent", json_string("list-yunos"));
    ret += check_sent_to(gobj, gobj_command(priv->cc, "command-agent", kw, client),
        uuid_a, uuid_a, AGENT_HOST, "command-agent by uuid says the node it went to");

    kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "agent_id", json_string(AGENT_HOST));
    json_object_set_new(kw, "stats2agent", json_string("stats-yuno"));
    ret += check_sent_to(gobj, gobj_command(priv->cc, "stats-agent", kw, client),
        AGENT_HOST, uuid_a, AGENT_HOST, "stats-agent says the node it went to");

    kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "agent_id", json_string(AGENT_HOST));
    ret += check_sent_to(gobj, gobj_command(priv->cc, "info-machine", kw, client),
        AGENT_HOST, uuid_a, AGENT_HOST, "info-machine says the node it went to");

    json_t *sent = take_received(priv->agent_wire);
    if(json_array_size(sent) != 4) {
        char detail[64];
        snprintf(detail, sizeof(detail), "%d requests, expected 4", (int)json_array_size(sent));
        ret += fail(gobj, "each dispatch reached the agent", detail);
    }
    JSON_DECREF(sent)

    kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "agent_id", json_string("nobody-57"));
    json_object_set_new(kw, "cmd2agent", json_string("list-yunos"));
    json_t *response = gobj_command(priv->cc, "command-agent", kw, client);
    if(kw_get_int(gobj, response, "result", -99, KW_WILD_NUMBER) != -1 ||
            !json_is_null(json_object_get(response, "data"))) {
        char *s = json_dumps(response, JSON_COMPACT);
        ret += fail(gobj, "a dispatch to no node says no node", s? s : "no answer");
        if(s) {
            gbmem_free(s);
        }
    }
    JSON_DECREF(response)

    count_received(client, EV_MT_COMMAND_ANSWER, 0);
    return ret;
}

/***************************************************************************
 *  15. What a user may do changed in the users store: a role created,
 *      changed or deleted, a link from a role. The control center tells
 *      its subscribers (EV_PERMISSIONS_CHANGED), which ask my-permissions
 *      again; a user's own record (it changes at every login) and a link
 *      of another topic are not a change of permissions. The store's
 *      events are published here by the store (the service treedb_authzs)
 *      as C_NODE publishes them. The same event sent by anybody else (a
 *      peer's frame past the frontier) is ignored, with ONE warning for
 *      three: no EV_PERMISSIONS_CHANGED.
 *      A C_AUTHZ that only reads its store and cannot read a change loads
 *      it again: the store is another gobj, and its clients were dropped.
 *      The control center watches the new one from the next client that
 *      opens, once however many open.
 ***************************************************************************/
PRIVATE int check_permissions_told(hgobj gobj, hgobj store, const char *of)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int ret = 0;

    struct {
        gobj_event_t event;
        const char *key;
        const char *topic;
        int told;
    } cases[] = {
        {EV_TREEDB_NODE_CREATED,  "topic_name",        "roles", 1},
        {EV_TREEDB_NODE_UPDATED,  "topic_name",        "roles", 1},
        {EV_TREEDB_NODE_DELETED,  "topic_name",        "roles", 1},
        {EV_TREEDB_NODE_LINKED,   "parent_topic_name", "roles", 1},
        {EV_TREEDB_NODE_UNLINKED, "parent_topic_name", "roles", 1},
        {EV_TREEDB_NODE_UPDATED,  "topic_name",        "users", 0},
        {EV_TREEDB_NODE_LINKED,   "parent_topic_name", "users", 0},
        {0}
    };
    for(int i=0; cases[i].event; i++) {
        int before = priv->permissions_changed;
        gobj_publish_event(store, cases[i].event,
            json_pack("{s:s, s:s}", cases[i].key, cases[i].topic, "treedb_name", "treedb_authzs")
        );
        if(priv->permissions_changed - before != cases[i].told) {
            char what[NAME_MAX];
            snprintf(what, sizeof(what), "%s of %s, %s, told %d", cases[i].event, cases[i].topic,
                of, priv->permissions_changed - before);
            ret += fail(gobj, "EV_PERMISSIONS_CHANGED told for a change of the users store", what);
        }
    }
    return ret;
}

PRIVATE int test_permissions_changed(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int ret = 0;

    gobj_subscribe_event(priv->cc, EV_PERMISSIONS_CHANGED, 0, gobj);
    priv->permissions_changed = 0;

    hgobj store = gobj_find_service("treedb_authzs", TRUE);
    ret += check_permissions_told(gobj, store, "the store");

    int before = priv->permissions_changed;
    for(int i=0; i<3; i++) {
        gobj_send_event(priv->cc, EV_TREEDB_NODE_UPDATED,
            json_pack("{s:s, s:s}", "topic_name", "roles", "treedb_name", "treedb_authzs"),
            gobj
        );
    }
    if(priv->permissions_changed != before) {
        ret += fail(gobj, "a store event not from the store tells EV_PERMISSIONS_CHANGED", "");
    }

    gobj_stop(store);
    gobj_destroy(store);
    store = gobj_create_service("treedb_authzs", C_TEST_CC_PEER, 0, gobj_yuno());
    gobj_start(store);
    const char *names[] = {"client-15a", "client-15b"};
    hgobj channels[ARRAY_SIZE(names)];
    for(size_t i=0; i<ARRAY_SIZE(names); i++) {
        channels[i] = create_peer(names[i], priv->top_side);
        client_opens(gobj, channels[i]);
    }
    ret += check_permissions_told(gobj, store, "the store loaded again");
    for(size_t i=0; i<ARRAY_SIZE(names); i++) {
        client_closes(gobj, channels[i]);
        gobj_stop(channels[i]);
        gobj_destroy(channels[i]);
    }

    gobj_unsubscribe_event(priv->cc, EV_PERMISSIONS_CHANGED, 0, gobj);
    return ret;
}

/***************************************************************************
 *  0. Two agents with one uuid. A copy of the agent of AGENT_HOST, on
 *      another host, opens its session: a WARNING (the expected logs). The
 *      same uuid from the same host (a link that came back before its old
 *      session closed) says nothing. Both are gone before the cases below,
 *      and the agent of AGENT_HOST opens again: the copy renamed its record.
 ***************************************************************************/
PRIVATE hgobj open_agent_session(hgobj gobj, const char *name, const char *uuid, const char *host)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char wire_name[NAME_MAX];
    snprintf(wire_name, sizeof(wire_name), "%s-wire", name);
    hgobj channel = create_peer(name, priv->input_side);
    hgobj wire = create_peer(wire_name, channel);

    json_t *kw_srv = json_pack("{s:s, s:s, s:s, s:{s:s, s:{s:[{s:s}]}}}",
        "client_yuno_role", "yuneta_agent",
        "client_yuno_name", host,
        "client_yuno_service", "agent",
        "identity_card",
            "id", uuid,
            "__md_iev__",
                "ievent_gate_stack",
                    "host", host
    );
    json_t *identity_card = json_incref(json_object_get(kw_srv, "identity_card"));
    hgobj srv = gobj_create(name, C_IEVENT_SRV, kw_srv, channel);
    if(!srv) {
        JSON_DECREF(identity_card)
        fail(gobj, "open_agent_session", "cannot create the C_IEVENT_SRV");
        return 0;
    }
    gobj_set_bottom_gobj(srv, wire);
    gobj_start(srv);
    gobj_change_state(srv, ST_SESSION);

    gobj_send_event(priv->cc, EV_ON_OPEN,
        json_pack("{s:{s:I}, s:o}",
            "__temp__", "channel_gobj", (json_int_t)(uintptr_t)channel,
            "identity_card", identity_card
        ),
        priv->input_side
    );
    return channel;
}

/***************************************************************************
 *  An agent session that presents a key (peer_cert.spki_sha256, as the
 *  C_IEVENT_SRV of a TLS link with a client certificate holds it and gives
 *  it in its EV_ON_OPEN), or none, with the identity card `card` (owned).
 *  Its channel has a peername, as C_TCP's: `peer_ip` and a new port at
 *  every session, as a link that connects again.
 ***************************************************************************/
PRIVATE const char *peer_ip = "10.0.0.1";
PRIVATE unsigned peer_port = 40000;

PRIVATE hgobj open_session_card(
    hgobj gobj,
    const char *name,
    json_t *card,           // owned
    const char *spki,       // NULL: no certificate
    const char *username    // NULL: a session of a token (no __username__ said)
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char wire_name[NAME_MAX];
    snprintf(wire_name, sizeof(wire_name), "%s-wire", name);
    hgobj channel = create_peer(name, priv->input_side);
    hgobj wire = create_peer(wire_name, channel);
    char peername[NAME_MAX];
    snprintf(peername, sizeof(peername), "%s:%u", peer_ip, peer_port++);
    gobj_write_str_attr(channel, "peername", peername);

    json_t *kw_srv = json_pack("{s:s, s:s, s:s, s:O}",
        "client_yuno_role", "yuneta_agent",
        "client_yuno_name", name,
        "client_yuno_service", "agent",
        "identity_card", card
    );
    hgobj srv = gobj_create(name, C_IEVENT_SRV, kw_srv, channel);
    if(!srv) {
        JSON_DECREF(card)
        fail(gobj, "open_session_card", "cannot create the C_IEVENT_SRV");
        return 0;
    }
    if(spki) {
        gobj_write_new_json_attr(srv, "peer_cert", json_pack("{s:s, s:b}",
            "spki_sha256", spki,
            "verified", 0
        ));
    }
    if(username) {
        gobj_write_str_attr(srv, "__username__", username);
    }
    gobj_set_bottom_gobj(srv, wire);
    gobj_start(srv);
    gobj_change_state(srv, ST_SESSION);

    json_t *kw_open = json_pack("{s:{s:I}, s:o}",
        "__temp__", "channel_gobj", (json_int_t)(uintptr_t)channel,
        "identity_card", card
    );
    if(username) {
        json_object_set_new(kw_open, "__username__", json_string(username));
    }
    if(spki) {
        json_object_set_new(kw_open, "peer_cert", json_pack("{s:s, s:b}",
            "spki_sha256", spki,
            "verified", 0
        ));
    }
    gobj_send_event(priv->cc, EV_ON_OPEN, kw_open, priv->input_side);
    return channel;
}

/*  The same, with the card of an agent: its uuid, its hostname  */
PRIVATE hgobj open_session_as(
    hgobj gobj,
    const char *name,
    const char *uuid,
    const char *host,
    const char *spki,       // NULL: no certificate
    const char *username    // NULL: a session of a token (no __username__ said)
)
{
    json_t *card = json_pack("{s:s, s:{s:[{s:s}]}}",
        "id", uuid,
        "__md_iev__",
            "ievent_gate_stack",
                "host", host
    );
    return open_session_card(gobj, name, card, spki, username);
}

PRIVATE hgobj open_keyed_session(
    hgobj gobj,
    const char *name,
    const char *uuid,
    const char *host,
    const char *spki    // NULL: no certificate
)
{
    return open_session_as(gobj, name, uuid, host, spki, NULL);
}

/*  A session that logged in by the accepted key of its node: agent:<uuid>  */
PRIVATE hgobj open_key_login(
    hgobj gobj,
    const char *name,
    const char *uuid,
    const char *host,
    const char *spki
)
{
    char username[NAME_MAX];
    snprintf(username, sizeof(username), "agent:%s", uuid);
    return open_session_as(gobj, name, uuid, host, spki, username);
}

/*  How many EV_DROP `peer` got (its record is taken)  */
PRIVATE int drops_of(hgobj peer)
{
    json_t *received = take_received(peer);
    int n = 0;
    size_t idx; json_t *jn;
    json_array_foreach(received, idx, jn) {
        if(strcmp(kw_get_str(0, jn, "event", "", 0), EV_DROP)==0) {
            n++;
        }
    }
    JSON_DECREF(received)
    return n;
}

PRIVATE void close_session(hgobj channel)
{
    if(channel) {
        gobj_stop_tree(channel);
        gobj_destroy(channel);
    }
}

/*  The `nodes` record of `uuid` as list-nodes says it (yours), or NULL  */
PRIVATE json_t *node_record(hgobj gobj, hgobj client, const char *uuid)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *response = gobj_command(priv->cc, "list-nodes", client_kw(gobj_name(client)), client);
    json_t *found = NULL;
    size_t idx; json_t *jn;
    json_array_foreach(kw_get_list(gobj, response, "data", 0, 0), idx, jn) {
        if(strcmp(kw_get_str(gobj, jn, "id", "", 0), uuid)==0) {
            found = json_incref(jn);
            break;
        }
    }
    JSON_DECREF(response)
    return found;
}

/*  A field of the record of `uuid`, compared  */
PRIVATE int check_node_field(hgobj gobj, hgobj client, const char *uuid,
    const char *field, const char *expected, const char *what)
{
    json_t *node = node_record(gobj, client, uuid);
    const char *got = node? kw_get_str(gobj, node, field, "", 0) : "(no record)";
    int ret = strcmp(got, expected)==0? 0 : fail(gobj, what, got);
    JSON_DECREF(node)
    return ret;
}

/*  The row of `uuid` in `state` (list-nodes can give a uuid two rows: its
 *  record, and the knock of its agent with another key): its `field`
 *  compared, or, with `expected` NULL, that there is no such row  */
PRIVATE int check_row_in_state(hgobj gobj, hgobj client, const char *uuid,
    const char *state, const char *field, const char *expected, const char *what)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *response = gobj_command(priv->cc, "list-nodes", client_kw(gobj_name(client)), client);
    json_t *found = NULL;
    size_t idx; json_t *jn;
    json_array_foreach(kw_get_list(gobj, response, "data", 0, 0), idx, jn) {
        if(strcmp(kw_get_str(gobj, jn, "id", "", 0), uuid)==0 &&
                strcmp(kw_get_str(gobj, jn, "state", "", 0), state)==0) {
            found = jn;
            break;
        }
    }
    int ret = 0;
    if(!expected) {
        if(found) {
            ret = fail(gobj, what, kw_get_str(gobj, found, field, "", 0));
        }
    } else {
        const char *got = found? kw_get_str(gobj, found, field, "", 0) : "(no row)";
        if(strcmp(got, expected)!=0) {
            ret = fail(gobj, what, got);
        }
    }
    JSON_DECREF(response)
    return ret;
}

/*  The comment of list-nodes of the uuids matching `uuid_re` holds `part`  */
PRIVATE int check_list_nodes_comment(hgobj gobj, hgobj client, const char *uuid_re,
    const char *part, const char *what)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "uuid", json_string(uuid_re));
    json_t *response = gobj_command(priv->cc, "list-nodes", kw, client);
    const char *comment = kw_get_str(gobj, response, "comment", "", 0);
    int ret = strstr(comment, part)? 0 : fail(gobj, what, comment);
    JSON_DECREF(response)
    return ret;
}

/***************************************************************************
 *  The control center authenticates the identity card `card` (owned) of an
 *  agent whose C_IEVENT_SRV holds `spki` as its transport's peer_cert (no
 *  token): the answer (yours), and in `username` the __username__ the
 *  session got. Its transport has a peername, as C_TCP's: `peer_ip` and a
 *  new port at every session
 ***************************************************************************/
PRIVATE json_t *authenticate_card(
    hgobj gobj,
    const char *name,
    json_t *card,
    const char *spki,
    char *username,
    size_t username_size
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char wire_name[NAME_MAX];
    snprintf(wire_name, sizeof(wire_name), "%s-wire", name);
    hgobj channel = create_peer(name, priv->input_side);
    hgobj wire = create_peer(wire_name, channel);
    char peername[NAME_MAX];
    snprintf(peername, sizeof(peername), "%s:%u", peer_ip, peer_port++);
    gobj_write_str_attr(wire, "peername", peername);
    hgobj srv = gobj_create(name, C_IEVENT_SRV, 0, channel);
    if(!srv) {
        fail(gobj, "authenticate_card", "cannot create the C_IEVENT_SRV");
        JSON_DECREF(card)
        close_session(channel);
        return NULL;
    }
    gobj_set_bottom_gobj(srv, wire);
    gobj_write_new_json_attr(srv, "peer_cert", json_pack("{s:s, s:b}", "spki_sha256", spki, "verified", 0));
    json_t *response = gobj_authenticate(priv->cc, card, srv);
    snprintf(username, username_size, "%s", gobj_read_str_attr(srv, "__username__"));
    close_session(channel);
    return response;
}

/*  The card of an agent, as C_IEVENT_CLI writes it, authenticated by `spki`  */
PRIVATE json_t *authenticate_by_key(
    hgobj gobj,
    const char *name,
    const char *uuid,
    const char *host,
    const char *spki,
    char *username,
    size_t username_size
)
{
    json_t *card = json_pack("{s:s, s:{s:[{s:s, s:s}]}}",
        "id", uuid,
        "__md_iev__",
            "ievent_gate_stack",
                "dst_service", "controlcenter",
                "host", host
    );
    return authenticate_card(gobj, name, card, spki, username, username_size);
}

/***************************************************************************
 *  22. The key of a node (NODE KEYS of c_controlcenter.c)
 ***************************************************************************/
#define KEY_A   "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
#define KEY_B   "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"
#define KEY_C   "cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc"
#define KEY_D   "dddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddd"
#define KEY_E   "eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee"
#define KEY_F   "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"
#define KEY_G   "0000000000000000000000000000000000000000000000000000000000000000"
#define KEY_H   "1111111111111111111111111111111111111111111111111111111111111111"
#define KEY_I   "2222222222222222222222222222222222222222222222222222222222222222"
#define KEY_J   "3333333333333333333333333333333333333333333333333333333333333333"

PRIVATE int test_node_keys(hgobj gobj, hgobj client)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int ret = 0;

    /*
     *  Only recorded (enforce_node_keys off): a node never seen is
     *  pending, let in
     */
    hgobj ch = open_keyed_session(gobj, "keyed-1", "uuid-keyed", "keyed", KEY_A);
    if(!ch) {
        return -1;
    }
    if(drops_of(ch) != 0) {
        ret += fail(gobj, "a node never seen is dropped while only recording", "");
    }
    ret += check_node_field(gobj, client, "uuid-keyed", "state", "pending",
        "a node never seen is recorded pending");
    ret += check_node_field(gobj, client, "uuid-keyed", "presented_spki", KEY_A,
        "a node never seen is recorded with the key it presented");

    /*
     *  Another key while it is pending: let in and recorded, and said
     */
    close_session(ch);
    ch = open_keyed_session(gobj, "keyed-0", "uuid-keyed", "keyed", KEY_C);
    ret += check_node_field(gobj, client, "uuid-keyed", "presented_spki", KEY_C,
        "a pending node keeps the last key presented");
    close_session(ch);
    ch = open_keyed_session(gobj, "keyed-1b", "uuid-keyed", "keyed", KEY_A);

    /*
     *  accept-node pins the key it presented
     */
    json_t *kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "node_id", json_string("uuid-keyed"));
    ret += check_response(gobj, gobj_command(priv->cc, "accept-node", kw, client),
        -1, "what key", "accept-node without the key read on the node");
    kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "node_id", json_string("uuid-keyed"));
    json_object_set_new(kw, "spki_sha256", json_string(KEY_A));
    ret += check_response(gobj, gobj_command(priv->cc, "accept-node", kw, client),
        0, "node 'uuid-keyed' accepted", "accept-node");
    ret += check_node_field(gobj, client, "uuid-keyed", "spki_sha256", KEY_A,
        "accept-node pins the key given");
    close_session(ch);

    /*
     *  A command to a node away says why it reached nobody, by its uuid and
     *  by its hostname; a name that is no node says so
     */
    kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "agent_id", json_string("uuid-keyed"));
    json_object_set_new(kw, "cmd2agent", json_string("list-yunos"));
    ret += check_response(gobj, gobj_command(priv->cc, "command-agent", kw, client),
        -1, "node 'keyed' (uuid-keyed, accepted) is not connected, last seen ",
        "a command to an accepted node away, by its uuid");
    kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "agent_id", json_string("keyed"));
    json_object_set_new(kw, "cmd2agent", json_string("list-yunos"));
    ret += check_response(gobj, gobj_command(priv->cc, "command-agent", kw, client),
        -1, "node 'keyed' (uuid-keyed, accepted) is not connected",
        "a command to an accepted node away, by its hostname");
    kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "agent_id", json_string("no-such-node"));
    json_object_set_new(kw, "cmd2agent", json_string("list-yunos"));
    ret += check_response(gobj, gobj_command(priv->cc, "command-agent", kw, client),
        -1, "'no-such-node' names no node connected",
        "a command to a name that is no node");

    /*
     *  delete-node: an accepted node is refused first; a node never seen
     *  is not found
     */
    kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "node_id", json_string("uuid-keyed"));
    ret += check_response(gobj, gobj_command(priv->cc, "delete-node", kw, client),
        -1, "node 'uuid-keyed' is accepted: refuse it first", "delete-node of an accepted node");
    kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "node_id", json_string("uuid-never"));
    ret += check_response(gobj, gobj_command(priv->cc, "delete-node", kw, client),
        -1, "node not found: 'uuid-never'", "delete-node of a node never seen");

    /*
     *  Another key, only recording: let in, said
     */
    ch = open_keyed_session(gobj, "keyed-2", "uuid-keyed", "keyed", KEY_B);
    if(drops_of(ch) != 0) {
        ret += fail(gobj, "another key is dropped while only recording", "");
    }
    close_session(ch);

    /*
     *  enforce_node_keys
     */
    gobj_write_bool_attr(priv->cc, "enforce_node_keys", TRUE);

    ch = open_keyed_session(gobj, "keyed-3", "uuid-keyed", "keyed", KEY_B);
    if(drops_of(ch) != 1) {
        ret += fail(gobj, "an accepted node with another key is not dropped", "");
    }
    kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "agent_id", json_string("uuid-keyed"));
    json_object_set_new(kw, "cmd2agent", json_string("list-yunos"));
    ret += check_response(gobj, gobj_command(priv->cc, "command-agent", kw, client),
        -1, 0, "a refused agent gets no command");
    close_session(ch);

    hgobj good = open_keyed_session(gobj, "keyed-4", "uuid-keyed", "keyed", KEY_A);
    if(drops_of(good) != 0) {
        ret += fail(gobj, "an accepted node with its key is dropped", "");
    }

    ch = open_keyed_session(gobj, "stranger-1", "uuid-stranger", "stranger", KEY_B);
    if(drops_of(ch) != 1) {
        ret += fail(gobj, "a node never seen is not dropped when enforcing", "");
    }
    close_session(ch);

    hgobj old = open_keyed_session(gobj, "old-1", "uuid-old", "old", NULL);
    if(drops_of(old) != 0) {
        ret += fail(gobj, "an agent of before (no key) is dropped while allow_nodes_without_key", "");
    }

    /*
     *  refuse-node drops the agent in session (its C_IEVENT_SRV, which
     *  drops its transport: the wire)
     */
    kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "node_id", json_string("uuid-keyed"));
    ret += check_response(gobj, gobj_command(priv->cc, "refuse-node", kw, client),
        0, "node 'uuid-keyed' refused", "refuse-node");
    hgobj good_wire = gobj_child_by_name(good, "keyed-4-wire");
    if(!good_wire || drops_of(good_wire) != 1) {
        ret += fail(gobj, "refuse-node does not drop the agent in session", "");
    }
    kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "agent_id", json_string("uuid-keyed"));
    json_object_set_new(kw, "cmd2agent", json_string("list-yunos"));
    ret += check_response(gobj, gobj_command(priv->cc, "command-agent", kw, client),
        -1, "node 'keyed' (uuid-keyed) is refused", "a command to a refused node");

    /*
     *  delete-node: not while its agent is connected (uuid-old, pending,
     *  in session)
     */
    kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "node_id", json_string("uuid-old"));
    ret += check_response(gobj, gobj_command(priv->cc, "delete-node", kw, client),
        -1, "node 'uuid-old' has its agent connected", "delete-node of a node in session");

    /*
     *  No key to accept; and a user without manage-nodes
     */
    kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "node_id", json_string("uuid-old"));
    json_object_set_new(kw, "spki_sha256", json_string("not-a-key"));
    ret += check_response(gobj, gobj_command(priv->cc, "accept-node", kw, client),
        -1, "what key", "accept-node with a key that is no sha256");
    kw = viewer_kw(client);
    json_object_set_new(kw, "node_id", json_string("uuid-keyed"));
    ret += check_response(gobj, gobj_command(priv->cc, "accept-node", kw, client),
        -1, "No permission to 'manage-nodes'", "accept-node needs manage-nodes");

    ret += test_accept_without_key(gobj, client);

    /*
     *  Authenticated by the key, no token: a node accepted with its key; and
     *  refused with another key, and as a node never seen
     */
    ch = open_keyed_session(gobj, "auth-1", "uuid-auth", "authhost", KEY_A);
    close_session(ch);
    kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "node_id", json_string("uuid-auth"));
    json_object_set_new(kw, "spki_sha256", json_string(KEY_A));
    ret += check_response(gobj, gobj_command(priv->cc, "accept-node", kw, client),
        0, "node 'uuid-auth' accepted", "accept-node of uuid-auth");

    char username[NAME_MAX];
    json_t *auth = authenticate_by_key(gobj, "auth-2", "uuid-auth", "authhost", KEY_A,
        username, sizeof(username));
    if(kw_get_int(gobj, auth, "result", -1, 0) != 0 || strcmp(username, "agent:uuid-auth")!=0 ||
            !kw_get_list(gobj, auth, "services_roles`controlcenter", 0, 0)) {
        char *dump = auth? json_dumps(auth, JSON_COMPACT) : 0;
        ret += fail(gobj, "an agent with the accepted key is authenticated by it", dump? dump : username);
        if(dump) {
            gbmem_free(dump);
        }
    }
    JSON_DECREF(auth)

    auth = authenticate_by_key(gobj, "auth-3", "uuid-auth", "authhost", KEY_B,
        username, sizeof(username));
    if(kw_get_int(gobj, auth, "result", 0, 0) >= 0) {
        ret += fail(gobj, "an agent with another key and no token is authenticated", username);
    }
    JSON_DECREF(auth)

    auth = authenticate_by_key(gobj, "auth-4", "uuid-new", "newhost", KEY_B,
        username, sizeof(username));
    if(kw_get_int(gobj, auth, "result", 0, 0) >= 0) {
        ret += fail(gobj, "a node never seen, with no token, is authenticated", username);
    }
    JSON_DECREF(auth)
    ret += check_node_field(gobj, client, "uuid-new", "state", "knocking",
        "a node never seen at its authentication is knocking, not recorded");

    /*
     *  Another key for the same uuid does not replace the first one kept;
     *  the operator accepts it with the key read on the node, and it logs in
     */
    auth = authenticate_by_key(gobj, "auth-5", "uuid-new", "newhost", KEY_G,
        username, sizeof(username));
    JSON_DECREF(auth)
    ret += check_node_field(gobj, client, "uuid-new", "spki_sha256", KEY_B,
        "a second key of a knocking node does not replace the first");
    ret += check_node_field(gobj, client, "uuid-new", "other_spki", KEY_G,
        "list-nodes gives the second key of a knocking node");
    auth = authenticate_by_key(gobj, "auth-5b", "uuid-new", "newhost", KEY_H,
        username, sizeof(username));
    JSON_DECREF(auth)
    ret += check_node_field(gobj, client, "uuid-new", "other_spki", KEY_H,
        "list-nodes gives the last other key of a knocking node");
    {
        /*  The knocks are counted; the order and the timer of the WARNING are not shown  */
        json_t *node = node_record(gobj, client, "uuid-new");
        if(!node || kw_get_int(gobj, node, "knocks", 0, 0) != 3 ||
                kw_has_key(node, "seq") || kw_has_key(node, "next_warning") ||
                kw_has_key(node, "next_key_warning")) {
            char *dump = node? json_dumps(node, JSON_COMPACT) : 0;
            ret += fail(gobj, "list-nodes counts the knocks of a knocking node, and nothing internal",
                dump? dump : "(no record)");
            if(dump) {
                gbmem_free(dump);
            }
        }
        JSON_DECREF(node)

        /*  A table view: the schema names the columns, the uuid whole  */
        json_t *response = gobj_command(priv->cc, "list-nodes", client_kw(gobj_name(client)), client);
        json_t *schema = kw_get_list(gobj, response, "schema", 0, 0);
        json_t *col0 = json_array_get(schema, 0);
        if(json_array_size(schema) != 10 ||
                strcmp(kw_get_str(gobj, col0, "id", "", 0), "id")!=0 ||
                kw_get_int(gobj, col0, "fillspace", 0, 0) < 38) {
            ret += fail(gobj, "list-nodes answers with the schema of its table view", "");
        }
        JSON_DECREF(response)
    }
    kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "node_id", json_string("uuid-new"));
    json_object_set_new(kw, "presented", json_string("bbbbbbbbbbbbbbbb"));
    ret += check_response(gobj, gobj_command(priv->cc, "accept-node", kw, client),
        -1, "knocked with more than one key",
        "accept-node presented= of a uuid that knocked with two keys is refused");
    kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "node_id", json_string("uuid-new"));
    json_object_set_new(kw, "spki_sha256", json_string(KEY_G));
    ret += check_response(gobj, gobj_command(priv->cc, "accept-node", kw, client),
        0, "node 'uuid-new' accepted", "accept-node of a knocking node");
    ret += check_node_field(gobj, client, "uuid-new", "state", "accepted",
        "accept-node of a knocking node creates its record");
    ret += check_node_field(gobj, client, "uuid-new", "hostname", "",
        "accept-node takes the hostname a node knocked with under another key");
    auth = authenticate_by_key(gobj, "auth-6", "uuid-new", "newhost", KEY_G,
        username, sizeof(username));
    if(kw_get_int(gobj, auth, "result", -1, 0) != 0) {
        ret += fail(gobj, "a knocking node accepted logs in by its key", username);
    }
    JSON_DECREF(auth)

    /*
     *  accept-node of a node never seen: the operator's uuid and key. And a
     *  full knocking table evicts the one knocked least recently
     */
    kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "node_id", json_string("uuid-unseen"));
    json_object_set_new(kw, "spki_sha256", json_string(KEY_B));
    ret += check_response(gobj, gobj_command(priv->cc, "accept-node", kw, client),
        0, "node 'uuid-unseen' accepted", "accept-node of a node never seen");
    ret += check_node_field(gobj, client, "uuid-unseen", "spki_sha256", KEY_B,
        "accept-node of a node never seen pins the key given");

    /*
     *  accept-node presented=<start>: the key the node presented, pinned
     *  only if it starts as the operator compared it with the one the node
     *  gives (yuneta-agent-cert key)
     */
#define KEY_P   "9999999999999999999999999999999999999999999999999999999999999999"
#define KEY_P_START "9999999999999999"
    struct {
        const char *node_id;
        const char *presented;
        const char *spki;
        const char *comment;
        const char *what;
    } refused[] = {
        {"uuid-ghost", KEY_P_START, 0, "has presented no key",
            "accept-node presented= of a node never seen is refused"},
        {"uuid-pres", "99999999", 0, "at least 16 lowercase hex",
            "accept-node presented= shorter than 16 is refused"},
        {"uuid-pres", "999999999999999Z", 0, "at least 16 lowercase hex",
            "accept-node presented= not hex is refused"},
        {"uuid-pres", KEY_P_START, KEY_P, "not both",
            "accept-node with presented= and spki_sha256= is refused"},
        {"uuid-pres", "aaaaaaaaaaaaaaaa", 0, "does not start with 'aaaaaaaaaaaaaaaa'",
            "accept-node presented= of another key is refused"},
        {0}
    };
    auth = authenticate_by_key(gobj, "auth-p", "uuid-pres", "preshost", KEY_P,
        username, sizeof(username));
    JSON_DECREF(auth)
    ret += check_node_field(gobj, client, "uuid-pres", "key", KEY_P,
        "list-nodes gives the key a knocking node presented");
    for(int i = 0; refused[i].node_id; i++) {
        kw = client_kw(gobj_name(client));
        json_object_set_new(kw, "node_id", json_string(refused[i].node_id));
        json_object_set_new(kw, "presented", json_string(refused[i].presented));
        if(refused[i].spki) {
            json_object_set_new(kw, "spki_sha256", json_string(refused[i].spki));
        }
        ret += check_response(gobj, gobj_command(priv->cc, "accept-node", kw, client),
            -1, refused[i].comment, refused[i].what);
    }
    kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "node_id", json_string("uuid-pres"));
    json_object_set_new(kw, "presented", json_string(KEY_P_START));
    ret += check_response(gobj, gobj_command(priv->cc, "accept-node", kw, client),
        0, "node 'uuid-pres' accepted", "accept-node presented=<start>");
    ret += check_node_field(gobj, client, "uuid-pres", "spki_sha256", KEY_P,
        "accept-node presented=<start> pins the whole key presented");
    ret += check_node_field(gobj, client, "uuid-pres", "key", KEY_P,
        "list-nodes gives the key accepted");
    kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "node_id", json_string("uuid-pres"));
    json_object_set_new(kw, "presented", json_string(KEY_P_START));
    ret += check_response(gobj, gobj_command(priv->cc, "accept-node", kw, client),
        -1, "presents no other key: nothing to change",
        "accept-node presented= of an accepted node that presents no other key is refused");
    auth = authenticate_by_key(gobj, "auth-p2", "uuid-pres", "preshost", KEY_P,
        username, sizeof(username));
    if(kw_get_int(gobj, auth, "result", -1, 0) != 0) {
        ret += fail(gobj, "a node accepted with the key it presented logs in by it", username);
    }
    JSON_DECREF(auth)

    /*
     *  A node accepted and reinstalled: its uuid (from the hardware) and a
     *  new key. Its agent is refused, and told why; the knock is kept and
     *  shown (list-nodes "other-key", and what to do in the comment);
     *  accept-node presented=<start> pins it once the operator compared it
     *  with the key the node gives. Up to 7.31.25 nothing showed the key,
     *  and presented= was refused for an accepted node.
     */
#define KEY_Q   "8888888888888888888888888888888888888888888888888888888888888888"
#define KEY_Q_START "8888888888888888"
#define KEY_R   "7777777777777777777777777777777777777777777777777777777777777777"
    ret += check_response(gobj,
        authenticate_by_key(gobj, "auth-q", "uuid-pres", "preshost", KEY_Q,
            username, sizeof(username)),
        -1, "This node is accepted with another key",
        "the agent of an accepted node with another key is refused, and told why");
    ret += check_row_in_state(gobj, client, "uuid-pres", "other-key", "key", KEY_Q,
        "list-nodes shows the other key of an accepted node");
    ret += check_node_field(gobj, client, "uuid-pres", "spki_sha256", KEY_P,
        "the knock of another key does not change the key accepted");
    ret += check_list_nodes_comment(gobj, client, "^uuid-pres$",
        "run accept-node node_id=uuid-pres presented=" KEY_Q_START,
        "list-nodes says what to do with the other key");
    kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "node_id", json_string("uuid-pres"));
    json_object_set_new(kw, "presented", json_string("aaaaaaaaaaaaaaaa"));
    ret += check_response(gobj, gobj_command(priv->cc, "accept-node", kw, client),
        -1, "which does not start with 'aaaaaaaaaaaaaaaa'",
        "accept-node presented= of a start that is not the other key is refused");
    kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "node_id", json_string("uuid-pres"));
    json_object_set_new(kw, "presented", json_string(KEY_Q_START));
    ret += check_response(gobj, gobj_command(priv->cc, "accept-node", kw, client),
        0, "node 'uuid-pres' accepted",
        "accept-node presented=<start> of the other key of an accepted node");
    ret += check_node_field(gobj, client, "uuid-pres", "spki_sha256", KEY_Q,
        "accept-node presented=<start> pins the other key, whole");
    ret += check_row_in_state(gobj, client, "uuid-pres", "other-key", "key", NULL,
        "the other-key row goes when the key is accepted");
    auth = authenticate_by_key(gobj, "auth-q2", "uuid-pres", "preshost", KEY_Q,
        username, sizeof(username));
    if(kw_get_int(gobj, auth, "result", -1, 0) != 0) {
        ret += fail(gobj, "a node re-keyed logs in by its new key", username);
    }
    JSON_DECREF(auth)

    /*  Another key knocks, then the node logs in by its own: the row goes  */
    auth = authenticate_by_key(gobj, "auth-r", "uuid-pres", "preshost", KEY_R,
        username, sizeof(username));
    JSON_DECREF(auth)
    ret += check_row_in_state(gobj, client, "uuid-pres", "other-key", "key", KEY_R,
        "list-nodes shows another key knocking for an accepted node");
    auth = authenticate_by_key(gobj, "auth-q3", "uuid-pres", "preshost", KEY_Q,
        username, sizeof(username));
    JSON_DECREF(auth)
    ret += check_row_in_state(gobj, client, "uuid-pres", "other-key", "key", NULL,
        "the other-key row goes when the node logs in by its accepted key");

    /*
     *  A node that knocks, gets another address (DHCP) and knocks again with
     *  the same key: accept-node takes the hostname and the address of its
     *  last knock. Up to 7.32.13 it took those of the first one
     */
#define KEY_MV  "9a9a9a9a9a9a9a9a9a9a9a9a9a9a9a9a9a9a9a9a9a9a9a9a9a9a9a9a9a9a9a9a"
#define KEY_MV_START "9a9a9a9a9a9a9a9a"
    {
        const char *ip_before = peer_ip;
        peer_ip = "10.0.0.5";
        auth = authenticate_by_key(gobj, "auth-mv1", "uuid-moved", "movedhost-a", KEY_MV,
            username, sizeof(username));
        JSON_DECREF(auth)
        peer_ip = "10.0.0.9";
        auth = authenticate_by_key(gobj, "auth-mv2", "uuid-moved", "movedhost-b", KEY_MV,
            username, sizeof(username));
        JSON_DECREF(auth)
        peer_ip = ip_before;
    }
    kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "node_id", json_string("uuid-moved"));
    json_object_set_new(kw, "presented", json_string(KEY_MV_START));
    ret += check_response(gobj, gobj_command(priv->cc, "accept-node", kw, client),
        0, "node 'uuid-moved' accepted", "accept-node presented=<start> of a node that moved");
    ret += check_node_field(gobj, client, "uuid-moved", "hostname", "movedhost-b",
        "accept-node takes the hostname of the last knock with the same key");

    gobj_write_integer_attr(priv->cc, "max_knocking_nodes", 2);
    const char *flood[] = {"uuid-k1", "uuid-k2", "uuid-k3", 0};
    for(int i=0; flood[i]; i++) {
        char name[NAME_MAX];
        snprintf(name, sizeof(name), "knock-%d", i);
        auth = authenticate_by_key(gobj, name, flood[i], "flood", KEY_B, username, sizeof(username));
        JSON_DECREF(auth)
    }
    json_t *first = node_record(gobj, client, "uuid-k1");
    json_t *last = node_record(gobj, client, "uuid-k3");
    if(first || !last) {
        ret += fail(gobj, "a full knocking table evicts the one knocked least recently", "");
    }
    JSON_DECREF(first)
    JSON_DECREF(last)
    gobj_write_integer_attr(priv->cc, "max_knocking_nodes", 256);

    gobj_write_bool_attr(priv->cc, "enforce_node_keys", FALSE);
    close_session(good);
    close_session(old);

    /*
     *  delete-node: a pending node away is deleted and listed no more; a
     *  uuid that only knocked is forgotten from the table
     */
    kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "node_id", json_string("uuid-old"));
    ret += check_response(gobj, gobj_command(priv->cc, "delete-node", kw, client),
        0, "node 'uuid-old' ('old', pending) deleted", "delete-node of a pending node away");
    {
        json_t *gone = node_record(gobj, client, "uuid-old");
        if(gone) {
            ret += fail(gobj, "delete-node leaves the node listed", "");
        }
        JSON_DECREF(gone)
    }
    kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "node_id", json_string("uuid-k3"));
    ret += check_response(gobj, gobj_command(priv->cc, "delete-node", kw, client),
        0, "node 'uuid-k3' had no record, only knocked: forgotten", "delete-node of a uuid only knocking");
    {
        json_t *gone = node_record(gobj, client, "uuid-k3");
        if(gone) {
            ret += fail(gobj, "delete-node leaves a knocking uuid listed", "");
        }
        JSON_DECREF(gone)
    }
    return ret;
}

/***************************************************************************
 *  22b. The node enrollment (NODE ENROLLMENT of c_controlcenter.c): for some
 *  minutes the key that an agent of a node with no key accepted presents is
 *  accepted at its authentication, by itself
 ***************************************************************************/
#define KEY_EN1 "a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1"
#define KEY_EN2 "a2a2a2a2a2a2a2a2a2a2a2a2a2a2a2a2a2a2a2a2a2a2a2a2a2a2a2a2a2a2a2a2"
#define KEY_EN3 "a3a3a3a3a3a3a3a3a3a3a3a3a3a3a3a3a3a3a3a3a3a3a3a3a3a3a3a3a3a3a3a3"
#define KEY_EN4 "a4a4a4a4a4a4a4a4a4a4a4a4a4a4a4a4a4a4a4a4a4a4a4a4a4a4a4a4a4a4a4a4"
#define KEY_EN5 "a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5"
#define KEY_EN7 "a7a7a7a7a7a7a7a7a7a7a7a7a7a7a7a7a7a7a7a7a7a7a7a7a7a7a7a7a7a7a7a7"
#define KEY_EN9 "a9a9a9a9a9a9a9a9a9a9a9a9a9a9a9a9a9a9a9a9a9a9a9a9a9a9a9a9a9a9a9a9"
#define KEY_EC1 "c1c1c1c1c1c1c1c1c1c1c1c1c1c1c1c1c1c1c1c1c1c1c1c1c1c1c1c1c1c1c1c1"
#define KEY_EC2 "c2c2c2c2c2c2c2c2c2c2c2c2c2c2c2c2c2c2c2c2c2c2c2c2c2c2c2c2c2c2c2c2"
#define KEY_ED1 "d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1d1"
#define KEY_ED2 "d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2"
#define KEY_EE   "e1e1e1e1e1e1e1e1e1e1e1e1e1e1e1e1e1e1e1e1e1e1e1e1e1e1e1e1e1e1e1e1"
#define KEY_EF   "f1f1f1f1f1f1f1f1f1f1f1f1f1f1f1f1f1f1f1f1f1f1f1f1f1f1f1f1f1f1f1f1"
#define KEY_EN8 "a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8"
#define KEY_T1  "b1b1b1b1b1b1b1b1b1b1b1b1b1b1b1b1b1b1b1b1b1b1b1b1b1b1b1b1b1b1b1b1"
#define KEY_T2  "b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2"
#define KEY_TB1 "b3b3b3b3b3b3b3b3b3b3b3b3b3b3b3b3b3b3b3b3b3b3b3b3b3b3b3b3b3b3b3b3"
#define KEY_TB2 "b4b4b4b4b4b4b4b4b4b4b4b4b4b4b4b4b4b4b4b4b4b4b4b4b4b4b4b4b4b4b4b4"
#define KEY_TB3 "b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5"

/*  The agent of `uuid` presents `spki`: it logged in (by the key) or not  */
PRIVATE BOOL logs_in_by_key(hgobj gobj, const char *name, const char *uuid, const char *spki)
{
    char username[NAME_MAX];
    json_t *auth = authenticate_by_key(gobj, name, uuid, "enrolled", spki, username, sizeof(username));
    char expected[NAME_MAX];
    snprintf(expected, sizeof(expected), "agent:%s", uuid);
    BOOL in = kw_get_int(gobj, auth, "result", -1, 0) == 0 && strcmp(username, expected)==0;
    JSON_DECREF(auth)
    return in;
}

/*  An enrollment command of `client` (as alice), with its parameters  */
PRIVATE json_t *enrollment_command(hgobj gobj, hgobj client, const char *command,
    json_int_t minutes, json_int_t max_nodes)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *kw = client_kw(gobj_name(client));
    if(minutes) {
        json_object_set_new(kw, "minutes", json_integer(minutes));
    }
    if(max_nodes) {
        json_object_set_new(kw, "max_nodes", json_integer(max_nodes));
    }
    return gobj_command(priv->cc, command, kw, client);
}

/***************************************************************************
 *  22. accept-node without_key=1 (enforce_node_keys on): an agent of
 *  before 7.30.10, which presents no key, accepted as it is
 *  (accepted_without_key). Its sessions with no key are let in, one with a
 *  key is refused; a node with a key is not accepted so; delete-node
 *  refuses it first; no enrollment takes a key for it; refused, it is
 *  accepted again the same way.
 ***************************************************************************/
PRIVATE int test_accept_without_key(hgobj gobj, hgobj client)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int ret = 0;

    hgobj legacy = open_keyed_session(gobj, "legacy-1", "uuid-legacy", "legacy", NULL);
    if(!legacy) {
        return fail(gobj, "open a session of an agent with no key", "");
    }
    if(drops_of(legacy) != 0) {
        ret += fail(gobj, "an agent of before (no key) is dropped while allow_nodes_without_key", "");
    }

    json_t *kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "node_id", json_string("uuid-legacy"));
    json_object_set_new(kw, "without_key", json_true());
    json_object_set_new(kw, "spki_sha256", json_string(KEY_C));
    ret += check_response(gobj, gobj_command(priv->cc, "accept-node", kw, client),
        -1, "give without_key=1 alone", "accept-node with without_key=1 and a key");

    kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "node_id", json_string("uuid-legacy"));
    json_object_set_new(kw, "without_key", json_true());
    ret += check_response(gobj, gobj_command(priv->cc, "accept-node", kw, client),
        0, "node 'uuid-legacy' accepted without key", "accept-node without_key=1");
    ret += check_node_field(gobj, client, "uuid-legacy", "state", "accepted_without_key",
        "accept-node without_key=1 writes the state accepted_without_key");
    ret += check_node_field(gobj, client, "uuid-legacy", "spki_sha256", "",
        "accept-node without_key=1 pins no key");
    if(drops_of(legacy) != 0) {
        ret += fail(gobj, "accept-node without_key=1 drops the agent with no key in session", "");
    }
    close_session(legacy);

    hgobj ch = open_keyed_session(gobj, "legacy-2", "uuid-legacy", "legacy", NULL);
    if(drops_of(ch) != 0) {
        ret += fail(gobj, "a node accepted without key is dropped with no key", "");
    }
    close_session(ch);

    ch = open_keyed_session(gobj, "legacy-3", "uuid-legacy", "legacy", KEY_C);
    if(drops_of(ch) != 1) {
        ret += fail(gobj, "a node accepted without key is not dropped with a key, enforcing", "");
    }
    close_session(ch);
    ret += check_node_field(gobj, client, "uuid-legacy", "state", "accepted_without_key",
        "a session with a key leaves a node accepted without key as it is");

    /*
     *  A node with a key (uuid-keyed: accepted with KEY_A, then refused)
     *  is not accepted without it; a node never seen is not found
     */
    kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "node_id", json_string("uuid-keyed"));
    json_object_set_new(kw, "without_key", json_true());
    ret += check_response(gobj, gobj_command(priv->cc, "accept-node", kw, client),
        -1, "node 'uuid-keyed' has a key", "accept-node without_key=1 of a node with a key");
    kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "node_id", json_string("uuid-never"));
    json_object_set_new(kw, "without_key", json_true());
    ret += check_response(gobj, gobj_command(priv->cc, "accept-node", kw, client),
        -1, "node not found: 'uuid-never'", "accept-node without_key=1 of a node never seen");

    kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "node_id", json_string("uuid-legacy"));
    ret += check_response(gobj, gobj_command(priv->cc, "delete-node", kw, client),
        -1, "node 'uuid-legacy' is accepted without key: refuse it first",
        "delete-node of a node accepted without key");

    /*
     *  An enrollment takes no key under the uuid of a node accepted
     *  without key
     */
    json_t *opened = enrollment_command(gobj, client, "open-enrollment", 1, 1);
    ret += check_response(gobj, opened, 0, "enrollment open for 1 minutes, up to 1 nodes", "open-enrollment");
    if(logs_in_by_key(gobj, "legacy-4", "uuid-legacy", KEY_D)) {
        ret += fail(gobj, "the enrollment accepts a key for a node accepted without key", "");
    }
    ret += check_response(gobj, enrollment_command(gobj, client, "close-enrollment", 0, 0),
        0, 0, "close-enrollment");
    ret += check_node_field(gobj, client, "uuid-legacy", "state", "accepted_without_key",
        "the enrollment leaves a node accepted without key as it is");

    /*
     *  Refused, and accepted again without key
     */
    kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "node_id", json_string("uuid-legacy"));
    ret += check_response(gobj, gobj_command(priv->cc, "refuse-node", kw, client),
        0, "node 'uuid-legacy' refused", "refuse-node of a node accepted without key");
    kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "node_id", json_string("uuid-legacy"));
    json_object_set_new(kw, "without_key", json_true());
    ret += check_response(gobj, gobj_command(priv->cc, "accept-node", kw, client),
        0, "node 'uuid-legacy' accepted without key", "accept-node without_key=1 of a refused node");

    return ret;
}

PRIVATE int test_node_enrollment(hgobj gobj, hgobj client)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int ret = 0;

    /*
     *  Closed: a node never seen is knocking, as always. uuid-en4 knocks
     *  with two keys
     */
    if(logs_in_by_key(gobj, "en-0", "uuid-en1", KEY_EN1)) {
        ret += fail(gobj, "a node never seen logs in with the enrollment closed", "");
    }
    ret += check_node_field(gobj, client, "uuid-en1", "state", "knocking",
        "with the enrollment closed a node never seen is knocking");
    logs_in_by_key(gobj, "en-4a", "uuid-en4", KEY_EN4);
    logs_in_by_key(gobj, "en-4b", "uuid-en4", KEY_EN5);
    hgobj old = open_keyed_session(gobj, "en-old", "uuid-en-old", "old", NULL);
    ret += check_node_field(gobj, client, "uuid-en-old", "state", "pending",
        "an agent with no key is let in, pending");
    close_session(old);

    /*
     *  Who may open it, and in which range
     */
    json_t *kw = viewer_kw(client);
    ret += check_response(gobj, gobj_command(priv->cc, "open-enrollment", kw, client),
        -1, "No permission to 'manage-nodes'", "open-enrollment needs manage-nodes");
    kw = viewer_kw(client);
    ret += check_response(gobj, gobj_command(priv->cc, "close-enrollment", kw, client),
        -1, "No permission to 'manage-nodes'", "close-enrollment needs manage-nodes");
    struct {
        json_int_t minutes;
        json_int_t max_nodes;
        const char *comment;
    } out_of_range[] = {
        {-1, 0, "minutes= 1 to 60"},
        {61, 0, "minutes= 1 to 60"},
        {5, -1, "max_nodes= 1 to 256"},
        {5, 257, "max_nodes= 1 to 256"},
        {0}
    };
    for(int i=0; out_of_range[i].comment; i++) {
        ret += check_response(gobj,
            enrollment_command(gobj, client, "open-enrollment",
                out_of_range[i].minutes, out_of_range[i].max_nodes),
            -1, out_of_range[i].comment, "open-enrollment out of range is refused");
    }
    ret += check_response(gobj, enrollment_command(gobj, client, "close-enrollment", 0, 0),
        0, "the enrollment is not open", "close-enrollment of no enrollment");

    /*
     *  Open, for 3 nodes: list-nodes says so
     */
    ret += check_response(gobj, enrollment_command(gobj, client, "open-enrollment", 5, 3),
        0, "enrollment open for 5 minutes, up to 3 nodes", "open-enrollment");
    {
        json_t *response = gobj_command(priv->cc, "list-nodes", client_kw(gobj_name(client)), client);
        ret += check_response(gobj, response, 0, "enrollment OPEN by 'alice'",
            "list-nodes says that the enrollment is open");
    }

    /*
     *  A node that knocked with the key it presents now, and one never seen:
     *  accepted by the enrollment, and logged in by the key
     */
    if(!logs_in_by_key(gobj, "en-1", "uuid-en1", KEY_EN1)) {
        ret += fail(gobj, "the enrollment accepts a node that knocked with the same key", "");
    }
    ret += check_node_field(gobj, client, "uuid-en1", "spki_sha256", KEY_EN1,
        "the enrollment pins the key presented");
    ret += check_node_field(gobj, client, "uuid-en1", "decided_by", "enrollment:alice",
        "a node accepted by the enrollment is decided by who opened it");
    const char *ip_before = peer_ip;
    peer_ip = "10.0.0.82";
    BOOL en2_in = logs_in_by_key(gobj, "en-2", "uuid-en2", KEY_EN2);
    peer_ip = ip_before;
    if(!en2_in) {
        ret += fail(gobj, "the enrollment accepts a node never seen", "");
    }
    {
        json_t *en2 = node_record(gobj, client, "uuid-en2");
        if(!en2 || kw_get_int(gobj, en2, "first_seen", 0, KW_WILD_NUMBER) <= 0) {
            ret += fail(gobj, "the enrollment writes when a node never seen was first seen", "");
        }
        JSON_DECREF(en2)
    }

    /*
     *  Never: a node accepted with another key, a uuid that knocked with
     *  two keys, a key accepted for another node
     */
    if(logs_in_by_key(gobj, "en-3", "uuid-auth", KEY_EN3)) {
        ret += fail(gobj, "the enrollment takes a node accepted with another key", "");
    }
    if(logs_in_by_key(gobj, "en-3b", "uuid-auth", KEY_EN3)) {    // not said again
        ret += fail(gobj, "the enrollment takes a node accepted with another key", "");
    }
    ret += check_node_field(gobj, client, "uuid-auth", "spki_sha256", KEY_A,
        "the enrollment does not change the key of an accepted node");
    if(logs_in_by_key(gobj, "en-4c", "uuid-en4", KEY_EN4)) {
        ret += fail(gobj, "the enrollment accepts a uuid that knocked with two keys", "");
    }
    if(logs_in_by_key(gobj, "en-4d", "uuid-en4", KEY_EN4)) {     // not said again
        ret += fail(gobj, "the enrollment accepts a uuid that knocked with two keys", "");
    }
    if(logs_in_by_key(gobj, "en-6", "uuid-en6", KEY_EN1)) {
        ret += fail(gobj, "the enrollment accepts a key accepted for another node", "");
    }
    if(logs_in_by_key(gobj, "en-9", "uuid-en-old", KEY_EN9)) {
        ret += fail(gobj, "the enrollment accepts a key for a node let in with no key", "");
    }
    ret += check_node_field(gobj, client, "uuid-en-old", "state", "pending",
        "the enrollment leaves a node let in with no key pending");

    /*
     *  The third closes it; the next one knocks
     */
    if(!logs_in_by_key(gobj, "en-7", "uuid-en7", KEY_EN7)) {
        ret += fail(gobj, "the enrollment accepts up to its max_nodes", "");
    }
    if(logs_in_by_key(gobj, "en-8", "uuid-en8", KEY_EN8)) {
        ret += fail(gobj, "the enrollment accepts more than its max_nodes", "");
    }
    ret += check_response(gobj, enrollment_command(gobj, client, "close-enrollment", 0, 0),
        0, "the enrollment is not open", "the enrollment closes at its max_nodes");

    /*
     *  close-enrollment; and closed when its minutes are over (its timer)
     */
    ret += check_response(gobj, enrollment_command(gobj, client, "open-enrollment", 1, 5),
        0, "enrollment open", "open-enrollment again");
    ret += check_response(gobj, enrollment_command(gobj, client, "close-enrollment", 0, 0),
        0, "enrollment closed, 0 nodes accepted", "close-enrollment");
    if(logs_in_by_key(gobj, "en-8b", "uuid-en8", KEY_EN8)) {
        ret += fail(gobj, "a closed enrollment accepts", "");
    }
    ret += check_response(gobj, enrollment_command(gobj, client, "open-enrollment", 1, 5),
        0, "enrollment open", "open-enrollment");
    ret += check_response(gobj, enrollment_command(gobj, client, "open-enrollment", 2, 5),
        0, "enrollment open again", "open-enrollment while open starts it again");
    hgobj timer = gobj_child_by_name(priv->cc, "enrollment_timer");
    if(!timer) {
        ret += fail(gobj, "the control center has an enrollment_timer", "");
    } else {
        gobj_send_event(priv->cc, EV_TIMEOUT, json_object(), timer);
    }
    ret += check_response(gobj, enrollment_command(gobj, client, "close-enrollment", 0, 0),
        0, "the enrollment is not open", "the enrollment closes when its minutes are over");

    /*
     *  A uuid of one key evicted by a flood of knocks leaves its key behind:
     *  another key under it is not kept, and makes it DISPUTED, as two keys
     *  in the table: an enrollment refuses both (said once, not per knock).
     *  Whoever knocked first does not win: here uuid-tu knocks with K1 (an
     *  attacker before the box), a flood evicts it, the box knocks with K2,
     *  and neither key is taken nor kept knocking (the operator gives the
     *  key with accept-node spki_sha256=, or forgets it with delete-node).
     *  A batch of nodes larger than the knocking table enrolls, and the
     *  enrollment stays open. Up to 7.31.29 the eviction wiped the key, and
     *  the enrollment took the other one
     */
    gobj_write_integer_attr(priv->cc, "max_knocking_nodes", 2);
    logs_in_by_key(gobj, "tu-1", "uuid-tu", KEY_T1);
    logs_in_by_key(gobj, "tb-1", "uuid-tb1", KEY_TB1);  // evicts uuid-tu
    logs_in_by_key(gobj, "tb-2", "uuid-tb2", KEY_TB2);  // evicts uuid-tb1
    logs_in_by_key(gobj, "tb-3", "uuid-tb3", KEY_TB3);  // evicts uuid-tb2
    logs_in_by_key(gobj, "tu-2", "uuid-tu", KEY_T2);    // another key: a WARNING, not kept
    logs_in_by_key(gobj, "tu-2b", "uuid-tu", KEY_T2);   // not said again
    {
        json_t *other = node_record(gobj, client, "uuid-tu");
        if(other) {
            ret += fail(gobj, "an evicted uuid back with another key is kept knocking", "");
        }
        JSON_DECREF(other)
    }
    ret += check_response(gobj, enrollment_command(gobj, client, "open-enrollment", 1, 5),
        0, "enrollment open", "open-enrollment after a flood of one-key knocks");
    if(logs_in_by_key(gobj, "tu-3", "uuid-tu", KEY_T2)) {
        ret += fail(gobj, "the enrollment accepts another key under a uuid evicted by a flood", "");
    }
    if(logs_in_by_key(gobj, "tu-4", "uuid-tu", KEY_T2)) {   // not said again
        ret += fail(gobj, "the enrollment accepts another key under a uuid evicted by a flood", "");
    }
    if(logs_in_by_key(gobj, "en-4x", "uuid-en4", KEY_EN4)) {    // said once in this enrollment
        ret += fail(gobj, "the enrollment accepts a uuid that knocked with two keys", "");
    }
    if(logs_in_by_key(gobj, "en-4y", "uuid-en4", KEY_EN4)) {
        ret += fail(gobj, "the enrollment accepts a uuid that knocked with two keys", "");
    }
    if(logs_in_by_key(gobj, "tu-5", "uuid-tu", KEY_T1)) {
        ret += fail(gobj, "the enrollment accepts the first key of a disputed evicted uuid", "");
    }
    {
        json_t *disputed = node_record(gobj, client, "uuid-tu");
        if(disputed) {
            ret += fail(gobj, "a disputed evicted uuid is kept knocking", "");
        }
        JSON_DECREF(disputed)
    }
    const struct {
        const char *name;
        const char *uuid;
        const char *spki;
    } batch[] = {
        {"tb-1b", "uuid-tb1", KEY_TB1},
        {"tb-2b", "uuid-tb2", KEY_TB2},
        {"tb-3b", "uuid-tb3", KEY_TB3},
    };
    for(size_t i=0; i<ARRAY_SIZE(batch); i++) {
        if(!logs_in_by_key(gobj, batch[i].name, batch[i].uuid, batch[i].spki)) {
            ret += fail(gobj, "the enrollment refuses a node of a batch larger than the knocking table",
                batch[i].uuid);
        }
    }
    ret += check_response(gobj, enrollment_command(gobj, client, "close-enrollment", 0, 0),
        0, "enrollment closed, 3 nodes accepted", "a batch larger than the knocking table leaves it open");

    /*
     *  Overwriting a live tombstone closes an OPEN enrollment, with no
     *  quarantine before it (mark_evicted_quarantine 0, so that the cases
     *  below open theirs). The knocks give a key accepted for another
     *  node, so the enrollment refuses them and they knock
     */
    gobj_write_integer_attr(priv->cc, "mark_evicted_quarantine", 0);
    gobj_write_integer_attr(priv->cc, "max_knocking_nodes", 2);
    gobj_write_integer_attr(priv->cc, "max_evicted_knocks", 2);
    ret += check_response(gobj, enrollment_command(gobj, client, "open-enrollment", 1, 5),
        0, "enrollment open", "open-enrollment before a flood of tombstones");
    for(int i=0; i<5; i++) {
        char name[NAME_MAX];
        char uuid[NAME_MAX];
        snprintf(name, sizeof(name), "tx-%d", i);
        snprintf(uuid, sizeof(uuid), "uuid-tx%d", i);
        if(logs_in_by_key(gobj, name, uuid, KEY_EN1)) {
            ret += fail(gobj, "the enrollment accepts a key accepted for another node", uuid);
        }
    }
    ret += check_response(gobj, enrollment_command(gobj, client, "close-enrollment", 0, 0),
        0, "the enrollment is not open", "overwriting a live tombstone closes the open enrollment");
    gobj_write_integer_attr(priv->cc, "mark_evicted_quarantine", 3600);
    gobj_write_integer_attr(priv->cc, "max_evicted_knocks", 1024);
    gobj_write_integer_attr(priv->cc, "max_knocking_nodes", 256);

    /*
     *  A flood of knocks of one key does not wipe the mark of a uuid that
     *  came with two keys: a full table evicts it last, and the enrollment
     *  still refuses it
     */
    gobj_write_integer_attr(priv->cc, "max_knocking_nodes", 4);
    logs_in_by_key(gobj, "ec-1", "uuid-ec", KEY_EC1);
    logs_in_by_key(gobj, "ec-2", "uuid-ec", KEY_EC2);
    logs_in_by_key(gobj, "ed-1", "uuid-ed1", KEY_ED1);
    logs_in_by_key(gobj, "ed-2", "uuid-ed2", KEY_ED2);
    logs_in_by_key(gobj, "ed-3", "uuid-ed3", KEY_ED2);
    ret += check_node_field(gobj, client, "uuid-ec", "state", "knocking",
        "a full knocking table evicts a uuid that came with two keys last");
    {
        json_t *evicted = node_record(gobj, client, "uuid-ed1");
        if(evicted) {
            ret += fail(gobj, "a full knocking table evicts a uuid of one key first", "");
        }
        JSON_DECREF(evicted)
    }
    ret += check_response(gobj, enrollment_command(gobj, client, "open-enrollment", 1, 5),
        0, "enrollment open", "open-enrollment after a flood that evicted no mark");
    if(logs_in_by_key(gobj, "ec-3", "uuid-ec", KEY_EC2)) {
        ret += fail(gobj, "the enrollment accepts a uuid that came with two keys, after a flood", "");
    }

    /*
     *  A mark evicted all the same closes the open enrollment (a node let in
     *  with no key knocks, refused by the enrollment, into a table of 1)
     */
    gobj_write_integer_attr(priv->cc, "max_knocking_nodes", 1);
    hgobj old2 = open_keyed_session(gobj, "en-old2", "uuid-en-old2", "old2", NULL);
    close_session(old2);
    if(logs_in_by_key(gobj, "ef-1", "uuid-en-old2", KEY_EF)) {
        ret += fail(gobj, "the enrollment accepts a key for a node let in with no key", "");
    }
    ret += check_response(gobj, enrollment_command(gobj, client, "close-enrollment", 0, 0),
        0, "the enrollment is not open", "a mark evicted closes the open enrollment");

    /*
     *  Uuids of two keys keep their place only while they are half the table
     *  at most. A table of 4 full of them: a node of one key gets in, and the
     *  next one evicts the oldest uuid of two keys, not that node
     */
    logs_in_by_key(gobj, "ca-1", "uuid-ca", KEY_EC1);  // the table: uuid-ca only
    logs_in_by_key(gobj, "ca-2", "uuid-ca", KEY_EC2);
    gobj_write_integer_attr(priv->cc, "max_knocking_nodes", 4);
    const char *two_keys[] = {"uuid-cb", "uuid-cc", "uuid-cd", 0};
    for(int i=0; two_keys[i]; i++) {
        char name[NAME_MAX];
        snprintf(name, sizeof(name), "c%d-1", i);
        logs_in_by_key(gobj, name, two_keys[i], KEY_EC1);
        snprintf(name, sizeof(name), "c%d-2", i);
        logs_in_by_key(gobj, name, two_keys[i], KEY_EC2);
    }
    logs_in_by_key(gobj, "s-1", "uuid-s1", KEY_EE);
    logs_in_by_key(gobj, "s-2", "uuid-s2", KEY_EE);
    ret += check_node_field(gobj, client, "uuid-s1", "state", "knocking",
        "a table full of uuids of two keys keeps the nodes of one key that get in");
    {
        json_t *evicted = node_record(gobj, client, "uuid-cb");
        if(evicted) {
            ret += fail(gobj, "a table full of uuids of two keys evicts the oldest of them", "");
        }
        JSON_DECREF(evicted)
    }
    gobj_write_integer_attr(priv->cc, "max_knocking_nodes", 256);

    /*
     *  After a mark is evicted no enrollment opens for an hour
     */
    ret += check_response(gobj, enrollment_command(gobj, client, "open-enrollment", 1, 5),
        -1, "no enrollment opens for", "open-enrollment after a mark was evicted is refused");

    /*
     *  The same during the quarantine of a uuid of two keys: uuid-tv knocks
     *  with K1, five uuids evict it and overwrite its tombstone, and its K2
     *  is refused. Its WARNING is not said again: the case of the open
     *  enrollment above said that cause in this window (a mask of causes:
     *  the two-keys one, said after it, did not hide it)
     */
    gobj_write_integer_attr(priv->cc, "max_knocking_nodes", 2);
    gobj_write_integer_attr(priv->cc, "max_evicted_knocks", 2);
    logs_in_by_key(gobj, "tv-1", "uuid-tv", KEY_T1);
    for(int i=0; i<5; i++) {
        char name[NAME_MAX];
        char uuid[NAME_MAX];
        snprintf(name, sizeof(name), "tw-%d", i);
        snprintf(uuid, sizeof(uuid), "uuid-tw%d", i);
        logs_in_by_key(gobj, name, uuid, KEY_TB1);
    }
    ret += check_response(gobj, enrollment_command(gobj, client, "open-enrollment", 1, 5),
        -1, "no enrollment opens for", "open-enrollment after a tombstone was overwritten");
    if(logs_in_by_key(gobj, "tv-2", "uuid-tv", KEY_T2)) {
        ret += fail(gobj, "another key is accepted under a uuid whose tombstone was overwritten", "");
    }
    gobj_write_integer_attr(priv->cc, "max_knocking_nodes", 256);
    gobj_write_integer_attr(priv->cc, "max_evicted_knocks", 1024);

    return ret;
}

/*  The wire below the C_IEVENT_SRV of an agent's `channel`  */
PRIVATE hgobj wire_of(hgobj channel)
{
    char name[NAME_MAX];
    snprintf(name, sizeof(name), "%s-wire", gobj_name(channel));
    return gobj_child_by_name(channel, name);
}

/*  How many frames reached the agent of `channel` (they are taken)  */
PRIVATE int frames_to(hgobj channel)
{
    json_t *received = take_received(wire_of(channel));
    int n = (int)json_array_size(received);
    JSON_DECREF(received)
    return n;
}

/*  Two counts of frames are not the ones expected (both are taken first)  */
PRIVATE BOOL frames_differ(int got1, int got2, int expected1, int expected2)
{
    return got1 != expected1 || got2 != expected2;
}

/*  command-agent or stats-agent for `agent_id`: the answer (yours)  */
PRIVATE json_t *to_agent(hgobj gobj, hgobj client, const char *command, const char *agent_id)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "agent_id", json_string(agent_id));
    json_object_set_new(kw, "cmd2agent", json_string("list-yunos"));
    json_object_set_new(kw, "stats2agent", json_string("yuno"));
    return gobj_command(priv->cc, command, kw, client);
}

/*  A key typed in the console of `agent_id`  */
PRIVATE void write_tty_to(hgobj gobj, hgobj client, const char *agent_id)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "agent_id", json_string(agent_id));
    json_object_set_new(kw, "name", json_string("console-a"));
    json_object_set_new(kw, "content64", json_string("bHM="));
    gobj_send_event(priv->cc, EV_WRITE_TTY, kw, client);
}

/*  accept-node of `uuid` with `spki`, its answer compared  */
PRIVATE int accept_node_with(hgobj gobj, hgobj client, const char *uuid, const char *spki,
    int expected_result, const char *comment_part, const char *what)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "node_id", json_string(uuid));
    json_object_set_new(kw, "spki_sha256", json_string(spki));
    return check_response(gobj, gobj_command(priv->cc, "accept-node", kw, client),
        expected_result, comment_part, what);
}

/***************************************************************************
 *  23. A node is reached by its uuid, the identity its session was
 *      accepted for, and by a hostname only when one node has it: the
 *      hostname is what the agent writes in its card. Nodes A and B,
 *      accepted with their keys, enforce_node_keys on:
 *      - A gives B's hostname, its channel first: two nodes have that
 *        name (a WARNING when the second opens), so command-agent,
 *        stats-agent and write-tty by it are refused and reach neither;
 *        write-tty without agent_id reaches no agent; B's uuid reaches B;
 *      - A gives B's uuid as its hostname, its channel first: B's uuid
 *        reaches B, for command-agent and stats-agent;
 *      - A back with its own name: B's hostname reaches B;
 *      - a session with no key (allow_nodes_without_key) that gives B's
 *        hostname, its channel first, takes nothing either.
 *      Up to 7.30.14 the first channel whose hostname or uuid matched took
 *      it, and write-tty went to every match (to all agents without
 *      agent_id).
 ***************************************************************************/
PRIVATE int test_node_names(hgobj gobj, hgobj client)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int ret = 0;

    hgobj ch = open_keyed_session(gobj, "na-0", "uuid-na", "host-a", KEY_C);
    close_session(ch);
    ret += accept_node_with(gobj, client, "uuid-na", KEY_C, 0, "accepted", "accept-node of A");
    ch = open_keyed_session(gobj, "nb-0", "uuid-nb", "host-b", KEY_D);
    close_session(ch);
    ret += accept_node_with(gobj, client, "uuid-nb", KEY_D, 0, "accepted", "accept-node of B");
    gobj_write_bool_attr(priv->cc, "enforce_node_keys", TRUE);

    /*
     *  A gives B's hostname
     */
    hgobj a = open_key_login(gobj, "na-1", "uuid-na", "host-b", KEY_C);
    hgobj b = open_key_login(gobj, "nb-1", "uuid-nb", "host-b", KEY_D);
    if(!a || !b) {
        return -1;  // Error already logged
    }
    if(frames_differ(drops_of(a), drops_of(b), 0, 0)) {
        ret += fail(gobj, "an accepted node with its key is dropped", "");
    }
    ret += check_response(gobj, to_agent(gobj, client, "command-agent", "host-b"),
        -1, "more than one node", "command-agent by a hostname two nodes give is refused");
    ret += check_response(gobj, to_agent(gobj, client, "stats-agent", "host-b"),
        -1, "more than one node", "stats-agent by a hostname two nodes give is refused");
    if(frames_differ(frames_to(a), frames_to(b), 0, 0)) {
        ret += fail(gobj, "a command by a hostname two nodes give reaches an agent", "");
    }
    write_tty_to(gobj, client, "host-b");
    if(frames_differ(frames_to(a), frames_to(b), 0, 0)) {
        ret += fail(gobj, "a write-tty by a hostname two nodes give reaches an agent", "");
    }
    write_tty_to(gobj, client, "");
    if(frames_differ(frames_to(a), frames_to(b), 0, 0)) {
        ret += fail(gobj, "a write-tty without agent_id reaches an agent", "");
    }
    json_t *received = take_received(priv->agent_wire);
    if(json_array_size(received) != 0) {
        ret += fail(gobj, "a write-tty without agent_id reaches the agent of " AGENT_HOST, "");
    }
    JSON_DECREF(received)
    ret += check_response(gobj, to_agent(gobj, client, "command-agent", "uuid-nb"),
        0, "sent to 1 nodes", "command-agent by B's uuid");
    if(frames_differ(frames_to(a), frames_to(b), 0, 1)) {
        ret += fail(gobj, "B's uuid reaches B, and B only", "");
    }
    close_session(a);
    close_session(b);

    /*
     *  A gives B's uuid as its hostname
     */
    a = open_key_login(gobj, "na-2", "uuid-na", "uuid-nb", KEY_C);
    b = open_key_login(gobj, "nb-2", "uuid-nb", "host-b", KEY_D);
    ret += check_response(gobj, to_agent(gobj, client, "command-agent", "uuid-nb"),
        0, "sent to 1 nodes", "command-agent by B's uuid, A giving it as its hostname");
    if(frames_differ(frames_to(a), frames_to(b), 0, 1)) {
        ret += fail(gobj, "command-agent: B's uuid given as A's hostname reaches A", "");
    }
    ret += check_response(gobj, to_agent(gobj, client, "stats-agent", "uuid-nb"),
        0, "sent to 1 nodes", "stats-agent by B's uuid, A giving it as its hostname");
    if(frames_differ(frames_to(a), frames_to(b), 0, 1)) {
        ret += fail(gobj, "stats-agent: B's uuid given as A's hostname reaches A", "");
    }
    close_session(a);
    close_session(b);

    /*
     *  A back with its own name: B's hostname is B's
     */
    a = open_key_login(gobj, "na-3", "uuid-na", "host-a", KEY_C);
    b = open_key_login(gobj, "nb-3", "uuid-nb", "host-b", KEY_D);
    ret += check_response(gobj, to_agent(gobj, client, "command-agent", "host-b"),
        0, "sent to 1 nodes", "command-agent by a hostname of one node");
    if(frames_differ(frames_to(a), frames_to(b), 0, 1)) {
        ret += fail(gobj, "a hostname of one node reaches it, and it only", "");
    }
    close_session(a);
    close_session(b);

    /*
     *  A session with no key gives B's hostname
     */
    hgobj x = open_keyed_session(gobj, "nx-1", "uuid-nx", "host-b", NULL);
    b = open_key_login(gobj, "nb-4", "uuid-nb", "host-b", KEY_D);
    if(drops_of(x) != 0) {
        ret += fail(gobj, "a node with no key is dropped while allow_nodes_without_key", "");
    }
    ret += check_response(gobj, to_agent(gobj, client, "command-agent", "host-b"),
        -1, "more than one node", "command-agent by a hostname a session of no key gives too");
    if(frames_differ(frames_to(x), frames_to(b), 0, 0)) {
        ret += fail(gobj, "a session of no key takes a hostname of another node", "");
    }
    close_session(x);
    close_session(b);

    gobj_write_bool_attr(priv->cc, "enforce_node_keys", FALSE);
    return ret;
}

/***************************************************************************
 *  24. One key, one node: accept-node of a key already accepted for
 *      another node is refused (a WARNING): a copy of a node's disk carries
 *      its pair, and the copy, under another uuid, would log in as both.
 *      Up to 7.30.14 it was accepted.
 ***************************************************************************/
PRIVATE int test_one_key_one_node(hgobj gobj, hgobj client)
{
    int ret = 0;

    ret += accept_node_with(gobj, client, "uuid-dup", KEY_C, -1, "already accepted for node 'uuid-na'",
        "accept-node of a key accepted for another node");
    json_t *node = node_record(gobj, client, "uuid-dup");
    if(node) {
        ret += fail(gobj, "a key accepted for another node is written for this one", "");
    }
    JSON_DECREF(node)
    ret += accept_node_with(gobj, client, "uuid-na", KEY_C, 0, "accepted",
        "accept-node of a node with the key it has");
    return ret;
}

/***************************************************************************
 *  25. The card of an agent not authenticated yet is checked before
 *      anything of it is kept: an id that is not a string, or not shaped
 *      as a node uuid (a backtick, 300 characters), and a host that is not
 *      a string or is longer than a host name are refused, a WARNING each,
 *      and none of them is knocking. Up to 7.30.14 a value that was not a
 *      string gave an ERROR with a stack, and the others were kept.
 ***************************************************************************/
PRIVATE int test_card_checked(hgobj gobj, hgobj client)
{
    int ret = 0;
    char username[NAME_MAX];

    char long_id[301];
    memset(long_id, 'a', sizeof(long_id)-1);
    long_id[sizeof(long_id)-1] = 0;
    char long_host[HOST_NAME_MAX+2];
    memset(long_host, 'h', sizeof(long_host)-1);
    long_host[sizeof(long_host)-1] = 0;

    json_t *cards[] = {
        json_pack("{s:i, s:{s:[{s:s, s:s}]}}",
            "id", 7,
            "__md_iev__", "ievent_gate_stack", "dst_service", "controlcenter", "host", "h"),
        json_pack("{s:s, s:{s:[{s:s, s:i}]}}",
            "id", "uuid-hostint",
            "__md_iev__", "ievent_gate_stack", "dst_service", "controlcenter", "host", 7),
        json_pack("{s:s, s:{s:[{s:s, s:s}]}}",
            "id", "uuid`tick",
            "__md_iev__", "ievent_gate_stack", "dst_service", "controlcenter", "host", "h"),
        json_pack("{s:s, s:{s:[{s:s, s:s}]}}",
            "id", long_id,
            "__md_iev__", "ievent_gate_stack", "dst_service", "controlcenter", "host", "h"),
        json_pack("{s:s, s:{s:[{s:s, s:s}]}}",
            "id", "uuid-longhost",
            "__md_iev__", "ievent_gate_stack", "dst_service", "controlcenter", "host", long_host),
        json_pack("{s:s, s:{s:i}, s:{s:[{s:s, s:s}]}}",
            "id", "uuid-intos", "os", "pretty_name", 7,
            "__md_iev__", "ievent_gate_stack", "dst_service", "controlcenter", "host", "h"),
        json_pack("{s:s, s:i, s:{s:[{s:s, s:s}]}}",
            "id", "uuid-intversion", "yuno_version", 7,
            "__md_iev__", "ievent_gate_stack", "dst_service", "controlcenter", "host", "h"),
        0
    };
    const char *ids[] = {"7", "uuid-hostint", "uuid`tick", long_id, "uuid-longhost",
        "uuid-intos", "uuid-intversion", 0};
    for(int i=0; cards[i]; i++) {
        char name[NAME_MAX];
        snprintf(name, sizeof(name), "card-%d", i);
        json_t *auth = authenticate_card(gobj, name, cards[i], KEY_B, username, sizeof(username));
        if(kw_get_int(gobj, auth, "result", 0, 0) >= 0) {
            ret += fail(gobj, "a card that is not valid is authenticated", ids[i]);
        }
        JSON_DECREF(auth)
        json_t *node = node_record(gobj, client, ids[i]);
        if(node) {
            ret += fail(gobj, "a card that is not valid is kept knocking", name);
        }
        JSON_DECREF(node)
    }
    return ret;
}

/***************************************************************************
 *  25b. The WARNINGs of agents that are not authenticated are bounded
 *      (max_knock_warnings in a knocking_warning_period): a uuid never
 *      seen, or a card that is not valid, costs nothing to whoever reaches
 *      the port. With the bound at 0 nothing is counted (the knock of
 *      uuid-kw0 forgets what the cases above counted). At 2: a new uuid
 *      and a bad card are said; the next new uuid is not, ONE WARNING says
 *      why; another uuid and another bad card are counted. All three
 *      uuids are in the knocking table all the same. Back at 0, the next
 *      knock says the three that were counted, and itself. Up to 7.33.0
 *      each of them was a WARNING.
 ***************************************************************************/
PRIVATE int test_knock_warnings_bounded(hgobj gobj, hgobj client)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int ret = 0;
    char username[NAME_MAX];
    const struct {
        const char *uuid;
        const char *key;
        json_int_t bound;       // max_knock_warnings written before the knock, -1: as it is
        BOOL bad_card_after;
    } knocks[] = {
        {"uuid-kw0", "9000000000000000000000000000000000000000000000000000000000000000",  0, FALSE},
        {"uuid-kw1", "9000000000000000000000000000000000000000000000000000000000000001",  2, TRUE},
        {"uuid-kw2", "9000000000000000000000000000000000000000000000000000000000000002", -1, FALSE},
        {"uuid-kw3", "9000000000000000000000000000000000000000000000000000000000000003", -1, TRUE},
        {"uuid-kw4", "9000000000000000000000000000000000000000000000000000000000000004",  0, FALSE},
        {0, 0, 0, 0}
    };

    for(int i=0; knocks[i].uuid; i++) {
        if(knocks[i].bound >= 0) {
            gobj_write_integer_attr(priv->cc, "max_knock_warnings", knocks[i].bound);
        }
        json_t *auth = authenticate_by_key(gobj, knocks[i].uuid, knocks[i].uuid, "kw-host",
            knocks[i].key, username, sizeof(username));
        if(kw_get_int(gobj, auth, "result", 0, 0) >= 0) {
            ret += fail(gobj, "a key not accepted is authenticated", knocks[i].uuid);
        }
        JSON_DECREF(auth)
        ret += check_node_field(gobj, client, knocks[i].uuid, "state", "knocking",
            "a knock is in the knocking table, its WARNING said or not");
        if(knocks[i].bad_card_after) {
            auth = authenticate_card(gobj, "kw-card",
                json_pack("{s:i, s:{s:[{s:s, s:s}]}}",
                    "id", 7,
                    "__md_iev__", "ievent_gate_stack", "dst_service", "controlcenter", "host", "h"),
                knocks[i].key, username, sizeof(username));
            if(kw_get_int(gobj, auth, "result", 0, 0) >= 0) {
                ret += fail(gobj, "a card that is not valid is authenticated", knocks[i].uuid);
            }
            JSON_DECREF(auth)
        }
    }
    gobj_write_integer_attr(priv->cc, "max_knock_warnings", 256);
    return ret;
}

/***************************************************************************
 *  26. A refused node whose agent presents its key is said refused, not
 *      "another key" (the WARNING's `refusal`). Up to 7.30.14 it said
 *      another key. Its agent knocks again: not said again before
 *      knocking_warning_period. Up to 7.31.29 every knock was a WARNING.
 ***************************************************************************/
PRIVATE int test_refused_node_by_key(hgobj gobj)
{
    int ret = 0;
    for(int i=0; i<2; i++) {
        char username[NAME_MAX];
        json_t *auth = authenticate_by_key(gobj, "auth-r", "uuid-keyed", "keyed", KEY_A,
            username, sizeof(username));
        if(kw_get_int(gobj, auth, "result", 0, 0) >= 0) {
            ret += fail(gobj, "a refused node is authenticated by its key", username);
        }
        JSON_DECREF(auth)
    }
    return ret;
}

/*  The g_rowid of the record of `uuid` in the control center's treedb, or -1  */
PRIVATE json_int_t node_rowid(hgobj gobj, const char *uuid)
{
    hgobj treedb = gobj_find_service("treedb_controlcenter", TRUE);
    json_t *node = treedb? gobj_get_node(treedb, "nodes", json_pack("{s:s}", "id", uuid),
        json_pack("{s:b}", "with_metadata", 1), gobj) : NULL;
    json_int_t rowid = node? kw_get_int(gobj, node, "__md_treedb__`g_rowid", -1, 0) : -1;
    JSON_DECREF(node)
    return rowid;
}

/***************************************************************************
 *  27. An agent that opens its session again with nothing changed (its
 *      hostname, address and key) writes nothing: its link comes from a new
 *      port each time, and the port is no change. A new hostname is
 *      written, and so is a new address. Up to 7.30.14 every open wrote the
 *      record; in 7.30.15 every open from a new port did (every one).
 ***************************************************************************/
PRIVATE int test_record_written_on_change(hgobj gobj)
{
    int ret = 0;

    hgobj ch = open_key_login(gobj, "na-4", "uuid-na", "host-a", KEY_C);
    close_session(ch);
    json_int_t rowid = node_rowid(gobj, "uuid-na");
    ch = open_key_login(gobj, "na-5", "uuid-na", "host-a", KEY_C);
    close_session(ch);
    json_int_t rowid2 = node_rowid(gobj, "uuid-na");
    if(rowid < 0 || rowid2 != rowid) {
        char detail[80];
        snprintf(detail, sizeof(detail), "g_rowid %lld, then %lld", (long long)rowid, (long long)rowid2);
        ret += fail(gobj, "an open with nothing changed but its port writes the record of the node", detail);
    }
    ch = open_key_login(gobj, "na-6", "uuid-na", "host-a2", KEY_C);
    close_session(ch);
    if(node_rowid(gobj, "uuid-na") != rowid + 1) {
        ret += fail(gobj, "an open with a new hostname does not write it", "");
    }
    peer_ip = "10.0.0.2";
    ch = open_key_login(gobj, "na-6b", "uuid-na", "host-a2", KEY_C);
    close_session(ch);
    peer_ip = "10.0.0.1";
    if(node_rowid(gobj, "uuid-na") != rowid + 2) {
        ret += fail(gobj, "an open from a new address does not write it", "");
    }
    return ret;
}

/***************************************************************************
 *  28. A decision about a node drops its sessions whose key it does not
 *      accept now (an INFO each):
 *      - enforce_node_keys off: accept-node with the key a session logged
 *        in by keeps it; with a new key, drops it, and keeps a session of
 *        a token (let in with any key, as at its open); refuse-node drops
 *        a session logged in by the key;
 *      - enforce_node_keys on: accept-node with a new key drops a session
 *        that presents the old one.
 *      Up to 7.30.14 the session of a key no longer accepted stayed, and
 *      refuse-node dropped one session, and only with enforce_node_keys.
 ***************************************************************************/
PRIVATE int test_key_revoked(hgobj gobj, hgobj client)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int ret = 0;

    hgobj ch = open_keyed_session(gobj, "nr-0", "uuid-nr", "host-r", KEY_E);
    close_session(ch);
    ret += accept_node_with(gobj, client, "uuid-nr", KEY_E, 0, "accepted", "accept-node of R");

    hgobj r1 = open_key_login(gobj, "nr-1", "uuid-nr", "host-r", KEY_E);
    hgobj t1 = open_keyed_session(gobj, "nt-1", "uuid-nr", "host-r", KEY_E);    // a token's
    ret += accept_node_with(gobj, client, "uuid-nr", KEY_E, 0, "accepted", "accept-node of R again");
    if(drops_of(wire_of(r1)) != 0) {
        ret += fail(gobj, "accept-node with the key a session logged in by drops it", "");
    }
    ret += accept_node_with(gobj, client, "uuid-nr", KEY_F, 0, "accepted", "accept-node of R, a new key");
    if(frames_differ(drops_of(wire_of(r1)), drops_of(wire_of(t1)), 1, 0)) {
        ret += fail(gobj, "accept-node with a new key keeps the session logged in by the old one, "
            "or drops one of a token without enforce_node_keys", "");
    }
    close_session(r1);
    close_session(t1);

    hgobj r2 = open_key_login(gobj, "nr-2", "uuid-nr", "host-r", KEY_F);
    json_t *kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "node_id", json_string("uuid-nr"));
    ret += check_response(gobj, gobj_command(priv->cc, "refuse-node", kw, client),
        0, "node 'uuid-nr' refused", "refuse-node of R");
    if(drops_of(wire_of(r2)) != 1) {
        ret += fail(gobj, "refuse-node keeps a session logged in by the key", "");
    }
    close_session(r2);

    gobj_write_bool_attr(priv->cc, "enforce_node_keys", TRUE);
    ret += accept_node_with(gobj, client, "uuid-nr", KEY_F, 0, "accepted", "accept-node of R, enforcing");
    hgobj r3 = open_keyed_session(gobj, "nr-3", "uuid-nr", "host-r", KEY_F);
    if(drops_of(r3) != 0) {
        ret += fail(gobj, "an accepted node with its key is dropped", "");
    }
    ret += accept_node_with(gobj, client, "uuid-nr", KEY_E, 0, "accepted", "accept-node of R, the old key");
    if(drops_of(wire_of(r3)) != 1) {
        ret += fail(gobj, "accept-node with a new key keeps the session of the old one, enforcing", "");
    }
    close_session(r3);
    gobj_write_bool_attr(priv->cc, "enforce_node_keys", FALSE);
    return ret;
}

/***************************************************************************
 *  29. logout-user asks its permission, and says `disabled` only when it
 *      is given: a user without `logout-user` reaches nothing; without
 *      `disabled` the authz service is not told to enable the user, with
 *      it, it is told what was given. Up to 7.30.14 anybody logged anybody
 *      out, and `disabled` went as false when not given (a disabled user
 *      was enabled again).
 ***************************************************************************/
PRIVATE int test_logout_user(hgobj gobj, hgobj client)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int ret = 0;

    hgobj authz = gobj_find_service("authz", TRUE);
    json_t *received = take_received(authz);
    JSON_DECREF(received)

    json_t *kw = viewer_kw(client);
    json_object_set_new(kw, "username", json_string("bob"));
    json_object_set_new(kw, "disabled", json_true());
    ret += check_response(gobj, gobj_command(priv->cc, "logout-user", kw, client),
        -1, "No permission to 'logout-user'", "logout-user needs its permission");
    if(count_received(authz, EV_REJECT_USER, NULL) != 0) {
        ret += fail(gobj, "logout-user without its permission reaches the authz service", "");
    }

    const char *given[] = {NULL, "1", "0", 0};
    for(int i=0; i<3; i++) {
        kw = client_kw(gobj_name(client));
        json_object_set_new(kw, "username", json_string("bob"));
        if(given[i]) {
            json_object_set_new(kw, "disabled", json_boolean(given[i][0]=='1'));
        }
        ret += check_response(gobj, gobj_command(priv->cc, "logout-user", kw, client),
            0, 0, "logout-user");
        received = take_received(authz);
        json_t *kw_reject = json_object_get(json_array_get(received, 0), "kw");
        json_t *disabled = json_object_get(kw_reject, "disabled");
        BOOL right = json_array_size(received) == 1 &&
            strcmp(kw_get_str(gobj, kw_reject, "username", "", 0), "bob")==0 &&
            (given[i]? json_is_boolean(disabled) && json_is_true(disabled) == (given[i][0]=='1') :
                disabled == NULL);
        if(!right) {
            ret += fail(gobj, "logout-user tells the authz service `disabled` only as given",
                given[i]? given[i] : "(not given)");
        }
        JSON_DECREF(received)
    }
    return ret;
}


/***************************************************************************
 *  30. A hostname cannot be planted, nor taken by a uuid. Node C is
 *      accepted with its key, enforce_node_keys on, its agent logged in by
 *      the key with `host-c`:
 *      - a session of a token that claims C's uuid with another hostname is
 *        refused, and C's record keeps `host-c`: only a session logged in
 *        by the key of an accepted node writes its hostname and address;
 *      - a session of a token whose card id IS `host-c` takes nothing by
 *        that name (a uuid of a session and a hostname of another node:
 *        ambiguous), and C's uuid still reaches C;
 *      - a session of a token with another uuid that gives `host-c` takes
 *        nothing either: two records have the name;
 *      - the record of a refused node names nobody.
 *      Up to the first fix the refused open renamed C's record, so the
 *      last session was the only `host-c` and got C's commands; and a card
 *      id of `host-c` was matched as a uuid, first.
 ***************************************************************************/
PRIVATE int test_names_not_planted(hgobj gobj, hgobj client)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int ret = 0;

    hgobj ch = open_keyed_session(gobj, "nc-0", "uuid-nc", "host-c", KEY_H);
    close_session(ch);
    ret += accept_node_with(gobj, client, "uuid-nc", KEY_H, 0, "accepted", "accept-node of C");
    gobj_write_bool_attr(priv->cc, "enforce_node_keys", TRUE);
    hgobj c = open_key_login(gobj, "nc-1", "uuid-nc", "host-c", KEY_H);

    hgobj x = open_keyed_session(gobj, "nx-2", "uuid-nc", "elsewhere", NULL);
    if(drops_of(x) != 1) {
        ret += fail(gobj, "a session of no key claiming an accepted node is not dropped", "");
    }
    close_session(x);
    ret += check_node_field(gobj, client, "uuid-nc", "hostname", "host-c",
        "a refused open writes the hostname of an accepted node");

    hgobj y = open_keyed_session(gobj, "ny-1", "host-c", "y-host", NULL);
    ret += check_response(gobj, to_agent(gobj, client, "command-agent", "host-c"),
        -1, "more than one node", "command-agent by a name that is a session's uuid and another's hostname");
    if(frames_differ(frames_to(y), frames_to(c), 0, 0)) {
        ret += fail(gobj, "a card id that is another node's hostname takes its commands", "");
    }
    ret += check_response(gobj, to_agent(gobj, client, "command-agent", "uuid-nc"),
        0, "sent to 1 nodes", "command-agent by C's uuid");
    if(frames_differ(frames_to(y), frames_to(c), 0, 1)) {
        ret += fail(gobj, "C's uuid reaches C, and C only", "");
    }
    close_session(y);

    hgobj x2 = open_keyed_session(gobj, "nx-3", "uuid-nx3", "host-c", NULL);
    ret += check_response(gobj, to_agent(gobj, client, "command-agent", "host-c"),
        -1, "more than one node", "command-agent by a hostname a session of a token gives too");
    if(frames_differ(frames_to(x2), frames_to(c), 0, 0)) {
        ret += fail(gobj, "a session of a token takes the hostname of an accepted node", "");
    }
    close_session(x2);
    close_session(c);
    gobj_write_bool_attr(priv->cc, "enforce_node_keys", FALSE);

    /*
     *  The record of a refused node names nobody: `keyed` (case 22) names
     *  the one node not refused that has it
     */
    hgobj k = open_keyed_session(gobj, "nk-1", "uuid-nk", "keyed", NULL);
    ret += check_response(gobj, to_agent(gobj, client, "command-agent", "keyed"),
        0, "sent to 1 nodes", "command-agent by a hostname a refused node had");
    if(frames_to(k) != 1) {
        ret += fail(gobj, "the hostname of a refused node blocks another node's", "");
    }
    close_session(k);
    return ret;
}

/***************************************************************************
 *  31. drop-agent reaches a node as command-agent does. enforce_node_keys
 *      off: A, by a token (no key, let in with a WARNING), gives the
 *      hostname B logged in with by its key. drop-agent by that name drops
 *      B's session, and not A's: A's record keeps its own name. Up to
 *      7.30.14 it dropped every session whose uuid or card host matched.
 ***************************************************************************/
PRIVATE int test_drop_agent_by_name(hgobj gobj, hgobj client)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int ret = 0;

    hgobj a = open_keyed_session(gobj, "na-7", "uuid-na", "host-b2", NULL);
    hgobj b = open_key_login(gobj, "nb-5", "uuid-nb", "host-b2", KEY_D);
    json_t *kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "agent_id", json_string("host-b2"));
    ret += check_response(gobj, gobj_command(priv->cc, "drop-agent", kw, client),
        0, "Drop sent to 1 nodes", "drop-agent by a hostname");
    if(frames_differ(drops_of(wire_of(a)), drops_of(wire_of(b)), 0, 1)) {
        ret += fail(gobj, "drop-agent by B's hostname drops A, or not B", "");
    }
    close_session(a);
    close_session(b);
    return ret;
}

/***************************************************************************
 *  32. The hostname of a node without a key (a pending node: an agent of
 *      before 7.30.10, logged in by the shared token) is not taken through
 *      its record. enforce_node_keys on, allow_nodes_without_key (the
 *      configuration of production). Node P is in session, no key, its
 *      card `host-np`:
 *      - a token with a key that claims P's uuid is refused, and writes
 *        nothing: P's record keeps `host-np`;
 *      - a token with no key that claims P's uuid (let in: a node of
 *        before), and another uuid that gives `host-np`: the name is two
 *        nodes', command-agent and write-tty by it reach nobody;
 *      - both gone, `host-np` reaches P.
 *      In 7.30.15 either open renamed P's record, and the other uuid,
 *      the one record left with `host-np`, got P's commands and keys; gone,
 *      P was not reached by its name until it opened again.
 ***************************************************************************/
PRIVATE int test_pending_name_not_taken(hgobj gobj, hgobj client)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int ret = 0;

    gobj_write_bool_attr(priv->cc, "enforce_node_keys", TRUE);
    hgobj p = open_keyed_session(gobj, "np-1", "uuid-np", "host-np", NULL);
    if(drops_of(p) != 0) {
        ret += fail(gobj, "a node with no key is dropped while allow_nodes_without_key", "");
    }

    hgobj r = open_keyed_session(gobj, "nq-1", "uuid-np", "host-evil", KEY_J);
    if(drops_of(r) != 1) {
        ret += fail(gobj, "a token with a key claiming a pending node is not dropped", "");
    }
    close_session(r);
    ret += check_node_field(gobj, client, "uuid-np", "hostname", "host-np",
        "a refused open renames the record of a pending node");

    hgobj t = open_keyed_session(gobj, "nq-2", "uuid-np", "host-evil", NULL);
    hgobj x = open_keyed_session(gobj, "nq-3", "uuid-nq", "host-np", NULL);
    ret += check_response(gobj, to_agent(gobj, client, "command-agent", "host-np"),
        -1, "more than one node", "command-agent by the name of a pending node another uuid gives");
    write_tty_to(gobj, client, "host-np");
    int got_p = frames_to(p);
    int got_x = frames_to(x);
    if(got_x != 0 || got_p != 0 || frames_to(t) != 0) {
        ret += fail(gobj, "the name of a pending node is taken by another uuid", "");
    }
    close_session(x);
    close_session(t);

    ret += check_response(gobj, to_agent(gobj, client, "command-agent", "host-np"),
        0, "sent to 1 nodes", "command-agent by the name of a pending node, the others gone");
    if(frames_to(p) != 1) {
        ret += fail(gobj, "a pending node is not reached by its name once the others are gone", "");
    }
    close_session(p);
    gobj_write_bool_attr(priv->cc, "enforce_node_keys", FALSE);
    return ret;
}

/***************************************************************************
 *  33. An open does not leave a name behind. Node B is accepted with its
 *      key, its hostname `host-p13`; enforce_node_keys on:
 *      - allow_nodes_without_key off: a token with a key and a new uuid
 *        that gives `host-p13` is refused, and kept knocking, not written;
 *      - allow_nodes_without_key on: a token with no key and a new uuid
 *        that gives `host-p13` is let in (a pending node), and goes;
 *      then B logs in by its key: `host-p13` reaches B. In 7.30.15 each of
 *      them left a record with `host-p13`, and B's name was more than one
 *      node's for ever (until a refuse-node of the other uuid).
 ***************************************************************************/
PRIVATE int test_open_leaves_no_name(hgobj gobj, hgobj client)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int ret = 0;

    hgobj ch = open_keyed_session(gobj, "nb13-0", "uuid-nb13", "host-p13", KEY_I);
    close_session(ch);
    ret += accept_node_with(gobj, client, "uuid-nb13", KEY_I, 0, "accepted", "accept-node of B13");

    gobj_write_bool_attr(priv->cc, "enforce_node_keys", TRUE);
    gobj_write_bool_attr(priv->cc, "allow_nodes_without_key", FALSE);
    hgobj r = open_keyed_session(gobj, "np13-1", "uuid-p13", "host-p13", KEY_J);
    if(drops_of(r) != 1) {
        ret += fail(gobj, "a node never seen is not dropped when enforcing", "");
    }
    close_session(r);
    ret += check_node_field(gobj, client, "uuid-p13", "state", "knocking",
        "a refused open of a node never seen is kept knocking, not written");

    gobj_write_bool_attr(priv->cc, "allow_nodes_without_key", TRUE);
    hgobj k = open_keyed_session(gobj, "np13-2", "uuid-p13k", "host-p13", NULL);
    if(drops_of(k) != 0) {
        ret += fail(gobj, "a node with no key is dropped while allow_nodes_without_key", "");
    }
    close_session(k);

    hgobj b = open_key_login(gobj, "nb13-1", "uuid-nb13", "host-p13", KEY_I);
    ret += check_response(gobj, to_agent(gobj, client, "command-agent", "host-p13"),
        0, "sent to 1 nodes", "command-agent by B13's hostname, after opens that gave it");
    if(frames_to(b) != 1) {
        ret += fail(gobj, "an open that gave B13's hostname leaves it to nobody", "");
    }
    close_session(b);
    gobj_write_bool_attr(priv->cc, "enforce_node_keys", FALSE);
    return ret;
}

/***************************************************************************
 *  37. Accepting a node does not keep the name a session of a token wrote
 *      in its record. enforce_node_keys off. Node B is accepted with its
 *      key, its hostname `host-q12b`. Node P presented its key once (a
 *      pending record), then a session of a token with no key claimed P's
 *      uuid and gave `host-q12b`. accept-node of P with its key leaves its
 *      hostname and address empty, and `host-q12b` reaches B. Node R, whose
 *      last session presented the key accepted, keeps its hostname. In
 *      7.30.16 P was accepted named `host-q12b`, and the name was two
 *      nodes' until P logged in by its key.
 ***************************************************************************/
#define KEY_K   "4444444444444444444444444444444444444444444444444444444444444444"
#define KEY_L   "5555555555555555555555555555555555555555555555555555555555555555"
#define KEY_M   "6666666666666666666666666666666666666666666666666666666666666666"

PRIVATE int test_accept_drops_token_name(hgobj gobj, hgobj client)
{
    int ret = 0;

    hgobj ch = open_keyed_session(gobj, "q12b-0", "uuid-q12b", "host-q12b", KEY_K);
    close_session(ch);
    ret += accept_node_with(gobj, client, "uuid-q12b", KEY_K, 0, "accepted", "accept-node of B (37)");

    ch = open_keyed_session(gobj, "q12p-0", "uuid-q12p", "host-q12p", KEY_L);
    close_session(ch);
    hgobj t = open_keyed_session(gobj, "q12t-1", "uuid-q12p", "host-q12b", NULL);
    close_session(t);
    ret += check_node_field(gobj, client, "uuid-q12p", "hostname", "host-q12b",
        "a session of a token writes the hostname of a pending node");
    ret += accept_node_with(gobj, client, "uuid-q12p", KEY_L, 0, "accepted", "accept-node of P (37)");
    ret += check_node_field(gobj, client, "uuid-q12p", "hostname", "",
        "accept-node keeps the hostname a session of a token wrote");
    ret += check_node_field(gobj, client, "uuid-q12p", "peername", "",
        "accept-node keeps the address a session of a token wrote");

    hgobj b = open_key_login(gobj, "q12b-1", "uuid-q12b", "host-q12b", KEY_K);
    ret += check_response(gobj, to_agent(gobj, client, "command-agent", "host-q12b"),
        0, "sent to 1 nodes", "command-agent by B's hostname, after P is accepted");
    if(frames_to(b) != 1) {
        ret += fail(gobj, "B is not reached by its hostname after P is accepted", "");
    }
    close_session(b);

    ch = open_keyed_session(gobj, "q12r-0", "uuid-q12r", "host-q12r", KEY_M);
    close_session(ch);
    ret += accept_node_with(gobj, client, "uuid-q12r", KEY_M, 0, "accepted", "accept-node of R (37)");
    ret += check_node_field(gobj, client, "uuid-q12r", "hostname", "host-q12r",
        "accept-node drops the hostname written by a session that presented the key accepted");
    return ret;
}

/***************************************************************************
 *  34. enforce_node_keys off: a session of a token that claims the uuid of
 *      an accepted node, its channel first, does not take what goes to the
 *      node: the session logged in by the node's key gets it. In 7.30.15
 *      the first session of the uuid got it.
 *      And the card of a session of a token is checked: an `id` or a `host`
 *      that is not a string is refused (a WARNING), and nothing that looks
 *      for an agent after it (command-agent, list-agents, another agent's
 *      open) logs. In 7.30.15 it was let in, and each of them gave an
 *      ERROR with a stack. A `knows_operator_assertion` that is not a
 *      boolean (1, "yes") is no: the command goes with no assertion, and
 *      nothing logs (in 7.30.15 an ERROR with a stack at each command).
 ***************************************************************************/
PRIVATE int test_key_login_first_and_cards(hgobj gobj, hgobj client)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int ret = 0;

    hgobj t = open_session_card(gobj, "p1-t",
        json_pack("{s:s, s:s, s:{s:[{s:s}]}}",
            "id", "uuid-na", "yuno_version", "7.0.0-token",
            "__md_iev__", "ievent_gate_stack", "host", "host-a2"
        ), NULL, NULL);
    hgobj a = open_session_card(gobj, "p1-a",
        json_pack("{s:s, s:s, s:{s:[{s:s}]}}",
            "id", "uuid-na", "yuno_version", "7.31.29-key",
            "__md_iev__", "ievent_gate_stack", "host", "host-a2"
        ), KEY_C, "agent:uuid-na");
    ret += check_response(gobj, to_agent(gobj, client, "command-agent", "uuid-na"),
        0, "sent to 1 nodes", "command-agent by an accepted node's uuid, a token claiming it too");
    if(frames_differ(frames_to(t), frames_to(a), 0, 1)) {
        ret += fail(gobj, "a token claiming an accepted node's uuid takes what goes to the node", "");
    }
    ret += check_node_field(gobj, client, "uuid-na", "version", "7.31.29-key",
        "list-nodes reads the session that logged in by the key, a token claiming its uuid first");
    close_session(t);
    close_session(a);

    json_t *cards[] = {
        json_pack("{s:i, s:{s:[{s:s}]}}",
            "id", 7, "__md_iev__", "ievent_gate_stack", "host", "h7"),
        json_pack("{s:s, s:{s:[{s:i}]}}",
            "id", "uuid-p7", "__md_iev__", "ievent_gate_stack", "host", 7),
        json_pack("{s:s, s:[s], s:{s:[{s:s}]}}",
            "id", "uuid-p7", "yuno_version", "7.31.29",
            "__md_iev__", "ievent_gate_stack", "host", "h7"),
        0
    };
    hgobj bad[3] = {0, 0, 0};
    for(int i=0; cards[i]; i++) {
        char name[NAME_MAX];
        snprintf(name, sizeof(name), "p7-%d", i);
        bad[i] = open_session_card(gobj, name, cards[i], NULL, NULL);
        if(drops_of(bad[i]) != 1) {
            ret += fail(gobj, "a session of a token with a card not valid is let in", name);
        }
    }
    ret += check_response(gobj, to_agent(gobj, client, "command-agent", "uuid-p7"),
        -1, "'uuid-p7' names no node connected", "command-agent to a session with a card not valid");
    json_t *agents = gobj_command(priv->cc, "list-agents", client_kw(gobj_name(client)), client);
    JSON_DECREF(agents)
    hgobj other = open_keyed_session(gobj, "p7-other", "uuid-p7o", "h7", NULL);
    close_session(other);
    for(int i=0; i<3; i++) {
        close_session(bad[i]);
    }

    /*
     *  `knows_operator_assertion` that is not a boolean: the agent does not
     *  know it (no assertion is sent), and nothing is logged
     */
    json_t *knows[] = {json_integer(1), json_string("yes"), 0};
    for(int i=0; knows[i]; i++) {
        char name[NAME_MAX];
        char uuid[NAME_MAX];
        snprintf(name, sizeof(name), "p7-knows-%d", i);
        snprintf(uuid, sizeof(uuid), "uuid-p7k%d", i);
        json_t *card = json_pack("{s:s, s:o, s:{s:[{s:s}]}}",
            "id", uuid,
            "knows_operator_assertion", knows[i],
            "__md_iev__", "ievent_gate_stack", "host", name
        );
        hgobj k = open_session_card(gobj, name, card, NULL, NULL);
        json_t *kw = client_kw(gobj_name(client));
        json_object_set_new(kw, "__username__", json_string("alice@example.com"));
        json_object_set_new(kw, "agent_id", json_string(uuid));
        json_object_set_new(kw, "cmd2agent", json_string("list-yunos"));
        ret += check_response(gobj, gobj_command(priv->cc, "command-agent", kw, client),
            0, "sent to 1 nodes", "command-agent to an agent whose knows_operator_assertion is no boolean");
        json_t *received = take_received(wire_of(k));
        size_t n = json_array_size(received);
        json_t *request = n? json_object_get(json_array_get(received, n-1), "kw") : NULL;
        if(!request || json_object_get(request, "__operator_assertion__")) {
            ret += fail(gobj, "an agent whose knows_operator_assertion is no boolean gets an assertion", name);
        }
        JSON_DECREF(received)
        close_session(k);
    }
    return ret;
}

/***************************************************************************
 *  info-machine of the control center: the agent of the node gets
 *  info-machine on its __yuno__ service, its answer goes back to the
 *  client, and without agent_id it is refused.
 ***************************************************************************/
PRIVATE int test_info_machine(hgobj gobj, hgobj client)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int ret = 0;

    json_t *kw = client_kw(gobj_name(client));
    ret += check_response(gobj, gobj_command(priv->cc, "info-machine", kw, client),
        -1, "what agent_id?", "info-machine without agent_id");

    kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "agent_id", json_string(AGENT_HOST));
    json_object_set_new(kw, "cmd2agent", json_string("delete-yuno id=1234"));   // not taken
    ret += check_response(gobj, gobj_command(priv->cc, "info-machine", kw, client),
        0, "Command sent to 1 nodes", "info-machine of a node");
    json_t *request = agent_request(gobj, "info-machine reaches the agent");
    if(!request) {
        return ret - 1;
    }
    if(strcmp(kw_get_str(gobj, request, "__command__", "", 0), "info-machine")!=0) {
        ret += fail(gobj, "info-machine sends info-machine to the agent",
            kw_get_str(gobj, request, "__command__", "", 0));
    }
    if(strcmp(kw_get_str(gobj, request, "service", "", 0), "__yuno__")!=0) {
        ret += fail(gobj, "info-machine goes to the agent's __yuno__",
            kw_get_str(gobj, request, "service", "", 0));
    }
    agent_sends(gobj, EV_MT_COMMAND_ANSWER, request, 0, "the machine");
    JSON_DECREF(request)
    if(count_received(client, EV_MT_COMMAND_ANSWER, "the machine") != 1) {
        ret += fail(gobj, "the answer of info-machine reaches the client", "");
    }
    return ret;
}

/***************************************************************************
 *  info-certs of the control center: the agent of the node gets
 *  info-certs on its own service (not one the client names), with the
 *  client's warn_days; its answer goes back to the client, and without
 *  agent_id it is refused.
 ***************************************************************************/
PRIVATE int test_info_certs(hgobj gobj, hgobj client)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int ret = 0;

    json_t *kw = client_kw(gobj_name(client));
    ret += check_response(gobj, gobj_command(priv->cc, "info-certs", kw, client),
        -1, "what agent_id?", "info-certs without agent_id");

    kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "agent_id", json_string(AGENT_HOST));
    json_object_set_new(kw, "warn_days", json_integer(30));
    json_object_set_new(kw, "agent_service", json_string("__yuno__"));          // not taken
    json_object_set_new(kw, "cmd2agent", json_string("delete-yuno id=1234"));   // not taken
    ret += check_response(gobj, gobj_command(priv->cc, "info-certs", kw, client),
        0, "Command sent to 1 nodes", "info-certs of a node");
    json_t *request = agent_request(gobj, "info-certs reaches the agent");
    if(!request) {
        return ret - 1;
    }
    if(strcmp(kw_get_str(gobj, request, "__command__", "", 0), "info-certs")!=0) {
        ret += fail(gobj, "info-certs sends info-certs to the agent",
            kw_get_str(gobj, request, "__command__", "", 0));
    }
    if(!empty_string(kw_get_str(gobj, request, "service", "", 0))) {
        ret += fail(gobj, "info-certs goes to the agent's own service",
            kw_get_str(gobj, request, "service", "", 0));
    }
    if(kw_get_int(gobj, request, "warn_days", 0, 0) != 30) {
        ret += fail(gobj, "info-certs takes the client's warn_days to the agent", "");
    }
    agent_sends(gobj, EV_MT_COMMAND_ANSWER, request, 0, "the certificates");
    JSON_DECREF(request)
    if(count_received(client, EV_MT_COMMAND_ANSWER, "the certificates") != 1) {
        ret += fail(gobj, "the answer of info-certs reaches the client", "");
    }
    return ret;
}

/***************************************************************************
 *  list-agents and list-nodes filtered: `uuid`, `version`, `hostname` and
 *  `os` are regular expressions (PCRE2), all of them to match; one that
 *  does not compile, or that uses a form refused, is refused, saying which.
 ***************************************************************************/
PRIVATE int count_listed(
    hgobj gobj,
    hgobj client,
    const char *command,
    json_t *filters,    // owned
    const char *what
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *kw = client_kw(gobj_name(client));
    json_object_update(kw, filters);
    JSON_DECREF(filters)
    json_t *response = gobj_command(priv->cc, command, kw, client);
    if(!response) {
        fail(gobj, what, "no answer");
        return -1;
    }
    int result = (int)kw_get_int(gobj, response, "result", -99, KW_WILD_NUMBER);
    int n = (int)json_array_size(json_object_get(response, "data"));
    JSON_DECREF(response)
    if(result != 0) {
        fail(gobj, what, "refused");
        return -1;
    }
    return n;
}

PRIVATE int test_list_agents_filtered(hgobj gobj, hgobj client)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int ret = 0;

    hgobj a = open_session_card(gobj, "la-alpha",
        json_pack("{s:s, s:s, s:{s:s}, s:{s:[{s:s}]}}",
            "id", "uuid-la-1", "yuno_version", "7.31.19",
            "os", "pretty_name", "Debian GNU/Linux 13 (trixie)",
            "__md_iev__", "ievent_gate_stack", "host", "la-alpha"
        ), NULL, NULL);
    hgobj b = open_session_card(gobj, "la-beta",
        json_pack("{s:s, s:s, s:{s:[{s:s}]}}",
            "id", "uuid-la-2", "yuno_version", "7.30.2",
            "__md_iev__", "ievent_gate_stack", "host", "la-beta"
        ), NULL, NULL);

    struct {
        json_t *filters;
        int expected;
        const char *what;
    } cases[] = {
        {json_pack("{s:s}", "hostname", "^la-"), 2, "list-agents by a hostname regex"},
        {json_pack("{s:s, s:s}", "hostname", "^la-", "version", "^7\\.31\\."), 1,
            "list-agents by hostname and version"},
        {json_pack("{s:s}", "uuid", "la-2$"), 1, "list-agents by a uuid regex"},
        {json_pack("{s:s, s:s}", "uuid", "la-2$", "hostname", "alpha"), 0,
            "list-agents with filters no agent matches all of"},
        {json_pack("{s:s, s:i}", "hostname", "^la-(alpha|beta)$", "expand", 1), 2,
            "list-agents expanded, by an alternation"},
        {json_pack("{s:s, s:s}", "hostname", "^la-", "os", "^Debian .* 13 "), 1,
            "list-agents by the os of the card"},
    };
    for(size_t i=0; i<ARRAY_SIZE(cases); i++) {
        int n = count_listed(gobj, client, "list-agents", cases[i].filters, cases[i].what);
        if(n != cases[i].expected) {
            char detail[NAME_MAX];
            snprintf(detail, sizeof(detail), "%d agents, expected %d", n, cases[i].expected);
            ret += fail(gobj, cases[i].what, detail);
        }
    }

    json_t *kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "hostname", json_string("la-("));
    ret += check_response(gobj, gobj_command(priv->cc, "list-agents", kw, client),
        -1, "hostname='la-(' is no regular expression", "list-agents with a regex that does not compile");

    /*
     *  The filters are PCRE2 patterns: what glibc's regcomp() could not
     *  compile in a bounded time or memory (up to 7.31.29) now works (a
     *  bounded repetition, many +, an anchor anywhere, a word boundary).
     *  What is refused: a pattern longer than 256 bytes, one whose code is
     *  over 1 KB, and the forms below
     */
    char longer[300];
    memset(longer, 'a', sizeof(longer) - 1);
    longer[sizeof(longer) - 1] = 0;
    kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "uuid", json_string(longer));
    ret += check_response(gobj, gobj_command(priv->cc, "list-nodes", kw, client),
        -1, "uuid: a regular expression longer than 256 bytes", "list-nodes with a pattern too long");
    const char *too_large[] = {"((a{100}){100}){100}", "(a|b|c|d|e|f|g|h){1000}", 0};
    for(int i=0; too_large[i]; i++) {
        kw = client_kw(gobj_name(client));
        json_object_set_new(kw, "hostname", json_string(too_large[i]));
        ret += check_response(gobj, gobj_command(priv->cc, i%2? "list-nodes" : "list-agents", kw, client),
            -1, "is no regular expression", too_large[i]);
    }

    /*
     *  Refused, and named in the answer: what makes the search position by
     *  position answer otherwise than one search, a back-reference (the work
     *  inside one frame grows with the field), and (*UCP) (fields are bytes,
     *  and under it each \b reads the Unicode tables). Let in, the first one
     *  would list both agents: the first search hits its limit, and position
     *  by position \G is true at each start, so `\Ga` matches the `a` of
     *  `la-`
     */
    const struct {
        const char *pattern;
        const char *said;
    } refused[] = {
        {"(?:[\\s\\S]?){7}(?!)|\\Ga",   "is refused: a filter cannot use \\G"},
        {"\\c\\\\G",                    "is refused: a filter cannot use \\G"},  // \c takes the backslash
        {"(*COMMIT)la-",                "is refused: a filter cannot use (*COMMIT)"},
        {"la(*SKIP:x)-",                "is refused: a filter cannot use (*SKIP)"},
        {"(*NOTEMPTY_ATSTART)la",       "is refused: a filter cannot use (*NOTEMPTY_ATSTART)"},
        {"(*CRLF)^la-",                 "is refused: a filter cannot use a newline other than LF"},
        {"(la)-\\1",                    "is refused: a filter cannot use a back-reference"},
        {"(?<h>la)-\\k<h>",             "is refused: a filter cannot use a back-reference"},
        {"(*UCP)\\bla-",                "is no regular expression: using UCP is disabled"},
    };
    for(size_t i=0; i<ARRAY_SIZE(refused); i++) {
        kw = client_kw(gobj_name(client));
        json_object_set_new(kw, "hostname", json_string(refused[i].pattern));
        ret += check_response(gobj, gobj_command(priv->cc, i%2? "list-nodes" : "list-agents", kw, client),
            -1, refused[i].said, refused[i].pattern);
    }

    /*
     *  `(?:[\s\S]?){7}(?!)` needs 256 frames at each position, so these
     *  go position by position, where only the positions a match can start
     *  at are tried: the answers are those of one search
     */
    const struct {
        const char *pattern;
        int expected;
    } accepted[] = {
        {"^la-\\\\1",               0},     // an escaped backslash and a digit
        {"(?:[\\s\\S]?){7}(?!)|a(*PRUNE)lp",    1},     // (*PRUNE) fails one position
        {"(?:L(?:[\\s\\S]?){7}(?!)|LA-)",       0},     // starts at L only
        {"(?i)(?:L(?:[\\s\\S]?){7}(?!)|LA-)",   2},     // at L or l
        {"[ab](?:[\\s\\S]?){7}(?!)|[ab]lp",     1},     // at a or b
        {".*(?:[\\s\\S]?){7}(?!)|.*beta",       1},     // at the start only
        {"^(la)-(alpha|beta)$",     2},
        {"(la){1}-",                2},     // a bounded repetition
        {"((la){1}){1}-",           2},
        {"^l+a+-+a+l+p+h+a+$",      1},     // many +
        {"^la-alpha|^la-beta",      2},     // an anchor anywhere
        {"(^la-alpha)|(^la-beta$)",   2},
        {"\\bbeta",                 1},     // a word boundary
        {"^la-[^b]",                1},
        {"^la-alpha\\$|beta",       1},     // an escaped $ is the character
        {"\\+",                     0},
        {"^la-\\{",                 0},
        {"(a\?\?a\?\?a\?\?a\?\?a\?\?a\?\?a\?\?a\?\?a\?\?a\?\?a\?\?a\?\?a\?\?a\?\?a\?\?a\?\?a\?\?a\?\?a\?\?a\?\?a\?\?a\?\?a\?\?a\?\?"
         "a\?\?a\?\?a\?\?a\?\?a\?\?a\?\?a\?\?a\?\?a\?\?a\?\?a\?\?a\?\?a\?\?a\?\?a\?\?a\?\?)*la-",      2},     // days in regcomp()
        {"((||)(||)(||)(||)(||)(||)(||)(||)(||)(||)(||)(||)(||)(||)(||)(||)(||)(||)"
         "(||)(||)(||)(||)(||)(||)(||)(||)(||)(||)(||)(||))*la-",      2},
    };
    for(size_t i=0; i<ARRAY_SIZE(accepted); i++) {
        int n = count_listed(gobj, client, "list-agents",
            json_pack("{s:s}", "hostname", accepted[i].pattern), accepted[i].pattern);
        if(n != accepted[i].expected) {
            char detail[NAME_MAX];
            snprintf(detail, sizeof(detail), "%d agents, expected %d", n, accepted[i].expected);
            ret += fail(gobj, accepted[i].pattern, detail);
        }
    }

    /*
     *  list-nodes: the same filters, over the records; the version is the
     *  one of the node's agent in session, none while it is away
     */
    struct {
        json_t *filters;
        int expected;
        const char *what;
    } node_cases[] = {
        {json_pack("{s:s}", "hostname", "^la-"), 2, "list-nodes by a hostname regex"},
        {json_pack("{s:s, s:s}", "hostname", "^la-", "version", "^7\\.30\\."), 1,
            "list-nodes by hostname and version"},
        {json_pack("{s:s}", "uuid", "^uuid-la-[12]$"), 2, "list-nodes by a uuid regex"},
        {json_pack("{s:s, s:s}", "uuid", "la-1$", "hostname", "beta"), 0,
            "list-nodes with filters no node matches all of"},
        {json_pack("{s:s, s:s}", "hostname", "^la-", "os", "trixie"), 1,
            "list-nodes by the os of the agent in session"},
    };
    for(size_t i=0; i<ARRAY_SIZE(node_cases); i++) {
        int n = count_listed(gobj, client, "list-nodes", node_cases[i].filters, node_cases[i].what);
        if(n != node_cases[i].expected) {
            char detail[NAME_MAX];
            snprintf(detail, sizeof(detail), "%d nodes, expected %d", n, node_cases[i].expected);
            ret += fail(gobj, node_cases[i].what, detail);
        }
    }
    kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "uuid", json_string("[la"));
    ret += check_response(gobj, gobj_command(priv->cc, "list-nodes", kw, client),
        -1, "uuid='[la' is no regular expression", "list-nodes with a regex that does not compile");

    close_session(a);
    close_session(b);

    if(count_listed(gobj, client, "list-nodes",
            json_pack("{s:s, s:s}", "hostname", "^la-", "version", "."),
            "list-nodes by version, the nodes away") != 0) {
        ret += fail(gobj, "a node away matches a version", "");
    }

    /*
     *  A match stops at its limits (5000 steps a position): a pattern built to
     *  backtrack, over a hostname of 63 bytes, stops at the limit and is no
     *  match, and the answer says the filter was too costly (the filter
     *  matches nothing more in that command). A cheap filter beside it is
     *  not touched
     */
    /*
     *  A yuno_version or an os longer than 64 bytes is read cut, at a UTF-8
     *  boundary: the agent is let in. 9 bytes and
     *  28 two-byte characters: 65 bytes, read as 63
     */
    char long_version[NAME_MAX];
    snprintf(long_version, sizeof(long_version), "7.31.29-x%s",
        "\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9"
        "\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9"
        "\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9");
    char cut_version[NAME_MAX];
    snprintf(cut_version, sizeof(cut_version), "(,%.63s)", long_version);
    hgobj lv = open_session_card(gobj, "la-longversion",
        json_pack("{s:s, s:s, s:{s:s}, s:{s:[{s:s}]}}",
            "id", "uuid-la-lv", "yuno_version", long_version, "os", "pretty_name", long_version,
            "__md_iev__", "ievent_gate_stack", "host", "la-longversion"
        ), NULL, NULL);
    if(drops_of(lv) != 0) {
        ret += fail(gobj, "an agent with a long version or os is refused", "");
    }
    {
        kw = client_kw(gobj_name(client));
        json_object_set_new(kw, "hostname", json_string("^la-longversion$"));
        json_t *response = gobj_command(priv->cc, "list-agents", kw, client);
        const char *line = json_string_value(json_array_get(kw_get_list(gobj, response, "data", 0, 0), 0));
        if(!line || !strstr(line, cut_version)) {
            ret += fail(gobj, "a long version is not read cut at a UTF-8 boundary", line? line : "(none)");
        }
        JSON_DECREF(response)
    }
    close_session(lv);

    char lim_host[64];
    snprintf(lim_host, sizeof(lim_host), "lim-%.59s",
        "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
    hgobj lim = open_session_card(gobj, "la-lim",
        json_pack("{s:s, s:s, s:{s:[{s:s}]}}",
            "id", "uuid-la-lim", "yuno_version", "7.31.29",
            "__md_iev__", "ievent_gate_stack", "host", lim_host
        ), NULL, NULL);
    const char *costly[] = {"list-agents", "list-nodes", 0};
    for(int i=0; costly[i]; i++) {
        kw = client_kw(gobj_name(client));
        json_object_set_new(kw, "hostname", json_string("(a|aa)+[^a]"));
        json_t *response = gobj_command(priv->cc, costly[i], kw, client);
        json_t *data = kw_get_list(gobj, response, "data", 0, 0);
        size_t idx; json_t *jn;
        json_array_foreach(data, idx, jn) {
            if(strstr(json_is_string(jn)? json_string_value(jn) :
                    kw_get_str(gobj, jn, "id", "", 0), "uuid-la-lim")) {
                ret += fail(gobj, "a match that hits its limit is a match", costly[i]);
            }
        }
        ret += check_response(gobj, response, 0,
            "hostname: too costly to match (match limit exceeded)",
            "a filter that hits a match limit is said in the answer");
    }
    if(count_listed(gobj, client, "list-agents",
            json_pack("{s:s}", "hostname", "^lim-a+$"), "a cheap filter on the same host") != 1) {
        ret += fail(gobj, "a cheap filter does not match the host a costly one gave up on", "");
    }
    close_session(lim);

    /*
     *  An anchored filter, and one that can start only at the start of a
     *  line (`.*` at its head), are tried at the first position only when
     *  they go position by position, as one search tries them. Each of these
     *  needs some 2000 frames at the first position of a host of 63 bytes,
     *  more than the first limit. Tried at all 64 positions, they would
     *  take some 90 ms and spend the budget of the command
     */
    char cut_host[64];
    snprintf(cut_host, sizeof(cut_host), "cut-%.59s",
        "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx");
    hgobj cut = open_session_card(gobj, "la-cut",
        json_pack("{s:s, s:s, s:{s:[{s:s}]}}",
            "id", "uuid-la-cut", "yuno_version", "7.31.29",
            "__md_iev__", "ievent_gate_stack", "host", cut_host
        ), NULL, NULL);
    const char *cut_patterns[] = {
        "(?s).*(?:[\\s\\S]?){5}(?:~?~?~?~?~?~?~?~?~?~?){30}(?!)",     // anchored
        ".*(?:[\\s\\S]?){5}(?:~?~?~?~?~?~?~?~?~?~?){30}(?!)",         // at a line start
        0
    };
    for(int i=0; cut_patterns[i]; i++) {
        kw = client_kw(gobj_name(client));
        json_object_set_new(kw, "hostname", json_string(cut_patterns[i]));
        json_t *response = gobj_command(priv->cc, "list-agents", kw, client);
        const char *comment = kw_get_str(gobj, response, "comment", "", 0);
        if(kw_get_int(gobj, response, "result", -1, 0) != 0 || strstr(comment, "spent the")) {
            ret += fail(gobj, "a filter that can start at the first position only is tried at all",
                comment);
        }
        JSON_DECREF(response)
    }
    close_session(cut);

    /*
     *  PCRE2's match limit counts frames, not the work inside one, and
     *  starts again at each start position. A pattern of 229
     *  bytes keeps every position under the limit and took 2.9 s a search:
     *  its 16 KB of code is refused now (1 KB at most). A pattern built the
     *  same way under 1 KB, over 30 hosts of 63 bytes (some 350 ms a search
     *  before), stops at the budget of the command: the answer says the
     *  budget was spent and blames no filter, and the command ends in
     *  50 ms plus its longest call of pcre2_match() (14 ms the worst
     *  measured; 54-57 ms end to end; 200 ms checked here, for a slow
     *  machine)
     */
    hgobj bud[30];
    for(int i=0; i<30; i++) {
        char name[NAME_MAX];
        char uuid[NAME_MAX];
        char host[64];
        snprintf(name, sizeof(name), "la-bud-%d", i);
        snprintf(uuid, sizeof(uuid), "uuid-la-bud-%d", i);
        snprintf(host, sizeof(host), "bud-%02d-%.56s", i,
            "abababababababababababababababababababababababababababababab");
        bud[i] = open_session_card(gobj, name,
            json_pack("{s:s, s:s, s:{s:[{s:s}]}}",
                "id", uuid, "yuno_version", "7.31.29",
                "__md_iev__", "ievent_gate_stack", "host", host
            ), NULL, NULL);
    }
    kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "hostname", json_string(
        "(?:[\\s\\S]?){12}(?:~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?"
        "~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?"
        "~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?~?){75}(?!)|$"));
    ret += check_response(gobj, gobj_command(priv->cc, "list-agents", kw, client), -1,
        "is no regular expression", "the 16 KB pattern whose positions each stay under the limit");
    kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "hostname",
        json_string("(?:[\\s\\S]?){12}(?:~?~?~?~?~?~?~?~?~?~?){30}(?!)|$"));
    uint64_t t0 = time_in_milliseconds_monotonic();
    json_t *response = gobj_command(priv->cc, "list-agents", kw, client);
    uint64_t elapsed = time_in_milliseconds_monotonic() - t0;
    const char *comment = kw_get_str(gobj, response, "comment", "", 0);
    if(kw_get_int(gobj, response, "result", -1, 0) != 0 ||
            !strstr(comment, "the filters spent the 50 ms of the command") ||
            strstr(comment, "hostname: too costly")) {
        ret += fail(gobj, "a pattern under the limit at each position: the budget is said, no filter blamed",
            comment);
    }
    if(elapsed > 200) {
        char detail[NAME_MAX];
        snprintf(detail, sizeof(detail), "%llu ms", (unsigned long long)elapsed);
        ret += fail(gobj, "the filters of a command run longer than the budget and one position", detail);
    }
    JSON_DECREF(response)
    for(int i=0; i<30; i++) {
        close_session(bud[i]);
    }
    return ret;
}

PRIVATE int test_twin_agents(hgobj gobj)
{
    hgobj again = open_agent_session(gobj, "agent-again", "uuid-" AGENT_HOST, AGENT_HOST);
    hgobj copy = open_agent_session(gobj, "agent-copy", "uuid-" AGENT_HOST, AGENT_HOST "-copy");
    if(!copy || !again) {
        return -1;  // Error already logged
    }
    gobj_stop_tree(copy);
    gobj_destroy(copy);
    gobj_stop_tree(again);
    gobj_destroy(again);
    agent_opens(gobj);  // its link back: the record names AGENT_HOST again, not the copy's
    return 0;
}

/***************************************************************************
 *  The operator assertion of a request for the agent: signed with the key
 *  of operator_assertion_key, for this agent's node, naming `sub` (any
 *  user if NULL), living operator_assertion_lifetime (60 s). Verified as
 *  the agent's C_AUTHZ does, with the public key.
 ***************************************************************************/
PRIVATE int check_assertion(hgobj gobj, json_t *request, const char *sub, const char *what)
{
    const char *token = kw_get_str(gobj, request, "__operator_assertion__", "", 0);
    if(empty_string(token)) {
        return fail(gobj, what, "no __operator_assertion__");
    }

    jwk_set_t *jwk_set = jwks_create(ASSERTION_PUBLIC_JWK);
    const jwk_item_t *key = jwk_set? jwks_item_get(jwk_set, 0) : NULL;
    jwt_checker_t *checker = key? jwt_checker_new() : NULL;
    if(!checker || jwt_checker_setkey(checker, JWT_ALG_ES256, key) != 0) {
        if(checker) {
            jwt_checker_free(checker);
        }
        if(jwk_set) {
            jwks_free(jwk_set);
        }
        return fail(gobj, what, "cannot make the checker");
    }
    jwt_checker_claim_set(checker, JWT_CLAIM_ISS, "controlcenter");

    int ret = 0;
    json_t *payload = jwt_checker_verify2(checker, token);
    if(!payload) {
        ret = fail(gobj, what, jwt_checker_error_msg(checker));
    } else {
        json_int_t lifetime = kw_get_int(gobj, payload, "exp", 0, 0) -
            kw_get_int(gobj, payload, "iat", 0, 0);
        const char *got_sub = kw_get_str(gobj, payload, "sub", "", 0);
        if(strcmp(kw_get_str(gobj, payload, "aud", "", 0), "uuid-" AGENT_HOST)!=0) {
            ret += fail(gobj, what, "aud is not the node of the agent");
        }
        if(sub? strcmp(got_sub, sub)!=0 : empty_string(got_sub)) {
            ret += fail(gobj, what, got_sub);
        }
        if(lifetime != 60) {
            ret += fail(gobj, what, "it does not live operator_assertion_lifetime");
        }
    }
    JSON_DECREF(payload)
    jwt_checker_free(checker);
    jwks_free(jwk_set);
    return ret;
}

/***************************************************************************
 *  9. Who gets what the agent sends back when it names no web client:
 *     only one of this yuno's own ievent links (C_IEVENT_CLI), the one the
 *     request came in by -- never a local service named in a hop below
 *     this control center's, nor one that is not a link
 ***************************************************************************/
PRIVATE int test_answer_to_local_requesters(hgobj gobj, hgobj client)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int ret = 0;

    hgobj local = gobj_find_service("authz", TRUE);

    /*
     *  The agent's route: this control center's hop names nobody, the
     *  next one (the client's) a local service that listens
     */
    json_t *kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "agent_id", json_string(AGENT_HOST));
    json_object_set_new(kw, "cmd2agent", json_string("list-yunos"));
    check_response(gobj, gobj_command(priv->cc, "command-agent", kw, client),
        0, 0, "command-agent");
    json_t *request = agent_request(gobj, "command-agent reaches the agent");
    if(!request) {
        return -1;
    }
    json_t *jn_stack = kw_get_list(gobj, request, "__md_iev__`ievent_gate_stack", 0, 0);
    json_object_set_new(json_array_get(jn_stack, 0), "src_service", json_string("nobody-here"));
    json_object_set_new(json_array_get(jn_stack, 1), "dst_service", json_string("authz"));
    agent_sends(gobj, EV_MT_COMMAND_ANSWER, request, 0, "routed to the next hop");
    agent_sends(gobj, EV_TTY_DATA, request, 0, "tty routed to nobody");
    agent_sends(gobj, EV_TTY_DATA, request, 0, "tty routed to nobody");

    /*
     *  This control center's hop names a local service that is not a link
     */
    json_object_set_new(json_array_get(jn_stack, 0), "src_service", json_string("authz"));
    agent_sends(gobj, EV_MT_COMMAND_ANSWER, request, 0, "routed to a local service");
    JSON_DECREF(request)

    json_t *received = take_received(local);
    if(json_array_size(received) != 0) {
        char *s = json_dumps(received, JSON_COMPACT);
        ret += fail(gobj, "an answer of the agent reached a local service it named", s);
        gbmem_free(s);
    }
    JSON_DECREF(received)
    if(count_received(client, EV_MT_COMMAND_ANSWER, 0) != 0) {
        ret += fail(gobj, "a rerouted answer reached the client", "");
    }

    /*
     *  This yuno's link to its own agent (a C_IEVENT_CLI gives itself as
     *  the src of a command it dispatches), in session
     */
    hgobj uplink = gobj_create_service("cc_uplink", C_IEVENT_CLI, 0, gobj);
    hgobj uplink_wire = create_peer("cc_uplink_wire", uplink);
    gobj_set_bottom_gobj(uplink, uplink_wire);
    gobj_change_state(uplink, ST_SESSION);

    /*
     *  The agent's route names that link, but the link never asked this
     *  agent anything: dropped (a C_IEVENT_CLI is not believed by name)
     */
    kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "agent_id", json_string(AGENT_HOST));
    json_object_set_new(kw, "cmd2agent", json_string("list-yunos"));
    check_response(gobj, gobj_command(priv->cc, "command-agent", kw, client),
        0, 0, "command-agent");
    request = agent_request(gobj, "command-agent reaches the agent");
    if(request) {
        jn_stack = kw_get_list(gobj, request, "__md_iev__`ievent_gate_stack", 0, 0);
        json_object_set_new(json_array_get(jn_stack, 0), "src_service", json_string("cc_uplink"));
        agent_sends(gobj, EV_MT_COMMAND_ANSWER, request, 0, "routed to a link that did not ask");
        JSON_DECREF(request)
    }
    if(count_received(uplink_wire, EV_MT_COMMAND_ANSWER, 0) != 0) {
        ret += fail(gobj, "an answer reached a link that never asked the agent", "");
    }

    /*
     *  A request that came in by that link: the answer goes back by it
     */

    kw = json_pack("{s:s, s:s, s:s, s:{s:[{s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s}]}}",
        "__username__", "yuneta",
        "agent_id", AGENT_HOST,
        "cmd2agent", "list-yunos",
        "__md_iev__",
            "ievent_gate_stack",
                "dst_yuno", "",
                "dst_role", "controlcenter",
                "dst_service", "controlcenter",
                "src_yuno", "",
                "src_role", "yuneta_agent",
                "src_service", "input-1",
                "user", "yuneta",
                "host", "cc-node"
    );
    check_response(gobj, gobj_command(priv->cc, "command-agent", kw, uplink),
        0, 0, "command-agent by the link to the local agent");
    request = agent_request(gobj, "command-agent by the link reaches the agent");
    if(request) {
        agent_sends(gobj, EV_MT_COMMAND_ANSWER, request, 0, "via the local agent");
    }
    if(count_received(uplink_wire, EV_MT_COMMAND_ANSWER, "via the local agent") != 1) {
        ret += fail(gobj, "the answer goes back by the link the request came in by", "");
    }

    /*
     *  The agent's connection closes: what it asked for the link is
     *  forgotten with it
     */
    agent_closes(gobj);
    if(request) {
        agent_sends(gobj, EV_MT_COMMAND_ANSWER, request, 0, "after the agent's close");
        JSON_DECREF(request)
    }
    if(count_received(uplink_wire, EV_MT_COMMAND_ANSWER, 0) != 0) {
        ret += fail(gobj, "an answer for the link reached it after the agent's close", "");
    }
    gobj_stop(uplink_wire);
    gobj_destroy(uplink);
    return ret;
}

/***************************************************************************
 *  10. A client that connects, sends one event only an agent sends, and
 *      leaves, in a loop: the capped warning is not said once per loop
 *      (the counts are said when their minute ends, or at the stop)
 ***************************************************************************/
PRIVATE int test_inject_in_a_loop(hgobj gobj, hgobj client)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    for(int i=0; i<5; i++) {
        client_opens(gobj, client);
        json_t *kw = json_pack("{s:i, s:s, s:{s:I}}",
            "result", 0,
            "comment", "injected in a loop",
            "__temp__",
                "channel_gobj", (json_int_t)(uintptr_t)client
        );
        gobj_send_event(priv->cc, EV_MT_COMMAND_ANSWER, kw, priv->top_side);
        client_closes(gobj, client);
    }
    client_opens(gobj, client);
    return 0;   // the expected logs say it
}

/***************************************************************************
 *  13. The message counters and their rates. The rate tick is set to
 *      RATES_TICK_MS (it restarts now), the stats reset, and 100
 *      command-agent round trips sent at once (a request in from a client
 *      and out to the agent; the answer in from the agent and out to the
 *      client): +200 each way, all inside the first tick.
 ***************************************************************************/
#define RATES_ROUND_TRIPS   100
#define RATES_TICK_MS       1500    // not whole seconds: a rate divided by them fails

PRIVATE int test_rates_traffic(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int ret = 0;

    if(gobj_read_integer_attr(priv->cc, "txMsgs") <= 0 ||
            gobj_read_integer_attr(priv->cc, "rxMsgs") <= 0) {
        ret += fail(gobj, "the message counters do not count the relayed traffic", "");
    }

    gobj_write_integer_attr(priv->cc, "timeout", RATES_TICK_MS);
    json_t *jn_stats = gobj_stats(priv->cc, "__reset__", json_object(), gobj);
    JSON_DECREF(jn_stats)

    hgobj client = priv->client1;
    for(int i=0; i<RATES_ROUND_TRIPS; i++) {
        json_t *kw = client_kw(gobj_name(client));
        json_object_set_new(kw, "agent_id", json_string(AGENT_HOST));
        json_object_set_new(kw, "cmd2agent", json_string("list-yunos"));
        json_t *response = gobj_command(priv->cc, "command-agent", kw, client);
        JSON_DECREF(response)
        json_t *request = agent_request(gobj, "command-agent reaches the agent");
        if(request) {
            agent_sends(gobj, EV_MT_COMMAND_ANSWER, request, 0, "rates");
            JSON_DECREF(request)
        }
    }
    if(count_received(client, EV_MT_COMMAND_ANSWER, "rates") != RATES_ROUND_TRIPS) {
        ret += fail(gobj, "the round trips of the rates test", "");
    }
    json_int_t tx = gobj_read_integer_attr(priv->cc, "txMsgs");
    json_int_t rx = gobj_read_integer_attr(priv->cc, "rxMsgs");
    if(tx != 2*RATES_ROUND_TRIPS || rx != 2*RATES_ROUND_TRIPS) {
        char detail[80];
        snprintf(detail, sizeof(detail), "tx %lld rx %lld, expected %d each",
            (long long)tx, (long long)rx, 2*RATES_ROUND_TRIPS);
        ret += fail(gobj, "the counters count two messages per round trip each way", detail);
    }
    return ret;
}

/***************************************************************************
 *  13. More than two ticks later. The tick after the burst measured its
 *      exact interval, at least RATES_TICK_MS (a C_TIMER never fires
 *      early), so its rate is at most 200*1000/RATES_TICK_MS, and at least
 *      200*1000/(1.5*RATES_TICK_MS) unless the loop stalled more than half a
 *      tick. The maxima hold it, whoever read or not. A rate computed by
 *      the reading over whole seconds gives 200/3 = 66 here (read 3.5 s
 *      later), under the bound. Then stats=__reset__ zeroes counters, rates
 *      and maxima.
 ***************************************************************************/
PRIVATE int test_rates_read(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int ret = 0;

    json_int_t high = (2*RATES_ROUND_TRIPS)*1000/RATES_TICK_MS;
    json_int_t low = (2*RATES_ROUND_TRIPS)*1000/(RATES_TICK_MS*3/2);
    json_int_t maxtx = gobj_read_integer_attr(priv->cc, "maxtxMsgsec");
    json_int_t maxrx = gobj_read_integer_attr(priv->cc, "maxrxMsgsec");
    if(maxtx > high || maxtx < low || maxrx > high || maxrx < low) {
        char detail[120];
        snprintf(detail, sizeof(detail), "maxtxMsgsec %lld maxrxMsgsec %lld, expected %lld..%lld",
            (long long)maxtx, (long long)maxrx, (long long)low, (long long)high);
        ret += fail(gobj, "the rate of the burst, over the exact interval of its tick", detail);
    }

    json_t *jn_stats = gobj_stats(priv->cc, "__reset__", json_object(), gobj);
    JSON_DECREF(jn_stats)
    const char *names[] = {"txMsgs", "rxMsgs", "txMsgsec", "rxMsgsec", "maxtxMsgsec", "maxrxMsgsec", 0};
    for(int i=0; names[i]; i++) {
        if(gobj_read_integer_attr(priv->cc, names[i]) != 0) {
            ret += fail(gobj, "stats=__reset__ zeroes the counters, the rates and the maxima", names[i]);
        }
    }

    /*
     *  Every relay is counted, once each way: a write-tty (in from the
     *  client, out to the agent) and a command-agent (the request in, out
     *  to the agent, the agent's answer in, out to the client)
     */
    hgobj client = priv->client1;
    json_t *kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "agent_id", json_string(AGENT_HOST));
    json_object_set_new(kw, "name", json_string("console-a"));
    json_object_set_new(kw, "content64", json_string("bHM="));
    gobj_send_event(priv->cc, EV_WRITE_TTY, kw, client);
    json_t *written = agent_request(gobj, "write-tty reaches the agent");
    JSON_DECREF(written)

    kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "agent_id", json_string(AGENT_HOST));
    json_object_set_new(kw, "cmd2agent", json_string("list-yunos"));
    json_t *response = gobj_command(priv->cc, "command-agent", kw, client);
    JSON_DECREF(response)
    json_t *request = agent_request(gobj, "the command-agent of the rates test goes to the agent");
    if(request) {
        agent_sends(gobj, EV_MT_COMMAND_ANSWER, request, 0, "rates answer");
        JSON_DECREF(request)
    }
    if(count_received(client, EV_MT_COMMAND_ANSWER, "rates answer") != 1) {
        ret += fail(gobj, "the answer of the rates test reaches the client", "");
    }
    json_int_t rx = gobj_read_integer_attr(priv->cc, "rxMsgs");
    json_int_t tx = gobj_read_integer_attr(priv->cc, "txMsgs");
    if(rx != 3 || tx != 3) {
        char detail[80];
        snprintf(detail, sizeof(detail), "rx %lld tx %lld, expected 3 each",
            (long long)rx, (long long)tx);
        ret += fail(gobj, "write-tty and a command-agent are counted, once each way", detail);
    }
    return ret;
}

/***************************************************************************
 *  12. The control center paused and stopped while the yuno runs (not at
 *      the shutdown, where a stop of a gobj that is not running is
 *      quiet): its timers, already stopped by clear_timeout(), are not
 *      stopped again ("GObj NOT RUNNING", an ERROR with a stack, before).
 *      The expected logs say it. A tick has measured the messages of
 *      relay_messages(), so the rates are not 0; paused, they read 0: up to
 *      7.25.21 they kept the value of the last tick.
 ***************************************************************************/
PRIVATE void relay_messages(hgobj gobj, int messages)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    for(int i=0; i<messages; i++) {
        json_t *kw = client_kw(gobj_name(priv->client1));
        json_object_set_new(kw, "agent_id", json_string(AGENT_HOST));
        json_object_set_new(kw, "name", json_string("console-a"));
        json_object_set_new(kw, "content64", json_string("bHM="));
        gobj_send_event(priv->cc, EV_WRITE_TTY, kw, priv->client1);
    }
    json_t *written = agent_request(gobj, "the messages of the rate tick reach the agent");
    JSON_DECREF(written)
}

PRIVATE int test_stop_outside_shutdown(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int ret = 0;

    if(gobj_read_integer_attr(priv->cc, "txMsgsec") == 0 ||
            gobj_read_integer_attr(priv->cc, "rxMsgsec") == 0) {
        ret += fail(gobj, "a tick measured the messages before the pause", "");
    }
    hgobj treedb = gobj_find_service("treedb_controlcenter", TRUE);
    set_last_seen_old(gobj, "uuid-lost-10");
    gobj_subscribe_event(treedb, EV_TREEDB_NODE_UPDATED, 0, gobj);
    gobj_pause(priv->cc);
    close_session(priv->node_always);
    close_session(priv->node_telling);
    if(priv->nodes_seen != 1) {
        ret += fail(gobj, "61: the pause writes the last_seen of the node connected", "");
    }
    ret += check_lost_nodes(gobj, "", "61: the pause ends the alerts");
    ret += check_node_alerts(gobj, "", "62: the pause ends the alerts");
    if(gobj_read_integer_attr(priv->cc, "txMsgsec") != 0 ||
            gobj_read_integer_attr(priv->cc, "rxMsgsec") != 0) {
        ret += fail(gobj, "the rates read 0 while paused", "");
    }
    gobj_stop(priv->cc);
    return ret;
}

/***************************************************************************
 *  All the tests
 ***************************************************************************/
/***************************************************************************
 *  A command for the agent carries the operator assertion of who asks;
 *  with nobody asking, none
 ***************************************************************************/
PRIVATE int test_operator_assertion(hgobj gobj, hgobj client)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int ret = 0;

    json_t *kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "__username__", json_string("alice@example.com"));
    json_object_set_new(kw, "agent_id", json_string(AGENT_HOST));
    json_object_set_new(kw, "cmd2agent", json_string("list-yunos"));
    check_response(gobj, gobj_command(priv->cc, "command-agent", kw, client),
        0, 0, "command-agent with an operator");
    json_t *request = agent_request(gobj, "command-agent with an operator reaches the agent");
    if(!request) {
        return -1;
    }
    ret += check_assertion(gobj, request, "alice@example.com",
        "command-agent carries the operator assertion of who asks");
    JSON_DECREF(request)

    kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "__username__", json_string(""));
    json_object_set_new(kw, "agent_id", json_string(AGENT_HOST));
    json_object_set_new(kw, "cmd2agent", json_string("list-yunos"));
    check_response(gobj, gobj_command(priv->cc, "command-agent", kw, client),
        0, 0, "command-agent with nobody");
    request = agent_request(gobj, "command-agent with nobody reaches the agent");
    if(!request) {
        return -1;
    }
    if(json_object_get(request, "__operator_assertion__")) {
        ret += fail(gobj, "a request of nobody carries an operator assertion", "");
    }
    JSON_DECREF(request)
    return ret;
}

/***************************************************************************
 *  A request that carries a gbuffer (kw_deserialize() makes one of a
 *  peer's "__gbuffer___"): `command` of the control center with `kw`
 *  (owned) answers `expected`, the gbuffer keeps the test's reference and
 *  no other, and the agent gets its bytes when `reaches_agent`. Up to
 *  7.30.16 the handlers copied the kw with json_deep_copy() -- the integer
 *  without its reference -- and released the copy with KW_DECREF: the
 *  gbuffer was released once too often, also by a refused request.
 ***************************************************************************/
PRIVATE int check_command_with_gbuffer(
    hgobj gobj,
    hgobj client,
    const char *command,
    json_t *kw,     // owned
    int expected,
    BOOL reaches_agent,
    const char *what
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int ret = 0;

    gbuffer_t *gbuf = gbuffer_create(16, 16);
    gbuffer_append_string(gbuf, "peer bytes");
    json_object_set_new(kw, "gbuffer", json_integer((json_int_t)(uintptr_t)gbuf));
    gbuffer_incref(gbuf);   // the test's own, to look at it after

    ret += check_response(gobj, gobj_command(priv->cc, command, kw, client), expected, 0, what);
    if(gbuf->refcount != 1) {
        char detail[64];
        snprintf(detail, sizeof(detail), "refcount %lu, wanted 1", (unsigned long)gbuf->refcount);
        ret += fail(gobj, what, detail);
    }

    if(reaches_agent) {
        json_t *request = agent_request(gobj, what);
        gbuffer_t *got = (gbuffer_t *)(uintptr_t)kw_get_int(
            gobj, request, "gbuffer", 0, KW_EXTRACT
        );
        if(!got || gbuffer_leftbytes(got) != strlen("peer bytes") ||
                memcmp(gbuffer_cur_rd_pointer(got), "peer bytes", strlen("peer bytes"))!=0) {
            ret += fail(gobj, what, "the agent did not get the bytes");
        }
        GBUFFER_DECREF(got)
        JSON_DECREF(request)
    }

    GBUFFER_DECREF(gbuf)
    return ret;
}

PRIVATE int test_commands_with_gbuffer(hgobj gobj, hgobj client)
{
    int ret = 0;

    json_t *kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "agent_id", json_string(AGENT_HOST));
    json_object_set_new(kw, "cmd2agent", json_string("list-yunos"));
    ret += check_command_with_gbuffer(gobj, client, "command-agent", kw, 0, TRUE,
        "command-agent with a gbuffer");

    kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "agent_id", json_string(AGENT_HOST));
    json_object_set_new(kw, "stats2agent", json_string("stats-yuno"));
    ret += check_command_with_gbuffer(gobj, client, "stats-agent", kw, 0, TRUE,
        "stats-agent with a gbuffer");

    kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "agent_id", json_string("nobody-node"));
    ret += check_command_with_gbuffer(gobj, client, "drop-agent", kw, -1, FALSE,
        "drop-agent of nobody with a gbuffer");

    /*  Refused: no permission  */
    kw = viewer_kw(client);
    json_object_set_new(kw, "agent_id", json_string(AGENT_HOST));
    json_object_set_new(kw, "cmd2agent", json_string("list-yunos"));
    ret += check_command_with_gbuffer(gobj, client, "command-agent", kw, -1, FALSE,
        "a refused command-agent with a gbuffer");

    kw = viewer_kw(client);
    json_object_set_new(kw, "agent_id", json_string(AGENT_HOST));
    json_object_set_new(kw, "stats2agent", json_string("stats-yuno"));
    ret += check_command_with_gbuffer(gobj, client, "stats-agent", kw, -1, FALSE,
        "a refused stats-agent with a gbuffer");

    kw = viewer_kw(client);
    json_object_set_new(kw, "agent_id", json_string(AGENT_HOST));
    ret += check_command_with_gbuffer(gobj, client, "drop-agent", kw, -1, FALSE,
        "a refused drop-agent with a gbuffer");

    return ret;
}

/***************************************************************************
 *  44. A control center with no operator_assertion_key (the stop of case
 *      12 dropped it, and closed its treedb: the agent is named by its node
 *      uuid): command-agent and stats-agent with a gbuffer reach the agent
 *      with its bytes, and the gbuffer keeps only the test's reference. In 7.30.17 the kw for the agent was the
 *      request itself: the agent's gate serialized its gbuffer away, and
 *      one reference was never released.
 ***************************************************************************/
PRIVATE int test_no_assertion_key_with_gbuffer(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    hgobj client = priv->client1;
    int ret = 0;

    json_t *kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "agent_id", json_string("uuid-" AGENT_HOST));
    json_object_set_new(kw, "cmd2agent", json_string("list-yunos"));
    ret += check_command_with_gbuffer(gobj, client, "command-agent", kw, 0, TRUE,
        "command-agent with a gbuffer and no assertion key");

    kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "agent_id", json_string("uuid-" AGENT_HOST));
    json_object_set_new(kw, "stats2agent", json_string("stats-yuno"));
    ret += check_command_with_gbuffer(gobj, client, "stats-agent", kw, 0, TRUE,
        "stats-agent with a gbuffer and no assertion key");
    return ret;
}

/***************************************************************************
 *  40. write-tty: a user who may not is answered once, with the answer of a
 *      command (EV_MT_COMMAND_ANSWER, what its client takes), and its kw is
 *      released once; one who may sends a gbuffer that keeps only the
 *      test's reference. In 7.30.17 the refusal released the kw twice and
 *      answered EV_WRITE_TTY, which no client takes; the kw sent to the
 *      agent shared the gbuffer the agent's gate serialized away, so one
 *      reference was never released.
 ***************************************************************************/
PRIVATE json_t *write_tty_kw(json_t *kw)  // owned, returned
{
    json_object_set_new(kw, "agent_id", json_string(AGENT_HOST));
    json_object_set_new(kw, "name", json_string("console-a"));
    json_object_set_new(kw, "content64", json_string("bHM="));
    return kw;
}

PRIVATE int test_write_tty_refused(hgobj gobj, hgobj client)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int ret = 0;

    count_received(client, EV_MT_COMMAND_ANSWER, 0);
    json_t *sent = take_received(priv->agent_wire);
    JSON_DECREF(sent)

    json_t *kw = write_tty_kw(viewer_kw(client));
    json_incref(kw);    // the test's own, to look at it after
    gobj_send_event(priv->cc, EV_WRITE_TTY, kw, client);
    if(kw->refcount != 1) {
        char detail[64];
        snprintf(detail, sizeof(detail), "refcount %lu, wanted 1", (unsigned long)kw->refcount);
        ret += fail(gobj, "a refused write-tty releases its kw once", detail);
    } else {
        JSON_DECREF(kw)
    }
    if(count_received(client, EV_MT_COMMAND_ANSWER, "No permission to 'write-tty'") != 1) {
        ret += fail(gobj, "a refused write-tty is answered as a command", "");
    }
    sent = take_received(priv->agent_wire);
    if(json_array_size(sent) != 0) {
        ret += fail(gobj, "a refused write-tty reaches no agent", "");
    }
    JSON_DECREF(sent)

    /*  Allowed, with a gbuffer (kw_deserialize() makes one of a peer's "__gbuffer___")  */
    gbuffer_t *gbuf = gbuffer_create(16, 16);
    gbuffer_append_string(gbuf, "peer bytes");
    kw = write_tty_kw(client_kw(gobj_name(client)));
    json_object_set_new(kw, "gbuffer", json_integer((json_int_t)(uintptr_t)gbuf));
    gbuffer_incref(gbuf);   // the test's own, to look at it after
    gobj_send_event(priv->cc, EV_WRITE_TTY, kw, client);
    if(gbuf->refcount != 1) {
        char detail[64];
        snprintf(detail, sizeof(detail), "refcount %lu, wanted 1", (unsigned long)gbuf->refcount);
        ret += fail(gobj, "a write-tty with a gbuffer", detail);
    }
    json_t *request = agent_request(gobj, "a write-tty with a gbuffer reaches the agent");
    if(request) {
        gbuffer_t *got = (gbuffer_t *)(uintptr_t)kw_get_int(
            gobj, request, "gbuffer", 0, KW_EXTRACT
        );
        if(!got || gbuffer_leftbytes(got) != strlen("peer bytes")) {
            ret += fail(gobj, "a write-tty with a gbuffer", "the agent did not get the bytes");
        }
        GBUFFER_DECREF(got)
        JSON_DECREF(request)
    } else {
        ret--;
    }
    GBUFFER_DECREF(gbuf)
    return ret;
}

/***************************************************************************
 *  45. A gate does not change a kw that somebody else holds. A caller keeps
 *      its kw, with a gbuffer and a route (`__md_iev__`), and hands
 *      gobj_command() and gobj_stats() a kw_incref() of it, on the agent's
 *      C_IEVENT_SRV and on a C_IEVENT_CLI in session: the frame carries the
 *      bytes, the caller's kw is as it was, its refcount 1, and its gbuffer
 *      held by it alone (released with it: the audit at the end finds no
 *      leak). Up to 7.30.17 mt_command() and mt_stats() of both gates wrote
 *      their stacks in the caller's kw and serialized its gbuffer away,
 *      whose reference was then never released.
 ***************************************************************************/
PRIVATE int check_gate_keeps_kw(hgobj gobj, hgobj gate, hgobj wire, BOOL stats, const char *what)
{
    int ret = 0;

    json_t *received = take_received(wire);
    JSON_DECREF(received)

    gbuffer_t *gbuf = gbuffer_create(16, 16);
    gbuffer_append_string(gbuf, "peer bytes");
    json_t *kw = json_pack("{s:s, s:{s:[{s:s, s:s}]}, s:{s:s}}",
        "service", "agent",
        "__md_iev__",
            "ievent_gate_stack",
                "dst_service", "controlcenter",
                "input_channel", "client-1",
        stats? "__md_stats__" : "__md_command__",
            "asked_by", "the caller"
    );
    json_object_set_new(kw, "gbuffer", json_integer((json_int_t)(uintptr_t)gbuf));  // the kw's reference
    json_t *before = json_deep_copy(kw);    // a json to compare, not a kw: no reference of the gbuffer

    json_t *webix = stats?
        gobj_stats(gate, "stats-yuno", kw_incref(kw), gobj) :
        gobj_command(gate, "list-yunos", kw_incref(kw), gobj);
    JSON_DECREF(webix)

    if(!json_equal(kw, before)) {
        ret += fail(gobj, what, "the caller's kw was changed");
    }
    if(kw->refcount != 1 || gbuf->refcount != 1) {
        char detail[80];
        snprintf(detail, sizeof(detail), "kw refcount %lu, gbuffer refcount %lu, wanted 1 and 1",
            (unsigned long)kw->refcount, (unsigned long)gbuf->refcount);
        ret += fail(gobj, what, detail);
    }
    received = take_received(wire);
    size_t n = json_array_size(received);
    json_t *frame = n? json_object_get(json_array_get(received, n-1), "kw") : NULL;
    gbuffer_t *got = frame?
        (gbuffer_t *)(uintptr_t)kw_get_int(gobj, frame, "gbuffer", 0, KW_EXTRACT) : NULL;
    if(!got || gbuffer_leftbytes(got) != strlen("peer bytes")) {
        ret += fail(gobj, what, "the frame does not carry the bytes");
    }
    GBUFFER_DECREF(got)
    JSON_DECREF(received)
    JSON_DECREF(before)
    KW_DECREF(kw)
    return ret;
}

PRIVATE int test_gates_keep_a_shared_kw(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int ret = 0;

    hgobj srv = gobj_child_by_name(priv->agent_channel, "agent-1");
    ret += check_gate_keeps_kw(gobj, srv, priv->agent_wire, FALSE, "gobj_command() on a C_IEVENT_SRV");
    ret += check_gate_keeps_kw(gobj, srv, priv->agent_wire, TRUE, "gobj_stats() on a C_IEVENT_SRV");

    hgobj cli = gobj_create_service("gate_cli", C_IEVENT_CLI, 0, gobj);
    hgobj cli_wire = create_peer("gate_cli_wire", cli);
    gobj_set_bottom_gobj(cli, cli_wire);
    gobj_change_state(cli, ST_SESSION);
    ret += check_gate_keeps_kw(gobj, cli, cli_wire, FALSE, "gobj_command() on a C_IEVENT_CLI");
    ret += check_gate_keeps_kw(gobj, cli, cli_wire, TRUE, "gobj_stats() on a C_IEVENT_CLI");
    gobj_stop(cli_wire);
    gobj_destroy(cli);
    return ret;
}

/***************************************************************************
 *  47. The agent's link is closing (its transport in ST_DISCONNECTED, as a
 *      peer's Close leaves it before EV_ON_CLOSE): C_IEVENT_SRV refuses an
 *      order at once, -1 "not in session". command-agent and stats-agent
 *      answer -1 with it, and a write-tty is answered with it. Up to
 *      7.30.26 the control center dropped that answer: "Command sent to 1
 *      nodes", and keystrokes lost with no word.
 ***************************************************************************/

PRIVATE int test_agent_link_closing(hgobj gobj, hgobj client)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int ret = 0;

    gobj_change_state(priv->agent_wire, ST_DISCONNECTED);

    json_t *kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "agent_id", json_string(AGENT_HOST));
    json_object_set_new(kw, "cmd2agent", json_string("list-yunos"));
    ret += check_response(gobj, gobj_command(priv->cc, "command-agent", kw, client),
        -1, "not in session: Command sent to 0 nodes", "command-agent, the agent's link closing");

    kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "agent_id", json_string(AGENT_HOST));
    json_object_set_new(kw, "stats2agent", json_string("stats-yuno"));
    ret += check_response(gobj, gobj_command(priv->cc, "stats-agent", kw, client),
        -1, "not in session: Stats sent to 0 nodes", "stats-agent, the agent's link closing");

    kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "agent_id", json_string(AGENT_HOST));
    json_object_set_new(kw, "name", json_string("console-a"));
    json_object_set_new(kw, "content64", json_string("bHM="));
    gobj_send_event(priv->cc, EV_WRITE_TTY, kw, client);
    if(count_received(client, EV_MT_COMMAND_ANSWER, "not in session") != 1) {
        ret += fail(gobj, "write-tty, the agent's link closing", "not answered at once");
    }

    json_t *sent = take_received(priv->agent_wire);
    if(json_array_size(sent) != 0) {
        ret += fail(gobj, "nothing reaches an agent whose link is closing", "");
    }
    JSON_DECREF(sent)

    gobj_change_state(priv->agent_wire, ST_IDLE);
    return ret;
}

PRIVATE int run_tests(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int result = 0;

    priv->cc = gobj_find_service("controlcenter", TRUE);
    priv->top_side = gobj_find_service("__top_side__", TRUE);
    priv->input_side = gobj_find_service("__input_side__", TRUE);
    if(!priv->cc || !priv->top_side || !priv->input_side) {
        return fail(gobj, "services", "");
    }

    hgobj client1 = create_peer("client-1", priv->top_side);
    hgobj client2 = create_peer("client-2", priv->top_side);
    hgobj client3 = create_peer("client-3", priv->top_side);
    client_opens(gobj, client1);
    client_opens(gobj, client2);
    client_opens(gobj, client3);
    if(connect_agent(gobj) < 0) {
        return -1;
    }

    result += test_node_keys(gobj, client1);
    result += test_node_enrollment(gobj, client1);
    result += test_node_names(gobj, client1);
    result += test_one_key_one_node(gobj, client1);
    result += test_card_checked(gobj, client1);
    result += test_knock_warnings_bounded(gobj, client1);
    result += test_refused_node_by_key(gobj);
    result += test_record_written_on_change(gobj);
    result += test_key_revoked(gobj, client1);
    result += test_logout_user(gobj, client1);
    result += test_names_not_planted(gobj, client1);
    result += test_drop_agent_by_name(gobj, client1);
    result += test_pending_name_not_taken(gobj, client1);
    result += test_open_leaves_no_name(gobj, client1);
    result += test_accept_drops_token_name(gobj, client1);
    result += test_key_login_first_and_cards(gobj, client1);
    result += test_twin_agents(gobj);
    result += test_operator_assertion(gobj, client1);
    result += test_commands_with_gbuffer(gobj, client1);
    result += test_write_tty_refused(gobj, client1);
    result += test_gates_keep_a_shared_kw(gobj);
    result += test_agent_link_closing(gobj, client1);
    result += test_injected_agent_events(gobj, client1, client2);
    result += test_late_answers_to_another_client(gobj, client3);
    result += test_several_mirrors(gobj, client1, client2);
    result += test_relays_only_for_who_asks(gobj, client1);
    result += test_agent_request_answers(gobj, client1);
    result += test_answer_for_a_client_gone(gobj, client1);
    result += test_tty_open_for_a_client_gone(gobj, client1);
    result += test_agent_request_answers_unasked(gobj, client1, client2);
    result += test_streams_of_another_agent(gobj, client1);
    result += test_console_requests_bounded(gobj);
    result += test_answered_by(gobj);
    result += test_sent_to(gobj, client1);
    result += test_client_that_does_not_take(gobj, client2);
    result += test_client_that_holds_bytes(gobj, client2);
    result += test_answer_to_local_requesters(gobj, client1);
    result += test_inject_in_a_loop(gobj, client2);
    result += test_permissions_changed(gobj);
    result += test_list_agents_filtered(gobj, client1);
    result += test_info_machine(gobj, client1);
    result += test_info_certs(gobj, client1);

    priv->client1 = client1;
    priv->client3 = client3;
    return result;
}

/***************************************************************************
 *  11. The drops timer says a count when its window ends, not at the stop,
 *      and is not left armed with nothing counted. One phase per timeout,
 *      the event loop running in between.
 *
 *  Phase 1, every window opened by the cases above over 400 ms old:
 *  drops_warning_window = 300 ms. Their counts (case 5's frame, case 9's
 *  PTY frame, the 12 injected by cases 6 and 10 after case 6's frame
 *  written by hand, which is said at once) are due now.
 ***************************************************************************/
PRIVATE int test_drops_window_shortened(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_write_integer_attr(priv->cc, "drops_warning_window", 300);
    if(!gobj_read_bool_attr(priv->cc, "drops_timer_armed")) {
        return fail(gobj, "the drops timer is armed while something is counted", "");
    }
    return 0;
}

/***************************************************************************
 *  Phase 2, once the drops timer fired: it said them (the expected logs), and with nothing
 *  counted it is not armed. Then 4 readings for a client that is gone:
 *  the first is said now, 3 are counted, and it is armed again.
 ***************************************************************************/
PRIVATE int test_drops_counted_again(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int ret = 0;
    hgobj client = priv->client3;

    if(gobj_read_bool_attr(priv->cc, "drops_timer_armed")) {
        ret += fail(gobj, "the drops timer is left armed with nothing counted", "phase 2");
    }

    json_t *kw = client_kw(gobj_name(client));
    json_object_set_new(kw, "agent_id", json_string(AGENT_HOST));
    json_object_set_new(kw, "cmd2agent", json_string("watch-yuno-stats ids=1234"));
    json_object_set_new(kw, "__relays__", json_pack("[s]", EV_YUNO_STATS));
    check_response(gobj, gobj_command(priv->cc, "command-agent", kw, client),
        0, 0, "command-agent watch-yuno-stats");
    json_t *watch = agent_request(gobj, "watch-yuno-stats reaches the agent");
    if(!watch) {
        return -1;
    }
    client_closes(gobj, client);
    for(int i=0; i<4; i++) {
        agent_sends(gobj, EV_YUNO_STATS, watch, 0, "a reading for nobody");
    }
    JSON_DECREF(watch)

    if(!gobj_read_bool_attr(priv->cc, "drops_timer_armed")) {
        ret += fail(gobj, "the drops timer is armed while something is counted", "phase 2");
    }
    return ret;
}

/***************************************************************************
 *  61. The alert node_lost of the yuno: an accepted node whose agent is not
 *      connected for timeout_node_lost seconds. Phase 3: five nodes leave,
 *      with timeout_node_lost 2. One comes back in time; one is refused in
 *      time; three are said. Phase 4, past that time: the first comes back
 *      and the second is refused, and their alerts are over. The third is
 *      over with the pause (phase 5).
 *      Without enforce_node_keys a session of a token that gives the uuid
 *      of a lost node, and not its key, does not hide it (uuid-lost-6). Two
 *      nodes accepted without key leave too: one has no alert, and the
 *      other has it because set-lost-alert says so. In phase 4 the same
 *      command takes the alert of uuid-lost-3 away, and list-nodes says
 *      which nodes have it.
 *      With timeout_node_lost 0 one node leaves (uuid-lost-9) and one stays
 *      (uuid-lost-10): once it is 2 again, the first has its alert.
 *      The alert says since when, or, of a node whose close was not noted
 *      (uuid-lost-9), when it was last seen: a close writes its last_seen,
 *      and the pause (phase 5) the one of the nodes connected.
 *      uuid-lost-11 has two sessions, the old one closed 1.1 s before the
 *      new one: its alert says when the new one closed. A session of a token
 *      does not write the last_seen of the node whose uuid it gives
 *      (uuid-lost-3).
 ***************************************************************************/
#define LOST_NODES 9
#define LOST_9     6    // it leaves with timeout_node_lost 0
#define LOST_10    7    // connected all the time
#define LOST_11    8    // with two sessions: the old one is closed first, late

PRIVATE const struct {
    const char *uuid;
    const char *host;
    const char *key;
} lost_nodes[LOST_NODES] = {
    {"uuid-lost-1", "host-lost-1", "1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a"},
    {"uuid-lost-2", "host-lost-2", "2a2a2a2a2a2a2a2a2a2a2a2a2a2a2a2a2a2a2a2a2a2a2a2a2a2a2a2a2a2a2a2a"},
    {"uuid-lost-3", "host-lost-3", "3a3a3a3a3a3a3a3a3a3a3a3a3a3a3a3a3a3a3a3a3a3a3a3a3a3a3a3a3a3a3a3a"},
    {"uuid-lost-4", "host-lost-4", "4a4a4a4a4a4a4a4a4a4a4a4a4a4a4a4a4a4a4a4a4a4a4a4a4a4a4a4a4a4a4a4a"},
    {"uuid-lost-5", "host-lost-5", "5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a"},
    {"uuid-lost-6", "host-lost-6", "6a6a6a6a6a6a6a6a6a6a6a6a6a6a6a6a6a6a6a6a6a6a6a6a6a6a6a6a6a6a6a6a"},
    {"uuid-lost-9", "host-lost-9", "9e9e9e9e9e9e9e9e9e9e9e9e9e9e9e9e9e9e9e9e9e9e9e9e9e9e9e9e9e9e9e9e"},
    {"uuid-lost-10", "host-lost-10", "8e8e8e8e8e8e8e8e8e8e8e8e8e8e8e8e8e8e8e8e8e8e8e8e8e8e8e8e8e8e8e8e"},
    {"uuid-lost-11", "host-lost-11", "7e7e7e7e7e7e7e7e7e7e7e7e7e7e7e7e7e7e7e7e7e7e7e7e7e7e7e7e7e7e7e7e"}
};

PRIVATE hgobj open_lost_node(hgobj gobj, int n, const char *name)
{
    return open_key_login(gobj, name, lost_nodes[n].uuid, lost_nodes[n].host, lost_nodes[n].key);
}

/*  The ids of the alerts node_lost of the yuno, joined by a space  */
PRIVATE int check_lost_nodes(hgobj gobj, const char *expected, const char *what)
{
    char ids[NAME_MAX] = "";
    size_t idx; json_t *jn_alert;
    json_array_foreach(gobj_read_json_attr(gobj_yuno(), "alerts"), idx, jn_alert) {
        if(strcmp(kw_get_str(gobj, jn_alert, "why", "", 0), "node_lost")==0) {
            size_t len = strlen(ids);
            snprintf(ids + len, sizeof(ids) - len, "%s%s", len? " ":"", kw_get_str(gobj, jn_alert, "id", "", 0));
            if(!strstr(kw_get_str(gobj, jn_alert, "detail", "", 0), "'host-lost-")) {
                return fail(gobj, what, "the alert does not name the host");
            }
        }
    }
    return strcmp(ids, expected)==0? 0 : fail(gobj, what, ids);
}

PRIVATE int check_lost_detail(hgobj gobj, const char *uuid, const char *expected)
{
    size_t idx; json_t *jn_alert;
    json_array_foreach(gobj_read_json_attr(gobj_yuno(), "alerts"), idx, jn_alert) {
        if(strcmp(kw_get_str(gobj, jn_alert, "id", "", 0), uuid)==0) {
            const char *detail = kw_get_str(gobj, jn_alert, "detail", "", 0);
            return strstr(detail, expected)? 0 : fail(gobj, "61: the time of the alert", detail);
        }
    }
    return fail(gobj, "61: no alert to look at its time", uuid);
}

/*  As if its last open were of 2001  */
PRIVATE void set_last_seen_old(hgobj gobj, const char *uuid)
{
    json_decref(gobj_update_node(gobj_find_service("treedb_controlcenter", TRUE), "nodes",
        json_pack("{s:s, s:I}", "id", uuid, "last_seen", (json_int_t)1000000000), 0, gobj));
}

/*  0: it is of now  */
PRIVATE int check_last_seen(hgobj gobj, json_t *node, const char *what)
{
    json_int_t last_seen = kw_get_int(gobj, node, "last_seen", 0, KW_WILD_NUMBER);
    char text[NAME_MAX];
    snprintf(text, sizeof(text), "last_seen %lld", (long long)last_seen);
    return (time(NULL) - last_seen < 60)? 0 : fail(gobj, what, text);
}

/*  0: its last_seen is the one of set_last_seen_old() yet  */
PRIVATE int check_node_not_seen(hgobj gobj, const char *uuid, const char *what)
{
    json_t *jn_node = gobj_get_node(gobj_find_service("treedb_controlcenter", TRUE), "nodes",
        json_pack("{s:s}", "id", uuid), 0, gobj);
    BOOL seen = kw_get_int(gobj, jn_node, "last_seen", 0, KW_WILD_NUMBER) != 1000000000;
    JSON_DECREF(jn_node)
    return seen? fail(gobj, what, "it writes last_seen") : 0;
}

PRIVATE int refuse_node(hgobj gobj, const char *uuid)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *kw = client_kw(gobj_name(priv->client1));
    json_object_set_new(kw, "node_id", json_string(uuid));
    return check_response(gobj, gobj_command(priv->cc, "refuse-node", kw, priv->client1),
        0, "refused", "61: refuse-node");
}

PRIVATE int set_lost_alert(hgobj gobj, const char *uuid, BOOL alert)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *kw = client_kw(gobj_name(priv->client1));
    json_object_set_new(kw, "node_id", json_string(uuid));
    json_object_set_new(kw, "alert", json_boolean(alert));
    return check_response(gobj, gobj_command(priv->cc, "set-lost-alert", kw, priv->client1),
        0, alert? "): on" : "): off", "61: set-lost-alert");
}

/*  A node of an agent of before, accepted without key, that leaves  */
PRIVATE int node_without_key_leaves(hgobj gobj, const char *uuid, const char *host, BOOL alert)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int ret = 0;

    hgobj channel = open_keyed_session(gobj, host, uuid, host, NULL);
    json_t *kw = client_kw(gobj_name(priv->client1));
    json_object_set_new(kw, "node_id", json_string(uuid));
    json_object_set_new(kw, "without_key", json_true());
    ret += check_response(gobj, gobj_command(priv->cc, "accept-node", kw, priv->client1),
        0, "accepted without key", "61: accept-node without_key=1");
    if(alert) {
        ret += set_lost_alert(gobj, uuid, TRUE);
    }
    agent_channel_closes(gobj, channel);
    close_session(channel);
    return ret;
}

PRIVATE int test_nodes_leave(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int ret = 0;

    /*
     *  The nodes of the cases before: nobody wants their alert
     */
    hgobj treedb = gobj_find_service("treedb_controlcenter", TRUE);
    json_t *jn_nodes = gobj_list_nodes(treedb, "nodes", 0, 0, gobj);
    size_t idx; json_t *jn_node;
    json_array_foreach(jn_nodes, idx, jn_node) {
        json_decref(gobj_update_node(treedb, "nodes", json_pack("{s:s, s:s}",
            "id", kw_get_str(gobj, jn_node, "id", "", KW_REQUIRED), "lost_alert", "off"), 0, gobj));
    }
    JSON_DECREF(jn_nodes)

    gobj_write_integer_attr(priv->cc, "timeout_node_lost", 0);
    for(int i = 0; i < LOST_NODES; i++) {
        ret += accept_node_with(gobj, priv->client1, lost_nodes[i].uuid, lost_nodes[i].key,
            0, "accepted", "61: accept-node");
    }
    hgobj channel9 = open_lost_node(gobj, LOST_9, lost_nodes[LOST_9].host);
    set_last_seen_old(gobj, lost_nodes[LOST_9].uuid);
    agent_channel_closes(gobj, channel9);
    json_t *jn_left = gobj_get_node(treedb, "nodes", json_pack("{s:s}", "id", lost_nodes[LOST_9].uuid), 0, gobj);
    ret += check_last_seen(gobj, jn_left, "61: a close writes last_seen");
    JSON_DECREF(jn_left)
    set_last_seen_old(gobj, lost_nodes[LOST_9].uuid);
    close_session(channel9);
    priv->node_always = open_lost_node(gobj, LOST_10, lost_nodes[LOST_10].host);
    gobj_write_integer_attr(priv->cc, "timeout_node_lost", 2);

    for(int i = 0; i < LOST_9; i++) {
        hgobj channel = open_lost_node(gobj, i, lost_nodes[i].host);
        agent_channel_closes(gobj, channel);
        close_session(channel);
    }
    priv->node_back = open_lost_node(gobj, 3, "lost-4-back");
    ret += refuse_node(gobj, "uuid-lost-5");
    priv->node_not_it = open_keyed_session(gobj, "lost-6-not-it", "uuid-lost-6", "host-lost-6", NULL);
    ret += node_without_key_leaves(gobj, "uuid-lost-7", "host-lost-7", FALSE);
    ret += node_without_key_leaves(gobj, "uuid-lost-8", "host-lost-8", TRUE);
    ret += check_lost_nodes(gobj, "", "61: no alert before its time");

    hgobj channel11 = open_lost_node(gobj, LOST_11, "lost-11-old");
    priv->node_twice = open_lost_node(gobj, LOST_11, "lost-11-new");
    agent_channel_closes(gobj, channel11);
    close_session(channel11);
    return ret;
}

/*  Another second than the one of its old session  */
PRIVATE void new_session_of_lost_11_closes(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    agent_channel_closes(gobj, priv->node_twice);
    close_session(priv->node_twice);
    priv->node_twice = 0;
    priv->t_lost_11 = time(NULL);
}

PRIVATE int test_nodes_lost(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int ret = 0;

    ret += check_lost_nodes(gobj,
        "uuid-lost-9 uuid-lost-1 uuid-lost-2 uuid-lost-3 uuid-lost-6 uuid-lost-8 uuid-lost-11",
        "61: the nodes that did not come back");
    ret += check_lost_detail(gobj, "uuid-lost-1", "is not connected since 20");
    ret += check_lost_detail(gobj, "uuid-lost-9", "is not connected, last seen 2001-09-09");
    char when[90];
    t2timestamp(when, sizeof(when), priv->t_lost_11, TRUE);
    ret += check_lost_detail(gobj, "uuid-lost-11", when);
    ret += set_lost_alert(gobj, "uuid-lost-11", FALSE);
    ret += set_lost_alert(gobj, "uuid-lost-9", FALSE);
    hgobj channel = open_lost_node(gobj, 0, "lost-1-back");
    ret += check_lost_nodes(gobj, "uuid-lost-2 uuid-lost-3 uuid-lost-6 uuid-lost-8",
        "61: a node that comes back");
    ret += refuse_node(gobj, "uuid-lost-2");
    ret += check_lost_nodes(gobj, "uuid-lost-3 uuid-lost-6 uuid-lost-8", "61: a node refused");
    set_last_seen_old(gobj, "uuid-lost-3");
    hgobj channel2 = open_keyed_session(gobj, "lost-3-not-it", "uuid-lost-3", "host-lost-3", NULL);
    ret += check_node_not_seen(gobj, "uuid-lost-3", "61: the open of a session without the key of its node");
    agent_channel_closes(gobj, channel2);
    ret += check_node_not_seen(gobj, "uuid-lost-3", "61: the close of a session without the key of its node");
    ret += check_lost_nodes(gobj, "uuid-lost-3 uuid-lost-6 uuid-lost-8",
        "61: a session of its uuid without its key");
    ret += set_lost_alert(gobj, "uuid-lost-3", FALSE);
    ret += check_lost_nodes(gobj, "uuid-lost-6 uuid-lost-8", "61: a node whose alert is off");
    ret += check_node_field(gobj, priv->client1, "uuid-lost-3", "lost_alert", "off",
        "61: list-nodes, set-lost-alert alert=0");
    ret += check_node_field(gobj, priv->client1, "uuid-lost-6", "lost_alert", "on",
        "61: list-nodes, accepted by its key");
    ret += check_node_field(gobj, priv->client1, "uuid-lost-7", "lost_alert", "off",
        "61: list-nodes, accepted without key");
    ret += check_node_field(gobj, priv->client1, "uuid-lost-8", "lost_alert", "on",
        "61: list-nodes, set-lost-alert alert=1");
    json_t *kw = client_kw(gobj_name(priv->client1));
    json_object_set_new(kw, "node_id", json_string("uuid-lost-3"));
    ret += check_response(gobj, gobj_command(priv->cc, "set-lost-alert", kw, priv->client1),
        -1, "what alert? 1 or 0", "61: set-lost-alert with no alert");
    close_session(channel);
    close_session(channel2);
    close_session(priv->node_back);
    close_session(priv->node_not_it);
    return ret;
}

/***************************************************************************
 *  62. The alerts of a node with no emailsender, that its agent tells
 *      (EV_NODE_ALERTS): each one is an alert node_alert of the yuno, that
 *      names the node. All the ones that last come each time: one that is
 *      not there is over, one with another detail has it. Taken only from a
 *      session with the key of an accepted node. They stay when the node
 *      leaves, and they are over when its next session says that it does
 *      not tell them, when the node is refused, and with the pause. What a
 *      node says stays in one line. A node has 20 of them at most, and all
 *      the nodes 500: the rest of a node, and the ones with a name over 512
 *      bytes, are one that says how many. With
 *      node_alerts_period, a list that comes before its time waits, and the
 *      last one that came is taken then (check_last_told_alerts(), later).
 ***************************************************************************/
#define UUID_ALERTS "uuid-alerts"
#define HOST_ALERTS "host-alerts"
#define KEY_ALERTS  "6e6e6e6e6e6e6e6e6e6e6e6e6e6e6e6e6e6e6e6e6e6e6e6e6e6e6e6e6e6e6e6e"

PRIVATE hgobj open_telling_node_of(hgobj gobj, const char *name, const char *uuid, const char *host,
    const char *spki, BOOL tells_alerts)
{
    json_t *card = json_pack("{s:s, s:b, s:{s:[{s:s}]}}",
        "id", uuid,
        "tells_alerts", tells_alerts,
        "__md_iev__",
            "ievent_gate_stack",
                "host", host
    );
    char username[NAME_MAX];
    snprintf(username, sizeof(username), "agent:%s", uuid);
    return open_session_card(gobj, name, card, spki, username);
}

PRIVATE hgobj open_telling_node(hgobj gobj, const char *name, BOOL tells_alerts)
{
    return open_telling_node_of(gobj, name, UUID_ALERTS, HOST_ALERTS, KEY_ALERTS, tells_alerts);
}

PRIVATE json_t *alert_row(const char *yuno, const char *kind, const char *why, const char *detail)
{
    return json_pack("{s:s, s:s, s:s, s:s, s:s, s:s}",
        "yuno", yuno, "kind", kind, "gobj", "", "why", why, "id", "", "detail", detail);
}

PRIVATE json_t *many_alerts(int many)
{
    json_t *jn_alerts = json_array();
    for(int i = 1; i <= many; i++) {
        char yuno[NAME_MAX];
        snprintf(yuno, sizeof(yuno), "gate^%d", i);
        json_array_append_new(jn_alerts, alert_row(yuno, "alert", "disk_low", "full"));
    }
    return jn_alerts;
}

PRIVATE void agent_tells_alerts_and_more(
    hgobj gobj, hgobj channel, json_t *jn_alerts, json_int_t more)   // jn_alerts owned
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_send_event(priv->cc, EV_NODE_ALERTS,
        json_pack("{s:o, s:I, s:{s:I}}",
            "alerts", jn_alerts,
            "more", more,
            "__temp__", "channel_gobj", (json_int_t)(uintptr_t)channel
        ),
        priv->input_side
    );
}

PRIVATE void agent_tells_alerts(hgobj gobj, hgobj channel, json_t *jn_alerts)   // jn_alerts owned
{
    agent_tells_alerts_and_more(gobj, channel, jn_alerts, 0);
}

/*  The details of the alerts node_alert of the yuno, joined by a '|'  */
PRIVATE int check_node_alerts(hgobj gobj, const char *expected, const char *what)
{
    char details[PATH_MAX] = "";
    size_t idx; json_t *jn_alert;
    json_array_foreach(gobj_read_json_attr(gobj_yuno(), "alerts"), idx, jn_alert) {
        if(strcmp(kw_get_str(gobj, jn_alert, "why", "", 0), "node_alert")==0) {
            size_t len = strlen(details);
            snprintf(details + len, sizeof(details) - len, "%s%s", len? "|":"",
                kw_get_str(gobj, jn_alert, "detail", "", 0));
        }
    }
    return strcmp(details, expected)==0? 0 : fail(gobj, what, details);
}

/*  How many alerts node_alert of `host` the yuno has (NULL: of all), and its last one  */
PRIVATE int check_many_alerts(hgobj gobj, const char *host, int expected, const char *last, const char *what)
{
    char prefix[NAME_MAX] = "";
    if(host) {
        snprintf(prefix, sizeof(prefix), "node '%s': ", host);
    }
    int found = 0;
    const char *detail = "";
    size_t idx; json_t *jn_alert;
    json_array_foreach(gobj_read_json_attr(gobj_yuno(), "alerts"), idx, jn_alert) {
        const char *text = kw_get_str(gobj, jn_alert, "detail", "", 0);
        if(strcmp(kw_get_str(gobj, jn_alert, "why", "", 0), "node_alert")==0 &&
                strncmp(text, prefix, strlen(prefix))==0) {
            found++;
            detail = text + strlen(prefix);
        }
    }
    if(found != expected || (last && strcmp(detail, last)!=0)) {
        char got[NAME_MAX];
        snprintf(got, sizeof(got), "%d, the last one '%.200s'", found, detail);
        return fail(gobj, what, got);
    }
    return 0;
}

/*  27 nodes with 20 alerts more than one: the ones with no room say how many they have  */
PRIVATE int test_alerts_of_many_nodes(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int ret = 0;
    enum {NODES = 27};
    hgobj channels[NODES];
    char uuids[NODES][32], hosts[NODES][32], keys[NODES][65];

    for(int i = 0; i < NODES; i++) {
        snprintf(uuids[i], sizeof(uuids[i]), "uuid-many-%d", i + 1);
        snprintf(hosts[i], sizeof(hosts[i]), "host-many-%d", i + 1);
        snprintf(keys[i], sizeof(keys[i]), "%064x", 0x7000 + i);
        ret += accept_node_with(gobj, priv->client1, uuids[i], keys[i], 0, "accepted", "62: accept-node of many");
    }
    for(int i = 0; i < NODES; i++) {
        ret += set_lost_alert(gobj, uuids[i], FALSE);
    }
    for(int i = 0; i < NODES; i++) {
        channels[i] = open_telling_node_of(gobj, uuids[i], uuids[i], hosts[i], keys[i], TRUE);
        agent_tells_alerts(gobj, channels[i], many_alerts(i < NODES - 1? 20 : 1));
    }
    ret += check_many_alerts(gobj, hosts[0], 20, "gate^20: alert (disk_low): full", "62: the first of many nodes");
    ret += check_many_alerts(gobj, hosts[23], 20, "gate^20: alert (disk_low): full", "62: the 24th node");
    ret += check_many_alerts(gobj, hosts[24], 19,
        "2 alerts more: list-alerts of the node says them", "62: the 25th node, with room for 19");
    ret += check_many_alerts(gobj, hosts[25], 1,
        "20 alerts more: list-alerts of the node says them", "62: the 26th node, with no room");
    ret += check_many_alerts(gobj, hosts[26], 1, "gate^1: alert (disk_low): full",
        "62: the 27th node, with no room and one alert");
    ret += check_many_alerts(gobj, NULL, 502, NULL, "62: all the nodes");

    agent_tells_alerts(gobj, channels[0], many_alerts(20));
    ret += check_many_alerts(gobj, hosts[0], 20, "gate^20: alert (disk_low): full",
        "62: with no room, a node keeps the ones it had");

    for(int i = 0; i < NODES; i++) {
        agent_tells_alerts(gobj, channels[i], json_array());
        agent_channel_closes(gobj, channels[i]);
        close_session(channels[i]);
    }
    return ret;
}

PRIVATE int test_alerts_of_a_node(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int ret = 0;
    const char *disk_10 = "node 'host-alerts': gate^two: alert (disk_low): less than 10% free";
    const char *disk_5 = "node 'host-alerts': gate^two: alert (disk_low): less than 5% free";

    gobj_write_integer_attr(priv->cc, "node_alerts_period", 0);
    ret += accept_node_with(gobj, priv->client1, UUID_ALERTS, KEY_ALERTS, 0, "accepted", "62: accept-node");
    ret += set_lost_alert(gobj, UUID_ALERTS, FALSE);    // its node_lost is not of this case

    hgobj channel = open_telling_node(gobj, "alerts-1", TRUE);
    for(int i = 0; i < 2; i++) {    // the second time says nothing new
        agent_tells_alerts(gobj, channel, json_pack("[o, o]",
            alert_row("gate^two", "alert", "disk_low", "less than 10% free"),
            alert_row("builder^one", "down", "link_closed", "it ended")));
        ret += check_node_alerts(gobj,
            "node 'host-alerts': gate^two: alert (disk_low): less than 10% free|"
            "node 'host-alerts': builder^one: down (link_closed): it ended", "62: two alerts");
    }
    agent_tells_alerts(gobj, channel, json_pack("[o]",
        alert_row("gate^two", "alert", "disk_low", "less than 5% free")));
    ret += check_node_alerts(gobj, disk_5, "62: one is over, and the other has another detail");

    char long_name[600];    // the agent cuts an id at 512 bytes
    memset(long_name, 'x', sizeof(long_name) - 1);
    long_name[sizeof(long_name) - 1] = 0;
    agent_tells_alerts(gobj, channel, json_pack("[o, o]",
        alert_row(long_name, "alert", "disk_low", ""),
        alert_row("gate^two", "alert", "disk_low", "less than 5% free")));
    ret += check_node_alerts(gobj,
        "node 'host-alerts': gate^two: alert (disk_low): less than 5% free|"
        "node 'host-alerts': 1 alerts more: list-alerts of the node says them",
        "62: one with a name too long is counted");
    agent_tells_alerts(gobj, channel, json_pack("[o, o, s]",
        alert_row("gate^two", "alert", "", "with no why"),
        alert_row("gate^two", "alert", "disk_low", "less than 5% free"),
        "not a dict"));
    ret += check_node_alerts(gobj, disk_5, "62: rows that no agent tells");
    agent_tells_alerts(gobj, channel, json_pack("[o, o]",
        alert_row("gate^two", "alert", "disk_low", "less\r\n- db^one: down\xc2\x9b" "2J"),
        alert_row("gate^two", "Started", "disk_low", "")));
    ret += check_node_alerts(gobj,
        "node 'host-alerts': gate^two: alert (disk_low): less  - db^one: down 2J",
        "62: in one line, and a kind that is none");

    agent_tells_alerts(gobj, channel, many_alerts(20));
    ret += check_many_alerts(gobj, HOST_ALERTS, 20, "gate^20: alert (disk_low): full", "62: 20 alerts");
    agent_tells_alerts(gobj, channel, many_alerts(31));
    ret += check_many_alerts(gobj, HOST_ALERTS, 20,
        "12 alerts more: list-alerts of the node says them", "62: 31 alerts");
    agent_tells_alerts_and_more(gobj, channel, many_alerts(20), 5);
    ret += check_many_alerts(gobj, HOST_ALERTS, 20,
        "6 alerts more: list-alerts of the node says them", "62: 20 alerts, and its agent says 5 more");
    agent_tells_alerts(gobj, channel, json_pack("[o]",
        alert_row("gate^two", "alert", "disk_low", "less than 5% free")));
    ret += check_node_alerts(gobj, disk_5, "62: one again");
    ret += test_alerts_of_many_nodes(gobj);
    ret += check_node_alerts(gobj, disk_5, "62: the alerts of the other nodes are over");
    agent_tells_alerts(gobj, channel, json_string("none"));
    agent_tells_alerts(gobj, channel, json_string("none"));     // one WARNING for each session
    ret += check_node_alerts(gobj, disk_5, "62: not a list");

    agent_channel_closes(gobj, channel);
    close_session(channel);
    ret += check_node_alerts(gobj, disk_5, "62: the node leaves: nobody knows if they ended");

    channel = open_keyed_session(gobj, "alerts-not-it", UUID_ALERTS, HOST_ALERTS, NULL);
    ret += check_node_alerts(gobj, disk_5, "62: a session with no key does not end them with its card");
    agent_tells_alerts(gobj, channel, json_array());
    agent_tells_alerts(gobj, channel, json_pack("[o]", alert_row("x^y", "alert", "z", "")));
    ret += check_node_alerts(gobj, disk_5, "62: nor with what it tells");
    agent_channel_closes(gobj, channel);
    close_session(channel);

    channel = open_telling_node(gobj, "alerts-2", TRUE);
    ret += check_node_alerts(gobj, disk_5, "62: the node is back, it told nothing yet");
    agent_channel_closes(gobj, channel);
    close_session(channel);
    channel = open_telling_node(gobj, "alerts-3", FALSE);
    ret += check_node_alerts(gobj, "", "62: the node does not tell them any more");
    agent_channel_closes(gobj, channel);
    close_session(channel);

    channel = open_telling_node(gobj, "alerts-4", TRUE);
    agent_tells_alerts(gobj, channel, json_pack("[o]",
        alert_row("gate^two", "alert", "disk_low", "less than 10% free")));
    agent_channel_closes(gobj, channel);
    close_session(channel);
    ret += check_node_alerts(gobj, disk_10, "62: told again");
    ret += refuse_node(gobj, UUID_ALERTS);
    ret += check_node_alerts(gobj, "", "62: the node is refused");

    ret += accept_node_with(gobj, priv->client1, UUID_ALERTS, KEY_ALERTS, 0, "accepted", "62: accept-node again");
    priv->node_telling = open_telling_node(gobj, "alerts-5", TRUE);
    gobj_write_integer_attr(priv->cc, "node_alerts_period", 300);
    agent_tells_alerts(gobj, priv->node_telling, json_pack("[o]",
        alert_row("gate^two", "alert", "disk_low", "less than 5% free")));
    ret += check_node_alerts(gobj, disk_5, "62: the first list is taken at once");
    agent_tells_alerts(gobj, priv->node_telling, many_alerts(20));
    agent_tells_alerts(gobj, priv->node_telling, json_pack("[o]",
        alert_row("gate^two", "alert", "disk_low", "less than 10% free")));
    ret += check_node_alerts(gobj, disk_5, "62: the next ones wait");
    return ret;
}

/*  In a later turn, before the pause: the last list told is taken, and the one before it never was  */
PRIVATE int check_last_told_alerts(hgobj gobj)
{
    return check_node_alerts(gobj, "node 'host-alerts': gate^two: alert (disk_low): less than 10% free",
        "62: the last list, when its time comes");
}

/***************************************************************************
 *  63. The warnings and errors that the logcenter of a node counted and its
 *      agent tells (EV_LOG_ERRORS), published as EV_NODE_ERRORS with the
 *      node of the key of the session: only the fields of a row, each one
 *      of its type, in one line and of 256 bytes at most. A row that is
 *      none is ignored, and so are the ones over 100, the events over 120
 *      in a minute, what is no list and what a session without the key of
 *      its node tells: one WARNING for each session. A client gets the
 *      event only with the permission read-node-errors, asked when it
 *      subscribes and at each event, and is dropped when it does not take
 *      them, as the client of case 50.
 ***************************************************************************/
#define UUID_ERRORS "uuid-errors"
#define HOST_ERRORS "host-errors"
#define KEY_ERRORS  "6d6d6d6d6d6d6d6d6d6d6d6d6d6d6d6d6d6d6d6d6d6d6d6d6d6d6d6d6d6d6d6d"

PRIVATE json_t *error_row(const char *level, const char *msg, const char *detail, int count)
{
    return json_pack("{s:s, s:s, s:s, s:s, s:s, s:i, s:i, s:i}",
        "yuno", "gate^one", "level", level, "msgset", "Internal", "msg", msg, "detail", detail,
        "count", count, "first_t", 1000, "last_t", 2000);
}

PRIVATE json_t *many_errors(int many)
{
    json_t *jn_errors = json_array();
    for(int i = 0; i < many; i++) {
        json_array_append_new(jn_errors, error_row("ERROR", "path NOT FOUND", "x", 1));
    }
    return jn_errors;
}

PRIVATE void agent_tells_errors(hgobj gobj, hgobj channel, json_t *jn_errors, int more)  // jn_errors owned
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_send_event(priv->cc, EV_LOG_ERRORS,
        json_pack("{s:o, s:i, s:{s:I}}",
            "errors", jn_errors,
            "more", more,
            "__temp__", "channel_gobj", (json_int_t)(uintptr_t)channel
        ),
        priv->input_side
    );
}

/*  The events published since the last check are `jn_expected` (owned)  */
PRIVATE int check_node_errors(hgobj gobj, json_t *jn_expected, const char *what)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    int ret = 0;
    if(!json_equal(priv->node_errors, jn_expected)) {
        char *s = json_dumps(priv->node_errors, JSON_COMPACT);
        ret = fail(gobj, what, s);
        gbmem_free(s);
    }
    json_array_clear(priv->node_errors);
    JSON_DECREF(jn_expected)
    return ret;
}

PRIVATE json_t *node_errors_event(json_t *jn_errors, int more)  // jn_errors owned, the return is yours
{
    return json_pack("{s:s, s:s, s:o, s:i}",
        "node_id", UUID_ERRORS, "hostname", HOST_ERRORS, "errors", jn_errors, "more", more);
}

/*  A session of a client with `username` asks EV_NODE_ERRORS  */
PRIVATE BOOL client_may_read_node_errors(hgobj gobj, const char *username)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    hgobj channel = create_peer("errors-reader", priv->top_side);
    hgobj srv = gobj_create("errors-reader", C_IEVENT_SRV, json_pack("{s:s, s:s, s:s}",
        "client_yuno_role", "gui",
        "client_yuno_name", "errors-reader",
        "client_yuno_service", "gui"
    ), channel);
    gobj_write_str_attr(srv, "__username__", username);
    json_t *subs = gobj_subscribe_event(priv->cc, EV_NODE_ERRORS, 0, srv);
    BOOL may_read = subs? TRUE : FALSE;
    if(subs) {
        gobj_unsubscribe_event(priv->cc, EV_NODE_ERRORS, 0, srv);
    }
    gobj_stop_tree(channel);
    gobj_destroy(channel);
    return may_read;
}

/*  How many EV_NODE_ERRORS did the client of `wire` receive?  */
PRIVATE int errors_received(hgobj wire)
{
    int received = 0;
    json_t *jn_received = take_received(wire);
    size_t idx; json_t *jn;
    json_array_foreach(jn_received, idx, jn) {
        const char *ev = json_string_value(json_object_get(jn, "event"));
        if(ev && strcmp(ev, "EV_NODE_ERRORS")==0) {
            received++;
        }
    }
    JSON_DECREF(jn_received)
    return received;
}

/*
 *  A client in session with the errors of `node_channel`: it gets them only
 *  while its user has the permission, and only while it takes them
 */
PRIVATE int test_client_of_the_errors(hgobj gobj, hgobj node_channel)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int ret = 0;

    hgobj channel = create_peer("errors-client", priv->top_side);
    hgobj wire = create_peer("errors-client-wire", channel);
    hgobj srv = gobj_create("errors-client", C_IEVENT_SRV, json_pack("{s:s, s:s, s:s}",
        "client_yuno_role", "gui",
        "client_yuno_name", "errors-client",
        "client_yuno_service", "gui"
    ), channel);
    gobj_set_bottom_gobj(srv, wire);
    gobj_start(srv);
    gobj_change_state(srv, ST_SESSION);
    client_opens(gobj, channel);

    /*
     *  With another event only, it is asked nothing: the user of
     *  each session would have the WARNING of a permission that it never needed
     */
    gobj_write_str_attr(srv, "__username__", "viewer");
    gobj_subscribe_event(priv->cc, EV_PERMISSIONS_CHANGED, 0, srv);
    agent_tells_errors(gobj, node_channel, many_errors(1), 0);
    if(errors_received(wire) != 0 || json_is_true(gobj_read_user_data(channel, "node_errors_refused"))) {
        ret += fail(gobj, "63: a client with a subscription of another event is asked the permission", "");
    }

    gobj_write_str_attr(srv, "__username__", "operator");
    gobj_subscribe_event(priv->cc, EV_NODE_ERRORS, 0, srv);

    agent_tells_errors(gobj, node_channel, many_errors(1), 0);
    if(errors_received(wire) != 1) {
        ret += fail(gobj, "63: a client in session gets the errors", "");
    }

    gobj_write_str_attr(srv, "__username__", "viewer");     // as if its role was taken: one WARNING
    agent_tells_errors(gobj, node_channel, many_errors(1), 0);
    agent_tells_errors(gobj, node_channel, many_errors(1), 0);
    if(errors_received(wire) != 0) {
        ret += fail(gobj, "63: a client that lost the permission gets no errors", "");
    }
    gobj_write_str_attr(srv, "__username__", "operator");
    agent_tells_errors(gobj, node_channel, many_errors(1), 0);
    if(errors_received(wire) != 1) {
        ret += fail(gobj, "63: a client that has the permission again gets the errors", "");
    }

    gobj_write_integer_attr(channel, "cur_tx_queue", 8192);
    agent_tells_errors(gobj, node_channel, many_errors(1), 0);
    agent_tells_errors(gobj, node_channel, many_errors(1), 0);
    if(errors_received(wire) != 0 || count_received(channel, EV_DROP, 0) != 1) {
        ret += fail(gobj, "63: a client that does not take the errors is dropped once", "");
    }

    gobj_unsubscribe_event(priv->cc, EV_NODE_ERRORS, 0, srv);
    gobj_unsubscribe_event(priv->cc, EV_PERMISSIONS_CHANGED, 0, srv);
    client_closes(gobj, channel);
    gobj_change_state(srv, ST_DISCONNECTED);
    gobj_stop_tree(channel);
    gobj_destroy(channel);
    json_array_clear(priv->node_errors);
    return ret;
}

PRIVATE int test_errors_of_a_node(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int ret = 0;

    ret += accept_node_with(gobj, priv->client1, UUID_ERRORS, KEY_ERRORS, 0, "accepted", "63: accept-node");
    ret += set_lost_alert(gobj, UUID_ERRORS, FALSE);    // its node_lost is not of this case
    priv->node_errors = json_array();
    gobj_subscribe_event(priv->cc, EV_NODE_ERRORS, 0, gobj);

    hgobj channel = open_telling_node_of(gobj, "errors-1", UUID_ERRORS, HOST_ERRORS, KEY_ERRORS, FALSE);
    char long_text[301];
    memset(long_text, 'x', sizeof(long_text) - 1);
    long_text[sizeof(long_text) - 1] = 0;
    char cut_text[257];
    memset(cut_text, 'x', sizeof(cut_text) - 1);
    cut_text[sizeof(cut_text) - 1] = 0;

    json_t *jn_row = error_row("ERROR", "path NOT FOUND", "less\r\nmore", 3);
    json_object_set_new(jn_row, "other", json_string("no field of a row"));
    json_object_set_new(jn_row, "first_t", json_string("no number"));
    json_t *jn_expected_row = error_row("ERROR", "path NOT FOUND", "less  more", 3);
    json_object_set_new(jn_expected_row, "first_t", json_integer(0));
    agent_tells_errors(gobj, channel,
        json_pack("[o, o]", jn_row, error_row("WARNING", long_text, "", 1)), 7);
    ret += check_node_errors(gobj, json_pack("[o]", node_errors_event(
        json_pack("[o, o]", jn_expected_row, error_row("WARNING", cut_text, "", 1)), 7)),
        "63: two rows, with the fields of a row");

    for(int i = 0; i < 2; i++) {    // one WARNING for each session
        agent_tells_errors(gobj, channel, json_pack("[o, o, s, o]",
            error_row("INFO", "no error", "", 1),
            error_row("ERROR", "never", "", 0),
            "not a dict",
            error_row("ALERT", "the right one", "", 1)), -5);
        ret += check_node_errors(gobj, json_pack("[o]", node_errors_event(
            json_pack("[o]", error_row("ALERT", "the right one", "", 1)), 0)),
            "63: the rows that are none are ignored");
    }
    agent_tells_errors(gobj, channel, json_pack("[s]", "not a dict"), 0);
    agent_tells_errors(gobj, channel, json_array(), 0);
    ret += check_node_errors(gobj, json_array(), "63: with no row there is no event");
    agent_tells_errors(gobj, channel, many_errors(101), 0);
    ret += check_node_errors(gobj, json_pack("[o]", node_errors_event(many_errors(100), 0)),
        "63: 100 rows at most");
    agent_channel_closes(gobj, channel);
    close_session(channel);

    channel = open_telling_node_of(gobj, "errors-2", UUID_ERRORS, HOST_ERRORS, KEY_ERRORS, FALSE);
    json_t *jn_expected = json_array();
    for(int i = 0; i < 122; i++) {
        agent_tells_errors(gobj, channel, many_errors(1), 0);
        if(i < 120) {
            json_array_append_new(jn_expected, node_errors_event(many_errors(1), 0));
        }
    }
    ret += check_node_errors(gobj, jn_expected, "63: 120 events in a minute at most");
    agent_channel_closes(gobj, channel);
    close_session(channel);

    channel = open_telling_node_of(gobj, "errors-3", UUID_ERRORS, HOST_ERRORS, KEY_ERRORS, FALSE);
    ret += test_client_of_the_errors(gobj, channel);
    agent_tells_errors(gobj, channel, json_string("none"), 0);
    ret += check_node_errors(gobj, json_array(), "63: not a list");
    agent_channel_closes(gobj, channel);
    close_session(channel);

    channel = open_keyed_session(gobj, "errors-not-it", UUID_ERRORS, HOST_ERRORS, NULL);
    agent_tells_errors(gobj, channel, many_errors(1), 0);
    ret += check_node_errors(gobj, json_array(), "63: a session with no key tells no errors of the node");
    agent_channel_closes(gobj, channel);
    close_session(channel);

    gobj_unsubscribe_event(priv->cc, EV_NODE_ERRORS, 0, gobj);
    JSON_DECREF(priv->node_errors)

    if(client_may_read_node_errors(gobj, "viewer")) {
        ret += fail(gobj, "63: a client with no permission is subscribed", "");
    }
    if(!client_may_read_node_errors(gobj, "operator")) {
        ret += fail(gobj, "63: a client with the permission is not subscribed", "");
    }
    return ret;
}

/***************************************************************************
 *  64. The copy of the keys of a node (EV_STORE_KEY_COPY) goes to its holder,
 *      with the node of the key of the session, whatever the event says. A node
 *      has one copy on its way. The answer goes to the node that waits for it,
 *      and a result that is no integer is a refusal. What is no copy, or comes
 *      from a session without the key of its node, is answered with its cause:
 *      one WARNING for each session. A new session of the channel begins with
 *      nothing on its way and nothing said.
 ***************************************************************************/
#define UUID_KEYS   "uuid-keys"
#define UUID_HOLDER "uuid-holder"
#define KEY_KEYS    "12ab12ab12ab12ab12ab12ab12ab12ab12ab12ab12ab12ab12ab12ab12ab12ab"
#define KEY_HOLDER  "34cd34cd34cd34cd34cd34cd34cd34cd34cd34cd34cd34cd34cd34cd34cd34cd"

/*  The channel of an agent has a new session, as when it connects again  */
PRIVATE void agent_opens_again(hgobj gobj, hgobj channel)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    hgobj srv = gobj_child_by_name(channel, gobj_name(channel));
    agent_channel_closes(gobj, channel);
    gobj_send_event(priv->cc, EV_ON_OPEN,
        json_pack("{s:{s:I}, s:O, s:s, s:O}",
            "__temp__", "channel_gobj", (json_int_t)(uintptr_t)channel,
            "identity_card", gobj_read_json_attr(srv, "identity_card"),
            "__username__", gobj_read_str_attr(srv, "__username__"),
            "peer_cert", gobj_read_json_attr(srv, "peer_cert")
        ),
        priv->input_side
    );
}

PRIVATE void agent_sends_copy(hgobj gobj, hgobj channel, const char *name, json_t *jn_wrapped)  // jn_wrapped owned
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_send_event(priv->cc, EV_STORE_KEY_COPY,
        json_pack("{s:s, s:s, s:s, s:s, s:o, s:{s:I}}",
            "holder_id", UUID_HOLDER,
            "node_id", "uuid-of-another",
            "name", name,
            "group", "",
            "wrapped", jn_wrapped,
            "__temp__", "channel_gobj", (json_int_t)(uintptr_t)channel
        ),
        priv->input_side
    );
}

PRIVATE void holder_answers(hgobj gobj, hgobj channel, const char *name, json_t *jn_result)     // jn_result owned
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_send_event(priv->cc, EV_STORE_KEY_KEPT,
        json_pack("{s:s, s:s, s:s, s:s, s:s, s:o, s:s, s:{s:I}}",
            "node_id", UUID_KEYS,
            "name", name,
            "group", "",
            "keys_fingerprint", "f0",
            "recipient_fingerprint", "f1",
            "result", jn_result,
            "comment", "a comment",
            "__temp__", "channel_gobj", (json_int_t)(uintptr_t)channel
        ),
        priv->input_side
    );
}

/*  The only frame that reached the agent of `channel` is `event`, with these fields (`jn_fields` owned, NULL: no frame)  */
PRIVATE int check_key_frame(hgobj gobj, hgobj channel, const char *event, json_t *jn_fields, const char *what)
{
    int ret = 0;
    json_t *jn_received = take_received(wire_of(channel));
    json_t *jn_frame = json_array_get(jn_received, 0);
    const char *got = json_string_value(json_object_get(jn_frame, "event"));
    BOOL ok = json_array_size(jn_received) == (jn_fields? 1 : 0) && (!jn_fields || (got && strcmp(got, event)==0));
    const char *field; json_t *jn_value;
    json_object_foreach(jn_fields, field, jn_value) {
        ok = ok && json_equal(json_object_get(json_object_get(jn_frame, "kw"), field), jn_value);
    }
    if(!ok) {
        char *s = json_dumps(jn_received, JSON_COMPACT);
        ret = fail(gobj, what, s);
        gbmem_free(s);
    }
    JSON_DECREF(jn_received)
    JSON_DECREF(jn_fields)
    return ret;
}

PRIVATE int test_copies_of_keys(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int ret = 0;

    ret += accept_node_with(gobj, priv->client1, UUID_KEYS, KEY_KEYS, 0, "accepted", "64: accept-node of the node");
    ret += accept_node_with(gobj, priv->client1, UUID_HOLDER, KEY_HOLDER, 0, "accepted", "64: accept-node of the holder");
    ret += set_lost_alert(gobj, UUID_KEYS, FALSE);      // their node_lost is not of this case
    ret += set_lost_alert(gobj, UUID_HOLDER, FALSE);

    hgobj node = open_key_login(gobj, "keys-node", UUID_KEYS, "host-keys", KEY_KEYS);
    agent_sends_copy(gobj, node, "mydb", json_pack("{s:i}", "wrap", 1));
    ret += check_key_frame(gobj, node, EV_STORE_KEY_KEPT, json_pack("{s:s, s:s, s:i, s:b, s:s}",
        "holder_id", UUID_HOLDER, "name", "mydb", "result", -1, "delivered", 0,
        "comment", "the holder is not connected to the control center of this node"), "64: no holder in session");

    hgobj holder = open_session_card(gobj, "keys-holder", json_pack("{s:s, s:b, s:{s:[{s:s}]}}",
        "id", UUID_HOLDER,
        "takes_store_key_copies", 1,
        "__md_iev__", "ievent_gate_stack", "host", "host-holder"), KEY_HOLDER, "agent:" UUID_HOLDER);

    agent_sends_copy(gobj, node, "mydb", json_pack("{s:i}", "wrap", 1));
    ret += check_key_frame(gobj, holder, EV_STORE_KEY_COPY, json_pack("{s:s, s:s, s:s, s:{s:i}}",
        "node_id", UUID_KEYS, "hostname", "host-keys", "name", "mydb", "wrapped", "wrap", 1),
        "64: the holder gets it, from the node of the session");
    ret += check_key_frame(gobj, node, "", NULL, "64: the node waits");
    agent_sends_copy(gobj, node, "mydb2", json_pack("{s:i}", "wrap", 1));
    ret += check_key_frame(gobj, node, EV_STORE_KEY_KEPT, json_pack("{s:s, s:i, s:s}",
        "name", "mydb2", "result", -1, "comment", "another copy of this node waits for its answer"),
        "64: one copy on its way");
    holder_answers(gobj, holder, "mydb", json_string("0"));
    ret += check_key_frame(gobj, node, EV_STORE_KEY_KEPT, json_pack("{s:s, s:s, s:i, s:b, s:s, s:s, s:s}",
        "holder_id", UUID_HOLDER, "holder_hostname", "host-holder", "result", -1, "delivered", 1,
        "comment", "a comment", "keys_fingerprint", "f0", "recipient_fingerprint", "f1"), "64: a result that is no integer is a refusal");

    /*
     *  The node connects again while a copy is on its way
     */
    agent_sends_copy(gobj, node, "mydb", json_pack("{s:i}", "wrap", 1));
    agent_opens_again(gobj, node);
    for(int i = 0; i < 2; i++) {    // one WARNING for each session
        agent_sends_copy(gobj, node, "mydb", json_string("no copy"));
    }
    if(frames_to(node) != 2) {
        ret += fail(gobj, "64: what is no copy is answered", "");
    }
    agent_opens_again(gobj, node);
    agent_sends_copy(gobj, node, "", json_pack("{s:i}", "wrap", 1));
    ret += check_key_frame(gobj, node, EV_STORE_KEY_KEPT, json_pack("{s:i, s:s}",
        "result", -1, "comment", "it is no copy of keys, or it is too big"), "64: no name");
    frames_to(holder);
    agent_sends_copy(gobj, node, "mydb", json_pack("{s:i}", "wrap", 1));
    ret += check_key_frame(gobj, holder, EV_STORE_KEY_COPY, json_pack("{s:s}", "node_id", UUID_KEYS),
        "64: the new session has no copy on its way");
    holder_answers(gobj, holder, "mydb", json_integer(0));
    ret += check_key_frame(gobj, node, EV_STORE_KEY_KEPT, json_pack("{s:i, s:b}", "result", 0, "delivered", 1),
        "64: the holder keeps it");
    for(int i = 0; i < 2; i++) {
        holder_answers(gobj, holder, "mydb", json_integer(0));
    }
    ret += check_key_frame(gobj, node, "", NULL, "64: an answer that nobody waits for goes to nobody");
    agent_channel_closes(gobj, node);
    close_session(node);

    node = open_keyed_session(gobj, "keys-not-it", UUID_KEYS, "host-keys", NULL);
    agent_sends_copy(gobj, node, "mydb", json_pack("{s:i}", "wrap", 1));
    ret += check_key_frame(gobj, node, EV_STORE_KEY_KEPT, json_pack("{s:i, s:s}",
        "result", -1, "comment", "this node is not accepted with its key in the control center"),
        "64: a session with no key sends no copy");
    ret += check_key_frame(gobj, holder, "", NULL, "64: and nothing of it gets to the holder");
    agent_channel_closes(gobj, node);
    close_session(node);
    agent_channel_closes(gobj, holder);
    close_session(holder);
    return ret;
}

/***************************************************************************
 *  Phase 3, once the drops timer fired again: the 3 were said by it (dropped=3, the expected logs,
 *  before the PASSED), and it is not left armed.
 ***************************************************************************/
PRIVATE int test_drops_timer_said(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(gobj_read_bool_attr(priv->cc, "drops_timer_armed")) {
        return fail(gobj, "the drops timer is left armed with nothing counted", "phase 3");
    }
    return 0;
}




            /***************************
             *      Actions
             ***************************/




/***************************************************************************
 *  EV_TIMEOUT: runs the tests inside the event loop, then exits
 ***************************************************************************/
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*
     *  Phases 2 and 3 wait for the control center's drops timer to have
     *  fired (drops_timer_armed back to false), checked at each 100 ms
     *  tick, at most DROPS_WAIT_MS: a stall of the loop delays them, it
     *  does not reorder them; a timer that never fires fails, loudly.
     *  Phase 5 relays 3 messages and waits for the rate tick that measures
     *  them, at most two ticks, looking at each 100 ms: a tick later the
     *  rate is 0 again. The messages are its own: those of phase 4 are two
     *  ticks old when the alerts of the phase end.
     */
    if(priv->phase == 2 || priv->phase == 3) {
        if(gobj_read_bool_attr(priv->cc, "drops_timer_armed")) {
            if(!test_msectimer(priv->t_wait)) {
                set_timeout(priv->timer, 100);
                KW_DECREF(kw)
                return 0;
            }
            priv->result += fail(gobj, "the drops timer did not fire in time",
                priv->phase == 2? "phase 2" : "phase 3");
            priv->phase = 6;
        }
    }

    if(priv->phase == 4 && priv->node_twice) {
        new_session_of_lost_11_closes(gobj);
        set_timeout(priv->timer, 2*RATES_TICK_MS + 500 - 1100);     // past two ticks since the phase 3
        KW_DECREF(kw)
        return 0;
    }

    if(priv->phase == 5) {
        if(!priv->rates_relayed) {
            priv->rates_relayed = TRUE;
            relay_messages(gobj, 3);
            priv->t_wait = start_msectimer(2*RATES_TICK_MS + 500);
        }
        if(gobj_read_integer_attr(priv->cc, "txMsgsec") == 0 ||
                gobj_read_integer_attr(priv->cc, "rxMsgsec") == 0) {
            if(!test_msectimer(priv->t_wait)) {
                set_timeout(priv->timer, 100);
                KW_DECREF(kw)
                return 0;
            }
            // test_stop_outside_shutdown() says it
        }
    }

    switch(priv->phase++) {
        case 0:
            priv->result += run_tests(gobj);
            /*  past every window opened above (drops_warning_window is
             *  shortened to 300 ms in phase 1: they must be over 400 ms old)  */
            set_timeout(priv->timer, 1000);
            KW_DECREF(kw)
            return 0;
        case 1:
            priv->result += test_drops_window_shortened(gobj);
            priv->t_wait = start_msectimer(DROPS_WAIT_MS);
            set_timeout(priv->timer, 100);
            KW_DECREF(kw)
            return 0;
        case 2:
            priv->result += test_drops_counted_again(gobj);
            priv->t_wait = start_msectimer(DROPS_WAIT_MS);
            set_timeout(priv->timer, 100);
            KW_DECREF(kw)
            return 0;
        case 3:
            priv->result += test_drops_timer_said(gobj);
            priv->result += test_nodes_leave(gobj);
            priv->result += test_rates_traffic(gobj);
            set_timeout(priv->timer, 1100);
            KW_DECREF(kw)
            return 0;
        case 4:
            priv->result += test_rates_read(gobj);
            priv->result += test_nodes_lost(gobj);
            priv->result += test_alerts_of_a_node(gobj);
            priv->result += test_errors_of_a_node(gobj);
            priv->result += test_copies_of_keys(gobj);
            set_timeout(priv->timer, 1100);     // the time of the alerts that wait (62)
            KW_DECREF(kw)
            return 0;
        case 5:
            priv->result += check_last_told_alerts(gobj);
            priv->result += test_stop_outside_shutdown(gobj);
            priv->result += test_no_assertion_key_with_gbuffer(gobj);
            break;
        default:
            break;
    }

    if(priv->result == 0) {
        gobj_log_info(gobj, 0,
            "msgset", "%s", MSGSET_INFO,
            "msg", "%s", "All controlcenter tests PASSED",
            NULL
        );
    }

    gobj_log_info(gobj, 0,
        "msgset", "%s", MSGSET_INFO,
        "msg", "%s", "Exit to die",
        NULL
    );
    set_yuno_must_die();

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  A record written while the control center pauses (case 61)
 ***************************************************************************/
PRIVATE int ac_node_updated(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *node = kw_get_dict(gobj, kw, "node", 0, KW_REQUIRED);
    if(strcmp(kw_get_str(gobj, node, "id", "", 0), "uuid-lost-10")==0) {
        if(check_last_seen(gobj, node, "61: the last_seen of a pause") == 0) {
            priv->nodes_seen++;
        }
    }
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The errors of a node, as a subscriber gets them (case 63)
 ***************************************************************************/
PRIVATE int ac_node_errors(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_array_append(priv->node_errors, kw);
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  EV_PERMISSIONS_CHANGED of the control center (case 15)
 ***************************************************************************/
PRIVATE int ac_permissions_changed(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    priv->permissions_changed++;
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  EV_STOPPED
 ***************************************************************************/
PRIVATE int ac_stopped(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    KW_DECREF(kw)
    return 0;
}




            /***************************
             *      Commands
             ***************************/




/***************************************************************************
 *              Command: help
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
 *                          FSM
 ***************************************************************************/
PRIVATE const GMETHODS gmt = {
    .mt_create = mt_create,
    .mt_start = mt_start,
    .mt_stop = mt_stop,
    .mt_play = mt_play,
};

GOBJ_DEFINE_GCLASS(C_TEST_CC);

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

    ev_action_t st_idle[] = {
        {EV_TIMEOUT,                ac_timeout,         0},
        {EV_STOPPED,                ac_stopped,         0},
        {EV_PERMISSIONS_CHANGED,    ac_permissions_changed, 0},
        {EV_TREEDB_NODE_UPDATED,    ac_node_updated,    0},
        {EV_NODE_ERRORS,            ac_node_errors,     0},
        {0, 0, 0}
    };

    states_t states[] = {
        {ST_IDLE, st_idle},
        {0, 0}
    };

    event_type_t event_types[] = {
        {EV_TIMEOUT,                0},
        {EV_STOPPED,                0},
        {EV_PERMISSIONS_CHANGED,    0},
        {EV_TREEDB_NODE_UPDATED,    0},
        {EV_NODE_ERRORS,            0},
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
        0,  // lmt
        attrs_table,
        sizeof(PRIVATE_DATA),
        authz_table,
        command_table,
        s_user_trace_level,
        0   // gcflag_t
    );
    return __gclass__ ? 0 : -1;
}

/***************************************************************************
 *              Registration
 ***************************************************************************/
PUBLIC int register_c_test_cc(void)
{
    return create_gclass(C_TEST_CC);
}
