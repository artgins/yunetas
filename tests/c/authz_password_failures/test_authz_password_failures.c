/****************************************************************************
 *          test_authz_password_failures.c
 *
 *          The brake of the logins by password of C_AUTHZ.
 *
 *          Each login by password is checked with a PBKDF2 inside the loop,
 *          and up to 7.33.0 nothing counted the wrong ones: a peer tried
 *          passwords as fast as the yuno hashed them. The failed logins of
 *          ONE user from ONE address are counted now: `max_password_failures`
 *          (3 here, 5 by default) are checked with no wait; then the next
 *          login of that pair is checked only after a wait
 *          (`password_failure_wait`, 100 ms here), twice the one before each
 *          time up to `password_failure_max_wait` (200 ms here), and in
 *          between it is refused without being checked.
 *
 *          test_authz_password_failures:
 *            1. bob, a wrong password, three times from 10.1.2.3: each one
 *               "Invalid username or password."; the third starts the wait,
 *               ONE warning that says it (failures 3, wait_ms 100)
 *            2. bob, the RIGHT password, from 10.1.2.3: refused, "Too many
 *               failed logins, try again later.", not checked, ONE warning;
 *               again: refused, no warning (it was: logged in)
 *            3. bob, the right password, from 10.1.2.9: in. The failures of
 *               an address do not keep the user out from another one
 *            4. carol, a wrong password, from 10.1.2.3: checked; the right
 *               one: in. Another user of that address does not wait
 *            5. nobody@example.com, who is no user, three times and one
 *               more: refused as bob is, not checked
 *            6. yuneta, a wrong password, three times and one more from
 *               127.0.0.1: refused; yuneta with no password from 127.0.0.1
 *               (the login by the peer address): in. alice, a token, from
 *               10.1.2.3: in. Neither is counted nor waits
 *            7. bob, wrong, three times from [2001:db8:1:2::5]; the right
 *               one from [2001:db8:1:2:aaaa::9], the same /64: refused; from
 *               [2001:db8:1:3::5]: in
 *            8. erin, wrong, twice from 10.1.2.3: under the maximum
 *            9. the wait over (250 ms): bob, wrong, from 10.1.2.3: checked
 *               ("Invalid username or password."), and the wait is twice
 *               the first (wait_ms 200, failures 4, not_checked 2); the
 *               right one at once: refused
 *           10. that wait over: bob, wrong: checked, and the wait is the
 *               maximum (wait_ms 200, failures 5)
 *           11. that wait over: bob, the right password: in, and its
 *               failures are forgotten: wrong twice, both checked, and the
 *               right one: in
 *           12. ten times the maximum wait after her last failure (2 s):
 *               erin, wrong, twice: both checked, no wait started (the two
 *               of case 8 were forgotten)
 *           13. the table holds 6 pairs (`max_password_failure_records`):
 *               seven users fail once each from 10.9.9.9; the oldest pair
 *               is forgotten, ONE warning for the full table
 *           14. bob fails until he waits, and seven users more fail once
 *               each: the wait of bob is not forgotten
 *          test_authz_password_failures_off (`max_password_failures` 0):
 *            1. bob, a wrong password, ten times from 10.1.2.3: each one
 *               checked; the right one: in; alice, a token: in
 *          In both no error is logged, and no memory is left.
 *
 *          A real C_AUTHZ service over a temp tranger store, its roles and
 *          users seeded by initial_load. The logins are gobj_authenticate()
 *          on it, each from its own peer (a child of this driver, which
 *          holds what C_AUTHZ writes in the src of a session), from the
 *          actions of a timer inside the running loop. The waits are real
 *          time (CLOCK_MONOTONIC): a late timer only makes a wait longer
 *          than the one it has to be over.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <jwt.h>
#include <yunetas.h>

#ifdef BRAKE_OFF
    #define APP         "test_authz_password_failures_off"
    #define MAX_FAILURES "0"
    #define STORE       "/tmp/test_authz_password_failures_off_store"
#else
    #define APP         "test_authz_password_failures"
    #define MAX_FAILURES "3"
    #define STORE       "/tmp/test_authz_password_failures_store"
#endif
#define APP_VERSION     "1.0.0"
#define APP_SUPPORT     "<support@artgins.com>"
#define APP_DOC         "the brake of the logins by password of C_AUTHZ"
#define APP_DATETIME    ""

#define MEM_MAX_BLOCK           0
#define MEM_MAX_SYSTEM_MEMORY   0

#define TEST_ISS        "https://idp.test.example/realms/test"
#define ALICE           "alice@example.com"
#define BOB             "bob@example.com"
#define CAROL           "carol@example.com"
#define ERIN            "erin@example.com"
#define GOOD_PASSWORD   "the-password-of-the-test"
#define BAD_PASSWORD    "not-the-password-of-the-test"
#define MAX_TOKENS      1

#define INVALID         "Invalid username or password."
#define TOO_MANY        "Too many failed logins, try again later."
#define MSG_WAIT        "Too many failed password logins of a user from an address"
#define MSG_NOT_CHECKED "Password login refused and not checked"
#define MSG_FULL        "Table of failed password logins full"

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
PRIVATE int s_waits = 0;        /* warnings of a wait started */
PRIVATE int s_not_checked = 0;  /* warnings of a login refused and not checked */
PRIVATE int s_full = 0;         /* warnings of the full table */
PRIVATE int s_password_logged = 0;  /* log lines that carry a password of the test */
PRIVATE json_int_t s_wait_ms = -1;      /* of the last warning of a wait started */
PRIVATE json_int_t s_failures = -1;
PRIVATE json_int_t s_wait_not_checked = -1;
PRIVATE char *s_tokens[MAX_TOKENS] = {0};

GOBJ_DEFINE_GCLASS(C_TEST_PASSWORD_FAILURES);

typedef struct {
    hgobj   timer;
    int     phase;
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
            'gclass': 'C_TEST_PASSWORD_FAILURES',                   \n\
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
                'max_password_failures': " MAX_FAILURES ",          \n\
                'password_failure_wait': 100,                       \n\
                'password_failure_max_wait': 200,                   \n\
                'max_password_failure_records': 6,                  \n\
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
 *  Counts the warnings (and up) and the errors (and up), and the warnings
 *  of the brake, whose fields it keeps: a check reads the difference around
 *  its calls
 */
PRIVATE int count_logs(void *h, int priority, const char *bf, size_t len)
{
    s_warnings++;
    if(priority <= LOG_ERR) {
        s_errors++;
    }
    if(memmem(bf, len, MSG_WAIT, strlen(MSG_WAIT))) {
        s_waits++;
        json_t *jn_line = json_loadb(bf, len, 0, 0);
        s_wait_ms = json_integer_value(json_object_get(jn_line, "wait_ms"));
        s_failures = json_integer_value(json_object_get(jn_line, "failures"));
        s_wait_not_checked = json_integer_value(json_object_get(jn_line, "not_checked"));
        JSON_DECREF(jn_line)
    }
    if(memmem(bf, len, MSG_NOT_CHECKED, strlen(MSG_NOT_CHECKED))) {
        s_not_checked++;
    }
    if(memmem(bf, len, MSG_FULL, strlen(MSG_FULL))) {
        s_full++;
    }
    return 0;
}

/*
 *  Every line, of any priority: none carries a password of the test
 */
PRIVATE int find_passwords(void *h, int priority, const char *bf, size_t len)
{
    if(memmem(bf, len, GOOD_PASSWORD, strlen(GOOD_PASSWORD))) {
        s_password_logged++;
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
 *  A good login token of alice
 */
PRIVATE const char *alice_token(void)
{
    time_t now = time(NULL);
    return make_token(0, json_pack("{s:s, s:s, s:s, s:b, s:I, s:I}",
        "iss", TEST_ISS,
        "sid", "session-alice",
        "email", ALICE,
        "email_verified", 1,
        "iat", (json_int_t)(now - 60),
        "exp", (json_int_t)(now + 30*86400)
    ));
}

/*
 *  A peer of a login: a child of the driver, as C_IEVENT_SRV is for a
 *  real session
 */
PRIVATE hgobj open_peer(hgobj gobj, const char *peername)
{
    static int n = 0;
    char name[NAME_MAX];
    snprintf(name, sizeof(name), "peer-%d", n++);
    hgobj peer = gobj_create(name, C_TEST_PASSWORD_FAILURES, json_pack("{s:b, s:s}",
        "is_peer", 1,
        "peername", peername
    ), gobj);
    gobj_start(peer);
    return peer;
}

/*
 *  The session of the peer, if it has one, ends (EV_ON_CLOSE), and the peer
 *  goes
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
 *  A login from a peer of its own, `peername`: with a password (or none,
 *  NULL) or with a token. Its result and, of a refusal, its comment.
 */
PRIVATE void check_login(
    hgobj gobj,
    const char *what,
    const char *peername,
    const char *username,
    const char *password,   // or NULL
    const char *jwt,        // or NULL
    int expected_result,
    const char *expected_comment    // only for a refusal
)
{
    hgobj authz = gobj_find_service("authz", TRUE);
    hgobj peer = open_peer(gobj, peername);

    json_t *kw_login = json_pack("{s:s}", "dst_service", "checked");
    if(jwt) {
        json_object_set_new(kw_login, "jwt", json_string(jwt));
    } else {
        json_object_set_new(kw_login, "username", json_string(username));
        if(password) {
            json_object_set_new(kw_login, "password", json_string(password));
        }
    }
    json_t *response = gobj_authenticate(authz, kw_login, peer);

    char label[NAME_MAX];
    snprintf(label, sizeof(label), "%s: result", what);
    check_int(label, (int)kw_get_int(gobj, response, "result", -99, 0), expected_result);
    if(expected_result < 0) {
        snprintf(label, sizeof(label), "%s: comment", what);
        check_str(label, kw_get_str(gobj, response, "comment", "", 0), expected_comment);
    }
    JSON_DECREF(response)
    close_peer(peer);
}

PRIVATE void create_user(hgobj gobj, const char *username)
{
    hgobj authz = gobj_find_service("authz", TRUE);
    json_t *r = gobj_command(authz, "create-user",
        json_pack("{s:s, s:s, s:s}",
            "username", username,
            "role", "roles^operator^users",
            "password", GOOD_PASSWORD
        ),
        gobj
    );
    char label[NAME_MAX];
    snprintf(label, sizeof(label), "create-user %s with a password: result", username);
    check_int(label, (int)kw_get_int(gobj, r, "result", -99, 0), 0);
    JSON_DECREF(r)
}

#ifdef BRAKE_OFF
/***************************************************************
 *  max_password_failures 0: nothing is counted
 ***************************************************************/
PRIVATE int run_phase(hgobj gobj, int phase)
{
    create_user(gobj, BOB);
    for(int i=0; i<10; i++) {
        check_login(gobj, "1. bob, a wrong password, from 10.1.2.3", "10.1.2.3:40000",
            BOB, BAD_PASSWORD, NULL, -1, INVALID);
    }
    check_login(gobj, "1. bob, the right password, from 10.1.2.3", "10.1.2.3:40000",
        BOB, GOOD_PASSWORD, NULL, 0, "");
    check_login(gobj, "1. alice, a token, from 10.1.2.3", "10.1.2.3:40000",
        "", NULL, alice_token(), 0, "");
    check_int("1. no wait started", s_waits, 0);
    check_int("1. no login refused and not checked", s_not_checked, 0);
    return 0;
}

#else
/***************************************************************
 *  The checks of a phase. Returns the milliseconds to the next
 *  one, 0 after the last
 ***************************************************************/
PRIVATE int run_phase(hgobj gobj, int phase)
{
    int warnings_before = s_warnings;
    int waits_before = s_waits;
    int not_checked_before = s_not_checked;

    switch(phase) {
    case 0:
        create_user(gobj, BOB);
        create_user(gobj, CAROL);
        create_user(gobj, ERIN);

        /*
         *  1. Three failures: the third starts the wait
         */
        warnings_before = s_warnings;
        check_login(gobj, "1. bob, a wrong password, from 10.1.2.3", "10.1.2.3:40001",
            BOB, BAD_PASSWORD, NULL, -1, INVALID);
        check_login(gobj, "1. bob, a wrong password again", "10.1.2.3:40002",
            BOB, BAD_PASSWORD, NULL, -1, INVALID);
        check_int("1. no wait started by two failures", s_waits - waits_before, 0);
        check_login(gobj, "1. bob, a wrong password, the third", "10.1.2.3:40003",
            BOB, BAD_PASSWORD, NULL, -1, INVALID);
        check_int("1. ONE warning of the wait started", s_waits - waits_before, 1);
        check_int("1. its failures", (int)s_failures, 3);
        check_int("1. its wait_ms, password_failure_wait", (int)s_wait_ms, 100);
        check_int("1. warnings: two of each failure and the one of the wait",
            s_warnings - warnings_before, 7);

        /*
         *  2. In the wait the right password is not checked either
         */
        warnings_before = s_warnings;
        check_login(gobj, "2. bob, the RIGHT password, from 10.1.2.3", "10.1.2.3:40004",
            BOB, GOOD_PASSWORD, NULL, -1, TOO_MANY);
        check_int("2. ONE warning: refused and not checked", s_not_checked - not_checked_before, 1);
        check_int("2. and no other", s_warnings - warnings_before, 1);
        check_login(gobj, "2. bob, the right password again", "10.1.2.3:40005",
            BOB, GOOD_PASSWORD, NULL, -1, TOO_MANY);
        check_int("2. no warning for the second one", s_warnings - warnings_before, 1);

        /*
         *  3. Another address
         */
        warnings_before = s_warnings;
        check_login(gobj, "3. bob, the right password, from 10.1.2.9", "10.1.2.9:40000",
            BOB, GOOD_PASSWORD, NULL, 0, "");
        check_int("3. no warning", s_warnings - warnings_before, 0);

        /*
         *  4. Another user of the address
         */
        check_login(gobj, "4. carol, a wrong password, from 10.1.2.3", "10.1.2.3:40006",
            CAROL, BAD_PASSWORD, NULL, -1, INVALID);
        check_login(gobj, "4. carol, the right password, from 10.1.2.3", "10.1.2.3:40007",
            CAROL, GOOD_PASSWORD, NULL, 0, "");

        /*
         *  5. Who is no user waits as a user does
         */
        waits_before = s_waits;
        for(int i=0; i<3; i++) {
            check_login(gobj, "5. nobody, who is no user, from 10.1.2.3", "10.1.2.3:40008",
                "nobody@example.com", BAD_PASSWORD, NULL, -1, INVALID);
        }
        check_int("5. ONE warning of the wait started", s_waits - waits_before, 1);
        check_login(gobj, "5. nobody, once more", "10.1.2.3:40009",
            "nobody@example.com", BAD_PASSWORD, NULL, -1, TOO_MANY);

        /*
         *  6. The login by the peer address, and the one with a token
         */
        for(int i=0; i<3; i++) {
            check_login(gobj, "6. yuneta, a wrong password, from 127.0.0.1", "127.0.0.1:40000",
                "yuneta", BAD_PASSWORD, NULL, -1, INVALID);
        }
        check_login(gobj, "6. yuneta, a wrong password once more", "127.0.0.1:40001",
            "yuneta", BAD_PASSWORD, NULL, -1, TOO_MANY);
        warnings_before = s_warnings;
        check_login(gobj, "6. yuneta, no password, from 127.0.0.1", "127.0.0.1:40002",
            "yuneta", NULL, NULL, 0, "");
        check_login(gobj, "6. alice, a token, from 10.1.2.3", "10.1.2.3:40010",
            "", NULL, alice_token(), 0, "");
        check_int("6. no warning", s_warnings - warnings_before, 0);

        /*
         *  7. An ipv6 is its /64
         */
        for(int i=0; i<3; i++) {
            check_login(gobj, "7. bob, a wrong password, from [2001:db8:1:2::5]",
                "[2001:db8:1:2::5]:40000",
                BOB, BAD_PASSWORD, NULL, -1, INVALID);
        }
        check_login(gobj, "7. bob, the right password, from [2001:db8:1:2:aaaa::9]",
            "[2001:db8:1:2:aaaa::9]:40000",
            BOB, GOOD_PASSWORD, NULL, -1, TOO_MANY);
        check_login(gobj, "7. bob, the right password, from [2001:db8:1:3::5]",
            "[2001:db8:1:3::5]:40000",
            BOB, GOOD_PASSWORD, NULL, 0, "");

        /*
         *  8. Under the maximum
         */
        waits_before = s_waits;
        check_login(gobj, "8. erin, a wrong password, from 10.1.2.3", "10.1.2.3:40011",
            ERIN, BAD_PASSWORD, NULL, -1, INVALID);
        check_login(gobj, "8. erin, a wrong password again", "10.1.2.3:40012",
            ERIN, BAD_PASSWORD, NULL, -1, INVALID);
        check_int("8. no wait started", s_waits - waits_before, 0);
        return 250;

    case 1:
        /*
         *  9. The first wait is over: one login is checked, and it starts
         *  a wait twice as long
         */
        check_login(gobj, "9. bob, a wrong password, the wait over", "10.1.2.3:40013",
            BOB, BAD_PASSWORD, NULL, -1, INVALID);
        check_int("9. ONE warning of the wait started", s_waits - waits_before, 1);
        check_int("9. its failures", (int)s_failures, 4);
        check_int("9. its wait_ms, twice the first", (int)s_wait_ms, 200);
        check_int("9. its not_checked: the two of case 2", (int)s_wait_not_checked, 2);
        check_login(gobj, "9. bob, the right password at once", "10.1.2.3:40014",
            BOB, GOOD_PASSWORD, NULL, -1, TOO_MANY);
        return 350;

    case 2:
        /*
         *  10. The wait does not pass its maximum
         */
        check_login(gobj, "10. bob, a wrong password, the second wait over", "10.1.2.3:40015",
            BOB, BAD_PASSWORD, NULL, -1, INVALID);
        check_int("10. its failures", (int)s_failures, 5);
        check_int("10. its wait_ms, password_failure_max_wait", (int)s_wait_ms, 200);
        check_int("10. its not_checked: the one of case 9", (int)s_wait_not_checked, 1);
        return 350;

    case 3:
        /*
         *  11. A login that passes forgets the failures
         */
        check_login(gobj, "11. bob, the right password, the third wait over", "10.1.2.3:40016",
            BOB, GOOD_PASSWORD, NULL, 0, "");
        check_login(gobj, "11. bob, a wrong password", "10.1.2.3:40017",
            BOB, BAD_PASSWORD, NULL, -1, INVALID);
        check_login(gobj, "11. bob, a wrong password again", "10.1.2.3:40018",
            BOB, BAD_PASSWORD, NULL, -1, INVALID);
        check_int("11. no wait started", s_waits - waits_before, 0);
        check_login(gobj, "11. bob, the right password", "10.1.2.3:40019",
            BOB, GOOD_PASSWORD, NULL, 0, "");
        return 1300;

    case 4:
        /*
         *  12. Time forgets them too: 2 s (ten times the maximum wait)
         *  after the two failures of case 8
         */
        check_login(gobj, "12. erin, a wrong password, 2 s after", "10.1.2.3:40020",
            ERIN, BAD_PASSWORD, NULL, -1, INVALID);
        check_login(gobj, "12. erin, a wrong password again", "10.1.2.3:40021",
            ERIN, BAD_PASSWORD, NULL, -1, INVALID);
        check_int("12. no wait started", s_waits - waits_before, 0);

        /*
         *  13. The table is bounded: erin's pair is the one in it (the
         *  others were forgotten in passing), seven more fill it over
         */
        {
            int full_before = s_full;
            for(int i=0; i<7; i++) {
                char username[NAME_MAX];
                snprintf(username, sizeof(username), "user%d@example.com", i);
                check_login(gobj, "13. a user that fails once from 10.9.9.9", "10.9.9.9:40000",
                    username, BAD_PASSWORD, NULL, -1, INVALID);
            }
            check_int("13. ONE warning of the full table", s_full - full_before, 1);
            /*
             *  erin's two failures went with the oldest pair: two more are
             *  under the maximum again
             */
            waits_before = s_waits;
            check_login(gobj, "13. erin, a wrong password, her pair forgotten", "10.1.2.3:40022",
                ERIN, BAD_PASSWORD, NULL, -1, INVALID);
            check_login(gobj, "13. erin, a wrong password again", "10.1.2.3:40023",
                ERIN, BAD_PASSWORD, NULL, -1, INVALID);
            check_int("13. no wait started", s_waits - waits_before, 0);
        }

        /*
         *  14. A pair that waits is not the one forgotten
         */
        waits_before = s_waits;
        for(int i=0; i<3; i++) {
            check_login(gobj, "14. bob, a wrong password", "10.1.2.3:40024",
                BOB, BAD_PASSWORD, NULL, -1, INVALID);
        }
        check_int("14. a wait started", s_waits - waits_before, 1);
        for(int i=0; i<7; i++) {
            char username[NAME_MAX];
            snprintf(username, sizeof(username), "other%d@example.com", i);
            check_login(gobj, "14. a user that fails once from 10.9.9.9", "10.9.9.9:40001",
                username, BAD_PASSWORD, NULL, -1, INVALID);
        }
        check_login(gobj, "14. bob, the right password, his wait not forgotten", "10.1.2.3:40025",
            BOB, GOOD_PASSWORD, NULL, -1, TOO_MANY);
        return 0;

    default:
        return 0;
    }
}
#endif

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
 *  Each fire runs the checks of a phase, which say when the next one is;
 *  after the last, set_yuno_must_die(), from inside the running loop.
 */
PRIVATE int ac_timer(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    if(priv->phase < 0) {
        JSON_DECREF(kw)
        set_yuno_must_die();
        return 0;
    }
    int next = run_phase(gobj, priv->phase);
    if(next > 0) {
        priv->phase++;
        set_timeout(priv->timer, next);
    } else {
        priv->phase = -1;
        set_timeout(priv->timer, 10);
    }
    JSON_DECREF(kw)
    return 0;
}

/*
 *  A peer whose session C_AUTHZ drops: none here
 */
PRIVATE int ac_drop(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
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

PRIVATE int register_c_test_password_failures(void)
{
    ev_action_t st_idle[] = {
        {EV_TIMEOUT,            ac_timer,               0},
        {EV_DROP,               ac_drop,                0},
        {0, 0, 0}
    };
    states_t states[] = {
        {ST_IDLE, st_idle},
        {0, 0}
    };
    event_type_t event_types[] = {
        {EV_TIMEOUT,            0},
        {EV_DROP,               0},
        {EV_ON_CLOSE,           EVF_OUTPUT_EVENT},
        {0, 0}
    };
    hgclass gc = gclass_create(
        C_TEST_PASSWORD_FAILURES,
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
    return register_c_test_password_failures();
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
    gobj_log_register_handler("find_passwords", 0, find_passwords, 0);
    gobj_log_add_handler("find_passwords", "find_passwords", LOG_OPT_ALL, 0);

    unsigned long memory_check_list[] = {0, 0};
    set_memory_check_list(memory_check_list);
    set_auto_kill_time(30);    // a hang must not hang the suite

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
    check_int("no log line carries a password of the test", s_password_logged, 0);
    size_t leaked = get_cur_system_memory();
    check_int("no memory leak", (int)leaked, 0);

    result += s_result;
    printf("\n%s: %s\n", APP, result == 0? "PASS" : "FAIL");
    return test_exit_code(result);
}
