/****************************************************************************
 *          test_authz_accepted_clients.c
 *
 *          The clients whose login tokens a yuno takes (C_AUTHZ
 *          `accepted_clients`).
 *
 *          Any client of a realm gets tokens with the same issuer. With a
 *          list, a login token opens a session only if its `azp`, the client
 *          that it was issued to, is in the list.
 *
 *          test_authz_accepted_clients (accepted_clients ["app-one",
 *          "app-three"]):
 *            1. alice, by app-one: a session
 *            2. alice, by app-two: refused, "The token is of a client not
 *               accepted here", ONE warning, that names app-two
 *            3. alice, by app-two, with app-one in the aud: refused the same,
 *               the aud is not the client
 *            4. alice, no azp: refused, "The token does not say its client
 *               (azp)", ONE warning
 *            5. alice, an azp that is a number: refused as with no azp
 *            6. bob, by app-three: a session
 *            7. the local method verify_jwt (no audience: a login token),
 *               alice by app-two: refused, no log
 *            8. verify_jwt, alice by app-one: good
 *          test_authz_accepted_clients_any (no accepted_clients, the
 *            default): the same eight, all good, no warning.
 *          test_authz_accepted_clients_text (accepted_clients "app-one", a
 *            text): a list of one. The same eight, and bob by app-three is
 *            refused too.
 *          test_authz_accepted_clients_wrong (accepted_clients a dict): one
 *            ERROR at the start, and the eight are refused, "The accepted
 *            clients are not well configured here". Up to 7.44.5 a text and
 *            a dict were an empty list: any client.
 *          In all, no log line carries a token of the test, and every
 *          session opened is closed (EV_ON_CLOSE) before the end.
 *
 *          A real C_AUTHZ service over a temp tranger store, its role and
 *          users seeded by initial_load. The logins are gobj_authenticate()
 *          on it, each from its own peer (a child of this driver, which
 *          holds what C_AUTHZ writes in the src of a session), from a timer
 *          action inside the running loop.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <syslog.h>
#include <jwt.h>
#include <yunetas.h>

#ifdef ANY_CLIENT
    #define APP         "test_authz_accepted_clients_any"
    #define ACCEPTED    ""
    #define STORE       "/tmp/test_authz_accepted_clients_any_store"
#elif defined(ONE_CLIENT)
    #define APP         "test_authz_accepted_clients_text"
    #define ACCEPTED    "'accepted_clients': 'app-one',"
    #define STORE       "/tmp/test_authz_accepted_clients_text_store"
#elif defined(WRONG_CLIENTS)
    #define APP         "test_authz_accepted_clients_wrong"
    #define ACCEPTED    "'accepted_clients': {'app-one': true},"
    #define STORE       "/tmp/test_authz_accepted_clients_wrong_store"
#else
    #define APP         "test_authz_accepted_clients"
    #define ACCEPTED    "'accepted_clients': ['app-one', 'app-three'],"
    #define STORE       "/tmp/test_authz_accepted_clients_store"
#endif
#define APP_VERSION     "1.0.0"
#define APP_SUPPORT     "<support@artgins.com>"
#define APP_DOC         "the clients of the login tokens in C_AUTHZ"
#define APP_DATETIME    ""

#define MEM_MAX_BLOCK           0
#define MEM_MAX_SYSTEM_MEMORY   0

#define TEST_ISS        "https://idp.test.example/realms/test"
#define ALICE           "alice@example.com"
#define BOB             "bob@example.com"
#define NO_AZP          ""
#define AZP_NUMBER      "5"     // sent as a number
#define MAX_TOKENS      8

/*
 *  The key of the test issuer (its jwks is in the config, the same `k`):
 *  base64url of 32 ASCII bytes. A test key, good for nothing else.
 */
PRIVATE const char *LOGIN_JWK =
    "{\"kty\":\"oct\",\"k\":\"eXVuZXRhLW9wZXJhdG9yLXRlc3Qta2V5LTAxMjM0NTY\","
    "\"alg\":\"HS256\",\"use\":\"sig\"}";

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE int s_result = 0;       /* accumulated check result, read after entry_point */
PRIVATE int s_refused = 0;      /* warnings of a client not accepted */
PRIVATE int s_named = 0;        /* those that name app-two */
PRIVATE int s_warnings = 0;     /* logs of priority WARNING and up */
PRIVATE int s_misconfigured = 0;    /* errors of an attribute of a wrong type */
PRIVATE int s_token_logged = 0; /* log lines that carry a token of the test */
PRIVATE char *s_tokens[MAX_TOKENS] = {0};

GOBJ_DEFINE_GCLASS(C_TEST_ACCEPTED_CLIENTS);

typedef struct {
    hgobj   timer;
    BOOL    dying;
} PRIVATE_DATA;

/***************************************************************
 *              Config (single quotes -> double at runtime)
 ***************************************************************/
PRIVATE char fixed_config[]= "\
{                                                                   \n\
    'yuno': {                                                       \n\
        'yuno_role': '" APP "',                                     \n\
        'tags': ['test', 'yunetas']                                 \n\
    }                                                               \n\
}                                                                   \n\
";
PRIVATE char variable_config[]= "\
{                                                                   \n\
    'environment': {                                                \n\
        'work_dir': '/tmp',                                         \n\
        'console_log_handlers': {},                                 \n\
        'daemon_log_handlers': {}                                   \n\
    },                                                              \n\
    'yuno': {                                                       \n\
        'autoplay': true,                                           \n\
        'required_services': [],                                    \n\
        'public_services': [],                                      \n\
        'service_descriptor': {},                                   \n\
        'realm_owner': 'test',                                      \n\
        'realm_id':    'test',                                      \n\
        'trace_levels': {}                                          \n\
    },                                                              \n\
    'services': [                                                   \n\
        {                                                           \n\
            'name': 'checked',                                      \n\
            'gclass': 'C_TEST_ACCEPTED_CLIENTS',                           \n\
            'default_service': true,                                \n\
            'autostart': true,                                      \n\
            'autoplay': true                                        \n\
        },                                                          \n\
        {                                                           \n\
            'name': 'authz',                                        \n\
            'gclass': 'C_AUTHZ',                                    \n\
            'autostart': true,                                      \n\
            'autoplay': true,                                       \n\
            'kw': {                                                 \n\
                'tranger_path': '" STORE "',                        \n\
                'master': true,                                     \n\
                " ACCEPTED "                                        \n\
                'jwks': [                                           \n\
                    {                                               \n\
                        'kid': '" TEST_ISS "',                      \n\
                        'kty': 'oct',                               \n\
                        'alg': 'HS256',                             \n\
                        'k': 'eXVuZXRhLW9wZXJhdG9yLXRlc3Qta2V5LTAxMjM0NTY' \n\
                    }                                               \n\
                ],                                                  \n\
                'initial_load': {                                   \n\
                    'roles': [                                      \n\
                        {                                           \n\
                            'id': 'operator',                       \n\
                            'description': 'may log in checked',    \n\
                            'realm_id': '*',                        \n\
                            'service': 'checked'                    \n\
                        }                                           \n\
                    ],                                              \n\
                    'users': [                                      \n\
                        {'id': '" ALICE "', 'roles': ['roles^operator^users']}, \n\
                        {'id': '" BOB "', 'roles': ['roles^operator^users']} \n\
                    ]                                               \n\
                }                                                   \n\
            }                                                       \n\
        }                                                           \n\
    ]                                                               \n\
}                                                                   \n\
";

/***************************************************************
 *              Helpers
 ***************************************************************/
PRIVATE void check_int(const char *name, int got, int expected)
{
    if(got != expected) {
        printf("FAIL %-60s got %d expected %d\n", name, got, expected);
        s_result += -1;
    } else {
        printf("ok   %-60s (%d)\n", name, got);
    }
}

PRIVATE void check_str(const char *name, const char *got, const char *expected)
{
    if(strcmp(got, expected)!=0) {
        printf("FAIL %-60s got '%s' expected '%s'\n", name, got, expected);
        s_result += -1;
    } else {
        printf("ok   %-60s ('%s')\n", name, got);
    }
}

/*
 *  Counts the warnings (and up), those of a client not accepted, and the
 *  lines that carry a token of the test: a check reads the difference around
 *  one call.
 */
PRIVATE int count_logs(void *h, int priority, const char *bf, size_t len)
{
    s_warnings++;
    const char *misconfigured = "accepted_clients is not a list of clients";
    if(priority == LOG_ERR && memmem(bf, len, misconfigured, strlen(misconfigured))) {
        s_misconfigured++;
    }
    const char *refused = "Authentication failed: token of a client not accepted here";
    if(memmem(bf, len, refused, strlen(refused))) {
        s_refused++;
        const char *named = "\"azp\": \"app-two\"";
        if(memmem(bf, len, named, strlen(named))) {
            s_named++;
        }
    }
    return 0;
}

PRIVATE int find_tokens(void *h, int priority, const char *bf, size_t len)
{
    for(int i=0; i<MAX_TOKENS; i++) {
        if(s_tokens[i] && memmem(bf, len, s_tokens[i], strlen(s_tokens[i]))) {
            s_token_logged++;
        }
    }
    return 0;
}

/*
 *  A login token of the test issuer for `email`, issued to the client `azp`
 *  and for `aud` (none when it is empty), expiring in an hour. Kept in
 *  s_tokens (gbmem) to look for in the log and to be freed at the end.
 */
PRIVATE const char *make_login_token(int slot, const char *email, const char *azp, const char *aud)
{
    time_t now = time(NULL);
    char sid[32];
    snprintf(sid, sizeof(sid), "session-%d", slot);    // the session id C_AUTHZ takes
    json_t *claims = json_pack("{s:s, s:s, s:s, s:b, s:I}",
        "iss", TEST_ISS,
        "sid", sid,
        "email", email,
        "email_verified", 1,
        "exp", (json_int_t)(now + 3600)
    );
    if(strcmp(azp, AZP_NUMBER)==0) {
        json_object_set_new(claims, "azp", json_integer(atoi(azp)));
    } else if(!empty_string(azp)) {
        json_object_set_new(claims, "azp", json_string(azp));
    }
    if(!empty_string(aud)) {
        json_object_set_new(claims, "aud", json_string(aud));
    }

    jwk_set_t *jwk_set = jwks_create(LOGIN_JWK);
    const jwk_item_t *key = jwk_set? jwks_item_get(jwk_set, 0) : NULL;
    jwt_builder_t *b = key? jwt_builder_new() : NULL;
    if(!b || jwt_builder_setkey(b, JWT_ALG_HS256, key) != 0) {
        gobj_log_error(0, 0,
            "function", "%s", __FUNCTION__,
            "msgset",   "%s", MSGSET_INTERNAL,
            "msg",      "%s", "test token builder not made",
            NULL
        );
        if(b) {
            jwt_builder_free(b);
        }
        if(jwk_set) {
            jwks_free(jwk_set);
        }
        JSON_DECREF(claims)
        return "";
    }

    const char *name; json_t *jn_value;
    json_object_foreach(claims, name, jn_value) {
        jwt_value_t jval;
        if(json_is_string(jn_value)) {
            jwt_set_SET_STR(&jval, name, json_string_value(jn_value));
        } else if(json_is_boolean(jn_value)) {
            jwt_set_SET_BOOL(&jval, name, json_is_true(jn_value)? 1 : 0);
        } else {
            jwt_set_SET_INT(&jval, name, (jwt_long_t)json_integer_value(jn_value));
        }
        jwt_builder_claim_set(b, &jval);
    }
    s_tokens[slot] = jwt_builder_generate(b);
    jwt_builder_free(b);
    jwks_free(jwk_set);
    JSON_DECREF(claims)
    if(!s_tokens[slot]) {
        gobj_log_error(0, 0,
            "function", "%s", __FUNCTION__,
            "msgset",   "%s", MSGSET_INTERNAL,
            "msg",      "%s", "test token not generated",
            NULL
        );
        return "";
    }
    return s_tokens[slot];
}

/*
 *  A login with the token of `slot`, from a peer of its own: its result,
 *  its comment, the warnings of a client not accepted it logged (and those
 *  that name app-two), and the user of the session. A session opened is
 *  closed (EV_ON_CLOSE) and the peer goes.
 */
PRIVATE void check_login(
    hgobj gobj,
    const char *what,
    int slot,
    const char *email,
    const char *azp,
    const char *aud,
    int expected_result,
    const char *expected_comment,   // only for a refusal
    int expected_refused,
    int expected_named
)
{
    const char *token = make_login_token(slot, email, azp, aud);
    hgobj authz = gobj_find_service("authz", TRUE);

    char name[NAME_MAX];
    snprintf(name, sizeof(name), "peer-%d", slot);
    hgobj peer = gobj_create(name, C_TEST_ACCEPTED_CLIENTS, json_pack("{s:b, s:s}",
        "is_peer", 1,
        "peername", "127.0.0.1:40000"
    ), gobj);
    gobj_start(peer);

    int refused_before = s_refused;
    int named_before = s_named;
    json_t *response = gobj_authenticate(authz, json_pack("{s:s, s:s}",
        "jwt", token,
        "dst_service", "checked"
    ), peer);

    int result = (int)kw_get_int(gobj, response, "result", -99, 0);
    char label[NAME_MAX];
    snprintf(label, sizeof(label), "%s: result", what);
    check_int(label, result, expected_result);
    if(expected_result < 0) {
        snprintf(label, sizeof(label), "%s: comment", what);
        check_str(label, kw_get_str(gobj, response, "comment", "", 0), expected_comment);
    } else {
        snprintf(label, sizeof(label), "%s: the user of the session", what);
        check_str(label, gobj_read_str_attr(peer, "__username__"), email);
    }
    snprintf(label, sizeof(label), "%s: warnings of the client", what);
    check_int(label, s_refused - refused_before, expected_refused);
    snprintf(label, sizeof(label), "%s: and they name app-two", what);
    check_int(label, s_named - named_before, expected_named);
    JSON_DECREF(response)

    if(result == 0) {
        gobj_publish_event(peer, EV_ON_CLOSE, json_object());
    }
    gobj_stop(peer);
    gobj_destroy(peer);
}

/*
 *  The local method verify_jwt with no audience (a login token)
 */
PRIVATE void check_verify(
    hgobj gobj,
    const char *what,
    int slot,
    const char *email,
    const char *azp,
    int expected_result,
    const char *expected_comment    // only for a refusal
)
{
    const char *token = make_login_token(slot, email, azp, "");
    hgobj authz = gobj_find_service("authz", TRUE);

    int warnings_before = s_warnings;
    json_t *response = gobj_local_method(authz, "verify_jwt",
        json_pack("{s:s}", "jwt", token), gobj);

    char label[NAME_MAX];
    snprintf(label, sizeof(label), "%s: result", what);
    check_int(label, (int)kw_get_int(gobj, response, "result", -99, 0), expected_result);
    if(expected_result < 0) {
        snprintf(label, sizeof(label), "%s: comment", what);
        check_str(label, kw_get_str(gobj, response, "comment", "", 0), expected_comment);
    }
    snprintf(label, sizeof(label), "%s: logs nothing", what);
    check_int(label, s_warnings - warnings_before, 0);
    JSON_DECREF(response)
}

PRIVATE void run_checks(hgobj gobj)
{
    int limited = 1;            // app-two, and a token with no client
    int one = 0;                // app-one
    int three = 0;              // app-three
    int misconfigured = 0;
    const char *not_accepted = "The token is of a client not accepted here";
    const char *no_client = "The token does not say its client (azp)";
#ifdef ANY_CLIENT
    limited = 0;
#endif
#ifdef ONE_CLIENT
    three = 1;
#endif
#ifdef WRONG_CLIENTS
    one = three = misconfigured = 1;
    not_accepted = no_client = "The accepted clients are not well configured here";
#endif
    const int refused = limited? -1 : 0;

    check_int("0. errors of the attribute", s_misconfigured, misconfigured);
    check_login(gobj, "1. alice by app-one", 0, ALICE, "app-one", "",
        one? -1 : 0, not_accepted, one, 0);
    check_login(gobj, "2. alice by app-two", 1, ALICE, "app-two", "",
        refused, not_accepted, limited, limited);
    check_login(gobj, "3. alice by app-two, for app-one", 2, ALICE, "app-two", "app-one",
        refused, not_accepted, limited, limited);
    check_login(gobj, "4. alice, no azp", 3, ALICE, NO_AZP, "app-one",
        refused, no_client, limited, 0);
    check_login(gobj, "5. alice, the azp a number", 4, ALICE, AZP_NUMBER, "",
        refused, no_client, limited, 0);
    check_login(gobj, "6. bob by app-three", 5, BOB, "app-three", "",
        three? -1 : 0, not_accepted, three, 0);
    check_verify(gobj, "7. verify_jwt, alice by app-two", 6, ALICE, "app-two",
        refused, not_accepted);
    check_verify(gobj, "8. verify_jwt, alice by app-one", 7, ALICE, "app-one",
        one? -1 : 0, not_accepted);
}

/***************************************************************
 *              Framework Methods
 ***************************************************************/
PRIVATE void mt_create(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    if(!gobj_read_bool_attr(gobj, "is_peer")) {
        priv->timer = gobj_create_pure_child(gobj_name(gobj), C_TIMER, 0, gobj);
    }
}

PRIVATE void mt_destroy(hgobj gobj)
{
    /*  The driver's tokens, made by libjwt with gbmem: freed before the audit  */
    if(!gobj_read_bool_attr(gobj, "is_peer")) {
        for(int i=0; i<MAX_TOKENS; i++) {
            GBMEM_FREE(s_tokens[i])
        }
    }
}

PRIVATE int mt_start(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    if(priv->timer) {
        gobj_start(priv->timer);
    }
    return 0;
}

PRIVATE int mt_stop(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    if(priv->timer) {
        gobj_stop(priv->timer);
    }
    return 0;
}

PRIVATE int mt_play(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    set_timeout(priv->timer, 10);   // fire once, inside the loop
    return 0;
}

PRIVATE int mt_pause(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    clear_timeout(priv->timer);
    return 0;
}

/***************************************************************
 *              Actions
 ***************************************************************/
/*
 *  First fire: run the checks, then arm the death timer. Second fire:
 *  set_yuno_must_die(), from inside the running loop.
 */
PRIVATE int ac_timer(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    if(priv->dying) {
        JSON_DECREF(kw)
        set_yuno_must_die();
        return 0;
    }
    run_checks(gobj);
    priv->dying = TRUE;
    set_timeout(priv->timer, 10);
    JSON_DECREF(kw)
    return 0;
}

/***************************************************************
 *              GClass registration
 ***************************************************************/
/*
 *  The driver, and each peer of a login: C_AUTHZ writes the user, the
 *  session and the token's payload in the src of a session, reads its
 *  peername, and subscribes to its EV_ON_CLOSE
 */
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type------------name----------------flag--------default-----description--*/
SDATA (DTP_BOOLEAN,     "is_peer",          SDF_RD,     "0",        "A peer of a login, not the driver"),
SDATA (DTP_STRING,      "peername",         SDF_RD,     "",         "Peer name"),
SDATA (DTP_STRING,      "__username__",     SDF_VOLATIL,"",         "The user of the session"),
SDATA (DTP_STRING,      "__session_id__",   SDF_VOLATIL,"",         "The session"),
SDATA (DTP_JSON,        "jwt_payload",      SDF_VOLATIL,"{}",       "The payload of the token of the session"),
SDATA_END()
};

PRIVATE const GMETHODS gmt = {
    .mt_create = mt_create,
    .mt_destroy = mt_destroy,
    .mt_start  = mt_start,
    .mt_stop   = mt_stop,
    .mt_play   = mt_play,
    .mt_pause  = mt_pause,
};

PRIVATE int register_c_test_accepted_clients(void)
{
    ev_action_t st_idle[] = {
        {EV_TIMEOUT, ac_timer, 0},
        {0, 0, 0}
    };
    states_t states[] = {
        {ST_IDLE, st_idle},
        {0, 0}
    };
    event_type_t event_types[] = {
        {EV_TIMEOUT,    0},
        {EV_ON_CLOSE,   EVF_OUTPUT_EVENT},
        {0, 0}
    };
    hgclass gc = gclass_create(
        C_TEST_ACCEPTED_CLIENTS,
        event_types,
        states,
        &gmt,
        0,                          // lmt
        attrs_table,
        sizeof(PRIVATE_DATA),
        0,                          // authz_table
        0,                          // command_table
        0,                          // trace_level
        0                           // gclass_flag
    );
    return gc ? 0 : -1;
}

PRIVATE int register_yuno_and_more(void)
{
    return register_c_test_accepted_clients();
}

/***************************************************************************
 *              Main
 ***************************************************************************/
int main(int argc, char *argv[])
{
    glog_init();
    gobj_log_add_handler("stdout", "stdout", LOG_OPT_ALL, 0);
    gobj_log_register_handler("count_logs", 0, count_logs, 0);
    gobj_log_add_handler("count_logs", "count_logs", LOG_OPT_UP_WARNING, 0);
    gobj_log_register_handler("find_tokens", 0, find_tokens, 0);
    gobj_log_add_handler("find_tokens", "find_tokens", LOG_OPT_ALL, 0);

    unsigned long memory_check_list[] = {0, 0};
    set_memory_check_list(memory_check_list);
    set_auto_kill_time(20);    // a hang must not hang the suite

    helper_quote2doublequote(fixed_config);
    helper_quote2doublequote(variable_config);

    /*  The store must exist before C_AUTHZ autostarts (it checks is_directory).  */
    rmrdir(STORE);
    mkrdir(STORE, 02770);

    yuneta_setup(
        NULL,                   // persistent_attrs
        NULL,                   // command_parser
        NULL,                   // stats_parser
        NULL,                   // authz_checker: C_AUTHZ's
        NULL,                   // authentication_parser: C_AUTHZ's
        MEM_MAX_BLOCK,
        MEM_MAX_SYSTEM_MEMORY
    );

    int result = yuneta_entry_point(
        argc, argv,
        APP, APP_VERSION, APP_SUPPORT, APP_DOC, APP_DATETIME,
        fixed_config,
        variable_config,
        register_yuno_and_more,
        NULL                    // cleaning
    );

    rmrdir(STORE);

    check_int("no log line carries a token of the test", s_token_logged, 0);
    size_t leaked = get_cur_system_memory();
    check_int("no memory leak", (int)leaked, 0);

    printf("\n%s: %s\n", APP, (s_result == 0 && result == 0) ? "PASS" : "FAIL");
    return (s_result != 0 || result != 0)? -1 : 0;
}
