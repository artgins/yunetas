/***********************************************************************
 *          C_TEST_SERVER_REQUESTS.C
 *
 *          GClass to test which links serve the commands and the stats
 *          requests of their server through a C_IEVENT_CLI
 *
 *          The server of a link runs any command, and reads and resets the
 *          stats, of any service of the client yuno: the link to the yuno's
 *          agent and the agent's link to its control center are made of
 *          that. A link configured with `refuse_server_requests` serves
 *          none: each request is answered with the refusal.
 *
 *          The server is raw: a websocket gate (C_IOGATE -> C_CHANNEL ->
 *          C_WEBSOCKET -> C_TCP, no C_IEVENT_SRV) whose frames this gclass
 *          writes by hand. Two clients of this yuno connect to it, one after
 *          the other:
 *
 *              1. `cli_open`, a link with the default. Its server sends the
 *                 command `mark` of this service and a reset of its stats:
 *                 both are run (answer 0, the mark counted, `hits` back
 *                 to 0), as up to 7.33.0.
 *              2. `cli_closed`, a link with `refuse_server_requests`. Its
 *                 server sends `mark` to this service, `mark` with no
 *                 service (the default one), `help` to `__yuno__` and a
 *                 reset of the stats. The four are refused: each answer
 *                 carries result -1 and a comment, no mark is counted,
 *                 `hits` keeps its value, and ONE warning is logged for
 *                 the session. Then the server drops the session; the link
 *                 connects again, and in its second session one `mark` is
 *                 refused again, with a second warning: the mark of the
 *                 warning goes with the session.
 *
 *          A wrong result is logged as an error, which the expected-logs
 *          check of main.c does not expect.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>
#include "c_test_server_requests.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define HITS    5   // the value of the stat `hits` before a reset is asked

/***************************************************************************
 *              Structures
 ***************************************************************************/

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE int send_frame(hgobj gobj, hgobj channel, gobj_event_t event, json_t *kw);
PRIVATE json_t *frame_kw(const char *msg_type, const char *dst_service);
PRIVATE void check(hgobj gobj, const char *what, BOOL ok);

PRIVATE json_t *cmd_mark(hgobj gobj, const char *cmd, json_t *kw, hgobj src);

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
int test_server_requests_failed = 0;

PRIVATE sdata_desc_t command_table[] = {
/*-CMD---type-----------name----------------alias-------items-----------json_fn---------description---------- */
SDATACM (DTP_SCHEMA,    "mark",             0,          0,              cmd_mark,       "Counts that it ran"),
SDATA_END()
};

/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type------------name----------------flag----------------default-----description--*/
SDATA (DTP_INTEGER,     "hits",             SDF_RSTATS,         "0",        "A stat a reset writes to 0"),
SDATA (DTP_POINTER,     "subscriber",       0,                  0,          "subscriber of output-events. Not a child gobj."),
SDATA_END()
};

/*---------------------------------------------*
 *      GClass trace levels
 *---------------------------------------------*/
PRIVATE const trace_level_t s_user_trace_level[16] = {
{0, 0},
};

/*---------------------------------------------*
 *              Private data
 *---------------------------------------------*/
typedef struct _PRIVATE_DATA {
    hgobj gobj_input_side;  // the raw server
    hgobj gobj_cli_open;    // a link with the default
    hgobj gobj_cli_closed;  // a link with refuse_server_requests
    hgobj channel_open;     // the server's channel of each client
    hgobj channel_closed;
    int closed_sessions;    // sessions of cli_closed (its server drops the first)
    int open_answers;       // answers of cli_open
    int closed_answers;     // answers of cli_closed
    int marks;              // runs of the command `mark`
} PRIVATE_DATA;




                    /******************************
                     *      Framework Methods
                     ******************************/




/***************************************************************************
 *      Framework Method create
 ***************************************************************************/
PRIVATE void mt_create(hgobj gobj)
{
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
 ***************************************************************************/
PRIVATE int mt_play(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->gobj_input_side = gobj_find_service("__input_side__", TRUE);
    gobj_subscribe_event(priv->gobj_input_side, NULL, 0, gobj);
    gobj_start_tree(priv->gobj_input_side);

    priv->gobj_cli_open = gobj_find_service("cli_open", TRUE);
    priv->gobj_cli_closed = gobj_find_service("cli_closed", TRUE);
    gobj_start_tree(priv->gobj_cli_open);
    return 0;
}

/***************************************************************************
 *      Framework Method pause
 ***************************************************************************/
PRIVATE int mt_pause(hgobj gobj)
{
    return 0;
}




                    /***************************
                     *      Commands
                     ***************************/




/***************************************************************************
 *  A command that counts its runs
 ***************************************************************************/
PRIVATE json_t *cmd_mark(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->marks++;

    return msg_iev_build_response(gobj,
        0,
        json_sprintf("%s: marked", gobj_yuno_role_plus_name()),
        0,
        0,
        kw  // owned
    );
}




                    /***************************
                     *      Local Methods
                     ***************************/




/***************************************************************************
 *  The kw of a frame of the server: its routing to the client, and its type
 ***************************************************************************/
PRIVATE json_t *frame_kw(const char *msg_type, const char *dst_service)
{
    json_t *kw = json_object();
    json_t *jn_routing = json_pack("{s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s}",
        "dst_yuno", "",
        "dst_role", gobj_yuno_role(),
        "dst_service", dst_service,
        "src_yuno", "",
        "src_role", "central",
        "src_service", "raw",
        "user", "",
        "host", ""
    );
    msg_iev_push_stack(0, kw, IEVENT_STACK_ID, jn_routing);
    msg_iev_set_msg_type(0, kw, msg_type);
    return kw;
}

/***************************************************************************
 *  A frame written by hand, to the channel of a client
 ***************************************************************************/
PRIVATE int send_frame(hgobj gobj, hgobj channel, gobj_event_t event, json_t *kw)
{
    gbuffer_t *gbuf = iev_create_to_gbuffer(gobj, event, kw);
    if(!gbuf) {
        // Error already logged
        return -1;
    }
    return gobj_send_event(
        channel,
        EV_SEND_MESSAGE,
        json_pack("{s:I}", "gbuffer", (json_int_t)(uintptr_t)gbuf),
        gobj
    );
}

/***************************************************************************
 *  A command of the server to a service of the client yuno ("" names none:
 *  the default service)
 ***************************************************************************/
PRIVATE int send_command(
    hgobj gobj,
    hgobj channel,
    const char *cli,
    const char *service,
    const char *command
)
{
    json_t *kw = frame_kw("__command__", cli);
    if(!empty_string(service)) {
        json_object_set_new(kw, "service", json_string(service));
    }
    json_object_set_new(kw, "__command__", json_string(command));
    return send_frame(gobj, channel, EV_MT_COMMAND, kw);
}

/***************************************************************************
 *  A reset of the stats of this service, asked by the server
 ***************************************************************************/
PRIVATE int send_stats_reset(hgobj gobj, hgobj channel, const char *cli)
{
    json_t *kw = frame_kw("__stats__", cli);
    json_object_set_new(kw, "service", json_string(gobj_name(gobj)));
    json_object_set_new(kw, "__stats__", json_string("__reset__"));
    return send_frame(gobj, channel, EV_MT_STATS, kw);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void check(hgobj gobj, const char *what, BOOL ok)
{
    if(!ok) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST FAIL",
            "what",         "%s", what,
            NULL
        );
        test_server_requests_failed++;
    }
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  A frame of a client to the raw server
 ***************************************************************************/
PRIVATE int ac_on_message(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gbuffer_t *gbuf = (gbuffer_t *)(uintptr_t)kw_get_int(gobj, kw, "gbuffer", 0, KW_REQUIRED);
    hgobj channel = (hgobj)(uintptr_t)kw_get_int(gobj, kw, "__temp__`channel_gobj", 0, KW_REQUIRED);
    gobj_event_t iev_event = 0;
    json_t *iev_kw = 0;
    if(gbuf) {
        gbuffer_incref(gbuf);
        iev_kw = iev_create_from_gbuffer(gobj, &iev_event, gbuf, 0);
    }
    if(!iev_kw || !channel) {
        check(gobj, "a frame of a client and its channel", FALSE);
        KW_DECREF(iev_kw)
        KW_DECREF(kw)
        return -1;
    }

    if(iev_event == EV_IDENTITY_CARD) {
        json_t *jn_routing = msg_iev_get_stack(gobj, iev_kw, IEVENT_STACK_ID, TRUE);
        const char *wanted_role = kw_get_str(gobj, jn_routing, "dst_role", "", 0);

        json_t *kw_ack = frame_kw("__answer__", "");
        json_object_set_new(kw_ack, "result", json_integer(0));
        send_frame(gobj, channel, EV_IDENTITY_CARD_ACK, kw_ack);

        gobj_write_integer_attr(gobj, "hits", HITS);

        if(strcmp(wanted_role, "central")==0) {
            priv->channel_open = channel;
            send_command(gobj, channel, "cli_open", gobj_name(gobj), "mark");
            send_stats_reset(gobj, channel, "cli_open");

        } else if(strcmp(wanted_role, "central_closed")==0) {
            priv->channel_closed = channel;
            priv->closed_sessions++;
            if(priv->closed_sessions == 1) {
                send_command(gobj, channel, "cli_closed", gobj_name(gobj), "mark");
                send_command(gobj, channel, "cli_closed", "", "mark");
                send_command(gobj, channel, "cli_closed", "__yuno__", "help");
                send_stats_reset(gobj, channel, "cli_closed");
            } else {
                /*
                 *  A new session of the same link: its refusal is said
                 *  again (the mark goes with the session)
                 */
                send_command(gobj, channel, "cli_closed", gobj_name(gobj), "mark");
            }
        } else {
            check(gobj, "the identity card of a known client", FALSE);
        }

    } else if(iev_event == EV_MT_COMMAND_ANSWER || iev_event == EV_MT_STATS_ANSWER) {
        json_int_t answer_result = kw_get_int(gobj, iev_kw, "result", 99, 0);
        const char *comment = kw_get_str(gobj, iev_kw, "comment", "", 0);
        json_int_t hits = gobj_read_integer_attr(gobj, "hits");

        if(channel == priv->channel_open) {
            priv->open_answers++;
            if(priv->open_answers == 1) {
                check(gobj, "the first answer of the open link is the command's",
                    iev_event == EV_MT_COMMAND_ANSWER);
                check(gobj, "a link with the default runs the command of its server (answer 0)",
                    answer_result == 0);
                check(gobj, "the command ran once", priv->marks == 1);
            } else {
                check(gobj, "the second answer of the open link is the stats'",
                    iev_event == EV_MT_STATS_ANSWER);
                check(gobj, "a link with the default resets the stats for its server (answer 0)",
                    answer_result == 0);
                check(gobj, "the stats were reset", hits == 0);
                gobj_write_integer_attr(gobj, "hits", HITS);
                gobj_start_tree(priv->gobj_cli_closed);
            }

        } else if(channel == priv->channel_closed) {
            priv->closed_answers++;
            check(gobj, "a link with refuse_server_requests refuses the request (answer -1)",
                answer_result == -1);
            check(gobj, "the refusal says why",
                strstr(comment, "this link serves no command and no stats of its server") != NULL);
            check(gobj, "no command ran for the server of the closed link", priv->marks == 1);
            check(gobj, "the stats were not reset for the server of the closed link", hits == HITS);
            check(gobj, "the two answers of the open link came first", priv->open_answers == 2);
            if(priv->closed_answers == 4) {
                check(gobj, "the last of the four answers is the stats'",
                    iev_event == EV_MT_STATS_ANSWER);
                gobj_send_event(channel, EV_DROP, 0, gobj);     // the session ends, the link comes back
            } else if(priv->closed_answers == 5) {
                check(gobj, "the fifth answer is of the second session", priv->closed_sessions == 2);
                set_yuno_must_die();
            } else {
                check(gobj, "the first three answers are the commands'",
                    iev_event == EV_MT_COMMAND_ANSWER);
            }

        } else {
            check(gobj, "an answer of a known channel", FALSE);
        }
    }

    KW_DECREF(iev_kw)
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_on_open(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_on_close(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *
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
    .mt_start = mt_start,
    .mt_stop = mt_stop,
    .mt_play = mt_play,
    .mt_pause = mt_pause,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_TEST_SERVER_REQUESTS);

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
        {EV_ON_OPEN,                ac_on_open,                 0},
        {EV_ON_CLOSE,               ac_on_close,                0},
        {EV_ON_MESSAGE,             ac_on_message,              0},
        {EV_STOPPED,                ac_stopped,                 0},
        {0,0,0}
    };

    states_t states[] = {
        {ST_IDLE,                   st_idle},
        {0, 0}
    };

    /*
     *  The answers are public (and so output) here only so the raw server
     *  can decode them
     */
    event_type_t event_types[] = {
        {EV_ON_OPEN,                0},
        {EV_ON_CLOSE,               0},
        {EV_ON_MESSAGE,             0},
        {EV_STOPPED,                0},
        {EV_MT_COMMAND_ANSWER,      EVF_OUTPUT_EVENT|EVF_PUBLIC_EVENT|EVF_NO_WARN_SUBS},
        {EV_MT_STATS_ANSWER,        EVF_OUTPUT_EVENT|EVF_PUBLIC_EVENT|EVF_NO_WARN_SUBS},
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
        command_table,
        s_user_trace_level,
        0   // gcflag_t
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
PUBLIC int register_c_test_server_requests(void)
{
    return create_gclass(C_TEST_SERVER_REQUESTS);
}
