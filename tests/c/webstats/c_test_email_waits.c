/***********************************************************************
 *          c_test_email_waits.c
 *
 *          GClass to test the reports of C_WEBSTATS when the emailsender
 *          does not take them
 *
 *          Up to 7.42.4 webstats did not look at the answer: a report built
 *          with the link of the emailsender down was not sent.
 *
 *          The `emailsender` of the yuno is a real C_IEVENT_CLI. Its server
 *          is raw: a websocket gate with no C_IEVENT_SRV. The access log has
 *          DAYS days, and the day n has n requests, so the subject of a mail
 *          says which one it is.
 *
 *              1. The link is down. The reports of the days 1 and 2 wait
 *              2. The report of the day 3 looks up its client in a registry
 *                 that never answers: webstats is in ST_LOOKING_UP, where it
 *                 has a client of its own with the same events as the link
 *              3. The server refuses the first identity card: the reports go
 *                 on waiting (EV_ON_OPEN_ERROR, EV_ON_ID_NAK)
 *              4. The session opens: the mails of the days 1 and 2 arrive, in
 *                 order, with webstats still in ST_LOOKING_UP. The lookup
 *                 ends by its timeout, and the mail of the day 3 arrives
 *              5. The server drops the session. The reports of the days 4 to
 *                 14 wait: MAX_MAILS_WAITING+1, so the one of the day 4 is
 *                 lost, and it is said. webstats is paused with the other ten
 *                 waiting: a WARNING says it
 *              6. The session opens again: no other mail arrives
 *
 *          A wrong result is logged as an error, which the expected-logs
 *          check of main_email_waits.c does not expect.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <sys/socket.h>
#include <arpa/inet.h>

#include <c_webstats.h>
#include "c_test_email_waits.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define WAIT_MS     500     // for a mail that must not arrive

/***************************************************************************
 *              Structures
 ***************************************************************************/

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE void check(hgobj gobj, const char *what, BOOL ok);
PRIVATE int write_access_log(hgobj gobj);
PRIVATE int open_silent_registry(hgobj gobj);
PRIVATE void ask_report(hgobj gobj);

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
int test_email_waits_failed = 0;

GOBJ_DEFINE_EVENT(EV_NEXT_REPORT);
GOBJ_DEFINE_EVENT(EV_PAUSE_WEBSTATS);

/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type------------name----------------flag----------------default-----description--*/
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
    hgobj gobj_webstats;
    hgobj gobj_emailsender; // the C_IEVENT_CLI
    hgobj timer;
    int fd_registry;        // it listens, and never accepts
    int day;                // of the last report asked
    int cards;              // identity cards of the client
    hgobj channel_waiting;  // with a card not answered yet
    int open_errors;        // as the client publishes them
    int naks;               // cards refused, as the client publishes them
    int sessions;
    BOOL paused;            // webstats
    int emails;             // that the server received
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

    priv->timer = gobj_create_pure_child(gobj_name(gobj), C_TIMER0, 0, gobj);
}

/***************************************************************************
 *      Framework Method start
 ***************************************************************************/
PRIVATE int mt_start(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_start(priv->timer);
    return 0;
}

/***************************************************************************
 *      Framework Method stop
 ***************************************************************************/
PRIVATE int mt_stop(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_stop(priv->timer);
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

    write_access_log(gobj);
    priv->fd_registry = open_silent_registry(gobj);

    priv->gobj_webstats = gobj_find_service("webstats", TRUE);
    gobj_subscribe_event(priv->gobj_webstats, EV_REPORT_READY, 0, gobj);
    gobj_play(priv->gobj_webstats);

    priv->gobj_emailsender = gobj_find_service("emailsender", TRUE);
    gobj_subscribe_event(priv->gobj_emailsender, NULL, 0, gobj);

    ask_report(gobj);
    return 0;
}

/***************************************************************************
 *      Framework Method pause
 ***************************************************************************/
PRIVATE int mt_pause(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    clear_timeout0(priv->timer);
    return 0;
}




                    /***************************
                     *      Commands
                     ***************************/




                    /***************************
                     *      Local Methods
                     ***************************/




/***************************************************************************
 *  The access log: n requests of the day n, of one client
 ***************************************************************************/
PRIVATE int write_access_log(hgobj gobj)
{
    char path[PATH_MAX];
    if(!build_path(path, sizeof(path), BASE, "logs", "access.log", NULL)) {
        // Error already logged
        return -1;
    }
    FILE *file = fopen(path, "w");
    if(!file) {
        check(gobj, strerror(errno), FALSE);
        return -1;
    }
    for(int day=1; day<=DAYS; day++) {
        for(int i=0; i<day; i++) {
            fprintf(file,
                "203.0.113.1 - - [%02d/Sep/2026:10:00:%02d +0200] \"GET / HTTP/1.1\" 200 123 \"-\" \"Mozilla/5.0\"\n",
                day, i
            );
        }
    }
    fclose(file);
    return 0;
}

/***************************************************************************
 *  A registry that never answers: a client connects, and nobody accepts it
 ***************************************************************************/
PRIVATE int open_silent_registry(hgobj gobj)
{
    int fd = socket(AF_INET, SOCK_STREAM|SOCK_CLOEXEC, 0);
    int on = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_port = htons(RDAP_PORT),
        .sin_addr.s_addr = htonl(INADDR_LOOPBACK)
    };
    if(bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0 || listen(fd, 4) < 0) {
        check(gobj, strerror(errno), FALSE);
    }
    return fd;
}

/***************************************************************************
 *  The report of the next day, with its mail
 ***************************************************************************/
PRIVATE void ask_report(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->day++;
    json_t *jn_resp = gobj_command(
        priv->gobj_webstats,
        "report-day",
        json_pack("{s:o, s:b}",
            "report_date", json_sprintf("2026-09-%02d", priv->day),
            "send", 1
        ),
        gobj
    );
    check(gobj, "the result of report-day",
        kw_get_int(gobj, jn_resp, "result", -1, KW_REQUIRED) == 0
    );
    JSON_DECREF(jn_resp)
}

/***************************************************************************
 *  The answer to an identity card: with result 0 the session opens
 ***************************************************************************/
PRIVATE int answer_card(hgobj gobj, hgobj channel, int result)
{
    json_t *kw = json_pack("{s:i, s:s}", "result", result, "comment", result<0? "not today" : "");
    json_t *jn_routing = json_pack("{s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s}",
        "dst_yuno", "",
        "dst_role", gobj_yuno_role(),
        "dst_service", "emailsender",
        "src_yuno", "",
        "src_role", "raw_server",
        "src_service", "raw",
        "user", "",
        "host", ""
    );
    msg_iev_push_stack(0, kw, IEVENT_STACK_ID, jn_routing);
    msg_iev_set_msg_type(0, kw, "__answer__");

    gbuffer_t *gbuf = iev_create_to_gbuffer(gobj, EV_IDENTITY_CARD_ACK, kw);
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
 *  A mail arrived to the server: the report of the day
 ***************************************************************************/
PRIVATE void check_email(hgobj gobj, json_t *kw_email, int day)
{
    char text[NAME_MAX];
    snprintf(text, sizeof(text), " 2026-09-%02d: %d requests, 0 errors", day, day);
    check(gobj, "the subject",
        strstr(kw_get_str(gobj, kw_email, "subject", "", KW_REQUIRED), text) != NULL
    );
    check(gobj, "the destination",
        strcmp(kw_get_str(gobj, kw_email, "to", "", KW_REQUIRED), "ops@example.com") == 0
    );
    check(gobj, "the body is html", kw_get_bool(gobj, kw_email, "is_html", 0, KW_REQUIRED));
    snprintf(text, sizeof(text), "report_date=2026-09-%02d", day);
    check(gobj, "the body",
        strstr(kw_get_str(gobj, kw_email, "body", "", KW_REQUIRED), text) != NULL
    );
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
        test_email_waits_failed++;
    }
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  webstats publishes it from inside the run: the next one is asked later
 ***************************************************************************/
PRIVATE int ac_report_ready(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->day == DAYS) {
        gobj_post_event(gobj, EV_PAUSE_WEBSTATS, 0, gobj);
    } else if(priv->day != 3) {
        gobj_post_event(gobj, EV_NEXT_REPORT, 0, gobj);
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The days 1 and 2 before the link, the 3 with a lookup, and the others
 *  after the server drops the link
 ***************************************************************************/
PRIVATE int ac_next_report(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_write_bool_attr(priv->gobj_webstats, "whois_enabled", priv->day == 2);
    ask_report(gobj);
    if(priv->day == 3) {
        set_timeout0(priv->timer, 50);
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Ten reports wait. Then the server lets the session open
 ***************************************************************************/
PRIVATE int ac_pause_webstats(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->paused = TRUE;
    gobj_pause(priv->gobj_webstats);
    if(priv->channel_waiting) {
        answer_card(gobj, priv->channel_waiting, 0);
        priv->channel_waiting = NULL;
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The second session: a mail sent twice would arrive now
 ***************************************************************************/
PRIVATE int ac_on_open(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(src == priv->gobj_emailsender) {
        if(++priv->sessions == 2) {
            set_timeout0(priv->timer, WAIT_MS);
        }
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  A connection with no session: the card refused
 ***************************************************************************/
PRIVATE int ac_on_open_error(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->open_errors++;
    check(gobj, "no email with a link that did not open", priv->emails == 0);

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The first identity card, refused
 ***************************************************************************/
PRIVATE int ac_on_id_nak(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->naks++;
    check(gobj, "no email before the session", priv->emails == 0);

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The server dropped the first session: too many reports
 ***************************************************************************/
PRIVATE int ac_on_close(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(src == priv->gobj_emailsender && priv->sessions == 1) {
        gobj_post_event(gobj, EV_NEXT_REPORT, 0, gobj);
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The link starts once webstats waits for the registry, and the end
 ***************************************************************************/
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->cards == 0) {
        if(gobj_in_this_state(priv->gobj_webstats, ST_LOOKING_UP)) {
            gobj_start_tree(priv->gobj_input_side);
            gobj_start_tree(priv->gobj_emailsender);
        } else {
            set_timeout0(priv->timer, 50);
        }

    } else {
        check(gobj, "a connection with no session, refused",
            priv->open_errors == 1 && priv->naks == 1
        );
        check(gobj, "three mails, no one twice", priv->emails == 3);
        set_yuno_must_die();
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  A frame of the client to the raw server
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
    if(iev_event == EV_IDENTITY_CARD && channel) {
        switch(++priv->cards) {
            case 1:
                answer_card(gobj, channel, -1);
                break;
            case 2:
                answer_card(gobj, channel, 0);
                break;
            default:
                if(priv->paused) {
                    answer_card(gobj, channel, 0);
                } else {
                    priv->channel_waiting = channel;
                }
                break;
        }

    } else if(iev_event == EV_SEND_EMAIL) {
        gobj_send_event(gobj, EV_SEND_EMAIL, iev_kw, channel);
        iev_kw = NULL;

    } else {
        check(gobj, "a frame that is not a card nor an email", FALSE);
    }

    KW_DECREF(iev_kw)
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  An email arrived to the server, from its channel
 ***************************************************************************/
PRIVATE int ac_send_email(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    switch(++priv->emails) {
        case 1:
            check_email(gobj, kw, 1);
            break;
        case 2:
            check_email(gobj, kw, 2);
            check(gobj, "the mails that waited, sent with a lookup going",
                gobj_in_this_state(priv->gobj_webstats, ST_LOOKING_UP)
            );
            close(priv->fd_registry);
            break;
        case 3:
            check_email(gobj, kw, 3);
            gobj_send_event(src, EV_DROP, 0, gobj);
            break;
        default:
            check(gobj, "an email too many", FALSE);
            break;
    }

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
GOBJ_DEFINE_GCLASS(C_TEST_EMAIL_WAITS);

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
        {EV_REPORT_READY,           ac_report_ready,            0},
        {EV_NEXT_REPORT,            ac_next_report,             0},
        {EV_PAUSE_WEBSTATS,         ac_pause_webstats,          0},
        {EV_ON_OPEN,                ac_on_open,                 0},
        {EV_ON_CLOSE,               ac_on_close,                0},
        {EV_ON_OPEN_ERROR,          ac_on_open_error,           0},
        {EV_ON_ID_NAK,              ac_on_id_nak,               0},
        {EV_ON_MESSAGE,             ac_on_message,              0},
        {EV_SEND_EMAIL,             ac_send_email,              0},
        {EV_TIMEOUT,                ac_timeout,                 0},
        {EV_STOPPED,                ac_stopped,                 0},
        {0,0,0}
    };

    states_t states[] = {
        {ST_IDLE,                   st_idle},
        {0, 0}
    };

    event_type_t event_types[] = {
        {EV_REPORT_READY,           0},
        {EV_NEXT_REPORT,            0},
        {EV_PAUSE_WEBSTATS,         0},
        {EV_ON_OPEN,                0},
        {EV_ON_CLOSE,               0},
        {EV_ON_OPEN_ERROR,          0},
        {EV_ON_ID_NAK,              0},
        {EV_ON_MESSAGE,             0},
        {EV_SEND_EMAIL,             EVF_PUBLIC_EVENT},
        {EV_TIMEOUT,                0},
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
PUBLIC int register_c_test_email_waits(void)
{
    return create_gclass(C_TEST_EMAIL_WAITS);
}
