/****************************************************************************
 *          C_TEST38_LONG_CLAIM.C
 *
 *          Driver for test38_long_claim: two POST /auth/login on one
 *          connection, each answered by the mock IdP with a token whose
 *          claims are longer than 255 bytes, in multibyte characters:
 *            1. preferred_username of 128 times U+00F1 (256 bytes, so a
 *               cut at 255 bytes splits the last one) and an email of 150
 *               times U+00F1 and "@example.com": 200, both answered whole,
 *               and the answer writes the two cookies;
 *            2. no preferred_username: the username answered is the
 *               email, whole.
 *          No ERROR and no WARNING is logged (main_test38 captures both).
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>

#include <yunetas.h>

#include "test_helpers.h"
#include "c_test38_long_claim.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define LONG_USERNAME_CHARS 128     /* of 2 bytes each: 256 bytes */
#define LONG_EMAIL_CHARS    150     /* of 2 bytes each, and "@example.com" */

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type----------name-------------flag----default-description*/
SDATA (DTP_STRING,    "bff_url",       SDF_RD, "http://127.0.0.1:7968/", "BFF URL"),
SDATA (DTP_POINTER,   "user_data",     0,      0,      "user data"),
SDATA_END()
};

/*---------------------------------------------*
 *      GClass trace levels
 *---------------------------------------------*/
enum {
    TRACE_MESSAGES = 0x0001,
};
PRIVATE const trace_level_t s_user_trace_level[16] = {
    {"messages",    "Trace test driver flow"},
    {0, 0}
};

/*---------------------------------------------*
 *              Private data
 *---------------------------------------------*/
typedef struct _PRIVATE_DATA {
    hgobj   timer;
    hgobj   gobj_http_cl;   /* transient HTTP client → BFF */
    BOOL    test_passed;
    BOOL    dying;          /* TRUE once a death-timer is armed */
    int     answers;        /* answers of the BFF received */
    char    username[2*LONG_USERNAME_CHARS + 1];
    char    email[2*LONG_EMAIL_CHARS + 32];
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
 *
 *  Safety net: if the test exited via a path that left the transient
 *  http_cl tree running (e.g. failure before ac_on_message), stop it here
 *  so the framework doesn't walk into "Destroying a RUNNING gobj" while
 *  shutting the yuno down.
 ***************************************************************************/
PRIVATE int mt_stop(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_stop(priv->timer);

    if(priv->gobj_http_cl && gobj_is_running(priv->gobj_http_cl)) {
        gobj_stop_tree(priv->gobj_http_cl);
    }
    return 0;
}

/***************************************************************************
 *      Framework Method play
 ***************************************************************************/
PRIVATE int mt_play(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /* Give the __bff_side__ and __idp_side__ listen sockets a moment */
    set_timeout(priv->timer, 500);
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
             *      Helpers
             ***************************/




            /***************************
             *      Actions
             ***************************/




/***************************************************************************
 *  Timer fired: two roles, distinguished by priv->dying.
 *
 *  Initial role (dying == FALSE)
 *      Open the transient HTTP client stack and start it.
 *
 *  Death role (dying == TRUE)
 *      The 100 ms grace period after stopping the http_cl has elapsed,
 *      so the io_uring close events have had time to propagate to the
 *      BFF and mock-KC server sides.  Now we can safely die.
 ***************************************************************************/
PRIVATE int ac_timer(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->dying) {
        JSON_DECREF(kw)
        set_yuno_must_die();
        return 0;
    }

    const char *bff_url = gobj_read_str_attr(gobj, "bff_url");

    priv->gobj_http_cl = gobj_create(
        gobj_name(gobj),
        C_PROT_HTTP_CL,
        json_pack("{s:s}", "url", bff_url),
        gobj
    );

    gobj_set_bottom_gobj(
        priv->gobj_http_cl,
        gobj_create_pure_child(
            gobj_name(gobj),
            C_TCP,
            json_pack("{s:s}", "url", bff_url),
            priv->gobj_http_cl
        )
    );

    gobj_start_tree(priv->gobj_http_cl);

    JSON_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  POST /auth/login
 ***************************************************************************/
PRIVATE void post_login(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_headers = json_pack("{s:s}",
        "Origin", "http://localhost"
    );
    json_t *jn_data = json_pack("{s:s, s:s}",
        "username", "testuser",
        "password", "testpass"
    );
    json_t *query = json_pack("{s:s, s:s, s:o, s:o}",
        "method",   "POST",
        "resource", "/auth/login",
        "headers",  jn_headers,
        "data",     jn_data
    );
    gobj_send_event(priv->gobj_http_cl, EV_SEND_MESSAGE, query, gobj);
}

/***************************************************************************
 *  The mock IdP of __idp_side__: the claims of its next token
 ***************************************************************************/
PRIVATE void set_mock_claims(hgobj gobj, const char *username, const char *email)
{
    hgobj mock = test_helpers_find_service_child(gobj, "__idp_side__", "C_MOCK_KEYCLOAK");
    if(!mock) {
        // Error already logged
        return;
    }
    gobj_write_str_attr(mock, "username", username);
    gobj_write_str_attr(mock, "email", email);
}

/***************************************************************************
 *  Client connected: the long claims, and POST /auth/login.
 ***************************************************************************/
PRIVATE int ac_on_open(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char *p = priv->username;
    for(int i = 0; i < LONG_USERNAME_CHARS; i++) {
        *p++ = (char)0xC3;
        *p++ = (char)0xB1;
    }
    *p = 0;
    p = priv->email;
    for(int i = 0; i < LONG_EMAIL_CHARS; i++) {
        *p++ = (char)0xC3;
        *p++ = (char)0xB1;
    }
    snprintf(p, sizeof(priv->email) - 2*LONG_EMAIL_CHARS, "%s", "@example.com");

    set_mock_claims(gobj, priv->username, priv->email);
    post_login(gobj);

    JSON_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  An answer that must be a success with this username and this email,
 *  and write the two cookies
 ***************************************************************************/
PRIVATE BOOL check_success(hgobj gobj, json_t *kw, int answer,
    const char *username, const char *email)
{
    int status = (int)kw_get_int(gobj, kw, "response_status_code", -1, 0);
    json_t *jn_body = kw_get_dict(gobj, kw, "body", NULL, 0);
    json_t *jn_headers = kw_get_dict(gobj, kw, "headers", NULL, 0);
    const char *got_user = jn_body? kw_get_str(gobj, jn_body, "username", "", 0) : "";
    const char *got_mail = jn_body? kw_get_str(gobj, jn_body, "email", "", 0) : "";
    const char *set_cookie = jn_headers? kw_get_str(gobj, jn_headers, "SET-COOKIE", "", 0) : "";

    if(status != 200 || !jn_body || !json_is_true(json_object_get(jn_body, "success"))) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_APP,
            "msg",          "%s", "test38_long_claim: an answer was not a success",
            "answer",       "%d", answer,
            "status",       "%d", status,
            NULL
        );
        return FALSE;
    }
    if(strcmp(got_user, username) != 0 || strcmp(got_mail, email) != 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_APP,
            "msg",          "%s", "test38_long_claim: the username or the email answered is not the claim, whole",
            "answer",       "%d", answer,
            "username_len", "%d", (int)strlen(got_user),
            "expected_len", "%d", (int)strlen(username),
            "email_len",    "%d", (int)strlen(got_mail),
            "expected_email_len", "%d", (int)strlen(email),
            NULL
        );
        return FALSE;
    }
    if(!strstr(set_cookie, "refresh_token=")) {
        /*  The last Set-Cookie of the answer (the HTTP client keeps the last one)  */
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_APP,
            "msg",          "%s", "test38_long_claim: the answer does not write the cookies",
            "answer",       "%d", answer,
            NULL
        );
        return FALSE;
    }
    return TRUE;
}

/***************************************************************************
 *  Response arrived from the BFF: validate it, post the next or die.
 ***************************************************************************/
PRIVATE int ac_on_message(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->answers++;
    if(priv->answers == 1) {
        if(check_success(gobj, kw, 1, priv->username, priv->email)) {
            set_mock_claims(gobj, "", priv->email);
            post_login(gobj);
            KW_DECREF(kw)
            return 0;
        }
    } else {
        check_success(gobj, kw, 2, priv->email, priv->email);   // Error already logged
    }
    KW_DECREF(kw)

    /*
     *  Stop the client and the BFF side now, and die 100 ms later: the
     *  closes have to reach the server sides (see c_test1_login.c)
     */
    priv->test_passed = TRUE;   /* answered: a failure is already logged */
    if(priv->gobj_http_cl) {
        gobj_stop(priv->gobj_http_cl);
    }
    hgobj bff_side = gobj_find_service("__bff_side__", FALSE);
    if(bff_side) {
        gobj_stop_tree(bff_side);
    }
    priv->dying = TRUE;
    set_timeout(priv->timer, 100);
    return 0;
}

/***************************************************************************
 *  Connection closed.  If test_passed is still FALSE, something went
 *  wrong before we got a response.
 ***************************************************************************/
PRIVATE int ac_on_close(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->test_passed) {
        gobj_log_error(gobj, 0,
            "function", "%s", __FUNCTION__,
            "msgset",   "%s", MSGSET_APP,
            "msg",      "%s", "test38_long_claim: connection closed before success",
            NULL
        );

        if(priv->gobj_http_cl) {
            gobj_stop_tree(priv->gobj_http_cl);
        }

        priv->dying = TRUE;
        set_timeout(priv->timer, 100);
    }

    JSON_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Volatil child stopped: destroy it.
 ***************************************************************************/
PRIVATE int ac_stopped(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    if(gobj_is_volatil(src)) {
        gobj_destroy(src);
    }
    JSON_DECREF(kw)
    return 0;
}




                    /***************************
                     *      FSM
                     ***************************/




PRIVATE const GMETHODS gmt = {
    .mt_create  = mt_create,
    .mt_start   = mt_start,
    .mt_stop    = mt_stop,
    .mt_play    = mt_play,
    .mt_pause   = mt_pause,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_TEST38_LONG_CLAIM);

/***************************************************************************
 *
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

    ev_action_t st_idle[] = {
        {EV_TIMEOUT,        ac_timer,       0},
        {EV_ON_OPEN,        ac_on_open,     0},
        {EV_ON_MESSAGE,     ac_on_message,  0},
        {EV_ON_CLOSE,       ac_on_close,    0},
        {EV_STOPPED,        ac_stopped,     0},
        {0, 0, 0}
    };

    states_t states[] = {
        {ST_IDLE, st_idle},
        {0, 0}
    };

    event_type_t event_types[] = {
        {EV_TIMEOUT,        0},
        {EV_ON_OPEN,        0},
        {EV_ON_MESSAGE,     0},
        {EV_ON_CLOSE,       0},
        {EV_STOPPED,        0},
        {0, 0}
    };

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
        return -1;
    }
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int register_c_test38_long_claim(void)
{
    return create_gclass(C_TEST38_LONG_CLAIM);
}
