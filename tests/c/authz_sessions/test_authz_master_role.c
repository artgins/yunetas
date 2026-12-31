/****************************************************************************
 *          test_authz_master_role.c
 *
 *          A C_AUTHZ that is the master of its store, and the last record of
 *          a role is damaged: what the role denies is not known, so the
 *          store is not used. Nobody logs in with a token, it is said once,
 *          and a master does not try again.
 *
 *          test_authz_master_role_deleted.c is this same test with that role
 *          deleted by the operator: its damaged record is of a node that is
 *          not there. The store is used, and alice logs in.
 *
 *          The driver makes the store before C_AUTHZ opens it, with a
 *          tranger of its own that it closes.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <fcntl.h>
#include <dirent.h>
#include <unistd.h>
#include <jwt.h>
#include <yunetas.h>

#include "../../../kernel/c/root-linux/src/treedb_schema_authzs.c"

#ifdef ROLE_DELETED
    #define APP         "test_authz_master_role_deleted"
    #define STORE       "/tmp/test_authz_master_role_deleted_store"
#else
    #define APP         "test_authz_master_role"
    #define STORE       "/tmp/test_authz_master_role_store"
#endif
#define APP_VERSION     "1.0.0"
#define APP_SUPPORT     "<support@artgins.com>"
#define APP_DOC         "a C_AUTHZ master with a role that is not read"
#define APP_DATETIME    ""

#define MEM_MAX_BLOCK           0
#define MEM_MAX_SYSTEM_MEMORY   0

#define TEST_ISS        "https://idp.test.example/realms/test"
#define ALICE           "alice@example.com"
#define MAX_TOKENS      1
#define DB              "treedb_authzs"
#define NO_TRY_MS       7000    // a replica tries again at 5 seconds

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
PRIVATE int s_times_closed = 0; /* what C_AUTHZ says of its db */
PRIVATE int s_times_open = 0;
PRIVATE char *s_tokens[MAX_TOKENS] = {0};

GOBJ_DEFINE_GCLASS(C_TEST_AUTHZ_MASTER);

typedef struct {
    hgobj   timer;
    hgobj   peer;       // of the driver: who logs in
    BOOL    waited;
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
            'gclass': 'C_TEST_AUTHZ_MASTER',                       \n\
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
                'on_critical_error': 0,                             \n\
                'jwks': [                                           \n\
                    {                                               \n\
                        'kid': '" TEST_ISS "',                      \n\
                        'kty': 'oct',                               \n\
                        'alg': 'HS256',                             \n\
                        'k': 'eXVuZXRhLW9wZXJhdG9yLXRlc3Qta2V5LTAxMjM0NTY' \n\
                    }                                               \n\
                ]                                                   \n\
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

/*
 *  Counts what C_AUTHZ says of its db
 */
PRIVATE int count_logs(void *h, int priority, const char *bf, size_t len)
{
    s_times_closed += strstr(bf, "The authz db cannot be opened, authz only to local access")? 1: 0;
    s_times_open += strstr(bf, "The authz db is open again")? 1: 0;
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

PRIVATE int login(hgobj peer, const char *jwt)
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
    JSON_DECREF(response)
    return result;
}

/*
 *  The last byte of the last record of a node in the disk is another one. A
 *  second call puts the good one back.
 *  Its file is the last one of the node: the year of its last write
 */
PRIVATE void flip_last_record(const char *topic_name, const char *id)
{
    char path[PATH_MAX];
    char file[NAME_MAX + 1] = "";
    build_path(path, sizeof(path), STORE, topic_name, "keys", id, NULL);
    DIR *dir = opendir(path);
    struct dirent *entry;
    while(dir && (entry = readdir(dir))) {
        if(strstr(entry->d_name, ".json") && strcmp(entry->d_name, file) > 0) {
            snprintf(file, sizeof(file), "%s", entry->d_name);
        }
    }
    if(dir) {
        closedir(dir);
    }
    build_path(path, sizeof(path), STORE, topic_name, "keys", id, file, NULL);
    unsigned char last = 0;
    int fd = open(path, O_RDWR|O_CLOEXEC);
    off_t size = fd >= 0? lseek(fd, 0, SEEK_END): 0;
    BOOL damaged = size > 0 && pread(fd, &last, 1, size - 1) == 1;
    last ^= 0xFF;
    damaged = damaged && pwrite(fd, &last, 1, size - 1) == 1;
    if(fd >= 0) {
        close(fd);
    }
    check_int("the last byte of the record changed", damaged, 1);
}

/*
 *  The store as a yuno left it, and then a role is damaged
 */
PRIVATE void make_store(void)
{
    json_t *tranger = tranger2_startup(
        0,
        json_pack("{s:s, s:s, s:b, s:i}",
            "path", STORE,
            "filename_mask", "%Y",
            "master", 1,
            "on_critical_error", 0
        ),
        yuno_event_loop()
    );
    helper_quote2doublequote(treedb_schema_authzs);
    treedb_open_db(tranger, DB, legalstring2json(treedb_schema_authzs, TRUE), 0);

    json_t *role = treedb_create_node(tranger, DB, "roles", json_pack("{s:s, s:s, s:s, s:s}",
        "id", "login",
        "description", "may log in checked",
        "realm_id", "*",
        "service", "checked"
    ));
    treedb_create_node(tranger, DB, "roles", json_pack("{s:s, s:s, s:s, s:s, s:s, s:b}",
        "id", "no-commands",
        "description", "denies the commands of checked",
        "realm_id", "*",
        "service", "checked",
        "permission", "__execute_command__",
        "deny", 1
    ));
    json_t *alice = treedb_create_node(tranger, DB, "users", json_pack("{s:s, s:b}",
        "id", ALICE,
        "disabled", 0
    ));
    treedb_link_nodes(tranger, "users", role, alice);

    flip_last_record("roles", "no-commands");
#ifdef ROLE_DELETED
    check_int("the role deleted",
        tranger2_delete_key(tranger, "roles", "no-commands"), 0);
#endif
    treedb_close_db(tranger, DB);
    tranger2_shutdown(tranger);
}

/***************************************************************
 *              Framework Methods
 ***************************************************************/
PRIVATE void mt_create(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    if(!gobj_read_bool_attr(gobj, "is_peer")) {
        priv->timer = gobj_create_pure_child(gobj_name(gobj), C_TIMER0, 0, gobj);
        make_store();  // this service is created before `authz`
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
    set_timeout0(priv->timer, 10);   // the checks run inside the loop
    return 0;
}

PRIVATE int mt_pause(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    clear_timeout0(priv->timer);
    return 0;
}

/***************************************************************
 *              Actions
 ***************************************************************/
PRIVATE int ac_timer(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    JSON_DECREF(kw)

    if(!priv->waited) {
        user_token(0, ALICE, "sid-of-alice");
        priv->peer = gobj_create("peer", C_TEST_AUTHZ_MASTER, json_pack("{s:b, s:s}",
            "is_peer", 1,
            "peername", "10.1.2.3:40001"
        ), gobj);
        gobj_start(priv->peer);
    }

#ifdef ROLE_DELETED
    check_int("the db is open", gobj_find_service(DB, FALSE) != NULL, 1);
    check_int("alice: result", login(priv->peer, s_tokens[0]), 0);
    gobj_publish_event(priv->peer, EV_ON_CLOSE, json_object());
#else
    check_int("the db is closed", gobj_find_service(DB, FALSE) == NULL, 1);
    check_int("alice: refused", login(priv->peer, s_tokens[0]), -1);
    if(!priv->waited) {
        /*
         *  The record is good again, and nobody looks at it until the yuno
         *  starts again
         */
        priv->waited = TRUE;
        flip_last_record("roles", "no-commands");
        set_timeout0(priv->timer, NO_TRY_MS);
        return 0;
    }
#endif
    gobj_stop(priv->peer);
    EXEC_AND_RESET(gobj_destroy, priv->peer)
    set_yuno_must_die();
    return 0;
}

/*
 *  The last act of the C_TIMER0
 */
PRIVATE int ac_stopped(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    JSON_DECREF(kw)
    return 0;
}

/***************************************************************
 *              GClass registration
 ***************************************************************/
/*
 *  The driver, and the peer of a login: C_AUTHZ writes the user, the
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

PRIVATE int register_yuno_and_more(void)
{
    ev_action_t st_idle[] = {
        {EV_TIMEOUT,            ac_timer,               0},
        {EV_STOPPED,            ac_stopped,             0},
        {0, 0, 0}
    };
    states_t states[] = {
        {ST_IDLE, st_idle},
        {0, 0}
    };
    event_type_t event_types[] = {
        {EV_TIMEOUT,            0},
        {EV_STOPPED,            0},
        {EV_ON_CLOSE,           EVF_OUTPUT_EVENT},
        {0, 0}
    };
    hgclass gc = gclass_create(
        C_TEST_AUTHZ_MASTER,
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

/***************************************************************************
 *              Main
 ***************************************************************************/
int main(int argc, char *argv[])
{
    glog_init();
    gobj_log_add_handler("stdout", "stdout", LOG_OPT_ALL, 0);
    gobj_log_register_handler("count_logs", 0, count_logs, 0);
    gobj_log_add_handler("count_logs", "count_logs", LOG_OPT_ALL, 0);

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

#ifdef ROLE_DELETED
    check_int("times that it says that the db is closed", s_times_closed, 0);
#else
    check_int("times that it says that the db is closed", s_times_closed, 1);
#endif
    check_int("times that it says that the db is open again", s_times_open, 0);
    size_t leaked = get_cur_system_memory();
    check_int("no memory leak", (int)leaked, 0);

    result += s_result;
    printf("\n%s: %s\n", APP, result == 0? "PASS" : "FAIL");
    return test_exit_code(result);
}
