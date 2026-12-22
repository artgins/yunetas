/***********************************************************************
 *          C_TEST_COOKIE_ORIGIN.C
 *
 *          GClass to test the Origin of the upgrade whose cookie
 *          C_IEVENT_SRV takes as the jwt of an identity card
 *
 *          A browser sends the cookies of a host with every websocket
 *          upgrade to it, whatever page opened the websocket, and
 *          SameSite=Strict says same SITE: a page of a sibling subdomain
 *          sends them too. So a card with no jwt takes its token from the
 *          access_token cookie only when the Origin of the upgrade is
 *          allowed: `allowed_origins` of the gate, or, when that is empty,
 *          the one of the yuno, or, with both empty, the gate's own host
 *          (the host of the Host header, any port).
 *
 *          Each raw client (C_PROT_RAW) plays a browser by hand: it sends
 *          the upgrade of its case, reads the 101, sends a card in a masked
 *          text frame and reads the EV_IDENTITY_CARD_ACK. One case at a
 *          time, so the warnings come in the order of the cases. Three
 *          gates: one with no `allowed_origins` (ws://), one with
 *          ["https://app.example.com", "null"] (ws://), and one with none
 *          on TLS (wss://), where an http:// Origin is not the gate's own.
 *
 *          With TEST_YUNO_ALLOWED_ORIGINS (the twin binary) the yuno has
 *          ["https://yuno.example.com"], and the table is another one.
 *
 *          The authentication of main.c takes the jwt as the user: the
 *          cookie says `tester`, a card with its own jwt says `carduser`.
 *
 *          A card with no token at all has only the address of its peer.
 *          The gate says in `foreign_page` if a page of another web opened
 *          the websocket, and the authentication of main.c refuses that one,
 *          as C_AUTHZ does (its half is tests/c/authz_login).
 *
 *          A wrong result is logged as an error, which the expected-logs
 *          check of main.c does not expect.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>
#include "c_test_cookie_origin.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define RFC_KEY         "dGhlIHNhbXBsZSBub25jZQ=="  // RFC 6455 1.3
#define COOKIE          "theme=dark; access_token=tester; refresh_token=other"
#define REFUSED_COMMENT "Origin not allowed to use the session cookie"
#define GATES           3

/***************************************************************************
 *              Structures
 ***************************************************************************/
typedef struct {
    int gate;               // 0: no allowed_origins, 1: ["https://app.example.com", "null"], 2: none, TLS
    const char *host;
    const char *origin;     // NULL: no Origin header
    const char *origin2;    // a second Origin header
    BOOL cookie;
    const char *jwt;        // the jwt of the card; "": the cookie is the token
    const char *user;       // the user of the session; NULL: the card is refused
    BOOL foreign;           // refused by the authentication: the gate says foreign_page
} origin_case_t;

/***************************************************************************
 *              Prototypes
 ***************************************************************************/

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
int test_cookie_origin_failed = 0;

PRIVATE const origin_case_t origin_cases[] = {
/*   gate host                     origin                           origin2  cookie jwt         user  foreign */
#ifdef TEST_YUNO_ALLOWED_ORIGINS
    /*  The list of the yuno, for a gate with none: it is all there is  */
    {0, "node.example.com:7896",  "https://yuno.example.com",       NULL,   TRUE,  "",         "tester", FALSE},
    {0, "node.example.com:7896",  "https://node.example.com",       NULL,   TRUE,  "",         NULL, FALSE},
    /*  A gate with its list does not read the yuno's  */
    {1, "node.example.com:7899",  "https://app.example.com",        NULL,   TRUE,  "",         "tester", FALSE},
    {1, "node.example.com:7899",  "https://yuno.example.com",       NULL,   TRUE,  "",         NULL, FALSE},
#else
    /*  The SPA on 443 and the gate on another port of its host (gui_agent)  */
    {0, "node.example.com:7896",  "https://node.example.com",       NULL,   TRUE,  "",         "tester", FALSE},
    /*  A dev server, on a connection that is not TLS; a host has no case  */
    {0, "node.example.com:7896",  "http://NODE.example.com:5174",   NULL,   TRUE,  "",         "tester", FALSE},
    {0, "node.example.com:7896",  NULL,                             NULL,   TRUE,  "",         NULL, FALSE},
    {0, "node.example.com:7896",  "null",                           NULL,   TRUE,  "",         NULL, FALSE},
    /*  A sibling subdomain: same site, the browser sends the cookie  */
    {0, "node.example.com:7896",  "https://evil.example.com",       NULL,   TRUE,  "",         NULL, FALSE},
    {0, "node.example.com:7896",  "https://node.example.com.evil.com", NULL, TRUE, "",         NULL, FALSE},
    {0, "node.example.com:7896",  "https://node.example.com",
                                  "https://node.example.com",               TRUE,  "",         NULL, FALSE},
    {0, "node.example.com:7896",  "https://node.example.com:80@evil.example.com", NULL, TRUE, "", NULL, FALSE},
    /*  A card with its jwt is not the cookie's: any Origin  */
    {0, "node.example.com:7896",  "https://evil.example.com",       NULL,   TRUE,  "carduser", "carduser", FALSE},
    /*  A yuno (C_WEBSOCKET client): no cookie, its sockname as the Origin  */
    {0, "127.0.0.1:7896",         "127.0.0.1:40000",                NULL,   FALSE, "carduser", "carduser", FALSE},
    /*  An IPv6 literal; what follows the host must be a port  */
    {0, "[::1]:7896",             "https://[::1]",                  NULL,   TRUE,  "",         "tester", FALSE},
    {0, "[::1]:7896",             "https://[::1]x80",               NULL,   TRUE,  "",         NULL, FALSE},
    /*  allowed_origins: the SPA of another host; the list is all there is  */
    {1, "node.example.com:7899",  "https://app.example.com",        NULL,   TRUE,  "",         "tester", FALSE},
    {1, "node.example.com:7899",  "https://node.example.com",       NULL,   TRUE,  "",         NULL, FALSE},
    {1, "node.example.com:7899",  "https://app.example.com:8443",   NULL,   TRUE,  "",         NULL, FALSE},
    /*  "null" is the Origin of any sandboxed page: refused even when listed  */
    {1, "node.example.com:7899",  "null",                           NULL,   TRUE,  "",         NULL, FALSE},
    /*  On TLS the gate's own host is https:// only  */
    {2, "node.example.com:7900",  "https://node.example.com",       NULL,   TRUE,  "",         "tester", FALSE},
    {2, "node.example.com:7900",  "http://node.example.com:5174",   NULL,   TRUE,  "",         NULL, FALSE},
    /*
     *  No token at all: the card has only the address, 127.0.0.1. A page of
     *  any web can open this websocket from the browser of this machine
     */
    {0, "127.0.0.1:7896",         "https://evil.example.com",       NULL,   FALSE, "",         NULL, TRUE},
    {0, "127.0.0.1:7896",         "null",                           NULL,   FALSE, "",         NULL, TRUE},
    /*  DNS rebinding: the name of the page resolves to 127.0.0.1 now  */
    {0, "evil.example.com:7896",  "http://evil.example.com:7896",   NULL,   FALSE, "",         NULL, TRUE},
    {0, "127.0.0.1.evil.com:7896", "http://127.0.0.1.evil.com",     NULL,   FALSE, "",         NULL, TRUE},
    {0, "localhost.evil.com:7896", "http://localhost.evil.com",     NULL,   FALSE, "",         NULL, TRUE},
    /*  A page of this machine, a yuno (its sockname), a client with none  */
    {0, "localhost:7896",         "http://localhost:5174",          NULL,   FALSE, "",         LOCAL_USER, FALSE},
    {0, "127.0.0.1:7896",         "127.0.0.1:40000",                NULL,   FALSE, "",         LOCAL_USER, FALSE},
    {0, "127.0.0.1:7896",         NULL,                             NULL,   FALSE, "",         LOCAL_USER, FALSE},
    /*  The list is all there is, here too  */
    {1, "127.0.0.1:7899",         "https://app.example.com",        NULL,   FALSE, "",         LOCAL_USER, FALSE},
    {1, "127.0.0.1:7899",         "http://127.0.0.1:5174",          NULL,   FALSE, "",         NULL, TRUE},
#endif
};
#define ORIGIN_CASES ((int)(sizeof(origin_cases)/sizeof(origin_cases[0])))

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
    hgobj timer;
    hgobj gobj_gate[GATES]; // the gates
    hgobj gobj_cli[GATES];  // the clients of each
    BOOL clients_started;
    int current;            // the case being played
    BOOL card_sent;
    gbuffer_t *answer;      // what the client of the current case has read
    int sessions;           // sessions the gates opened
    int sessions_due;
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
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    GBUFFER_DECREF(priv->answer)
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

    priv->gobj_gate[0] = gobj_find_service("gate_default", TRUE);
    priv->gobj_gate[1] = gobj_find_service("gate_list", TRUE);
    priv->gobj_gate[2] = gobj_find_service("gate_tls", TRUE);
    for(int i = 0; i < GATES; i++) {
        gobj_subscribe_event(priv->gobj_gate[i], NULL, 0, gobj);
        gobj_start_tree(priv->gobj_gate[i]);
    }

    set_timeout(priv->timer, 500);  // then the clients connect
    return 0;
}

/***************************************************************************
 *      Framework Method pause
 ***************************************************************************/
PRIVATE int mt_pause(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    clear_timeout(priv->timer);
    return 0;
}




                    /***************************
                     *      Commands
                     ***************************/




                    /***************************
                     *      Local Methods
                     ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void check(hgobj gobj, const char *what, BOOL ok)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!ok) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST FAIL",
            "what",         "%s", what,
            "case",         "%d", priv->current,
            NULL
        );
        test_cookie_origin_failed++;
    }
}

/***************************************************************************
 *  Is `src` one of the gates?
 ***************************************************************************/
PRIVATE BOOL is_gate(hgobj gobj, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    for(int i = 0; i < GATES; i++) {
        if(src == priv->gobj_gate[i]) {
            return TRUE;
        }
    }
    return FALSE;
}

/***************************************************************************
 *  The client of a case connects: the C_TCP under its C_PROT_RAW. The
 *  clients of a gate are numbered from 0, in the order of its cases.
 ***************************************************************************/
PRIVATE void connect_case(hgobj gobj, int n)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    int client = 0;
    for(int i = 0; i < n; i++) {
        if(origin_cases[i].gate == origin_cases[n].gate) {
            client++;
        }
    }
    char name[NAME_MAX];
    snprintf(name, sizeof(name), "case-%d", client);
    hgobj channel = gobj_child_by_name(priv->gobj_cli[origin_cases[n].gate], name);
    hgobj prot = gobj_child_by_name(channel, name);
    gobj_start(gobj_child_by_name(prot, name)); // C_PROT_RAW leaves a client's C_TCP to its host
}

/***************************************************************************
 *  Bytes to the server of the current case
 ***************************************************************************/
PRIVATE int send_bytes(hgobj gobj, hgobj channel, gbuffer_t *gbuf)
{
    return gobj_send_event(
        channel,
        EV_SEND_MESSAGE,
        json_pack("{s:I}", "gbuffer", (json_int_t)(uintptr_t)gbuf),
        gobj
    );
}

/***************************************************************************
 *  The upgrade a browser sends, with the headers of the case
 ***************************************************************************/
PRIVATE int send_upgrade(hgobj gobj, hgobj channel, const origin_case_t *c)
{
    gbuffer_t *gbuf = gbuffer_create(2048, 2048);
    gbuffer_printf(gbuf,
        "GET / HTTP/1.1\r\n"
        "Host: %s\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Key: " RFC_KEY "\r\n"
        "Sec-WebSocket-Version: 13\r\n",
        c->host
    );
    if(c->origin) {
        gbuffer_printf(gbuf, "Origin: %s\r\n", c->origin);
    }
    if(c->origin2) {
        gbuffer_printf(gbuf, "Origin: %s\r\n", c->origin2);
    }
    if(c->cookie) {
        gbuffer_printf(gbuf, "Cookie: " COOKIE "\r\n");
    }
    gbuffer_printf(gbuf, "\r\n");
    return send_bytes(gobj, channel, gbuf);
}

/***************************************************************************
 *  The identity card of the case, in a masked text frame (a key of zeros
 *  leaves the payload as it is)
 ***************************************************************************/
PRIVATE int send_card(hgobj gobj, hgobj channel, const origin_case_t *c)
{
    json_t *kw = json_pack("{s:s}", "jwt", c->jwt);
    msg_iev_push_stack(gobj, kw, IEVENT_STACK_ID,
        json_pack("{s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s}",
            "dst_yuno", "",
            "dst_role", gobj_yuno_role(),
            "dst_service", "tester",
            "src_yuno", "",
            "src_role", "browser",
            "src_service", "spa",
            "user", "",
            "host", ""
        )
    );
    msg_iev_set_msg_type(gobj, kw, "__identity__");
    gbuffer_t *gbuf_card = iev_create_to_gbuffer(gobj, EV_IDENTITY_CARD, kw);
    if(!gbuf_card) {
        // Error already logged
        return -1;
    }
    size_t len = gbuffer_leftbytes(gbuf_card);
    gbuffer_t *gbuf = gbuffer_create(len + 8, len + 8);
    gbuffer_append_char(gbuf, (char)0x81);
    gbuffer_append_char(gbuf, (char)(0x80 | 126));
    gbuffer_append_char(gbuf, (char)((len >> 8) & 0xFF));
    gbuffer_append_char(gbuf, (char)(len & 0xFF));
    gbuffer_append(gbuf, "\0\0\0\0", 4);
    gbuffer_append_gbuf(gbuf, gbuf_card);
    GBUFFER_DECREF(gbuf_card)
    return send_bytes(gobj, channel, gbuf);
}

/***************************************************************************
 *  The ack of the card, when the frame that follows the 101 is whole:
 *  the kw of the inter-event (owned), else NULL
 ***************************************************************************/
PRIVATE json_t *read_ack(hgobj gobj, gobj_event_t *iev_event)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char *p = gbuffer_cur_rd_pointer(priv->answer);
    size_t len = gbuffer_leftbytes(priv->answer);
    char *head_end = memmem(p, len, "\r\n\r\n", 4);
    if(!head_end) {
        return NULL;
    }
    unsigned char *frame = (unsigned char *)head_end + 4;
    size_t frame_len = len - (size_t)((char *)frame - p);
    if(frame_len < 4) {
        return NULL;
    }
    size_t payload_len = frame[1] & 0x7F;
    size_t header_len = 2;
    if(payload_len == 126) {
        payload_len = ((size_t)frame[2] << 8) | frame[3];
        header_len = 4;
    }
    if(frame_len < header_len + payload_len) {
        return NULL;
    }
    gbuffer_t *gbuf = gbuffer_create(payload_len, payload_len);
    gbuffer_append(gbuf, frame + header_len, payload_len);
    return iev_create_from_gbuffer(gobj, iev_event, gbuf, 0);
}

/***************************************************************************
 *  The ack of the current case says what the case expects
 ***************************************************************************/
PRIVATE void check_ack(hgobj gobj, gobj_event_t iev_event, json_t *iev_kw)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    const origin_case_t *c = &origin_cases[priv->current];

    check(gobj, "the answer is EV_IDENTITY_CARD_ACK", iev_event == EV_IDENTITY_CARD_ACK);
    json_int_t result = kw_get_int(gobj, iev_kw, "result", -2, 0);
    if(c->user) {
        check(gobj, "the card of an allowed Origin opens a session", result == 0);
        check(gobj, "the user of the session is the one of the token due",
            strcmp(kw_get_str(gobj, iev_kw, "username", "", 0), c->user) == 0);
        priv->sessions_due++;
    } else {
        check(gobj, "the card of an Origin not allowed is refused", result == -1);
        check(gobj, "the negative ack says why",
            strcmp(kw_get_str(gobj, iev_kw, "comment", "", 0),
                c->foreign? FOREIGN_COMMENT : REFUSED_COMMENT) == 0);
    }
    check(gobj, "a session per card accepted, none for a refused one",
        priv->sessions == priv->sessions_due);
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  The gates listen: the first client connects. Later: a case never ended.
 ***************************************************************************/
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->clients_started) {
        priv->clients_started = TRUE;
        priv->gobj_cli[0] = gobj_find_service("cli_default", TRUE);
        priv->gobj_cli[1] = gobj_find_service("cli_list", TRUE);
        priv->gobj_cli[2] = gobj_find_service("cli_tls", TRUE);
        for(int i = 0; i < GATES; i++) {
            gobj_subscribe_event(priv->gobj_cli[i], NULL, 0, gobj);
            gobj_start_tree(priv->gobj_cli[i]);
        }
        connect_case(gobj, priv->current);
        set_timeout(priv->timer, 10*1000);
    } else {
        check(gobj, "every case is answered", FALSE);
        set_yuno_must_die();
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  A client connected: its upgrade. A gate: a session opened.
 ***************************************************************************/
PRIVATE int ac_on_open(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(is_gate(gobj, src)) {
        priv->sessions++;
    } else {
        hgobj channel = (hgobj)(uintptr_t)kw_get_int(
            gobj, kw, "__temp__`channel_gobj", 0, KW_REQUIRED
        );
        send_upgrade(gobj, channel, &origin_cases[priv->current]);
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  A client reads: the 101, then the ack of its card. The next case then.
 ***************************************************************************/
PRIVATE int ac_on_message(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gbuffer_t *gbuf = (gbuffer_t *)(uintptr_t)kw_get_int(gobj, kw, "gbuffer", 0, 0);
    if(!gbuf || is_gate(gobj, src)) {
        check(gobj, "no browser sends a frame in its session", FALSE);
        KW_DECREF(kw)
        return 0;
    }
    hgobj channel = (hgobj)(uintptr_t)kw_get_int(
        gobj, kw, "__temp__`channel_gobj", 0, KW_REQUIRED
    );

    if(!priv->answer) {
        priv->answer = gbuffer_create(8*1024, 8*1024);
    }
    gbuffer_append_gbuf(priv->answer, gbuf);

    char *p = gbuffer_cur_rd_pointer(priv->answer);
    size_t len = gbuffer_leftbytes(priv->answer);
    if(!priv->card_sent && memmem(p, len, "\r\n\r\n", 4)) {
        check(gobj, "the upgrade is answered 101",
            memmem(p, len, "101 Switching Protocols", 23) != NULL);
        priv->card_sent = TRUE;
        send_card(gobj, channel, &origin_cases[priv->current]);
    }

    gobj_event_t iev_event = 0;
    json_t *iev_kw = priv->card_sent? read_ack(gobj, &iev_event) : NULL;
    if(iev_kw) {
        check_ack(gobj, iev_event, iev_kw);
        KW_DECREF(iev_kw)

        GBUFFER_DECREF(priv->answer)
        priv->card_sent = FALSE;
        priv->current++;
        if(priv->current < ORIGIN_CASES) {
            connect_case(gobj, priv->current);
        } else {
            check(gobj, "the table of cases has the cards main.c expects",
                priv->sessions_due == ACCEPTED_CARDS &&
                ORIGIN_CASES == ACCEPTED_CARDS + REFUSED_CARDS + FOREIGN_CARDS);
            clear_timeout(priv->timer);
            set_yuno_must_die();
        }
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  A gate closed the channel of a refused card, at its timeout_idgot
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
    .mt_destroy = mt_destroy,
    .mt_start = mt_start,
    .mt_stop = mt_stop,
    .mt_play = mt_play,
    .mt_pause = mt_pause,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_TEST_COOKIE_ORIGIN);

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
        {EV_ON_MESSAGE,             ac_on_message,              0},
        {EV_ON_CLOSE,               ac_on_close,                0},
        {EV_TIMEOUT,                ac_timeout,                 0},
        {EV_STOPPED,                ac_stopped,                 0},
        {0,0,0}
    };

    states_t states[] = {
        {ST_IDLE,                   st_idle},
        {0, 0}
    };

    event_type_t event_types[] = {
        {EV_ON_OPEN,                0},
        {EV_ON_MESSAGE,             0},
        {EV_ON_CLOSE,               0},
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
PUBLIC int register_c_test_cookie_origin(void)
{
    return create_gclass(C_TEST_COOKIE_ORIGIN);
}
