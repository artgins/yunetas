/***********************************************************************
 *          c_idp_keycloak.c
 *          IdpKeycloak GClass.
 *
 *          Manage accounts in a Keycloak identity provider.
 *
 *          WHY THIS IS NOT IN C_AUTHZ.  C_AUTHZ answers one question:
 *          does this user hold this permission, against treedb_authzs.
 *          Managing accounts in an external identity provider is another
 *          responsibility, with other credentials (a confidential admin
 *          client with manage-users), another transport (C_PROT_HTTP_CL
 *          over C_TASK with its own queue) and other failure modes (the
 *          IdP down, a 409, an expired token).  They shared a file by
 *          accident of how it was written, not by design.
 *
 *          ONE GCLASS PER IdP, COMMON VOCABULARY.  The commands are
 *          neutral (`list-idp-users`, not `list-kc-users`) and the
 *          service is instantiated as `idp`.  A second provider enters as
 *          a sibling gclass serving the same commands, chosen in
 *          configuration -- the ytls pattern with OpenSSL / mbedTLS.  No
 *          abstraction layer is invented against a single implementation.
 *
 *          THE SEAM IS AN EVENT.  On a created account this gclass
 *          publishes EV_IDP_USER_CREATED and each plane provisions
 *          itself: C_AUTHZ writes the authorization node, and any other
 *          subscriber writes what it owns.  The dependency points one
 *          way -- the provisioner knows there is an authz plane to
 *          notify, and the authz plane knows of no provider.
 *
 *          ONE REQUEST AT A TIME.  Every command becomes an IDP_PENDING
 *          in a single queue, and one volatile C_TASK at a time drives it
 *          through the one shared HTTP client.  The admin token is job 0
 *          and is skipped while the cached one is fresh.  What only reads
 *          (the token, a GET) goes again when a connection is cut before
 *          its answer; what changes something does not.  The queue is
 *          bounded: a caller beyond IDP_MAX_PENDING is refused, it is
 *          never made to wait without an answer.
 *
 *          THE ANSWER GOES TO THE CONNECTION THAT ASKED, OR TO NOBODY.
 *          It is sent later, to the channel named in the iev stack of the
 *          request. The channels of a gate are a pool: a client that
 *          leaves before the answer (a page reloaded) leaves its channel
 *          closed, and the next client to come takes it, name included.
 *          So the request keeps the number of the connection the channel
 *          held (C_CHANNEL's "connection"), and the answer is dropped,
 *          said with a WARNING, when the channel is closed or holds another
 *          connection. Up to 7.32.2 it went to the channel by name: to a
 *          closed one ("Event NOT DEFINED in state"), or to the client
 *          that took it after, with the accounts of the IdP.
 *
 *          The deploy-specific values are configured at run time with
 *          set-kc-config (persistent attrs), never in code or in
 *          committed configuration.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>
#include <limits.h>
#include <ctype.h>

#include <gobj.h>
#include <g_ev_kernel.h>
#include <g_st_kernel.h>
#include <helpers.h>
#include <command_parser.h>
#include "msg_ievent.h"
#include "c_prot_http_cl.h"
#include "c_task.h"
#include "c_tcp.h"
#include "c_authz.h"
#include "c_idp_keycloak.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define KC_TOKEN_SKEW_S         30      /* refresh the admin token this many seconds before expiry */
#define IDP_MAX_PENDING         32      /* refuse a request beyond this queue depth */
#define IDP_DEFAULT_PAGE        50      /* users per page when the caller gives no max */
#define IDP_MAX_PAGE            500     /* ceiling, so one call cannot pull a whole realm */

/*
 *  The times a request goes to Keycloak (see kc_request_sent_before()): what
 *  changes something once, what only reads (the admin token, a GET) up to
 *  this many, so an IdP that always cuts does not hold the queue for ever.
 */
#define KC_SENDS_ONCE           1
#define KC_SENDS_OF_A_READ      3

/*
 *  The operations.  Every command becomes one of these; the job list and
 *  the request are chosen from it.
 */
#define IDP_OP_CREATE   "create"
#define IDP_OP_LIST     "list"
#define IDP_OP_GET      "get"
#define IDP_OP_UPDATE   "update"
#define IDP_OP_DELETE   "delete"
#define IDP_OP_ACTIONS  "actions"

/***************************************************************************
 *              Structures
 ***************************************************************************/
/*
 *  One queued request waiting for its Keycloak round-trips.  The
 *  requester is re-resolved by name at answer time so a client that
 *  disconnected mid-flight is never dereferenced.
 *
 *  `params` carries whatever the operation needs, so a new operation adds
 *  a job list and a case, never a field to this struct.
 */
typedef struct _IDP_PENDING {
    DL_ITEM_FIELDS
    char    op[32];             /* IDP_OP_* */
    json_t *params;             /* operation parameters (owned) */
    char    user_id[128];       /* IdP user id: given by the caller, or read from a 201 */
    char    req_service[80];    /* input gate service of the requester */
    char    req_channel[80];    /* requester channel name */
    json_int_t req_connection;  /* its "connection" when it asked, 0: it had none */
    json_t *kw_request;         /* original request kw (owned, a kw: KW_DECREF), for answer metadata */
    json_t *result_data;        /* payload of the answer (owned), for the read operations */
    BOOL    authz_ok;           /* every plane recorded the created user */
    BOOL    answered;           /* answer already sent */
} IDP_PENDING;

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE json_t *kc_config_snapshot(hgobj gobj);
PRIVATE BOOL ensure_kc_client(hgobj gobj);
PRIVATE void process_next_kc(hgobj gobj);
PRIVATE void kc_answer(hgobj gobj, IDP_PENDING *p, int result,
    json_t *jn_comment, json_t *jn_data, const char *warning);
PRIVATE hgobj find_requester_channel(IDP_PENDING *p);
PRIVATE const char *why_requester_gone(hgobj requester, IDP_PENDING *p);
PRIVATE json_t *queue_request(hgobj gobj, const char *op, const char *user_id,
    json_t *params, json_t *kw, hgobj src);
PRIVATE void free_pending(IDP_PENDING *p);
PRIVATE BOOL kc_http_failed(hgobj gobj, IDP_PENDING *p, json_t *kw, int expected);
PRIVATE json_t *url_encode(const char *src);
PRIVATE int param_tribool(hgobj gobj, json_t *kw, const char *name);
PRIVATE json_t *param_array(hgobj gobj, json_t *kw, const char *name);
PRIVATE const char *param_user_id(hgobj gobj, json_t *kw);

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
PRIVATE json_t *cmd_help(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_authzs(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_set_kc_config(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_view_kc_config(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_register_idp_user(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_list_idp_users(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_get_idp_user(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_update_idp_user(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_delete_idp_user(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_send_idp_user_actions(hgobj gobj, const char *cmd, json_t *kw, hgobj src);

PRIVATE json_t *kc_get_token(hgobj gobj, const char *lmethod, json_t *kw, hgobj src_task);
PRIVATE json_t *kc_save_token(hgobj gobj, const char *lmethod, json_t *kw, hgobj src_task);
PRIVATE json_t *kc_create_user(hgobj gobj, const char *lmethod, json_t *kw, hgobj src_task);
PRIVATE json_t *kc_create_user_result(hgobj gobj, const char *lmethod, json_t *kw, hgobj src_task);
PRIVATE json_t *kc_send_email(hgobj gobj, const char *lmethod, json_t *kw, hgobj src_task);
PRIVATE json_t *kc_send_email_result(hgobj gobj, const char *lmethod, json_t *kw, hgobj src_task);
PRIVATE json_t *kc_request(hgobj gobj, const char *lmethod, json_t *kw, hgobj src_task);
PRIVATE json_t *kc_request_result(hgobj gobj, const char *lmethod, json_t *kw, hgobj src_task);

PRIVATE int ac_end_task(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src);
PRIVATE int ac_on_close(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src);
PRIVATE int ac_stopped(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src);

PRIVATE sdata_desc_t pm_help[] = {
/*-PM----type-----------name------------flag----default-----description---------- */
SDATAPM (DTP_STRING,    "cmd",          0,      0,          "command about you want help."),
SDATAPM (DTP_INTEGER,   "level",        0,      0,          "level=1: search in bottoms, level=2: search in all childs"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_authzs[] = {
/*-PM----type-----------name------------flag----default-----description---------- */
SDATAPM (DTP_STRING,    "authz",        0,      0,          "permission to search"),
SDATAPM (DTP_STRING,    "service",      0,      0,          "Service where to search the permission. If empty print all service's permissions"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_set_kc_config[] = {
/*-PM----type-----------name----------------------flag----default-description---------- */
SDATAPM (DTP_STRING,    "kc_base_url",            0,      0,      "Keycloak base URL, e.g. https://auth.example.com"),
SDATAPM (DTP_STRING,    "kc_realm",               0,      0,      "Keycloak realm"),
SDATAPM (DTP_STRING,    "kc_admin_client_id",     0,      0,      "Confidential admin client_id (client_credentials, manage-users)"),
SDATAPM (DTP_STRING,    "kc_admin_client_secret", SDF_SECRET, 0, "Admin client secret"),
SDATAPM (DTP_STRING,    "kc_redirect_uri",        0,      0,      "redirect_uri for the set-password invite email"),
SDATAPM (DTP_STRING,    "kc_email_client_id",     0,      0,      "client_id the invite email links to (the SPA client)"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_register_idp_user[] = {
/*-PM----type-----------name------------flag------------default-description---------- */
SDATAPM (DTP_STRING,    "email",        SDF_REQUIRED,   0,      "Email (used as username)"),
SDATAPM (DTP_STRING,    "firstName",    0,              "",     "First name"),
SDATAPM (DTP_STRING,    "lastName",     0,              "",     "Last name"),
SDATAPM (DTP_STRING,    "role",         0,              "",     "LEGACY: role id to link in treedb_authzs. Roles belong to the authorization plane; new callers leave it empty and the authz plane applies its default_role"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_list_idp_users[] = {
/*-PM----type-----------name------------flag----default-description---------- */
SDATAPM (DTP_STRING,    "search",       0,      "",     "Match against username, first/last name and email. Empty lists all"),
SDATAPM (DTP_INTEGER,   "first",        0,      "0",    "Index of the first result (paging)"),
SDATAPM (DTP_INTEGER,   "max",          0,      "0",    "Results per page (default 50, ceiling 500)"),
SDATAPM (DTP_JSON,      "brief",        0,      "1",    "1: the short representation (no attributes/credentials). 0: the full one"),
SDATA_END()
};

/*  No SDF_REQUIRED on `user_id`: through `ycommand command-yuno` a
 *  required parameter is forwarded without type coercion, so the handler
 *  validates it. And it is `user_id` and not `id` because `command-yuno`
 *  reserves `id` for the yuno filter. */
PRIVATE sdata_desc_t pm_idp_user[] = {
/*-PM----type-----------name------------flag----default-description---------- */
SDATAPM (DTP_STRING,    "user_id",      0,      "",     "IdP user id (the uuid Keycloak gives, not the email)"),
SDATAPM (DTP_STRING,    "id",           0,      "",     "Alias of user_id. Unusable through `command-yuno`, which reserves id"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_update_idp_user[] = {
/*-PM----type-------------name---------------flag--default-description---------- */
SDATAPM (DTP_STRING,    "user_id",          0,      "",     "IdP user id (the uuid Keycloak gives, not the email)"),
SDATAPM (DTP_STRING,    "id",               0,      "",     "Alias of user_id. Unusable through `command-yuno`, which reserves id"),
SDATAPM (DTP_STRING,    "firstName",        0,      0,      "First name. Absent leaves it unchanged"),
SDATAPM (DTP_STRING,    "lastName",         0,      0,      "Last name. Absent leaves it unchanged"),
SDATAPM (DTP_JSON,      "enabled",          0,      0,      "1/0. Absent leaves it unchanged. A disabled account cannot log in"),
SDATAPM (DTP_JSON,      "emailVerified",    0,      0,      "1/0. Absent leaves it unchanged"),
SDATAPM (DTP_JSON,      "requiredActions",  0,      0,      "JSON list, or one action. Absent leaves it unchanged; [] clears the pending actions"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_send_actions[] = {
/*-PM----type-----------name------------flag----default-description---------- */
SDATAPM (DTP_STRING,    "user_id",      0,      "",     "IdP user id (the uuid Keycloak gives, not the email)"),
SDATAPM (DTP_STRING,    "id",           0,      "",     "Alias of user_id. Unusable through `command-yuno`, which reserves id"),
SDATAPM (DTP_JSON,      "actions",      0,      0,      "JSON list, or one action. Default ['UPDATE_PASSWORD']. E.g. VERIFY_EMAIL"),
SDATA_END()
};

PRIVATE const char *a_help[] = {"h", "?", 0};

PRIVATE sdata_desc_t command_table[] = {
/*-CMD---type-----------name----------------alias---items---------------json_fn---------------description---------- */
SDATACM (DTP_SCHEMA,    "help",             a_help, pm_help,            cmd_help,             "Command's help"),
SDATACM (DTP_SCHEMA,    "authzs",           0,      pm_authzs,          cmd_authzs,           "Authorization's help"),

/*-CMD2--type-----------name-------------------flag---------alias-items----------------json_fn---------------------description--*/
SDATACM2(DTP_SCHEMA,    "set-kc-config",        SDF_AUTHZ_X, 0,   pm_set_kc_config,      cmd_set_kc_config,        "Configure & persist the Keycloak admin connection. Only the params you pass are updated."),
SDATACM2(DTP_SCHEMA,    "view-kc-config",       SDF_AUTHZ_X, 0,   0,                     cmd_view_kc_config,       "Show the persisted Keycloak admin config (secret masked)."),
SDATACM2(DTP_SCHEMA,    "register-idp-user",    SDF_AUTHZ_X, 0,   pm_register_idp_user,  cmd_register_idp_user,    "Create an account in the IdP; the user gets an email to set their password. Publishes EV_IDP_USER_CREATED so each plane records it."),
SDATACM2(DTP_SCHEMA,    "list-idp-users",       SDF_AUTHZ_X, 0,   pm_list_idp_users,     cmd_list_idp_users,       "List the accounts of the realm, with search and paging."),
SDATACM2(DTP_SCHEMA,    "get-idp-user",         SDF_AUTHZ_X, 0,   pm_idp_user,           cmd_get_idp_user,         "Read one account of the realm."),
SDATACM2(DTP_SCHEMA,    "update-idp-user",      SDF_AUTHZ_X, 0,   pm_update_idp_user,    cmd_update_idp_user,      "Change name, enabled, emailVerified or the pending actions of an account."),
SDATACM2(DTP_SCHEMA,    "delete-idp-user",      SDF_AUTHZ_X, 0,   pm_idp_user,           cmd_delete_idp_user,      "Delete an account from the IdP. The local authz record is NOT touched."),
SDATACM2(DTP_SCHEMA,    "send-idp-user-actions",SDF_AUTHZ_X, 0,   pm_send_actions,       cmd_send_idp_user_actions,"Email the user a link to run required actions (set the password, verify the email)."),
SDATA_END()
};

/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR---type---------name---------------------flag---------default--description---------- */
SDATA (DTP_STRING,  "kc_base_url",           SDF_PERSIST, "",   "Keycloak base URL for the admin REST API (set via set-kc-config)"),
SDATA (DTP_STRING,  "kc_realm",              SDF_PERSIST, "",   "Keycloak realm where the accounts live"),
SDATA (DTP_STRING,  "kc_admin_client_id",    SDF_PERSIST, "",   "Confidential admin client_id (client_credentials, role manage-users)"),
SDATA (DTP_STRING,  "kc_admin_client_secret",SDF_PERSIST|SDF_SECRET, "",   "Admin client secret (persisted; never in code or committed config)"),
SDATA (DTP_STRING,  "kc_redirect_uri",       SDF_PERSIST, "",   "redirect_uri for the set-password invite email"),
SDATA (DTP_STRING,  "kc_email_client_id",    SDF_PERSIST, "",   "client_id the invite email links to (the SPA client)"),
SDATA (DTP_JSON,    "kc_crypto",             SDF_RD,      "{\"ssl_use_system_ca\": true, \"ssl_verify_mode\": \"required\"}", "TLS crypto for KC outbound calls. Verifying-by-default against the system CA (public KC). For a private/self-signed KC CA, override with {\"ssl_trusted_certificate\":\"/path/ca.pem\"}. mbedTLS has no system store: set ssl_trusted_certificate there"),
SDATA (DTP_INTEGER, "kc_timeout_ms",         SDF_RD,      "30000","KC outbound round-trip watchdog (ms)"),
SDATA (DTP_POINTER, "user_data",             0,           0,    "user data"),
SDATA (DTP_POINTER, "user_data2",            0,           0,    "more user data"),
SDATA (DTP_POINTER, "subscriber",            0,           0,    "subscriber of output-events. Not a child gobj."),
SDATA_END()
};

/*---------------------------------------------*
 *      GClass trace levels
 *---------------------------------------------*/
enum {
    TRACE_MESSAGES  = 0x0001,
};
PRIVATE const trace_level_t s_user_trace_level[16] = {
{"messages",    "Trace the requests and answers of the IdP admin API"},
{0, 0},
};

/*---------------------------------------------*
 *      GClass authz levels
 *  The same two permissions the commands had in C_AUTHZ, so a role
 *  granting them keeps working after the move.
 *---------------------------------------------*/
PRIVATE sdata_desc_t authz_table[] = {
/*-AUTHZ-- type---------name----------------flag----alias---items---description--*/
SDATAAUTHZ (DTP_SCHEMA, "register-idp-user", 0,      0,      0,  "Permission to create an account in the IdP"),
SDATAAUTHZ (DTP_SCHEMA, "manage-idp-users",  0,      0,      0,  "Permission to list, read, change and delete accounts of the IdP"),
SDATAAUTHZ (DTP_SCHEMA, "configure-kc",      0,      0,      0,  "Permission to read/change the Keycloak admin config"),
SDATA_END()
};

/*---------------------------------------------*
 *              Private data
 *---------------------------------------------*/
typedef struct _PRIVATE_DATA {
    /*  One shared outbound HTTP client to Keycloak, serialized through
     *  dl_pending and driven by a volatile multi-job C_TASK. */
    hgobj       gobj_kc;                /* C_PROT_HTTP_CL to kc_base_url */
    char        kc_name[NAME_MAX];      /* base name for kc gobjs */
    char        kc_token[8192];         /* cached admin bearer token ("" = none) */
    uint64_t    kc_token_expiry;        /* msectimer: refresh when it fires (expiry - skew) */
    BOOL        kc_processing;          /* one KC round-trip task in flight */
    hgobj       gobj_kc_task;           /* current volatile C_TASK */
    dl_list_t   dl_pending;             /* queued IDP_PENDING requests */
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

    /*  The outbound HTTP client is created lazily by ensure_kc_client() on
     *  the first request, so it picks up the kc_base_url configured at run
     *  time (set-kc-config, persistent). */
    dl_init(&priv->dl_pending, gobj);
    snprintf(priv->kc_name, sizeof(priv->kc_name), "%s-kc", gobj_name(gobj));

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
}

/***************************************************************************
 *      Framework Method writing
 ***************************************************************************/

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*  Drain any never-answered request. */
    IDP_PENDING *p;
    while((p = dl_first(&priv->dl_pending))) {
        dl_delete(&priv->dl_pending, p, 0);
        free_pending(p);
    }
}

/***************************************************************************
 *      Framework Method start
 *
 *  Wire the authorization plane to EV_IDP_USER_CREATED.  It is done from
 *  here and not from C_AUTHZ so that no authz code has to know which
 *  provider exists: this gclass knows there is an authz plane to notify,
 *  and the authz plane knows of no provider.  Without an authz service
 *  the event simply has no subscriber, which is why it carries
 *  EVF_NO_WARN_SUBS.
 ***************************************************************************/
PRIVATE int mt_start(hgobj gobj)
{
    hgobj gobj_authz = gobj_find_service_by_gclass(C_AUTHZ, FALSE);
    if(gobj_authz) {
        gobj_subscribe_event(gobj, EV_IDP_USER_CREATED, NULL, gobj_authz);
    }

    return 0;
}

/***************************************************************************
 *      Framework Method stop
 ***************************************************************************/
PRIVATE int mt_stop(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*
     *  A stopped task is not destroyed by anyone else: the owner does it
     */
    if(priv->gobj_kc_task) {
        if(gobj_is_running(priv->gobj_kc_task)) {
            gobj_stop(priv->gobj_kc_task);
        }
        gobj_destroy(priv->gobj_kc_task);
        priv->gobj_kc_task = NULL;
    }
    priv->kc_processing = FALSE;
    if(priv->gobj_kc && gobj_is_running(priv->gobj_kc)) {
        gobj_stop(priv->gobj_kc);
    }

    return 0;
}




                    /***************************
                     *      Commands
                     ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_help(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    KW_INCREF(kw);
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
 *  cmd set-kc-config — write & persist the provided kc_* attrs.
 ***************************************************************************/
PRIVATE json_t *cmd_set_kc_config(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!gobj_user_has_authz(gobj, "configure-kc", kw_incref(kw), src)) {
        return msg_iev_build_response(gobj, -403,
            json_sprintf("No permission to 'configure-kc'"),
            0, json_pack("{s:s}", "error_code", "no_permission"), kw);
    }

    static const char *cfg_keys[] = {
        "kc_base_url", "kc_realm", "kc_admin_client_id",
        "kc_admin_client_secret", "kc_redirect_uri", "kc_email_client_id", 0
    };
    json_t *jn_save = json_array();
    for(int i = 0; cfg_keys[i]; i++) {
        const char *v = kw_get_str(gobj, kw, cfg_keys[i], 0, 0);
        if(v) {
            gobj_write_str_attr(gobj, cfg_keys[i], v);
            json_array_append_new(jn_save, json_string(cfg_keys[i]));
        }
    }
    if(json_array_size(jn_save) == 0) {
        JSON_DECREF(jn_save)
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: No kc_* parameter provided", gobj_yuno_role_plus_name()),
            0, 0, kw);
    }
    BOOL saved = gobj_save_persistent_attrs(gobj, jn_save) == 0;    // jn_save owned

    /*  Drop the cached client + token so the new endpoint/credentials take
     *  effect on the next request (skip if a round-trip is live).
     *  Stop before destroy: the client can be running (it holds the socket to
     *  the IdP), and destroying it running logs "Destroying a RUNNING gobj". */
    if(priv->gobj_kc && !priv->kc_processing) {
        if(gobj_is_running(priv->gobj_kc)) {
            gobj_stop(priv->gobj_kc);
        }
        gobj_destroy(priv->gobj_kc);
        priv->gobj_kc = 0;
    }
    priv->kc_token[0] = 0;
    priv->kc_token_expiry = 0;

    if(!saved) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: Keycloak admin config in use, and NOT saved (see the log): the next start does not have it",
                gobj_yuno_role_plus_name()), 0,
            kc_config_snapshot(gobj), kw);
    }
    return msg_iev_build_response(gobj, 0,
        json_sprintf("%s: Keycloak admin config saved", gobj_yuno_role_plus_name()), 0,
        kc_config_snapshot(gobj), kw);
}

/***************************************************************************
 *  cmd view-kc-config — show the persisted config (secret masked).
 ***************************************************************************/
PRIVATE json_t *cmd_view_kc_config(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    if(!gobj_user_has_authz(gobj, "configure-kc", kw_incref(kw), src)) {
        return msg_iev_build_response(gobj, -403,
            json_sprintf("No permission to 'configure-kc'"),
            0, json_pack("{s:s}", "error_code", "no_permission"), kw);
    }
    return msg_iev_build_response(gobj, 0, 0, 0, kc_config_snapshot(gobj), kw);
}

/***************************************************************************
 *  cmd register-idp-user — create the account and let every plane record
 *  it (deferred async answer).
 *
 *  The legacy `role` is validated by asking the authorization plane, which
 *  owns the roles: keeping the check here means an unknown role is refused
 *  BEFORE anything is created in the IdP, the same as before the split.
 ***************************************************************************/
PRIVATE json_t *cmd_register_idp_user(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    if(!gobj_user_has_authz(gobj, "register-idp-user", kw_incref(kw), src)) {
        return msg_iev_build_response(gobj, -403,
            json_sprintf("No permission to 'register-idp-user'"),
            0, json_pack("{s:s}", "error_code", "no_permission"), kw);
    }

    const char *email = kw_get_str(gobj, kw, "email", "", 0);
    if(empty_string(email) || !strchr(email, '@')) {
        return msg_iev_build_response(gobj, -1, json_sprintf("Invalid email"),
            0, json_pack("{s:s}", "error_code", "invalid_email"), kw);
    }
    const char *role = kw_get_str(gobj, kw, "role", "", 0);
    if(!empty_string(role)) {
        /*
         *  The authz plane says whether the role exists, and whether the
         *  caller may link it to a user (the peer, by its __username__)
         */
        hgobj gobj_authz = gobj_find_service_by_gclass(C_AUTHZ, FALSE);
        json_t *kw_role = json_pack("{s:s, s:s}", "role", role, "user", email);
        const char *username = kw_get_str(gobj, kw, "__username__", NULL, 0);
        if(!empty_string(username)) {
            json_object_set_new(kw_role, "__username__", json_string(username));
        }
        json_t *jn_answer = gobj_authz?
            gobj_local_method(gobj_authz, "has_role", kw_role, gobj) : NULL;
        if(!gobj_authz) {
            JSON_DECREF(kw_role)
        }
        BOOL ok = jn_answer? kw_get_bool(gobj, jn_answer, "found", 0, 0) : FALSE;
        BOOL may_link = jn_answer? kw_get_bool(gobj, jn_answer, "may_link", 0, 0) : FALSE;
        JSON_DECREF(jn_answer)
        if(!ok) {
            return msg_iev_build_response(gobj, -1,
                json_sprintf("Unknown role: %s", role),
                0, json_pack("{s:s}", "error_code", "unknown_role"), kw);
        }
        if(!may_link) {
            return msg_iev_build_response(gobj, -403,
                json_sprintf("%s: no permission to 'update' in service 'treedb_authzs': a role is linked",
                    gobj_yuno_role_plus_name()
                ),
                0, json_pack("{s:s}", "error_code", "no_permission"), kw);
        }
    }

    json_t *params = json_pack("{s:s, s:s, s:s, s:s}",
        "email",      email,
        "first_name", kw_get_str(gobj, kw, "firstName", "", 0),
        "last_name",  kw_get_str(gobj, kw, "lastName", "", 0),
        "role",       role
    );
    return queue_request(gobj, IDP_OP_CREATE, "", params, kw, src);
}

/***************************************************************************
 *  cmd list-idp-users — one page of the realm accounts.
 ***************************************************************************/
PRIVATE json_t *cmd_list_idp_users(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    if(!gobj_user_has_authz(gobj, "manage-idp-users", kw_incref(kw), src)) {
        return msg_iev_build_response(gobj, -403,
            json_sprintf("No permission to 'manage-idp-users'"),
            0, json_pack("{s:s}", "error_code", "no_permission"), kw);
    }

    /*  Paging is bounded on purpose: the realm is shared with every other
     *  product, so one call must not be able to pull all of it. */
    json_int_t first = kw_get_int(gobj, kw, "first", 0, KW_WILD_NUMBER);
    json_int_t max   = kw_get_int(gobj, kw, "max", 0, KW_WILD_NUMBER);
    if(first < 0) {
        first = 0;
    }
    if(max <= 0) {
        max = IDP_DEFAULT_PAGE;
    }
    if(max > IDP_MAX_PAGE) {
        max = IDP_MAX_PAGE;
    }
    int brief = param_tribool(gobj, kw, "brief");

    json_t *params = json_pack("{s:s, s:I, s:I, s:b}",
        "search", kw_get_str(gobj, kw, "search", "", 0),
        "first",  (json_int_t)first,
        "max",    (json_int_t)max,
        "brief",  (brief != 0)? 1 : 0   /* absent (-1) means brief */
    );
    return queue_request(gobj, IDP_OP_LIST, "", params, kw, src);
}

/***************************************************************************
 *  cmd get-idp-user — one account.
 ***************************************************************************/
PRIVATE json_t *cmd_get_idp_user(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    if(!gobj_user_has_authz(gobj, "manage-idp-users", kw_incref(kw), src)) {
        return msg_iev_build_response(gobj, -403,
            json_sprintf("No permission to 'manage-idp-users'"),
            0, json_pack("{s:s}", "error_code", "no_permission"), kw);
    }

    const char *user_id = param_user_id(gobj, kw);
    if(empty_string(user_id)) {
        return msg_iev_build_response(gobj, -1, json_sprintf("What user_id?"),
            0, json_pack("{s:s}", "error_code", "invalid_user_id"), kw);
    }
    return queue_request(gobj, IDP_OP_GET, user_id, json_object(), kw, src);
}

/***************************************************************************
 *  cmd update-idp-user — change what an operator can change.
 *
 *  Only the fields the caller passed travel, so an absent field leaves the
 *  account as it is.  Booleans arrive as a JSON boolean from a SPA and as
 *  a string through `command-yuno`, which coerces nothing; param_tribool()
 *  reads both and tells "absent" from "false".
 ***************************************************************************/
PRIVATE json_t *cmd_update_idp_user(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    if(!gobj_user_has_authz(gobj, "manage-idp-users", kw_incref(kw), src)) {
        return msg_iev_build_response(gobj, -403,
            json_sprintf("No permission to 'manage-idp-users'"),
            0, json_pack("{s:s}", "error_code", "no_permission"), kw);
    }

    const char *user_id = param_user_id(gobj, kw);
    if(empty_string(user_id)) {
        return msg_iev_build_response(gobj, -1, json_sprintf("What user_id?"),
            0, json_pack("{s:s}", "error_code", "invalid_user_id"), kw);
    }

    json_t *body = json_object();
    const char *first_name = kw_get_str(gobj, kw, "firstName", 0, 0);
    if(first_name) {
        json_object_set_new(body, "firstName", json_string(first_name));
    }
    const char *last_name = kw_get_str(gobj, kw, "lastName", 0, 0);
    if(last_name) {
        json_object_set_new(body, "lastName", json_string(last_name));
    }
    int enabled = param_tribool(gobj, kw, "enabled");
    if(enabled >= 0) {
        json_object_set_new(body, "enabled", json_boolean(enabled));
    }
    int email_verified = param_tribool(gobj, kw, "emailVerified");
    if(email_verified >= 0) {
        json_object_set_new(body, "emailVerified", json_boolean(email_verified));
    }
    json_t *required = param_array(gobj, kw, "requiredActions");
    if(required) {
        json_object_set_new(body, "requiredActions", required);
    }

    if(json_object_size(body) == 0) {
        JSON_DECREF(body)
        return msg_iev_build_response(gobj, -1,
            json_sprintf("Nothing to update"),
            0, json_pack("{s:s}", "error_code", "nothing_to_update"), kw);
    }

    return queue_request(gobj, IDP_OP_UPDATE, user_id,
        json_pack("{s:o}", "body", body), kw, src);
}

/***************************************************************************
 *  cmd delete-idp-user — remove the account from the IdP.
 *
 *  The local authz record is NOT touched: the two planes are deleted on
 *  purpose one by one, so nobody loses an authorization record to a
 *  cascade they did not ask for.  Use `delete-user` of the authz service
 *  for the other half.
 ***************************************************************************/
PRIVATE json_t *cmd_delete_idp_user(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    if(!gobj_user_has_authz(gobj, "manage-idp-users", kw_incref(kw), src)) {
        return msg_iev_build_response(gobj, -403,
            json_sprintf("No permission to 'manage-idp-users'"),
            0, json_pack("{s:s}", "error_code", "no_permission"), kw);
    }

    const char *user_id = param_user_id(gobj, kw);
    if(empty_string(user_id)) {
        return msg_iev_build_response(gobj, -1, json_sprintf("What user_id?"),
            0, json_pack("{s:s}", "error_code", "invalid_user_id"), kw);
    }
    return queue_request(gobj, IDP_OP_DELETE, user_id, json_object(), kw, src);
}

/***************************************************************************
 *  cmd send-idp-user-actions — email the user a link to run the actions.
 ***************************************************************************/
PRIVATE json_t *cmd_send_idp_user_actions(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    if(!gobj_user_has_authz(gobj, "manage-idp-users", kw_incref(kw), src)) {
        return msg_iev_build_response(gobj, -403,
            json_sprintf("No permission to 'manage-idp-users'"),
            0, json_pack("{s:s}", "error_code", "no_permission"), kw);
    }

    const char *user_id = param_user_id(gobj, kw);
    if(empty_string(user_id)) {
        return msg_iev_build_response(gobj, -1, json_sprintf("What user_id?"),
            0, json_pack("{s:s}", "error_code", "invalid_user_id"), kw);
    }

    json_t *actions = param_array(gobj, kw, "actions");
    if(!actions) {
        actions = json_pack("[s]", "UPDATE_PASSWORD");
    }
    return queue_request(gobj, IDP_OP_ACTIONS, user_id,
        json_pack("{s:o}", "actions", actions), kw, src);
}




                    /***************************
                     *      Local Methods
                     ***************************/




/***************************************************************************
 *  Free one pending and everything it owns.
 ***************************************************************************/
PRIVATE void free_pending(IDP_PENDING *p)
{
    JSON_DECREF(p->params)
    KW_DECREF(p->kw_request)
    JSON_DECREF(p->result_data)
    GBMEM_FREE(p)
}

/***************************************************************************
 *  Percent-encode one query value, whole: a json string, owned, or NULL
 *  (no memory, logged).
 *
 *  The search text is typed by an operator: a space in it breaks the
 *  request line, and an `&` adds a query parameter of its own.  The
 *  framework has no encoder yet, so this one is local and minimal —
 *  everything that is not unreserved (RFC 3986) is escaped.
 ***************************************************************************/
PRIVATE json_t *url_encode(const char *src)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t len = strlen(src? src : "");
    char *bf = gbmem_malloc(len*3 + 1);
    if(!bf) {
        return NULL;    // Error already logged
    }

    size_t j = 0;
    for(size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)src[i];
        if(isalnum(c) || c=='-' || c=='_' || c=='.' || c=='~') {
            bf[j++] = (char)c;
        } else {
            bf[j++] = '%';
            bf[j++] = hex[(c >> 4) & 0xF];
            bf[j++] = hex[c & 0xF];
        }
    }
    bf[j] = 0;
    json_t *jn = json_string(bf);
    GBMEM_FREE(bf)
    return jn;
}

/***************************************************************************
 *  The `user_id` of a command, with `id` as the alias.
 *
 *  `command-yuno` reserves `id` for the yuno filter, so a caller that goes
 *  through it can only use `user_id`; the alias is for a direct caller.
 *
 *  It is VALIDATED, and not only read: this value is written into the path
 *  of the admin API.  A space breaks the request line, and a `/` or a `..`
 *  walks to another admin endpoint of the realm -- the caller already
 *  holds manage-idp-users, but that permission is over accounts, not over
 *  the whole admin API.  A Keycloak id is a uuid, so the unreserved set of
 *  RFC 3986 is all it ever needs.  Returns "" when it is not usable, and
 *  the command then answers invalid_user_id.
 ***************************************************************************/
PRIVATE const char *param_user_id(hgobj gobj, json_t *kw)
{
    const char *user_id = kw_get_str(gobj, kw, "user_id", "", 0);
    if(empty_string(user_id)) {
        user_id = kw_get_str(gobj, kw, "id", "", 0);
    }
    if(empty_string(user_id)) {
        return "";
    }
    if(strlen(user_id) >= 128) {
        return "";
    }
    for(const char *pc = user_id; *pc; pc++) {
        unsigned char c = (unsigned char)*pc;
        if(!isalnum(c) && c!='-' && c!='_' && c!='.' && c!='~') {
            return "";
        }
    }
    if(strcmp(user_id, ".") == 0 || strcmp(user_id, "..") == 0) {
        return "";
    }
    return user_id;
}

/***************************************************************************
 *  A parameter that is true, false, or absent.
 *
 *  Returns 1, 0 or -1.  A SPA sends a JSON boolean and `command-yuno`
 *  sends a string, because it forwards parameters without coercing them;
 *  both have to work, and "absent" must not read as "false".
 ***************************************************************************/
PRIVATE int param_tribool(hgobj gobj, json_t *kw, const char *name)
{
    json_t *v = kw_get_dict_value(gobj, kw, name, NULL, 0);
    if(json_absent(v)) {
        return -1;
    }
    if(json_is_boolean(v)) {
        return json_is_true(v)? 1 : 0;
    }
    if(json_is_integer(v)) {
        return json_integer_value(v)? 1 : 0;
    }
    if(json_is_string(v)) {
        const char *s = json_string_value(v);
        if(empty_string(s)) {
            return -1;
        }
        return (strcasecmp(s, "1")==0 ||
                strcasecmp(s, "true")==0 ||
                strcasecmp(s, "yes")==0)? 1 : 0;
    }
    return -1;
}

/***************************************************************************
 *  A list parameter, returned owned, or NULL when absent.
 *
 *  Accepts a real JSON list, a JSON list written as a string (that is what
 *  `command-yuno` forwards), and a bare word, which becomes a one-element
 *  list so `actions=VERIFY_EMAIL` works from the command line.
 ***************************************************************************/
PRIVATE json_t *param_array(hgobj gobj, json_t *kw, const char *name)
{
    json_t *v = kw_get_dict_value(gobj, kw, name, NULL, 0);
    if(json_absent(v)) {
        return NULL;
    }
    if(json_is_array(v)) {
        return json_incref(v);
    }
    if(json_is_string(v)) {
        const char *s = json_string_value(v);
        if(empty_string(s)) {
            return NULL;
        }
        json_t *jn = anystring2json(s, strlen(s), FALSE);
        if(jn && json_is_array(jn)) {
            return jn;
        }
        JSON_DECREF(jn)
        return json_pack("[s]", s);
    }
    return NULL;
}

/***************************************************************************
 *  Queue one request and kick the pipeline.  `params` is owned.
 *
 *  Returns 0, which means "answered later": every command of this gclass
 *  is asynchronous, and kc_answer() delivers the answer.  A full queue is
 *  refused right here instead of making the caller wait with no answer.
 ***************************************************************************/
PRIVATE json_t *queue_request(hgobj gobj, const char *op, const char *user_id,
    json_t *params, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if((int)dl_size(&priv->dl_pending) >= IDP_MAX_PENDING) {
        JSON_DECREF(params)
        return msg_iev_build_response(gobj, -1,
            json_sprintf("Server busy, retry in a moment"),
            0, json_pack("{s:s}", "error_code", "kc_busy"), kw);
    }

    IDP_PENDING *p = GBMEM_MALLOC(sizeof(IDP_PENDING));
    if(!p) {
        JSON_DECREF(params)
        return msg_iev_build_response(gobj, -1, json_sprintf("Out of memory"),
            0, json_pack("{s:s}", "error_code", "kc_unavailable"), kw);
    }
    memset(p, 0, sizeof(*p));
    snprintf(p->op, sizeof(p->op), "%s", op);
    snprintf(p->user_id, sizeof(p->user_id), "%s", user_id? user_id : "");
    p->params = params;

    json_t *iev_stack = msg_iev_get_stack(gobj, kw, IEVENT_STACK_ID, FALSE);
    snprintf(p->req_service, sizeof(p->req_service), "%s",
        iev_stack? kw_get_str(gobj, iev_stack, "input_service", "", 0) : "");
    snprintf(p->req_channel, sizeof(p->req_channel), "%s",
        iev_stack? kw_get_str(gobj, iev_stack, "input_channel", "", 0) : "");
    hgobj requester = find_requester_channel(p);
    if(requester && gobj_has_attr(requester, "connection")) {
        p->req_connection = gobj_read_integer_attr(requester, "connection");
    }

    /*
     *  The request is kept as the kw it is, with the reference this
     *  function owns: free_pending() gives it back with KW_DECREF. Up to
     *  7.33.0 it was kept with json_incref() and the caller's reference
     *  given back here with KW_DECREF, which also gives back the gbuffer
     *  of a kw that carries one: the request kept then named a freed one.
     */
    p->kw_request = kw;
    dl_add(&priv->dl_pending, p);
    process_next_kc(gobj);

    return 0;  /* async — answered later by kc_answer */
}

/***************************************************************************
 *  Lazily create the shared outbound HTTP client to Keycloak, reading the
 *  runtime-configured kc_base_url.  FALSE if KC is not configured yet.
 ***************************************************************************/
PRIVATE BOOL ensure_kc_client(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->gobj_kc) {
        return TRUE;
    }
    const char *kc_base_url = gobj_read_str_attr(gobj, "kc_base_url");
    if(empty_string(kc_base_url)) {
        return FALSE;
    }
    json_t *jn_crypto = gobj_read_json_attr(gobj, "kc_crypto");
    priv->gobj_kc = gobj_create(
        priv->kc_name, C_PROT_HTTP_CL,
        json_pack("{s:s}", "url", kc_base_url), gobj);

    /*
     *  C_PROT_HTTP_CL is a CHILD gclass: it subscribes its parent to every
     *  event it publishes. This parent wants none of them. The audience is
     *  the C_TASK, which subscribes to gobj_results by itself. Left
     *  subscribed in C_AUTHZ, the close of this outbound socket entered its
     *  ac_on_close and logged out a user that does not exist, while the
     *  answers of Keycloak were lost in "Event NOT DEFINED in state".
     *  Same treatment as the IdP client of C_AUTH_BFF, which keeps the
     *  close: the one of the stop when idle (ac_end_task) comes after the
     *  task has ended and left, and it has no other audience.
     */
    gobj_unsubscribe_event(priv->gobj_kc, NULL, NULL, gobj);
    gobj_subscribe_event(priv->gobj_kc, EV_ON_CLOSE, NULL, gobj);

    gobj_set_manual_start(priv->gobj_kc, TRUE);
    gobj_set_bottom_gobj(
        priv->gobj_kc,
        gobj_create_pure_child(
            priv->kc_name, C_TCP,
            json_pack("{s:s, s:O, s:i}",
                "url", kc_base_url, "crypto", jn_crypto,
                "timeout_between_connections", 100),
            priv->gobj_kc));
    return TRUE;
}

/***************************************************************************
 *  Snapshot of the Keycloak admin config with the secret masked.
 ***************************************************************************/
PRIVATE json_t *kc_config_snapshot(hgobj gobj)
{
    const char *secret = gobj_read_str_attr(gobj, "kc_admin_client_secret");
    json_t *jn = json_object();
    json_object_set_new(jn, "kc_base_url",
        json_string(gobj_read_str_attr(gobj, "kc_base_url")));
    json_object_set_new(jn, "kc_realm",
        json_string(gobj_read_str_attr(gobj, "kc_realm")));
    json_object_set_new(jn, "kc_admin_client_id",
        json_string(gobj_read_str_attr(gobj, "kc_admin_client_id")));
    json_object_set_new(jn, "kc_redirect_uri",
        json_string(gobj_read_str_attr(gobj, "kc_redirect_uri")));
    json_object_set_new(jn, "kc_email_client_id",
        json_string(gobj_read_str_attr(gobj, "kc_email_client_id")));
    json_object_set_new(jn, "kc_admin_client_secret",
        json_string(empty_string(secret)? "" : "********"));
    return jn;
}

/***************************************************************************
 *  The channel a request came through, found again by its name under the
 *  service of its iev stack (never kept as a pointer: it can be gone).
 *  NULL when there is none of that name.
 ***************************************************************************/
PRIVATE hgobj find_requester_channel(IDP_PENDING *p)
{
    if(empty_string(p->req_service) || empty_string(p->req_channel)) {
        return NULL;
    }
    hgobj gate = gobj_find_service(p->req_service, FALSE);
    return gate? gobj_child_by_name(gate, p->req_channel) : NULL;
}

/***************************************************************************
 *  Why the answer of `p` cannot go to `requester`, or NULL when it can.
 *
 *  A C_CHANNEL says whether it is open ("opened") and which connection it
 *  holds ("connection"). A requester without those attributes is taken
 *  as it is: what kc_answer() did before.
 ***************************************************************************/
PRIVATE const char *why_requester_gone(hgobj requester, IDP_PENDING *p)
{
    if(!requester) {
        return gobj_find_service(p->req_service, FALSE)?
            "no channel of that name in its service" : "no service of that name";
    }
    if(gobj_has_attr(requester, "opened") && !gobj_read_bool_attr(requester, "opened")) {
        return "its channel is closed";
    }
    if(p->req_connection && gobj_has_attr(requester, "connection") &&
            gobj_read_integer_attr(requester, "connection") != p->req_connection) {
        return "its channel holds another connection now";
    }
    return NULL;
}

/***************************************************************************
 *  Deliver the deferred answer of a command, to the connection that asked
 *  it (see THE ANSWER GOES TO THE CONNECTION THAT ASKED in the header).
 ***************************************************************************/
PRIVATE void kc_answer(hgobj gobj, IDP_PENDING *p, int result,
    json_t *jn_comment, json_t *jn_data, const char *warning)
{
    if(p->answered) {
        JSON_DECREF(jn_comment)
        JSON_DECREF(jn_data)
        return;
    }
    p->answered = TRUE;

    if(!jn_data) {
        jn_data = json_object();
    }
    if(!empty_string(warning) && json_is_object(jn_data)) {
        json_object_set_new(jn_data, "warning", json_string(warning));
    }

    hgobj requester = find_requester_channel(p);
    const char *gone = why_requester_gone(requester, p);
    if(gone) {
        /*  The work was done and the caller will never hear about it, so
         *  say so: silence here is indistinguishable from a request that
         *  never arrived, and that ambiguity has already cost a debugging
         *  session. A client that disconnected mid-flight is the normal
         *  case, hence warning and not error. */
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SERVICE,
            "msg",          "%s", "Requester is gone, answer dropped",
            "detail",       "%s", gone,
            "op",           "%s", p->op,
            "req_service",  "%s", p->req_service,
            "req_channel",  "%s", p->req_channel,
            "req_connection", "%" JSON_INTEGER_FORMAT, p->req_connection,
            NULL
        );
        JSON_DECREF(jn_comment)
        JSON_DECREF(jn_data)
        return;
    }
    json_t *webix = msg_iev_build_response(
        gobj, result, jn_comment, 0, jn_data, kw_incref(p->kw_request));
    json_t *iev = iev_create(gobj, EV_MT_COMMAND_ANSWER, webix);
    gobj_send_event(requester, EV_SEND_IEV, iev, gobj);
}

/***************************************************************************
 *  A text of an answer of Keycloak: its value, "" when the key is absent or
 *  holds another type. kw_get_str() is for json of ours: on a value of
 *  another type it logs an ERROR with a stack, and those bytes are a peer's.
 ***************************************************************************/
PRIVATE const char *peer_json_str(json_t *jn, const char *key)
{
    const char *value = json_string_value(json_object_get(jn, key));
    return value? value : "";
}

/***************************************************************************
 *  Map a non-expected HTTP status to a stable error_code and answer.
 *
 *  `expected` 0 accepts any 2xx, which is what the generic operations
 *  want: Keycloak answers 204 to the writes, but the exact code of a
 *  successful write is not a contract worth pinning.  A caller that does
 *  need one code passes it — the registration needs exactly 201, because
 *  it reads the new id from the Location header of that answer.
 *
 *  Returns TRUE when it answered, so the caller stops the task.  A 401
 *  also drops the cached token, so the next request asks for a fresh one
 *  instead of replaying the refused one.
 ***************************************************************************/
PRIVATE BOOL kc_http_failed(hgobj gobj, IDP_PENDING *p, json_t *kw, int expected)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    int status = (int)kw_get_int(gobj, kw, "response_status_code", -1, 0);
    if(expected > 0) {
        if(status == expected) {
            return FALSE;
        }
    } else if(status >= 200 && status < 300) {
        return FALSE;
    }

    if(status == 401 || status == 403) {
        priv->kc_token[0] = 0;
        priv->kc_token_expiry = 0;
        if(p) {
            kc_answer(gobj, p, -1, json_sprintf("Keycloak rejected the admin token"),
                json_pack("{s:s}", "error_code", "kc_token_refused"), NULL);
        }
        return TRUE;
    }
    if(status == 404) {
        if(p) {
            kc_answer(gobj, p, -1, json_sprintf("User not found: %s", p->user_id),
                json_pack("{s:s}", "error_code", "user_not_found"), NULL);
        }
        return TRUE;
    }
    if(status == 409) {
        if(p) {
            kc_answer(gobj, p, -1, json_sprintf("Conflict in the IdP"),
                json_pack("{s:s}", "error_code", "user_already_exists"), NULL);
        }
        return TRUE;
    }

    const char *kc_msg = peer_json_str(kw_get_dict(gobj, kw, "body", NULL, 0), "errorMessage");
    const char *code = (status>=400 && status<500)? "kc_validation_error" : "kc_unavailable";
    if(status == 500 && p && strcmp(p->op, IDP_OP_ACTIONS)==0) {
        /*
         *  What Keycloak answers when its SMTP server refuses the email:
         *  the account and Keycloak are fine. Up to 7.44.5 it was
         *  kc_unavailable. A 502, 503 or 504 comes from what is in front.
         */
        code = "email_send_failed";
    }
    if(p) {
        kc_answer(gobj, p, -1,
            empty_string(kc_msg)?
                json_sprintf("Keycloak %s failed (status %d)", p->op, status) :
                json_sprintf("%s", kc_msg),
            json_pack("{s:s}", "error_code", code), NULL);
    }
    return TRUE;
}

/***************************************************************************
 *  An answer of Keycloak that C_PROT_HTTP_CL refused: published with no
 *  body (its status may be 200) and one of `body_too_large`,
 *  `headers_too_large` or `protocol_error`, after the WARNING of the HTTP
 *  client. TRUE, with ONE warning naming which, and `what` filled.
 ***************************************************************************/
PRIVATE BOOL kc_response_refused(hgobj gobj, json_t *kw, char *what, size_t what_size)
{
    json_int_t body_too_large = kw_get_int(gobj, kw, "body_too_large", 0, 0);
    json_int_t headers_too_large = kw_get_int(gobj, kw, "headers_too_large", 0, 0);
    const char *protocol_error = kw_get_str(gobj, kw, "protocol_error", "", 0);
    if(body_too_large > 0) {
        snprintf(what, what_size, "a body longer than %d bytes", (int)body_too_large);
    } else if(headers_too_large > 0) {
        snprintf(what, what_size, "headers longer than %d bytes", (int)headers_too_large);
    } else if(!empty_string(protocol_error)) {
        snprintf(what, what_size, "an answer that breaks the HTTP protocol (%.64s)",
            protocol_error);
    } else {
        return FALSE;
    }
    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PROTOCOL,
        "msg",          "%s", "Keycloak answer refused",
        "refused",      "%s", what,
        NULL
    );
    return TRUE;
}

/***************************************************************************
 *  The answer of a request whose Keycloak answer was refused
 *  (kc_response_refused()): TRUE when it answered, so the caller stops
 *  the task.
 ***************************************************************************/
PRIVATE BOOL kc_answer_refused(hgobj gobj, IDP_PENDING *p, json_t *kw)
{
    char refused[160];
    if(!kc_response_refused(gobj, kw, refused, sizeof(refused))) {
        return FALSE;
    }
    if(p) {
        kc_answer(gobj, p, -1, json_sprintf("Keycloak answered %s", refused),
            json_pack("{s:s}", "error_code", "kc_unavailable"), NULL);
    }
    return TRUE;
}

/***************************************************************************
 *  C_TASK runs the current job again each time the connection to Keycloak
 *  opens, so a request whose connection closed before its answer would be
 *  sent again on the next one: a user created twice (answered "already
 *  exists"), a second invitation e-mail, a delete or an update applied
 *  again (RFC 9112 §9.3.1: a client does not retry a non-idempotent
 *  request by itself). A job goes `sends_max` times: KC_SENDS_ONCE what
 *  changes something, KC_SENDS_OF_A_READ the admin token and a GET, which
 *  have no effect at the IdP and are repeated when a connection is cut (a
 *  connection kept open that the IdP closed, a restart). Run again after
 *  that, TRUE, with a WARNING, the request answered, and the caller stops
 *  the task. The invitation is the last job of a registration, whose
 *  account exists: it is answered as registered, with the warning
 *  "email_send_failed".
 ***************************************************************************/
PRIVATE BOOL kc_request_sent_before(hgobj gobj, hgobj src_task, const char *job,
    IDP_PENDING *p, int sends_max)
{
    json_t *output_data = gobj_read_json_attr(src_task, "output_data");
    char key[NAME_MAX];
    int len = snprintf(key, sizeof(key), "_sent_%s", job);
    if(len < 0 || len >= (int)sizeof(key)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "name of a job too long, its key is truncated",
            "job",          "%s", job,
            NULL
        );
    }
    json_int_t sends = json_integer_value(json_object_get(output_data, key));
    if(sends < sends_max) {
        json_object_set_new(output_data, key, json_integer(sends + 1));
        return FALSE;
    }
    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PROTOCOL,
        "msg",          "%s", "Keycloak closed the connection before answering, "
                              "the request is not sent again",
        "job",          "%s", job,
        NULL
    );
    if(p && strcmp(job, "kc_send_email") == 0) {
        const char *email = kw_get_str(gobj, p->params, "email", "", 0);
        kc_answer(gobj, p, 0,
            json_sprintf("User registered: %s", email),
            json_pack("{s:s, s:s}", "id", p->user_id, "email", email),
            "email_send_failed");
    } else if(p) {
        kc_answer(gobj, p, -1,
            json_sprintf("Keycloak closed the connection before answering %s, "
                "the request is not sent again", p->op),
            json_pack("{s:s}", "error_code", "kc_unavailable"), NULL);
    }
    return TRUE;
}

/***************************************************************************
 *  Job 0 action: request an admin access_token (client_credentials).
 ***************************************************************************/
PRIVATE json_t *kc_get_token(hgobj gobj, const char *lmethod, json_t *kw, hgobj src_task)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(kc_request_sent_before(gobj, src_task, lmethod, dl_first(&priv->dl_pending),
            KC_SENDS_OF_A_READ)) {
        // Warning already logged, the request answered
        KW_DECREF(kw)
        STOP_TASK()
    }

    json_t *jn_resource = json_sprintf("/realms/%s/protocol/openid-connect/token",
        gobj_read_str_attr(gobj, "kc_realm"));

    json_t *jn_headers = json_pack("{s:s}",
        "Content-Type", "application/x-www-form-urlencoded");
    json_t *jn_data = json_pack("{s:s, s:s, s:s}",
        "grant_type",    "client_credentials",
        "client_id",     gobj_read_str_attr(gobj, "kc_admin_client_id"),
        "client_secret", gobj_read_str_attr(gobj, "kc_admin_client_secret"));
    json_t *query = json_pack("{s:s, s:o, s:s, s:o, s:o}",
        "method", "POST", "resource", jn_resource, "query", "",
        "headers", jn_headers, "data", jn_data);
    gobj_send_event(priv->gobj_kc, EV_SEND_MESSAGE, query, gobj);

    KW_DECREF(kw)
    CONTINUE_TASK()
}

/***************************************************************************
 *  Job 0 result: cache the admin token (or answer error and stop).
 ***************************************************************************/
PRIVATE json_t *kc_save_token(hgobj gobj, const char *lmethod, json_t *kw, hgobj src_task)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    IDP_PENDING *p = dl_first(&priv->dl_pending);

    if(kc_answer_refused(gobj, p, kw)) {
        // Warning already logged, the request answered
        KW_DECREF(kw)
        STOP_TASK()
    }
    int status = (int)kw_get_int(gobj, kw, "response_status_code", -1, 0);
    if(status != 200) {
        if(p) {
            kc_answer(gobj, p, -1,
                json_sprintf("Keycloak admin authentication failed (status %d)", status),
                json_pack("{s:s}", "error_code",
                    (status==401||status==403)? "kc_token_refused" : "kc_unavailable"),
                NULL);
        }
        KW_DECREF(kw)
        STOP_TASK()
    }

    json_t *jn_body = kw_get_dict(gobj, kw, "body", NULL, 0);
    const char *access_token = peer_json_str(jn_body, "access_token");
    json_t *jn_expires_in = json_object_get(jn_body, "expires_in");
    if(empty_string(access_token)) {
        if(p) {
            kc_answer(gobj, p, -1,
                json_sprintf("Keycloak admin authentication: empty token"),
                json_pack("{s:s}", "error_code", "kc_unavailable"), NULL);
        }
        KW_DECREF(kw)
        STOP_TASK()
    }
    if(strlen(access_token) >= sizeof(priv->kc_token)) {
        /*
         *  Cut, it would be refused by Keycloak on every request, with no
         *  word of why
         */
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", "Keycloak admin token longer than this gclass keeps",
            "token_len",    "%d", (int)strlen(access_token),
            "max",          "%d", (int)sizeof(priv->kc_token) - 1,
            NULL
        );
        if(p) {
            kc_answer(gobj, p, -1,
                json_sprintf("Keycloak admin authentication: token too long"),
                json_pack("{s:s}", "error_code", "kc_unavailable"), NULL);
        }
        KW_DECREF(kw)
        STOP_TASK()
    }

    /*
     *  A lifetime that is not a positive number of seconds: 60, the
     *  shortest the token could need asking for again
     */
    json_int_t expires_in = json_is_integer(jn_expires_in)?
        json_integer_value(jn_expires_in) : 60;
    if(expires_in <= 0 || expires_in > INT_MAX) {
        expires_in = 60;
    }

    snprintf(priv->kc_token, sizeof(priv->kc_token), "%s", access_token);
    /*
     *  On the monotonic clock: on the wall clock (up to 7.30.15) a clock
     *  set back took an expired token as good
     */
    priv->kc_token_expiry = start_msectimer(
        expires_in > KC_TOKEN_SKEW_S? (uint64_t)(expires_in - KC_TOKEN_SKEW_S) * 1000 : 0
    );

    KW_DECREF(kw)
    CONTINUE_TASK()
}

/***************************************************************************
 *  Create job 1 action: POST /admin/realms/<realm>/users.
 ***************************************************************************/
PRIVATE json_t *kc_create_user(hgobj gobj, const char *lmethod, json_t *kw, hgobj src_task)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    IDP_PENDING *p = dl_first(&priv->dl_pending);
    if(!p) {
        KW_DECREF(kw)
        STOP_TASK()
    }
    if(kc_request_sent_before(gobj, src_task, lmethod, p, KC_SENDS_ONCE)) {
        // Warning already logged, the request answered
        KW_DECREF(kw)
        STOP_TASK()
    }
    const char *email = kw_get_str(gobj, p->params, "email", "", 0);

    json_t *jn_resource = json_sprintf("/admin/realms/%s/users",
        gobj_read_str_attr(gobj, "kc_realm"));
    char bearer[8300];
    snprintf(bearer, sizeof(bearer), "Bearer %s", priv->kc_token);

    json_t *jn_headers = json_pack("{s:s, s:s}",
        "Content-Type", "application/json", "Authorization", bearer);
    json_t *jn_data = json_pack(
        "{s:s, s:s, s:b, s:s, s:s, s:b, s:[s,s]}",
        "username",        email,
        "email",           email,
        "enabled",         1,
        "firstName",       kw_get_str(gobj, p->params, "first_name", "", 0),
        "lastName",        kw_get_str(gobj, p->params, "last_name", "", 0),
        "emailVerified",   0,
        "requiredActions", "UPDATE_PASSWORD", "VERIFY_EMAIL");
    json_t *query = json_pack("{s:s, s:o, s:s, s:o, s:o}",
        "method", "POST", "resource", jn_resource, "query", "",
        "headers", jn_headers, "data", jn_data);
    gobj_send_event(priv->gobj_kc, EV_SEND_MESSAGE, query, gobj);

    KW_DECREF(kw)
    CONTINUE_TASK()
}

/***************************************************************************
 *  Create job 1 result: on 201, read the user id from Location and publish
 *  EV_IDP_USER_CREATED so every plane records the user.
 *
 *  gobj_publish_event() returns the sum of the subscriber returns, and an
 *  action returns 0 when it succeeded: a negative sum therefore means a
 *  plane could not record the user, which the final job reports as a
 *  non-fatal warning.
 ***************************************************************************/
PRIVATE json_t *kc_create_user_result(hgobj gobj, const char *lmethod, json_t *kw, hgobj src_task)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    IDP_PENDING *p = dl_first(&priv->dl_pending);

    if(kc_answer_refused(gobj, p, kw)) {
        // Warning already logged, the request answered
        KW_DECREF(kw)
        STOP_TASK()
    }
    int status = (int)kw_get_int(gobj, kw, "response_status_code", -1, 0);
    if(status == 409) {
        if(p) {
            kc_answer(gobj, p, -1,
                json_sprintf("User already exists: %s",
                    kw_get_str(gobj, p->params, "email", "", 0)),
                json_pack("{s:s}", "error_code", "user_already_exists"), NULL);
        }
        KW_DECREF(kw)
        STOP_TASK()
    }
    if(kc_http_failed(gobj, p, kw, 201)) {
        KW_DECREF(kw)
        STOP_TASK()
    }

    /*  201 Created — user id is the last path segment of Location. */
    if(p) {
        json_t *jn_headers = kw_get_dict(gobj, kw, "headers", NULL, 0);
        const char *location = peer_json_str(jn_headers, "LOCATION");
        const char *slash = !empty_string(location)? strrchr(location, '/') : NULL;
        if(slash && slash[1]) {
            snprintf(p->user_id, sizeof(p->user_id), "%s", slash + 1);
        }

        int ret = gobj_publish_event(
            gobj,
            EV_IDP_USER_CREATED,
            json_pack("{s:s, s:s, s:s, s:s, s:s}",
                "username",    kw_get_str(gobj, p->params, "email", "", 0),
                "first_name",  kw_get_str(gobj, p->params, "first_name", "", 0),
                "last_name",   kw_get_str(gobj, p->params, "last_name", "", 0),
                "role",        kw_get_str(gobj, p->params, "role", "", 0),
                "idp_user_id", p->user_id
            )
        );
        p->authz_ok = (ret >= 0)? TRUE : FALSE;
    }

    KW_DECREF(kw)
    CONTINUE_TASK()
}

/***************************************************************************
 *  Create job 2 action: PUT execute-actions-email (set-password invite).
 ***************************************************************************/
PRIVATE json_t *kc_send_email(hgobj gobj, const char *lmethod, json_t *kw, hgobj src_task)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    IDP_PENDING *p = dl_first(&priv->dl_pending);
    if(!p || empty_string(p->user_id)) {
        KW_DECREF(kw)
        STOP_TASK()
    }
    if(kc_request_sent_before(gobj, src_task, lmethod, p, KC_SENDS_ONCE)) {
        // Warning already logged, the request answered
        KW_DECREF(kw)
        STOP_TASK()
    }

    /*  Query params go in the resource: C_PROT_HTTP_CL only appends the
     *  `query` field for x-www-form-urlencoded, not for JSON bodies. */
    json_t *jn_resource = json_sprintf(
        "/admin/realms/%s/users/%s/execute-actions-email"
        "?client_id=%s&redirect_uri=%s&lifespan=43200",
        gobj_read_str_attr(gobj, "kc_realm"),
        p->user_id,
        gobj_read_str_attr(gobj, "kc_email_client_id"),
        gobj_read_str_attr(gobj, "kc_redirect_uri"));
    char bearer[8300];
    snprintf(bearer, sizeof(bearer), "Bearer %s", priv->kc_token);

    json_t *jn_headers = json_pack("{s:s, s:s}",
        "Content-Type", "application/json", "Authorization", bearer);
    json_t *jn_data = json_pack("[s,s]", "UPDATE_PASSWORD", "VERIFY_EMAIL");
    json_t *query = json_pack("{s:s, s:o, s:s, s:o, s:o}",
        "method", "PUT", "resource", jn_resource, "query", "",
        "headers", jn_headers, "data", jn_data);
    gobj_send_event(priv->gobj_kc, EV_SEND_MESSAGE, query, gobj);

    KW_DECREF(kw)
    CONTINUE_TASK()
}

/***************************************************************************
 *  Create job 2 result (final): answer the caller.  The account already
 *  exists in the IdP, so this is always result 0 — a failed invite or a
 *  plane that could not record the user is a non-fatal `warning`.
 ***************************************************************************/
PRIVATE json_t *kc_send_email_result(hgobj gobj, const char *lmethod, json_t *kw, hgobj src_task)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    IDP_PENDING *p = dl_first(&priv->dl_pending);

    int status = (int)kw_get_int(gobj, kw, "response_status_code", -1, 0);
    char refused[160];
    BOOL answer_refused = kc_response_refused(gobj, kw, refused, sizeof(refused));
    if(p) {
        const char *email = kw_get_str(gobj, p->params, "email", "", 0);
        const char *warning = NULL;
        if(!p->authz_ok) {
            warning = "authz_write_failed";
        } else if(answer_refused || !(status >= 200 && status < 300)) {
            warning = "email_send_failed";
        }
        kc_answer(gobj, p, 0,
            json_sprintf("User registered: %s", email),
            json_pack("{s:s, s:s}", "id", p->user_id, "email", email),
            warning);
    }

    KW_DECREF(kw)
    CONTINUE_TASK()
}

/***************************************************************************
 *  The one-round-trip operations: list, get, update, delete, actions.
 *
 *  They differ only in method, resource and body, so they share one job
 *  pair instead of five near-identical ones.  A new operation is a case
 *  here and a case in kc_request_result(), and nothing else.
 ***************************************************************************/
PRIVATE json_t *kc_request(hgobj gobj, const char *lmethod, json_t *kw, hgobj src_task)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    IDP_PENDING *p = dl_first(&priv->dl_pending);
    if(!p) {
        KW_DECREF(kw)
        STOP_TASK()
    }
    BOOL is_read = strcmp(p->op, IDP_OP_LIST)==0 || strcmp(p->op, IDP_OP_GET)==0;
    if(kc_request_sent_before(gobj, src_task, lmethod, p,
            is_read? KC_SENDS_OF_A_READ : KC_SENDS_ONCE)) {
        // Warning already logged, the request answered
        KW_DECREF(kw)
        STOP_TASK()
    }

    const char *realm = gobj_read_str_attr(gobj, "kc_realm");
    char bearer[8300];
    snprintf(bearer, sizeof(bearer), "Bearer %s", priv->kc_token);
    json_t *jn_headers = json_pack("{s:s, s:s}",
        "Content-Type", "application/json", "Authorization", bearer);

    json_t *jn_resource = NULL;
    const char *method = "GET";
    json_t *jn_data = NULL;     /* no body: C_PROT_HTTP_CL omits it and its header */

    if(strcmp(p->op, IDP_OP_LIST)==0) {
        /*  Query params go in the resource, like every JSON-bodied call
         *  here: the `query` field is only appended for form-urlencoded. */
        const char *search = kw_get_str(gobj, p->params, "search", "", 0);
        json_t *jn_encoded = url_encode(search);
        /*  userProfileMetadata=false: Keycloak adds the whole user-profile
         *  schema to EVERY row otherwise -- measured against the real
         *  realm, 1.5 kB per account of which 230 bytes are the account,
         *  the same block repeated for each one. briefRepresentation does
         *  not suppress it. */
        const char *encoded = json_string_value(jn_encoded);
        jn_resource = json_sprintf(
            "/admin/realms/%s/users?briefRepresentation=%s"
            "&userProfileMetadata=false&first=%d&max=%d%s%s",
            realm,
            kw_get_bool(gobj, p->params, "brief", 1, 0)? "true" : "false",
            (int)kw_get_int(gobj, p->params, "first", 0, 0),
            (int)kw_get_int(gobj, p->params, "max", IDP_DEFAULT_PAGE, 0),
            !empty_string(encoded)? "&search=" : "",
            !empty_string(encoded)? encoded : "");
        JSON_DECREF(jn_encoded)

    } else if(strcmp(p->op, IDP_OP_GET)==0) {
        jn_resource = json_sprintf("/admin/realms/%s/users/%s?userProfileMetadata=false",
            realm, p->user_id);

    } else if(strcmp(p->op, IDP_OP_UPDATE)==0) {
        method = "PUT";
        jn_resource = json_sprintf("/admin/realms/%s/users/%s", realm, p->user_id);
        jn_data = json_incref(kw_get_dict(gobj, p->params, "body", NULL, 0));

    } else if(strcmp(p->op, IDP_OP_DELETE)==0) {
        method = "DELETE";
        jn_resource = json_sprintf("/admin/realms/%s/users/%s", realm, p->user_id);

    } else if(strcmp(p->op, IDP_OP_ACTIONS)==0) {
        method = "PUT";
        jn_resource = json_sprintf(
            "/admin/realms/%s/users/%s/execute-actions-email"
            "?client_id=%s&redirect_uri=%s&lifespan=43200",
            realm, p->user_id,
            gobj_read_str_attr(gobj, "kc_email_client_id"),
            gobj_read_str_attr(gobj, "kc_redirect_uri"));
        jn_data = json_incref(kw_get_list(gobj, p->params, "actions", NULL, 0));

    } else {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Unknown IdP operation",
            "op",           "%s", p->op,
            NULL
        );
        JSON_DECREF(jn_headers)
        KW_DECREF(kw)
        STOP_TASK()
    }

    const char *resource = json_string_value(jn_resource);
    json_t *query = json_pack("{s:s, s:O, s:s, s:o}",
        "method", method, "resource", jn_resource, "query", "",
        "headers", jn_headers);
    if(jn_data) {
        json_object_set_new(query, "data", jn_data);
    }

    /*  The method and the resource, and nothing else.  The query carries
     *  the `Authorization: Bearer <admin token>` header, and that token
     *  opens manage-users over the whole realm until it expires: a trace
     *  that is turned on to debug a request must not leave it in the log. */
    if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
        gobj_trace_msg(gobj, "idp request: %s %s %s", p->op, method, resource);
    }
    JSON_DECREF(jn_resource)

    gobj_send_event(priv->gobj_kc, EV_SEND_MESSAGE, query, gobj);

    KW_DECREF(kw)
    CONTINUE_TASK()
}

/***************************************************************************
 *  Result of the one-round-trip operations.
 *
 *  Keycloak answers 200 with a body for the reads and 204 with no body for
 *  the writes, so the expected status comes from the operation.
 ***************************************************************************/
PRIVATE json_t *kc_request_result(hgobj gobj, const char *lmethod, json_t *kw, hgobj src_task)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    IDP_PENDING *p = dl_first(&priv->dl_pending);

    /*  The status, and nothing else.  The body of a read is the account
     *  data of the realm -- emails and names of people -- and a trace is
     *  not the place for it. */
    if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
        gobj_trace_msg(gobj, "idp answer: %s status %d",
            p? p->op : "?",
            (int)kw_get_int(gobj, kw, "response_status_code", -1, 0));
    }

    BOOL is_read = p && (strcmp(p->op, IDP_OP_LIST)==0 || strcmp(p->op, IDP_OP_GET)==0);
    if(kc_answer_refused(gobj, p, kw)) {
        // Warning already logged, the request answered
        KW_DECREF(kw)
        STOP_TASK()
    }
    if(kc_http_failed(gobj, p, kw, 0)) {
        KW_DECREF(kw)
        STOP_TASK()
    }
    if(!p) {
        KW_DECREF(kw)
        STOP_TASK()
    }

    if(is_read) {
        /*  The body is already parsed: ghttp_parser turns an
         *  application/json answer into a json value, list or object. */
        json_t *jn_body = kw_get_dict_value(gobj, kw, "body", NULL, 0);
        p->result_data = json_incref(jn_body);
    }

    if(strcmp(p->op, IDP_OP_LIST)==0) {
        kc_answer(gobj, p, 0, 0,
            p->result_data? json_incref(p->result_data) : json_array(), NULL);

    } else if(strcmp(p->op, IDP_OP_GET)==0) {
        kc_answer(gobj, p, 0, 0,
            p->result_data? json_incref(p->result_data) : json_object(), NULL);

    } else if(strcmp(p->op, IDP_OP_UPDATE)==0) {
        kc_answer(gobj, p, 0,
            json_sprintf("%s: Account updated", gobj_yuno_role_plus_name()),
            json_pack("{s:s}", "id", p->user_id), NULL);

    } else if(strcmp(p->op, IDP_OP_DELETE)==0) {
        kc_answer(gobj, p, 0,
            json_sprintf("%s: Account deleted from the IdP. The local authz "
                "record, if any, is still there", gobj_yuno_role_plus_name()),
            json_pack("{s:s}", "id", p->user_id), NULL);

    } else {    /* IDP_OP_ACTIONS */
        kc_answer(gobj, p, 0,
            json_sprintf("%s: Email sent", gobj_yuno_role_plus_name()),
            json_pack("{s:s}", "id", p->user_id), NULL);
    }

    KW_DECREF(kw)
    CONTINUE_TASK()
}

/***************************************************************************
 *  Launch the next queued request (serialized through the one shared KC
 *  connection).  The token job is skipped while the cached token is fresh,
 *  and the rest of the job list comes from the operation.
 ***************************************************************************/
PRIVATE void process_next_kc(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->kc_processing || dl_size(&priv->dl_pending) == 0) {
        return;
    }
    if(!ensure_kc_client(gobj)) {
        /*  Not configured yet (no kc_base_url): drain with errors. */
        IDP_PENDING *p = dl_first(&priv->dl_pending);
        dl_delete(&priv->dl_pending, p, 0);
        kc_answer(gobj, p, -1,
            json_sprintf("Keycloak admin is not configured (run set-kc-config)"),
            json_pack("{s:s}", "error_code", "kc_unavailable"), NULL);
        free_pending(p);
        process_next_kc(gobj);
        return;
    }

    IDP_PENDING *p = dl_first(&priv->dl_pending);
    priv->kc_processing = TRUE;

    BOOL have_token = !empty_string(priv->kc_token) &&
        !test_msectimer(priv->kc_token_expiry);

    json_int_t timeout_ms = gobj_read_integer_attr(gobj, "kc_timeout_ms");
    if(timeout_ms <= 0) {
        timeout_ms = 30000;
    }

    json_t *jobs = json_array();
    if(!have_token) {
        json_array_append_new(jobs, json_pack("{s:s, s:s, s:I}",
            "exec_action", "kc_get_token", "exec_result", "kc_save_token",
            "exec_timeout", timeout_ms));
    }
    if(strcmp(p->op, IDP_OP_CREATE)==0) {
        json_array_append_new(jobs, json_pack("{s:s, s:s, s:I}",
            "exec_action", "kc_create_user", "exec_result", "kc_create_user_result",
            "exec_timeout", timeout_ms));
        json_array_append_new(jobs, json_pack("{s:s, s:s, s:I}",
            "exec_action", "kc_send_email", "exec_result", "kc_send_email_result",
            "exec_timeout", timeout_ms));
    } else {
        json_array_append_new(jobs, json_pack("{s:s, s:s, s:I}",
            "exec_action", "kc_request", "exec_result", "kc_request_result",
            "exec_timeout", timeout_ms));
    }

    json_t *kw_task = json_pack("{s:I, s:I, s:o, s:o}",
        "gobj_jobs",    (json_int_t)(uintptr_t)gobj,
        "gobj_results", (json_int_t)(uintptr_t)priv->gobj_kc,
        "output_data",  json_object(),
        "jobs",         jobs);

    priv->gobj_kc_task = gobj_create(priv->kc_name, C_TASK, kw_task, gobj);
    gobj_subscribe_event(priv->gobj_kc_task, EV_END_TASK, NULL, gobj);
    gobj_set_volatil(priv->gobj_kc_task, TRUE);

    gobj_start(priv->gobj_kc_task);
    if(!gobj_is_running(priv->gobj_kc)) {
        gobj_start(priv->gobj_kc);
    }
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  A task finished: answer if not already, free the pending, drain the
 *  next queued request.
 ***************************************************************************/
PRIVATE int ac_end_task(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!src || src != priv->gobj_kc_task) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "EV_END_TASK of a task not in flight, ignored",
            "task",         "%s", src? gobj_short_name(src) : "",
            NULL
        );
        KW_DECREF(kw)
        return 0;
    }

    priv->gobj_kc_task = NULL;  /* the volatile task destroys itself at its end */
    priv->kc_processing = FALSE;

    int result = (int)kw_get_int(gobj, kw, "result", 0, 0);

    IDP_PENDING *p = dl_first(&priv->dl_pending);
    if(p) {
        dl_delete(&priv->dl_pending, p, 0);
        if(!p->answered) {
            kc_answer(gobj, p, -1,
                json_sprintf(result==-2?
                    "Keycloak did not respond in time" :
                    "Keycloak %s failed", p->op),
                json_pack("{s:s}", "error_code",
                    result==-2? "kc_timeout" : "kc_unavailable"),
                NULL);
        }
        free_pending(p);
    }

    /*
     *  A timed-out round trip leaves the connection poisoned: the late answer
     *  would arrive while the NEXT task owns the client. Drop it here, before
     *  that task starts.
     */
    if(result == -2 && priv->gobj_kc && gobj_is_running(priv->gobj_kc)) {
        gobj_stop(priv->gobj_kc);
    }

    KW_DECREF(kw)
    process_next_kc(gobj);

    /*
     *  Idle: close the connection to Keycloak. C_TCP retries for ever, so a
     *  client left running reconnects once a minute with no request behind
     *  it — hundreds of round trips against the IdP per run of the yuno, all
     *  of them publishing to nobody. process_next_kc() starts it again when
     *  a request arrives, and each request then gets a fresh connection.
     */
    if(!priv->kc_processing && priv->gobj_kc && gobj_is_running(priv->gobj_kc)) {
        gobj_stop(priv->gobj_kc);
    }

    return 0;
}

/***************************************************************************
 *  The connection to Keycloak closed. While a task runs, the task has it
 *  too (it runs its job again when the connection opens again); with none
 *  running, it is the close of the stop when idle (ac_end_task).
 ***************************************************************************/
PRIVATE int ac_on_close(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
        gobj_trace_msg(gobj, "connection to Keycloak closed (%s)", gobj_short_name(src));
    }
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Destroy the volatile KC task once it has stopped.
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
    .mt_create  = mt_create,
    .mt_destroy = mt_destroy,
    .mt_start   = mt_start,
    .mt_stop    = mt_stop,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_IDP_KEYCLOAK);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/

/*------------------------*
 *      Local methods (the C_TASK jobs)
 *------------------------*/
PRIVATE LMETHOD lmt[] = {
    {"kc_get_token",            kc_get_token,           0},
    {"kc_save_token",           kc_save_token,          0},
    {"kc_create_user",          kc_create_user,         0},
    {"kc_create_user_result",   kc_create_user_result,  0},
    {"kc_send_email",           kc_send_email,          0},
    {"kc_send_email_result",    kc_send_email_result,   0},
    {"kc_request",              kc_request,             0},
    {"kc_request_result",       kc_request_result,      0},
    {0, 0, 0}
};

/***************************************************************************
 *          Create the GClass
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
        {EV_END_TASK,             ac_end_task,              0},
        {EV_ON_CLOSE,             ac_on_close,              0},
        {EV_STOPPED,              ac_stopped,               0},
        {0,0,0}
    };
    states_t states[] = {
        {ST_IDLE,       st_idle},
        {0, 0}
    };

    event_type_t event_types[] = {
        /*  A yuno can provision accounts without an authz plane, so a
         *  missing subscriber is not a bug. */
        {EV_IDP_USER_CREATED,   EVF_OUTPUT_EVENT|EVF_NO_WARN_SUBS},
        {EV_END_TASK,           0},
        {EV_ON_CLOSE,           0},
        {EV_STOPPED,            0},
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
        command_table,
        s_user_trace_level,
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
PUBLIC int register_c_idp_keycloak(void)
{
    return create_gclass(C_IDP_KEYCLOAK);
}
