/****************************************************************************
 *          C_CLOSED_INSIDE.C
 *
 *          Driver of the test of a connection that is closed INSIDE what its
 *          own gobj writes or publishes. A transport whose write fails closes
 *          inside the EV_TX_DATA, and who is told of an open or of a message
 *          can close the connection right there. What the gobj did next was
 *          of a connection that is gone.
 *
 *          No socket. Each protocol gobj stands on a C_FAKE_BOTTOM whose sink
 *          is this driver. The driver plays the peer, and closes the
 *          connection inside the write or the event it is armed for
 *          (`close_at`). Each case compares what was written and published,
 *          in order.
 *
 *          C_WEBSOCKET (a server):
 *              1. an empty Close and a text in the same read: the text is
 *                 not delivered;
 *              2. an empty ping and a text: the pong closes, the text is not
 *                 delivered.
 *          C_PROT_HTTP_SR:
 *              3. its EV_ON_OPEN closes: no timer is left running;
 *              4. the 431 of a head too long closes: no timer either.
 *          C_IEVENT_SRV and C_IEVENT_CLI, one the peer of the other:
 *              5. the ACK of a good card closes: no EV_ON_OPEN;
 *              6. the ACK of a refused card closes: the card of the next
 *                 connection of the channel is taken;
 *              7. the EV_ON_OPEN of the client closes: no subscription is
 *                 sent;
 *              8. the first of two subscriptions closes: the second is not
 *                 sent.
 *          C_AUTH_BFF, its outbound to the IdP on a fake bottom too:
 *              9. the answer of a login closes the browser's connection: it
 *                 is written inside the C_TASK of the login, which is
 *                 stopped there and destroyed later. The next browser logs
 *                 in.
 *          C_PROT_MBUS_M (with its module):
 *             10. its EV_ON_OPEN closes: no cycle starts;
 *             11. the reading of a slave closes: the next one is not asked;
 *             12. a search asked for in its EV_ON_OPEN starts at once: no
 *                 cycle over it.
 *          C_PROT_MODBUS_M (with its module):
 *             13. its EV_ON_OPEN closes: no timer is left running;
 *             14. the answer of a request closes: neither;
 *             15. the message of a cycle closes: neither.
 *
 *          A timer left running says it later: "Event NOT DEFINED in state"
 *          (EV_TIMEOUT in ST_DISCONNECTED). So the driver waits for them
 *          before the end, and no error is expected.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <ctype.h>
#include <yunetas.h>
#include <c_auth_bff.h>
#ifdef CONFIG_MODULE_MBUS
#include <c_prot_mbus_m.h>
#include <mbus_telegram.h>
#endif
#ifdef CONFIG_MODULE_MODBUS
#include <c_prot_modbus_m.h>
#endif
#include "c_fake_bottom.h"
#include "c_closed_inside.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
/*
 *  A C_TIMER is seen with the period of the yuno, 1 s
 */
#define WAIT_POLL_MS    2300    // the first poll of C_PROT_MODBUS_M is 1 s after its open
#define WAIT_TIMERS_MS  2300    // the longest timer that a case could leave is 1 s

#define WS_UPGRADE \
    "GET / HTTP/1.1\r\n" \
    "Host: 127.0.0.1\r\n" \
    "Upgrade: websocket\r\n" \
    "Connection: Upgrade\r\n" \
    "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n" \
    "Sec-WebSocket-Version: 13\r\n" \
    "\r\n"

#define LOGIN_BODY      "{\"username\": \"u\", \"password\": \"p\"}"
#define IDP_BODY        "{\"error\": \"invalid_grant\"}"

/***************************************************************************
 *              Prototypes
 ***************************************************************************/

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type----------name-----------flag----default-----description---------*/
SDATA (DTP_POINTER,   "user_data",   0,      0,          "user data"),
SDATA (DTP_POINTER,   "subscriber",  0,      0,          "subscriber of output-events"),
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
    hgobj ws;
    hgobj http1;
    hgobj http2;
    hgobj srv;
    hgobj cli;
    hgobj bff;
    hgobj browser;          // the C_PROT_HTTP_SR of the bff
    hgobj idp;              // the outbound of the bff
    hgobj mbus;
    hgobj modbus1;
    hgobj modbus2;
    hgobj modbus3;

    int phase;
    const char *close_at;   // close inside the write, or the event, that begins so
    BOOL search_at_open;    // case 12: ask for an operation in the EV_ON_OPEN of mbus
    gbuffer_t *gbuf_wire;   // the last frame of an inter-event gate, for its peer
    json_t *got;            // what the gobjs wrote and published, in order
} PRIVATE_DATA;




                    /******************************
                     *      Framework Methods
                     ******************************/




/***************************************************************************
 *  A gobj on a fake bottom
 ***************************************************************************/
PRIVATE hgobj create_on_fake(hgobj gobj, const char *name, gclass_name_t gclass, json_t *kw, hgobj parent)
{
    hgobj prot = gobj_create_pure_child(name, gclass, kw, parent);
    gobj_set_bottom_gobj(
        prot,
        gobj_create_pure_child(
            name,
            C_FAKE_BOTTOM,
            json_pack("{s:I}", "sink", (json_int_t)(uintptr_t)gobj),
            prot
        )
    );
    return prot;
}

/***************************************************************************
 *      Framework Method create
 ***************************************************************************/
PRIVATE void mt_create(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->timer = gobj_create_pure_child(gobj_name(gobj), C_TIMER, 0, gobj);
    priv->got = json_array();

    priv->ws = create_on_fake(gobj, "ws", C_WEBSOCKET, json_pack("{s:b}", "iamServer", 1), gobj);

    priv->http1 = create_on_fake(gobj, "http1", C_PROT_HTTP_SR,
        json_pack("{s:i}", "timeout_request", 100), gobj);
    priv->http2 = create_on_fake(gobj, "http2", C_PROT_HTTP_SR,
        json_pack("{s:i, s:i}", "max_header_size", 100, "timeout_linger", 100), gobj);

    priv->srv = create_on_fake(gobj, "srv", C_IEVENT_SRV, 0, gobj);
    priv->cli = create_on_fake(gobj, "cli", C_IEVENT_CLI,
        json_pack("{s:s, s:s, s:s}",
            "remote_yuno_role", gobj_yuno_role(),
            "remote_yuno_service", gobj_name(gobj),
            "jwt", "good"
        ),
        gobj
    );
    gobj_subscribe_event(priv->cli, EV_TREEDB_NODE_CREATED, 0, gobj);
    gobj_subscribe_event(priv->cli, EV_TREEDB_NODE_UPDATED, 0, gobj);

    priv->bff = gobj_create_pure_child("bff", C_AUTH_BFF,
        json_pack("{s:s, s:s, s:s, s:s}",
            "token_endpoint", "http://127.0.0.1:1/token",
            "end_session_endpoint", "http://127.0.0.1:1/logout",
            "client_id", "test",
            "allowed_origin", "http://localhost"
        ),
        gobj
    );
    priv->browser = create_on_fake(gobj, "browser", C_PROT_HTTP_SR, 0, priv->bff);
    gobj_set_bottom_gobj(priv->bff, priv->browser);

    /*
     *  The outbound of the bff is its own child, on a C_TCP
     */
    json_t *children = gobj_match_children(priv->bff,
        json_pack("{s:s}", "__gclass_name__", C_PROT_HTTP_CL)
    );
    priv->idp = (hgobj)(uintptr_t)json_integer_value(json_array_get(children, 0));
    gobj_free_iter(children);
    hgobj tcp = gobj_set_bottom_gobj(priv->idp, NULL);
    gobj_destroy(tcp);
    gobj_set_bottom_gobj(
        priv->idp,
        gobj_create_pure_child(
            "idp",
            C_FAKE_BOTTOM,
            json_pack("{s:I}", "sink", (json_int_t)(uintptr_t)gobj),
            priv->idp
        )
    );

#ifdef CONFIG_MODULE_MBUS
    priv->mbus = create_on_fake(gobj, "mbus", C_PROT_MBUS_M,
        json_pack("{s:[{s:i}, {s:i}]}",
            "slaves",
                "address", 1,
                "address", 2
        ),
        gobj
    );
#endif

#ifdef CONFIG_MODULE_MODBUS
    const char *names[] = {"modbus1", "modbus2", "modbus3"};
    hgobj *gobjs[] = {&priv->modbus1, &priv->modbus2, &priv->modbus3};
    for(size_t i=0; i<ARRAY_SIZE(names); i++) {
        *gobjs[i] = create_on_fake(gobj, names[i], C_PROT_MODBUS_M,
            json_pack("{s:s, s:i, s:[{s:i, s:[{s:s, s:i, s:i}], s:[{s:s, s:s, s:i, s:s}]}]}",
                "modbus_protocol", "TCP",
                "timeout_polling", 100,
                "slaves",
                    "id", 1,
                    "mapping",
                        "type", "holding_register",
                        "address", 0,
                        "size", 1,
                    "conversion",
                        "id", "a",
                        "type", "holding_register",
                        "address", 0,
                        "format", "uint16"
            ),
            gobj
        );
    }
#endif
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    GBUFFER_DECREF(priv->gbuf_wire)
    JSON_DECREF(priv->got)
}

/***************************************************************************
 *      Framework Method start
 ***************************************************************************/
PRIVATE int mt_start(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    hgobj gobjs[] = {
        priv->timer, priv->ws, priv->http1, priv->http2, priv->srv, priv->cli, priv->bff, priv->browser,
        priv->mbus, priv->modbus1, priv->modbus2, priv->modbus3
    };
    for(size_t i=0; i<ARRAY_SIZE(gobjs); i++) {
        if(gobjs[i]) {
            gobj_start(gobjs[i]);
        }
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
    hgobj gobjs[] = {
        priv->timer, priv->ws, priv->http1, priv->http2, priv->srv, priv->cli, priv->bff, priv->browser,
        priv->mbus, priv->modbus1, priv->modbus2, priv->modbus3
    };
    for(size_t i=0; i<ARRAY_SIZE(gobjs); i++) {
        if(gobjs[i]) {
            gobj_stop_tree(gobjs[i]);
        }
    }

    return 0;
}

/***************************************************************************
 *      Framework Method play
 ***************************************************************************/
PRIVATE int mt_play(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    set_timeout(priv->timer, 100);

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
                     *      Local Methods
                     ***************************/




/***************************************************************************
 *  The connection opens or ends, said by the bottom
 ***************************************************************************/
PRIVATE void open_connection(hgobj prot)
{
    BOOL gate = gobj_gclass_name(prot) == C_IEVENT_SRV || gobj_gclass_name(prot) == C_IEVENT_CLI;
    gobj_write_bool_attr(gobj_bottom_gobj(prot), "connected", TRUE);
    gobj_send_event(prot, gate? EV_ON_OPEN : EV_CONNECTED, json_object(), gobj_bottom_gobj(prot));
}

PRIVATE void close_connection(hgobj prot)
{
    BOOL gate = gobj_gclass_name(prot) == C_IEVENT_SRV || gobj_gclass_name(prot) == C_IEVENT_CLI;
    gobj_write_bool_attr(gobj_bottom_gobj(prot), "connected", FALSE);
    gobj_send_event(prot, gate? EV_ON_CLOSE : EV_DISCONNECTED, json_object(), gobj_bottom_gobj(prot));
}

/***************************************************************************
 *  Note what a gobj did, and close its connection here if it is what
 *  `close_at` waits for
 ***************************************************************************/
PRIVATE void note(hgobj gobj, hgobj prot, const char *what)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char line[128];
    snprintf(line, sizeof(line), "%s %s", gobj_name(prot), what);
    json_array_append_new(priv->got, json_string(line));
    if(priv->close_at && strncmp(line, priv->close_at, strlen(priv->close_at))==0) {
        priv->close_at = NULL;
        close_connection(prot);
    }
}

/***************************************************************************
 *  Write the peer's bytes into a protocol
 ***************************************************************************/
PRIVATE void peer_sends(hgobj prot, const void *bf, size_t len)
{
    gbuffer_t *gbuf = gbuffer_create(len, len);
    gbuffer_append(gbuf, (void *)bf, len);
    gobj_send_event(
        prot,
        EV_RX_DATA,
        json_pack("{s:I}", "gbuffer", (json_int_t)(uintptr_t)gbuf),    // the kw owns it
        gobj_bottom_gobj(prot)
    );
}

/***************************************************************************
 *  The last frame written by a gate goes to its peer
 ***************************************************************************/
PRIVATE void deliver_frame(hgobj gobj, hgobj peer)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gbuffer_t *gbuf = priv->gbuf_wire;
    priv->gbuf_wire = NULL;
    if(!gbuf) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST: no frame to deliver",
            "peer",         "%s", gobj_name(peer),
            NULL
        );
        return;
    }
    gobj_send_event(
        peer,
        EV_ON_MESSAGE,
        json_pack("{s:I}", "gbuffer", (json_int_t)(uintptr_t)gbuf),    // the kw owns it
        gobj_bottom_gobj(peer)
    );
}

/***************************************************************************
 *  Compare what was got with the lines expected, and forget it
 ***************************************************************************/
PRIVATE void expect(hgobj gobj, const char *step, const char **lines)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *expected = json_array();
    for(int i=0; lines[i]; i++) {
        json_array_append_new(expected, json_string(lines[i]));
    }
    if(!json_equal(priv->got, expected)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST: not what was expected",
            "step",         "%s", step,
            "got",          "%j", priv->got,
            "expected",     "%j", expected,
            NULL
        );
    }
    if(priv->close_at) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST: what had to close did not come",
            "step",         "%s", step,
            "close_at",     "%s", priv->close_at,
            NULL
        );
        priv->close_at = NULL;
    }
    JSON_DECREF(expected)
    json_array_clear(priv->got);
}

/***************************************************************************
 *  1, 2: a frame with no payload that closes
 ***************************************************************************/
PRIVATE void run_websocket(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    static const uint8_t close_and_text[] = {   // masked with a key of zeros
        0x88, 0x80, 0, 0, 0, 0,
        0x81, 0x82, 0, 0, 0, 0, 'h', 'i'
    };
    static const uint8_t ping_and_text[] = {
        0x89, 0x80, 0, 0, 0, 0,
        0x81, 0x82, 0, 0, 0, 0, 'h', 'i'
    };

    open_connection(priv->ws);
    peer_sends(priv->ws, WS_UPGRADE, strlen(WS_UPGRADE));
    peer_sends(priv->ws, close_and_text, sizeof(close_and_text));
    close_connection(priv->ws);
    expect(gobj, "1. an empty Close and a text", (const char *[]){
        "ws > HTTP/1.1 101 Switching Protocols",
        "ws EV_ON_OPEN",
        "ws > 88 02",
        "ws EV_ON_CLOSE",
        0
    });

    open_connection(priv->ws);
    peer_sends(priv->ws, WS_UPGRADE, strlen(WS_UPGRADE));
    priv->close_at = "ws > 8A";
    peer_sends(priv->ws, ping_and_text, sizeof(ping_and_text));
    expect(gobj, "2. an empty ping whose pong closes, and a text", (const char *[]){
        "ws > HTTP/1.1 101 Switching Protocols",
        "ws EV_ON_OPEN",
        "ws > 8A 00",
        "ws EV_ON_CLOSE",
        0
    });
}

/***************************************************************************
 *  3, 4: the timers of a server of HTTP. Each on its gobj: they are its one
 *  timer
 ***************************************************************************/
PRIVATE void run_http(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->close_at = "http1 EV_ON_OPEN";
    open_connection(priv->http1);
    expect(gobj, "3. the open closes", (const char *[]){
        "http1 EV_ON_OPEN",
        "http1 EV_ON_CLOSE",
        0
    });

    char request[256];
    snprintf(request, sizeof(request), "GET / HTTP/1.1\r\nX-Long: %0150d\r\n\r\n", 0);
    open_connection(priv->http2);
    priv->close_at = "http2 > HTTP/1.1 431";
    peer_sends(priv->http2, request, strlen(request));
    expect(gobj, "4. the answer of a refused request closes", (const char *[]){
        "http2 EV_ON_OPEN",
        "http2 > HTTP/1.1 431 Request Header Fields Too Large",
        "http2 EV_ON_CLOSE",
        0
    });
}

/***************************************************************************
 *  The client opens and its card reaches the server
 ***************************************************************************/
PRIVATE void present_card(hgobj gobj, const char *jwt)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_write_str_attr(priv->cli, "jwt", jwt);
    open_connection(priv->srv);
    open_connection(priv->cli);
    deliver_frame(gobj, priv->srv);
}

/***************************************************************************
 *  5 to 8: the identity card and what comes after it
 ***************************************************************************/
PRIVATE void run_gates(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->close_at = "srv > EV_IDENTITY_CARD_ACK";
    present_card(gobj, "good");
    close_connection(priv->cli);
    expect(gobj, "5. the ack of a good card closes", (const char *[]){
        "cli > EV_IDENTITY_CARD",
        "srv > EV_IDENTITY_CARD_ACK",
        "cli EV_ON_OPEN_ERROR",
        0
    });

    priv->close_at = "srv > EV_IDENTITY_CARD_ACK";
    present_card(gobj, "refused");
    close_connection(priv->cli);
    present_card(gobj, "good");
    expect(gobj, "6. the ack of a refused card closes, and a good one comes", (const char *[]){
        "cli > EV_IDENTITY_CARD",
        "srv > EV_IDENTITY_CARD_ACK",
        "cli EV_ON_OPEN_ERROR",
        "cli > EV_IDENTITY_CARD",
        "srv > EV_IDENTITY_CARD_ACK",
        "srv EV_ON_OPEN",
        0
    });

    priv->close_at = "cli EV_ON_OPEN";
    deliver_frame(gobj, priv->cli);
    close_connection(priv->srv);
    expect(gobj, "7. the open of the client closes", (const char *[]){
        "cli EV_ON_OPEN",
        "cli EV_ON_CLOSE",
        "srv EV_ON_CLOSE",
        0
    });

    present_card(gobj, "good");
    priv->close_at = "cli > EV_TREEDB_NODE_CREATED";
    deliver_frame(gobj, priv->cli);
    close_connection(priv->srv);
    expect(gobj, "8. the first of two subscriptions closes", (const char *[]){
        "cli > EV_IDENTITY_CARD",
        "srv > EV_IDENTITY_CARD_ACK",
        "srv EV_ON_OPEN",
        "cli EV_ON_OPEN",
        "cli > EV_TREEDB_NODE_CREATED",
        "cli EV_ON_CLOSE",
        "srv EV_ON_CLOSE",
        0
    });
}

/***************************************************************************
 *  A browser connects and logs in, and the IdP refuses the password
 ***************************************************************************/
PRIVATE void browser_logs_in(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char message[512];
    snprintf(message, sizeof(message),
        "POST /auth/login HTTP/1.1\r\n"
        "Host: localhost\r\n"
        "Origin: http://localhost\r\n"
        "Content-Type: application/json\r\n"
        "Content-Length: %d\r\n\r\n%s",
        (int)strlen(LOGIN_BODY), LOGIN_BODY
    );
    open_connection(priv->browser);
    peer_sends(priv->browser, message, strlen(message));
    open_connection(priv->idp);

    snprintf(message, sizeof(message),
        "HTTP/1.1 401 Unauthorized\r\n"
        "Content-Type: application/json\r\n"
        "Content-Length: %d\r\n\r\n%s",
        (int)strlen(IDP_BODY), IDP_BODY
    );
    peer_sends(priv->idp, message, strlen(message));
}

/***************************************************************************
 *  The C_TASKs of the bff: the one of the login that closed must be gone
 ***************************************************************************/
PRIVATE void expect_no_tasks(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *tasks = gobj_match_children(priv->bff, json_pack("{s:s}", "__gclass_name__", C_TASK));
    if(json_array_size(tasks) != 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST: the bff keeps the task of a browser that went",
            "tasks",        "%d", (int)json_array_size(tasks),
            NULL
        );
    }
    gobj_free_iter(tasks);
}

/***************************************************************************
 *  9: the answer of a login closes, inside the task of the login
 ***************************************************************************/
PRIVATE void run_bff(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->close_at = "browser > HTTP/1.1 401";
    browser_logs_in(gobj);
    close_connection(priv->idp);    // the bff stops it: a C_TCP says so
    expect(gobj, "9. the answer of a login closes", (const char *[]){
        "bff-idp > POST /token HTTP/1.1",
        "browser > HTTP/1.1 401 Unauthorized",
        0
    });
}

PRIVATE void run_bff_again(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    expect_no_tasks(gobj);
    browser_logs_in(gobj);
    close_connection(priv->browser);
    close_connection(priv->idp);
    expect(gobj, "9. the next browser logs in", (const char *[]){
        "bff-idp > POST /token HTTP/1.1",
        "browser > HTTP/1.1 401 Unauthorized",
        0
    });
}

/***************************************************************************
 *  10 to 12: the cycle of M-Bus
 ***************************************************************************/
PRIVATE void run_mbus(hgobj gobj)
{
#ifdef CONFIG_MODULE_MBUS
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->close_at = "mbus EV_ON_OPEN";
    open_connection(priv->mbus);
    expect(gobj, "10. the open of the bus closes", (const char *[]){
        "mbus EV_ON_OPEN",
        "mbus EV_ON_CLOSE",
        0
    });

    /*
     *  Slave 1: E5 to its SND_NKE, and a reading (12.345 m3) to its REQ_UD2
     */
    static const uint8_t ack = 0xE5;
    static uint8_t records[] = {0x04, 0x13, 0x39, 0x30, 0x00, 0x00};
    uint8_t reading[MBUS_FRAME_MAX_LENGTH];
    size_t reading_len = mbus_build_long_frame(
        reading, sizeof(reading), MBUS_C_RSP_UD, 1, 0x78, records, sizeof(records)
    );

    open_connection(priv->mbus);
    peer_sends(priv->mbus, &ack, 1);
    priv->close_at = "mbus EV_ON_MESSAGE";
    peer_sends(priv->mbus, reading, reading_len);
    expect(gobj, "11. the reading of a slave closes", (const char *[]){
        "mbus EV_ON_OPEN",
        "mbus > 10 40 01 41 16",
        "mbus > 10 7B 01 7C 16",
        "mbus EV_ON_MESSAGE",
        "mbus EV_ON_CLOSE",
        0
    });

    priv->search_at_open = TRUE;
    open_connection(priv->mbus);
    close_connection(priv->mbus);
    expect(gobj, "12. a search asked for in the open", (const char *[]){
        "mbus EV_ON_OPEN",
        "mbus > 10 40 09 49 16",
        "mbus EV_ON_CLOSE",
        0
    });
#endif
}

/***************************************************************************
 *  13 to 15: the timers of Modbus, each on its gobj
 ***************************************************************************/
PRIVATE void run_modbus(hgobj gobj)
{
#ifdef CONFIG_MODULE_MODBUS
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->close_at = "modbus1 EV_ON_OPEN";
    open_connection(priv->modbus1);
    expect(gobj, "13. the open closes", (const char *[]){
        "modbus1 EV_ON_OPEN",
        "modbus1 EV_ON_CLOSE",
        0
    });

    open_connection(priv->modbus2);
    gobj_send_event(
        priv->modbus2,
        EV_SEND_MESSAGE,
        json_pack("{s:s, s:i, s:s, s:i}",
            "operation", "read",
            "id", 1,
            "type", "holding_register",
            "address", 5
        ),
        gobj
    );
    priv->close_at = "modbus2 EV_MODBUS_ANSWER";
    static const uint8_t answer[] = {0, 1, 0, 0, 0, 5, 1, 3, 2, 0, 7};
    peer_sends(priv->modbus2, answer, sizeof(answer));
    expect(gobj, "14. the answer of a request closes", (const char *[]){
        "modbus2 EV_ON_OPEN",
        "modbus2 > 00 01 00 00 00 06 01 03 00 05 00 01",
        "modbus2 EV_MODBUS_ANSWER",
        "modbus2 EV_ON_CLOSE",
        0
    });

    open_connection(priv->modbus3);     // its first poll is 1 s after
    expect(gobj, "15. the open", (const char *[]){
        "modbus3 EV_ON_OPEN",
        0
    });
#endif
}

PRIVATE void run_modbus_cycle(hgobj gobj)
{
#ifdef CONFIG_MODULE_MODBUS
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->close_at = "modbus3 EV_ON_MESSAGE";
    static const uint8_t answer[] = {0, 1, 0, 0, 0, 5, 1, 3, 2, 0, 7};
    peer_sends(priv->modbus3, answer, sizeof(answer));
    expect(gobj, "15. the message of a cycle closes", (const char *[]){
        "modbus3 > 00 01 00 00 00 06 01 03 00 00 00 01",
        "modbus3 EV_ON_MESSAGE",
        "modbus3 EV_ON_CLOSE",
        0
    });
#endif
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  The cases, then the wait for the timers that nobody must have left
 ***************************************************************************/
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    switch(priv->phase++) {
        case 0:
            run_websocket(gobj);
            run_http(gobj);
            run_gates(gobj);
            run_bff(gobj);
            run_mbus(gobj);
            run_modbus(gobj);
            set_timeout(priv->timer, WAIT_POLL_MS);
            break;
        case 1:
            run_modbus_cycle(gobj);
            run_bff_again(gobj);
            set_timeout(priv->timer, WAIT_TIMERS_MS);
            break;
        default:
            expect(gobj, "the end", (const char *[]){0});
            set_yuno_must_die();
            break;
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  What a gobj writes: the first line of a text, the name of an inter-event,
 *  or the first bytes in hex
 ***************************************************************************/
PRIVATE int ac_rx_data(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    hgobj prot = gobj_parent(src);

    gbuffer_t *gbuf = (gbuffer_t *)(uintptr_t)kw_get_int(gobj, kw, "gbuffer", 0, KW_REQUIRED);
    const char *bf = gbuffer_cur_rd_pointer(gbuf);
    size_t len = gbuffer_leftbytes(gbuf);

    char what[80] = "> ";
    size_t n = strlen(what);
    if(prot == priv->srv || prot == priv->cli) {
        json_t *jn_frame = json_loadb(bf, len, 0, 0);
        snprintf(what + n, sizeof(what) - n, "%s", json_string_value(json_object_get(jn_frame, "event")));
        JSON_DECREF(jn_frame)
        GBUFFER_DECREF(priv->gbuf_wire)
        priv->gbuf_wire = gbuffer_incref(gbuf);
    } else if(isalpha((unsigned char)bf[0])) {
        int line_len = (int)strcspn(bf, "\r");
        snprintf(what + n, sizeof(what) - n, "%.*s", line_len, bf);
    } else {
        size_t shown = prot == priv->ws? 2 : 12;
        for(size_t i=0; i<len && i<shown; i++) {
            n += (size_t)snprintf(what + n, sizeof(what) - n, "%s%02X", i? " " : "", (uint8_t)bf[i]);
        }
    }
    note(gobj, prot, what);

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  What a gobj publishes: EV_ON_OPEN, EV_ON_CLOSE, EV_ON_MESSAGE...
 ***************************************************************************/
PRIVATE int ac_published(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    note(gobj, src, event);
    if(priv->search_at_open && src == priv->mbus) {
        priv->search_at_open = FALSE;
        json_t *jn_resp = gobj_command(src, "scan-primary", json_pack("{s:i, s:i}", "from", 9, "to", 9), gobj);
        JSON_DECREF(jn_resp)
    }

    KW_DECREF(kw)
    return 0;
}




                    /***************************
                     *      FSM
                     ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE const GMETHODS gmt = {
    .mt_create  = mt_create,
    .mt_destroy = mt_destroy,
    .mt_start   = mt_start,
    .mt_stop    = mt_stop,
    .mt_play    = mt_play,
    .mt_pause   = mt_pause,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_CLOSED_INSIDE);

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
        {EV_TIMEOUT,                ac_timeout,         0},
        {EV_RX_DATA,                ac_rx_data,         0},
        {EV_ON_OPEN,                ac_published,       0},
        {EV_ON_OPEN_ERROR,          ac_published,       0},
        {EV_ON_CLOSE,               ac_published,       0},
        {EV_ON_MESSAGE,             ac_published,       0},
#ifdef CONFIG_MODULE_MODBUS
        {EV_MODBUS_ANSWER,          ac_published,       0},
#endif
        {EV_TREEDB_NODE_CREATED,    ac_published,       0},
        {EV_TREEDB_NODE_UPDATED,    ac_published,       0},
        {EV_STOPPED,                0,                  0},
        {0, 0, 0}
    };

    states_t states[] = {
        {ST_IDLE,               st_idle},
        {0, 0}
    };

    event_type_t event_types[] = {
        {EV_TIMEOUT,                0},
        {EV_RX_DATA,                0},
        {EV_ON_OPEN,                0},
        {EV_ON_OPEN_ERROR,          0},
        {EV_ON_CLOSE,               0},
        {EV_ON_MESSAGE,             0},
#ifdef CONFIG_MODULE_MODBUS
        {EV_MODBUS_ANSWER,          0},
#endif
        {EV_TREEDB_NODE_CREATED,    0},
        {EV_TREEDB_NODE_UPDATED,    0},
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
        0,              // lmt
        attrs_table,
        sizeof(PRIVATE_DATA),
        0,              // authz_table
        0,              // command_table
        s_user_trace_level,
        0               // gcflag_t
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
PUBLIC int register_c_closed_inside(void)
{
    return create_gclass(C_CLOSED_INSIDE);
}
