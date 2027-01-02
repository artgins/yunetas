/***********************************************************************
 *          C_YSTATS.C
 *          YStats GClass.
 *
 *          Yuneta Statistics
 *
 *          Copyright (c) 2016 Niyamaka.
 *          Copyright (c) 2025-2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>
#include <stdio.h>

#include "c_ystats.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/

/***************************************************************************
 *              Structures
 ***************************************************************************/

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE int do_authenticate_task(hgobj gobj);
PRIVATE int cmd_connect(hgobj gobj);
PRIVATE int poll_attr_data(hgobj gobj);
PRIVATE int poll_command_data(hgobj gobj);
PRIVATE int poll_stats_data(hgobj gobj);

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type------------name----------------flag--------default---------description---------- */
SDATA (DTP_BOOLEAN,     "print_with_metadata",0,        0,              "Print response with metadata."),
SDATA (DTP_BOOLEAN,     "verbose",          0,          "1",            "Verbose mode."),
SDATA (DTP_STRING,      "stats",            0,          "",             "Requested statistics."),
SDATA (DTP_STRING,      "gobj_name",        0,          "",             "Gobj's attribute or command."),
SDATA (DTP_STRING,      "attribute",        0,          "",             "Requested attribute."),
SDATA (DTP_STRING,      "command",          0,          "",             "Requested command."),
SDATA (DTP_STRING,      "command64",        0,          "",             "Requested command in base64: goes over `command`, and its (^^variables^^) are not replaced here"),
SDATA (DTP_INTEGER,     "refresh_time",     0,          "1",            "Refresh time, in seconds. Set 0 to remove subscription."),
SDATA (DTP_STRING,      "issuer",           0,          "",             "OIDC issuer URL (e.g. https://auth.example.com/realms/foo/). Triggers discovery"),
SDATA (DTP_STRING,      "token_endpoint",   0,          "",             "Explicit OAuth2 token endpoint URL. Skips discovery when set together with --end-session-endpoint"),
SDATA (DTP_STRING,      "end_session_endpoint",0,       "",             "Explicit OIDC end_session endpoint URL. Skips discovery when set together with --token-endpoint"),
SDATA (DTP_STRING,      "client_id",        0,          "",             "OAuth2 client_id (Keycloak/Auth0/Azure AD/...)"),
SDATA (DTP_STRING,      "user_id",          0,          "",             "OAuth2 User Id (interactive jwt)"),
SDATA (DTP_STRING,      "user_passw",       SDF_SECRET,          "",             "OAuth2 User password (interactive jwt)"),
SDATA (DTP_STRING,      "jwt",              SDF_SECRET,          "",             "Jwt"),
SDATA (DTP_STRING,      "url",              0,          "ws://127.0.0.1:1991",  "Url to get Statistics. Can be a ip/hostname or a full url"),
SDATA (DTP_BOOLEAN,     "ssl_use_system_ca",0,          "1",            "Validate server cert against the OS CA store (default on)"),
SDATA (DTP_STRING,      "ssl_trusted_certificate",0,    "",             "PEM file/dir of trusted CA(s) for server-cert validation"),
SDATA (DTP_STRING,      "ssl_server_name",  0,          "",             "Name to check the server cert against (SNI too). Empty: the host of the url"),
SDATA (DTP_BOOLEAN,     "ssl_allow_insecure_client",0,  "0",            "Connect WITHOUT validating the server cert (MITM risk)"),
SDATA (DTP_STRING,      "yuno_name",        0,          "",             "Yuno name"),
SDATA (DTP_STRING,      "yuno_role",        0,          "",             "Yuno role (No direct connection, all through agent)"),
SDATA (DTP_STRING,      "yuno_service",     0,          "__default_service__", "Yuno service"),

SDATA (DTP_POINTER,     "gobj_connector",   0,          0,              "connection gobj"),
SDATA (DTP_POINTER,     "user_data",        0,          0,              "user data"),
SDATA (DTP_POINTER,     "user_data2",       0,          0,              "more user data"),
SDATA_END()
};

/*---------------------------------------------*
 *      GClass trace levels
 *---------------------------------------------*/
enum {
    TRACE_USER = 0x0001,
};
PRIVATE const trace_level_t s_user_trace_level[16] = {
{"trace_user",        "Trace user description"},
{0, 0},
};

/*---------------------------------------------*
 *              Private data
 *---------------------------------------------*/
typedef struct _PRIVATE_DATA {
    json_int_t refresh_time;
    int32_t verbose;

    hgobj timer;
    hgobj gobj_connector;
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

    /*
     *  The command of -c, as it was written
     */
    const char *command64 = gobj_read_str_attr(gobj, "command64");
    if(!empty_string(command64)) {
        gbuffer_t *gbuf_command = gbuffer_base64_to_binary(command64, strlen(command64));
        if(gbuf_command) {  // Error already logged
            gobj_write_str_attr(gobj, "command", gbuffer_cur_rd_pointer(gbuf_command));
            GBUFFER_DECREF(gbuf_command)
        }
    }

    /*
     *  Do copy of heavy used parameters, for quick access.
     *  HACK The writable attributes must be repeated in mt_writing method.
     */
    SET_PRIV(gobj_connector,        gobj_read_pointer_attr)
    SET_PRIV(refresh_time,          gobj_read_integer_attr)
    SET_PRIV(verbose,               gobj_read_bool_attr)
}

/***************************************************************************
 *      Framework Method writing
 ***************************************************************************/
PRIVATE void mt_writing(hgobj gobj, const char *path)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    IF_EQ_SET_PRIV(refresh_time,         gobj_read_integer_attr)
    ELIF_EQ_SET_PRIV(gobj_connector,     gobj_read_pointer_attr)
    ELIF_EQ_SET_PRIV(verbose,           gobj_read_bool_attr)
    END_EQ_SET_PRIV()
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
}

/***************************************************************************
 *      Framework Method start
 ***************************************************************************/
PRIVATE int mt_start(hgobj gobj)
{
    const char *issuer = gobj_read_str_attr(gobj, "issuer");
    const char *token_endpoint = gobj_read_str_attr(gobj, "token_endpoint");
    const char *user_id = gobj_read_str_attr(gobj, "user_id");
    BOOL has_idp = !empty_string(issuer) || !empty_string(token_endpoint);
    if(has_idp && !empty_string(user_id)) {
        /*
         *  HACK if there are user_id and endpoint
         *  then try to authenticate
         *  else use default local connection
         */
        do_authenticate_task(gobj);
    } else {
        cmd_connect(gobj);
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
    return 0;
}




            /***************************
             *      Local Methods
             ***************************/




/***************************************************************************
 *  Build the TLS client crypto config from the ssl_* attrs.
 *  Returns a new json object (owned by caller); empty {} when nothing set
 *  (which is correct for plain ws:// — C_TCP ignores crypto without TLS).
 *
 *  Two different peers use this: the IdP and the agent. pin_server_name
 *  tells the agent from the IdP, because ssl_server_name names ONE peer's
 *  certificate. Applied to the IdP too, it rejects the token endpoint for
 *  a hostname mismatch, and the login dies before the agent is dialed.
 ***************************************************************************/
PRIVATE json_t *build_client_crypto(hgobj gobj, BOOL pin_server_name)
{
    json_t *jn_crypto = json_object();
    if(gobj_read_bool_attr(gobj, "ssl_allow_insecure_client")) {
        json_object_set_new(jn_crypto, "ssl_allow_insecure_client", json_true());
        return jn_crypto;
    }
    const char *trusted = gobj_read_str_attr(gobj, "ssl_trusted_certificate");
    if(!empty_string(trusted)) {
        json_object_set_new(jn_crypto, "ssl_trusted_certificate", json_string(trusted));
    }
    /*
     *  Cert pinning: the agent serves one long-life certificate of its own
     *  (CN yuneta_agent.yuneta.io) on every node, so the name never matches
     *  the host dialed. Given here, C_TCP keeps it instead of deriving the
     *  name from the url, and the chain still gets validated.
     */
    const char *server_name = gobj_read_str_attr(gobj, "ssl_server_name");
    if(pin_server_name && !empty_string(server_name)) {
        json_object_set_new(jn_crypto, "ssl_server_name", json_string(server_name));
    }
    if(gobj_read_bool_attr(gobj, "ssl_use_system_ca")) {
        json_object_set_new(jn_crypto, "ssl_use_system_ca", json_true());
    }
    return jn_crypto;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int do_authenticate_task(hgobj gobj)
{
    /*-----------------------------*
     *      Create the task
     *-----------------------------*/
    json_t *kw = json_pack("{s:s, s:s, s:s, s:s, s:s, s:s, s:o}",
        "issuer", gobj_read_str_attr(gobj, "issuer"),
        "token_endpoint", gobj_read_str_attr(gobj, "token_endpoint"),
        "end_session_endpoint", gobj_read_str_attr(gobj, "end_session_endpoint"),
        "user_id", gobj_read_str_attr(gobj, "user_id"),
        "user_passw", gobj_read_str_attr(gobj, "user_passw"),
        "client_id", gobj_read_str_attr(gobj, "client_id"),
        "crypto", build_client_crypto(gobj, FALSE)
    );

    hgobj gobj_task = gobj_create_service(
        "task-authenticate",
        C_TASK_AUTHENTICATE,
        kw,
        gobj
    );
    gobj_subscribe_event(gobj_task, EV_ON_TOKEN, 0, gobj);
    gobj_set_volatil(gobj_task, TRUE); // auto-destroy

    /*-----------------------*
     *      Start task
     *-----------------------*/
    return gobj_start(gobj_task);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE char agent_config[]= "\
{                                               \n\
    'name': 'agent_client',                     \n\
    'gclass': 'C_IEVENT_CLI',                   \n\
    'priority': 2,                              \n\
    'as_service': true,                         \n\
    'kw': {                                     \n\
        'jwt': '(^^__jwt__^^)',                         \n\
        'remote_yuno_name': '(^^__yuno_name__^^)',      \n\
        'remote_yuno_role': '(^^__yuno_role__^^)',      \n\
        'remote_yuno_service': '(^^__yuno_service__^^)' \n\
    },                                          \n\
    'children': [                                 \n\
        {                                               \n\
            'name': 'agent_client',                    \n\
            'gclass': 'C_IOGATE',                         \n\
            'kw': {                                     \n\
            },                                          \n\
            'children': [                                 \n\
                {                                               \n\
                    'name': 'agent_client',                    \n\
                    'gclass': 'C_CHANNEL',                        \n\
                    'kw': {                                     \n\
                    },                                          \n\
                    'children': [                                 \n\
                        {                                               \n\
                            'name': 'agent_client',                    \n\
                            'gclass': 'C_WEBSOCKET',                     \n\
                            'children': [                           \n\
                                {                                   \n\
                                    'name': 'agent_client',         \n\
                                    'gclass': 'C_TCP',              \n\
                                    'kw': {                         \n\
                                        'url':'(^^__url__^^)',      \n\
                                        'crypto': %s                \n\
                                    }                               \n\
                                }                                   \n\
                            ]                                       \n\
                        }                                       \n\
                    ]                                           \n\
                }                                               \n\
            ]                                           \n\
        }                                               \n\
    ]                                           \n\
}                                               \n\
";

PRIVATE int cmd_connect(hgobj gobj)
{
    const char *jwt = gobj_read_str_attr(gobj, "jwt");
    const char *url = gobj_read_str_attr(gobj, "url");

    /*
     *  Each display window has a gobj to send the commands (saved in user_data).
     *  For external agents create a filter-chain of gobjs
     */
    /*
     *  -o/-O/-S filled these attrs and nothing read them: the connection
     *  went to yuneta_agent/__default_service__ whatever the caller asked.
     *  A remote agent NAKs the open when the identity has no role for the
     *  service, and the tool then retried forever without a word.
     */
    const char *yuno_name = gobj_read_str_attr(gobj, "yuno_name");
    const char *yuno_role = gobj_read_str_attr(gobj, "yuno_role");
    const char *yuno_service = gobj_read_str_attr(gobj, "yuno_service");
    if(empty_string(yuno_role)) {
        yuno_role = "yuneta_agent";
    }
    if(empty_string(yuno_service)) {
        yuno_service = "__default_service__";
    }

    json_t * jn_config_variables = json_pack("{s:s, s:s, s:s, s:s, s:s}",
        "__jwt__", jwt,
        "__url__", url,
        "__yuno_name__", yuno_name,
        "__yuno_role__", yuno_role,
        "__yuno_service__", yuno_service
    );

    /*
     *  Get schema to select tls or not
     */
    char schema[20]={0}, host[120]={0}, port[40]={0};
    if(parse_url(
        gobj,
        url,
        schema,
        sizeof(schema),
        host, sizeof(host),
        port, sizeof(port),
        0, 0,
        0, 0,
        FALSE
    )<0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "parse_http_url() FAILED",
            "url",          "%s", url,
            NULL
        );
    }

    /*
     *  The crypto config is a JSON object: it cannot travel through the
     *  (^^var^^) substitution (string-only), so embed it as JSON text.
     */
    json_t *jn_crypto = build_client_crypto(gobj, TRUE);
    char *crypto_str = json_dumps(jn_crypto, JSON_COMPACT|JSON_ENCODE_ANY);
    JSON_DECREF(jn_crypto)

    char agent_config_built[4*1024];
    snprintf(agent_config_built, sizeof(agent_config_built),
        agent_config, crypto_str? crypto_str : "{}"
    );
    GBMEM_FREE(crypto_str)

    hgobj gobj_remote_agent = gobj_create_tree(
        gobj,
        agent_config_built,
        jn_config_variables // owned
    );

    gobj_start_tree(gobj_remote_agent);

    printf("Connecting to %s...\n", url);

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int poll_attr_data(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gbuffer_t *gbuf = gbuffer_create(8*1024, 8*1024);
    const char *yuno_name = gobj_read_str_attr(gobj, "yuno_name");
    const char *yuno_role = gobj_read_str_attr(gobj, "yuno_role");
    const char *yuno_service = gobj_read_str_attr(gobj, "yuno_service");
    const char *gobj_name_ = gobj_read_str_attr(gobj, "gobj_name");
    const char *attribute = gobj_read_str_attr(gobj, "attribute");

    gbuffer_printf(gbuf, "command-yuno command=read-number");
    if(yuno_service) {
        gbuffer_printf(gbuf, " service=%s", yuno_service);
    }
    if(yuno_role) {
        gbuffer_printf(gbuf, " yuno_role=%s", yuno_role);
    }
    if(yuno_name) {
        gbuffer_printf(gbuf, " yuno_name=%s", yuno_name);
    }

    gbuffer_printf(gbuf, " gobj_name='%s'", gobj_name_?gobj_name_:"");
    gbuffer_printf(gbuf, " attribute=%s", attribute?attribute:"");

    gobj_command(priv->gobj_connector, gbuffer_cur_rd_pointer(gbuf), 0, gobj);
    GBUFFER_DECREF(gbuf);
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int poll_command_data(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gbuffer_t *gbuf = gbuffer_create(8*1024, 8*1024);
    const char *command = gobj_read_str_attr(gobj, "command");

    gbuffer_printf(gbuf, "%s", command);
    gobj_command(priv->gobj_connector, gbuffer_cur_rd_pointer(gbuf), 0, gobj);
    GBUFFER_DECREF(gbuf);
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int poll_stats_data(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gbuffer_t *gbuf = gbuffer_create(8*1024, 8*1024);
    const char *yuno_name = gobj_read_str_attr(gobj, "yuno_name");
    const char *yuno_role = gobj_read_str_attr(gobj, "yuno_role");
    const char *yuno_service = gobj_read_str_attr(gobj, "yuno_service");
    const char *stats = gobj_read_str_attr(gobj, "stats");

    if(yuno_service && (
            strcmp(yuno_service, "__agent__")==0 ||
            strcmp(yuno_service, "__agent_yuno__")==0 ||
            strcmp(yuno_service, "__yuneta_agent__")==0)) {
        gbuffer_printf(gbuf, "stats-agent");
        if(strcmp(yuno_service, "__agent_yuno__")==0) {
            gbuffer_printf(gbuf, " service=%s", "__yuno__");
        }
    } else {
        gbuffer_printf(gbuf, "stats-yuno");
        if(yuno_service) {
            gbuffer_printf(gbuf, " service=%s", yuno_service);
        }
    }

    if(!empty_string(yuno_role)) {
        gbuffer_printf(gbuf, " yuno_role=%s", yuno_role);
    }
    if(!empty_string(yuno_name)) {
        gbuffer_printf(gbuf, " yuno_name=%s", yuno_name);
    }
    gbuffer_printf(gbuf, " stats=%s", stats?stats:"");

    gobj_command(priv->gobj_connector, gbuffer_cur_rd_pointer(gbuf), 0, gobj);
    GBUFFER_DECREF(gbuf);
    return 0;
}




            /***************************
             *      Actions
             ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_on_token(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    int result = (int)kw_get_int(gobj, kw, "result", -1, KW_REQUIRED);
    if(result < 0) {
        if(1) {
            const char *comment = kw_get_str(gobj, kw, "comment", "", 0);
            printf("\n%s", comment);
            printf("\nAbort.\n");
        }
        exit(-1);
    } else {
        const char *jwt = kw_get_str(gobj, kw, "jwt", "", KW_REQUIRED);
        gobj_write_str_attr(gobj, "jwt", jwt);
        cmd_connect(gobj);
    }

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  Execute batch of input parameters when the route is opened.
 ***************************************************************************/
PRIVATE int ac_on_open(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    const char *agent_name = kw_get_str(gobj, kw, "remote_yuno_name", 0, 0); // remote agent name

    if(priv->verbose) {
        printf("Connected to '%s', url: '%s'.\n", agent_name, gobj_read_str_attr(gobj, "url"));
    }
    gobj_write_pointer_attr(gobj, "gobj_connector", src);

    const char *command = gobj_read_str_attr(gobj, "command");
    const char *attribute = gobj_read_str_attr(gobj, "attribute");
    const char *gobj_name_ = gobj_read_str_attr(gobj, "gobj_name");
    if(!empty_string(attribute)) {
        if(empty_string(gobj_name_)) {
            printf("Please, the gobj_name of attribute to ask.\n");
            exit(-1);
        } else {
            // if(!priv->verbose) {
            //     set_timeout(priv->timer, priv->refresh_time * 1000);
            // }
            poll_attr_data(gobj);
        }
    } else if(!empty_string(command)) {
        // if(!priv->verbose) {
        //     set_timeout(priv->timer, priv->refresh_time * 1000);
        // }
        poll_command_data(gobj);
    } else {
        // Por defecto stats.
        // if(!priv->verbose) {
        //     set_timeout(priv->timer, priv->refresh_time * 1000);
        // }
        poll_stats_data(gobj);

// Sistema de subscription. No lo voy a usar aquí.
//         json_t *kw_subscription = json_pack("{s:s, s:i}",
//             "stats", stats,
//             "refresh_time", (int)priv->refresh_time
//         );
//         msg_write_TEMP_str_key(
//             kw_subscription,
//             "yuno_service",
//             gobj_read_str_attr(gobj, "yuno_service")
//         );
//         gobj_subscribe_event(src, EV_ON_STATS, kw_subscription, gobj);
    }

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_on_close(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    clear_timeout(priv->timer);
    gobj_write_pointer_attr(gobj, "gobj_connector", 0);
    if(!gobj_is_running(gobj)) {
        KW_DECREF(kw);
        return 0;
    }
    json_t *jn_refusal = json_object_get(kw, "comment");
    if(jn_refusal) {
        // the text of a peer: escaped, it writes no control in the terminal
        char *refusal = json_dumps(jn_refusal, JSON_ENCODE_ANY|JSON_ENSURE_ASCII);
        fprintf(stderr, "Identity card refused, cause: %s\n", refusal? refusal : "");
        GBMEM_FREE(refusal)
    }
    if(priv->verbose) {
        printf("Disconnected.\n");
    }

    exit(-1);

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  Stats received.
 ***************************************************************************/
PRIVATE int ac_stats(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    int result = (int)kw_get_int(gobj, kw, "result", -1, 0);
    const char *comment = kw_get_str(gobj, kw, "comment", "", 0);
    if(result != 0){
        printf("Error %d: %s\n", result, comment);
        exit(-1);
    } else {
        BOOL to_free = FALSE;
        json_t *jn_data = kw_get_dict_value(gobj, kw, "data", 0, 0);
        if(!gobj_read_bool_attr(gobj, "print_with_metadata")) {
            jn_data = kw_filter_metadata(gobj, json_incref(jn_data));
            to_free = TRUE;
        }

        if(!priv->verbose) {
            time_t t;
            time(&t);
            printf("\033c");
            printf("Time %llu\n", (unsigned long long)t);
            print_json("", jn_data);
        }
        if(to_free) {
            JSON_DECREF(jn_data);
        }
    }

    set_timeout(priv->timer, priv->refresh_time * 1000);

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    const char *attribute = gobj_read_str_attr(gobj, "attribute");
    const char *command = gobj_read_str_attr(gobj, "command");
    if(!empty_string(attribute)) {
        poll_attr_data(gobj);
    } else if(!empty_string(command)) {
        poll_command_data(gobj);
    } else {
        poll_stats_data(gobj);
    }
    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *                          FSM
 ***************************************************************************/
/*---------------------------------------------*
 *          Global methods table
 *---------------------------------------------*/
PRIVATE const GMETHODS gmt = {
    .mt_create      = mt_create,
    .mt_destroy     = mt_destroy,
    .mt_start       = mt_start,
    .mt_stop        = mt_stop,
    .mt_writing     = mt_writing,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_YSTATS);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/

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

    /*------------------------*
     *      States
     *------------------------*/
    ev_action_t st_disconnected[] = {
        {EV_ON_TOKEN,           ac_on_token,                0},
        {EV_ON_OPEN,            ac_on_open,                 ST_CONNECTED},
        {EV_ON_CLOSE,           ac_on_close,                0},
        {EV_ON_ID_NAK,          ac_on_close,                0},
        {EV_ON_OPEN_ERROR,      ac_on_close,                0}, // cannot connect / id NAK drop
        {EV_STOPPED,            0,                          0},
        {0,0,0}
    };

    ev_action_t st_connected[] = {
        {EV_MT_COMMAND_ANSWER,  ac_stats,                   0},
        {EV_MT_STATS_ANSWER,    ac_stats,                   0},
        // {EV_ON_STATS,           ac_stats,                   0},
        {EV_ON_CLOSE,           ac_on_close,                ST_DISCONNECTED},
        {EV_TIMEOUT,            ac_timeout,                 0},
        {EV_STOPPED,            0,                          0},
        {0,0,0}
    };

    states_t states[] = {
        {ST_DISCONNECTED,       st_disconnected},
        {ST_CONNECTED,          st_connected},
        {0, 0}
    };

    /*------------------------*
     *      Events
     *------------------------*/
    event_type_t event_types[] = {
        {EV_MT_COMMAND_ANSWER,  EVF_PUBLIC_EVENT},
        {EV_MT_STATS_ANSWER,    EVF_PUBLIC_EVENT},
        // {EV_ON_STATS,           EVF_PUBLIC_EVENT},
        {EV_ON_TOKEN,           0},
        {EV_ON_OPEN,            0},
        {EV_ON_CLOSE,           0},
        {EV_ON_ID_NAK,          0},
        {EV_ON_OPEN_ERROR,      0},
        {EV_TIMEOUT,            0},
        {EV_STOPPED,            0},
        {NULL, 0}
    };

    /*----------------------------------------*
     *          Register GClass
     *----------------------------------------*/
    __gclass__ = gclass_create(
        gclass_name,
        event_types,
        states,
        &gmt,
        0,  // Local methods table (LMT)
        attrs_table,
        sizeof(PRIVATE_DATA),
        0,  // Authorization table
        0,  // Command table
        s_user_trace_level,
        0   // GClass flags
    );
    if(!__gclass__) {
        return -1;
    }

    return 0;
}

/***************************************************************************
 *          Public access
 ***************************************************************************/
PUBLIC int register_c_ystats(void)
{
    return create_gclass(C_YSTATS);
}
