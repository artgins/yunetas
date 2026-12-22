/****************************************************************************
 *          C_TEST37_LOGIN_BRAKE.C
 *
 *          Driver for test37_login_brake: logins one at a time, each
 *          through one of two HTTP clients, with the address its "proxy"
 *          says in X-Real-IP, and what the mock IdP answers to it. After
 *          each answer: its status and error_code, its Retry-After, how
 *          many /token requests the IdPs got for it (one, or none when
 *          the brake refused it) and their X-Forwarded-For.
 *
 *          Client A is a proxy the BFF trusts (bff-1, :7965): its X-Real-IP
 *          is the address of the browser. Client B is a browser of bffb-1
 *          (:7966), which trusts another proxy: its X-Real-IP is not read.
 *          Both BFFs: max_login_failures 3, waits of 1000 ms up to 2000.
 *
 *          The steps (see `steps`):
 *            - three logins of alice from 198.51.100.7 that the IdP
 *              refuses go to the IdP, each with X-Forwarded-For
 *              198.51.100.7; the fourth is 429 auth_rate_limited with
 *              Retry-After 1 and the IdP is not asked, and so is "ALICE";
 *            - alice from another address, and bob from that address, go
 *              to the IdP;
 *            - a login of bob the IdP accepts forgets his: two more wrong
 *              ones go to the IdP;
 *            - carol fails three times through the proxy from 127.0.0.1;
 *              then through client B, whose peer IS 127.0.0.1, with a
 *              forged X-Real-IP: 429, the table is one for both BFFs and
 *              the header of a peer that is no trusted proxy is not read,
 *              nor passed to the IdP (dave: X-Forwarded-For 127.0.0.1);
 *            - a header that is no address leaves the address of the
 *              proxy; of a list, the last address is taken;
 *            - an ipv6 is counted by its /64;
 *            - a username of 400 bytes in characters of 2 goes to the IdP
 *              (its key in the table is cut at a whole character);
 *            - 1.3 s later the wait of alice is over: one login goes to
 *              the IdP, and the next is 429 with Retry-After 2;
 *            - the logins the IdP did not judge do not count: heidi gets
 *              four 503 of the IdP and three wrong ones after them go to
 *              the IdP, the next is 429. ivan gets two wrong ones, a third
 *              whose connection the IdP drops with no answer (it started
 *              the wait, which ends with it), and one more wrong one goes
 *              to the IdP. Up to 7.34.57 the fourth of heidi and the
 *              fourth of ivan were 429.
 *          At the end, the `logins_braked` of each BFF.
 *
 *          Its waits are wall clock: RUN_SERIAL.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>

#include <yunetas.h>

#include "test_helpers.h"
#include "c_test37_login_brake.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
typedef struct {
    int         client;         /* 0: A, the proxy of bff-1; 1: B, a browser of bffb-1 */
    const char *username;
    const char *real_ip;        /* its X-Real-IP; NULL: none */
    int         idp_status;     /* what the IdP answers to it, if asked */
    int         status;         /* expected */
    const char *error_code;     /* expected; "": a success */
    const char *forwarded_for;  /* expected at the IdP; NULL: the IdP is not asked */
    const char *retry_after;    /* expected; NULL: none */
    int         wait_before_ms; /* wait before posting it */
} step_t;

#define IDP_DROPS       1           /* idp_status: the IdP drops the connection, with no answer */
#define LONG_USERNAME   "@long"     /* priv->long_username: 200 times U+00F1, 400 bytes */
#define LONG_USERNAME_CHARS 200

#define BRAKED  429, "auth_rate_limited", NULL
#define WRONG   401, 401, "invalid_credentials"
#define DOWN    503, 502, "auth_service_unavailable"
#define DROPS   IDP_DROPS, 502, "auth_service_unavailable"

PRIVATE const step_t steps[] = {
    {0, "alice", "198.51.100.7",    WRONG, "198.51.100.7", NULL, 0},
    {0, "alice", "198.51.100.7",    WRONG, "198.51.100.7", NULL, 0},
    {0, "alice", "198.51.100.7",    WRONG, "198.51.100.7", NULL, 0},
    {0, "alice", "198.51.100.7",    200, BRAKED, "1", 0},
    {0, "ALICE", "198.51.100.7",    200, BRAKED, "1", 0},
    {0, "alice", "203.0.113.9",     WRONG, "203.0.113.9", NULL, 0},
    {0, "bob",   "198.51.100.7",    WRONG, "198.51.100.7", NULL, 0},
    {0, "bob",   "198.51.100.7",    200, 200, "", "198.51.100.7", NULL, 0},
    {0, "bob",   "198.51.100.7",    WRONG, "198.51.100.7", NULL, 0},
    {0, "bob",   "198.51.100.7",    WRONG, "198.51.100.7", NULL, 0},
    {0, "carol", "127.0.0.1",       WRONG, "127.0.0.1", NULL, 0},
    {0, "carol", "127.0.0.1",       WRONG, "127.0.0.1", NULL, 0},
    {0, "carol", "127.0.0.1",       WRONG, "127.0.0.1", NULL, 0},
    {1, "carol", "10.9.9.9",        200, BRAKED, "1", 0},
    {1, "dave",  "10.9.9.9",        WRONG, "127.0.0.1", NULL, 0},
    {0, "erin",  "not an address",  WRONG, "127.0.0.1", NULL, 0},
    {0, "frank", "6.6.6.6, 198.51.100.8", WRONG, "198.51.100.8", NULL, 0},
    {0, "gina",  "2001:db8:1:2::1", WRONG, "2001:db8:1:2::1", NULL, 0},
    {0, "gina",  "2001:db8:1:2::2", WRONG, "2001:db8:1:2::2", NULL, 0},
    {0, "gina",  "2001:db8:1:2::3", WRONG, "2001:db8:1:2::3", NULL, 0},
    {0, "gina",  "2001:db8:1:2:ffff::9", 200, BRAKED, "1", 0},
    {0, "gina",  "2001:db8:1:3::1", WRONG, "2001:db8:1:3::1", NULL, 0},
    {0, LONG_USERNAME, "198.51.100.9", WRONG, "198.51.100.9", NULL, 0},
    {0, "alice", "198.51.100.7",    WRONG, "198.51.100.7", NULL, 1300},
    {0, "alice", "198.51.100.7",    200, BRAKED, "2", 0},
    {0, "heidi", "198.51.100.10",   DOWN,  "198.51.100.10", NULL, 0},
    {0, "heidi", "198.51.100.10",   DOWN,  "198.51.100.10", NULL, 0},
    {0, "heidi", "198.51.100.10",   DOWN,  "198.51.100.10", NULL, 0},
    {0, "heidi", "198.51.100.10",   DOWN,  "198.51.100.10", NULL, 0},
    {0, "heidi", "198.51.100.10",   WRONG, "198.51.100.10", NULL, 0},
    {0, "heidi", "198.51.100.10",   WRONG, "198.51.100.10", NULL, 0},
    {0, "heidi", "198.51.100.10",   WRONG, "198.51.100.10", NULL, 0},
    {0, "heidi", "198.51.100.10",   200, BRAKED, "1", 0},
    {0, "ivan",  "198.51.100.11",   WRONG, "198.51.100.11", NULL, 0},
    {0, "ivan",  "198.51.100.11",   WRONG, "198.51.100.11", NULL, 0},
    {0, "ivan",  "198.51.100.11",   DROPS, "198.51.100.11", NULL, 0},
    {0, "ivan",  "198.51.100.11",   WRONG, "198.51.100.11", NULL, 0},
    {0, "ivan",  "198.51.100.11",   200, BRAKED, "1", 0},
};
#define N_STEPS ((int)(sizeof(steps)/sizeof(steps[0])))
#define BRAKED_BY_A 6   /* the steps bff-1 refuses */
#define BRAKED_BY_B 1   /* the steps bffb-1 refuses */

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type----------name-------------flag----default-description*/
SDATA (DTP_STRING,    "bff_url",       SDF_RD, "http://127.0.0.1:7965/", "URL of bff-1, whose proxy client A is"),
SDATA (DTP_STRING,    "bffb_url",      SDF_RD, "http://127.0.0.1:7966/", "URL of bffb-1, whose browser client B is"),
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
    hgobj   gobj_http_cl;   /* client A → bff-1 */
    hgobj   gobj_http_cl_b; /* client B → bffb-1 */
    int     opened;         /* clients connected */
    BOOL    test_passed;    /* every step answered */
    BOOL    dying;          /* TRUE once a death-timer is armed */
    BOOL    waiting;        /* the timer is the wait before a step */
    int     step;           /* the step posted */
    json_int_t tokens_before;   /* the /token requests the IdPs had got before it */
    char    long_username[2*LONG_USERNAME_CHARS + 1];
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
    if(priv->gobj_http_cl_b && gobj_is_running(priv->gobj_http_cl_b)) {
        gobj_stop_tree(priv->gobj_http_cl_b);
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




/***************************************************************************
 *  The mock IdPs of __idp_side__ (one per BFF): what they answer to the
 *  next /token (`idp_status` > 0), with their last X-Forwarded-For
 *  cleared; the /token requests they have got, all of them; and the
 *  X-Forwarded-For of the last one (of the IdP that got it)
 ***************************************************************************/
PRIVATE json_int_t idps(hgobj gobj, int idp_status, char *forwarded_for, size_t forwarded_for_size)
{
    json_int_t tokens = 0;

    if(forwarded_for) {
        forwarded_for[0] = 0;
    }
    hgobj idp_side = gobj_find_service("__idp_side__", TRUE);
    if(!idp_side) {
        // Error already logged
        return -1;
    }
    json_t *dl = gobj_match_children_tree(
        idp_side,
        json_pack("{s:s}", "__gclass_name__", "C_MOCK_KEYCLOAK")
    );
    size_t idx;
    json_t *jn_mock;
    json_array_foreach(dl, idx, jn_mock) {
        hgobj mock = (hgobj)(size_t)json_integer_value(jn_mock);
        tokens += gobj_read_integer_attr(mock, "tokens_seen");
        if(forwarded_for && !empty_string(gobj_read_str_attr(mock, "last_forwarded_for"))) {
            snprintf(forwarded_for, forwarded_for_size, "%s",
                gobj_read_str_attr(mock, "last_forwarded_for"));
        }
        if(idp_status > 0) {
            gobj_write_integer_attr(mock, "return_status", idp_status == IDP_DROPS? 401 : idp_status);
            gobj_write_bool_attr(mock, "drop_token_request", idp_status == IDP_DROPS);
            gobj_write_str_attr(mock, "last_forwarded_for", "");
        }
    }
    if(json_array_size(dl) != 2) {
        gobj_log_error(gobj, 0,
            "function", "%s", __FUNCTION__,
            "msgset",   "%s", MSGSET_APP,
            "msg",      "%s", "test37_login_brake: the two C_MOCK_KEYCLOAK of __idp_side__ not found",
            NULL
        );
    }
    gobj_free_iter(dl);
    return tokens;
}

/***************************************************************************
 *  Post the login of the step, through its client
 ***************************************************************************/
PRIVATE void post_step(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    const step_t *step = &steps[priv->step];

    priv->tokens_before = idps(gobj, step->idp_status, NULL, 0);

    json_t *jn_headers = json_pack("{s:s}",
        "Origin", "http://localhost"
    );
    if(step->real_ip) {
        json_object_set_new(jn_headers, "X-Real-IP", json_string(step->real_ip));
    }
    const char *username = step->username;
    if(strcmp(username, LONG_USERNAME) == 0) {
        char *p = priv->long_username;
        for(int i = 0; i < LONG_USERNAME_CHARS; i++) {
            *p++ = (char)0xC3;
            *p++ = (char)0xB1;
        }
        *p = 0;
        username = priv->long_username;
    }
    json_t *jn_data = json_pack("{s:s, s:s}",
        "username", username,
        "password", "testpass"
    );
    json_t *query = json_pack("{s:s, s:s, s:o, s:o}",
        "method",   "POST",
        "resource", "/auth/login",
        "headers",  jn_headers,
        "data",     jn_data
    );
    gobj_send_event(
        step->client == 0? priv->gobj_http_cl : priv->gobj_http_cl_b,
        EV_SEND_MESSAGE,
        query,
        gobj
    );
}

/***************************************************************************
 *  The step to post now, or after its wait
 ***************************************************************************/
PRIVATE void next_step(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(steps[priv->step].wait_before_ms > 0) {
        priv->waiting = TRUE;
        set_timeout(priv->timer, steps[priv->step].wait_before_ms);
        return;
    }
    post_step(gobj);
}

/***************************************************************************
 *  Stop the clients and the BFFs now, and die 100 ms later: the closes
 *  have to reach the server sides (see c_test1_login.c)
 ***************************************************************************/
PRIVATE void begin_dying(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->dying = TRUE;
    if(priv->gobj_http_cl) {
        gobj_stop(priv->gobj_http_cl);
    }
    if(priv->gobj_http_cl_b) {
        gobj_stop(priv->gobj_http_cl_b);
    }
    hgobj bff_side = gobj_find_service("__bff_side__", FALSE);
    if(bff_side) {
        gobj_stop_tree(bff_side);
    }
    bff_side = gobj_find_service("__bff_side_b__", FALSE);
    if(bff_side) {
        gobj_stop_tree(bff_side);
    }
    set_timeout(priv->timer, 100);
}

/***************************************************************************
 *  An HTTP client to a BFF
 ***************************************************************************/
PRIVATE hgobj create_client(hgobj gobj, const char *name, const char *url)
{
    hgobj http_cl = gobj_create(
        name,
        C_PROT_HTTP_CL,
        json_pack("{s:s}", "url", url),
        gobj
    );
    gobj_set_bottom_gobj(
        http_cl,
        gobj_create_pure_child(
            name,
            C_TCP,
            json_pack("{s:s}", "url", url),
            http_cl
        )
    );
    gobj_start_tree(http_cl);
    return http_cl;
}




            /***************************
             *      Actions
             ***************************/




/***************************************************************************
 *  Timer fired: the start (open the two clients), the wait before a step,
 *  or the death 100 ms after the stops.
 ***************************************************************************/
PRIVATE int ac_timer(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    JSON_DECREF(kw)

    if(priv->dying) {
        set_yuno_must_die();
        return 0;
    }
    if(priv->waiting) {
        priv->waiting = FALSE;
        post_step(gobj);
        return 0;
    }

    priv->gobj_http_cl = create_client(gobj, "client_a", gobj_read_str_attr(gobj, "bff_url"));
    priv->gobj_http_cl_b = create_client(gobj, "client_b", gobj_read_str_attr(gobj, "bffb_url"));
    return 0;
}

/***************************************************************************
 *  A client connected: with both, the first step.
 ***************************************************************************/
PRIVATE int ac_on_open(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->opened++;
    if(priv->opened == 2) {
        next_step(gobj);
    }

    JSON_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The answer of the step: check it, and the next one.
 ***************************************************************************/
PRIVATE int ac_on_message(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    const step_t *step = &steps[priv->step];

    int status = (int)kw_get_int(gobj, kw, "response_status_code", -1, 0);
    json_t *jn_body = kw_get_dict(gobj, kw, "body", NULL, 0);
    json_t *jn_headers = kw_get_dict(gobj, kw, "headers", NULL, 0);
    const char *error_code = jn_body? kw_get_str(gobj, jn_body, "error_code", "", 0) : "";
    const char *retry_after = jn_headers?
        json_string_value(json_object_get(jn_headers, "RETRY-AFTER")) : NULL;

    char forwarded_for[128];
    json_int_t tokens = idps(gobj, 0, forwarded_for, sizeof(forwarded_for)) - priv->tokens_before;

    if(status != step->status || strcmp(error_code, step->error_code) != 0 ||
            tokens != (step->forwarded_for? 1 : 0) ||
            strcmp(forwarded_for, step->forwarded_for? step->forwarded_for : "") != 0 ||
            strcmp(retry_after? retry_after : "", step->retry_after? step->retry_after : "") != 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_APP,
            "msg",          "%s", "test37_login_brake: a step was not answered as expected",
            "step",         "%d", priv->step,
            "username",     "%s", step->username,
            "status",       "%d", status,
            "expected_status", "%d", step->status,
            "error_code",   "%s", error_code,
            "expected_error_code", "%s", step->error_code,
            "idp_requests", "%d", (int)tokens,
            "expected_idp_requests", "%d", step->forwarded_for? 1 : 0,
            "forwarded_for", "%s", forwarded_for,
            "expected_forwarded_for", "%s", step->forwarded_for? step->forwarded_for : "",
            "retry_after",  "%s", retry_after? retry_after : "",
            "expected_retry_after", "%s", step->retry_after? step->retry_after : "",
            NULL
        );
    }
    KW_DECREF(kw)

    priv->step++;
    if(priv->step < N_STEPS) {
        next_step(gobj);
        return 0;
    }

    const test_stat_expect_t braked_by_a[] = {
        {"logins_braked", BRAKED_BY_A},
        {NULL, 0}
    };
    const test_stat_expect_t braked_by_b[] = {
        {"logins_braked", BRAKED_BY_B},
        {NULL, 0}
    };
    hgobj bff = test_helpers_find_service_child(gobj, "__bff_side__", "C_AUTH_BFF");
    hgobj bffb = test_helpers_find_service_child(gobj, "__bff_side_b__", "C_AUTH_BFF");
    if(bff && bffb) {
        test_helpers_check_stats(gobj, bff, "test37_login_brake", braked_by_a);
        test_helpers_check_stats(gobj, bffb, "test37_login_brake", braked_by_b);
    }

    priv->test_passed = TRUE;
    begin_dying(gobj);
    return 0;
}

/***************************************************************************
 *  A connection closed before every step was answered: a failure.
 ***************************************************************************/
PRIVATE int ac_on_close(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->test_passed && !priv->dying) {
        gobj_log_error(gobj, 0,
            "function", "%s", __FUNCTION__,
            "msgset",   "%s", MSGSET_APP,
            "msg",      "%s", "test37_login_brake: connection closed before the last step",
            "step",     "%d", priv->step,
            NULL
        );
        begin_dying(gobj);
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
GOBJ_DEFINE_GCLASS(C_TEST37_LOGIN_BRAKE);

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
PUBLIC int register_c_test37_login_brake(void)
{
    return create_gclass(C_TEST37_LOGIN_BRAKE);
}
