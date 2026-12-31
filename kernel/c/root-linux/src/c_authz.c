/***********************************************************************
 *          c_authz.c
 *          Authz GClass.
 *
 *          Authentication and Authorization Manager
 *
 *          Maintain a JWKS built from json config or command line
 *          Built a CHECKER from keys of JWKS
 *          libjwt has been modified to use in yuneta environment:
 *              see in the jwt.h the functions marked with ArtGins
 *
 *          A role's `parameters` SCOPE the permissions it grants: a dict of
 *          kw keys, each with the value (or the list of values) the
 *          command's kw must carry for the grant to hold. A grant whose
 *          scope does not match the kw of the check is left out, as if the
 *          role did not have it; a scoped DENY applies unless the kw
 *          carries a key of its scope with a value out of it (both fail
 *          closed); a role with no `parameters` grants as before.
 *          A scope may name only the keys the PERMISSION declares: the
 *          `items` of its SDATAAUTHZ (its `parameters` in `authzs`), which
 *          say the service builds those keys of the kw itself, from what
 *          it acts on. Any other key could come from the client: a scope
 *          on it grants nothing and denies all, and logs an error. So
 *          does a scope on a declared key that is not a value (a json):
 *          the `kw` of the global authzs is the client's request. An
 *          entry of `permissions` may carry its own `parameters`, which
 *          replace the role's for that entry:
 *              {"id": "load-test-viewer", "service": "controlcenter",
 *               "realm_id": "...", "permission": "read-scenarios",
 *               "parameters": {"scenario_id": ["load-test"]}}
 *
 *          Operator assertions (`assertion_jwks`): short tokens a
 *          controlcenter signs for ONE node, saying which operator asks a
 *          command it forwards to that node's agent. Their keys are a set of
 *          their own, read only by the local method `verify_jwt` asked with
 *          an `audience` (the node), which must be the token's `aud`; a
 *          login never reads them, so an assertion is not a way in.
 *
 *          Copyright (c) 2020 Niyamaka.
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <unistd.h>
#include <grp.h>
#include <string.h>
#include <limits.h>
#include <sys/types.h>
#include <pwd.h>
#include <arpa/inet.h>
#include <jwt.h>

#include <gobj.h>
#include <g_ev_kernel.h>
#include <g_st_kernel.h>
#include <helpers.h>

#ifdef __linux__
#if defined(CONFIG_HAVE_OPENSSL)
    #include <openssl/ssl.h>
    #include <openssl/rand.h>
#endif
#if defined(CONFIG_HAVE_MBEDTLS)
    #include <mbedtls/md.h>
    #include <mbedtls/private/pkcs5.h>  /* mbedtls_pkcs5_pbkdf2_hmac_ext() */
    #include <psa/crypto.h>             /* psa_generate_random(), psa_crypto_init() */
    /* Compatibility shim: callers use EVP_MAX_MD_SIZE for hash output buffers */
    #ifndef EVP_MAX_MD_SIZE
    #define EVP_MAX_MD_SIZE MBEDTLS_MD_MAX_SIZE
    #endif
#endif
#if !defined(CONFIG_HAVE_OPENSSL) && !defined(CONFIG_HAVE_MBEDTLS)
    #error "No crypto library defined"
#endif
#endif

#include <command_parser.h>
#include <timeranger2.h>
#include <tr_treedb.h>
#include "msg_ievent.h"
#include "yunetas_environment.h"
#include "c_timer.h"
#include "c_yuno.h"
#include "c_tranger.h"
#include "c_node.h"
#include "c_authz.h"

#include "treedb_schema_authzs.c"

/***************************************************************************
 *              Constants
 ***************************************************************************/
/*
 *  A login history the store refuses (a full disk, with an on_critical_error
 *  that does not exit): the next record is tried after a wait doubling from
 *  ACCESS_RETRY_FIRST_MS up to ACCESS_RETRY_MAX_MS; the ones in between are
 *  not written (save_user_access())
 */
#define ACCESS_RETRY_FIRST_MS   1000
#define ACCESS_RETRY_MAX_MS     60000

/*
 *  The failed password logins of a user from an address are forgotten when
 *  none was checked for this many times `password_failure_max_wait` (ten
 *  minutes with its default), and the eviction of a full table is said at
 *  most once per PASSWORD_FAILURES_FULL_LOG_MS (password_login_failed())
 */
#define PASSWORD_FAILURES_FORGET_WAITS  10
#define PASSWORD_FAILURES_FULL_LOG_MS   60000

/*
 *  A deny of a role that the order of the roles does not apply (`deny_wins`
 *  false) is said in a WARNING at most once per SHADOWED_DENY_LOG_MS: it
 *  is the same at every check of that user (authz_checker())
 */
#define SHADOWED_DENY_LOG_MS            60000

/*
 *  A replica whose store is closed (its keys do not read all of it, a role
 *  that is not read) tries to open it again after REOPEN_FIRST_MS, and after
 *  twice the last wait each time, up to REOPEN_MAX_MS (open_store_later())
 */
#define REOPEN_FIRST_MS                 5000
#define REOPEN_MAX_MS                   3600000

/***************************************************************************
 *              Structures
 ***************************************************************************/

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
GOBJ_DECLARE_EVENT(EV_REOPEN_STORE);     // posted to itself: not for others
PRIVATE void free_validations(hgobj gobj, json_t **jn_validations, jwk_set_t **jwks);
PRIVATE void close_store(hgobj gobj);
PRIVATE void open_store_later(hgobj gobj);
PRIVATE BOOL is_new_cause(hgobj gobj, const char *cause);
PRIVATE void say_store_not_readable(hgobj gobj, const char *cause);
PRIVATE void record_of_master_lost(json_t *tranger, json_t *topic, const char *key, void *user_data);
PRIVATE void save_user_access(hgobj gobj, json_t *access);
PRIVATE int add_user_login(
    hgobj gobj,
    const char *username,
    json_t *jwt_payload,
    const char *peername
);

// PRIVATE json_t *identify_system_user(
//     hgobj gobj,
//     const char **username,
//     BOOL include_groups,
//     BOOL verbose
// );

PRIVATE json_t *get_user_roles(
    hgobj gobj,
    const char *dst_realm_id,
    const char *dst_service,
    const char *username,
    json_t *kw,         // not owned
    BOOL *superuser     // out, optional: set TRUE if user holds a service="*" role
);

PRIVATE int create_validation_key(
    hgobj gobj,
    json_t *jn_jwk, // owned
    jwk_set_t *jwks,
    json_t *jn_validations
);
PRIVATE int destroy_validation_key(
    hgobj gobj,
    const char *kid
);

PRIVATE int create_jwt_validations(hgobj gobj);
PRIVATE int create_assertion_validations(hgobj gobj);
PRIVATE int destroy_jwt_validations(hgobj gobj);
PRIVATE BOOL verify_token(
    hgobj gobj,
    json_t *jn_validations,
    const char *token,
    json_t **jwt_payload,
    const char **status
);

PRIVATE const char *login_token_client_refusal(hgobj gobj, json_t *jwt_payload);
PRIVATE const char *login_token_age_refusal(
    hgobj gobj,
    json_t *jwt_payload,
    const char *username,
    json_int_t *token_age
);

PRIVATE json_t *hash_password(
    hgobj gobj,
    const char *password,
    const char *digest,
    json_int_t iterations
);
PRIVATE void password_failures_key(
    char *key,
    size_t key_size,
    const char *peername,
    const char *username
);
PRIVATE BOOL password_login_waits(
    hgobj gobj,
    const char *key,
    const char *username,
    const char *dst_service,
    const char *peername,
    const char *sockname
);
PRIVATE void password_login_failed(
    hgobj gobj,
    const char *key,
    const char *username,
    const char *dst_service,
    const char *peername,
    const char *sockname
);
PRIVATE void password_login_passed(hgobj gobj, const char *key);
PRIVATE const char *idp_session_of(json_t *session);
PRIVATE void drop_oldest_idp_sessions(
    hgobj gobj,
    json_t *sessions,
    json_int_t max_sessions,
    const char *new_idp_session,
    const char *username,
    const char *dst_service,
    const char *peername,
    const char *sockname
);
PRIVATE int check_password(
    hgobj gobj,
    const char *username,
    const char *password
);

/***************************************************************************
 *              Resources
 ***************************************************************************/
/*
 *  JWK Json Web Key
 */
static const json_desc_t jwk_desc[] = {
// Name             Type        Defaults    Fillspace
{"kid",             "string",   "",         "60"},  // First item is the pkey, same as iss
{"description",     "string",   "",         "20"},
{"use",             "string",   "sig",      "10"},
{"kty",             "string",   "RSA",      "10"},
{"alg",             "string",   "RS256",    "10"},
{"n",               "string",   "",         "20"},  // same as pkey
{"e",               "string",   "AQAB",     "10"},
{"x5c",             "string",   "",         "10"},
{0}
};

/*
 *  A key's kid is the issuer (iss) of the tokens it validates. `*` was a
 *  wildcard in 7.0.0; since 7.2.0 verify_token asks kid == iss, so such a
 *  key validated nothing and nobody was told. It is refused now, in the
 *  config (`jwks`) and in `add-jwk`, as in `assertion_jwks`
 */
#define JWK_KID_STAR_REFUSED \
    "A jwks key with kid '*' is not allowed: its kid must be the issuer (iss) of the tokens it validates"

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
PRIVATE json_t *cmd_help(hgobj gobj, const char *cmd, json_t *kw, hgobj src);

PRIVATE json_t *cmd_list_jwk(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_add_jwk(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_remove_jwk(hgobj gobj, const char *cmd, json_t *kw, hgobj src);

PRIVATE json_t *cmd_authzs(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_users(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_accesses(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_create_user(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *refuse_on_replica(hgobj gobj, json_t *kw);
PRIVATE json_t *refuse_without_authz(
    hgobj gobj,
    const char *permission,
    const char *topic_name, // NULL: the whole treedb
    const char *id,         // NULL: the whole topic
    json_t *kw,             // owned only when refused
    hgobj src
);
PRIVATE json_t *refuse_role_without_authz(hgobj gobj, const char *username, json_t *kw, hgobj src);
PRIVATE json_t *refuse_filter_on_hidden_col(
    hgobj gobj,
    const char *topic_name,
    json_t *jn_filter,  // NOT owned
    json_t *kw          // owned only when refused
);
PRIVATE json_t *refuse_jwk_without_authz(hgobj gobj, const char *permission, json_t *kw, hgobj src);
PRIVATE BOOL users_store_written_here(hgobj gobj, const char *what, const char *username);
PRIVATE json_t *cmd_update_user(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE BOOL role_ref_is_linkable(hgobj gobj, const char *role_ref);
PRIVATE json_t *cmd_enable_user(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_disable_user(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_delete_user(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_set_user_passw(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_check_user_passw(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_roles(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_user_roles(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_user_authzs(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_set_max_sessions(hgobj gobj, const char *cmd, json_t *kw, hgobj src);

/*  Reaction to an account created in an IdP (see c_idp_keycloak.c). */
PRIVATE int ac_idp_user_created(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src);
PRIVATE json_t *lmt_has_role(hgobj gobj, const char *lmethod, json_t *kw, hgobj src);
PRIVATE json_t *lmt_verify_jwt(hgobj gobj, const char *lmethod, json_t *kw, hgobj src);

PRIVATE sdata_desc_t pm_help[] = {
/*-PM----type-----------name------------flag----default-----description---------- */
SDATAPM (DTP_STRING, "cmd",             0,      0,          "command about you want help."),
SDATAPM (DTP_INTEGER,  "level",         0,      0,          "level=1: search in bottoms, level=2: search in all childs"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_add_jwk[] = {
/*-PM----type-----------name------------flag----default-----description---------- */
SDATAPM (DTP_STRING,    "kid",          0,      0,          "Key ID – used to match JWT's kid to the correct key, same as 'iss'"),
SDATAPM (DTP_STRING,    "iss",          0,      0,          "Key ID – used to match JWT's kid to the correct key, same as 'kid'"),
SDATAPM (DTP_STRING,    "kty",          0,      "RSA",      "Key type (e.g. RSA, EC)"),
SDATAPM (DTP_STRING,    "use",          0,      "sig",      "Intended key use (sig = signature, enc = encryption)"),
SDATAPM (DTP_STRING,    "alg",          0,      "RS256",    "Algorithm used with the key (e.g. RS256)"),
SDATAPM (DTP_STRING,    "n",            0,      0,          "RSA modulus, base64url-encoded, same as 'pkey'"),
SDATAPM (DTP_STRING,    "pkey",         0,      0,          "RSA modulus, base64url-encoded, same as 'n'"),
SDATAPM (DTP_STRING,    "e",            0,      "AQAB",     "RSA exponent, usually 'AQAB' (65537), base64url-encoded"),
SDATAPM (DTP_STRING,    "x5c",          0,      0,          "(Optional) X.509 certificate chain"),

SDATAPM (DTP_STRING,    "description",  0,      0,          "Description"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_rm_jwk[] = {
/*-PM----type-----------name------------flag----default-----description---------- */
SDATAPM (DTP_STRING,    "kid",          0,      0,          "Key ID, same as 'iss'"),
SDATAPM (DTP_STRING,    "iss",          0,      0,          "Issuer, same as 'kid'"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_authzs[] = {
/*-PM----type-----------name------------flag----default-----description---------- */
SDATAPM (DTP_STRING,    "authz",        0,      0,          "permission to search"),
SDATAPM (DTP_STRING,    "service",      0,      0,          "Service where to search the permission. If empty print all service's permissions"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_users[] = {
/*-PM----type-----------name------------flag----default-----description---------- */
SDATAPM (DTP_DICT,      "filter",       0,      0,          "Filter: {column: value}"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_create_user[] = {
/*-PM----type-----------name------------flag----default-----description---------- */
SDATAPM (DTP_STRING,    "username",     0,      0,          "Username"),
SDATAPM (DTP_STRING,    "role",         0,      0,          "ROLE format: roles^ROLE^users"),
SDATAPM (DTP_BOOLEAN,   "disabled",     0,      0,          "Disabled"),

SDATAPM (DTP_STRING,    "password",     SDF_SECRET, 0,      "Password"),
SDATAPM (DTP_INTEGER,   "hashIterations",0,     0,          "To build the password. 1 to 2000000: another number is refused. By default, the attribute hashIterations"),
SDATAPM (DTP_STRING,    "algorithm",    0,      0,          "To build the password. By default, the attribute algorithm"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_user[] = {
/*-PM----type-----------name------------flag----default-----description---------- */
SDATAPM (DTP_STRING,    "username",     0,      0,          "Username"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_delete_user[] = {
/*-PM----type-----------name------------flag----default-----description---------- */
SDATAPM (DTP_STRING,    "username",     0,      0,          "Username"),
SDATAPM (DTP_BOOLEAN,   "force",        0,      0,          "Delete even if the user holds roles (its role links are unlinked first). Immutable users are never deleted."),
SDATA_END()
};

PRIVATE sdata_desc_t pm_check_passw[] = {
/*-PM----type-----------name------------flag----default-----description---------- */
SDATAPM (DTP_STRING,    "username",     0,      0,          "Username"),
SDATAPM (DTP_STRING,    "password",     SDF_SECRET, 0,      "Password"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_set_passw[] = {
/*-PM----type-----------name------------flag----default-----description---------- */
SDATAPM (DTP_STRING,    "username",     0,      0,          "Username"),
SDATAPM (DTP_STRING,    "password",     SDF_SECRET, 0,      "Password"),
SDATAPM (DTP_INTEGER,   "hashIterations",0,     0,          "To build the password. 1 to 2000000: another number is refused. By default, the attribute hashIterations"),
SDATAPM (DTP_STRING,    "algorithm",    0,      0,          "To build the password. By default, the attribute algorithm"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_roles[] = {
/*-PM----type-----------name------------flag----default-----description---------- */
SDATAPM (DTP_DICT,      "filter",       0,      0,          "Filter: {column: value}"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_user_roles[] = {
/*-PM----type-----------name------------flag----default-----description---------- */
SDATAPM (DTP_STRING,    "username",     0,      0,          "Username"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_user_authzs[] = {
/*-PM----type-----------name------------flag----default-----description---------- */
SDATAPM (DTP_STRING,    "username",     0,      0,          "Username"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_max_sessions[] = {
/*-PM----type-----------name------------flag----default-----description---------- */
SDATAPM (DTP_STRING,    "username",     0,      0,          "Username, if empty then set gclass's attribute max_sessions_per_user"),
SDATAPM (DTP_INTEGER,   "max_sessions", 0,     "0",         "Max sessions"),
SDATA_END()
};

PRIVATE const char *a_help[] = {"h", "?", 0};
PRIVATE const char *a_users[] = {"list-users", 0};

PRIVATE sdata_desc_t command_table[] = {
/*-CMD---type-----------name----------------alias---items-----------json_fn---------description---------- */
SDATACM (DTP_SCHEMA,    "help",             a_help, pm_help,        cmd_help,       "Command's help"),
SDATACM (DTP_SCHEMA,    "authzs",           0,      pm_authzs,      cmd_authzs,     "Authorization's help"),

/*-CMD2---type----------name------------flag------------alias---items---------------json_fn-------------description--*/
SDATACM2(DTP_SCHEMA,    "list-jwk",     SDF_AUTHZ_X,    0,      0,              cmd_list_jwk,   "List OAuth2 JWKs"),
SDATACM2(DTP_SCHEMA,    "add-jwk",      SDF_AUTHZ_X,    0,      pm_add_jwk,     cmd_add_jwk,    "Add OAuth2 JWK"),
SDATACM2(DTP_SCHEMA,    "remove-jwk",   SDF_AUTHZ_X,    0,      pm_rm_jwk,      cmd_remove_jwk, "Remove OAuth2 JWK"),
SDATACM2(DTP_SCHEMA,    "users",        SDF_AUTHZ_X,    a_users,pm_users,       cmd_users,      "List users"),
SDATACM2(DTP_SCHEMA,    "accesses",     SDF_AUTHZ_X,    0,      pm_users,       cmd_accesses,   "List user accesses"),
SDATACM2(DTP_SCHEMA,    "create-user",  SDF_AUTHZ_X,    0,      pm_create_user, cmd_create_user,"Create user (see ROLE format: roles^ROLE^users)"),
SDATACM2(DTP_SCHEMA,    "update-user",  SDF_AUTHZ_X,    0,      pm_create_user, cmd_update_user,"Update user (see ROLE format: roles^ROLE^users)"),
SDATACM2(DTP_SCHEMA,    "enable-user",  SDF_AUTHZ_X,    0,      pm_user,        cmd_enable_user,"Enable user"),
SDATACM2(DTP_SCHEMA,    "disable-user", SDF_AUTHZ_X,    0,      pm_user,        cmd_disable_user,"Disable user"),
SDATACM2 (DTP_SCHEMA,   "delete-user",  SDF_AUTHZ_X,    0,      pm_delete_user, cmd_delete_user, "Delete user (force=1 to delete one holding roles)"),
SDATACM2 (DTP_SCHEMA,   "check-user-pwd",SDF_AUTHZ_X,   0,      pm_check_passw, cmd_check_user_passw, "Check user password"),
SDATACM2 (DTP_SCHEMA,   "set-user-pwd", SDF_AUTHZ_X,    0,      pm_set_passw,   cmd_set_user_passw, "Set user password"),

SDATACM2(DTP_SCHEMA,    "roles",        SDF_AUTHZ_X,    0,      pm_roles,       cmd_roles,      "List roles"),
SDATACM2(DTP_SCHEMA,    "user-roles",   SDF_AUTHZ_X,    0,      pm_user_roles,  cmd_user_roles, "Get roles of user"),
SDATACM2(DTP_SCHEMA,    "user-authzs",  SDF_AUTHZ_X,    0,      pm_user_authzs, cmd_user_authzs,"Get permissions of user"),
SDATACM2(DTP_SCHEMA,    "set-max-sessions", SDF_AUTHZ_X,0,      pm_max_sessions, cmd_set_max_sessions,"Set max session per user"),
SDATA_END()
};

/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type--------name----------------flag--------default-----description---------- */
/*
 *  `tranger_path` and `master`.
 *
 *  With `tranger_path` empty the path is BUILT: yuneta_realm_store_dir() of
 *  `authz_service` (the yuno role when empty), the realm owner and id,
 *  `authz_tenant`, and "authzs". The directory is created only when `master`
 *  is TRUE. With `tranger_path` set, that path is used as it is.
 *
 *  Either way `master` is what the configuration says, default FALSE: it is
 *  NOT set here (this comment used to say it was set TRUE when the path is
 *  empty; the code has not done that since 2024-11, bc0c09eec). So a yuno
 *  that owns its users says so, as the agent does in its main.c:
 *
 *      'global': {
 *          'Authz.master': true,
 *          'Authz.authz_service': 'agent'
 *      }
 *
 *  Without it: when the store directory does not exist, the service logs
 *  "No authz db, authz only to local access" and opens no treedb; when it
 *  exists (another yuno is its master), it is opened as a READ-ONLY replica,
 *  and every write command answers READ-ONLY. When it exists and does not
 *  open (a corrupt __timeranger2__.json, an empty or missing one in a
 *  replica; it is encrypted and its keys are not here, `keys_file`; the last
 *  record of a role is not read), the yuno
 *  exits with code 0 at the default `on_critical_error`;
 *  with `on_critical_error` 0 it goes on with local access only, as without
 *  the directory ("The authz db cannot be opened, authz only to local
 *  access"), and a replica tries again (open_store_later()). With local
 *  access only, yuneta and the yuno itself have every
 *  permission and nobody else has any (local_access_authz_checker()), no
 *  login token is validated, and the operator assertions are, with
 *  `assertion_jwks`.
 */
SDATA (DTP_STRING,  "tranger_path",     SDF_RD,     "",         "Tranger path, internal value (or not)"),
SDATA (DTP_STRING,  "authz_service",    SDF_RD,     "",         "If tranger_path is empty you can force the service where build the authz. If authz_service is empty then it will be the yuno_role"),

SDATA (DTP_STRING,  "authz_yuno_role",  SDF_RD|SDF_DEPRECATED, "", "If tranger_path is empty you can force the yuno_role where build the authz. If authz_yuno_role is empty get it from this yuno. DEPRECATED: use authz_service"),

SDATA (DTP_STRING,  "authz_tenant",     SDF_RD,     "",         "Used for multi-tenant service"),
SDATA (DTP_BOOLEAN, "master",           SDF_RD,     "0",        "The master is the only one that can write the authzs store, and the only one that creates its directory. Not set internally: configure it (Authz.master)"),
SDATA (DTP_INTEGER, "on_critical_error",SDF_RD,     "2",        "on_critical_error of the authzs store (its C_TRANGER): 2 (LOG_OPT_EXIT_ZERO) a write it refuses (a full disk) exits the yuno with code 0, and a second master of the store stays down. 0: the yuno goes on; its users and keys are in memory, so logins go on, and the login history is best-effort: ONE ERROR when the store refuses it, one INFO when it saves again. A store that does not open at start: 2 exits with code 0, 0 goes on with local access only. Set 0 where the store is secondary for the yuno (the agent). Set in the config only"),

SDATA (DTP_DICT,    "keep_periods",     SDF_RD,     "{}",       "Retention of the authzs store, keep_periods of its C_TRANGER. Its one history is the logins, users_accesses, in files of a year: {\"users_accesses\": 5} keeps the logins of this year (UTC) and of the 5 years before it. The last file of each user stays always, and so do the files with a record that a snap holds. Empty (the default): every login stays. Set in the config only"),
SDATA (DTP_STRING,  "archive_directory",SDF_RD,     "",         "With keep_periods: where the old files go, archive_directory of the C_TRANGER of the authzs store (an absolute path that exists, on the filesystem of the store). Empty (the default): they are deleted. Set in the config only"),

SDATA (DTP_STRING,  "keys_file",        SDF_RD,     "",         "Encryption at rest of the authzs store (users, roles, logins): the keys_file of its C_TRANGER, the path of the file with its keys, never the keys. Every yuno that opens the store needs the same one, the replicas too. A store whose keys do not load, or lack a version, does not open (on_critical_error): without all its records a user that was disabled could log in. Empty: a plain store. Set in the config only"),

SDATA (DTP_BOOLEAN, "allow_anonymous_in_localhost",SDF_RD,"0",  "Allow no user in local connections"),
/*
 *  A peer with no token and no password logs in by its ADDRESS alone: one
 *  of 127.0.0.* as the local user yuneta, with its real roles (root, in
 *  the seed of every yuno), or one of the yuno's allowed_ips. Behind a
 *  proxy on the same host (nginx in front of a C_IEVENT_SRV) the address
 *  is the proxy's, and every client of the proxy would be yuneta: such a
 *  yuno sets it false. The agents keep it: their local CLI logs in so.
 */
SDATA (DTP_BOOLEAN, "trust_peer_ip",    SDF_RD,     "1",        "A peer with no token and no password logs in by its address: 127.0.0.* as the local user yuneta, or an address of allowed_ips. Set it false in a yuno behind a proxy on the same host (nginx): its peers' address is the proxy's. Set in the config only"),
SDATA (DTP_INTEGER, "max_sessions_per_user",SDF_PERSIST,    "0",        "Max sessions per user (0 no limit)"),
/*
 *  What a `deny` of a role is worth against a grant of the same user. The
 *  permissions of the user's roles are weighed in the order the roles are
 *  read, into one dict: for one permission the last one weighed stays, and
 *  between `*` and the permission asked the first one weighed answers. So
 *  a deny holds only when nothing weighed after it grants the same
 *  permission, and no `*` was weighed before it: a role "all but delete"
 *  ({`*`, then deny delete}) lets delete. With `deny_wins` a deny in whose
 *  scope the check falls, of the permission asked or of `*`, refuses it
 *  whatever grants it and wherever it is. False keeps the order (a store
 *  may count on a later grant to lift a deny), and says the deny it does
 *  not apply: a WARNING, SHADOWED_DENY_LOG_MS apart at most.
 */
SDATA (DTP_BOOLEAN, "deny_wins",        SDF_RD,     "0",        "A deny of a role, of the permission asked or of `*`, refuses the check whatever grant the user's roles hold and whatever their order. False (default): as up to 7.33.0, the last entry weighed for a permission stays and a `*` weighed before a deny answers first; a deny not applied is said in a WARNING. Set in the config only"),
/*
 *  The brake of the logins by password. Each one is checked with a PBKDF2
 *  (27500 rounds of sha256: 4.5 ms of this loop on a 2.1 GHz core), and
 *  nothing counted the wrong ones: a peer tried passwords as fast as the
 *  yuno hashed them, some 220 per second, and the yuno did nothing else.
 *  The failed logins of ONE user from ONE address (an ipv6 by its /64) are
 *  counted: `max_password_failures` of them are checked with no wait; from
 *  the one that reaches it, the next login of that user from that address
 *  is checked only after a wait, `password_failure_wait` the first time
 *  and twice the one before each time, up to `password_failure_max_wait`.
 *  In between a login of that pair is refused, the right password too, and
 *  not checked. A login that passes forgets the failures of its pair, and
 *  so does time (PASSWORD_FAILURES_FORGET_WAITS). By user AND address, so
 *  that the failures of an attacker do not keep out the user who logs in
 *  from elsewhere; behind a proxy on the same host every peer has one
 *  address, and there they do, for max_wait at most after the last one.
 *  A login with a token, and the one by the peer address alone, are not
 *  counted nor refused here. Kept in memory, `max_password_failure_records`
 *  pairs at most (some 900 bytes each, 9 MB when full): a full table
 *  forgets the pair whose last failure is the oldest.
 */
SDATA (DTP_INTEGER, "max_password_failures",SDF_RD,         "5",        "Failed password logins of one user from one address checked with no wait between them, 0 no limit. The failure that reaches it starts a wait: until it ends, a password login of that user from that address is refused and not checked. Set in the config only"),
SDATA (DTP_INTEGER, "password_failure_wait",SDF_RD,         "1000",     "Milliseconds of the first wait after max_password_failures; each failed login after it waits twice the one before, up to password_failure_max_wait. Set in the config only"),
SDATA (DTP_INTEGER, "password_failure_max_wait",SDF_RD,     "60000",    "Milliseconds, the longest wait between two checked password logins of one user from one address. Its failures are forgotten when it logs in, or 10 times this after the last one. Set in the config only"),
SDATA (DTP_INTEGER, "max_password_failure_records",SDF_RD,  "10000",    "Pairs (user, address) whose failed password logins are kept in memory, 0 no limit. A full table forgets the one whose last failure is the oldest. Set in the config only"),
SDATA (DTP_JSON,    "jwks",                 SDF_RD,         "[]",   "JWKS public keys (JWK, its kid = the iss of its tokens; kid '*' is refused), OLD jwt_public_keys, use the utility keycloak_pkey_to_jwks to create. Set in the config only: add-jwk/remove-jwk change the running set, not the config"),
SDATA (DTP_LIST,    "assertion_jwks",       SDF_RD,         "[]",   "Public keys (JWK, its kid = the iss) of the issuers of operator assertions: short tokens a controlcenter signs for one node (aud). Read only by the local method verify_jwt asked with an audience; a login never reads them"),
SDATA (DTP_INTEGER, "max_assertion_lifetime",SDF_RD,        "300",  "Seconds an operator assertion may live (exp - iat): a longer one is refused, as one with no iat or exp"),
SDATA (DTP_INTEGER, "assertion_time_leeway",SDF_RD,         "0",    "Seconds this yuno's clock may be off the signer's when an operator assertion's exp/nbf is checked: a box whose clock drifts (no NTP) must not refuse every assertion. Its audience, not its time, is what binds an assertion"),
SDATA (DTP_INTEGER, "max_token_age",        SDF_RD,         "0",    "Seconds a login token may have lived (now - its iat) to open a session; 0 no limit. Yuneta's own limit, whatever the IdP lets the token live: a session already open stays open, a token with no iat is refused. Not checked for the users of token_age_exempt_users"),
SDATA (DTP_LIST,    "token_age_exempt_users",SDF_RD,        "[]",   "Users (the email of the token) whose login token max_token_age does not check: a token that cannot be renewed, as the one the agents of old share"),
/*
 *  Any client of the realm gets tokens with the same issuer, so the token
 *  that a user gave to another application of the realm logs in here. The
 *  roles of the user decide what the session can do; this decides which
 *  applications can bring the user.
 */
SDATA (DTP_JSON,    "accepted_clients",     SDF_RD,         "[]",       "Clients of the identity provider (the azp of a token, the client that asked for it) whose login tokens open a session here: a list, or a text for only one. Empty: any client of an issuer of jwks. With a list, a token with no azp is refused. Another type is a mistake of the config, and no login token opens a session. Set in the config only"),
SDATA (DTP_JSON,    "initial_load",         SDF_RD,         "{}",       "Initial data for treedb"),
SDATA (DTP_BOOLEAN, "with_link_events", SDF_RD,     "1",        "Copied to the C_NODE of treedb_authzs: a link/unlink publishes EV_TREEDB_NODE_LINKED/UNLINKED, 0 the parent's EV_TREEDB_NODE_UPDATED (what the v1 SPAs read). Set in the config only"),

SDATA (DTP_INTEGER, "hashIterations",   0,          "27500",    "Default To build a password. 1 to 2000000: with another number no password can be set"),
SDATA (DTP_STRING,  "algorithm",        0,          "sha256",   "Default To build a password"),

/*  Role linked to a user created from EV_IDP_USER_CREATED when the event
 *  carries none.  Empty on purpose: the user then enters and can do
 *  nothing, which is visible and safe.  No role can be hardcoded, because
 *  the roles come from the initial_load of each realm and none is
 *  guaranteed to exist.  Set in the config only (Authz.default_role): up
 *  to 7.25.21 it was writable and persisted, so `write-attr` -- which the
 *  per-command gate leaves open -- could give root to every user an IdP
 *  provisions. */
SDATA (DTP_STRING,  "default_role",     SDF_RD,         "", "Role linked to a user provisioned from an IdP when none is given. Empty: no role. Set in the config only"),

SDATA (DTP_POINTER, "user_data",        0,          0,          "user data"),
SDATA (DTP_POINTER, "user_data2",       0,          0,          "more user data"),
SDATA (DTP_POINTER, "subscriber",       0,          0,          "subscriber of output-events. Not a child gobj."),
SDATA_END()
};

/*---------------------------------------------*
 *      GClass authz levels
 *  The IdP-provisioning permissions moved with their commands to the
 *  provider gclass (c_idp_keycloak.c); nothing is enforced here (the
 *  legacy SDF_AUTHZ_X path in command_parser is disabled framework-wide).
 *---------------------------------------------*/
PRIVATE sdata_desc_t authz_table[] = {
/*-AUTHZ-- type---------name----------------flag----alias---items---description--*/
SDATA_END()
};

/*---------------------------------------------*
 *      GClass trace levels
 *  HACK strict ascendant value!
 *  required paired correlative strings
 *  in s_user_trace_level
 *---------------------------------------------*/
enum {
    TRACE_MESSAGES = 0x0001,
};
PRIVATE const trace_level_t s_user_trace_level[16] = {
{"messages",        "Trace messages"},
{0, 0},
};

/*---------------------------------------------*
 *      GClass authz levels
 *---------------------------------------------*/

/*---------------------------------------------*
 *              Private data
 *---------------------------------------------*/
typedef struct _PRIVATE_DATA {
    json_int_t max_sessions_per_user;

    hgobj gobj_tranger;
    hgobj gobj_treedb;
    json_t *tranger;
    BOOL master;                    // the attribute, and once the store opens, what its tranger got
    BOOL store_found;               // the directory of the store was there once
    const char *closed_cause;       // the last cause said of a store not used; NULL: it is used

    json_t *jn_validations; // Set of keys with their checker
    jwk_set_t *jwks;        // Set of jwk

    json_t *jn_assertion_validations;   // the same, of the operator assertions
    jwk_set_t *assertion_jwks;

    json_int_t access_retry_ms;     // the store refused the login history: the wait of the next try; 0: it saves
    uint64_t t_access_retry;        // msectimer: the next record of the login history tried
    json_int_t accesses_not_saved;  // records of the login history not saved since the store refused one

    json_t *password_failures;      // "address username" -> the failed password logins of the pair (a KEY, not a kw path), the oldest failure first
    uint64_t t_password_failures_full;      // msectimer: no log of a full table before it
    json_int_t password_failures_evicted;   // pairs a full table forgot since its last log

    uint64_t t_shadowed_deny;       // msectimer: no log of a deny not applied before it
    BOOL reopen_posted;             // a replica: EV_REOPEN_STORE is on its way
    hgobj timer;                    // a replica: the next try to open its closed store
    json_int_t reopen_wait_ms;      // the wait of that try; 0: the store is not closed
    json_int_t shadowed_denies;     // checks allowed over a deny since its last log

} PRIVATE_DATA;





                    /******************************
                     *      Framework Methods
                     ******************************/




/***************************************************************************
 *  Why the store cannot be used, or NULL. One that has encrypted records and
 *  no keys, or keys that lack a version, does not read what the users are
 *  now. And with a role whose last record is not read (it is damaged), what
 *  that role denies is not known, nor who has it as a child of another
 *  role. A user whose last record is not read is not a cause: it is not
 *  there, and it cannot log in.
 ***************************************************************************/
PRIVATE const char *why_store_is_not_used(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->tranger) {
        return "the store does not open";
    }
    json_t *jn_keys_info = tranger2_keys_info(priv->tranger);
    BOOL reads_all = kw_get_bool(gobj, jn_keys_info, "reads_all", 0, KW_REQUIRED);
    JSON_DECREF(jn_keys_info)
    if(!reads_all) {
        return "it is encrypted, and its keys do not read all of it (keys_file)";
    }
    if(priv->gobj_treedb && gobj_is_running(priv->gobj_treedb)) {
        const char *treedb_name = gobj_name(priv->gobj_treedb);
        if(!treedb_is_treedbs_topic(priv->tranger, treedb_name, "roles")) {
            return "its treedb does not open";
        }
        if(!treedb_topic_has_its_nodes(priv->tranger, treedb_name, "roles")) {
            return "the last record of a role is not read, and what it denies is not known";
        }
    }
    return NULL;
}

/***************************************************************************
 *  Open the store of the users and the roles, and make its treedb (it opens
 *  in start_store()). Without the store there is no `gobj_treedb`: local
 *  access only. At the start, and again in ac_reopen_store().
 ***************************************************************************/
PRIVATE void open_store(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    const char *path = gobj_read_str_attr(gobj, "tranger_path");

    /*--------------------------------------------------------*
     *  If path not exist check then authz only local access
     *--------------------------------------------------------*/
    if(!is_directory(path)) {
        if(is_new_cause(gobj, "its directory is not there")) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INFO,
                "msg",          "%s", "No authz db, authz only to local access",
                "path",         "%s", path,
                "master",       "%d", priv->master?1:0,
                NULL
            );
        }
        return;
    }
    priv->store_found = TRUE;

    /*
     *  Check schema, exit if fails
     */
    json_t *jn_treedb_schema = legalstring2json(treedb_schema_authzs, TRUE);
    if(parse_schema(jn_treedb_schema)<0) {
        /*
         *  Exit if schema fails
         */
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_APP,
            "msg",          "%s", "Parse schema fails",
            NULL
        );
        exit(-1);
    }

    /*------------------------------------*
     *  Open treedb
     *------------------------------------*/
    log_opt_t on_critical_error = (log_opt_t)gobj_read_integer_attr(gobj, "on_critical_error");
    json_t *kw_tranger = json_pack("{s:s, s:s, s:b, s:i, s:O, s:s, s:s}",
        "path", path,
        "filename_mask", "%Y",
        "master", priv->master,
        "on_critical_error", (int)on_critical_error,
        "keep_periods", gobj_read_json_attr(gobj, "keep_periods"),
        "archive_directory", gobj_read_str_attr(gobj, "archive_directory"),
        "keys_file", gobj_read_str_attr(gobj, "keys_file")
    );
    priv->gobj_tranger = gobj_create_service(
        "tranger_authz",
        C_TRANGER,
        kw_tranger,
        gobj
    );
    priv->tranger = gobj_read_pointer_attr(priv->gobj_tranger, "tranger");
    if(priv->tranger) {
        /*
         *  A master whose store another process has open got a replica: it is
         *  one until the yuno ends
         */
        priv->master = json_is_true(json_object_get(priv->tranger, "master"));
    }

    const char *cause = why_store_is_not_used(gobj);
    if(cause) {
        /*
         *  The store is there and does not open (its __timeranger2__.json
         *  corrupt, or empty in a replica), or it opens and its keys do not
         *  read all of it: with an exit in on_critical_error the yuno ends
         *  here, as always; without it, the local access only of a yuno
         *  without the directory. Up to 7.30.19 its C_NODE ended the yuno
         *  with code 0 whatever on_critical_error said.
         */
        say_store_not_readable(gobj, cause);
        JSON_DECREF(jn_treedb_schema)
        close_store(gobj);

    } else {
        /*
         *  The validators of a login token: with the store open only
         */
        create_jwt_validations(gobj);

        /*----------------------*
         *  Create Treedb
         *----------------------*/
        const char *treedb_name = "treedb_authzs"; // HACK hardcoded service name
        json_t *kw_resource = json_pack("{s:I, s:s, s:o, s:i, s:O, s:b, s:b}",
            "tranger", (json_int_t)(uintptr_t)priv->tranger,
            "treedb_name", treedb_name,
            "treedb_schema", jn_treedb_schema,
            "exit_on_error", (int)on_critical_error,
            "initial_load", gobj_read_json_attr(gobj, "initial_load"),
            "impose_c_schema", 1,   // the binary imposes its schema over a newer one on disk
            "with_link_events", gobj_read_bool_attr(gobj, "with_link_events")
        );

        priv->gobj_treedb = gobj_create_service(
            treedb_name,
            C_NODE,
            kw_resource,
            gobj
        );

        /*
         *  HACK pipe inheritance
         */
        gobj_set_bottom_gobj(priv->gobj_treedb, priv->gobj_tranger);
        gobj_set_bottom_gobj(gobj, priv->gobj_treedb);

        /*
         *  A replica: the users are written by the C_AUTHZ of another yuno,
         *  whose commands drop the sessions of a user disabled or deleted.
         *  The sessions of here are of this process, and nobody else can
         *  drop them: its treedb follows the master, and says it.
         */
        if(!priv->master) {
            tranger2_set_lost_record_callback(priv->tranger, record_of_master_lost, gobj);
            gobj_subscribe_event(
                priv->gobj_treedb,
                EV_TREEDB_NODE_UPDATED,
                json_pack("{s:{s:s}}", "__filter__", "topic_name", "users"),
                gobj
            );
            gobj_subscribe_event(
                priv->gobj_treedb,
                EV_TREEDB_NODE_DELETED,
                json_pack("{s:{s:s}}", "__filter__", "topic_name", "users"),
                gobj
            );
        }
    }
}

/***************************************************************************
 *  Start the store: its treedb loads here. One that does not read all of it
 *  is closed: the load found a record with a key that it lacks and that the
 *  marker of the store did not say, or a role that is not read.
 ***************************************************************************/
PRIVATE void start_store(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->gobj_tranger && !gobj_is_running(priv->gobj_tranger)) {
        gobj_start(priv->gobj_tranger);
    }
    if(priv->gobj_treedb && !gobj_is_running(priv->gobj_treedb)) {
        gobj_start(priv->gobj_treedb);
    }
    const char *cause = priv->tranger? why_store_is_not_used(gobj): NULL;
    if(cause) {
        say_store_not_readable(gobj, cause);
        close_store(gobj);
    }
    if(!priv->gobj_treedb) {
        open_store_later(gobj);
    } else {
        priv->closed_cause = NULL;
    }
}

/***************************************************************************
 *  Only on a replica: its store is closed. What closed it can end by itself
 *  (the good file of keys comes, the master writes the role again, a disk is
 *  mounted again), so it is tried again. A yuno whose directory was never
 *  there has no store. A master is not tried again: who takes a store is
 *  decided at the start of the yuno.
 ***************************************************************************/
PRIVATE void open_store_later(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->master || !priv->store_found) {
        return;
    }
    priv->reopen_wait_ms = priv->reopen_wait_ms? priv->reopen_wait_ms * 2: REOPEN_FIRST_MS;
    if(priv->reopen_wait_ms > REOPEN_MAX_MS) {
        priv->reopen_wait_ms = REOPEN_MAX_MS;
    }
    set_timeout(priv->timer, priv->reopen_wait_ms);
}

/***************************************************************************
 *  Close the store: local access only from now on
 ***************************************************************************/
PRIVATE void close_store(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->gobj_treedb) {
        if(gobj_is_running(priv->gobj_treedb)) {
            gobj_stop(priv->gobj_treedb);
        }
        gobj_set_bottom_gobj(gobj, NULL);
        gobj_set_bottom_gobj(priv->gobj_treedb, NULL);
        EXEC_AND_RESET(gobj_destroy, priv->gobj_treedb)
    }
    priv->tranger = 0;
    if(priv->gobj_tranger) {
        if(gobj_is_running(priv->gobj_tranger)) {
            gobj_stop(priv->gobj_tranger);
        }
        EXEC_AND_RESET(gobj_destroy, priv->gobj_tranger)
    }
    free_validations(gobj, &priv->jn_validations, &priv->jwks);
}

/***************************************************************************
 *  A replica tries again a store that it does not use, and the cause is said
 *  once: at the first try that finds it
 ***************************************************************************/
PRIVATE BOOL is_new_cause(hgobj gobj, const char *cause)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    BOOL is_new = (!priv->closed_cause || strcmp(priv->closed_cause, cause) != 0)? TRUE: FALSE;
    priv->closed_cause = cause;
    return is_new;
}

/***************************************************************************
 *  The store is there and it is not used: with an exit in on_critical_error
 *  the yuno ends here
 ***************************************************************************/
PRIVATE void say_store_not_readable(hgobj gobj, const char *cause)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!is_new_cause(gobj, cause)) {
        return;
    }
    gobj_log_error(gobj, (log_opt_t)gobj_read_integer_attr(gobj, "on_critical_error"),
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_TRANGER,
        "msg",          "%s", "The authz db cannot be opened, authz only to local access",
        "cause",        "%s", cause,
        "path",         "%s", gobj_read_str_attr(gobj, "tranger_path"),
        "master",       "%d", priv->master? 1: 0,
        NULL
    );
}

/***************************************************************************
 *  Callback of tranger2_set_lost_record_callback(), only on a replica: the
 *  master wrote something that is not read here (a permission taken away, a
 *  user disabled). Posted: it comes from inside the feed of the store.
 *  The login history gives no permission: a record of it that is not read,
 *  one at each login if its file is damaged, drops nobody.
 ***************************************************************************/
PRIVATE void record_of_master_lost(json_t *tranger, json_t *topic, const char *key, void *user_data)
{
    hgobj gobj = user_data;
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(strcmp(tranger2_topic_name(topic), "users_accesses") == 0) {
        return; // Error already logged
    }
    if(!priv->reopen_posted) {
        int posted = gobj_post_event(gobj, EV_REOPEN_STORE, json_pack("{s:s, s:s}",
            "topic_name", tranger2_topic_name(topic),
            "key", key
        ), gobj);
        priv->reopen_posted = posted == 0? TRUE: FALSE;     // Error already logged
    }
}

/***************************************************************************
 *      Framework Method create
 ***************************************************************************/
PRIVATE void mt_create(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->password_failures = json_object();

    helper_quote2doublequote(treedb_schema_authzs);

    /*---------------------------*
     *      OAuth
     *---------------------------*/
    sys_malloc_fn_t malloc_func;
    sys_realloc_fn_t realloc_func;
    sys_calloc_fn_t calloc_func;
    sys_free_fn_t free_func;

    gbmem_get_allocators(
        &malloc_func,
        &realloc_func,
        &calloc_func,
        &free_func
    );

    jwt_set_alloc(
        malloc_func,
        free_func
    );

    /*
     *  jwt_set_alloc() points jansson too at libjwt's wrappers of gbmem's
     *  functions (jwt_malloc() -> malloc_func): every json allocated and
     *  freed by the yuno paid one more call, and its blocks were zeroed.
     *  Back to the pair entry_point.c had set.
     */
    sys_malloc_fn_t json_malloc_func;
    sys_free_fn_t json_free_func;

    gbmem_get_json_allocators(
        &json_malloc_func,
        &json_free_func
    );

    json_set_alloc_funcs(
        json_malloc_func,
        json_free_func
    );

#if defined(__linux__)
#if defined(CONFIG_HAVE_MBEDTLS)
    /* Safe to call alongside OpenSSL — PSA and OpenSSL use independent state */
    psa_crypto_init(); /* PSA must be initialised before any crypto in v4.0 */
#endif
#endif

    /*--------------------------------*
     *      Tranger database
     *--------------------------------*/
    const char *path = gobj_read_str_attr(gobj, "tranger_path");
    const char *authz_service = gobj_read_str_attr(gobj, "authz_service");
    const char *authz_tenant = gobj_read_str_attr(gobj, "authz_tenant");
    BOOL master = gobj_read_bool_attr(gobj, "master");

    if(empty_string(path)) {
        /*--------------------------------------------*
         *  Without path, it must be master (or not)
         *  Set the path
         *--------------------------------------------*/
        char path_[PATH_MAX];
        if(empty_string(authz_service)) {
            authz_service = gobj_read_str_attr(gobj, "authz_yuno_role"); // DEPRECATED
            if(empty_string(authz_service)) {
                authz_service = gobj_yuno_role();
            }
        }
        yuneta_realm_store_dir(
            path_,
            sizeof(path_),
            authz_service,
            gobj_yuno_realm_owner(),
            gobj_yuno_realm_id(),
            authz_tenant,
            "authzs",
            master?TRUE:FALSE
        );
        gobj_write_str_attr(gobj, "tranger_path", path_);
        path = gobj_read_str_attr(gobj, "tranger_path");

    } else {
        /*------------------------------------*
         *  With path, can be master or not
         *------------------------------------*/
    }

    /*
     *  The keys of the operator assertions are of the config, not of the
     *  store: loaded whether the store opens or not, so a yuno with local
     *  access only (agent22 with its replica unopenable) still knows who a
     *  controlcenter says asks. Up to 7.30.20 they were loaded only with
     *  the store open, and every command a controlcenter forwarded to such
     *  an agent was refused.
     */
    create_assertion_validations(gobj);

    priv->timer = gobj_create_pure_child(gobj_name(gobj), C_TIMER, 0, gobj);
    priv->master = master;
    open_store(gobj);

    /*
     *  SERVICE subscription model
     */
    hgobj subscriber = (hgobj)gobj_read_pointer_attr(gobj, "subscriber");
    if(subscriber) {
        gobj_subscribe_event(gobj, NULL, NULL, subscriber);
    } else if(gobj_is_pure_child(gobj)) {
        subscriber = gobj_parent(gobj);
        gobj_subscribe_event(gobj, NULL, NULL, subscriber);
    }

    /*
     *  Do copy of heavy-used parameters, for quick access.
     *  HACK The writable attributes must be repeated in mt_writing method.
     */
    SET_PRIV(max_sessions_per_user, gobj_read_integer_attr)
}

/***************************************************************************
 *      Framework Method writing
 ***************************************************************************/
PRIVATE void mt_writing(hgobj gobj, const char *path)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    IF_EQ_SET_PRIV(max_sessions_per_user,       gobj_read_integer_attr)
    END_EQ_SET_PRIV()
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    destroy_jwt_validations(gobj);
    JSON_DECREF(priv->password_failures)
}

/***************************************************************************
 *      Framework Method start
 ***************************************************************************/
PRIVATE int mt_start(hgobj gobj)
{
    start_store(gobj);

    /*
     *  The seed of Authz.initial_load -- create what is missing, mark it
     *  immutable -- is not done here any more: it travels to the treedb's
     *  C_NODE as its `initial_load` attribute (see mt_create), and C_NODE
     *  applies it when it opens the treedb. It was the same loop written
     *  once for one treedb; every treedb needs it.
     */

    json_t *accepted = gobj_read_json_attr(gobj, "accepted_clients");
    if(!json_absent(accepted) && !json_is_array(accepted) && !json_is_string(accepted)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "accepted_clients is not a list of clients: no login token opens a session",
            "accepted_clients", "%j", accepted,
            NULL
        );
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
    if(priv->gobj_treedb) {
        gobj_stop(priv->gobj_treedb);
    }
    if(priv->gobj_tranger) {
        gobj_stop(priv->gobj_tranger);
    }

    return 0;
}

/***************************************************************************
 *  The list of roles of `dst_service` in `services_roles`, created when
 *  missing. The service name comes from the peer's identity card: a KEY,
 *  as C_IEVENT_SRV and kw_has_key() read it, not a path.
 ***************************************************************************/
PRIVATE json_t *service_roles_of(hgobj gobj, json_t *services_roles, const char *dst_service)
{
    json_t *roles = json_object_get(services_roles, dst_service);
    if(!roles) {
        roles = json_array();
        if(json_object_set_new(services_roles, dst_service, roles) < 0) {
            roles = NULL;
        }
    }
    if(!json_is_array(roles)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_AUTH,
            "msg",          "%s", "cannot hold the roles of a service",
            "dst_service",  "%s", dst_service,
            NULL
        );
        return NULL;
    }
    return roles;
}

/***************************************************************************
 *      Framework Method mt_authenticate
    Ejemplo keycloak:  {
            "acr": "1",
            "allowed-origins": [],
            "aud": ["realm-management", "account"],
            "azp": "yunetacontrol",
            "email": "",
            "email_verified": TRUE,
            "exp": 1666336696,
            "family_name": "",
            "given_name": "",
            "iat": 1666336576,
            "iss": "https://localhost:8641/auth/realms/kkk",
            "jti": "96b65a56c",
            "locale": "en",
            "name": "",
            "preferred_username": "xxx@xx.com",
            "realm_access": {},
            "resource_access": {},
            "scope": "profile email",
            "session_state": "aa4fb7ce-...",
            "sid": "aa4fb7ce-...",
            "sub": "0a1e5c27-...",
            "typ": "Bearer"
        }
    Ejemplo de jwt dado por google  {
            "aud": "apps.googleusercontent.com",
            "azp": "apps.googleusercontent.com",
            "email": "xxx@gmail.com",
            "email_verified": TRUE,
            "exp": 1666341427,
            "given_name": "ZZZ",
            "iat": 1666337827,
            "iss": "https://accounts.google.com",
            "jti": "b2a",
            "name": "Xxx",
            "nbf": 1337527,
            "picture": "",
            "sub": "1094087..."
        }
 ***************************************************************************/
PRIVATE json_t *mt_authenticate(hgobj gobj, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    const char *jwt = kw_get_str(gobj, kw, "jwt", NULL, 0);
    json_t *jwt_payload = NULL;
    char *comment = "";
    BOOL yuneta_by_local_ip = FALSE;
    const char *username = kw_get_str(gobj, kw, "username", "", 0);
    const char *password = kw_get_str(gobj, kw, "password", "", 0);
    const char *peername;
    if(gobj_has_bottom_attr(src, "peername")) {
        peername = gobj_read_str_attr(src, "peername");
    } else {
        peername = kw_get_str(gobj, kw, "peername", "", 0);
    }
    const char *sockname;
    if(gobj_has_bottom_attr(src, "sockname")) {
        sockname = gobj_read_str_attr(src, "sockname");
    } else {
        sockname = kw_get_str(gobj, kw, "sockname", "", 0);
    }

    /*-----------------------------*
     *  peername is required
     *-----------------------------*/
    if(empty_string(peername)) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_AUTH,
            "msg",          "%s", "Peername is required",
            "username",     "%s", username,
            NULL
        );
        json_t *jn_resp = json_pack("{s:i, s:s, s:s}",
            "result", -1,
            "comment", "Peername is required",
            "username", username
        );
        KW_DECREF(kw)
        return jn_resp;
    }

    /*-----------------------------*
     *  Get destination service
     *-----------------------------*/
    const char *dst_service = kw_get_str(gobj,
        kw,
        "__md_iev__`ievent_gate_stack`0`dst_service",
        json_string_value(json_object_get(kw, "dst_service")),  // it can be of a peer: any type
        0
    );
    if(!dst_service) {
        dst_service = "";
    }
    if(!gobj_find_service(dst_service, FALSE)) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_AUTH,
            "msg",          "%s", "Destination service not found",
            "username",     "%s", username,
            "service",      "%s", dst_service,
            "peername",     "%s", peername,
            "sockname",     "%s", sockname,
            NULL
        );
        json_t *jn_resp = json_pack("{s:i, s:s, s:s, s:s}",
            "result", -1,
            "comment", "Destination service not found",
            "username", username,
            "service", dst_service
        );
        KW_DECREF(kw)
        return jn_resp;
    }

    if(is_ip_denied(peername)) {
        /*
         *  IP not authorized
         */
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_AUTH,
            "msg",          "%s", "Ip denied",
            "username",     "%s", username,
            "service",      "%s", dst_service,
            "peername",     "%s", peername,
            "sockname",     "%s", sockname,
            NULL
        );
        json_t *jn_resp = json_pack("{s:i, s:s, s:s, s:s}",
            "result", -1,
            "comment", "Ip denied",
            "username", username,
            "service", dst_service
        );
        KW_DECREF(kw)
        return jn_resp;
    }

    if(empty_string(jwt)) {
        /*-----------------------------------------------*
         *  Without JWT, check user password,yuneta,ip
         *-----------------------------------------------*/
        do {
            if(!empty_string(password) && priv->gobj_treedb) {
                /*-----------------------------*
                 *      User with password
                 *-----------------------------*/
                char failures_key[2*NAME_MAX + 2];
                password_failures_key(failures_key, sizeof(failures_key), peername, username);
                if(password_login_waits(
                    gobj, failures_key, username, dst_service, peername, sockname
                )) {
                    // Warning already logged: the first one of each wait, the rest counted
                    json_t *jn_resp = json_pack("{s:i, s:s, s:s, s:s}",
                        "result", -1,
                        "comment", "Too many failed logins, try again later.",
                        "username", username,
                        "service", dst_service
                    );
                    KW_DECREF(kw)
                    return jn_resp;
                }

                int authorization = check_password(gobj, username, password);
                if(authorization < 0) {
                    password_login_failed(
                        gobj, failures_key, username, dst_service, peername, sockname
                    );

                    /*
                     *  check_password() returned < 0 — wrong user/password
                     *  combination.  Log a warning so this lands in the
                     *  per-msg stats counters alongside the rest of the
                     *  failure paths in mt_authenticate (every other
                     *  result:-1 branch already logs one).
                     */
                    gobj_log_warning(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_AUTH,
                        "msg",          "%s", "Invalid username or password",
                        "username",     "%s", username,
                        "service",      "%s", dst_service,
                        "peername",     "%s", peername,
                        "sockname",     "%s", sockname,
                        NULL
                    );
                    json_t *jn_resp = json_pack("{s:i, s:s, s:s, s:s}",
                        "result", -1,
                        "comment", "Invalid username or password.",
                        "username", username,
                        "service", dst_service
                    );
                    KW_DECREF(kw)
                    return jn_resp;
                }

                password_login_passed(gobj, failures_key);

                comment = "User authenticated by password";
                break;
            }

            BOOL allow_anonymous_in_localhost = gobj_read_bool_attr(
                gobj, "allow_anonymous_in_localhost"
            );
            if(!allow_anonymous_in_localhost) {
                if(strcmp(username, "yuneta")!=0) {
                    /*
                     *  Only yuneta is allowed without jwt/passw
                     */
                    gobj_log_warning(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_AUTH,
                        "msg",          "%s", "Without JWT/passw only yuneta is allowed",
                        "username",     "%s", username,
                        "service",      "%s", dst_service,
                        "peername",     "%s", peername,
                        "sockname",     "%s", sockname,
                        NULL
                    );
                    json_t *jn_resp = json_pack("{s:i, s:s, s:s, s:s}",
                        "result", -1,
                        "comment", "Without JWT/passw only yuneta is allowed",
                        "username", username,
                        "service", dst_service
                    );
                    KW_DECREF(kw)
                    return jn_resp;
                }
            }

            if(!gobj_read_bool_attr(gobj, "trust_peer_ip")) {
                /*
                 *  The address is a proxy's: it says nothing of the client
                 */
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_AUTH,
                    "msg",          "%s", "Without JWT/passw the peer address is not trusted",
                    "username",     "%s", username,
                    "service",      "%s", dst_service,
                    "peername",     "%s", peername,
                    "sockname",     "%s", sockname,
                    NULL
                );
                json_t *jn_resp = json_pack("{s:i, s:s, s:s, s:s}",
                    "result", -1,
                    "comment", "Without JWT/passw the peer address is not trusted",
                    "username", username,
                    "service", dst_service
                );
                KW_DECREF(kw)
                return jn_resp;
            }

            if(gobj_has_bottom_attr(src, "foreign_page") && gobj_read_bool_attr(src, "foreign_page")) {
                /*
                 *  The address is the one of a browser, and the card is of a
                 *  page of another web that the browser shows
                 */
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_AUTH,
                    "msg",          "%s", "Without JWT/passw the page of a browser is not trusted by its address",
                    "username",     "%s", username,
                    "service",      "%s", dst_service,
                    "peername",     "%s", peername,
                    "sockname",     "%s", sockname,
                    "origin",       "%.128s", gobj_read_str_attr(src, "http_origin"),
                    "host",         "%.128s", gobj_read_str_attr(src, "http_host"),
                    NULL
                );
                json_t *jn_resp = json_pack("{s:i, s:s, s:s, s:s}",
                    "result", -1,
                    "comment", "Without JWT/passw the page of a browser is not trusted by its address",
                    "username", username,
                    "service", dst_service
                );
                KW_DECREF(kw)
                return jn_resp;
            }

            if(is_ip_allowed(peername)) {
                /*
                 *  IP autorizada sin user/passw, usa logged user
                 */
                comment = "User authenticated by Ip allowed";
                break;
            }

            const char *localhost = "127.0.0.";
            if(strncmp(peername, localhost, strlen(localhost))!=0) {
                /*
                 *  Only localhost is allowed without jwt
                 */
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_AUTH,
                    "msg",          "%s", "Without JWT/passw only localhost is allowed",
                    "username",     "%s", username,
                    "service",      "%s", dst_service,
                    "peername",     "%s", peername,
                    "sockname",     "%s", sockname,
                    NULL
                );
                json_t *jn_resp = json_pack("{s:i, s:s, s:s, s:s}",
                    "result", -1,
                    "comment", "Without JWT/passw only localhost is allowed",
                    "username", username,
                    "service", dst_service
                );
                KW_DECREF(kw)
                return jn_resp;
            }

            yuneta_by_local_ip = TRUE;

            /*
             *  If local ip, is yuneta, and is not treedb, let it.
             */
            comment = "User yuneta authenticated by local ip";
            break;

        } while(0);

    } else {
        /*-------------------------------*
         *      HERE user with JWT
         *-------------------------------*/
        const char *status = NULL;

        if(!verify_token(gobj, priv->jn_validations, jwt, &jwt_payload, &status)) {
            char temp[512];
            snprintf(temp, sizeof(temp), "%s", status);
            /*
             *  Never the token: one good elsewhere that reached the wrong
             *  port would be in the log. Its digest tells two apart.
             */
            char jwt_sha256[SHA256_HEX_LEN + 1] = "";
            sha256_hex(jwt, strlen(jwt), jwt_sha256, sizeof(jwt_sha256));  // Error already logged
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_AUTH,
                "msg",          "%s", "Authentication failed: Invalid token",
                "status",       "%s", temp,
                "username",     "%s", username,
                "service",      "%s", dst_service,
                "peername",     "%s", peername,
                "sockname",     "%s", sockname,
                "jwt_sha256",   "%.16s", jwt_sha256,
                "jwt_length",   "%lu", (unsigned long)strlen(jwt),
                NULL
            );
            json_t *jn_resp = json_pack("{s:i, s:s, s:s, s:s}",
                "result", -1,
                "comment", "Authentication failed: Invalid token",
                "username", username,
                "service", dst_service
            );
            JSON_DECREF(jwt_payload);
            KW_DECREF(kw)
            return jn_resp;
        }

        /*-------------------------------------------------*
         *  Get username and validate against our system
         *-------------------------------------------------*/
        /*
         *  A token without them is the issuer's: refused below, a WARNING
         */
        username = kw_get_str(gobj, jwt_payload, "email", "", 0);
        BOOL email_verified = kw_get_bool(gobj, jwt_payload, "email_verified", FALSE, 0);
        if(!email_verified) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_AUTH,
                "msg",          "%s", "Email not verified",
                "username",     "%s", username,
                "service",      "%s", dst_service,
                "peername",     "%s", peername,
                "sockname",     "%s", sockname,
                NULL
            );
            json_t *jn_resp = json_pack("{s:i, s:s, s:s, s:s}",
                "result", -1,
                "comment", "Email not verified",
                "username", username,
                "service", dst_service
            );
            JSON_DECREF(jwt_payload);
            KW_DECREF(kw)
            return jn_resp;
        }
        if(!strchr(username, '@')) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_AUTH,
                "msg",          "%s", "Username must be an email address",
                "username",     "%s", username,
                "service",      "%s", dst_service,
                "peername",     "%s", peername,
                "sockname",     "%s", sockname,
                NULL
            );
            json_t *jn_resp = json_pack("{s:i, s:s, s:s, s:s}",
                "result", -1,
                "comment", "Username must be an email address",
                "username", username,
                "service", dst_service
            );
            JSON_DECREF(jwt_payload);
            KW_DECREF(kw)
            return jn_resp;
        }

        const char *client_refused = login_token_client_refusal(gobj, jwt_payload);
        if(client_refused) {
            const char *azp = json_string_value(json_object_get(jwt_payload, "azp"));
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_AUTH,
                "msg",          "%s", "Authentication failed: token of a client not accepted here",
                "refusal",      "%s", client_refused,
                "azp",          "%.128s", azp? azp : "",
                "username",     "%s", username,
                "service",      "%s", dst_service,
                "peername",     "%s", peername,
                "sockname",     "%s", sockname,
                NULL
            );
            json_t *jn_resp = json_pack("{s:i, s:s, s:s, s:s}",
                "result", -1,
                "comment", client_refused,
                "username", username,
                "service", dst_service
            );
            JSON_DECREF(jwt_payload);
            KW_DECREF(kw)
            return jn_resp;
        }

        json_int_t token_age = 0;
        const char *too_old = login_token_age_refusal(gobj, jwt_payload, username, &token_age);
        if(too_old) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_AUTH,
                "msg",          "%s", "Authentication failed: token too old",
                "refusal",      "%s", too_old,
                "token_age",    "%" JSON_INTEGER_FORMAT, token_age,
                "max_token_age","%" JSON_INTEGER_FORMAT,
                    (json_int_t)gobj_read_integer_attr(gobj, "max_token_age"),
                "username",     "%s", username,
                "service",      "%s", dst_service,
                "peername",     "%s", peername,
                "sockname",     "%s", sockname,
                NULL
            );
            json_t *jn_resp = json_pack("{s:i, s:s, s:s, s:s}",
                "result", -1,
                "comment", too_old,
                "username", username,
                "service", dst_service
            );
            JSON_DECREF(jwt_payload);
            KW_DECREF(kw)
            return jn_resp;
        }

        comment = "User authenticated by jwt";
    }

    /*----------------------------------*
     *  Let it in if there's no treedb
     *----------------------------------*/
    if(!priv->gobj_treedb) {
        /*--------------------------------------*
         *  HACK save username in src,
         *  some entry gate like (IEvent_srv)
         *--------------------------------------*/
        gobj_write_str_attr(src, "__username__", username);
        gobj_write_str_attr(src, "__session_id__", "");

        json_t *jn_resp = json_pack("{s:i, s:s, s:s, s:s, s:s, s:{s:[]}}",
            "result", 0,
            "comment", comment,
            "username", username,
            "session_id", "",
            "dst_service", dst_service,
            "services_roles", dst_service
        );
        JSON_DECREF(jwt_payload);
        KW_DECREF(kw)
        return jn_resp;
    }

    /*------------------------------*
     *      yuneta
     *------------------------------*/
    if(yuneta_by_local_ip) {
        /*--------------------------------------*
         *  HACK save username in src,
         *  some entry gate like (IEvent_srv)
         *--------------------------------------*/
        gobj_write_str_attr(src, "__username__", username);
        gobj_write_str_attr(src, "__session_id__", "");

        /*
         *  Local trusted yuneta: resolve its REAL roles from treedb (the same
         *  role filter as any user), not a hardcoded empty set. The seed yuneta
         *  user holds the root role (service="*"), so it becomes a superuser and
         *  the ievent gate lets it reach any service (e.g. __yuno__). Guarantee
         *  at least its own dst_service so the local escape hatch survives even
         *  if the user record carries no explicit role for it.
         */
        BOOL superuser = FALSE;
        json_t *services_roles = get_user_roles(
            gobj,
            gobj_yuno_realm_id(),
            dst_service,
            username,
            kw,
            &superuser
        );
        service_roles_of(gobj, services_roles, dst_service);  // Error logged

        json_t *jn_resp = json_pack("{s:i, s:s, s:s, s:s, s:s, s:O, s:b}",
            "result", 0,
            "comment", comment,
            "username", username,
            "session_id", "",
            "dst_service", dst_service,
            "services_roles", services_roles,
            "superuser", superuser
        );
        JSON_DECREF(services_roles);
        JSON_DECREF(jwt_payload);
        KW_DECREF(kw)
        return jn_resp;
    }

    /*------------------------------*
     *      Check user
     *------------------------------*/
    json_t *user = gobj_get_node(
        priv->gobj_treedb,
        "users",
        json_pack("{s:s}",
            "id", username
        ),
        json_pack("{s:b}",
            "with_metadata", 1
        ),
        gobj
    );
    if(!user) {
        /*--------------------------------*
         *      Publish
         *--------------------------------*/
        gobj_publish_event(
            gobj,
            EV_AUTHZ_USER_NEW,
            json_pack("{s:s, s:s}",
                "username", username,
                "dst_service", dst_service
            )
        );

        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_AUTH,
            "msg",          "%s", "User does not exist",
            "username",     "%s", username,
            "service",      "%s", dst_service,
            "peername",     "%s", peername,
            "sockname",     "%s", sockname,
            NULL
        );
        json_t *jn_resp = json_pack("{s:i, s:s, s:s, s:s}",
            "result", -1,
            "comment", "User does not exist",
            "username", username,
            "dst_service", dst_service
        );
        JSON_DECREF(jwt_payload);
        KW_DECREF(kw)
        return jn_resp;
    }

    /*------------------------------*
     *      Get user roles
     *------------------------------*/
    BOOL superuser = FALSE;
    json_t *services_roles = get_user_roles(
        gobj,
        gobj_yuno_realm_id(),
        dst_service,
        username,
        kw,
        &superuser
    );

    if(!kw_has_key(services_roles, dst_service)) {
        /*
         *  No authorized in dst service
         */
        gobj_log_warning(gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_AUTH,
            "msg",              "%s", "User has not authz in service",
            "comment",          "%s", comment,
            "username",         "%s", username,
            "service",          "%s", dst_service,
            "peername",         "%s", peername,
            "sockname",         "%s", sockname,
            "services_roles",   "%j", services_roles?services_roles:json_null(),
            NULL
        );
        json_t *jn_resp = json_pack("{s:i, s:s, s:s, s:s}",
            "result", -1,
            "comment", "User has not authz in service",
            "username", username,
            "dst_service", dst_service
        );
        JSON_DECREF(user);
        JSON_DECREF(services_roles);
        JSON_DECREF(jwt_payload);
        KW_DECREF(kw)
        return jn_resp;
    }

    BOOL disabled = kw_get_bool(gobj, user, "disabled", 0, KW_REQUIRED);
    if(disabled) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_AUTH,
            "msg",          "%s", "User disabled",
            "username",     "%s", username,
            "service",      "%s", dst_service,
            "peername",         "%s", peername,
            "sockname",         "%s", sockname,
            NULL
        );
        json_t *jn_resp = json_pack("{s:i, s:s, s:s, s:s}",
            "result", -1,
            "comment", "User disabled",
            "username", username,
            "dst_service", dst_service
        );
        JSON_DECREF(user);
        JSON_DECREF(services_roles);
        JSON_DECREF(jwt_payload);
        KW_DECREF(kw)
        return jn_resp;
    }

    /*------------------------------*
     *      Get session id
     *------------------------------*/
    /*
     *  The id of a session is its own, one per login: `__sessions` holds
     *  ONE entry per connection. The session of the IdP (the `sid` of the
     *  token; "session_state" is from keycloak) is kept in the entry, as
     *  `sid`: two tabs, a reconnection or a copied token are several
     *  connections of one session of the IdP. Up to 7.33.0 the `sid` WAS
     *  the id, so those connections shared one entry: the close of any of
     *  them removed it, and disable-user, delete-user and EV_REJECT_USER,
     *  which walk `__sessions`, did not reach the others. max_sessions
     *  still counts sessions of the IdP (drop_oldest_idp_sessions()).
     */
    char uuid[60];
    create_random_uuid(uuid, sizeof(uuid));  // Error already logged
    const char *session_id = uuid;
    const char *idp_sid = "";

    if(jwt_payload) {
        idp_sid = kw_get_str(
            gobj,
            jwt_payload,
            "sid",
            kw_get_str(gobj, jwt_payload, "session_state", "", 0),
            0
        );
    }

    /*--------------------------------------------*
     *  Get sessions, check max sessions allowed
     *--------------------------------------------*/
    json_int_t max_sessions = kw_get_int(
        gobj,
        user,
        "max_sessions",
        -1,
        KW_REQUIRED
    );

    // TODO if max_sessions is 0 then get the max_sessions of parent role

    /*
     *  If max_sessions continue being 0 get the value of this gclass
     */
    if(max_sessions <= 0) {
        max_sessions = priv->max_sessions_per_user;
    }

    json_t *sessions = kw_get_dict(gobj, user, "__sessions", 0, KW_REQUIRED);
    if(!sessions) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_AUTH,
            "msg",          "%s", "__sessions NULL",
            "username",     "%s", username,
            "service",      "%s", dst_service,
            NULL
        );
    }

    json_t *session;
    void *n; const char *k;

    /*
     *  A channel holds one session: the entry of a login this channel did
     *  before goes (its EV_ON_CLOSE finds the last one only)
     */
    json_object_foreach_safe(sessions, n, k, session) {
        if((hgobj)(uintptr_t)kw_get_int(gobj, session, "channel_gobj", 0, 0) == src) {
            json_object_del(sessions, k);
        }
    }

    if(max_sessions > 0) {
        drop_oldest_idp_sessions(
            gobj,
            sessions,
            max_sessions,
            jwt_payload? idp_sid : session_id,
            username,
            dst_service,
            peername,
            sockname
        );
    }

    /*----------------------------------------------------------------------*
     *  HACK save username,session_id,jwt_payload in src
     *  some entry gate like (IEvent_srv)
     *----------------------------------------------------------------------*/
    gobj_write_str_attr(src, "__username__", username);
    gobj_write_str_attr(src, "__session_id__", session_id);
    if(jwt_payload) {
        gobj_write_json_attr(src, "jwt_payload", jwt_payload);
    }

    /*-------------------------------*
     *      Save session
     *-------------------------------*/
    session = json_pack("{s:s, s:I}",
        "id", session_id,
        "channel_gobj", (json_int_t)(uintptr_t)src
    );
    if(jwt_payload) {
        json_object_set_new(session, "sid", json_string(idp_sid));
    }
    json_object_set(sessions, session_id, session);

    user = gobj_update_node(
        priv->gobj_treedb,
        "users",
        user,
        json_pack("{s:b, s:b}",
            "volatil", 1,
            "with_metadata", 1
        ),
        src
    );

    /*------------------------------*
     *      Save user access
     *------------------------------*/
    add_user_login(gobj, username, jwt_payload, peername);

    /*------------------------------------*
     *  Subscribe to know close session
     *------------------------------------*/
    gobj_subscribe_event(src, EV_ON_CLOSE, 0, gobj);

    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_AUTH,
        "msg",          "%s", "Login",
        "username",     "%s", username,
        "session_id",   "%s", session_id,
        "peername",     "%s", peername,
        "service",      "%s", dst_service,
        "roles",        "%j", services_roles,
        NULL
    );

    /*
     *  WARNING build the response BEFORE publishing: the publish steals the
     *  only reference of user/session/services_roles/jwt_payload.
     *  A login without a token has no jwt_payload: the key is left out (`o*`),
     *  a NULL `o` would fail the whole pack and publish an empty kw.
     */
    json_t *jn_resp = json_pack("{s:i, s:s, s:s, s:s, s:s, s:O, s:b}",
        "result", 0,
        "comment", "User authenticated",
        "username", username,
        "session_id", session_id,
        "dst_service", dst_service,
        "services_roles", services_roles,
        "superuser", superuser
    );
    if(jwt_payload) {
        json_object_set(jn_resp, "jwt_payload", jwt_payload);
    }

    /*--------------------------------*
     *      Publish
     *--------------------------------*/
    int ret = gobj_publish_event(
        gobj,
        EV_AUTHZ_USER_LOGIN,
        json_pack("{s:s, s:s, s:o, s:o, s:o, s:o*}",
            "username", username,
            "dst_service", dst_service,
            "user", user,
            "session", session,
            "services_roles", services_roles,
            "jwt_payload", jwt_payload
        )
    );
    if(ret < 0) {
        /*
         *  Some subscriber refusing user
         */
        gobj_log_warning(gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_AUTH,
            "msg",              "%s", "Some subscriber refusing user",
            "username",         "%s", username,
            "service",          "%s", dst_service,
            "peername",         "%s", peername,
            "sockname",         "%s", sockname,
            NULL
        );
        /*
         *  The refusal is built before the response is released: with a
         *  token, `username` is a string of the jwt_payload that the response
         *  may hold the last reference of.
         */
        json_t *jn_refusal = json_pack("{s:i, s:s, s:s, s:s}",
            "result", -1,
            "comment", "Some subscriber refusing user",
            "username", username,
            "dst_service", dst_service
        );
        JSON_DECREF(jn_resp)
        jn_resp = jn_refusal;

        /*
         *  And its session ends here: the channel publishes no EV_ON_CLOSE
         *  of a client that it did not take
         */
        gobj_send_event(gobj, EV_ON_CLOSE, json_object(), src);
        gobj_write_str_attr(src, "__session_id__", "");
    }

    KW_DECREF(kw)
    return jn_resp;
}




                    /***************************
                     *      Commands
                     ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_help(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    KW_INCREF(kw)
    json_t *jn_resp = gobj_build_cmds_doc(gobj, kw);
    return msg_iev_build_response(
        gobj,
        0,
        jn_resp,
        0,
        0,
        kw  // owned
    );
}

/***************************************************************************
 *  List iss Issuers of OAuth2
 ***************************************************************************/
PRIVATE json_t *cmd_list_jwk(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    json_t *refused_authz = refuse_jwk_without_authz(gobj, "read", kw, src);
    if(refused_authz) {
        return refused_authz;
    }
    json_t *jwks = gobj_read_json_attr(gobj, "jwks");
    json_t *jn_schema = json_desc_to_schema(jwk_desc);

    return msg_iev_build_response(
        gobj,
        0,
        0,
        jn_schema,
        json_incref(jwks),
        kw  // owned
    );
}

/***************************************************************************
 *  Add OAuth2 Issuer
 ***************************************************************************/
PRIVATE json_t *cmd_add_jwk(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *refused_authz = refuse_jwk_without_authz(gobj, "update", kw, src);
    if(refused_authz) {
        return refused_authz;
    }
    const char *kid = kw_get_str(
        gobj,
        kw,
        "kid",
        kw_get_str(gobj, kw, "iss", "", 0),
        0
    );
    const char *n = kw_get_str(
        gobj,
        kw,
        "n",
        kw_get_str(gobj, kw, "pkey", "", 0),
        0
    );

    if(empty_string(kid)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What kid (iss)?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    if(strcmp(kid, "*")==0) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: %s", gobj_yuno_role_plus_name(), JWK_KID_STAR_REFUSED),
            0,
            0,
            kw  // owned
        );
    }
    if(empty_string(n)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What n (pkey)?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    const char *description = kw_get_str(gobj, kw, "description", "", 0);
    const char *alg = kw_get_str(gobj, kw, "alg", "RS256", 0);
    const char *use = kw_get_str(gobj, kw, "use", "sig", 0);
    const char *kty = kw_get_str(gobj, kw, "kty", "RSA", 0);
    const char *e = kw_get_str(gobj, kw, "e", "AQAB", 0);
    const char *x5c = kw_get_str(gobj, kw, "x5c", "", 0);

    json_t *jwks = gobj_read_json_attr(gobj, "jwks");

    /*
     *  Check if the record already exists
     */
    json_t *jn_record = kwjr_get( // Return is NOT yours, unless use of KW_EXTRACT
        gobj,
        jwks,       // kw, NOT owned
        kid,        // id
        0,          // new_record, owned
        jwk_desc,   // json_desc
        NULL,       // idx pointer
        0           // flag
    );
    if(jn_record) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Kid (iss) '%s' already exists", gobj_yuno_role_plus_name(), kid),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  Create new record
     */
    jn_record = create_json_record(gobj, jwk_desc);
    json_object_update_new(
        jn_record,
        json_pack("{s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s}",
            "kid", kid,
            "use", use,
            "kty", kty,
            "alg", alg,
            "e", e,
            "description", description,
            "n", n,
            "x5c", x5c
        )
    );

    /*
     *  Add the new record
     */
    jn_record = kwjr_get(  // Return is NOT yours, unless use of KW_EXTRACT
        gobj,
        jwks,       // kw, NOT owned
        kid,        // id
        jn_record,  // new_record, owned
        jwk_desc,   // json_desc
        NULL,       // idx pointer
        KW_CREATE   // flag
    );

    /*
     *  The running set only: `jwks` is the config's, and not persisted. Up
     *  to 7.25.21 it was, and `write-attr` could plant a trusted key in it
     */

    /*
     *  Create validation key
     */
    json_t *jn_jwk = create_json_record(gobj, jwk_desc);
    json_object_update_new(jn_jwk, json_deep_copy(jn_record));

    json_t *jn_comment = NULL;
    int status = create_validation_key(gobj, jn_jwk, priv->jwks, priv->jn_validations);
    json_incref(jn_record);
    if(status != 0) {
        /*
         *  Out of the running set: list-jwk showed a key that validates
         *  nothing, and add-jwk refused the good one, "already exists"
         */
        size_t idx = json_array_size(jwks);
        while(idx > 0) {
            idx--;
            if(json_array_get(jwks, idx) == jn_record) {
                json_array_remove(jwks, idx);
                break;
            }
        }
        jn_comment = json_sprintf("%s: Cannot create validation key", gobj_yuno_role_plus_name());
    } else {
        jn_comment = json_sprintf(
            "%s: kid (iss) '%s' added until the yuno restarts: put it in the config (jwks) to keep it",
            gobj_yuno_role_plus_name(), kid
        );
    }

    return msg_iev_build_response(
        gobj,
        status,
        jn_comment,
        json_desc_to_schema(jwk_desc),
        jn_record,
        kw  // owned
    );
}

/***************************************************************************
 *  Remove OAuth2 Issuer
 ***************************************************************************/
PRIVATE json_t *cmd_remove_jwk(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    json_t *refused_authz = refuse_jwk_without_authz(gobj, "update", kw, src);
    if(refused_authz) {
        return refused_authz;
    }
    const char *kid = kw_get_str(
        gobj,
        kw,
        "kid",
        kw_get_str(gobj, kw, "iss", "", 0),
        0
    );
    if(empty_string(kid)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What kid (iss)?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    if(strcmp(kid, "*")==0) {
        /*
         *  Never loaded (create_jwt_validations() refuses it): nothing
         *  validates with it, nothing to remove. Up to 7.30.18 its record
         *  was taken out of `jwks`, the answer was 0 "deleted", and the
         *  missing validation logged three ERRORs, one with a stack.
         */
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: %s: it was never loaded, nothing to remove",
                gobj_yuno_role_plus_name(), JWK_KID_STAR_REFUSED
            ),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  Every record of the kid: a rotation keeps two keys of one issuer.
     *  The running set only (see cmd_add_jwk). Up to 7.30.18 only the
     *  first went, and the other key went on validating until the yuno
     *  restarted.
     */
    json_t *jwks = gobj_read_json_attr(gobj, "jwks");
    json_t *jn_removed = json_array();
    size_t idx = json_array_size(jwks);
    while(idx > 0) {
        idx--;
        json_t *jn_record = json_array_get(jwks, idx);
        if(strcmp(kw_get_str(gobj, jn_record, "kid", "", 0), kid)==0) {
            json_array_insert(jn_removed, 0, jn_record);
            json_array_remove(jwks, idx);
        }
    }
    if(json_array_size(jn_removed) == 0) {
        JSON_DECREF(jn_removed)
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: kid (iss) '%s' NOT exist", gobj_yuno_role_plus_name(), kid),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  Destroy validation keys
     */
    int validations = destroy_validation_key(gobj, kid);

    json_t *jn_comment;
    if(validations == 0) {
        jn_comment = json_sprintf(
            "%s: kid (iss) '%s' deleted, it validated no token (its key was refused at load): take it out of the config (jwks) too",
            gobj_yuno_role_plus_name(), kid
        );
    } else {
        jn_comment = json_sprintf(
            "%s: kid (iss) '%s' deleted (%d keys) until the yuno restarts: take it out of the config (jwks) too",
            gobj_yuno_role_plus_name(), kid, (int)json_array_size(jn_removed)
        );
    }

    json_t *jn_data;
    if(json_array_size(jn_removed) == 1) {
        jn_data = json_incref(json_array_get(jn_removed, 0));   // one key: its record, as always
        JSON_DECREF(jn_removed)
    } else {
        jn_data = jn_removed;   // the keys of a rotation: their records
    }

    return msg_iev_build_response(
        gobj,
        0,
        jn_comment,
        json_desc_to_schema(jwk_desc),
        jn_data, // owned
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_authzs(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    KW_INCREF(kw)
    json_t *jn_resp = gobj_build_authzs_doc(gobj, cmd, kw);
    return msg_iev_build_response(
        gobj,
        0,
        0,
        0,
        jn_resp,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_users(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    json_t *refused_authz = refuse_without_authz(gobj, "read", "users", NULL, kw, src);
    if(refused_authz) {
        return refused_authz;
    }
    json_t *jn_filter = kw_get_dict(gobj, kw, "filter", 0, KW_EXTRACT);
    json_t *refused_filter = refuse_filter_on_hidden_col(gobj, "users", jn_filter, kw);
    if(refused_filter) {
        JSON_DECREF(jn_filter)
        return refused_filter;
    }
    json_t *jn_users = gobj_list_nodes(
        priv->gobj_treedb,
        "users",
        jn_filter,
        json_pack("{s:b}",
            "with_metadata", 1
        ),
        gobj
    );

    return msg_iev_build_response(
        gobj,
        0,
        0,
        tranger2_list_topic_desc_cols(priv->tranger, "users"),
        jn_users,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_accesses(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    json_t *refused_authz = refuse_without_authz(gobj, "read", "users_accesses", NULL, kw, src);
    if(refused_authz) {
        return refused_authz;
    }
    json_t *jn_filter = kw_get_dict(gobj, kw, "filter", 0, KW_EXTRACT);
    json_t *refused_filter = refuse_filter_on_hidden_col(gobj, "users_accesses", jn_filter, kw);
    if(refused_filter) {
        JSON_DECREF(jn_filter)
        return refused_filter;
    }
    json_t *jn_users = gobj_list_nodes(
        priv->gobj_treedb,
        "users_accesses",
        jn_filter,
        json_pack("{s:b}",
            "with_metadata", 1
        ),
        gobj
    );

    return msg_iev_build_response(
        gobj,
        0,
        0,
        tranger2_list_topic_desc_cols(priv->tranger, "users_accesses"),
        jn_users,
        kw  // owned
    );
}

/***************************************************************************
 *  Every write of this service lands on the users treedb, and a replica
 *  refuses it: the update answered the node all the same until 7.25.3
 *  (and the in-memory node had moved). Refused here, up front, with one
 *  answer, before anything is read or moved.
 ***************************************************************************/
PRIVATE json_t *refuse_on_replica(hgobj gobj, json_t *kw)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->tranger && !kw_get_bool(gobj, priv->tranger, "master", 0, KW_REQUIRED)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: READ-ONLY replica, the users store cannot be written here",
                gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    return NULL;
}

/***************************************************************************
 *  Has the user of the kw `permission` in the users treedb, on the node `id`
 *  of `topic_name`? NULL is "all of them": the whole topic, the whole
 *  treedb. The scope is what the command acts on, never what the client
 *  says: a role can be scoped by these keys (C_NODE declares them).
 ***************************************************************************/
PRIVATE BOOL user_may_in_treedb(
    hgobj gobj,
    const char *permission,
    const char *topic_name,
    const char *id,
    json_t *kw, // NOT owned
    hgobj src
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    return gobj_user_has_authz_on(
        priv->gobj_treedb,
        permission,
        json_pack("{s:s, s:s*, s:s*}",
            "treedb_name", gobj_read_str_attr(priv->gobj_treedb, "treedb_name"),
            "topic_name", empty_string(topic_name)? NULL : topic_name,
            "id", empty_string(id)? NULL : id
        ),
        kw,
        src
    );
}

/***************************************************************************
 *  The response of a command the user has no `permission` for, or NULL when
 *  they have it (kw untouched). The permission is the one of the users
 *  treedb's own C_NODE (create, read, update, delete), on the topic and the
 *  node the command acts on, so the same user may do the same thing through
 *  `link-nodes` and through `create-user role=`.
 *  Always on, as C_NODE's: up to 7.25.21 these commands were SDF_AUTHZ_X
 *  only, which does nothing while `enable_command_authz` is off (the
 *  default), so any user the gate let in managed users, roles and the
 *  trusted signing keys (add-jwk). Only an EXTERNAL call is checked (its kw
 *  carries the `__username__` the entry gate set, which a peer cannot
 *  spoof), as command_parser does: an internal call carries none.
 ***************************************************************************/
PRIVATE json_t *refuse_without_authz(
    hgobj gobj,
    const char *permission,
    const char *topic_name, // NULL: the whole treedb
    const char *id,         // NULL: the whole topic
    json_t *kw,             // owned only when refused
    hgobj src
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *username = kw_get_str(gobj, kw, "__username__", NULL, 0);
    if(empty_string(username) || src == gobj) {
        return NULL;    // internal call
    }
    if(!priv->gobj_treedb) {
        /*
         *  No users treedb in this yuno ("authz only to local access":
         *  emailsender, or a store that did not open): nobody can be
         *  asked, and there is nothing to manage. Said as what it is,
         *  not as a -403
         */
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: no users treedb in this yuno: users, roles and permissions are not managed here",
                gobj_yuno_role_plus_name()
            ),
            0,
            0,
            kw  // owned
        );
    }
    if(user_may_in_treedb(gobj, permission, topic_name, id, kw, src)) {
        return NULL;
    }
    return msg_iev_build_response(
        gobj,
        -403,
        json_sprintf("%s: no permission to '%s' in service '%s'",
            gobj_yuno_role_plus_name(),
            permission,
            gobj_name(priv->gobj_treedb)
        ),
        0,
        0,
        kw  // owned
    );
}

/***************************************************************************
 *  A role written to a user REPLACES the ones it has, so it asks `update` of
 *  each role that the user loses too, as an update-node with `autolink`: who
 *  may give `viewer` does not take `admin` away.
 ***************************************************************************/
PRIVATE BOOL user_may_replace_roles(
    hgobj gobj,
    const char *username,   // whose roles; one with no record has none
    const char *role_id,    // the one it gets
    json_t *kw,             // NOT owned
    hgobj src
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(empty_string(username)) {
        return TRUE;
    }
    json_t *user = gobj_get_node(
        priv->gobj_treedb,
        "users",
        json_pack("{s:s}", "id", username),
        json_pack("{s:b}", "fkey_only_id", 1),
        gobj
    );

    BOOL may = TRUE;
    size_t idx; json_t *jn_role;
    json_array_foreach(json_object_get(user, "roles"), idx, jn_role) {
        const char *id = json_string_value(jn_role);
        if(empty_string(id) || strcmp(id, role_id)==0) {
            continue;
        }
        if(!user_may_in_treedb(gobj, "update", "roles", id, kw, src)) {
            may = FALSE;
            break;
        }
    }
    JSON_DECREF(user)
    return may;
}

/***************************************************************************
 *  The role of create-user and update-user is a link, an update of its two
 *  ends, as link-nodes: of the user, and of the ROLE (and of the roles it
 *  replaces). A permission scoped to a user does not give that user a role.
 *  `roles^ROLE^users`: a ref of another shape is refused later, with its
 *  cause; here it names no role, so only a permission on the whole topic
 *  holds.
 ***************************************************************************/
PRIVATE json_t *refuse_role_without_authz(hgobj gobj, const char *username, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *role = kw_get_str(gobj, kw, "role", "", 0);
    if(empty_string(role)) {
        return NULL;
    }

    char role_id[NAME_MAX] = {0};
    const char *prefix = "roles^";
    size_t prefix_len = strlen(prefix);
    if(strncmp(role, prefix, prefix_len)==0) {
        const char *id = role + prefix_len;
        size_t len = strcspn(id, "^");
        if(id[len] == '^' && len < sizeof(role_id)) {
            snprintf(role_id, sizeof(role_id), "%.*s", (int)len, id);
        }
    }

    json_t *refused = refuse_without_authz(gobj, "update", "users", username, kw, src);
    if(refused) {
        return refused;
    }
    refused = refuse_without_authz(gobj, "update", "roles", role_id, kw, src);
    if(refused) {
        return refused;
    }

    if(empty_string(kw_get_str(gobj, kw, "__username__", NULL, 0)) || src == gobj) {
        return NULL;    // internal call
    }
    if(!user_may_replace_roles(gobj, username, role_id, kw, src)) {
        return msg_iev_build_response(
            gobj,
            -403,
            json_sprintf("%s: no permission to 'update' in service '%s' the roles that '%s' has: a role replaces them",
                gobj_yuno_role_plus_name(),
                gobj_name(priv->gobj_treedb),
                username
            ),
            0,
            0,
            kw  // owned
        );
    }
    return NULL;
}

/***************************************************************************
 *  The response to a list whose `filter` reads a column flagged 'hidden' of
 *  the topic (the `credentials` of a user, the `jwt_payload` of an access),
 *  or NULL. A filter matches by equality, so it would tell a caller with
 *  `read` what the list masks. kw is owned only when refused.
 ***************************************************************************/
PRIVATE json_t *refuse_filter_on_hidden_col(
    hgobj gobj,
    const char *topic_name,
    json_t *jn_filter,  // NOT owned
    json_t *kw          // owned only when refused
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->tranger || !jn_filter) {
        return NULL;
    }
    const char *key = treedb_filter_hidden_col(priv->tranger, topic_name, jn_filter, FALSE);
    if(!key) {
        return NULL;
    }
    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PARAMETER,
        "msg",          "%s", "filter on a hidden column, refused",
        "topic_name",   "%s", topic_name,
        "key",          "%.64s", key,
        NULL
    );
    return msg_iev_build_response(
        gobj,
        -1,
        json_sprintf("%s: The filter reads a hidden column of topic '%s': '%.*s'",
            gobj_yuno_role_plus_name(), topic_name, utf8_prefix_len(key, 64), key),
        0,
        0,
        kw  // owned
    );
}

/***************************************************************************
 *  The question for the jwk commands. A yuno with no users treedb (local
 *  access only) validates no JWT: it answers list-jwk (the config's jwks,
 *  which nothing here uses) and refuses add-jwk/remove-jwk. With one, its `permission` is asked as for the rest
 ***************************************************************************/
PRIVATE json_t *refuse_jwk_without_authz(hgobj gobj, const char *permission, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->gobj_treedb) {
        if(strcmp(permission, "read")==0) {
            return NULL;    // the list: the config's jwks, which nothing here uses
        }
        /*
         *  Local access only: no JWT is validated here (the validations are
         *  not even made), and nobody can be asked whether the caller may
         *  change the keys. Up to 7.25.22 any valid JWT could add one, and
         *  the key, never used, leaked
         */
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: no users treedb in this yuno: local access only, no JWT is validated here",
                gobj_yuno_role_plus_name()
            ),
            0,
            0,
            kw  // owned
        );
    }
    return refuse_without_authz(gobj, permission, NULL, NULL, kw, src);
}

/***************************************************************************
 *  The same question for the EVENT doors -- EV_ADD_USER, EV_REJECT_USER,
 *  EV_IDP_USER_CREATED -- which no command guard sees: FALSE on a replica,
 *  and said in the log, naming what was not done.
 ***************************************************************************/
PRIVATE BOOL users_store_written_here(hgobj gobj, const char *what, const char *username)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->tranger && !kw_get_bool(gobj, priv->tranger, "master", 0, KW_REQUIRED)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_AUTH,
            "msg",          "%s", "READ-ONLY replica, the users store cannot be written here",
            "what",         "%s", what,
            "username",     "%s", username,
            NULL
        );
        return FALSE;
    }
    return TRUE;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_create_user(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    const char *username = kw_get_str(gobj, kw, "username", "", 0);
    json_t *refused_authz = refuse_without_authz(gobj, "create", "users", username, kw, src);
    if(refused_authz) {
        return refused_authz;
    }
    refused_authz = refuse_role_without_authz(gobj, username, kw, src);
    if(refused_authz) {
        return refused_authz;
    }
    json_t *refused = refuse_on_replica(gobj, kw);
    if(refused) {
        return refused;
    }

    if(empty_string(username)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What username?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    /*-----------------------------*
     *  Check if username exists
     *-----------------------------*/
    json_t *user = gobj_get_node(
        priv->gobj_treedb,
        "users",
        json_pack("{s:s}",
            "id", username
        ),
        0,
        gobj
    );
    if(user) {
        JSON_DECREF(user)
        return msg_iev_build_response(gobj,
            -1,
            json_sprintf("%s: User already exists: %s", gobj_yuno_role_plus_name(), username),
            0,
            0,
            kw  // owned
        );
    }

    /*-----------------------------*
     *      Optional password
     *  KC/IdP-authenticated users have no local password (credentials
     *  null) — auth is by JWT.  Only build credentials when a password is
     *  explicitly given; otherwise create the user password-less, the same
     *  way register-idp-user and the initial_load users do.
     *-----------------------------*/
    json_object_del(kw, "credentials");     // built here, from the password only
    const char *password = kw_get_str(gobj, kw, "password", "", 0);
    if(!empty_string(password)) {
        json_int_t hashIterations = kw_get_int(
            gobj,
            kw,
            "hashIterations",
            gobj_read_integer_attr(gobj, "hashIterations"),
            KW_WILD_NUMBER
        );
        const char *algorithm = kw_get_str(
            gobj,
            kw,
            "algorithm",
            gobj_read_str_attr(gobj, "algorithm"),
            0
        );
        json_t *credentials = hash_password(
            gobj,
            password,
            algorithm,
            hashIterations
        );
        if(!credentials) {
            return msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("%s: cannot hash the password of user '%s' (see the log)",
                gobj_yuno_role_plus_name(), username),
                0,
                0,
                kw  // owned
            );
        }
        json_object_set_new(kw, "credentials", credentials);
    }

    if(gobj_send_event(gobj, EV_ADD_USER, kw_incref(kw), src) < 0) {
        return msg_iev_build_response(
            gobj,
            -1,
            // Error already logged
            json_sprintf("%s: Can't create user %s (see the log)", gobj_yuno_role_plus_name(), username),
            0,
            0,
            kw  // owned
        );
    }

    user = gobj_get_node(
        priv->gobj_treedb,
        "users",
        json_pack("{s:s}", "id", username),
        json_pack("{s:b}",
            "with_metadata", 1
        ),
        gobj
    );
    if(!user) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Can't create user: %s", gobj_yuno_role_plus_name(), username),
            0,
            0,
            kw  // owned
        );
    } else {
        return msg_iev_build_response(
            gobj,
            0,
            json_sprintf("%s: User created: %s", gobj_yuno_role_plus_name(), username),
            tranger2_list_topic_desc_cols(priv->tranger, "users"),
            user,
            kw  // owned
        );
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_update_user(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    const char *username = kw_get_str(gobj, kw, "username", "", 0);
    json_t *refused_authz = refuse_without_authz(gobj, "update", "users", username, kw, src);
    if(refused_authz) {
        return refused_authz;
    }
    refused_authz = refuse_role_without_authz(gobj, username, kw, src);
    if(refused_authz) {
        return refused_authz;
    }
    json_t *refused = refuse_on_replica(gobj, kw);
    if(refused) {
        return refused;
    }

    if(empty_string(username)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What username?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    /*-----------------------------*
     *  Check if username exists
     *-----------------------------*/
    json_t *user = gobj_get_node(
        priv->gobj_treedb,
        "users",
        json_pack("{s:s}",
            "id", username
        ),
        0,
        gobj
    );
    if(!user) {
        return msg_iev_build_response(gobj,
            -1,
            json_sprintf("%s: User does not exist: %s", gobj_yuno_role_plus_name(), username),
            0,
            0,
            kw  // owned
        );
    }
    JSON_DECREF(user)   // only needed to confirm existence; drop before re-fetch

    /*-----------------------------*
     *      Optional password
     *  KC/IdP-authenticated users have no local password (credentials
     *  null) — auth is by JWT.  Only build credentials when a password is
     *  explicitly given; otherwise leave the stored credentials untouched
     *  (gobj_update_node merges columns), so a password-less update keeps
     *  the existing password / JWT-only login intact.
     *-----------------------------*/
    json_object_del(kw, "credentials");     // built here, from the password only
    const char *password = kw_get_str(gobj, kw, "password", "", 0);
    if(!empty_string(password)) {
        json_int_t hashIterations = kw_get_int(
            gobj,
            kw,
            "hashIterations",
            gobj_read_integer_attr(gobj, "hashIterations"),
            KW_WILD_NUMBER
        );
        const char *algorithm = kw_get_str(
            gobj,
            kw,
            "algorithm",
            gobj_read_str_attr(gobj, "algorithm"),
            0
        );
        json_t *credentials = hash_password(
            gobj,
            password,
            algorithm,
            hashIterations
        );
        if(!credentials) {
            return msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("%s: cannot hash the password of user '%s' (see the log)",
                gobj_yuno_role_plus_name(), username),
                0,
                0,
                kw  // owned
            );
        }
        json_object_set_new(kw, "credentials", credentials);
    }

    if(gobj_send_event(gobj, EV_ADD_USER, kw_incref(kw), src) < 0) {
        return msg_iev_build_response(
            gobj,
            -1,
            // Error already logged
            json_sprintf("%s: Can't update user %s (see the log)", gobj_yuno_role_plus_name(), username),
            0,
            0,
            kw  // owned
        );
    }

    user = gobj_get_node(
        priv->gobj_treedb,
        "users",
        json_pack("{s:s}", "id", username),
        json_pack("{s:b}",
            "with_metadata", 1
        ),
        gobj
    );
    if(!user) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Can't update user: %s", gobj_yuno_role_plus_name(), username),
            0,
            0,
            kw  // owned
        );
    } else {
        return msg_iev_build_response(
            gobj,
            0,
            json_sprintf("%s: User updated: %s", gobj_yuno_role_plus_name(), username),
            tranger2_list_topic_desc_cols(priv->tranger, "users"),
            user,
            kw  // owned
        );
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_enable_user(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    const char *username = kw_get_str(gobj, kw, "username", "", 0);
    json_t *refused_authz = refuse_without_authz(gobj, "update", "users", username, kw, src);
    if(refused_authz) {
        return refused_authz;
    }
    json_t *refused = refuse_on_replica(gobj, kw);
    if(refused) {
        return refused;
    }

    if(empty_string(username)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What username?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    json_t *user = gobj_get_node(
        priv->gobj_treedb,
        "users",
        json_pack("{s:s}", "id", username),
        json_pack("{s:b}",
            "with_metadata", 1
        ),
        gobj
    );
    if(!user) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: User not found: '%s'", gobj_yuno_role_plus_name(), username),
            0,
            0,
            kw  // owned
        );
    }

    JSON_DECREF(user)

    /*
     *  Only the column this command changes. The node read above is a VIEW:
     *  its hidden `credentials` come as a null mask, and writing that view
     *  back erased the local password (7.25.4 and earlier, since 55266cbb5).
     */
    user = gobj_update_node(
        priv->gobj_treedb,
        "users",
        json_pack("{s:s, s:b}", "id", username, "disabled", 0),
        0,
        src
    );
    if(!user) {
        // Error already logged
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: cannot enable user '%s' (see the log)",
                gobj_yuno_role_plus_name(), username),
            0,
            0,
            kw  // owned
        );
    }

    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: User enabled: %s", gobj_yuno_role_plus_name(), username),
        tranger2_list_topic_desc_cols(priv->tranger, "users"),
        user,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_disable_user(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    const char *username = kw_get_str(gobj, kw, "username", "", 0);
    json_t *refused_authz = refuse_without_authz(gobj, "update", "users", username, kw, src);
    if(refused_authz) {
        return refused_authz;
    }
    json_t *refused = refuse_on_replica(gobj, kw);
    if(refused) {
        return refused;
    }

    if(empty_string(username)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What username?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    json_t *user = gobj_get_node(
        priv->gobj_treedb,
        "users",
        json_pack("{s:s}", "id", username),
        json_pack("{s:b}",
            "with_metadata", 1
        ),
        gobj
    );
    if(!user) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: User not found: '%s'", gobj_yuno_role_plus_name(), username),
            0,
            0,
            kw  // owned
        );
    }

    JSON_DECREF(user)

    /*
     *  Only the column this command changes. The node read above is a VIEW:
     *  its hidden `credentials` come as a null mask, and writing that view
     *  back erased the local password (7.25.4 and earlier, since 55266cbb5).
     */
    user = gobj_update_node(
        priv->gobj_treedb,
        "users",
        json_pack("{s:s, s:b}", "id", username, "disabled", 1),
        0,
        src
    );
    if(!user) {
        // Error already logged
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: cannot disable user '%s' (see the log)",
                gobj_yuno_role_plus_name(), username),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  Kick the user's live sessions. EV_REJECT_USER reads "username" and
     *  OWNS its kw: the node (which keys on "id") made the kick a no-op, and
     *  the event freed the node the response below hands out. The same bug
     *  cmd_delete_user had.
     */
    gobj_send_event(gobj, EV_REJECT_USER, json_pack("{s:s}", "username", username), src);

    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: User disabled: %s", gobj_yuno_role_plus_name(), username),
        tranger2_list_topic_desc_cols(priv->tranger, "users"),
        user,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_delete_user(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    const char *username = kw_get_str(gobj, kw, "username", "", 0);
    json_t *refused_authz = refuse_without_authz(gobj, "delete", "users", username, kw, src);
    if(refused_authz) {
        return refused_authz;
    }
    json_t *refused = refuse_on_replica(gobj, kw);
    if(refused) {
        return refused;
    }
    BOOL force = kw_get_bool(gobj, kw, "force", 0, KW_WILD_NUMBER);

    if(empty_string(username)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What username?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    json_t *user = gobj_get_node(
        priv->gobj_treedb,
        "users",
        json_pack("{s:s}", "id", username),
        json_pack("{s:b}",
            "with_metadata", 1
        ),
        gobj
    );
    if(!user) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: User not found: '%s'", gobj_yuno_role_plus_name(), username),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  Immutability is the only 'do not delete' boundary (the seed root/admin
     *  users). It is force-proof at the treedb layer; check it up front so we
     *  refuse cleanly without first rejecting the user's sessions.
     */
    if(kw_get_bool(gobj, user, "__md_treedb__`immutable", 0, 0)) {
        JSON_DECREF(user)
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Can't delete user '%s': it is immutable (protected).", gobj_yuno_role_plus_name(), username),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  Roles are NOT a protection: a local (password) user can hold roles too,
     *  so refusing on roles would be wrong -- but silently dropping its links
     *  would be worse. Require 'force' as an explicit acknowledgement; with it,
     *  gobj_delete_node unlinks the roles first, then deletes.
     */
    if(!force && json_array_size(kw_get_list(gobj, user, "roles", 0, 0)) > 0) {
        JSON_DECREF(user)
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf(
                "%s: User '%s' holds roles. Pass force=1 to delete it "
                "(its role links will be unlinked).",
                gobj_yuno_role_plus_name(), username
            ),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  Kick the user's live sessions. EV_REJECT_USER reads "username" from its
     *  kw and looks the user up itself, so it must get a {username} kw -- NOT
     *  the node (which keys on "id"): passing the node made reject a silent
     *  no-op AND, because the event owns and frees its kw, freed `user` under
     *  gobj_delete_node below (a use-after-free that only mem-tracking caught).
     */
    gobj_send_event(gobj, EV_REJECT_USER, json_pack("{s:s}", "username", username), src);

    /*
     *  gobj_delete_node consumes the `user` ref (success or failure), so it is
     *  not touched afterwards. 'force' unlinks the role fkeys first.
     */
    int ret = gobj_delete_node(
        priv->gobj_treedb,
        "users",
        user,
        force? json_pack("{s:b}", "force", 1) : 0,
        gobj
    );
    if(ret < 0) {
        // Error already logged (treedb_delete_node)
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Can't delete user '%s'", gobj_yuno_role_plus_name(), username),
            0,
            0,
            kw  // owned
        );
    }

    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: User deleted: %s", gobj_yuno_role_plus_name(), username),
        0,
        0,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_check_user_passw(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    const char *username = kw_get_str(gobj, kw, "username", "", 0);
    json_t *refused_authz = refuse_without_authz(gobj, "update", "users", username, kw, src);
    if(refused_authz) {
        return refused_authz;
    }

    /*--------------------------*
     *      Get parameters
     *--------------------------*/
    const char *password = kw_get_str(gobj, kw, "password", "", 0);
    if(empty_string(username)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What username?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    if(empty_string(password)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What password?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    /*-----------------------------*
     *  Get username
     *-----------------------------*/
    json_t *user = gobj_get_node(
        priv->gobj_treedb,
        "users",
        json_pack("{s:s}",
            "id", username
        ),
        0,
        src
    );
    if(!user) {
        return msg_iev_build_response(gobj,
            -1,
            json_sprintf("%s: User does not exist: %s", gobj_yuno_role_plus_name(), username),
            0,
            0,
            kw  // owned
        );
    }

    int authorization = check_password(gobj, username, password);

    JSON_DECREF(user)
    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: Password match: %s", gobj_yuno_role_plus_name(), authorization==0?"Yes":"No"),
        0,
        0, // owned
        kw  // owned
    );

}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_set_user_passw(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    const char *username = kw_get_str(gobj, kw, "username", "", 0);
    json_t *refused_authz = refuse_without_authz(gobj, "update", "users", username, kw, src);
    if(refused_authz) {
        return refused_authz;
    }
    json_t *refused = refuse_on_replica(gobj, kw);
    if(refused) {
        return refused;
    }

    /*--------------------------*
     *      Get parameters
     *--------------------------*/
    const char *password = kw_get_str(gobj, kw, "password", "", 0);
    if(empty_string(username)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What username?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    if(empty_string(password)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What password?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    /*-----------------------------*
     *  Get username
     *-----------------------------*/
    json_t *user = gobj_get_node(
        priv->gobj_treedb,
        "users",
        json_pack("{s:s}",
            "id", username
        ),
        0,
        src
    );
    if(!user) {
        return msg_iev_build_response(gobj,
            -1,
            json_sprintf("%s: User does not exist: %s", gobj_yuno_role_plus_name(), username),
            0,
            0,
            kw  // owned
        );
    }

    json_int_t hashIterations = kw_get_int(
        gobj,
        kw,
        "hashIterations",
        gobj_read_integer_attr(gobj, "hashIterations"),
        KW_WILD_NUMBER
    );
    const char *algorithm = kw_get_str(
        gobj,
        kw,
        "algorithm",
        gobj_read_str_attr(gobj, "algorithm"),
        0
    );

    /*-----------------------------*
     *      Update user
     *-----------------------------*/
    json_t *credentials = hash_password(
        gobj,
        password,
        algorithm,
        hashIterations
    );
    if(!credentials) {
        JSON_DECREF(user)
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: cannot hash the password of user '%s' (see the log)",
                gobj_yuno_role_plus_name(), username),
            0,
            0,
            kw  // owned
        );
    }
    JSON_DECREF(user)

    user = gobj_update_node(
        priv->gobj_treedb,
        "users",
        json_pack("{s:s, s:o}",
            "id", username,
            "credentials", credentials
        ),
        0,
        gobj
    );
    if(!user) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Cannot update the password of user '%s' (see the log)",
                gobj_yuno_role_plus_name(), username),
            0,
            0,
            kw  // owned
        );
    }
    JSON_DECREF(user)

    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: Updated user password: %s", gobj_yuno_role_plus_name(), username),
        0,
        0, // owned
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_roles(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    json_t *refused_authz = refuse_without_authz(gobj, "read", "roles", NULL, kw, src);
    if(refused_authz) {
        return refused_authz;
    }
    json_t *jn_filter = kw_get_dict(gobj, kw, "filter", 0, KW_EXTRACT);
    json_t *refused_filter = refuse_filter_on_hidden_col(gobj, "roles", jn_filter, kw);
    if(refused_filter) {
        JSON_DECREF(jn_filter)
        return refused_filter;
    }
    json_t *jn_roles = gobj_list_nodes(
        priv->gobj_treedb,
        "roles",
        jn_filter,
        json_pack("{s:b}",
            "with_metadata", 1
        ),
        gobj
    );

    json_t *jn_data = jn_roles;

    return msg_iev_build_response(
        gobj,
        0,
        0,
        tranger2_list_topic_desc_cols(priv->tranger, "roles"),
        jn_data,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_user_roles(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    const char *username = kw_get_str(gobj, kw, "username", "", 0);
    json_t *refused_authz = refuse_without_authz(gobj, "read", "users", username, kw, src);
    if(refused_authz) {
        return refused_authz;
    }

    if(empty_string(username)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What username?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    json_t *user = gobj_get_node(
        priv->gobj_treedb,
        "users",
        json_pack("{s:s}", "id", username),
        json_pack("{s:b}",
            "with_metadata", 1
        ),
        gobj
    );
    if(!user) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: User not found: '%s'", gobj_yuno_role_plus_name(), username),
            0,
            0,
            kw  // owned
        );
    }

    json_t *roles = gobj_node_parents(
        priv->gobj_treedb,
        "users", // topic_name
        json_pack("{s:s}",
            "id", username
        ),
        "roles", // link
        json_pack("{s:b, s:b}",
            "refs", 1,
            "with_metadata", 1
        ),
        gobj
    );

    JSON_DECREF(user)

    return msg_iev_build_response(
        gobj,
        0,
        0,
        0,
        roles,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_user_authzs(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    const char *username = kw_get_str(gobj, kw, "username", "", 0);
    json_t *refused_authz = refuse_without_authz(gobj, "read", "users", username, kw, src);
    if(refused_authz) {
        return refused_authz;
    }
    refused_authz = refuse_without_authz(gobj, "read", "roles", NULL, kw, src);
    if(refused_authz) {
        return refused_authz;
    }

    if(empty_string(username)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What username?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    json_t *user = gobj_get_node(
        priv->gobj_treedb,
        "users",
        json_pack("{s:s}", "id", username),
        json_pack("{s:b}",
            "with_metadata", 1
        ),
        gobj
    );
    if(!user) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: User not found: '%s'", gobj_yuno_role_plus_name(), username),
            0,
            0,
            kw  // owned
        );
    }

    json_t *services_roles = json_array();

    json_t *roles_refs = gobj_node_parents(
        priv->gobj_treedb,
        "users", // topic_name
        json_pack("{s:s}",
            "id", username
        ),
        "roles", // link
        json_pack("{s:b, s:b}",
            "list_dict", 1,
            "with_metadata", 1
        ),
        gobj
    );

    int idx; json_t *role_ref;
    json_array_foreach(roles_refs, idx, role_ref) {
        json_t *role = gobj_get_node(
            priv->gobj_treedb,
            "roles", // topic_name
            json_incref(role_ref),
            json_pack("{s:b, s:b}",
                "list_dict", 1,
                "with_metadata", 1
            ),
            gobj
        );

        json_array_append(services_roles, role);

        json_t *tree_roles = gobj_node_children(
            priv->gobj_treedb,
            "roles", // topic_name
            role,    // 'id' and pkey2s fields are used to find the node
            "roles",
            json_pack("{s:b}", // filter to children tree
                "disabled", 0
            ),
            json_pack("{s:b, s:b, s:b}",
                "list_dict", 1,
                "with_metadata", 1,
                "recursive", 1
            ),
            gobj
        );

        json_t *child;
        int idx3;
        json_array_foreach(tree_roles, idx3, child) {
            json_array_append_new(services_roles, json_incref(child));
        }
        json_decref(tree_roles);
    }
    json_decref(roles_refs);
    JSON_DECREF(user)

    return msg_iev_build_response(
        gobj,
        0,
        0,
        0,
        services_roles,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_set_max_sessions(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    const char *username = kw_get_str(gobj, kw, "username", "", 0);
    json_t *refused_authz = refuse_without_authz(gobj, "update", empty_string(username)? NULL : "users", username, kw, src);
    if(refused_authz) {
        return refused_authz;
    }
    json_t *refused = refuse_on_replica(gobj, kw);
    if(refused) {
        return refused;
    }

    int max_sessions = (int)kw_get_int(gobj, kw, "max_sessions", 0, KW_WILD_NUMBER);

    const char *dst;
    if(empty_string(username)) {
        dst = gobj_short_name(gobj);
        gobj_write_integer_attr(gobj, "max_sessions_per_user", max_sessions);
        gobj_save_persistent_attrs(gobj, json_string("max_sessions_per_user"));

    } else {
        dst = username;
        json_t *user = gobj_get_node(
            priv->gobj_treedb,
            "users",
            json_pack("{s:s}", "id", username),
            json_pack("{s:b}",
                "with_metadata", 1
            ),
            gobj
        );
        if(!user) {
            return msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("%s: User not found: %s", gobj_yuno_role_plus_name(), username),
                0,
                0,
                kw  // owned
            );
        }

        JSON_DECREF(user)

        /*
         *  Only the column this command changes: the view read above masks
         *  the hidden `credentials` as null, and writing it back erased the
         *  local password (7.25.4 and earlier, since 55266cbb5).
         */
        json_t *updated = gobj_update_node(
            priv->gobj_treedb,
            "users",
            json_pack("{s:s, s:i}", "id", username, "max_sessions", max_sessions),
            0,
            src
        );
        if(!updated) {
            // Error already logged
            return msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("%s: cannot set max_sessions of user '%s' (see the log)",
                    gobj_yuno_role_plus_name(), username),
                0,
                0,
                kw  // owned
            );
        }
        JSON_DECREF(updated)
    }

    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: Set max_sessions: %d in %s", gobj_yuno_role_plus_name(), max_sessions, dst),
        0,
        0,
        kw  // owned
    );
}




                    /***************************
                     *      Local Methods
                     ***************************/




/***************************************************************************
 *  Create validations for the keys of a login (`jwks`): made only with the
 *  store open, a yuno with local access only validates no login token
 ***************************************************************************/
PRIVATE int create_jwt_validations(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jwks = gobj_read_json_attr(gobj, "jwks");

    priv->jwks = jwks_create(NULL);
    priv->jn_validations = json_array();

    int idx; json_t *jn_record;
    json_array_foreach(jwks, idx, jn_record) {
        const char *kid = kw_get_str(gobj, jn_record, "kid", "", 0);
        if(strcmp(kid, "*")==0) {
            gobj_log_error(gobj, 0,
                "function",         "%s", __FUNCTION__,
                "msgset",           "%s", MSGSET_CONFIGURATION,
                "msg",              "%s", JWK_KID_STAR_REFUSED,
                "kid",              "%s", kid,
                NULL
            );
            continue;
        }
        json_t *jn_jwk = create_json_record(gobj, jwk_desc);
        json_object_update_new(jn_jwk, json_deep_copy(jn_record));
        create_validation_key(gobj, jn_jwk, priv->jwks, priv->jn_validations);
    }

    return 0;
}

/***************************************************************************
 *  Create validations for the keys of the operator assertions: an EC key
 *  has no place in jwk_desc (crv, x, y), so the record is taken as it is
 *  written. Of the config: made whether the store opens or not
 ***************************************************************************/
PRIVATE int create_assertion_validations(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->assertion_jwks = jwks_create(NULL);
    priv->jn_assertion_validations = json_array();

    int idx; json_t *jn_record;
    json_t *assertion_jwks = gobj_read_json_attr(gobj, "assertion_jwks");
    json_array_foreach(assertion_jwks, idx, jn_record) {
        if(!json_is_object(jn_record) ||
                empty_string(kw_get_str(gobj, jn_record, "kid", "", 0)) ||
                strcmp(kw_get_str(gobj, jn_record, "kid", "", 0), "*")==0) {
            gobj_log_error(gobj, 0,
                "function",         "%s", __FUNCTION__,
                "msgset",           "%s", MSGSET_CONFIGURATION,
                "msg",              "%s", "An assertion key needs the kid of its issuer",
                NULL
            );
            continue;
        }
        create_validation_key(
            gobj,
            json_deep_copy(jn_record),
            priv->assertion_jwks,
            priv->jn_assertion_validations
        );
    }

    time_t leeway = (time_t)gobj_read_integer_attr(gobj, "assertion_time_leeway");
    json_t *jn_validation;
    json_array_foreach(priv->jn_assertion_validations, idx, jn_validation) {
        jwt_checker_t *jwt_checker = (jwt_checker_t *)(uintptr_t)kw_get_int(
            gobj, jn_validation, "jwt_checker", 0, KW_REQUIRED
        );
        jwt_checker_time_leeway(jwt_checker, JWT_CLAIM_NBF, leeway);
        jwt_checker_time_leeway(jwt_checker, JWT_CLAIM_EXP, leeway);
    }

    return 0;
}

/***************************************************************************
 *  Destroy validations
 ***************************************************************************/
PRIVATE void free_validations(hgobj gobj, json_t **jn_validations, jwk_set_t **jwks)
{
    int idx; json_t *jn_validation;
    json_array_foreach(*jn_validations, idx, jn_validation) {
        jwt_checker_t *jwt_checker = (jwt_checker_t *)(uintptr_t)kw_get_int(
            gobj,
            jn_validation,
            "jwt_checker",
            0,
            KW_REQUIRED
        );
        jwt_checker_free(jwt_checker);
    }
    JSON_DECREF(*jn_validations)

    if(*jwks) {
        jwks_free(*jwks);
        *jwks = NULL;
    }
}

PRIVATE int destroy_jwt_validations(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    free_validations(gobj, &priv->jn_validations, &priv->jwks);
    free_validations(gobj, &priv->jn_assertion_validations, &priv->assertion_jwks);

    return 0;
}

/***************************************************************************
 *  jn_jwt is duplicate json of a entry in jwks
 ***************************************************************************/
PRIVATE int create_validation_key(
    hgobj gobj,
    json_t *jn_jwk, // owned
    jwk_set_t *jwks,
    json_t *jn_validations
) {
    const char *kid = kw_get_str(gobj, jn_jwk, "kid", "", KW_REQUIRED);
    const char *algorithm = kw_get_str(gobj, jn_jwk, "alg", "", KW_REQUIRED);

    if(empty_string(kid) || strcmp(kid, "*")==0) {
        // the callers refuse it: a checker with no issuer takes any iss
        gobj_log_error(gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_CONFIGURATION,
            "msg",              "%s", "A key needs the issuer (iss) of its tokens as its kid",
            "kid",              "%s", kid,
            NULL
        );
        JSON_DECREF(jn_jwk)
        return -1;
    }

    /*
     *  Convert Encryption algorithm string to enum
     */
    jwt_alg_t alg = jwt_str_alg(algorithm);
    if(alg == JWT_ALG_INVAL) {
        gobj_log_error(gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_CONFIGURATION,
            "msg",              "%s", "JWT Algorithm UNKNOWN",
            "msg",              "%s", "jwt_str_alg() FAILED",
            "kid",              "%s", kid,
            "algorithm",        "%s", algorithm,
            NULL
        );
        JSON_DECREF(jn_jwk)
        return -1;
    }

    /*
     *  Create the jwk_item
     */
    jwk_item_t *jwk_item = jwk_process_one(jwks, jn_jwk);
    if(!jwk_item) {
        gobj_log_error(gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_INTERNAL,
            "msg",              "%s", "jwk_process_one() FAILED",
            "kid",              "%s", kid,
            "algorithm",        "%s", algorithm,
            NULL
        );
        JSON_DECREF(jn_jwk)
        return -1;
    }
    jwks_item_add(jwks, jwk_item);

    /*
     *  Create the jwk_checker
     */
    jwt_checker_t *jwt_checker = jwt_checker_new();
    if(!jwt_checker) {
        gobj_log_error(gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_INTERNAL,
            "msg",              "%s", "jwk_process_one() FAILED",
            "kid",              "%s", kid,
            "algorithm",        "%s", algorithm,
            NULL
        );
        jwks_item_free2(jwks, jwk_item);
        JSON_DECREF(jn_jwk)

        return -1;
    }

    if(jwt_checker_setkey(jwt_checker, alg, jwk_item)!=0) {
        const char *serror = jwt_checker_error_msg(jwt_checker);
        gobj_log_error(gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_INTERNAL,
            "msg",              "%s", "jwt_checker_setkey() FAILED",
            "serror",           "%s", serror,
            "kid",              "%s", kid,
            "algorithm",        "%s", algorithm,
            NULL
        );
        jwks_item_free2(jwks, jwk_item);
        jwt_checker_free(jwt_checker);
        JSON_DECREF(jn_jwk)
        return -1;
    }

    jwt_checker_time_leeway(jwt_checker, JWT_CLAIM_NBF, 0);
    jwt_checker_time_leeway(jwt_checker, JWT_CLAIM_EXP, 0);
    jwt_checker_claim_set(jwt_checker, JWT_CLAIM_ISS, kid);
    if(jwt_checker_error(jwt_checker) != 0) {
        const char *serror = jwt_checker_error_msg(jwt_checker);
        gobj_log_error(gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_INTERNAL,
            "msg",              "%s", "jwt_checker_* FAILED",
            "serror",           "%s", serror,
            "kid",              "%s", kid,
            "algorithm",        "%s", algorithm,
            NULL
        );
        jwt_checker_free(jwt_checker);
        JSON_DECREF(jn_jwk)
        return -1;
    }

    json_object_set_new(jn_jwk, "jwt_checker", json_integer((json_int_t)jwt_checker));
    json_array_append_new(jn_validations, jn_jwk);

    return 0;
}

/***************************************************************************
 *  Destroy the validations of a kid, all of them (a rotation keeps two keys
 *  of one issuer), and their keys. Return how many validations went: 0 when
 *  the key of the kid was refused at load, which is no error.
 ***************************************************************************/
PRIVATE int destroy_validation_key(
    hgobj gobj,
    const char *kid
) {
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    int destroyed = 0;
    size_t idx = json_array_size(priv->jn_validations);
    while(idx > 0) {
        idx--;
        json_t *jn_validation = json_array_get(priv->jn_validations, idx);
        if(strcmp(kw_get_str(gobj, jn_validation, "kid", "", 0), kid)!=0) {
            continue;
        }
        jwt_checker_t *jwt_checker = (jwt_checker_t *)(uintptr_t)kw_get_int(
            gobj,
            jn_validation,
            "jwt_checker",
            0,
            KW_REQUIRED
        );
        jwt_checker_free(jwt_checker);
        json_array_remove(priv->jn_validations, idx);
        destroyed++;
    }

    jwk_item_t *jwk_item;
    while((jwk_item = jwks_find_bykid(priv->jwks, kid))) {
        jwks_item_free2(priv->jwks, jwk_item);
    }

    return destroyed;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE BOOL verify_token(
    hgobj gobj,
    json_t *jn_validations,
    const char *token,
    json_t **jwt_payload_,
    const char **status
) {
    BOOL validated = FALSE;
    *jwt_payload_ = NULL;
    *status = "No OAuth2 Issuer found";

    int idx; json_t *jn_validation;
    json_array_foreach(jn_validations, idx, jn_validation) {
        const char *jn_validation_iss = kw_get_str(gobj, jn_validation, "kid", "", KW_REQUIRED);

        jwt_checker_t *jwt_checker = (jwt_checker_t *)(uintptr_t)kw_get_int(
            gobj, jn_validation, "jwt_checker", 0, KW_REQUIRED
        );

        json_t *payload = jwt_checker_verify2(jwt_checker, token);
        if(!payload) {
            /* jwt_checker_verify2 now fails closed: a NULL return means this
             * checker rejected the token (the verdict moved into the return
             * value). Surface this checker's reason so the caller gets a
             * specific error instead of the generic default, then keep trying
             * any other configured issuers. */
            if(jwt_checker_error(jwt_checker)) {
                *status = jwt_checker_error_msg(jwt_checker);
            }
            continue;
        }

        // the checker asks iss == kid already (create_validation_key): a second lock
        const char *jn_jwt_iss = kw_get_str(gobj, payload, "iss", "", 0);
        if(empty_string(jn_jwt_iss) || strcmp(jn_validation_iss, jn_jwt_iss)!=0) {
            *status = "Token of no issuer configured here (its iss)";
            JSON_DECREF(payload)
            continue;
        }

        *jwt_payload_ = payload;

        if(!jwt_checker_error(jwt_checker)) {
            validated = TRUE;
        }
        *status = jwt_checker_error_msg(jwt_checker);
        break;
    }

    return validated;
}

/***************************************************************************
 *
 ***************************************************************************/
// PRIVATE json_t *identify_system_user(
//     hgobj gobj,
//     const char **username,
//     BOOL include_groups,
//     BOOL verbose
// )
// {
//     PRIVATE_DATA *priv = gobj_priv_data(gobj);
//
//     json_t *user = gobj_get_node(
//         priv->gobj_treedb,
//         "users",
//         json_pack("{s:s, s:b}",
//             "id", *username,
//             "disabled", 0
//         ),
//         json_pack("{s:b}",
//             "with_metadata", 1
//         ),
//         gobj
//     );
//     if(user) {
//         return user;
//     }
//
//     if(include_groups) {
//         /*-------------------------------*
//          *  HACK user's group is valid
//          *-------------------------------*/
//         static gid_t groups[30]; // HACK to use outside
//         int ngroups = sizeof(groups)/sizeof(groups[0]);
//         getgrouplist(*username, 0, groups, &ngroups);
//         for(int i=0; i<ngroups; i++) {
//             struct group *gr = getgrgid(groups[i]);
//             if(gr) {
//                 user = gobj_get_node(
//                     priv->gobj_treedb,
//                     "users",
//                     json_pack("{s:s}", "id", gr->gr_name),
//                     json_pack("{s:b}",
//                         "with_metadata", 1
//                     ),
//                     gobj
//                 );
//                 if(user) {
//                     gobj_log_warning(gobj, 0,
//                         "function",     "%s", __FUNCTION__,
//                         "msgset",       "%s", MSGSET_INFO,
//                         "msg",          "%s", "Using groupname instead of username",
//                         "username",     "%s", *username,
//                         "groupname",    "%s", gr->gr_name,
//                         NULL
//                     );
//                     *username = gr->gr_name;
//                     return user;
//                 }
//             }
//         }
//     }
//
//     if(verbose) {
//         gobj_log_warning(gobj, 0,
//             "function",     "%s", __FUNCTION__,
//             "msgset",       "%s", MSGSET_INFO,
//             "msg",          "%s", "username not found in system",
//             "username",     "%s", *username,
//             NULL
//         );
//     }
//     return 0; // username as user or group not found
// }

/***************************************************************************
 *  Constant-time comparison
 *      Always compares all bytes, takes constant time.
 *      ✅ Yes — resistant to timing attacks.
 ***************************************************************************/
PRIVATE int secure_eq(const uint8_t *a, const uint8_t *b, size_t n)
{
    if(!a || !b) {
        return -1;
    }
    unsigned int diff = 0;
    for(size_t i = 0; i < n; i++) {
        diff |= (unsigned int)(a[i] ^ b[i]);
    }
    return diff == 0 ? 0 : -1;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int gen_salt(hgobj gobj, uint8_t *salt, size_t salt_len)
{
#if defined(__linux__)
#if defined(CONFIG_HAVE_OPENSSL)
    /* OpenSSL preferred when both backends are enabled */
    if(RAND_bytes(salt, (int)salt_len) != 1) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "RAND_bytes() FAILED",
            NULL
        );
        return -1;
    }
#elif defined(CONFIG_HAVE_MBEDTLS)
    if(psa_generate_random(salt, salt_len) != PSA_SUCCESS) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "psa_generate_random() FAILED",
            NULL
        );
        return -1;
    }
#else
    #error "No crypto library defined"
#endif
#endif
    return 0;
}

/***************************************************************************
 *  PBKDF2-HMAC with arbitrary digest
 *
 *  password    : NUL-terminated string
 *  salt        : salt bytes
 *  salt_len    : length of salt
 *  iterations  : cost factor, 1 to PBKDF2_MAX_ITERATIONS
 *  digest_name : e.g. "sha256", "sha3-512", "sm3"
 *  out_key     : output buffer
 *  out_len     : its size, the digest's at least
 *
 *  Returns the size of the key written in out_key (the digest's), or -1 on
 *  failure: out_key is then not a key. Up to 7.33.0 the OpenSSL build
 *  returned the size also when PKCS5_PBKDF2_HMAC() failed, and its callers
 *  took what their buffer held (the stack) for the key. `iterations` was an
 *  unsigned int: a -1 was 4294967295, refused by OpenSSL (that failure) and
 *  run by mbedTLS, inside the loop of the yuno.
 *
 *  The rounds run inside the loop of the yuno, which does nothing else
 *  meanwhile: about 0.4 s per million with sha512 on a desktop core. So
 *  the count is bounded here, where a hash is made (create-user,
 *  update-user, set-user-pwd) and where one is checked (a login against a
 *  stored credential, whoever wrote it): PBKDF2_MAX_ITERATIONS is above
 *  every published recommendation (OWASP 2023: 210000 for sha512, 600000
 *  for sha256, 1300000 for sha1) and under one second of work. Up to 7.33.0
 *  the bound was INT_MAX: one login against a credential holding it kept
 *  the yuno busy for a quarter of an hour.
 ***************************************************************************/
#define PBKDF2_MAX_ITERATIONS   2000000

/*
 *  Each credential of a user costs a PBKDF2 in the login of a peer nobody
 *  knows yet. The commands write one.
 */
#define MAX_CREDENTIALS_CHECKED 4

PRIVATE int pbkdf2_any(
    hgobj gobj,
    const char *password,
    const uint8_t *salt,
    size_t salt_len,
    json_int_t iterations,
    const char *digest_name,
    uint8_t *out_key,
    size_t out_len
) {
    int ret = 0;

    if(iterations < 1 || iterations > PBKDF2_MAX_ITERATIONS) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "PBKDF2 iterations out of range",
            "iterations",   "%" JSON_INTEGER_FORMAT, iterations,
            "max",          "%d", PBKDF2_MAX_ITERATIONS,
            "digest",       "%s", digest_name,
            NULL
        );
        return -1;
    }

#if defined(__linux__)
#if defined(CONFIG_HAVE_OPENSSL)
    /* OpenSSL preferred when both backends are enabled */

    EVP_MD *md = EVP_MD_fetch(NULL, digest_name, NULL);
    if(!md) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Unable to get openssl digest",
            "digest",       "%s", digest_name,
            NULL
        );
        return -1;
    }

    int md_size = EVP_MD_get_size(md);
    if(md_size <= 0) { /* Should not happen for HMAC-capable digests */
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "EVP_MD_get_size() failed",
            "digest",       "%s", digest_name,
            NULL
        );
        EVP_MD_free(md);
        return -1;
    }

    if(md_size > out_len) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "out_key size too small",
            "digest",       "%s", digest_name,
            "md_size",      "%d", (int)md_size,
            "out_len",      "%d", (int)out_len,
            NULL
        );
        EVP_MD_free(md);
        return -1;
    }

    if(PKCS5_PBKDF2_HMAC(
        password, (int)strlen(password),
        salt, (int)salt_len,
        (int)iterations, md,
        (int)md_size, out_key
    ) != 1) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "PKCS5_PBKDF2_HMAC() failed",
            "digest",       "%s", digest_name,
            NULL
        );
        EVP_MD_free(md);
        return -1;
    }

    EVP_MD_free(md);
    ret = md_size;

#elif defined(CONFIG_HAVE_MBEDTLS)
    /* Convert lowercase digest name to mbedtls_md_type_t */
    char upper_name[32];
    size_t ni;
    for(ni = 0; ni < sizeof(upper_name) - 1 && digest_name[ni]; ni++) {
        upper_name[ni] = (char)((digest_name[ni] >= 'a' && digest_name[ni] <= 'z')
                                ? digest_name[ni] - 32 : digest_name[ni]);
    }
    upper_name[ni] = '\0';

    mbedtls_md_type_t pmd_type;
    if(strcmp(upper_name, "SHA256") == 0 || strcmp(upper_name, "SHA-256") == 0) {
        pmd_type = MBEDTLS_MD_SHA256;
    } else if(strcmp(upper_name, "SHA384") == 0 || strcmp(upper_name, "SHA-384") == 0) {
        pmd_type = MBEDTLS_MD_SHA384;
    } else if(strcmp(upper_name, "SHA512") == 0 || strcmp(upper_name, "SHA-512") == 0) {
        pmd_type = MBEDTLS_MD_SHA512;
    } else if(strcmp(upper_name, "SHA1") == 0 || strcmp(upper_name, "SHA-1") == 0) {
        pmd_type = MBEDTLS_MD_SHA1;
    } else if(strcmp(upper_name, "SHA3-256") == 0) {
        pmd_type = MBEDTLS_MD_SHA3_256;
    } else if(strcmp(upper_name, "SHA3-384") == 0) {
        pmd_type = MBEDTLS_MD_SHA3_384;
    } else if(strcmp(upper_name, "SHA3-512") == 0) {
        pmd_type = MBEDTLS_MD_SHA3_512;
    } else {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Unsupported digest",
            "digest",       "%s", digest_name,
            NULL
        );
        return -1;
    }

    const mbedtls_md_info_t *md_info = mbedtls_md_info_from_type(pmd_type);
    if(!md_info) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Unsupported digest",
            "digest",       "%s", digest_name,
            NULL
        );
        return -1;
    }

    int md_size = (int)mbedtls_md_get_size(md_info);
    if((size_t)md_size > out_len) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "out_key size too small",
            "digest",       "%s", digest_name,
            "md_size",      "%d", md_size,
            "out_len",      "%d", (int)out_len,
            NULL
        );
        return -1;
    }

    if(mbedtls_pkcs5_pbkdf2_hmac_ext(mbedtls_md_get_type(md_info),
        (const unsigned char *)password, strlen(password),
        salt, salt_len,
        (unsigned int)iterations,
        (uint32_t)md_size, out_key) != 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "mbedtls_pkcs5_pbkdf2_hmac_ext() failed",
            "digest",       "%s", digest_name,
            NULL
        );
        return -1;
    }

    ret = md_size;

#else
#error "No crypto library defined"
#endif
#endif

    return ret;
}

/***************************************************************************
 *  Return

    "credentials" : [
        {
            "type": "password",
            "secretData": {
                "value": "???",
                "salt": "???=="
            },
            "credentialData" : {
                "hashIterations": 27500,
                "algorithm": "sha512",
                "additionalParameters": {
                }
            }
        }
    ]

 ***************************************************************************/
PRIVATE json_t *hash_password(
    hgobj gobj,
    const char *password,
    const char *digest,
    json_int_t iterations
)
{
    if(empty_string(digest)) {
        digest = "sha512";
    }
    if(iterations == 0) {
        iterations = 27500;
    }

    uint8_t salt[16];
    if(gen_salt(gobj, salt, sizeof(salt)) != 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "RAND_bytes() FAILED",
            NULL
        );
        return NULL;
    }

    uint8_t hash[EVP_MAX_MD_SIZE] = {0};

    int hash_len = pbkdf2_any(
        gobj,
        password,
        salt, sizeof(salt),
        iterations, digest,
        hash, sizeof(hash)
    );
    if(hash_len <= 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "pbkdf2_any() failed",
            "digest",       "%s", digest,
            NULL
        );
        return NULL;
    }

    gbuffer_t *gbuf_hash = gbuffer_binary_to_base64((const char *)hash, hash_len);
    gbuffer_t *gbuf_salt = gbuffer_binary_to_base64((const char *)salt, sizeof(salt));
    char *hash_b64 = gbuffer_cur_rd_pointer(gbuf_hash);
    char *salt_b64 = gbuffer_cur_rd_pointer(gbuf_salt);

    json_t *credential_list = json_array();
    json_t *credential = json_pack("{s:s, s:{s:s, s:s}, s:{s:I, s:s, s:{}}}",
        "type", "password",
        "secretData",
            "value", hash_b64,
            "salt", salt_b64,
        "credentialData",
            "hashIterations", (json_int_t)iterations,
            "algorithm", digest,
            "additionalParameters"
    );
    json_array_append_new(credential_list, credential);

    GBUFFER_DECREF(gbuf_hash);
    GBUFFER_DECREF(gbuf_salt);

    return credential_list;
}

/***************************************************************************
 *  Verify a PBKDF2-HMAC derived key matches the expected value
 *
 *  password     : NUL-terminated password string
 *  salt         : salt bytes
 *  salt_len     : length of salt
 *  iterations   : cost factor (>=1)
 *  digest_name  : e.g., "sha256", "sha3-512", "sm3"
 *  expected_dk  : expected derived key bytes
 *  expected_len : length of expected_dk (and of recomputed dk)
 *
 *  Returns 0 on match, -1 on error or mismatch
 ***************************************************************************/
PRIVATE int pbkdf2_verify_any(
    hgobj gobj,
    const char *password,
    const uint8_t *salt,
    size_t salt_len,
    json_int_t iterations,
    const char *digest,
    const uint8_t *expected_dk,
    size_t expected_len
)
{
    uint8_t hash[EVP_MAX_MD_SIZE] = {0};

    int hash_len = pbkdf2_any(
        gobj,
        password,
        salt, salt_len,
        iterations, digest,
        hash, sizeof(hash)
    );

    if(hash_len <= 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "pbkdf2_any() failed",
            "digest",       "%s", digest,
            NULL
        );
        return -1;
    }
    if(hash_len != expected_len) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "expected_len don't match",
            "digest",       "%s", digest,
            "hash_len",     "%d", (int)hash_len,
            "expected_len", "%d", (int)expected_len,
            NULL
        );
        return -1;
    }

    return secure_eq(hash, expected_dk, expected_len); /* 0 = match, -1 = mismatch/error */
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int match_hash(
    hgobj gobj,
    const char *password,
    const char *hash_b64,
    const char *salt_b64,
    const char *digest,
    json_int_t iterations
)
{
    gbuffer_t *gbuf_hash = gbuffer_base64_to_binary((const char *)hash_b64, strlen(hash_b64));
    gbuffer_t *gbuf_salt = gbuffer_base64_to_binary((const char *)salt_b64, strlen(salt_b64));
    if(!gbuf_hash || !gbuf_salt) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_AUTH,
            "msg",          "%s", "A credential of the user is not base64, it matches no password",
            NULL
        );
        GBUFFER_DECREF(gbuf_hash);
        GBUFFER_DECREF(gbuf_salt);
        return -1;
    }
    uint8_t *hash = gbuffer_cur_rd_pointer(gbuf_hash);
    uint8_t *salt = gbuffer_cur_rd_pointer(gbuf_salt);
    size_t hash_len = gbuffer_leftbytes(gbuf_hash);
    size_t salt_len = gbuffer_leftbytes(gbuf_salt);

    int ret = pbkdf2_verify_any(
        gobj,
        password,
        salt, salt_len,
        iterations, digest,
        hash, hash_len
    );
    GBUFFER_DECREF(gbuf_hash);
    GBUFFER_DECREF(gbuf_salt);

    return ret;
}

/***************************************************************************
 *  The key of the failed password logins of a user from an address:
 *  "address username". The address is the peer's without its port, as the
 *  allowed and denied lists of the yuno read it ("[2001:db8::1]:5678" ->
 *  "2001:db8::1", an ipv4 on a dual-stack socket as its ipv4), and an ipv6
 *  is its /64: a host has every address of its own /64, so by address it
 *  would never wait. The username is the peer's text: capped, and a KEY of
 *  the table (json_object_get/set), never a kw path.
 ***************************************************************************/
PRIVATE void password_failures_key(
    char *key,
    size_t key_size,
    const char *peername,
    const char *username
)
{
    char ip[NAME_MAX];

    if(peername[0] == '[') {
        snprintf(ip, sizeof(ip), "%s", peername + 1);
        char *p = strchr(ip, ']');
        if(p) {
            *p = 0;
        }
    } else {
        snprintf(ip, sizeof(ip), "%s", peername);
        char *p = strchr(ip, ':');
        if(p && !strchr(p + 1, ':')) {
            *p = 0; // one ':' is the port of an ipv4; more is a bare ipv6
        }
    }

    const char *v4_mapped = "::ffff:";
    size_t len = strlen(v4_mapped);
    if(strncasecmp(ip, v4_mapped, len)==0 && strchr(ip + len, '.')) {
        memmove(ip, ip + len, strlen(ip + len) + 1);
    }

    if(strchr(ip, ':')) {
        char *scope = strchr(ip, '%');  // the interface of a link-local address
        if(scope) {
            *scope = 0;
        }
        struct in6_addr addr6;
        if(inet_pton(AF_INET6, ip, &addr6) == 1) {
            memset(addr6.s6_addr + 8, 0, 8);
            if(!inet_ntop(AF_INET6, &addr6, ip, sizeof(ip))) {
                snprintf(ip, sizeof(ip), "%s", peername);   // cannot be: it fits
            }
        }
    }

    /*
     *  Capped at a whole character: a cut inside a multibyte one is not
     *  UTF-8, the table refused such a key in silence and that pair was
     *  never counted.
     */
    snprintf(key, key_size, "%s %.*s", ip, utf8_prefix_len(username, NAME_MAX), username);
}

/***************************************************************************
 *  TRUE when the password login of this pair (user, address) is not to be
 *  checked now: the wait its failed logins started has not ended. Said
 *  once per wait, a WARNING: the logins refused after it are counted
 *  (`not_checked`), and the next log of the pair says how many.
 ***************************************************************************/
PRIVATE BOOL password_login_waits(
    hgobj gobj,
    const char *key,
    const char *username,
    const char *dst_service,
    const char *peername,
    const char *sockname
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(gobj_read_integer_attr(gobj, "max_password_failures") <= 0) {
        return FALSE;
    }
    json_t *record = json_object_get(priv->password_failures, key);
    if(!record) {
        return FALSE;
    }
    if(test_msectimer((uint64_t)json_integer_value(json_object_get(record, "t_forget")))) {
        json_object_del(priv->password_failures, key);
        return FALSE;
    }
    uint64_t t_wait = (uint64_t)json_integer_value(json_object_get(record, "t_wait"));
    if(t_wait == 0 || test_msectimer(t_wait)) {
        return FALSE;
    }

    json_int_t not_checked = json_integer_value(json_object_get(record, "not_checked")) + 1;
    json_object_set_new(record, "not_checked", json_integer(not_checked));
    if(not_checked == 1) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_AUTH,
            "msg",          "%s", "Password login refused and not checked: too many failed logins of this user from this address",
            "username",     "%s", username,
            "service",      "%s", dst_service,
            "peername",     "%s", peername,
            "sockname",     "%s", sockname,
            "failures",     "%ld", (long)json_integer_value(json_object_get(record, "failures")),
            "wait_ms",      "%ld", (long)json_integer_value(json_object_get(record, "wait")),
            NULL
        );
    }
    return TRUE;
}

/***************************************************************************
 *  A password login was checked and failed: counted for its pair (user,
 *  address). From `max_password_failures` on, each failure starts a wait,
 *  twice the one before up to `password_failure_max_wait`, said with ONE
 *  WARNING (a failure is checked once per wait at most). The table is
 *  kept with the oldest failure first: the records nobody failed again
 *  for PASSWORD_FAILURES_FORGET_WAITS times the longest wait go from its
 *  head, and so does the oldest one when the table is full, which is said
 *  at most once per PASSWORD_FAILURES_FULL_LOG_MS.
 ***************************************************************************/
PRIVATE void password_login_failed(
    hgobj gobj,
    const char *key,
    const char *username,
    const char *dst_service,
    const char *peername,
    const char *sockname
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_int_t max_failures = gobj_read_integer_attr(gobj, "max_password_failures");
    if(max_failures <= 0) {
        return;
    }
    json_int_t first_wait = gobj_read_integer_attr(gobj, "password_failure_wait");
    json_int_t max_wait = gobj_read_integer_attr(gobj, "password_failure_max_wait");
    json_int_t max_records = gobj_read_integer_attr(gobj, "max_password_failure_records");
    if(first_wait < 1) {
        first_wait = 1;
    }
    if(max_wait < first_wait) {
        max_wait = first_wait;
    }

    /*
     *  The forgotten ones, from the head
     */
    void *iter;
    while((iter = json_object_iter(priv->password_failures))) {
        json_t *oldest = json_object_iter_value(iter);
        if(!test_msectimer((uint64_t)json_integer_value(json_object_get(oldest, "t_forget")))) {
            break;
        }
        json_object_del(priv->password_failures, json_object_iter_key(iter));
    }

    json_int_t failures = 0;
    json_int_t not_checked = 0;
    json_t *record = json_object_get(priv->password_failures, key);
    if(record) {
        failures = json_integer_value(json_object_get(record, "failures"));
        not_checked = json_integer_value(json_object_get(record, "not_checked"));
        json_object_del(priv->password_failures, key);   // set again below, the last of the table
    } else if(max_records > 0) {
        while((json_int_t)json_object_size(priv->password_failures) >= max_records) {
            /*
             *  The oldest one that does not wait: failures with names made
             *  up do not end the wait of another
             */
            for(iter = json_object_iter(priv->password_failures); iter;
                    iter = json_object_iter_next(priv->password_failures, iter)) {
                json_int_t t_wait = json_integer_value(
                    json_object_get(json_object_iter_value(iter), "t_wait")
                );
                if(!t_wait || test_msectimer((uint64_t)t_wait)) {
                    break;
                }
            }
            if(!iter) {
                iter = json_object_iter(priv->password_failures);   // all wait
            }
            json_object_del(priv->password_failures, json_object_iter_key(iter));
            priv->password_failures_evicted++;
        }
        if(priv->password_failures_evicted > 0 &&
                (priv->t_password_failures_full == 0 ||
                    test_msectimer(priv->t_password_failures_full))) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_AUTH,
                "msg",          "%s", "Table of failed password logins full: the oldest failures are forgotten",
                "max_password_failure_records", "%ld", (long)max_records,
                "forgotten",    "%ld", (long)priv->password_failures_evicted,
                "username",     "%s", username,
                "peername",     "%s", peername,
                NULL
            );
            priv->t_password_failures_full = start_msectimer(PASSWORD_FAILURES_FULL_LOG_MS);
            priv->password_failures_evicted = 0;
        }
    }
    failures++;

    json_int_t wait = 0;
    if(failures >= max_failures) {
        wait = first_wait;
        for(json_int_t i = max_failures; i < failures && wait < max_wait; i++) {
            wait *= 2;
        }
        if(wait > max_wait) {
            wait = max_wait;
        }
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_AUTH,
            "msg",          "%s", "Too many failed password logins of a user from an address: its next one is not checked until a wait ends",
            "username",     "%s", username,
            "service",      "%s", dst_service,
            "peername",     "%s", peername,
            "sockname",     "%s", sockname,
            "failures",     "%ld", (long)failures,
            "wait_ms",      "%ld", (long)wait,
            "not_checked",  "%ld", (long)not_checked,
            NULL
        );
        not_checked = 0;
    }

    json_object_set_new(
        priv->password_failures,
        key,
        json_pack("{s:I, s:I, s:I, s:I, s:I}",
            "failures", failures,
            "wait", wait,
            "t_wait", (json_int_t)(wait > 0? start_msectimer((uint64_t)wait) : 0),
            "t_forget", (json_int_t)start_msectimer(
                (uint64_t)max_wait * PASSWORD_FAILURES_FORGET_WAITS
            ),
            "not_checked", not_checked
        )
    );
}

/***************************************************************************
 *  A password login was checked and passed: the failures of its pair
 *  (user, address) are forgotten
 ***************************************************************************/
PRIVATE void password_login_passed(hgobj gobj, const char *key)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_object_del(priv->password_failures, key);
}

/***************************************************************************
 *  The session of the IdP of an entry of `__sessions`: the `sid` of its
 *  token ("" for a token that names none), or, for a login by password,
 *  the id of the entry itself (a session of its own)
 ***************************************************************************/
PRIVATE const char *idp_session_of(json_t *session)
{
    json_t *jn_sid = json_object_get(session, "sid");
    if(json_is_string(jn_sid)) {
        return json_string_value(jn_sid);
    }
    return kw_get_str(0, session, "id", "", 0);
}

/***************************************************************************
 *  max_sessions counts sessions of the IdP, not connections: the
 *  connections of one token (the tabs of a browser, the agents that share
 *  a token) are one session, as up to 7.33.0, when the `sid` was the key of
 *  the entry. While the user has max_sessions or more sessions of the IdP
 *  other than the one of the new login, the oldest one goes, with every
 *  connection it holds.
 ***************************************************************************/
PRIVATE void drop_oldest_idp_sessions(
    hgobj gobj,
    json_t *sessions,
    json_int_t max_sessions,
    const char *new_idp_session,
    const char *username,
    const char *dst_service,
    const char *peername,
    const char *sockname
) {
    const char *k;
    json_t *session;

    json_t *idp_sessions = json_object();
    json_object_foreach(sessions, k, session) {
        json_object_set_new(idp_sessions, idp_session_of(session), json_true());
    }
    json_object_del(idp_sessions, new_idp_session);

    while((json_int_t)json_object_size(idp_sessions) >= max_sessions) {
        /*
         *  The first entry is the oldest one
         */
        json_t *jn_oldest = NULL;
        json_object_foreach(sessions, k, session) {
            const char *idp_session = idp_session_of(session);
            if(strcmp(idp_session, new_idp_session) != 0) {
                jn_oldest = json_string(idp_session);
                break;
            }
        }
        if(!jn_oldest) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "No session to drop, while counted",
                "username",     "%s", username,
                NULL
            );
            break;
        }
        const char *oldest = json_string_value(jn_oldest);

        json_t *keys = json_array();
        json_object_foreach(sessions, k, session) {
            if(strcmp(idp_session_of(session), oldest) == 0) {
                json_array_append_new(keys, json_string(k));
            }
        }

        size_t idx;
        json_t *jn_key;
        json_array_foreach(keys, idx, jn_key) {
            const char *key = json_string_value(jn_key);
            session = json_object_get(sessions, key);
            hgobj prev_channel_gobj = (hgobj)(uintptr_t)kw_get_int(
                gobj, session, "channel_gobj", 0, KW_REQUIRED
            );
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_AUTH,
                "msg",          "%s", "Drop session, max sessions reached",
                "max_sessions", "%d", (int)max_sessions,
                "username",     "%s", username,
                "service",      "%s", dst_service,
                "peername",     "%s", peername,
                "sockname",     "%s", sockname,
                "session",      "%j", session,
                NULL
            );
            json_object_del(sessions, key);
            if(prev_channel_gobj) {
                gobj_send_event(prev_channel_gobj, EV_DROP, 0, gobj);
            }
        }
        JSON_DECREF(keys)

        json_object_del(idp_sessions, oldest);
        JSON_DECREF(jn_oldest)
    }
    JSON_DECREF(idp_sessions)
}

/***************************************************************************
 *  Return -2 if username is not authorized
 *  Return 0 if password matches
 ***************************************************************************/
PRIVATE int check_password(
    hgobj gobj,
    const char *username,
    const char *password
) {
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    // TODO a client_id can have permitted usernames in blank

    if(empty_string(username)) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_AUTH,
            "msg",          "%s", "No username given to check password",
            NULL
        );
        return -2;
    }
    json_t *user = gobj_get_node(
        priv->gobj_treedb,
        "users",
        json_pack("{s:s}",
            "id", username
        ),
        json_pack("{s:b}",
            "show_hidden", 1
        ),
        gobj
    );
    if(!user) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_AUTH,
            "msg",          "%s", "User does not exist",
            "username",     "%s", username,
            NULL
        );
        return -2;
    }

    json_t *credentials = kw_get_list(gobj, user, "credentials", 0, KW_REQUIRED);

    int idx; json_t *credential;
    json_array_foreach(credentials, idx, credential) {
        if(idx >= MAX_CREDENTIALS_CHECKED) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_AUTH,
                "msg",          "%s", "The user has too many credentials, only the first ones are checked",
                "username",     "%s", username,
                "credentials",  "%d", (int)json_array_size(credentials),
                "checked",      "%d", MAX_CREDENTIALS_CHECKED,
                NULL
            );
            break;
        }
        const char *hash_saved = kw_get_str(
            gobj,
            credential,
            "secretData`value",
            "",
            KW_REQUIRED
        );
        const char *salt = kw_get_str(
            gobj,
            credential,
            "secretData`salt",
            "",
            KW_REQUIRED
        );
        json_int_t hashIterations = kw_get_int(
            gobj,
            credential,
            "credentialData`hashIterations",
            0,
            KW_REQUIRED
        );
        const char *algorithm = kw_get_str(
            gobj,
            credential,
            "credentialData`algorithm",
            "",
            KW_REQUIRED
        );

        if(match_hash(
            gobj,
            password,
            hash_saved,
            salt,
            algorithm,
            hashIterations
        )==0) {
            JSON_DECREF(user)
            return 0;
        }
    }

    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_AUTH,
        "msg",          "%s", "User pwd not matched",
        "username",     "%s", username,
        NULL
    );

    JSON_DECREF(user)
    return -2;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *append_role(
    hgobj gobj,
    json_t *services_roles, // not owned
    json_t *role,       // not owned
    const char *dst_realm_id,
    const char *dst_service
)
{
    BOOL disabled = kw_get_bool(gobj, role, "disabled", 0, KW_REQUIRED|KW_WILD_NUMBER);
    if(!disabled) {
        const char *service = kw_get_str(gobj, role, "service", "", KW_REQUIRED);
        const char *realm_id = kw_get_str(gobj, role, "realm_id", "", KW_REQUIRED);
        if((strcmp(realm_id, dst_realm_id)==0 || strcmp(realm_id, "*")==0)) {
            if(strcmp(service, dst_service)==0 || strcmp(service, "*")==0
            ) {
                json_t *srv_roles = service_roles_of(gobj, services_roles, dst_service);
                json_array_append_new(
                    srv_roles,
                    json_string(kw_get_str(gobj, role, "id", "", KW_REQUIRED))
                );
            }
        }
    }

    return services_roles;
}

/***************************************************************************
 *
    Ejemplo de respuesta:

    "services_roles": {
        "treedb_controlcenter": [
            "manage-controlcenter",
            "owner"
        ],
        "treedb_authzs": [
            "manage-authzs",
            "write-authzs",
            "read-authzs",
            "owner"
        ]
    }

 ***************************************************************************/
/***************************************************************************
 *  TRUE if the role is a wildcard-service (root) role effective in this realm:
 *  service="*" (reaches any service) and realm "*" or the current realm. This
 *  is what makes a channel a superuser for the per-service routing gate.
 ***************************************************************************/
PRIVATE BOOL role_is_wildcard_service(hgobj gobj, json_t *role, const char *dst_realm_id)
{
    const char *r_service = kw_get_str(gobj, role, "service", "", 0);
    if(strcmp(r_service, "*")!=0) {
        return FALSE;
    }
    const char *r_realm = kw_get_str(gobj, role, "realm_id", "", 0);
    if(strcmp(r_realm, "*")==0 || strcmp(r_realm, dst_realm_id)==0) {
        return TRUE;
    }
    return FALSE;
}

PRIVATE json_t *get_user_roles(
    hgobj gobj,
    const char *dst_realm_id,
    const char *dst_service,
    const char *username,
    json_t *kw,         // not owned
    BOOL *superuser     // out, optional: set TRUE if user holds a service="*" role
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *services_roles = json_object();

    json_t *roles_refs = gobj_node_parents(
        priv->gobj_treedb,
        "users", // topic_name
        json_pack("{s:s}",
            "id", username
        ),
        "roles", // link
        json_pack("{s:b, s:b}",
            "list_dict", 1,
            "with_metadata", 1
        ),
        gobj
    );
    if(!roles_refs) {
        return services_roles;
    }

    json_t *required_services = json_object_get(kw, "required_services");   // of the card of a peer
    if(!json_is_array(required_services)) {
        if(!empty_json(required_services)) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PROTOCOL,
                "msg",          "%s", "The required_services of the identity card is not a list, ignored",
                "username",     "%s", username,
                "dst_service",  "%s", dst_service,
                NULL
            );
        }
        required_services = NULL;
    }

    int idx; json_t *role_ref;
    json_array_foreach(roles_refs, idx, role_ref) {
        json_t *role = gobj_get_node(
            priv->gobj_treedb,
            "roles", // topic_name
            json_incref(role_ref),
            json_pack("{s:b, s:b}",
                "list_dict", 1,
                "with_metadata", 1
            ),
            gobj
        );
        if(kw_get_bool(gobj, role, "disabled", 0, KW_REQUIRED|KW_WILD_NUMBER)) {
            json_decref(role);
            continue;
        }

        if(superuser && !*superuser && role_is_wildcard_service(gobj, role, dst_realm_id)) {
            *superuser = TRUE;
        }

        append_role(
            gobj,
            services_roles,
            role,
            dst_realm_id,
            dst_service
        );

        int idx2; json_t *required_service;
        json_array_foreach(required_services, idx2, required_service) {
            const char *service = json_string_value(required_service);
            if(service) {
                append_role(
                    gobj,
                    services_roles,
                    role,
                    dst_realm_id,
                    service
                );
            }
        }

        json_t *tree_roles = gobj_node_children(
            priv->gobj_treedb,
            "roles", // topic_name
            json_incref(role),    // 'id' and pkey2s fields are used to find the node
            "roles",
            json_pack("{s:b}", // filter to children tree
                "disabled", 0
            ),
            json_pack("{s:b, s:b, s:b}",
                "list_dict", 1,
                "with_metadata", 1,
                "recursive", 1
            ),
            gobj
        );
        json_decref(role);

        json_t *child;
        int idx3;
        json_array_foreach(tree_roles, idx3, child) {
            if(superuser && !*superuser && role_is_wildcard_service(gobj, child, dst_realm_id)) {
                *superuser = TRUE;
            }
            append_role(
                gobj,
                services_roles,
                child,
                dst_realm_id,
                dst_service
            );
            int idx4;
            json_array_foreach(required_services, idx4, required_service) {
                const char *service = json_string_value(required_service);
                if(service) {
                    append_role(
                        gobj,
                        services_roles,
                        child,
                        dst_realm_id,
                        service
                    );
                }
            }
        }
        json_decref(tree_roles);
    }
    json_decref(roles_refs);

    return services_roles;
}

/***************************************************************************
 *
 ***************************************************************************/
/***************************************************************************
 *  Is a grant of `permission` weighed when `authz` is asked? Its own, and
 *  `*`. The scope of another permission is checked against what IT
 *  declares, when it is the one asked: weighed here against the keys of
 *  the asked one, a good scope read as undeclared (an ERROR at every check
 *  of the other permissions of the role, up to 7.27.19).
 ***************************************************************************/
PRIVATE BOOL grant_is_asked(const char *permission, const char *authz)
{
    return strcmp(permission, "*")==0 || !authz || strcmp(permission, authz)==0;
}

/***************************************************************************
 *  The parameter `key` of the permission asked (an item of the `items` of
 *  its SDATAAUTHZ), or NULL when it does not declare it. Only those keys
 *  does the service build itself; a scope on any other could be answered
 *  by the client.
 ***************************************************************************/
PRIVATE json_t *scope_key_declared(json_t *declared, const char *key)
{
    size_t idx; json_t *jn_param;
    json_array_foreach(declared, idx, jn_param) {
        const char *id = json_string_value(json_object_get(jn_param, "id"));
        if(id && strcmp(id, key)==0) {
            return jn_param;
        }
    }
    return NULL;
}

/***************************************************************************
 *  Is a declared parameter a VALUE a scope can name? A string, a number
 *  or a boolean is. A json, a dict or a list is not: the one such key
 *  declared is the `kw` of the global authzs (__execute_command__,
 *  __inject_event__, __subscribe_event__, the stats ones), which is the
 *  request as the client sends it -- for a command, read BEFORE its
 *  parameters, so not what the command executes.
 ***************************************************************************/
PRIVATE BOOL scope_key_is_a_value(json_t *jn_param)
{
    const char *type = json_string_value(json_object_get(jn_param, "type"));
    if(!type) {
        return FALSE;
    }
    return strcmp(type, "string")==0 || strcmp(type, "integer")==0 ||
        strcmp(type, "real")==0 || strcmp(type, "boolean")==0;
}

/***************************************************************************
 *  Is a json of the type that the permission declares for the key? A real
 *  takes an integer too.
 ***************************************************************************/
PRIVATE BOOL is_of_declared_type(json_t *value, json_t *jn_param)
{
    const char *type = json_string_value(json_object_get(jn_param, "type"));
    if(!type) {
        return FALSE;
    }
    if(strcmp(type, "string")==0) {
        return json_is_string(value);
    }
    if(strcmp(type, "integer")==0) {
        return json_is_integer(value);
    }
    if(strcmp(type, "real")==0) {
        return json_is_number(value);
    }
    if(strcmp(type, "boolean")==0) {
        return json_is_boolean(value);
    }
    return FALSE;
}

/***************************************************************************
 *  Can the value that a scope gives to a key be equal to the one of a
 *  check? One of the declared type can, and a list of them. A null, a
 *  dict, an empty list, or the integer 1 for a key that is a string is
 *  equal to nothing: a deny on it would never apply.
 ***************************************************************************/
PRIVATE BOOL scope_value_is_a_value(json_t *allowed, json_t *jn_param)
{
    if(!json_is_array(allowed)) {
        return is_of_declared_type(allowed, jn_param);
    }
    if(json_array_size(allowed)==0) {
        return FALSE;
    }
    size_t idx; json_t *one;
    json_array_foreach(allowed, idx, one) {
        if(!is_of_declared_type(one, jn_param)) {
            return FALSE;
        }
    }
    return TRUE;
}

/***************************************************************************
 *  As json, but the integer 1 and the real 1.0 of a real key are the same
 ***************************************************************************/
PRIVATE BOOL scope_value_equal(json_t *one, json_t *value)
{
    if(json_is_number(one) && json_is_number(value) && json_typeof(one) != json_typeof(value)) {
        return json_number_value(one) == json_number_value(value);
    }
    return json_equal(one, value)? TRUE : FALSE;
}

/***************************************************************************
 *  Does the kw of a check fall in the scope of a grant? `parameters` is
 *  the scope (see the header): an absent or empty one is no scope. A key
 *  and a value come from data: the kw is read with json_object_get(),
 *  never as a path.
 *  Both fail CLOSED: a grant needs every key of its scope in the kw, with
 *  a value of the scope; a DENY applies unless the kw carries a key of
 *  its scope with a value out of it -- a check that does not say the key,
 *  or says it with another type, is denied. A scope that is not a dict, or
 *  with a value that can be equal to none, grants nothing and denies all:
 *  every key is looked at, so the answer does not depend on their order.
 ***************************************************************************/
PRIVATE BOOL kw_in_scope(
    hgobj gobj,
    json_t *role,       // not owned
    json_t *parameters, // not owned
    json_t *kw,         // not owned
    json_t *declared,   // not owned, the `parameters` of the permission asked
    BOOL deny
)
{
    if(json_absent(parameters) || (json_is_object(parameters) && json_object_size(parameters)==0)) {
        return TRUE;
    }
    if(!json_is_object(parameters)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", deny?
                "parameters of a role is not a dict: its deny applies to all" :
                "parameters of a role is not a dict: its grant is left out",
            "role",         "%s", kw_get_str(gobj, role, "id", "", 0),
            NULL
        );
        return deny;
    }

    BOOL in_scope = TRUE;
    const char *key; json_t *allowed;
    json_object_foreach(parameters, key, allowed) {
        json_t *jn_declared = scope_key_declared(declared, key);
        if(!jn_declared) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", deny?
                    "a role scopes a permission on a key it does not declare: its deny applies to all" :
                    "a role scopes a permission on a key it does not declare: its grant is left out",
                "role",         "%s", kw_get_str(gobj, role, "id", "", 0),
                "key",          "%s", key,
                NULL
            );
            return deny;
        }
        if(!scope_key_is_a_value(jn_declared)) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", deny?
                    "a role scopes a permission on a key that is not a value (the request the client sends): its deny applies to all" :
                    "a role scopes a permission on a key that is not a value (the request the client sends): its grant is left out",
                "role",         "%s", kw_get_str(gobj, role, "id", "", 0),
                "key",          "%s", key,
                NULL
            );
            return deny;
        }
        if(!scope_value_is_a_value(allowed, jn_declared)) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", deny?
                    "a role scopes a permission with something that is not a value of the type of the key, or a list of them: its deny applies to all" :
                    "a role scopes a permission with something that is not a value of the type of the key, or a list of them: its grant is left out",
                "role",         "%s", kw_get_str(gobj, role, "id", "", 0),
                "key",          "%s", key,
                NULL
            );
            return deny;
        }
        json_t *value = json_is_object(kw)? json_object_get(kw, key) : NULL;
        if(json_absent(value) || !is_of_declared_type(value, jn_declared)) {
            if(!deny) {
                in_scope = FALSE;
            }
            continue;
        }
        if(json_is_array(allowed)) {
            BOOL found = FALSE;
            size_t i; json_t *one;
            json_array_foreach(allowed, i, one) {
                if(scope_value_equal(one, value)) {
                    found = TRUE;
                    break;
                }
            }
            if(!found) {
                in_scope = FALSE;
            }
        } else if(!scope_value_equal(allowed, value)) {
            in_scope = FALSE;
        }
    }
    return in_scope;
}

/***************************************************************************
 *  Does this entry of the `permissions` of a role deny? `deny` is optional:
 *  absent (or null) is false. The entries are a json that no schema checks,
 *  and one with a `deny` that is not a boolean (1, "true") was read as a
 *  grant of what its author denies: it denies, and it is said.
 ***************************************************************************/
PRIVATE BOOL entry_denies(
    hgobj gobj,
    json_t *role,           // not owned
    json_t *jn_permission   // not owned
)
{
    json_t *jn_deny = json_object_get(jn_permission, "deny");
    if(json_absent(jn_deny)) {
        return FALSE;
    }
    if(!json_is_boolean(jn_deny)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "`deny` of a permission of a role is not a boolean: the entry denies",
            "role",         "%s", kw_get_str(gobj, role, "id", "", 0),
            "permission",   "%s", kw_get_str(gobj, jn_permission, "permission", "", 0),
            NULL
        );
        return TRUE;
    }
    return json_is_true(jn_deny)? TRUE : FALSE;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *append_permission(
    hgobj gobj,
    json_t *services_roles, // not owned
    json_t *role,       // not owned
    const char *dst_realm_id,
    const char *dst_service,
    json_t *kw,         // not owned
    json_t *declared,   // not owned
    const char *authz,  // the permission asked: only its grants (and `*`) are weighed
    json_t *denied      // not owned: every permission a deny weighed here names, whatever is weighed after
)
{
    BOOL disabled = kw_get_bool(gobj, role, "disabled", 0, KW_REQUIRED|KW_WILD_NUMBER);
    if(!disabled) {
        const char *service = kw_get_str(gobj, role, "service", "", KW_REQUIRED);
        const char *realm_id = kw_get_str(gobj, role, "realm_id", "", KW_REQUIRED);
        if((strcmp(realm_id, dst_realm_id)==0 || strcmp(realm_id, "*")==0)) {
            if(strcmp(service, dst_service)==0 || strcmp(service, "*")==0
            ) {
                json_t *role_scope = json_object_get(role, "parameters");
                const char *permission = kw_get_str(gobj, role, "permission", "", KW_REQUIRED);
                BOOL deny = kw_get_bool(gobj, role, "deny", FALSE, KW_REQUIRED);
                if(!empty_string(permission) && grant_is_asked(permission, authz) &&
                        kw_in_scope(gobj, role, role_scope, kw, declared, deny)) {
                    json_object_set_new(
                        services_roles,
                        permission,
                        deny?json_false():json_true()
                    );
                    if(deny) {
                        json_object_set_new(denied, permission, json_true());
                    }
                }

                json_t *permissions = kw_get_list(gobj, role, "permissions", 0, KW_REQUIRED);
                int idx; json_t *jn_permission;
                json_array_foreach(permissions, idx, jn_permission) {
                    permission = kw_get_str(gobj, jn_permission, "permission", "", KW_REQUIRED);
                    if(!grant_is_asked(permission, authz)) {
                        continue;
                    }
                    deny = entry_denies(gobj, role, jn_permission);
                    json_t *scope = json_is_object(jn_permission)?
                        json_object_get(jn_permission, "parameters") : NULL;
                    if(json_absent(scope)) {
                        scope = role_scope;
                    }
                    if(!kw_in_scope(gobj, role, scope, kw, declared, deny)) {
                        continue;
                    }
                    if(!empty_string(permission)) {
                        json_object_set_new(
                            services_roles,
                            permission,
                            deny?json_false():json_true()
                        );
                        if(deny) {
                            json_object_set_new(denied, permission, json_true());
                        }
                    }
                }
            }
        }
    }

    return services_roles;
}

/***************************************************************************
 *  The permissions the user holds in `dst_service`, and only there: a flat
 *  dict {permission: allow}. Up to 7.29.1 it also weighed the roles of
 *  every service named in the `required_services` of the kw -- the kw of
 *  the command, which the client writes -- so a child role granting `*` in
 *  service B answered for service A. `required_services` belongs to the
 *  identity card, read by get_user_roles() at login to say which services
 *  the channel reaches; a permission is never borrowed from another one.
 *  `denied` gets every permission a deny of those roles names (a deny in
 *  whose scope the kw falls): the flat dict forgets a deny when a grant
 *  of the same permission is weighed after it.
 ***************************************************************************/
PRIVATE json_t *get_user_permissions(
    hgobj gobj,
    const char *dst_realm_id,
    const char *dst_service,
    const char *username,
    json_t *kw, // not owned
    json_t *declared, // not owned, the `parameters` of the permission asked
    const char *authz, // the permission asked
    json_t *denied // not owned, filled here
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *services_roles = json_object();

    json_t *user = gobj_get_node(
        priv->gobj_treedb,
        "users", // topic_name
        json_pack("{s:s}",
            "id", username
        ),
        NULL,
        gobj
    );
    if(!user) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "User not found",
            "username",     "%s", username,
            NULL
        );
        return services_roles;
    }
    JSON_DECREF(user)

    json_t *roles_refs = gobj_node_parents(
        priv->gobj_treedb,
        "users", // topic_name
        json_pack("{s:s}",
            "id", username
        ),
        "roles", // link
        json_pack("{s:b, s:b}",
            "list_dict", 1,
            "with_metadata", 1
        ),
        gobj
    );
    if(!roles_refs) {
        return services_roles;
    }

    int idx; json_t *role_ref;
    json_array_foreach(roles_refs, idx, role_ref) {
        json_t *role = gobj_get_node(
            priv->gobj_treedb,
            "roles", // topic_name
            json_incref(role_ref),
            json_pack("{s:b, s:b}",
                "list_dict", 1,
                "with_metadata", 1
            ),
            gobj
        );
        if(kw_get_bool(gobj, role, "disabled", 0, KW_REQUIRED|KW_WILD_NUMBER)) {
            json_decref(role);
            continue;
        }

        append_permission(
            gobj,
            services_roles,
            role,
            dst_realm_id,
            dst_service,
            kw,
            declared,
            authz,
            denied
        );

        json_t *tree_roles = gobj_node_children(
            priv->gobj_treedb,
            "roles", // topic_name
            json_incref(role),    // 'id' and pkey2s fields are used to find the node
            "roles",
            json_pack("{s:b}", // filter to children tree
                "disabled", 0
            ),
            json_pack("{s:b, s:b, s:b}",
                "list_dict", 1,
                "with_metadata", 1,
                "recursive", 1
            ),
            gobj
        );
        json_decref(role);

        json_t *child;
        int idx3;
        json_array_foreach(tree_roles, idx3, child) {
            append_permission(
                gobj,
                services_roles,
                child,
                dst_realm_id,
                dst_service,
                kw,
                declared,
                authz,
                denied
            );
        }
        json_decref(tree_roles);
    }
    json_decref(roles_refs);

    return services_roles;
}

/***************************************************************************
 *  The permissions of a yuno with local access only (no users treedb: no
 *  store directory, or a store that does not open with on_critical_error
 *  0), where nobody's roles can be asked. The local user `yuneta` -- the
 *  one the login lets in from 127.0.0.* -- has every permission, and so
 *  has the yuno asking itself (an internal call: no `__username__` nor
 *  `__md_iev__` in kw, and a src with no user of its own); anybody else
 *  has none, said in ONE warning. The user is the kw's `__username__`,
 *  else the src's, as with the store. Up to
 *  7.30.20 the question went to the treedb that was not there: every one
 *  was refused with an ERROR with a stack, the agent's own open-treedb at
 *  start up too, and the agent exited.
 ***************************************************************************/
PRIVATE BOOL local_access_authz_checker(
    hgobj gobj,
    hgobj gobj_to_check,
    const char *authz,
    json_t *kw, // owned
    hgobj src
)
{
    json_t *jn_authz_desc = gobj_authz(gobj_to_check, authz);
    if(!jn_authz_desc) {
        // Error already logged
        KW_DECREF(kw)
        return FALSE;
    }
    JSON_DECREF(jn_authz_desc)

    const char *username = kw_get_str(gobj, kw, "__username__", "", 0);
    if(empty_string(username) && gobj_has_attr(src, "__username__")) {
        username = gobj_read_str_attr(src, "__username__");
    }
    if(!username) {
        username = "";
    }
    BOOL internal = (empty_string(username) && !kw_has_key(kw, "__md_iev__"))? TRUE : FALSE;

    BOOL allow = (internal || strcmp(username, "yuneta")==0)? TRUE : FALSE;
    if(!allow) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_AUTH,
            "msg",          "%s", "Authz only to local access: only yuneta has permissions",
            "username",     "%s", username,
            "service",      "%s", gobj_short_name(gobj_to_check),
            "authz",        "%s", authz,
            NULL
        );
    }

    KW_DECREF(kw)
    return allow;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int add_user_login(
    hgobj gobj,
    const char *username,
    json_t *jwt_payload, // not owned
    const char *peername
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->master) {
        /*
         *  Crea user en users_accesses
         */
        json_t *accesso = json_pack("{s:s, s:s, s:I, s:s}",
            "id", username,
            "ev", "login",
            "tm", (json_int_t)time_in_seconds(),
            "ip", peername
        );
        if(jwt_payload) {
            json_object_set(accesso, "jwt_payload", jwt_payload);
        }

        save_user_access(gobj, accesso);
    }

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int add_user_logout(hgobj gobj, const char *username)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->master) {
        /*
         *  Crea user en users_accesses
         */
        json_t *access = json_pack("{s:s, s:s, s:I}",
            "id", username,
            "ev", "logout",
            "tm", (json_int_t)time_in_seconds()
        );

        save_user_access(gobj, access);
    }

    return 0;
}

/***************************************************************************
 *  A record of the login history (users_accesses), best-effort. With the
 *  default on_critical_error (2) a write the store refuses has already
 *  exited the yuno. Without the exit bit (the agent: its users and keys
 *  are in memory, its logins must not depend on a disk) the login goes on,
 *  and it is said ONCE, on the transition: one ERROR when the store
 *  refuses a record, one INFO when it saves one again. In between, a
 *  record is tried only after a wait doubling from ACCESS_RETRY_FIRST_MS
 *  up to ACCESS_RETRY_MAX_MS, and the others are counted, not written: each
 *  refused write is a CRITICAL of timeranger2 and an ERROR of the treedb.
 ***************************************************************************/
PRIVATE void save_user_access(hgobj gobj, json_t *access)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->access_retry_ms > 0 && !test_msectimer(priv->t_access_retry)) {
        priv->accesses_not_saved++;
        JSON_DECREF(access)
        return;     // said once, when the store refused one
    }

    json_t *node = gobj_update_node(
        priv->gobj_treedb,
        "users_accesses",
        access, // owned
        json_pack("{s:b}",
            "create", 1
        ),
        gobj
    );
    if(!node) {
        priv->accesses_not_saved++;
        if(priv->access_retry_ms == 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "Login history cannot be saved: logins go on without it, tried again from 1 s up to each 60 s",
                "path",         "%s", gobj_read_str_attr(gobj, "tranger_path"),
                NULL
            );
            priv->access_retry_ms = ACCESS_RETRY_FIRST_MS;
        } else {
            priv->access_retry_ms *= 2;
            if(priv->access_retry_ms > ACCESS_RETRY_MAX_MS) {
                priv->access_retry_ms = ACCESS_RETRY_MAX_MS;
            }
        }
        priv->t_access_retry = start_msectimer(priv->access_retry_ms);
        return;
    }
    JSON_DECREF(node)

    if(priv->access_retry_ms > 0) {
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Login history saved again",
            "not_saved",    "%ld", (long)(priv->accesses_not_saved),
            "path",         "%s", gobj_read_str_attr(gobj, "tranger_path"),
            NULL
        );
        priv->access_retry_ms = 0;
        priv->accesses_not_saved = 0;
    }
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  Identity_card off from
 ***************************************************************************/
PRIVATE int ac_on_close(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(gobj_is_shutdowning()) {
        KW_DECREF(kw)
        return 0;
    }

    const char *peername;
    if(gobj_has_bottom_attr(src, "peername")) {
        peername = gobj_read_str_attr(src, "peername");
    } else {
        peername = kw_get_str(gobj, kw, "peername", "", 0);
    }

    /*--------------------------------------------*
     *  Add logout user
     *--------------------------------------------*/
    if(priv->gobj_treedb) { // Si han pasado a pause es 0
        const char *session_id = gobj_read_str_attr(src, "__session_id__");
        if(empty_string(session_id)) {
            gobj_log_error(gobj, 0,
                "function",         "%s", __FUNCTION__,
                "msgset",           "%s", MSGSET_PARAMETER,
                "msg",              "%s", "__session_id__ not found",
                "src",              "%s", gobj_full_name(src),
                NULL
            );
        }
        const char *username = gobj_read_str_attr(src, "__username__");

        json_t *user = gobj_get_node(
            priv->gobj_treedb,
            "users",
            json_pack("{s:s}", "id", username),
            json_pack("{s:b}",
                "with_metadata", 1
            ),
            gobj
        );
        if(!user) {
            /*
             *  The user was deleted with this session open, here
             *  (delete-user) or by the master of this replica, which dropped
             *  it: the channel closes later. Its `__sessions` went with it.
             */
            add_user_logout(gobj, username);
            gobj_publish_event(
                gobj,
                EV_AUTHZ_USER_LOGOUT,
                json_pack("{s:s}", "username", username)
            );
            gobj_log_info(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_AUTH,
                "msg",          "%s", "Logout of a deleted user",
                "username",     "%s", username,
                "session_id",   "%s", session_id,
                "peername",     "%s", peername,
                NULL
            );
        } else {
            json_t *sessions = kw_get_dict(gobj, user, "__sessions", 0, KW_REQUIRED);
            /*  Remove the session: its id (the uuid of its login) is a KEY,
             *  as it was written (json_object_set), not a path.  */
            json_t *session = json_object_get(sessions, session_id);
            if(json_is_object(session)) {
                /*
                 *  Only its own: the entry of another channel stays, or
                 *  nothing that walks the sessions would reach that one
                 */
                hgobj channel_gobj = (hgobj)(uintptr_t)kw_get_int(
                    gobj, session, "channel_gobj", 0, 0
                );
                if(channel_gobj == src) {
                    json_incref(session);
                    json_object_del(sessions, session_id);
                } else {
                    gobj_log_error(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_INTERNAL,
                        "msg",          "%s", "The session of a closed channel is another channel's, not removed",
                        "username",     "%s", username,
                        "session_id",   "%s", session_id,
                        "src",          "%s", gobj_full_name(src),
                        NULL
                    );
                    session = NULL;
                }
            } else {
                session = NULL;
            }

            add_user_logout(gobj, username);

            /*
             *  No session when it was dropped before its channel closed
             *  (max_sessions, logout-user): the key is left out (`o*`).
             */
            gobj_publish_event(
                gobj,
                EV_AUTHZ_USER_LOGOUT,
                json_pack("{s:s, s:O, s:o*}",
                    "username", username,
                    "user", user,
                    "session", session
                )
            );

            json_decref(gobj_update_node(
                priv->gobj_treedb,
                "users",
                user,
                json_pack("{s:b, s:b}",
                    "volatil", 1,
                    "with_metadata", 1
                ),
                src
            ));

            gobj_log_info(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_AUTH,
                "msg",          "%s", "Logout",
                "username",     "%s", username,
                "session_id",   "%s", session_id,
                "peername",     "%s", peername,
                NULL
            );
        }
    }

    gobj_unsubscribe_event(src, EV_ON_CLOSE, 0, gobj);

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  A `role` given to create/update-user names a role that can be linked:
 *  `roles^<role id>^users`, and the role exists.
 ***************************************************************************/
PRIVATE BOOL role_ref_is_linkable(hgobj gobj, const char *role_ref)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char topic_name[NAME_MAX];
    char role_id[NAME_MAX];
    char hook_name[NAME_MAX];
    if(!decode_parent_ref(
            role_ref,
            topic_name, sizeof(topic_name),
            role_id, sizeof(role_id),
            hook_name, sizeof(hook_name)
        ) || strcmp(topic_name, "roles")!=0 || strcmp(hook_name, "users")!=0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Bad role ref, expected roles^ROLE^users",
            "role",         "%s", role_ref,
            NULL
        );
        return FALSE;
    }

    json_t *role = priv->gobj_treedb?
        gobj_get_node(priv->gobj_treedb, "roles",
            json_pack("{s:s}", "id", role_id), 0, gobj) : NULL;
    if(!role) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Role does not exist",
            "role",         "%s", role_ref,
            NULL
        );
        return FALSE;
    }
    JSON_DECREF(role)
    return TRUE;
}

/***************************************************************************
 *  Create or update a user
 ***************************************************************************/
PRIVATE int ac_create_user(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    const char *username = kw_get_str(gobj, kw, "username", "", KW_REQUIRED);
    const char *role = kw_get_str(gobj, kw, "role", "", 0);
    BOOL disabled = kw_get_bool(gobj, kw, "disabled", 0, 0);
    /*  Only write "disabled" when the caller supplied it, or the user is new.
     *  On an update that omits the param, forcing disabled=false would
     *  silently re-enable a disabled account (update-user path). */
    BOOL disabled_given = kw_has_key(kw, "disabled");
    json_t *credentials = kw_get_dict_value(gobj, kw, "credentials", 0, 0);
    json_t *properties = kw_get_dict_value(gobj, kw, "properties", 0, 0);

    if(!users_store_written_here(gobj, "create or update a user", username)) {
        KW_DECREF(kw)
        return -1;
    }

    /*
     *  A role that cannot be linked is refused before anything is written.
     *  The treedb refused the link on its own and the user was saved all
     *  the same, so the command answered "User updated" for a role the user
     *  did not get (up to 7.24.1).
     */
    if(!empty_string(role) && !role_ref_is_linkable(gobj, role)) {
        // Error already logged
        KW_DECREF(kw)
        return -1;
    }

    time_t t;
    time(&t);

    json_t *user = gobj_get_node(
        priv->gobj_treedb,
        "users",
        json_pack("{s:s}",
            "id", username
        ),
        0,
        gobj
    );
    BOOL new_user = user?FALSE:TRUE;    // node found => NOT new (was inverted)
    JSON_DECREF(user)

    int ret = 0;
    if(empty_string(role)) {
        json_t *record = json_pack("{s:s}",
            "id", username
        );

        if(new_user || disabled_given) {
            json_object_set_new(record, "disabled", json_boolean(disabled));
        }
        if(new_user) {
            json_object_set_new(record, "time", json_integer((json_int_t)t));
        }
        if(credentials) {
            json_object_set(record, "credentials", credentials);
        }
        if(properties) {
            json_object_set(record, "properties", properties);
        }

        json_t *updated = gobj_update_node(
            priv->gobj_treedb,
            "users",
            record,
            json_pack("{s:b, s:b}",
                "create", 1,
                "autolink", 0
            ),
            src
        );
        if(!updated) {
            ret = -1;   // Error already logged by treedb
        }
        JSON_DECREF(updated)
    } else {
        json_t *record = json_pack("{s:s, s:s}",
            "id", username,
            "roles", role
        );

        if(new_user || disabled_given) {
            json_object_set_new(record, "disabled", json_boolean(disabled));
        }
        if(new_user) {
            json_object_set_new(record, "time", json_integer((json_int_t)t));
        }
        if(credentials) {
            json_object_set(record, "credentials", credentials);
        }
        if(properties) {
            json_object_set(record, "properties", properties);
        }

        json_t *updated = gobj_update_node(
            priv->gobj_treedb,
            "users",
            record,
            json_pack("{s:b, s:b}",
                "create", 1,
                "autolink", 1
            ),
            src
        );
        if(!updated) {
            ret = -1;   // Error already logged by treedb
        }
        JSON_DECREF(updated)
    }

    KW_DECREF(kw)
    return ret;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_reject_user(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    const char *username = kw_get_str(gobj, kw, "username", "", KW_REQUIRED);

    json_t *user = gobj_get_node(
        priv->gobj_treedb,
        "users",
        json_pack("{s:s}", "id", username),
        json_pack("{s:b}",
            "with_metadata", 1
        ),
        gobj
    );
    if(!user) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "User not found",
            "username",     "%s", username,
            NULL
        );
        KW_DECREF(kw)
        return -1;
    }

    /*
     *  FAIL CLOSED. The sessions are the ones of the node read ABOVE, and
     *  they are dropped whatever happens to the write of `disabled`: it used
     *  to replace `user` with the return of that write, so a refused write
     *  (a replica, a failed append) left `user` NULL, no session was read,
     *  and the rejected user stayed connected (up to 7.25.3).
     */
    int ret = 0;
    if(kw_has_key(kw, "disabled")) {
        BOOL disabled = kw_get_bool(gobj, kw, "disabled", 0, 0);
        if(!users_store_written_here(gobj, "write 'disabled' of a rejected user", username)) {
            ret = -1;   // Error already logged, the sessions are dropped all the same
        } else {
            json_t *updated = gobj_update_node(
                priv->gobj_treedb,
                "users",
                json_pack("{s:s, s:b}", "id", username, "disabled", disabled),
                0,
                src
            );
            if(!updated) {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_TREEDB,
                    "msg",          "%s", "cannot write 'disabled' of the rejected user, its sessions are dropped anyway",
                    "username",     "%s", username,
                    NULL
                );
                ret = -1;
            }
            JSON_DECREF(updated)
        }
    }

    /*-----------------*
     *  Get sessions
     *-----------------*/
    json_t *sessions = kw_get_dict(gobj, user, "__sessions", 0, KW_REQUIRED);
    if(!sessions) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "__sessions NULL",
            "username",     "%s", username,
            NULL
        );
    }
    /*
     *  A channel can close inside its EV_DROP, and its logout deletes its
     *  entry: the keys are a copy
     */
    json_t *keys = json_array();
    const char *k; json_t *session;
    json_object_foreach(sessions, k, session) {
        json_array_append_new(keys, json_string(k));
    }

    int dropped = 0;
    size_t idx; json_t *jn_key;
    json_array_foreach(keys, idx, jn_key) {
        const char *session_id = json_string_value(jn_key);
        session = json_object_get(sessions, session_id);
        if(!session) {
            continue;   // it closed with another one
        }
        /*-------------------------------*
         *  Drop sessions
         *-------------------------------*/
        hgobj prev_channel_gobj = (hgobj)(uintptr_t)kw_get_int(gobj, session, "channel_gobj", 0, KW_REQUIRED);
        gobj_send_event(prev_channel_gobj, EV_DROP, 0, gobj);
        json_object_del(sessions, session_id);
        dropped++;
    }
    JSON_DECREF(keys)

    /*
     *  `volatil` writes memory only (the sessions are not persistent), so it
     *  is done on a replica too
     */
    json_t *updated = gobj_update_node(
        priv->gobj_treedb,
        "users",
        user,
        json_pack("{s:b, s:b}",
            "volatil", 1,
            "with_metadata", 1
        ),
        src
    );
    if(!updated) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "cannot record the dropped sessions of the user (see the log)",
            "username",     "%s", username,
            NULL
        );
    }
    JSON_DECREF(updated)

    KW_DECREF(kw)
    return ret < 0? ret : dropped;
}

/***************************************************************************
 *  Only on a replica: a user changed. Disabled by the master, its sessions
 *  of here are dropped, as EV_REJECT_USER does.
 *
 *  Posted, not sent: a channel can close inside its EV_DROP, its logout
 *  writes `__sessions`, and that write comes here again with the sessions
 *  the reject in course has still to drop. A user not disabled, or with no
 *  session, is left alone: the login and the logout come here too.
 ***************************************************************************/
PRIVATE int ac_user_updated(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    json_t *node = kw_get_dict(gobj, kw, "node", 0, KW_REQUIRED);

    if(!kw_get_bool(gobj, node, "disabled", 0, 0)) {
        KW_DECREF(kw)
        return 0;
    }

    /*
     *  The node of an event has no `__sessions`: a view without metadata
     */
    const char *username = kw_get_str(gobj, node, "id", "", KW_REQUIRED);
    json_t *user = gobj_get_node(
        priv->gobj_treedb,
        "users",
        json_pack("{s:s}", "id", username),
        json_pack("{s:b}",
            "with_metadata", 1
        ),
        gobj
    );
    if(json_object_size(json_object_get(user, "__sessions")) > 0) {
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_AUTH,
            "msg",          "%s", "User disabled by the master of the authz db, its sessions are dropped",
            "username",     "%s", username,
            NULL
        );
        gobj_post_event(gobj, EV_REJECT_USER, json_pack("{s:s}", "username", username), gobj);
    }

    JSON_DECREF(user)
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Only on a replica: a user deleted by the master. Its node went with its
 *  `__sessions`: its channels are the ones this gobj waits the close of.
 ***************************************************************************/
PRIVATE int ac_user_deleted(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    const char *username = kw_get_str(gobj, kw, "node`id", "", KW_REQUIRED);
    int dropped = 0;

    json_t *dl_subs = gobj_find_subscribings(gobj, EV_ON_CLOSE, 0, 0);
    int idx; json_t *subs;
    json_array_foreach(dl_subs, idx, subs) {
        hgobj channel_gobj = (hgobj)(uintptr_t)kw_get_int(gobj, subs, "publisher", 0, KW_REQUIRED);
        if(strcmp(gobj_read_str_attr(channel_gobj, "__username__"), username)==0) {
            gobj_send_event(channel_gobj, EV_DROP, 0, gobj);
            dropped++;
        }
    }
    JSON_DECREF(dl_subs)

    if(dropped) {
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_AUTH,
            "msg",          "%s", "User deleted by the master of the authz db, its sessions are dropped",
            "username",     "%s", username,
            "dropped",      "%d", dropped,
            NULL
        );
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Only on a replica: a record of the master is not read (the file of keys
 *  lacks its version, the record is damaged, a read that fails), so what is
 *  in memory is not what the master has. Up to 7.45.0 the replica went on
 *  with it: a user disabled in the master kept its sessions and its roles.
 *
 *  The store is loaded again, as at the start: a user whose last record is
 *  not read is not there, and a store that its keys do not read whole, or
 *  with a role that is not read, is local access only (and is tried again
 *  later), or the end of the yuno (on_critical_error). The sessions are in
 *  the nodes of the users: they are dropped first.
 ***************************************************************************/
PRIVATE int ac_reopen_store(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->reopen_posted = FALSE;
    if(!priv->gobj_treedb || gobj_is_shutdowning()) {
        KW_DECREF(kw)
        return 0;
    }

    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_AUTH,
        "msg",          "%s", "A change of the master of the authz db cannot be read: its sessions are dropped and the db is loaded again",
        "topic_name",   "%s", kw_get_str(gobj, kw, "topic_name", "", KW_REQUIRED),
        "key",          "%s", kw_get_str(gobj, kw, "key", "", KW_REQUIRED),
        NULL
    );

    json_t *dl_subs = gobj_find_subscribings(gobj, EV_ON_CLOSE, 0, 0);
    int idx; json_t *subs;
    json_array_foreach(dl_subs, idx, subs) {
        hgobj channel_gobj = (hgobj)(uintptr_t)kw_get_int(gobj, subs, "publisher", 0, KW_REQUIRED);
        gobj_send_event(channel_gobj, EV_DROP, 0, gobj);
    }
    JSON_DECREF(dl_subs)

    close_store(gobj);
    open_store(gobj);
    if(gobj_is_running(gobj)) {
        start_store(gobj);
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Only on a replica: its store is closed (open_store_later())
 ***************************************************************************/
PRIVATE int ac_open_store_again(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->gobj_treedb && !gobj_is_shutdowning()) {
        open_store(gobj);
        start_store(gobj);
        if(priv->gobj_treedb) {
            priv->reopen_wait_ms = 0;
            gobj_log_info(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_AUTH,
                "msg",          "%s", "The authz db is open again: the users of the master can log in",
                "path",         "%s", gobj_read_str_attr(gobj, "tranger_path"),
                NULL
            );
        }
    }

    KW_DECREF(kw)
    return 0;
}




                    /***************************
                     *  IdP account provisioning
                     ***************************/




/***************************************************************************
 *  Local method has_role — does this role id exist in treedb_authzs?
 *
 *  The roles belong to this plane, and an IdP provisioner has to be able to
 *  refuse an unknown one BEFORE it creates anything in the provider.  It is
 *  a local method and not a public C function because a gclass exposes
 *  itself through attributes, commands, events, local methods and stats,
 *  and nothing else.
 *
 *  Returns {"found": true|false, "may_link": true|false}.  Not-yet-open
 *  treedb answers false: the authz service is autoplay and can be asked
 *  before mt_play.  `may_link`: whether the caller may link that role to a
 *  user -- the `update` of treedb_authzs that create-user asks for a role.
 *  Asked for the peer named by `__username__` in the kw (the provisioner
 *  copies it from its own command); without one the call is internal and
 *  may. Up to 7.25.21 register-idp-user checked only that the role existed,
 *  so a holder of register-idp-user gave any role, root included, to an
 *  email of their own. `user` in the kw is who gets the role: the roles it
 *  has here already are asked too, because the role replaces them.
 ***************************************************************************/
PRIVATE json_t *lmt_has_role(hgobj gobj, const char *lmethod, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *role = kw_get_str(gobj, kw, "role", "", 0);
    BOOL found = FALSE;
    BOOL may_link = TRUE;
    const char *username = kw_get_str(gobj, kw, "__username__", NULL, 0);
    if(!empty_string(username)) {
        /*
         *  The user is not known here (the provider creates it), so a
         *  permission scoped to some users does not link
         */
        may_link = (priv->gobj_treedb &&
            user_may_in_treedb(gobj, "update", "users", NULL, kw, src) &&
            user_may_in_treedb(gobj, "update", "roles", role, kw, src) &&
            user_may_replace_roles(gobj, kw_get_str(gobj, kw, "user", "", 0), role, kw, src)
        )? TRUE : FALSE;
    }

    if(!priv->gobj_treedb) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SERVICE,
            "msg",          "%s", "Treedb authzs not open, cannot check role",
            "role",         "%s", role,
            NULL
        );
    } else if(!empty_string(role)) {
        json_t *r = gobj_get_node(priv->gobj_treedb, "roles",
            json_pack("{s:s}", "id", role), 0, gobj);
        found = r? TRUE : FALSE;
        JSON_DECREF(r)
    }

    KW_DECREF(kw)
    return json_pack("{s:b, s:b}", "found", found? 1 : 0, "may_link", may_link? 1 : 0);
}

/***************************************************************************
 *  Why a login token comes from a client that this yuno does not accept, or
 *  NULL when it does. The client is the azp, the one the token was issued
 *  to; the aud is who it is for, and an access token of Keycloak does not
 *  name there the client that asked for it. A wrong type of the attribute
 *  refuses every token (mt_start() says it): up to 7.44.5 it was a list, the
 *  read of the config left it empty, and an empty one is any client.
 ***************************************************************************/
PRIVATE const char *login_token_client_refusal(
    hgobj gobj,
    json_t *jwt_payload     // not owned
)
{
    json_t *accepted = gobj_read_json_attr(gobj, "accepted_clients");
    const char *only_one = json_string_value(accepted);
    if(json_absent(accepted) ||
        (json_is_array(accepted) && json_array_size(accepted) == 0) ||
        (json_is_string(accepted) && empty_string(only_one))
    ) {
        return NULL;
    }
    if(!json_is_array(accepted) && !only_one) {
        return "The accepted clients are not well configured here";
    }

    const char *azp = json_string_value(json_object_get(jwt_payload, "azp"));
    if(empty_string(azp)) {
        return "The token does not say its client (azp)";
    }
    if(only_one && strcmp(only_one, azp)==0) {
        return NULL;
    }
    size_t idx; json_t *jn_client;
    json_array_foreach(accepted, idx, jn_client) {
        if(json_is_string(jn_client) && strcmp(json_string_value(jn_client), azp)==0) {
            return NULL;
        }
    }
    return "The token is of a client not accepted here";
}

/***************************************************************************
 *  Why a login token is too old to open a session, or NULL when it is not.
 *  max_token_age is Yuneta's own limit, whatever the IdP lets the token
 *  live: its age is now - iat (the wall clock, as the iat), and a token
 *  with no iat has no age to check, so it is refused. A user of
 *  token_age_exempt_users is not checked: its token cannot be renewed.
 ***************************************************************************/
PRIVATE const char *login_token_age_refusal(
    hgobj gobj,
    json_t *jwt_payload,    // not owned
    const char *username,
    json_int_t *token_age   // out: 0 when not known
)
{
    *token_age = 0;
    json_int_t max_age = (json_int_t)gobj_read_integer_attr(gobj, "max_token_age");
    if(max_age <= 0) {
        return NULL;
    }

    json_t *exempt = gobj_read_json_attr(gobj, "token_age_exempt_users");
    size_t idx; json_t *jn_user;
    json_array_foreach(exempt, idx, jn_user) {
        if(json_is_string(jn_user) && strcmp(json_string_value(jn_user), username)==0) {
            return NULL;
        }
    }

    json_t *jn_iat = json_object_get(jwt_payload, "iat");
    json_int_t iat = json_is_integer(jn_iat)? json_integer_value(jn_iat) : 0;
    if(iat <= 0) {
        return "The token has no iat";
    }
    *token_age = (json_int_t)time_in_seconds() - iat;
    if(*token_age > max_age) {
        return "The token is too old";
    }
    return NULL;
}

/***************************************************************************
 *  Is `audience` the `aud` of a payload (a string, or a list holding it)?
 ***************************************************************************/
PRIVATE BOOL payload_has_audience(json_t *jwt_payload, const char *audience)
{
    json_t *jn_aud = json_object_get(jwt_payload, "aud");
    if(json_is_string(jn_aud)) {
        return strcmp(json_string_value(jn_aud), audience)==0? TRUE : FALSE;
    }
    if(json_is_array(jn_aud)) {
        size_t idx; json_t *jn_item;
        json_array_foreach(jn_aud, idx, jn_item) {
            if(json_is_string(jn_item) && strcmp(json_string_value(jn_item), audience)==0) {
                return TRUE;
            }
        }
    }
    return FALSE;
}

/***************************************************************************
 *  Local method `verify_jwt`: who is the operator a token names?
 *  kw (owned) {"jwt": "<token>", "audience": "<this node>"}.
 *  Returns {"result": 0, "username": "<email>"}, or {"result": -1,
 *  "comment": "<why>"}: the caller says the refusal (it knows who sent the
 *  token); nothing here writes the token anywhere.
 *
 *  With an `audience`, the token is an OPERATOR ASSERTION: signed by a key
 *  of `assertion_jwks` (the kid is its issuer), valid now (give or take
 *  `assertion_time_leeway`), with `aud` the audience, an `iat` and an `exp`
 *  no more than `max_assertion_lifetime` apart, and the operator in `sub`:
 *  the user the signer authenticated, an email or a local user (`yuneta`)
 *  alike -- the signer is trusted to say who, as it was when it said it in
 *  `__username__`; what the signature adds is that nobody else can. A controlcenter signs one for
 *  each command it forwards to an agent (C_IEVENT_CLI `verify_operator`),
 *  so a token taken from one node is good on no other, and only while it
 *  lives: until its `exp` (the controlcenter gives it a minute), plus the
 *  `assertion_time_leeway` of this yuno -- a day on the agents, whose clock
 *  may have no NTP.
 *  The keys of a login (`jwks`) are not asked, nor are these at a login.
 *
 *  Without one, it is a token of an issuer of `jwks`, of a verified email
 *  (the checks of a jwt in mt_authenticate(), without what is of a login:
 *  the session, its count, EV_AUTHZ_USER_LOGIN).
 *
 *  Either way a user of this yuno that is disabled is refused, as at a
 *  login. A user it does not hold is an identity all the same: what it may
 *  do is the business of its roles, asked later.
 ***************************************************************************/
PRIVATE json_t *lmt_verify_jwt(hgobj gobj, const char *lmethod, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *jwt = kw_get_str(gobj, kw, "jwt", "", 0);
    const char *audience = kw_get_str(gobj, kw, "audience", "", 0);
    if(empty_string(jwt)) {
        KW_DECREF(kw)
        return json_pack("{s:i, s:s}", "result", -1, "comment", "No token");
    }

    json_t *jwt_payload = NULL;
    const char *status = NULL;
    if(!verify_token(
            gobj,
            empty_string(audience)? priv->jn_validations : priv->jn_assertion_validations,
            jwt,
            &jwt_payload,
            &status)) {
        json_t *jn_resp = json_pack("{s:i, s:s}",
            "result", -1,
            "comment", status? status : "Invalid token"
        );
        JSON_DECREF(jwt_payload)
        KW_DECREF(kw)
        return jn_resp;
    }

    const char *username = "";
    const char *refusal = NULL;
    if(!empty_string(audience)) {
        json_int_t iat = kw_get_int(gobj, jwt_payload, "iat", 0, 0);
        json_int_t exp = kw_get_int(gobj, jwt_payload, "exp", 0, 0);
        json_int_t max_lifetime = gobj_read_integer_attr(gobj, "max_assertion_lifetime");
        username = kw_get_str(gobj, jwt_payload, "sub", "", 0);
        if(!payload_has_audience(jwt_payload, audience)) {
            refusal = "The assertion is for another node";
        } else if(iat <= 0 || exp <= 0) {
            refusal = "The assertion has no iat or exp";
        } else if(exp - iat > max_lifetime) {
            refusal = "The assertion lives too long";
        } else if(empty_string(username)) {
            refusal = "The assertion names no operator (sub)";
        }
    } else {
        username = kw_get_str(gobj, jwt_payload, "email", "", 0);
        if(!kw_get_bool(gobj, jwt_payload, "email_verified", FALSE, 0)) {
            refusal = "Email not verified";
        } else if(empty_string(username)) {
            refusal = "The token has no email";
        } else if(!strchr(username, '@')) {
            refusal = "Username must be an email address";
        } else {
            refusal = login_token_client_refusal(gobj, jwt_payload);
            if(!refusal) {
                json_int_t token_age = 0;
                refusal = login_token_age_refusal(gobj, jwt_payload, username, &token_age);
            }
        }
    }

    if(!refusal) {
        if(priv->gobj_treedb) {
            json_t *user = gobj_get_node(
                priv->gobj_treedb,
                "users",
                json_pack("{s:s}", "id", username),
                0,
                gobj
            );
            if(user && kw_get_bool(gobj, user, "disabled", 0, 0)) {
                refusal = "User disabled";
            }
            JSON_DECREF(user)
        }
    }

    json_t *jn_resp;
    if(refusal) {
        jn_resp = json_pack("{s:i, s:s}", "result", -1, "comment", refusal);
    } else {
        jn_resp = json_pack("{s:i, s:s}", "result", 0, "username", username);
    }
    JSON_DECREF(jwt_payload)
    KW_DECREF(kw)
    return jn_resp;
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  An IdP provisioner created an account: record it in this plane.
 *
 *  This used to be written from inside the Keycloak pipeline, when that
 *  pipeline lived in this gclass.  It is now a reaction to an event, so
 *  every plane provisions itself and no provider has to know what a
 *  treedb_authzs user looks like.
 *
 *  The publisher reads the return: 0 means the user is recorded, and a
 *  negative return surfaces to the caller as a non-fatal warning.
 ***************************************************************************/
PRIVATE int ac_idp_user_created(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *username = kw_get_str(gobj, kw, "username", "", 0);
    const char *role = kw_get_str(gobj, kw, "role", "", 0);

    if(empty_string(username)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "EV_IDP_USER_CREATED without username",
            NULL
        );
        KW_DECREF(kw)
        return -1;
    }
    if(!users_store_written_here(gobj, "record an IdP user", username)) {
        KW_DECREF(kw)
        return -1;
    }

    /*  A caller that names no role gets the configured default, if any.
     *  An unknown default is not silently ignored: it would create users
     *  with no permission for ever and nobody would see why. */
    if(empty_string(role)) {
        const char *default_role = gobj_read_str_attr(gobj, "default_role");
        json_t *known = empty_string(default_role) || !priv->gobj_treedb? NULL :
            gobj_get_node(priv->gobj_treedb, "users",
                json_pack("{s:s}", "id", username), 0, gobj);
        BOOL has_record = known? TRUE : FALSE;  // it keeps its roles: a role replaces them
        JSON_DECREF(known)
        if(!empty_string(default_role) && !has_record) {
            json_t *r = priv->gobj_treedb?
                gobj_get_node(priv->gobj_treedb, "roles",
                    json_pack("{s:s}", "id", default_role), 0, gobj) : NULL;
            if(r) {
                role = default_role;
                JSON_DECREF(r)
            } else {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_PARAMETER,
                    "msg",          "%s", "default_role does not exist, user created without role",
                    "default_role", "%s", default_role,
                    "username",     "%s", username,
                    NULL
                );
            }
        }
    }

    /*  id=email, chosen role, NO local credentials — the IdP authenticates. */
    json_t *jn_add = json_pack("{s:s}", "username", username);  // no `disabled`: a user disabled here stays so
    if(!empty_string(role)) {
        json_object_set_new(jn_add, "role", json_sprintf("roles^%s^users", role));
    }
    gobj_send_event(gobj, EV_ADD_USER, jn_add, gobj);

    json_t *u = priv->gobj_treedb?
        gobj_get_node(priv->gobj_treedb, "users",
            json_pack("{s:s}", "id", username), 0, gobj) : NULL;
    BOOL created = u? TRUE : FALSE;
    JSON_DECREF(u)

    if(!created) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SERVICE,
            "msg",          "%s", "Cannot record the IdP user in treedb_authzs",
            "username",     "%s", username,
            NULL
        );
        KW_DECREF(kw)
        return -1;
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
    .mt_create  = mt_create,
    .mt_writing = mt_writing,
    .mt_destroy = mt_destroy,
    .mt_start   = mt_start,
    .mt_stop    = mt_stop,
    .mt_authenticate = mt_authenticate,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_AUTHZ);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/
GOBJ_DEFINE_EVENT(EV_ADD_USER);
GOBJ_DEFINE_EVENT(EV_REJECT_USER);
GOBJ_DEFINE_EVENT(EV_REOPEN_STORE);
GOBJ_DEFINE_EVENT(EV_AUTHZ_USER_LOGIN);
GOBJ_DEFINE_EVENT(EV_AUTHZ_USER_LOGOUT);
GOBJ_DEFINE_EVENT(EV_AUTHZ_USER_NEW);
GOBJ_DEFINE_EVENT(EV_IDP_USER_CREATED);

/*------------------------*
 *      Local methods
 *------------------------*/
PRIVATE LMETHOD lmt[] = {
    {"has_role",                lmt_has_role,           0},
    {"verify_jwt",              lmt_verify_jwt,         0},
    {0, 0, 0}
};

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
        {EV_ADD_USER,             ac_create_user,           0},
        {EV_REJECT_USER,          ac_reject_user,           0},
        {EV_IDP_USER_CREATED,     ac_idp_user_created,      0},
        {EV_ON_CLOSE,             ac_on_close,              0},
        {EV_TREEDB_NODE_UPDATED,  ac_user_updated,          0},
        {EV_TREEDB_NODE_DELETED,  ac_user_deleted,          0},
        {EV_REOPEN_STORE,         ac_reopen_store,          0},
        {EV_TIMEOUT,              ac_open_store_again,      0},
        {0,0,0}
    };
    states_t states[] = {
        {ST_IDLE,       st_idle},
        {0, 0}
    };

    /*
     *  The user events are for whoever wants them (the agent, the mqtt
     *  broker): a yuno whose services do not subscribe is not a bug, and
     *  every login would say so.
     */
    event_type_t event_types[] = { // HACK System gclass, not public events
        {EV_AUTHZ_USER_LOGIN,   EVF_OUTPUT_EVENT|EVF_NO_WARN_SUBS},
        {EV_AUTHZ_USER_LOGOUT,  EVF_OUTPUT_EVENT|EVF_NO_WARN_SUBS},
        {EV_AUTHZ_USER_NEW,     EVF_OUTPUT_EVENT|EVF_NO_WARN_SUBS},
        {EV_ADD_USER,           0},
        {EV_REJECT_USER,        0},
        {EV_IDP_USER_CREATED,   0},
        {EV_ON_CLOSE,           0},
        {EV_TREEDB_NODE_UPDATED, 0},
        {EV_TREEDB_NODE_DELETED, 0},
        {EV_REOPEN_STORE,       0},
        {EV_TIMEOUT,            0},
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
        lmt,
        attrs_table,
        sizeof(PRIVATE_DATA),
        authz_table,
        command_table,  // command_table,
        s_user_trace_level,  // s_user_trace_level
        0   // gclass_flag
    );
    if(!__gclass__) {
        // Error already logged
        return -1;
    }

    return 0;
}

/***************************************************************************
 *              Public access
 ***************************************************************************/
PUBLIC int register_c_authz(void)
{
    return create_gclass(C_AUTHZ);
}


/***************************************************************************
   Check user authz
 ***************************************************************************/
PUBLIC BOOL authz_checker(hgobj gobj_to_check, const char *authz, json_t *kw, hgobj src)
{
    hgobj gobj = gobj_find_service_by_gclass(C_AUTHZ, FALSE);
    if(!gobj) {
        /*
         *  HACK if this function is called is because the authz system is configured in setup.
         *  If the service is not found then deny all. A yuno with no C_AUTHZ is
         *  not a fault, and a peer gets here with any command that asks one.
         */
        const char *username = kw_get_str(gobj_to_check, kw, "__username__", "", 0);
        if(empty_string(username) && src && gobj_has_attr(src, "__username__")) {
            username = gobj_read_str_attr(src, "__username__");
        }
        gobj_log_warning(gobj_to_check, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_AUTH,
            "msg",          "%s", "No gclass authz found: this yuno has no C_AUTHZ, permission denied",
            "username",     "%s", username? username : "",
            "service",      "%s", gobj_short_name(gobj_to_check),
            "authz",        "%s", authz,
            NULL
        );
        KW_DECREF(kw)
        return FALSE;
    }

    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    if(!priv->gobj_treedb) {
        return local_access_authz_checker(gobj, gobj_to_check, authz, kw, src);
    }

    const char *__username__ = kw_get_str(gobj, kw, "__username__", 0, 0);
    if(empty_string(__username__)) {
        __username__ = gobj_read_str_attr(src, "__username__");
        if(empty_string(__username__)) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "__username__ not found in kw nor src",
                "src",          "%s", gobj_full_name(src),
                NULL
            );
            KW_DECREF(kw)
            return FALSE;
        }
    }

    /*
     *  Check if the authz exists in gobj_to_check
     */
    json_t *jn_authz_desc = gobj_authz(gobj_to_check, authz);
    if(!jn_authz_desc) {
        // Error already logged
        KW_DECREF(kw)
        return FALSE;
    }

    json_t *denied = json_object();
    json_t *user_authzs = get_user_permissions(
        gobj,
        gobj_yuno_realm_id(),       // dst_realm_id
        gobj_name(gobj_to_check),   // dst_service
        __username__,
        kw, // not owned
        json_object_get(jn_authz_desc, "parameters"),
        authz,
        denied
    );

    BOOL allow = FALSE;
    const char *authz_; json_t *jn_allow;
    json_object_foreach(user_authzs, authz_, jn_allow) {
        if(strcmp(authz_, "*")==0 || strcmp(authz_, authz)==0) {
            allow = json_boolean_value(jn_allow)?1:0;
            break;
        }
    }

    /*
     *  A deny the order above did not apply (see `deny_wins`)
     */
    if(allow && (json_object_get(denied, "*") || json_object_get(denied, authz))) {
        if(gobj_read_bool_attr(gobj, "deny_wins")) {
            allow = FALSE;
        } else if(priv->t_shadowed_deny == 0 || test_msectimer(priv->t_shadowed_deny)) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_AUTH,
                "msg",          "%s", "A deny of the user's roles is not applied: a grant weighed before or after it wins (see deny_wins)",
                "username",     "%s", __username__,
                "service",      "%s", gobj_short_name(gobj_to_check),
                "authz",        "%s", authz,
                "suppressed",   "%" JSON_INTEGER_FORMAT, priv->shadowed_denies,
                NULL
            );
            priv->shadowed_denies = 0;
            priv->t_shadowed_deny = start_msectimer(SHADOWED_DENY_LOG_MS);
        } else {
            priv->shadowed_denies++;
        }
    }

    if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
        gobj_trace_json(gobj, user_authzs, "user '%s', service: '%s', authz '%s', allow -> %s",
            __username__,
            gobj_short_name(gobj_to_check),
            authz,
            allow?"YES":"NO"
        );
    }

    JSON_DECREF(user_authzs)
    JSON_DECREF(denied)
    JSON_DECREF(jn_authz_desc)
    KW_DECREF(kw)
    return allow;
}

/***************************************************************************
   Authenticate user
   If we are here is because gobj_service has no authentication parser,
   then use this global parser

    Return json response
        {
            "result": 0,        // 0 successful authentication, -1 error
            "comment": "",
            "username": ""      // username authenticated
        }
***************************************************************************/
PUBLIC json_t *authentication_parser(hgobj gobj_service, json_t *kw, hgobj src)
{
    hgobj gobj = gobj_find_service_by_gclass(C_AUTHZ, TRUE);
    if(!gobj) {
        /*
         *  HACK if this function is called is because the authz system is configured in setup.
         *  If the service is not found, deny all.
         */
        json_t *jn_resp = json_pack("{s:i, s:s, s:s}",
            "result", -1,
            "username", kw_get_str(0, kw, "username", "", 0),
            "comment", "Authz gclass not found"
        );
        KW_DECREF(kw)
        return jn_resp;
    }

    return gobj_authenticate(gobj, kw, src);
}
