/***********************************************************************
 *          C_TEST_IDENTITY_CARD.C
 *
 *          GClass to test the identity cards a peer sends to C_IEVENT_SRV
 *
 *          A raw websocket client (C_IOGATE -> C_CHANNEL -> C_WEBSOCKET ->
 *          C_TCP, no C_IEVENT_CLI) writes its frames by hand, as a peer
 *          that is not a yuno, or a misconfigured one, would. Each card
 *          but the last is refused, and the gate closes the channel; the
 *          client connects again and sends the next one:
 *
 *              0. a card without __md_iev__
 *              1. dst_role of another yuno, and a 4 KB key of its own
 *              2. dst_yuno of another yuno
 *              3. no src_role; and a serialized gbuffer with no `data`:
 *                 ONE warning before the refusal ("Serialized gbuffer of a
 *                 peer without a 'data' string, refused"), no error
 *              4. no src_service
 *              5. dst_service not in this yuno
 *              6. a jwt that is not a string
 *              7. a command before any card
 *              8. a card bigger than max_pre_session_frame
 *              9. an event no gclass has as public, before any card,
 *                 carrying credentials, its NAME too
 *                 and a kw of 64 KB: the WARNING says the size
 *                 received (`frame_size`), not that of the masked copy
 *             10. a frame of json that is not an inter-event, a JWT under a
 *                 plain key: said as what it is, masked (it was "Bad json"
 *                 and a dump of its bytes raw, the JWT cut by the window)
 *             11. a frame that is not json, a JWT cut by the window of its
 *                 dump: "frame is not json", the dump masked
 *             12. a card the authentication refuses, carrying a serialized
 *                 gbuffer (`__gbuffer___`, which kw_deserialize() turns
 *                 into a real gbuffer of the kw): a negative
 *                 EV_IDENTITY_CARD_ACK, and the channel closed at
 *                 timeout_idgot. Up to 7.30.14 that gbuffer was released
 *                 twice ("BAD gbuf_decref()", a double free in a yuno
 *                 without the memory tracking), before any session
 *             13. a card the authentication refuses, carrying a serialized
 *                 gbuffer whose `data` is not base64: ONE warning
 *                 ("Serialized gbuffer of a peer whose 'data' is not
 *                 base64, refused"), no error. Up to 7.30.15 each of these
 *                 two was an ERROR with a stack (two for a bad base64),
 *                 that any peer could write once per frame before any login
 *             14. a `username` that is not a string, and
 *             15. a `password` that is not a string: refused as the jwt of
 *                 6. Up to 7.44.5 they reached the authentication, which
 *                 read them with an ERROR with a stack and a dump each, that
 *                 any peer could write once per frame before any login
 *             16. a good card: EV_IDENTITY_CARD_ACK, the session opens.
 *                 It carries a serialized gbuffer too: the card the gate
 *                 keeps (its identity_card attr) and the one it publishes
 *                 in EV_ON_OPEN have no "gbuffer". Up to 7.30.15 both kept
 *                 it, a pointer to memory freed with the frame
 *             17. in that session, a second card, good, of ANOTHER user:
 *                 refused (a negative EV_IDENTITY_CARD_ACK, one warning), and
 *                 the session keeps its user and its channel; no second
 *                 EV_ON_OPEN. Up to 7.30.14 it was authenticated again and
 *                 replaced the user of the session, and EV_ON_OPEN was
 *                 published again
 *             And before that card, a subscription that the gate refuses: this
 *                 client's card does not say `takes_subscription_refusals`,
 *                 so it is told nothing (an event it does not know would make
 *                 an older client close the channel)
 *
 *          Each refusal is caused by the peer: ONE warning, with the kw
 *          capped and no stack (main.c counts the lines, their priority and
 *          their size). Up to 7.25.20 each was an error with the whole kw
 *          dumped, followed by a second error, "event UNKNOWN in
 *          not-session state", with the whole kw again; a card without
 *          __md_iev__ added a third, with a stack; a jwt that is not a
 *          string reached the authentication.
 *
 *          A wrong result is logged as an error, which the expected-logs
 *          check of main.c does not expect.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>
#include "c_test_identity_card.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define REFUSED_CARD 12     // refused by the authentication, a gbuffer in its kw
#define BAD_GBUFFER_CARD 13 // refused by the authentication, a gbuffer that is not base64
#define USERNAME_CARD 14    // its username is not a string
#define PASSWORD_CARD 15    // its password is not a string
#define LAST_CARD   16
#define SESSION_CARD 17     // sent in the session of LAST_CARD, of another user: refused

/***************************************************************************
 *              Structures
 ***************************************************************************/

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE int send_card(hgobj gobj, int card);
PRIVATE int send_frame(hgobj gobj, gobj_event_t event, json_t *kw);
PRIVATE int send_raw(hgobj gobj, const char *bytes);
PRIVATE json_t *card_routing(
    const char *dst_yuno,
    const char *dst_role,
    const char *dst_service,
    const char *src_role,
    const char *src_service
);
PRIVATE void check(hgobj gobj, const char *what, BOOL ok);
PRIVATE hgobj session_gate(hgobj gobj);
PRIVATE const char *session_user(hgobj gobj);

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
int test_identity_card_failed = 0;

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
    hgobj gobj_input_side;
    hgobj cli_gate;
    int card;           // the card sent on the current connection
    int client_opens;
    int client_closes;
    int server_opens;   // sessions: only the good card opens one
    int acks;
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

    priv->cli_gate = gobj_find_service("cli_raw", TRUE);
    gobj_subscribe_event(priv->cli_gate, NULL, 0, gobj);
    gobj_start_tree(priv->cli_gate);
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




                    /***************************
                     *      Local Methods
                     ***************************/




/***************************************************************************
 *  The routing a C_IEVENT_CLI puts on its card, with the fields given
 ***************************************************************************/
PRIVATE json_t *card_routing(
    const char *dst_yuno,
    const char *dst_role,
    const char *dst_service,
    const char *src_role,
    const char *src_service
)
{
    return json_pack("{s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s}",
        "dst_yuno", dst_yuno,
        "dst_role", dst_role,
        "dst_service", dst_service,
        "src_yuno", gobj_yuno_name(),
        "src_role", src_role,
        "src_service", src_service,
        "user", "",
        "host", ""
    );
}

/***************************************************************************
 *  A frame written by hand
 ***************************************************************************/
PRIVATE int send_frame(hgobj gobj, gobj_event_t event, json_t *kw)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gbuffer_t *gbuf = iev_create_to_gbuffer(gobj, event, kw);
    if(!gbuf) {
        // Error already logged
        return -1;
    }
    return gobj_send_event(
        priv->cli_gate,
        EV_SEND_MESSAGE,
        json_pack("{s:I}", "gbuffer", (json_int_t)(uintptr_t)gbuf),
        gobj
    );
}

/***************************************************************************
 *  A frame of bytes written by hand, as they are
 ***************************************************************************/
PRIVATE int send_raw(hgobj gobj, const char *bytes)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    size_t len = strlen(bytes);
    gbuffer_t *gbuf = gbuffer_create(len, len);
    if(!gbuf) {
        // Error already logged
        return -1;
    }
    gbuffer_append(gbuf, (void *)bytes, len);
    return gobj_send_event(
        priv->cli_gate,
        EV_SEND_MESSAGE,
        json_pack("{s:I}", "gbuffer", (json_int_t)(uintptr_t)gbuf),
        gobj
    );
}

/***************************************************************************
 *  The card number `card`
 ***************************************************************************/
PRIVATE int send_card(hgobj gobj, int card)
{
    const char *role = gobj_yuno_role();
    json_t *kw = json_pack("{s:s}", "jwt", "tester-jwt-credential");
    json_t *jn_routing = 0;

    switch(card) {
        case 0:
            break;

        case 1:
            {
                char big[4*1024];
                memset(big, 'x', sizeof(big)-1);
                big[sizeof(big)-1] = 0;
                json_object_set_new(kw, "extra", json_string(big));
                jn_routing = card_routing("", "other_role", "tester", role, "cli");
            }
            break;

        case 2:
            jn_routing = card_routing("other_yuno", role, "tester", role, "cli");
            break;

        case 3:
            json_object_set_new(kw, "__gbuffer___", json_pack("{s:s}", "label", ""));  // no data
            jn_routing = card_routing("", role, "tester", "", "cli");
            break;

        case 4:
            jn_routing = card_routing("", role, "tester", role, "");
            break;

        case 5:
            jn_routing = card_routing("", role, "no_such_service", role, "cli");
            break;

        case 6:
            json_object_set_new(kw, "jwt", json_integer(6));
            jn_routing = card_routing("", role, "tester", role, "cli");
            break;

        case 7:
            /*
             *  A command that carries credentials, in its kw and in its
             *  line: none may reach the log
             */
            json_object_set_new(kw, "password", json_string("tester-secret-password"));
            json_object_set_new(kw, "kw", json_pack("{s:s, s:[{s:s}]}",
                "passw", "tester-secret-passw",
                "list", "client_secret", "tester-secret-nested"
            ));
            json_object_set_new(kw, "__command__",
                json_string("help token=tester-secret-inline")
            );
            {
                /*
                 *  And a big "a=a=a=..." text: the masking of the dump is
                 *  linear and capped (it was quadratic: minutes, before a
                 *  session, for one frame)
                 */
                size_t noise_len = 256*1024;
                char *noise = gbmem_malloc(noise_len + 1);
                for(size_t i=0; i<noise_len; i++) {
                    noise[i] = (i & 1)? '=' : 'a';
                }
                noise[noise_len] = 0;
                json_object_set_new(kw, "noise", json_string(noise));
                GBMEM_FREE(noise)

                /*
                 *  And many nodes with no bytes in them: the cap counts
                 *  nodes too, and the walk stops at it
                 */
                json_t *jn_many = json_array();
                for(int i=0; i<100000; i++) {
                    json_array_append_new(jn_many, json_object());
                }
                json_object_set_new(kw, "many", jn_many);
            }
            msg_iev_push_stack(gobj, kw, IEVENT_STACK_ID,
                card_routing("", role, "tester", role, "cli")
            );
            msg_iev_set_msg_type(gobj, kw, "__command__");
            return send_frame(gobj, EV_MT_COMMAND, kw);

        case 8:
            {
                /*
                 *  A card bigger than max_pre_session_frame (1 MB here): not
                 *  parsed, the channel closed
                 */
                size_t big_len = 1100*1024;
                char *big = gbmem_malloc(big_len + 1);
                memset(big, 'x', big_len);
                big[big_len] = 0;
                json_object_set_new(kw, "extra", json_string(big));
                GBMEM_FREE(big)
                jn_routing = card_routing("", role, "tester", role, "cli");
            }
            break;

        case 9:
            /*
             *  An event no gclass has as public, its kw with credentials:
             *  the lookup was silent, and C_IEVENT_SRV traced the whole kw
             *  raw. One WARNING now, masked.
             */
            json_object_set_new(kw, "password", json_string("tester-secret-unknown-event"));
            json_object_set_new(kw, "auth", json_pack("{s:s}",
                "client_secret", "tester-secret-unknown-nested"
            ));
            json_object_set_new(kw, "note", json_string(
                "eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiJ4In0.tester-secret-jwt-sig"
            ));
            {
                char big[64*1024];
                memset(big, 'y', sizeof(big)-1);
                big[sizeof(big)-1] = 0;
                json_object_set_new(kw, "big", json_string(big));
            }
            msg_iev_push_stack(gobj, kw, IEVENT_STACK_ID,
                card_routing("", role, "tester", role, "cli")
            );
            return send_frame(gobj, "EV_NO_SUCH_EVENT_REV23 password=tester-secret-event-name", kw);

        case 10:
            /*
             *  A frame of json that is not an inter-event: a JWT under a plain
             *  key, where a window of 256 bytes cuts it after its header
             */
            JSON_DECREF(kw)
            return send_raw(gobj,
                "{\"note\": \""
                "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx"
                "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx"
                " eyJhbGciOiJIUzI1NiJ9.tester-secret-in-a-cut-jwt-payload-0123456789"
                "abcdefghijklmnopqrstuvwxyz-abcdefghijklmnopqrstuvwxyz.c2lnbmF0dXJl\"}"
            );

        case 11:
            /*
             *  A frame that is not json, a JWT that the window of its dump cuts
             */
            JSON_DECREF(kw)
            return send_raw(gobj,
                "not json: "
                "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx"
                "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx"
                " eyJhbGciOiJIUzI1NiJ9.tester-secret-in-a-cut-jwt-payload-0123456789"
                "abcdefghijklmnopqrstuvwxyz-abcdefghijklmnopqrstuvwxyz.c2lnbmF0dXJl"
            );

        case REFUSED_CARD:
            /*
             *  A serialized gbuffer: what a peer writes, the gate reads it
             *  as a gbuffer of the kw
             */
            json_object_set_new(kw, "jwt", json_string("tester-refused"));
            json_object_set_new(kw, "__gbuffer___", json_pack("{s:s, s:s}",
                "label", "",
                "data", "cGVlciBieXRlcw=="  // "peer bytes"
            ));
            jn_routing = card_routing("", role, "tester", role, "cli");
            break;

        case BAD_GBUFFER_CARD:
            json_object_set_new(kw, "jwt", json_string("tester-refused"));
            json_object_set_new(kw, "__gbuffer___", json_pack("{s:s, s:s}",
                "label", "",
                "data", "not*base64"
            ));
            jn_routing = card_routing("", role, "tester", role, "cli");
            break;

        case USERNAME_CARD:
            json_object_set_new(kw, "username", json_integer(5));
            jn_routing = card_routing("", role, "tester", role, "cli");
            break;

        case PASSWORD_CARD:
            json_object_set_new(kw, "username", json_string("tester"));
            json_object_set_new(kw, "password", json_object());
            jn_routing = card_routing("", role, "tester", role, "cli");
            break;

        case SESSION_CARD:
            json_object_set_new(kw, "jwt", json_string("tester-other-user"));
            jn_routing = card_routing("", role, "tester", role, "cli");
            break;

        default:
            if(card == LAST_CARD) {
                json_object_set_new(kw, "__gbuffer___", json_pack("{s:s, s:s}",
                    "label", "",
                    "data", "cGVlciBieXRlcw=="  // "peer bytes"
                ));
                json_object_set_new(kw, "password", json_string("tester-secret-of-the-good-card"));
            }
            jn_routing = card_routing("", role, "tester", role, "cli");
            break;
    }

    if(jn_routing) {
        msg_iev_push_stack(gobj, kw, IEVENT_STACK_ID, jn_routing);
        msg_iev_set_msg_type(gobj, kw, "__identity__");
    }
    return send_frame(gobj, EV_IDENTITY_CARD, kw);
}

/***************************************************************************
 *  The C_IEVENT_SRV of the channel in session
 ***************************************************************************/
PRIVATE hgobj session_gate(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    hgobj channel = gobj_first_child(priv->gobj_input_side);
    while(channel) {
        hgobj gate = gobj_first_child(channel);
        while(gate) {
            if(strcmp(gobj_gclass_name(gate), C_IEVENT_SRV)==0 &&
                    gobj_read_bool_attr(gate, "authenticated")) {
                return gate;
            }
            gate = gobj_next_child(gate);
        }
        channel = gobj_next_child(channel);
    }
    return 0;
}

/***************************************************************************
 *  The user of the session
 ***************************************************************************/
PRIVATE const char *session_user(hgobj gobj)
{
    hgobj gate = session_gate(gobj);
    return gate? gobj_read_str_attr(gate, "__username__") : "";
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
        test_identity_card_failed++;
    }
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  The client connected: its next card. The gate: a session opened.
 ***************************************************************************/
PRIVATE int ac_on_open(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(src == priv->cli_gate) {
        if(priv->card >= SESSION_CARD) {
            // the test is over: the client connects again while the yuno dies
            KW_DECREF(kw)
            return 0;
        }
        priv->card = priv->client_opens++;
        send_card(gobj, priv->card);
    } else {
        priv->server_opens++;
        json_t *card = json_object_get(kw, "identity_card");
        check(gobj, "EV_ON_OPEN publishes the identity card", json_is_object(card));
        check(gobj, "the published identity card has no gbuffer of the frame",
            !json_object_get(card, "gbuffer"));
        check(gobj, "the published identity card has no password", !json_object_get(card, "password"));
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The gate closed the client after a refused card
 ***************************************************************************/
PRIVATE int ac_on_close(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(src == priv->cli_gate) {
        priv->client_closes++;
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The answer to the good card: the test is done
 ***************************************************************************/
PRIVATE int ac_on_message(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gbuffer_t *gbuf = (gbuffer_t *)(uintptr_t)kw_get_int(gobj, kw, "gbuffer", 0, KW_REQUIRED);
    gobj_event_t iev_event = 0;
    json_t *iev_kw = 0;
    if(gbuf) {
        gbuffer_incref(gbuf);
        iev_kw = iev_create_from_gbuffer(gobj, &iev_event, gbuf, 0);
    }
    check(gobj, "the answer is EV_IDENTITY_CARD_ACK", iev_event == EV_IDENTITY_CARD_ACK);
    priv->acks++;

    if(priv->card == SESSION_CARD) {
        check(gobj, "the ACK of the card of the session is negative",
            kw_get_int(gobj, iev_kw, "result", 0, 0) < 0);
        check(gobj, "the session keeps its user", strcmp(session_user(gobj), "tester")==0);
        check(gobj, "the session keeps its channel", priv->client_closes == LAST_CARD);
        check(gobj, "no second EV_ON_OPEN", priv->server_opens == 1);
        check(gobj, "four ACKs: the two refused cards', the good one's and the one in session",
            priv->acks == 4);
        set_yuno_must_die();
    } else if(priv->card == REFUSED_CARD || priv->card == BAD_GBUFFER_CARD) {
        /*
         *  The gate closes the channel at timeout_idgot: the next card
         *  goes on the next connection
         */
        check(gobj, "the ACK of the card the authentication refuses is negative",
            kw_get_int(gobj, iev_kw, "result", 0, 0) < 0);
        check(gobj, "no session for the refused card", priv->server_opens == 0);
    } else {
        check(gobj, "the ACK answers the last card", priv->card == LAST_CARD);
        check(gobj, "the ACK is positive", kw_get_int(gobj, iev_kw, "result", -1, 0) == 0);
        check(gobj, "each refused card closed its channel", priv->client_closes == LAST_CARD);
        check(gobj, "only the good card opened a session", priv->server_opens == 1);
        check(gobj, "three ACKs: the two refused cards' and the good one's", priv->acks == 3);
        hgobj gate = session_gate(gobj);
        json_t *card = gate? gobj_read_json_attr(gate, "identity_card") : NULL;
        check(gobj, "the gate keeps the identity card", json_is_object(card));
        check(gobj, "the identity card kept has no gbuffer of the frame",
            !json_object_get(card, "gbuffer"));
        check(gobj, "the identity card kept has no password", !json_object_get(card, "password"));

        json_t *kw_subs = json_object();
        const char *role = gobj_yuno_role();
        msg_iev_push_stack(gobj, kw_subs, IEVENT_STACK_ID,
            card_routing("", role, "tester", role, "cli")
        );
        msg_iev_set_msg_type(gobj, kw_subs, "__subscribing__");
        send_frame(gobj, EV_MT_COMMAND, kw_subs);   // `tester` does not publish it: refused

        priv->card = SESSION_CARD;
        send_card(gobj, priv->card);
    }

    KW_DECREF(iev_kw)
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
GOBJ_DEFINE_GCLASS(C_TEST_IDENTITY_CARD);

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

    event_type_t event_types[] = {
        {EV_ON_OPEN,                0},
        {EV_ON_CLOSE,               0},
        {EV_ON_MESSAGE,             0},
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
PUBLIC int register_c_test_identity_card(void)
{
    return create_gclass(C_TEST_IDENTITY_CARD);
}
