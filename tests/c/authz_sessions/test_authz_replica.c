/****************************************************************************
 *          test_authz_replica.c
 *
 *          A C_AUTHZ that is not the master of its store (agent22, a gate
 *          with "Authz.master": false) follows the one that is: what the
 *          master writes counts here at once, with no restart.
 *
 *          Up to 7.34.56 the replica kept the users and the roles it read at
 *          its start: a permission taken away was still granted, a user
 *          disabled or deleted still logged in and kept its sessions, a new
 *          user was unknown.
 *
 *            1. alice has the role `runner`: she logs in from two peers and
 *               may execute commands
 *            2. the master takes the role away: refused, in session
 *            3. the master gives it again: allowed
 *            4. the master writes something else of her: her sessions stay
 *            5. the master disables her: both peers are dropped, once each
 *               (one of them closes inside its EV_DROP, as a channel can),
 *               no session is left, and she cannot log in
 *            6. the master enables her: she logs in
 *            7. the master creates bob with the role: he logs in and may
 *               execute commands
 *            8. the master deletes bob: his peer is dropped, and he cannot
 *               log in. The close of his channel, after he is gone,
 *               publishes his logout and is no error
 *            9. the master deletes the role: alice is refused
 *               Up to here no error is logged
 *            14. a record of the login history is damaged: it gives no
 *                permission, and nobody is dropped
 *            15. the record of a role is damaged: what the role denies is not
 *                known. The sessions are dropped, the db is closed, and
 *                nobody logs in with a token
 *            16. the directory of the store is not there at the next try, 5
 *                seconds later: it goes on closed, and it is tried again
 *                (test_authz_replica_taken: the directory is there, and the
 *                file of the schema is damaged, so the treedb does not open)
 *            17. the directory is there again and the master writes the
 *                role: the replica opens the db by itself, at its second
 *                try, 10 seconds after the first one
 *            18. alice logs in
 *            19. a role is damaged again, and the yuno ends with a try armed
 *          and no memory is left. Each closed db is said once, whatever the
 *          tries that fail.
 *
 *          test_authz_replica_keys.c is this same test with the store
 *          encrypted (WITH_KEYS), and these steps after the 9:
 *
 *            10. a rotation, with the new key in the file of the replica and
 *                nobody that tells it: what the master writes with the new
 *                key is read, no session is dropped
 *            11. the master disables bob, and that record is damaged before
 *                the replica reads it: the store is loaded again. bob, whose
 *                last record is not read, is not there; alice logs in again
 *            12. another rotation, with the new key in the file of the master
 *                only, and the master disables alice: the replica cannot
 *                know what it was. Her session is dropped, the db is
 *                closed, and nobody logs in with a token
 *            12. (and) the next try, with no key yet: the db goes on closed
 *            13. the new key comes to the file of the replica: it opens the
 *                db by itself, and alice is disabled. The master enables her
 *          Up to 7.45.0 bob and alice kept their sessions and their roles.
 *          It has no step 16.
 *
 *          test_authz_replica_taken.c is this same test with a C_AUTHZ that
 *          is configured as the master (AUTHZ_MASTER): the driver has its
 *          store taken, so what it gets is a replica, and it follows the
 *          master, and tries again, as one.
 *
 *          The master is a tranger with its treedb, opened by the driver
 *          before C_AUTHZ over the same store, and written with the calls
 *          of the treedb, as the C_AUTHZ of the agent does. Each step is a
 *          write and what the replica must answer, asked from a timer until
 *          it does (20 seconds at most).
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

#ifdef WITH_KEYS
    #define APP             "test_authz_replica_keys"
    #define STORE           "/tmp/test_authz_replica_keys_store"
    #define KEYS_DIR        "/tmp/test_authz_replica_keys_files"
    #define MASTER_KEYS     KEYS_DIR "/master.keys"
    #define REPLICA_KEYS    KEYS_DIR "/replica.keys"    // a copy of the other one
    #define CONFIG_KEYS     "'keys_file': '" REPLICA_KEYS "',"
    #define TIMES_RELOADED  4       // steps 11, 12, 15 and 19
    #define TIMES_CLOSED    3       // steps 12, 15 and 19
    #define TIMES_OPEN      2       // steps 13 and 17
#else
    #ifdef AUTHZ_MASTER
        #define APP         "test_authz_replica_taken"
        #define STORE       "/tmp/test_authz_replica_taken_store"
        #define ERRORS_AT_START 1   // its store is taken
        #define TIMES_CLOSED 3      // steps 15 and 19, and 16: another cause
    #else
        #define APP         "test_authz_replica"
        #define STORE       "/tmp/test_authz_replica_store"
        #define ERRORS_AT_START 0
        #define TIMES_CLOSED 2      // steps 15 and 19
    #endif
    #define CONFIG_KEYS     ""
    #define TIMES_RELOADED  2       // steps 15 and 19
    #define SCHEMA_FILE     STORE "/" DB ".treedb_schema.json"
    #define TIMES_OPEN      1       // step 17
#endif
#ifndef AUTHZ_MASTER
    #define AUTHZ_MASTER    "false"
#endif
#define APP_VERSION     "1.0.0"
#define APP_SUPPORT     "<support@artgins.com>"
#define APP_DOC         "a C_AUTHZ replica follows its master"
#define APP_DATETIME    ""

#define MEM_MAX_BLOCK           0
#define MEM_MAX_SYSTEM_MEMORY   0

#define TEST_ISS        "https://idp.test.example/realms/test"
#define ALICE           "alice@example.com"
#define BOB             "bob@example.com"
#define MAX_TOKENS      2
#define DB              "treedb_authzs"
#define STEP_MS         20000   // for the replica to answer as the master
#define FIRST_TRY_MS    9000    // a closed db is tried again at 5 seconds, and at 15
#define SECOND_TRY_MS   12000
#define STEP_FAILED_MS  500     // the same, once a step failed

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
PRIVATE int s_times_reloaded = 0;   /* what C_AUTHZ says of its db */
PRIVATE int s_times_closed = 0;
PRIVATE int s_times_open = 0;
PRIVATE int s_logouts_of_bob = 0;   /* his EV_AUTHZ_USER_LOGOUT */
PRIVATE uint64_t s_wait = 0;        /* msectimer: a step that is only a wait */
PRIVATE uint64_t s_second_try = 0;  /* msectimer: no try of a closed db is good before it */
PRIVATE char *s_tokens[MAX_TOKENS] = {0};
PRIVATE json_t *s_master = NULL;    /* the tranger of the master */
PRIVATE hgobj s_peer_a = NULL;      /* closes when the check says */
PRIVATE hgobj s_peer_b = NULL;      /* closes inside its EV_DROP */

GOBJ_DEFINE_GCLASS(C_TEST_AUTHZ_REPLICA);

typedef struct {
    hgobj   timer;
    int     step;
    uint64_t t_step;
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
            'gclass': 'C_TEST_AUTHZ_REPLICA',                      \n\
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
                'master': " AUTHZ_MASTER ",                         \n\
                'on_critical_error': 0,                             \n\
                " CONFIG_KEYS "                                     \n\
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
 *  Counts the warnings (and up) and the errors (and up): a check reads the
 *  difference around its calls
 */
PRIVATE int count_logs(void *h, int priority, const char *bf, size_t len)
{
    if(priority <= LOG_WARNING) {
        s_warnings++;
    }
    if(priority <= LOG_ERR) {
        s_errors++;
    }
    s_times_reloaded += strstr(bf, "A change of the master of the authz db cannot be read")? 1: 0;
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

/*
 *  A peer of a login: a child of the driver, as C_IEVENT_SRV is for a
 *  real session
 */
PRIVATE hgobj open_peer(hgobj gobj, const char *name, const char *peername, BOOL close_on_drop)
{
    hgobj peer = gobj_create(name, C_TEST_AUTHZ_REPLICA, json_pack("{s:b, s:s, s:b}",
        "is_peer", 1,
        "peername", peername,
        "close_on_drop", close_on_drop
    ), gobj);
    gobj_start(peer);
    return peer;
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

PRIVATE int drops_of(hgobj peer)
{
    PRIVATE_DATA *priv = gobj_priv_data(peer);
    return priv->drops;
}

/*
 *  The session of the peer ends (EV_ON_CLOSE)
 */
PRIVATE void close_session(hgobj peer)
{
    if(!empty_string(gobj_read_str_attr(peer, "__session_id__"))) {
        gobj_publish_event(peer, EV_ON_CLOSE, json_object());
        gobj_write_str_attr(peer, "__session_id__", "");
    }
}

PRIVATE void close_peer(hgobj peer)
{
    close_session(peer);
    gobj_stop(peer);
    gobj_destroy(peer);
}

/*
 *  May the user of the peer execute commands in `checked`?
 */
PRIVATE int may_execute(hgobj gobj, hgobj peer)
{
    return gobj_user_has_authz(gobj, "__execute_command__",
        json_pack("{s:s}", "command", "whatever"), peer)? 1 : 0;
}

/*
 *  The live sessions the replica has of the user, -1 with no such user
 */
PRIVATE int sessions_of(const char *username)
{
    json_t *user = gobj_get_node(
        gobj_find_service(DB, TRUE),
        "users",
        json_pack("{s:s}", "id", username),
        json_pack("{s:b}", "with_metadata", 1),
        0
    );
    int count = user? (int)json_object_size(json_object_get(user, "__sessions")) : -1;
    JSON_DECREF(user)
    return count;
}

/***************************************************************
 *              The master
 ***************************************************************/
PRIVATE json_t *master_node(const char *topic_name, const char *id)
{
    return treedb_get_node(s_master, DB, topic_name, id);
}

PRIVATE void master_create_user(const char *username)
{
    treedb_create_node(s_master, DB, "users", json_pack("{s:s, s:b}",
        "id", username,
        "disabled", 0
    ));
}

PRIVATE void master_give_role(const char *username, const char *role)
{
    treedb_link_nodes(s_master, "users", master_node("roles", role), master_node("users", username));
}

PRIVATE void master_take_role(const char *username, const char *role)
{
    treedb_unlink_nodes(s_master, "users", master_node("roles", role), master_node("users", username));
}

PRIVATE void master_update_user(const char *username, json_t *kw /* owned */)
{
    treedb_update_node(s_master, master_node("users", username), kw, TRUE);
}

PRIVATE void master_delete(const char *topic_name, const char *id)
{
    treedb_delete_node(s_master, master_node(topic_name, id), json_pack("{s:b}", "force", 1));
}

#ifdef WITH_KEYS
/*
 *  The file of keys of the replica, as an operator puts it there: beside, and
 *  then under its name
 */
PRIVATE void give_keys_to_replica(void)
{
    char keys[4096];
    int fd = open(MASTER_KEYS, O_RDONLY|O_CLOEXEC);
    ssize_t len = fd >= 0? read(fd, keys, sizeof(keys)): -1;
    if(fd >= 0) {
        close(fd);
    }
    fd = open(REPLICA_KEYS ".tmp", O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC, 0600);
    BOOL written = fd >= 0 && len > 0 && write(fd, keys, (size_t)len) == len;
    if(fd >= 0) {
        close(fd);
    }
    check_int("the keys copied to the replica",
        written && rename(REPLICA_KEYS ".tmp", REPLICA_KEYS) == 0, 1);
}

PRIVATE void rotate_keys_of_master(void)
{
    json_t *jn_info = tranger2_keys_file_rotate(0, MASTER_KEYS);
    check_int("the keys rotated", jn_info != NULL, 1);
    JSON_DECREF(jn_info)
}

#endif

/*
 *  The last byte of the last record of a node in the disk is another one.
 *  Its file is the last one of the node: the year of its last write
 */
PRIVATE void damage_last_record(const char *topic_name, const char *id)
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
    check_int("the last record damaged", damaged, 1);
}

PRIVATE void open_master(void)
{
    s_master = tranger2_startup(
        0,
        json_pack("{s:s, s:s, s:b, s:i}",
            "path", STORE,
            "filename_mask", "%Y",
            "master", 1,
            "on_critical_error", 0
        ),
        yuno_event_loop()
    );
#ifdef WITH_KEYS
    json_t *jn_info = tranger2_keys_file_create(0, MASTER_KEYS);
    JSON_DECREF(jn_info)
    give_keys_to_replica();
    check_int("the keys of the master", tranger2_set_keys_from_file(s_master, MASTER_KEYS), 0);
#endif
    helper_quote2doublequote(treedb_schema_authzs);
    treedb_open_db(s_master, DB, legalstring2json(treedb_schema_authzs, TRUE), 0);

    treedb_create_node(s_master, DB, "roles", json_pack("{s:s, s:s, s:s, s:s}",
        "id", "login",
        "description", "may log in checked",
        "realm_id", "*",
        "service", "checked"
    ));
    treedb_create_node(s_master, DB, "roles", json_pack("{s:s, s:s, s:s, s:s, s:s}",
        "id", "runner",
        "description", "may execute commands in checked",
        "realm_id", "*",
        "service", "checked",
        "permission", "__execute_command__"
    ));
    master_create_user(ALICE);
    master_give_role(ALICE, "login");
    master_give_role(ALICE, "runner");
}

/***************************************************************
 *              The steps: a write of the master, and what the
 *              replica must answer some turn of the loop later
 ***************************************************************/
PRIVATE void do_nothing(hgobj gobj)
{
}
PRIVATE BOOL has_heard_of_the_replica(hgobj gobj)
{
    /*
     *  The feeds the replica asked for, taken by the master: it feeds what
     *  it writes from then on
     */
    const char *topics[] = {"users", "roles"};
    int taken = 0;
    for(size_t i=0; i<ARRAY_SIZE(topics); i++) {
        json_t *lists = json_object_get(tranger2_topic(s_master, topics[i]), "lists");
        int idx; json_t *list;
        json_array_foreach(lists, idx, list) {
            if(json_is_true(json_object_get(list, "master_to_update_client"))) {
                taken++;
                break;
            }
        }
    }
    return taken == ARRAY_SIZE(topics)? TRUE : FALSE;
}

PRIVATE void take_the_role(hgobj gobj)
{
    master_take_role(ALICE, "runner");
}
PRIVATE BOOL alice_is_refused(hgobj gobj)
{
    return !may_execute(gobj, s_peer_a) && !may_execute(gobj, s_peer_b);
}

PRIVATE void give_the_role(hgobj gobj)
{
    check_int("2. in session all the same", sessions_of(ALICE), 2);
    master_give_role(ALICE, "runner");
}
PRIVATE BOOL alice_is_allowed(hgobj gobj)
{
    return may_execute(gobj, s_peer_a) && may_execute(gobj, s_peer_b);
}

PRIVATE void write_something_else(hgobj gobj)
{
    master_update_user(ALICE, json_pack("{s:{s:s}}", "properties", "full_name", "Alice"));
}
PRIVATE BOOL has_something_else(hgobj gobj)
{
    json_t *user = gobj_get_node(gobj_find_service(DB, TRUE), "users",
        json_pack("{s:s}", "id", ALICE), 0, 0);
    BOOL has = strcmp(
        kw_get_str(0, user, "properties`full_name", "", 0), "Alice")==0? TRUE : FALSE;
    JSON_DECREF(user)
    return has;
}

PRIVATE void disable_alice(hgobj gobj)
{
    check_int("4. no peer dropped", drops_of(s_peer_a) + drops_of(s_peer_b), 0);
    check_int("4. two sessions", sessions_of(ALICE), 2);
    master_update_user(ALICE, json_pack("{s:b}", "disabled", 1));
}
PRIVATE BOOL alice_is_out(hgobj gobj)
{
    return drops_of(s_peer_a) && drops_of(s_peer_b) && sessions_of(ALICE)==0;
}

PRIVATE void enable_alice(hgobj gobj)
{
    check_int("5. peer a dropped, once", drops_of(s_peer_a), 1);
    check_int("5. peer b dropped, once", drops_of(s_peer_b), 1);
    close_peer(s_peer_a);
    close_peer(s_peer_b);
    s_peer_a = open_peer(gobj, "peer-a", "10.1.2.3:40001", FALSE);
    s_peer_b = NULL;
    int warnings = s_warnings;
    check_int("5. alice, disabled: refused", login(s_peer_a, s_tokens[0]), -1);
    check_int("5. one warning (User disabled)", s_warnings - warnings, 1);
    master_update_user(ALICE, json_pack("{s:b}", "disabled", 0));
}
PRIVATE BOOL alice_is_enabled(hgobj gobj)
{
    json_t *user = gobj_get_node(gobj_find_service(DB, TRUE), "users",
        json_pack("{s:s}", "id", ALICE), 0, 0);
    BOOL enabled = kw_get_bool(0, user, "disabled", 1, 0)? FALSE : TRUE;
    JSON_DECREF(user)
    return enabled;
}

PRIVATE void create_bob(hgobj gobj)
{
    check_int("6. alice: result", login(s_peer_a, s_tokens[0]), 0);
    check_int("6. may execute", may_execute(gobj, s_peer_a), 1);
    master_create_user(BOB);
    master_give_role(BOB, "login");
    master_give_role(BOB, "runner");
}
PRIVATE BOOL bob_is_known(hgobj gobj)
{
    json_t *user = gobj_get_node(gobj_find_service(DB, TRUE), "users",
        json_pack("{s:s}", "id", BOB), 0, 0);
    BOOL known = json_array_size(json_object_get(user, "roles"))==2? TRUE : FALSE;
    JSON_DECREF(user)
    return known;
}

PRIVATE void delete_bob(hgobj gobj)
{
    s_peer_b = open_peer(gobj, "peer-b", "10.1.2.3:40002", FALSE);
    check_int("7. bob: result", login(s_peer_b, s_tokens[1]), 0);
    check_int("7. may execute", may_execute(gobj, s_peer_b), 1);
    master_delete("users", BOB);
}
PRIVATE BOOL bob_is_out(hgobj gobj)
{
    return drops_of(s_peer_b) && sessions_of(BOB)==-1;
}

PRIVATE void delete_the_role(hgobj gobj)
{
    check_int("8. bob's peer dropped, once", drops_of(s_peer_b), 1);
    check_int("8. alice's not", drops_of(s_peer_a), 0);
    /*
     *  The channel closes after its user is gone: the logout is published,
     *  and it is no error
     */
    int errors = s_errors;
    int logouts = s_logouts_of_bob;
    close_peer(s_peer_b);
    check_int("8. the close of bob's channel: its logout published", s_logouts_of_bob - logouts, 1);
    check_int("8. and no error", s_errors - errors, 0);
    s_peer_b = open_peer(gobj, "peer-b", "10.1.2.3:40002", FALSE);
    int warnings = s_warnings;
    check_int("8. bob, deleted: refused", login(s_peer_b, s_tokens[1]), -1);
    check_int("8. one warning", s_warnings - warnings, 1);
    close_peer(s_peer_b);
    s_peer_b = NULL;
    master_delete("roles", "runner");
}
PRIVATE BOOL alice_lost_the_role(hgobj gobj)
{
    return !may_execute(gobj, s_peer_a);
}

#ifdef WITH_KEYS
PRIVATE void rotate_and_create_bob(hgobj gobj)
{
    rotate_keys_of_master();
    give_keys_to_replica();
    tranger2_set_keys_from_file(s_master, MASTER_KEYS);
    master_create_user(BOB);
    master_give_role(BOB, "login");
}
PRIVATE BOOL bob_is_read(hgobj gobj)
{
    json_t *user = gobj_get_node(gobj_find_service(DB, TRUE), "users",
        json_pack("{s:s}", "id", BOB), 0, 0);
    BOOL known = json_array_size(json_object_get(user, "roles"))==1? TRUE : FALSE;
    JSON_DECREF(user)
    return known;
}

PRIVATE void disable_bob_and_damage_it(hgobj gobj)
{
    check_int("10. no error", s_errors, 0);
    check_int("10. alice's peer not dropped", drops_of(s_peer_a), 0);
    s_peer_b = open_peer(gobj, "peer-b", "10.1.2.3:40002", FALSE);
    check_int("10. bob: result", login(s_peer_b, s_tokens[1]), 0);
    master_update_user(BOB, json_pack("{s:b}", "disabled", 1));
    damage_last_record("users", BOB);
}
PRIVATE BOOL bob_is_not_there(hgobj gobj)
{
    return drops_of(s_peer_b) && sessions_of(BOB)==-1;
}

PRIVATE void rotate_only_the_master(hgobj gobj)
{
    check_int("11. bob's peer dropped, once", drops_of(s_peer_b), 1);
    check_int("11. alice's too, once", drops_of(s_peer_a), 1);
    check_int("11. alice is there, with no session", sessions_of(ALICE), 0);
    check_int("11. bob: refused", login(s_peer_b, s_tokens[1]), -1);
    close_peer(s_peer_b);
    close_peer(s_peer_a);
    s_peer_b = NULL;
    s_peer_a = open_peer(gobj, "peer-a", "10.1.2.3:40001", FALSE);
    check_int("11. alice: result", login(s_peer_a, s_tokens[0]), 0);

    rotate_keys_of_master();
    tranger2_set_keys_from_file(s_master, MASTER_KEYS);
    master_update_user(ALICE, json_pack("{s:b}", "disabled", 1));
}
#endif

PRIVATE BOOL the_db_is_closed(hgobj gobj)
{
    return drops_of(s_peer_a) && !gobj_find_service(DB, FALSE);
}
PRIVATE void nobody_logs_in_yet(hgobj gobj)
{
    check_int("alice, with the db closed: refused", login(s_peer_a, s_tokens[0]), -1);
}
PRIVATE BOOL the_db_is_open(hgobj gobj)
{
    return gobj_find_service(DB, FALSE)? TRUE: FALSE;
}
PRIVATE BOOL the_wait_ends(hgobj gobj)
{
    return test_msectimer(s_wait)? TRUE: FALSE;
}

/*
 *  The db is closed: its first try, in FIRST_TRY_MS, fails
 */
PRIVATE void wait_the_first_try(void)
{
    s_wait = start_msectimer(FIRST_TRY_MS);
    s_second_try = start_msectimer(SECOND_TRY_MS);
}
PRIVATE void check_the_first_try(void)
{
    check_int("after a try that fails: the db is closed", gobj_find_service(DB, FALSE) == NULL, 1);
}
PRIVATE void check_the_second_try(void)
{
    check_int("opened at the second try, that waits more", test_msectimer(s_second_try)? 1: 0, 1);
}

PRIVATE void nobody_logs_in(hgobj gobj)
{
    check_int("alice's peer dropped, once", drops_of(s_peer_a), 1);
    close_peer(s_peer_a);
    s_peer_a = open_peer(gobj, "peer-a", "10.1.2.3:40001", FALSE);
    nobody_logs_in_yet(gobj);
}

#ifdef WITH_KEYS
PRIVATE void wait_with_no_key(hgobj gobj)
{
    nobody_logs_in(gobj);
    wait_the_first_try();
}
PRIVATE void give_the_new_key(hgobj gobj)
{
    check_the_first_try();
    nobody_logs_in_yet(gobj);
    give_keys_to_replica();
}

PRIVATE void enable_alice_again(hgobj gobj)
{
    check_the_second_try();
    check_int("13. alice, disabled: refused", login(s_peer_a, s_tokens[0]), -1);
    master_update_user(ALICE, json_pack("{s:b}", "disabled", 0));
}
#endif

PRIVATE int s_errors_before = 0;
PRIVATE void damage_the_login_history(hgobj gobj)
{
#ifdef WITH_KEYS
    check_int("13. alice, enabled: result", login(s_peer_a, s_tokens[0]), 0);
#else
    check_int("9. no error since the start", s_errors, ERRORS_AT_START);
#endif
    s_errors_before = s_errors;
    treedb_create_node(s_master, DB, "users_accesses", json_pack("{s:s, s:s, s:I, s:s}",
        "id", ALICE,
        "ev", "login",
        "tm", (json_int_t)time(NULL),
        "ip", "10.1.2.3:40001"
    ));
    damage_last_record("users_accesses", ALICE);
}
PRIVATE BOOL is_not_read(hgobj gobj)
{
    return s_errors > s_errors_before;
}
PRIVATE void write_one_more_thing(hgobj gobj)
{
    master_update_user(ALICE, json_pack("{s:{s:s}}", "properties", "full_name", "Alice B"));
}
PRIVATE BOOL has_one_more_thing(hgobj gobj)
{
    json_t *user = gobj_get_node(gobj_find_service(DB, TRUE), "users",
        json_pack("{s:s}", "id", ALICE), 0, 0);
    BOOL has = strcmp(kw_get_str(0, user, "properties`full_name", "", 0), "Alice B") == 0;
    JSON_DECREF(user)
    return has;
}

PRIVATE void damage_the_login_role(const char *description)
{
    treedb_update_node(s_master, master_node("roles", "login"),
        json_pack("{s:s}", "description", description), TRUE);
    damage_last_record("roles", "login");
}
PRIVATE void damage_a_role(hgobj gobj)
{
    check_int("14. alice's peer not dropped", drops_of(s_peer_a), 0);
    check_int("14. alice in session", sessions_of(ALICE), 1);
    damage_the_login_role("To log in, in every service");
}

#ifndef WITH_KEYS
/*
 *  What the next try does not find: the directory of the store, or its schema
 */
PRIVATE void break_the_store(hgobj gobj)
{
    nobody_logs_in(gobj);
    if(ERRORS_AT_START == 0) {
        check_int("16. the store away", rename(STORE, STORE ".away"), 0);
    } else {
        check_int("16. the schema away", rename(SCHEMA_FILE, SCHEMA_FILE ".away"), 0);
        int fd = open(SCHEMA_FILE, O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC, 0660);
        check_int("16. a damaged schema", fd >= 0 && write(fd, "{", 1) == 1, 1);
        if(fd >= 0) {
            close(fd);
        }
    }
    wait_the_first_try();
}
PRIVATE void mend_the_store(void)
{
    if(ERRORS_AT_START == 0) {
        check_int("17. the store again", rename(STORE ".away", STORE), 0);
    } else {
        check_int("17. the schema again", rename(SCHEMA_FILE ".away", SCHEMA_FILE), 0);
    }
}
#endif

PRIVATE void write_the_role_again(hgobj gobj)
{
#ifdef WITH_KEYS
    nobody_logs_in(gobj);
#else
    check_the_first_try();
    nobody_logs_in_yet(gobj);
    mend_the_store();
#endif
    treedb_update_node(s_master, master_node("roles", "login"),
        json_pack("{s:s}", "description", "To log in"), TRUE);
}

PRIVATE void alice_logs_in(hgobj gobj)
{
#ifndef WITH_KEYS
    check_the_second_try();
#endif
    check_int("18. alice: result", login(s_peer_a, s_tokens[0]), 0);
}
PRIVATE BOOL no_answer(hgobj gobj)
{
    return TRUE;
}

PRIVATE void damage_the_role_again(hgobj gobj)
{
    damage_the_login_role("To log in, for the last time");
}

typedef struct {
    const char *name;
    void (*write)(hgobj gobj);
    BOOL (*answer)(hgobj gobj);
} step_t;

PRIVATE const step_t steps[] = {
    {"1. the master hears of the replica",      do_nothing,             has_heard_of_the_replica},
    {"2. the role taken away: refused",         take_the_role,          alice_is_refused},
    {"3. the role given again: allowed",        give_the_role,          alice_is_allowed},
    {"4. something else written: heard",        write_something_else,   has_something_else},
    {"5. disabled: her sessions are dropped",   disable_alice,          alice_is_out},
    {"6. enabled: heard",                       enable_alice,           alice_is_enabled},
    {"7. bob created: known, with his roles",   create_bob,             bob_is_known},
    {"8. bob deleted: his session is dropped",  delete_bob,             bob_is_out},
    {"9. the role deleted: refused",            delete_the_role,        alice_lost_the_role},
#ifdef WITH_KEYS
    {"10. a new key, written: read",            rotate_and_create_bob,  bob_is_read},
    {"11. a record damaged: the db again",      disable_bob_and_damage_it, bob_is_not_there},
    {"12. a key it has not: the db closed",     rotate_only_the_master, the_db_is_closed},
    {"12. a try with no key",                   wait_with_no_key,       the_wait_ends},
    {"13. the key comes: the db is open",       give_the_new_key,       the_db_is_open},
    {"13. alice enabled: heard",                enable_alice_again,     alice_is_enabled},
#endif
    {"14. a login damaged: not read",           damage_the_login_history, is_not_read},
    {"14. and the db follows its master",       write_one_more_thing,   has_one_more_thing},
    {"15. a role damaged: the db closed",       damage_a_role,          the_db_is_closed},
#ifndef WITH_KEYS
    {"16. a try with a broken store",           break_the_store,        the_wait_ends},
#endif
    {"17. written again: the db is open",       write_the_role_again,   the_db_is_open},
    {"18. alice logs in",                       alice_logs_in,          no_answer},
    {"19. a role damaged, for the end",         damage_the_role_again,  the_db_is_closed},
    {0, 0, 0}
};

PRIVATE void begin(hgobj gobj)
{
    gobj_subscribe_event(gobj_find_service("authz", TRUE), EV_AUTHZ_USER_LOGOUT, 0, gobj);
    user_token(0, ALICE, "sid-of-alice");
    user_token(1, BOB, "sid-of-bob");
    s_peer_a = open_peer(gobj, "peer-a", "10.1.2.3:40001", FALSE);
    s_peer_b = open_peer(gobj, "peer-b", "10.1.2.3:40002", TRUE);
    check_int("1. alice from peer a: result", login(s_peer_a, s_tokens[0]), 0);
    check_int("1. alice from peer b: result", login(s_peer_b, s_tokens[0]), 0);
    check_int("1. two sessions", sessions_of(ALICE), 2);
    check_int("1. may execute", alice_is_allowed(gobj), 1);
}

/***************************************************************
 *              Framework Methods
 ***************************************************************/
PRIVATE void mt_create(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    if(!gobj_read_bool_attr(gobj, "is_peer")) {
        priv->timer = gobj_create_pure_child(gobj_name(gobj), C_TIMER0, 0, gobj);
        priv->step = -1;
        open_master();  // this service is created before `authz`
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
    if(s_master && !gobj_read_bool_attr(gobj, "is_peer")) {
        treedb_close_db(s_master, DB);
        tranger2_shutdown(s_master);
        s_master = NULL;
    }
    return 0;
}

PRIVATE int mt_play(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    set_timeout0(priv->timer, 10);   // the steps run inside the loop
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
/*
 *  Each fire asks the replica for the answer of the step. With it, or
 *  without it at the end of its time, the next write.
 */
PRIVATE int ac_timer(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    JSON_DECREF(kw)

    if(priv->dying) {
        set_yuno_must_die();
        return 0;
    }

    if(priv->step >= 0) {
        const step_t *step = &steps[priv->step];
        BOOL answered = step->answer(gobj);
        if(!answered && !test_msectimer(priv->t_step)) {
            set_timeout0(priv->timer, 10);
            return 0;
        }
        check_int(step->name, answered, 1);
    } else {
        begin(gobj);
    }

    priv->step++;
    if(steps[priv->step].name) {
        steps[priv->step].write(gobj);
        priv->t_step = start_msectimer(s_result? STEP_FAILED_MS : STEP_MS);
    } else {
        close_peer(s_peer_a);
        s_peer_a = NULL;
        priv->dying = TRUE;
    }
    set_timeout0(priv->timer, 10);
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

/*
 *  A session ended
 */
PRIVATE int ac_authz_user_logout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    if(strcmp(kw_get_str(gobj, kw, "username", "", KW_REQUIRED), BOB)==0) {
        s_logouts_of_bob++;
    }
    JSON_DECREF(kw)
    return 0;
}

/*
 *  A peer whose session C_AUTHZ drops
 */
PRIVATE int ac_drop(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    priv->drops++;
    if(gobj_read_bool_attr(gobj, "close_on_drop")) {
        close_session(gobj);
    }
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
SDATA (DTP_BOOLEAN,     "close_on_drop",    SDF_RD,     "0",        "A peer that closes inside its EV_DROP"),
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
        {EV_DROP,               ac_drop,                0},
        {EV_STOPPED,            ac_stopped,             0},
        {EV_AUTHZ_USER_LOGOUT,  ac_authz_user_logout,   0},
        {0, 0, 0}
    };
    states_t states[] = {
        {ST_IDLE, st_idle},
        {0, 0}
    };
    event_type_t event_types[] = {
        {EV_TIMEOUT,            0},
        {EV_DROP,               0},
        {EV_STOPPED,            0},
        {EV_AUTHZ_USER_LOGOUT,  0},
        {EV_ON_CLOSE,           EVF_OUTPUT_EVENT},
        {0, 0}
    };
    hgclass gc = gclass_create(
        C_TEST_AUTHZ_REPLICA,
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
    set_auto_kill_time(90);    // a hang must not hang the suite

    helper_quote2doublequote(fixed_config);
    helper_quote2doublequote(variable_config);

    /*  The store must exist before C_AUTHZ autostarts (it checks is_directory).  */
    rmrdir(STORE);
    if(is_directory(STORE ".away")) {
        rmrdir(STORE ".away");      // of a run that was killed
    }
    mkrdir(STORE, 02770);
#ifdef WITH_KEYS
    rmrdir(KEYS_DIR);
    mkrdir(KEYS_DIR, 0700);
#endif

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
#ifdef WITH_KEYS
    rmrdir(KEYS_DIR);
#endif

    check_int("times that the db was loaded again", s_times_reloaded, TIMES_RELOADED);
    check_int("times that it says that the db is closed", s_times_closed, TIMES_CLOSED);
    check_int("times that it says that the db is open again", s_times_open, TIMES_OPEN);
    size_t leaked = get_cur_system_memory();
    check_int("no memory leak", (int)leaked, 0);

    result += s_result;
    printf("\n%s: %s\n", APP, result == 0? "PASS" : "FAIL");
    return test_exit_code(result);
}
