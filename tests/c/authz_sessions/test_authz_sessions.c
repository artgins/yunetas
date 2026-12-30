/****************************************************************************
 *          test_authz_sessions.c
 *
 *          The sessions of a user in C_AUTHZ: one entry of `__sessions` per
 *          CONNECTION, whatever the session of the IdP its token names.
 *
 *          Two tabs of a browser, a reconnection, a token somebody copied:
 *          several connections that log in with ONE token, so with one
 *          `sid`. Up to 7.33.0 the `sid` of the token was the key of the
 *          session, so they shared one entry of `__sessions`: the close of
 *          any of them removed it, and what walks the sessions of a user
 *          (max_sessions, disable-user, delete-user, EV_REJECT_USER) did not
 *          reach the others.
 *
 *            1. alice logs in from two peers with ONE token: two sessions,
 *               each with an id of its own (not the `sid`, which each
 *               entry keeps), the same in the `__session_id__` of its
 *               channel, in the answer and in EV_AUTHZ_USER_LOGIN
 *            2. the first peer closes: its EV_AUTHZ_USER_LOGOUT carries ITS
 *               session, and the session of the second one stays
 *            3. disable-user alice: the second peer is dropped (it was not:
 *               the command answered "User disabled" and the peer stayed
 *               in session)
 *            4. max_sessions counts sessions of the IdP, not
 *               connections: max_sessions 2, three peers with one token:
 *               none is dropped (the agents that share a token, the tabs
 *               of a browser); three tokens of three sessions of the IdP:
 *               the oldest one is dropped
 *            5. max_sessions 1, two peers with two sessions of the IdP: the
 *               first one is dropped; it closes; a third peer logs in: the
 *               second one is dropped (it was not: the close of the first
 *               had removed the entry of the second, and two sessions lived
 *               with a maximum of one)
 *            6. a token with no `sid` (an IdP that gives none), two peers:
 *               two sessions with an id, and an empty `sid`; EV_REJECT_USER
 *               drops both; their close logs no error (it was ONE entry of
 *               key "", and "__session_id__ not found", an ERROR, at each
 *               close)
 *            7. delete-user of a user in session on two peers of one token:
 *               both dropped
 *            8. a subscriber of EV_AUTHZ_USER_LOGIN refuses the login: the
 *               answer is -1 and no session is left (it was: with the
 *               pointer of a channel that never opened, and it counted for
 *               max_sessions)
 *            9. a real C_IEVENT_SRV whose connection ends inside its
 *               EV_IDENTITY_CARD_ACK: its session ends (it stayed: the
 *               channel publishes no EV_ON_CLOSE of a client whose open it
 *               did not publish, and the EV_DROP of that session reached
 *               the next client of the channel)
 *           10. `keep_periods` of C_AUTHZ is the one of its store, and the
 *               store takes the logins (users_accesses) as a history
 *          and no error is logged, and no memory is left.
 *
 *          A real C_AUTHZ service over a temp tranger store, its roles and
 *          users seeded by initial_load. The logins are gobj_authenticate()
 *          on it, each from its own peer (a child of this driver, which
 *          holds what C_AUTHZ writes in the src of a session), from a timer
 *          action inside the running loop. In 9 the peer is the transport
 *          of the C_IEVENT_SRV (`closes_at_write`).
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <jwt.h>
#include <yunetas.h>

#define APP             "test_authz_sessions"
#define STORE           "/tmp/test_authz_sessions_store"
#define APP_VERSION     "1.0.0"
#define APP_SUPPORT     "<support@artgins.com>"
#define APP_DOC         "one session of C_AUTHZ per connection"
#define APP_DATETIME    ""

#define MEM_MAX_BLOCK           0
#define MEM_MAX_SYSTEM_MEMORY   0

#define TEST_ISS        "https://idp.test.example/realms/test"
#define ALICE           "alice@example.com"
#define ALICE_SID       "sid-of-the-idp-0451"
#define BOB             "bob@example.com"
#define MAX_TOKENS      6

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
PRIVATE int s_warnings = 0;     /* logs of priority WARNING and up */
PRIVATE int s_errors = 0;       /* logs of priority ERROR and up */
PRIVATE char *s_tokens[MAX_TOKENS] = {0};
PRIVATE json_t *s_login_kw = NULL;  /* the kw of the last EV_AUTHZ_USER_LOGIN */
PRIVATE json_t *s_logout_kw = NULL; /* the kw of the last EV_AUTHZ_USER_LOGOUT */
PRIVATE BOOL s_refuse_login = FALSE; /* the driver refuses the next EV_AUTHZ_USER_LOGIN */
PRIVATE int s_writes = 0;           /* what the C_IEVENT_SRV of 9 wrote */

GOBJ_DEFINE_GCLASS(C_TEST_AUTHZ_SESSIONS);

typedef struct {
    hgobj   timer;
    BOOL    dying;
    int     drops;      // of a peer: the EV_DROP it got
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
            'gclass': 'C_TEST_AUTHZ_SESSIONS',                      \n\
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
                'keep_periods': {'users_accesses': 5},              \n\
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
                            'id': 'root',                           \n\
                            'description': 'everything',            \n\
                            'realm_id': '*',                        \n\
                            'service': '*',                         \n\
                            'permission': '*'                       \n\
                        },                                          \n\
                        {                                           \n\
                            'id': 'operator',                       \n\
                            'description': 'may log in checked',    \n\
                            'realm_id': '*',                        \n\
                            'service': 'checked'                    \n\
                        }                                           \n\
                    ],                                              \n\
                    'users': [                                      \n\
                        {'id': 'yuneta', 'roles': ['roles^root^users']}, \n\
                        {'id': '" ALICE "', 'roles': ['roles^operator^users']} \n\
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
        printf("FAIL %-70s got %d expected %d\n", name, got, expected);
        s_result += -1;
    } else {
        printf("ok   %-70s (%d)\n", name, got);
    }
}

PRIVATE void check_str(const char *name, const char *got, const char *expected)
{
    if(strcmp(got, expected)!=0) {
        printf("FAIL %-70s got '%s' expected '%s'\n", name, got, expected);
        s_result += -1;
    } else {
        printf("ok   %-70s ('%s')\n", name, got);
    }
}

/*
 *  Counts the warnings (and up) and the errors (and up): a check reads the
 *  difference around its calls
 */
PRIVATE int count_logs(void *h, int priority, const char *bf, size_t len)
{
    s_warnings++;
    if(priority <= LOG_ERR) {
        s_errors++;
    }
    return 0;
}

/*
 *  A token of the test issuer: its claims, signed with the key of the
 *  config. Kept in s_tokens (gbmem), freed at the end.
 */
PRIVATE const char *make_token(int slot, json_t *claims /* owned */)
{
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

    jwt_builder_enable_iat(b, 0);   // the iat is the claims'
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
 *  A good login token of the user, of the session `sid` of the IdP (NULL:
 *  the token has no sid)
 */
PRIVATE const char *user_token(int slot, const char *email, const char *sid)
{
    time_t now = time(NULL);
    json_t *claims = json_pack("{s:s, s:s, s:b, s:I, s:I}",
        "iss", TEST_ISS,
        "email", email,
        "email_verified", 1,
        "iat", (json_int_t)(now - 60),
        "exp", (json_int_t)(now + 30*86400)
    );
    if(sid) {
        json_object_set_new(claims, "sid", json_string(sid));
    }
    return make_token(slot, claims);
}

/*
 *  A peer of a login: a child of the driver, as C_IEVENT_SRV is for a
 *  real session
 */
PRIVATE hgobj open_peer(hgobj gobj, const char *name, const char *peername)
{
    hgobj peer = gobj_create(name, C_TEST_AUTHZ_SESSIONS, json_pack("{s:b, s:s}",
        "is_peer", 1,
        "peername", peername
    ), gobj);
    gobj_start(peer);
    return peer;
}

/*
 *  The peer logs in with the token: the result, and the session_id of the
 *  answer in `session_id`
 */
PRIVATE int login(hgobj peer, const char *jwt, char *session_id, size_t session_id_size)
{
    hgobj authz = gobj_find_service("authz", TRUE);
    json_t *response = gobj_authenticate(
        authz,
        json_pack("{s:s, s:s}",
            "dst_service", "checked",
            "jwt", jwt
        ),
        peer
    );
    int result = (int)kw_get_int(0, response, "result", -99, 0);
    if(session_id) {
        snprintf(session_id, session_id_size, "%s",
            kw_get_str(0, response, "session_id", "", 0));
    }
    JSON_DECREF(response)
    return result;
}

PRIVATE int drops_of(hgobj peer)
{
    PRIVATE_DATA *priv = gobj_priv_data(peer);
    return priv->drops;
}

/*
 *  The session of the peer ends (EV_ON_CLOSE) and the peer goes
 */
PRIVATE void close_peer(hgobj peer)
{
    if(!empty_string(gobj_read_str_attr(peer, "__session_id__"))) {
        gobj_publish_event(peer, EV_ON_CLOSE, json_object());
    }
    gobj_stop(peer);
    gobj_destroy(peer);
}

/*
 *  The `__sessions` of alice, as the command `users` gives them (owned),
 *  or NULL
 */
PRIVATE json_t *alice_sessions(hgobj gobj)
{
    hgobj authz = gobj_find_service("authz", TRUE);
    json_t *r = gobj_command(authz, "users",
        json_pack("{s:{s:s}}", "filter", "id", ALICE),
        gobj
    );
    json_t *sessions = json_object_get(
        json_array_get(kw_get_list(gobj, r, "data", 0, 0), 0),
        "__sessions"
    );
    json_incref(sessions);
    JSON_DECREF(r)
    return sessions;
}

PRIVATE int alice_sessions_count(hgobj gobj)
{
    json_t *sessions = alice_sessions(gobj);
    int count = json_is_object(sessions)? (int)json_object_size(sessions) : -1;
    JSON_DECREF(sessions)
    return count;
}

/*
 *  Whether the sessions of alice hold one of this channel, under its
 *  `__session_id__`
 */
PRIVATE int has_session_of(hgobj gobj, hgobj peer)
{
    json_t *sessions = alice_sessions(gobj);
    json_t *session = json_object_get(sessions, gobj_read_str_attr(peer, "__session_id__"));
    int has = (json_is_object(session) &&
        (hgobj)(uintptr_t)json_integer_value(json_object_get(session, "channel_gobj")) == peer)?
        1 : 0;
    JSON_DECREF(sessions)
    return has;
}

PRIVATE int command_result(hgobj gobj, const char *command, json_t *kw /* owned */)
{
    hgobj authz = gobj_find_service("authz", TRUE);
    json_t *r = gobj_command(authz, command, kw, gobj);
    int result = (int)kw_get_int(gobj, r, "result", -99, 0);
    JSON_DECREF(r)
    return result;
}

PRIVATE void run_checks(hgobj gobj)
{
    hgobj authz = gobj_find_service("authz", TRUE);
    gobj_subscribe_event(authz, EV_AUTHZ_USER_LOGIN, 0, gobj);
    gobj_subscribe_event(authz, EV_AUTHZ_USER_LOGOUT, 0, gobj);

    const char *token = user_token(0, ALICE, ALICE_SID);
    int errors_before = s_errors;
    char id_a[80], id_b[80];

    /*
     *  1. Two peers, one token
     */
    hgobj peer_a = open_peer(gobj, "peer-a", "10.1.2.3:40001");
    hgobj peer_b = open_peer(gobj, "peer-b", "10.1.2.3:40002");
    check_int("1. alice from peer a: result", login(peer_a, token, id_a, sizeof(id_a)), 0);
    JSON_DECREF(s_login_kw)
    check_int("1. alice from peer b, the same token: result",
        login(peer_b, token, id_b, sizeof(id_b)), 0);
    check_int("1. two sessions of alice", alice_sessions_count(gobj), 2);
    check_int("1. the session of peer a has an id", empty_string(id_a)? 0 : 1, 1);
    check_int("1. the two sessions have different ids", strcmp(id_a, id_b)==0? 0 : 1, 1);
    check_int("1. the id of a session is not the sid of the token",
        strcmp(id_a, ALICE_SID)==0? 0 : 1, 1);
    check_str("1. the __session_id__ of peer a is the session_id of its answer",
        gobj_read_str_attr(peer_a, "__session_id__"), id_a);
    check_str("1. the __session_id__ of peer b is the session_id of its answer",
        gobj_read_str_attr(peer_b, "__session_id__"), id_b);
    check_int("1. peer a has its session", has_session_of(gobj, peer_a), 1);
    check_int("1. peer b has its session", has_session_of(gobj, peer_b), 1);
    check_str("1. EV_AUTHZ_USER_LOGIN of peer b: session`id",
        kw_get_str(gobj, s_login_kw, "session`id", "", 0), id_b);
    check_str("1. EV_AUTHZ_USER_LOGIN of peer b: session`sid, the session of the IdP",
        kw_get_str(gobj, s_login_kw, "session`sid", "", 0), ALICE_SID);
    check_str("1. the jwt_payload of the channel keeps the sid of the token",
        kw_get_str(gobj, gobj_read_json_attr(peer_b, "jwt_payload"), "sid", "", 0), ALICE_SID);

    /*
     *  2. The first one closes
     */
    JSON_DECREF(s_logout_kw)
    close_peer(peer_a);
    check_str("2. the close of peer a: EV_AUTHZ_USER_LOGOUT carries its session",
        kw_get_str(gobj, s_logout_kw, "session`id", "", 0), id_a);
    check_int("2. one session of alice left", alice_sessions_count(gobj), 1);
    check_int("2. peer b keeps its session", has_session_of(gobj, peer_b), 1);

    /*
     *  3. disable-user reaches the one that stayed
     */
    check_int("3. disable-user alice: result",
        command_result(gobj, "disable-user", json_pack("{s:s}", "username", ALICE)), 0);
    check_int("3. peer b dropped", drops_of(peer_b), 1);
    check_int("3. no session of alice left", alice_sessions_count(gobj), 0);
    hgobj peer_c = open_peer(gobj, "peer-c", "10.1.2.3:40003");
    int warnings_before = s_warnings;
    check_int("3. alice, disabled, from peer c: refused", login(peer_c, token, NULL, 0), -1);
    check_int("3. one warning (User disabled)", s_warnings - warnings_before, 1);
    close_peer(peer_c);
    close_peer(peer_b);
    check_int("3. enable-user alice: result",
        command_result(gobj, "enable-user", json_pack("{s:s}", "username", ALICE)), 0);

    /*
     *  4. max_sessions 2, three peers of one token
     */
    check_int("4. set-max-sessions alice 2: result",
        command_result(gobj, "set-max-sessions",
            json_pack("{s:s, s:i}", "username", ALICE, "max_sessions", 2)), 0);
    peer_a = open_peer(gobj, "peer-a", "10.1.2.3:40001");
    peer_b = open_peer(gobj, "peer-b", "10.1.2.3:40002");
    peer_c = open_peer(gobj, "peer-c", "10.1.2.3:40003");
    warnings_before = s_warnings;
    check_int("4. alice from peer a: result", login(peer_a, token, NULL, 0), 0);
    check_int("4. alice from peer b: result", login(peer_b, token, NULL, 0), 0);
    check_int("4. alice from peer c, the same token: result", login(peer_c, token, NULL, 0), 0);
    check_int("4. one session of the IdP: peer a not dropped", drops_of(peer_a), 0);
    check_int("4. one session of the IdP: peer b not dropped", drops_of(peer_b), 0);
    check_int("4. one session of the IdP: no warning", s_warnings - warnings_before, 0);
    check_int("4. three connections of alice", alice_sessions_count(gobj), 3);
    close_peer(peer_a);
    close_peer(peer_b);
    close_peer(peer_c);
    check_int("4. no session of alice left", alice_sessions_count(gobj), 0);

    const char *token_2 = user_token(3, ALICE, "sid-of-the-idp-0452");
    const char *token_3 = user_token(4, ALICE, "sid-of-the-idp-0453");
    peer_a = open_peer(gobj, "peer-a", "10.1.2.3:40001");
    peer_b = open_peer(gobj, "peer-b", "10.1.2.3:40002");
    peer_c = open_peer(gobj, "peer-c", "10.1.2.3:40003");
    check_int("4. alice from peer a, session 1 of the IdP: result", login(peer_a, token, NULL, 0), 0);
    check_int("4. alice from peer b, session 2 of the IdP: result", login(peer_b, token_2, NULL, 0), 0);
    warnings_before = s_warnings;
    check_int("4. alice from peer c, session 3 of the IdP: result", login(peer_c, token_3, NULL, 0), 0);
    check_int("4. peer a, the oldest session, dropped", drops_of(peer_a), 1);
    check_int("4. peer b not dropped", drops_of(peer_b), 0);
    check_int("4. one warning (the drop)", s_warnings - warnings_before, 1);
    check_int("4. two sessions of alice", alice_sessions_count(gobj), 2);
    JSON_DECREF(s_logout_kw)
    close_peer(peer_a);
    check_int("4. the close of the dropped peer: EV_AUTHZ_USER_LOGOUT with no session",
        (s_logout_kw && !kw_has_key(s_logout_kw, "session"))? 1 : 0, 1);
    check_int("4. still two sessions of alice", alice_sessions_count(gobj), 2);
    close_peer(peer_b);
    close_peer(peer_c);
    check_int("4. no session of alice left", alice_sessions_count(gobj), 0);

    /*
     *  5. max_sessions 1: the close of a dropped peer takes nothing of the
     *  one that dropped it
     */
    check_int("5. set-max-sessions alice 1: result",
        command_result(gobj, "set-max-sessions",
            json_pack("{s:s, s:i}", "username", ALICE, "max_sessions", 1)), 0);
    peer_a = open_peer(gobj, "peer-a", "10.1.2.3:40001");
    peer_b = open_peer(gobj, "peer-b", "10.1.2.3:40002");
    peer_c = open_peer(gobj, "peer-c", "10.1.2.3:40003");
    check_int("5. alice from peer a: result", login(peer_a, token, NULL, 0), 0);
    check_int("5. alice from peer b, another session of the IdP: result",
        login(peer_b, token_2, NULL, 0), 0);
    check_int("5. peer a dropped", drops_of(peer_a), 1);
    close_peer(peer_a);
    check_int("5. peer b keeps its session after the close of peer a",
        has_session_of(gobj, peer_b), 1);
    check_int("5. alice from peer c, a third session of the IdP: result",
        login(peer_c, token_3, NULL, 0), 0);
    check_int("5. peer b dropped", drops_of(peer_b), 1);
    check_int("5. one session of alice", alice_sessions_count(gobj), 1);
    close_peer(peer_b);
    close_peer(peer_c);
    check_int("5. set-max-sessions alice 0: result",
        command_result(gobj, "set-max-sessions",
            json_pack("{s:s, s:i}", "username", ALICE, "max_sessions", 0)), 0);

    /*
     *  6. A token with no sid
     */
    const char *token_no_sid = user_token(1, ALICE, NULL);
    peer_a = open_peer(gobj, "peer-a", "10.1.2.3:40001");
    peer_b = open_peer(gobj, "peer-b", "10.1.2.3:40002");
    JSON_DECREF(s_login_kw)
    check_int("6. alice from peer a, a token with no sid: result",
        login(peer_a, token_no_sid, id_a, sizeof(id_a)), 0);
    check_int("6. its session has an id", empty_string(id_a)? 0 : 1, 1);
    check_str("6. its session has an empty sid",
        kw_get_str(gobj, s_login_kw, "session`sid", "(none)", 0), "");
    check_int("6. alice from peer b, the same token: result",
        login(peer_b, token_no_sid, id_b, sizeof(id_b)), 0);
    check_int("6. two sessions of alice", alice_sessions_count(gobj), 2);
    int dropped = gobj_send_event(authz, EV_REJECT_USER,
        json_pack("{s:s}", "username", ALICE), gobj);
    check_int("6. EV_REJECT_USER alice: sessions dropped", dropped, 2);
    check_int("6. peer a dropped", drops_of(peer_a), 1);
    check_int("6. peer b dropped", drops_of(peer_b), 1);
    close_peer(peer_a);
    close_peer(peer_b);

    /*
     *  7. delete-user (bob: a user of the initial load is immutable)
     */
    check_int("7. create-user bob: result",
        command_result(gobj, "create-user",
            json_pack("{s:s, s:s}", "username", BOB, "role", "roles^operator^users")), 0);
    const char *token_bob = user_token(2, BOB, "sid-of-bob");
    peer_a = open_peer(gobj, "peer-a", "10.1.2.3:40001");
    peer_b = open_peer(gobj, "peer-b", "10.1.2.3:40002");
    check_int("7. bob from peer a: result", login(peer_a, token_bob, NULL, 0), 0);
    check_int("7. bob from peer b, the same token: result", login(peer_b, token_bob, NULL, 0), 0);
    check_int("7. errors up to here", s_errors - errors_before, 0);
    check_int("7. delete-user bob force=1: result",
        command_result(gobj, "delete-user",
            json_pack("{s:s, s:b}", "username", BOB, "force", 1)), 0);
    check_int("7. peer a dropped", drops_of(peer_a), 1);
    check_int("7. peer b dropped", drops_of(peer_b), 1);
    /*
     *  Their channels close after the user is gone: each logout is
     *  published, and it is no error (up to 7.44.5, "User not found")
     */
    JSON_DECREF(s_logout_kw)
    close_peer(peer_a);
    check_str("7. the close of peer a: EV_AUTHZ_USER_LOGOUT of the deleted user",
        kw_get_str(gobj, s_logout_kw, "username", "(none)", 0), BOB);
    close_peer(peer_b);
    check_int("7. and no error", s_errors - errors_before, 0);

    /*
     *  8. The driver, a subscriber of EV_AUTHZ_USER_LOGIN, refuses
     */
    int sessions_before = alice_sessions_count(gobj);
    peer_a = open_peer(gobj, "peer-a", "10.1.2.3:40001");
    JSON_DECREF(s_logout_kw)
    s_refuse_login = TRUE;
    check_int("8. alice from peer a, refused by a subscriber: result",
        login(peer_a, token, NULL, 0), -1);
    s_refuse_login = FALSE;
    check_int("8. no session is left", alice_sessions_count(gobj), sessions_before);
    check_str("8. the channel has no session", gobj_read_str_attr(peer_a, "__session_id__"), "");
    check_str("8. EV_AUTHZ_USER_LOGOUT carries the session of the refused login",
        kw_get_str(gobj, s_logout_kw, "session`id", "(none)", 0),
        kw_get_str(gobj, s_login_kw, "session`id", "", 0));
    json_t *dl_subs = gobj_find_subscriptions(peer_a, EV_ON_CLOSE, 0, authz);
    check_int("8. C_AUTHZ waits for no close of it", (int)json_array_size(dl_subs), 0);
    JSON_DECREF(dl_subs)
    close_peer(peer_a);

    /*
     *  10. The retention of the logins
     */
    hgobj tranger_authz = gobj_find_service("tranger_authz", TRUE);
    check_int("10. keep_periods reaches the store of C_AUTHZ",
        (int)kw_get_int(gobj, gobj_read_json_attr(tranger_authz, "keep_periods"), "users_accesses", 0, 0), 5);
    json_t *jn_desc = tranger2_topic_desc(gobj_read_pointer_attr(tranger_authz, "tranger"), "users_accesses");
    check_int("10. the logins are a history", json_is_true(json_object_get(jn_desc, "history")), 1);
    JSON_DECREF(jn_desc)

    /*
     *  9. The connection of a C_IEVENT_SRV ends inside its ACK
     */
    hgobj srv = gobj_create_pure_child("srv", C_IEVENT_SRV, 0, gobj);
    hgobj transport = gobj_create_pure_child("transport", C_TEST_AUTHZ_SESSIONS,
        json_pack("{s:b, s:b, s:s, s:s}",
            "is_peer", 1,
            "closes_at_write", 1,
            "peername", "10.1.2.3:40009",
            "sockname", "10.1.2.4:1800"
        ),
        srv
    );
    gobj_set_bottom_gobj(srv, transport);
    gobj_start(srv);    // its bottom starts with it
    gobj_send_event(srv, EV_ON_OPEN, json_object(), transport);
    gbuffer_t *gbuf = iev_create_to_gbuffer(gobj, EV_IDENTITY_CARD,
        json_pack("{s:s, s:{s:[{s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s}]}}",
            "jwt", token,
            "__md_iev__",
                "ievent_gate_stack",
                    "dst_yuno", "",
                    "dst_role", APP,
                    "dst_service", "checked",
                    "src_yuno", "",
                    "src_role", "a_client",
                    "src_service", "a_service",
                    "user", "",
                    "host", ""
        )
    );
    JSON_DECREF(s_login_kw)
    JSON_DECREF(s_logout_kw)
    gobj_send_event(srv, EV_ON_MESSAGE,
        json_pack("{s:I}", "gbuffer", (json_int_t)(uintptr_t)gbuf), transport);
    check_int("9. the gate wrote its ack, and nothing else", s_writes, 1);
    check_str("9. alice logged in",
        kw_get_str(gobj, s_login_kw, "username", "", 0), ALICE);
    check_str("9. the channel is closed", gobj_current_state(srv), ST_DISCONNECTED);
    check_int("9. no session is left", alice_sessions_count(gobj), sessions_before);
    check_str("9. EV_AUTHZ_USER_LOGOUT carries the session of that login",
        kw_get_str(gobj, s_logout_kw, "session`id", "(none)", 0),
        kw_get_str(gobj, s_login_kw, "session`id", "", 0));
    gobj_stop(transport);
    gobj_stop(srv);
    gobj_destroy(srv);

    gobj_unsubscribe_event(authz, EV_AUTHZ_USER_LOGIN, 0, gobj);
    gobj_unsubscribe_event(authz, EV_AUTHZ_USER_LOGOUT, 0, gobj);
    JSON_DECREF(s_login_kw)
    JSON_DECREF(s_logout_kw)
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

/*
 *  The kw of the last login and logout of C_AUTHZ, kept for the checks
 */
PRIVATE int ac_authz_user_login(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    JSON_DECREF(s_login_kw)
    s_login_kw = kw;
    return s_refuse_login? -1 : 0;
}

PRIVATE int ac_authz_user_logout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    JSON_DECREF(s_logout_kw)
    s_logout_kw = kw;
    return 0;
}

/*
 *  A peer whose session C_AUTHZ drops: a real channel would close, the
 *  check closes it
 */
PRIVATE int ac_drop(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    priv->drops++;
    JSON_DECREF(kw)
    return 0;
}

/*
 *  What the C_IEVENT_SRV of 9 writes: the connection ends here, inside the
 *  write
 */
PRIVATE int ac_write(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    s_writes++;
    KW_DECREF(kw)
    if(gobj_read_bool_attr(gobj, "closes_at_write")) {
        gobj_send_event(src, EV_ON_CLOSE, json_object(), gobj);
    }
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
SDATA (DTP_BOOLEAN,     "closes_at_write",  SDF_RD,     "0",        "A transport whose connection ends inside the first write"),
SDATA (DTP_STRING,      "peername",         SDF_RD,     "",         "Peer name"),
SDATA (DTP_STRING,      "sockname",         SDF_RD,     "",         "Sock name"),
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

PRIVATE int register_c_test_authz_sessions(void)
{
    ev_action_t st_idle[] = {
        {EV_TIMEOUT,            ac_timer,               0},
        {EV_AUTHZ_USER_LOGIN,   ac_authz_user_login,    0},
        {EV_AUTHZ_USER_LOGOUT,  ac_authz_user_logout,   0},
        {EV_DROP,               ac_drop,                0},
        {EV_SEND_MESSAGE,       ac_write,               0},
        {0, 0, 0}
    };
    states_t states[] = {
        {ST_IDLE, st_idle},
        {0, 0}
    };
    event_type_t event_types[] = {
        {EV_TIMEOUT,            0},
        {EV_AUTHZ_USER_LOGIN,   0},
        {EV_AUTHZ_USER_LOGOUT,  0},
        {EV_DROP,               0},
        {EV_SEND_MESSAGE,       0},
        {EV_ON_CLOSE,           EVF_OUTPUT_EVENT},
        {0, 0}
    };
    hgclass gc = gclass_create(
        C_TEST_AUTHZ_SESSIONS,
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
    return register_c_test_authz_sessions();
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

    check_int("no error logged", s_errors, 0);
    size_t leaked = get_cur_system_memory();
    check_int("no memory leak", (int)leaked, 0);

    result += s_result;
    printf("\n%s: %s\n", APP, result == 0? "PASS" : "FAIL");
    return test_exit_code(result);
}
