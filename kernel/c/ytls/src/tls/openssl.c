/***********************************************************************
 *          OPENSSL.C
 *
 *          OpenSSL-specific code for the TLS/SSL layer
 *
 *          Copyright (c) 2018 Niyamaka.
 *          Copyright (c) 2024-2026, ArtGins.
 *          All Rights Reserved.
 *
 *          The socket is not OpenSSL's: a connection is a pair of memory
 *          BIOs between the transport (c_tcp) and the SSL object. What
 *          arrives from the peer is written into the read BIO and taken
 *          out of SSL_read() in the clear; what the yuno sends goes into
 *          SSL_write() and is taken, encrypted, out of the write BIO for
 *          the transport to send. The handshake runs through the same two
 *          BIOs.
 *
 *            peer --> rbio (encrypted) --> SSL --> SSL_read()  --> yuno
 *            peer <-- wbio (encrypted) <-- SSL <-- SSL_write() <-- yuno
 ***********************************************************************/
#include <yuneta_config.h>
// #define CONFIG_HAVE_OPENSSL // TODO TEST remove

#ifdef CONFIG_HAVE_OPENSSL

#define OPENSSL_API_COMPAT 30100
#include <openssl/ssl.h>
#include <openssl/engine.h>
#include <openssl/err.h>
#include <openssl/bn.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <errno.h>
#include <time.h>

#include <kwid.h>
#include <helpers.h>
#include "../ytls.h"
#include "openssl.h"

/***************************************************************
 *              Constants
 ***************************************************************/
#define PEER_LOG_INTERVAL_MS (10*1000)  // one "TLS handshake rejected" per interval, with the count of the rest
#define DEFAULT_CIPHERS "HIGH:!aNULL:!kRSA:!PSK:!SRP:!MD5:!RC4"

/***************************************************************
 *              Structures
 ***************************************************************/
typedef struct handshake_log_s {
    uint64_t t_next;        // msectimer: no "TLS handshake rejected" before it
    json_int_t suppressed;  // not written since the last one
} handshake_log_t;

typedef struct ytls_s {
    api_tls_t *api_tls;     // HACK must be the first item
    BOOL server;
    SSL_CTX *ctx;
    BOOL trace_tls;
    size_t rx_buffer_size;
    char ssl_server_name[256]; // Server name for SNI (client-side TLS only)
    /*
     *  Of the context, not of one session: a peer that opens many
     *  connections and fails each handshake is one cause, and a listener's
     *  count is not another's. A client's is the process's (see
     *  clients_handshake_log)
     */
    handshake_log_t own_handshake_log;  // a server's
    handshake_log_t *handshake_log;     // its own, or clients_handshake_log
    hgobj gobj;
} ytls_t;

/*
 *  A call in progress that hands control to the owner (a callback) may see
 *  the session freed inside it: the owner's connection ends there. Each such
 *  call keeps a marker on its stack, the markers of the calls in progress
 *  are chained (they nest: decrypt -> handshake -> flush of encrypted data),
 *  and free_secure_filter() clears them all, so every caller learns it on
 *  its way out (-2222) without touching the session again.
 */
typedef struct alive_s {
    BOOL alive;
    struct alive_s *prev;
} alive_t;

typedef struct sskt_s {
    ytls_t *ytls;
    SSL *ssl;
    //BIO *internal_bio, *network_bio;
    BIO *rbio; /* SSL reads from, we write to. */
    BIO *wbio; /* SSL writes to, we read from. */
    BOOL handshake_informed;
    int (*on_handshake_done_cb)(void *user_data, int error);
    int (*on_clear_data_cb)(void *user_data, gbuffer_t *gbuf);
    int (*on_encrypted_data_cb)(void *user_data, gbuffer_t *gbuf);
    void *user_data;
    char last_error[256];
    unsigned long error; // holds ERR_get_error() (unsigned long per OpenSSL API)
    alive_t *alive; // the markers of the calls in progress that hand control to the owner
    char peername[64]; // Set by the transport via set_peer_name(), for self-contained logs ("" if unset)
    char sockname[64];
} sskt_t;

/*
 *  Where flush_clear_data() reads: one buffer for the whole process (a yuno
 *  has no threads), grown to the largest rx_buffer_size asked, freed with
 *  the last ytls. See get_rx_scratch().
 */
PRIVATE char *rx_scratch = NULL;
PRIVATE size_t rx_scratch_size = 0;
PRIVATE size_t ytls_count = 0;

/*
 *  The window of "TLS handshake rejected" of the CLIENT contexts: one for
 *  the process. C_TCP makes a context at each start of a client, so a
 *  client that connects again and again (an IdP client, per request) had a
 *  window per connection in 7.30.20, and a bad certificate wrote a line per
 *  connection. A server context (a listener) keeps its own.
 */
PRIVATE handshake_log_t clients_handshake_log = {0};

/***************************************************************
 *              Prototypes
 ***************************************************************/
PRIVATE char *get_rx_scratch(size_t size);
PRIVATE int flush_clear_data(sskt_t *sskt);

/***************************************************************
 *              Api
 ***************************************************************/
PRIVATE hytls init(
    hgobj gobj,
    json_t *jn_config,  // not owned
    BOOL server
);
PRIVATE void cleanup(hytls ytls);
PRIVATE void say_suppressed_handshakes(ytls_t *ytls, BOOL at_end);
PRIVATE int reload_certificates(hytls ytls, json_t *jn_config);
PRIVATE json_t *get_cert_info(hytls ytls);
PRIVATE json_t *get_peer_cert_info(hsskt sskt);
PRIVATE json_t *read_cert_file(hgobj gobj, const char *path);
PRIVATE json_t *read_key_file(hgobj gobj, const char *path);
PRIVATE const char *version(hytls ytls);
PRIVATE hsskt new_secure_filter(
    hytls ytls,
    int (*on_handshake_done_cb)(void *user_data, int error),
    int (*on_clear_data_cb)(void *user_data, gbuffer_t *gbuf),
    int (*on_encrypted_data_cb)(void *user_data, gbuffer_t *gbuf),
    void *user_data
);
PRIVATE void shutdown_sskt(hsskt sskt);
PRIVATE void free_secure_filter(hsskt sskt);
PRIVATE int do_handshake(hsskt sskt);
PRIVATE int flush_encrypted_data(sskt_t *sskt);
PRIVATE int encrypt_data(hsskt sskt, gbuffer_t *gbuf);
PRIVATE int decrypt_data(hsskt sskt, gbuffer_t *gbuf);
PRIVATE const char *last_error(hsskt sskt);
PRIVATE void set_trace(hsskt sskt, BOOL set);
PRIVATE int flush(hsskt sskt);
PRIVATE void set_peer_name(hsskt sskt, const char *peername, const char *sockname);

PRIVATE api_tls_t api_tls = {
    "OPENSSL",
    init,
    cleanup,
    reload_certificates,
    get_cert_info,
    version,
    new_secure_filter,
    free_secure_filter,
    do_handshake,
    encrypt_data,
    decrypt_data,
    last_error,
    set_trace,
    flush,
    shutdown_sskt,
    set_peer_name,
    get_peer_cert_info,
    read_cert_file,
    read_key_file
};

/***************************************************************************
 *
 ***************************************************************************/
static const char *ssl_msg_type(int ssl_ver, int msg)
{
    if(ssl_ver == SSL3_VERSION_MAJOR) {
        switch(msg) {
            case SSL3_MT_HELLO_REQUEST:
                return "Hello request";
            case SSL3_MT_CLIENT_HELLO:
                return "Client hello";
            case SSL3_MT_SERVER_HELLO:
                return "Server hello";
            case SSL3_MT_NEWSESSION_TICKET:
                return "Newsession Ticket";
            case SSL3_MT_CERTIFICATE:
                return "Certificate";
            case SSL3_MT_SERVER_KEY_EXCHANGE:
                return "Server key exchange";
            case SSL3_MT_CLIENT_KEY_EXCHANGE:
                return "Client key exchange";
            case SSL3_MT_CERTIFICATE_REQUEST:
                return "Request CERT";
            case SSL3_MT_SERVER_DONE:
                return "Server finished";
            case SSL3_MT_CERTIFICATE_VERIFY:
                return "CERT verify";
            case SSL3_MT_FINISHED:
                return "Finished";
            case SSL3_MT_CERTIFICATE_STATUS:
                return "Certificate Status";
            case SSL3_MT_ENCRYPTED_EXTENSIONS:
                return "Encrypted Extensions";
            case SSL3_MT_END_OF_EARLY_DATA:
                return "End of early data";
            case SSL3_MT_KEY_UPDATE:
                return "Key update";
            case SSL3_MT_NEXT_PROTO:
                return "Next protocol";
            case SSL3_MT_MESSAGE_HASH:
                return "Message hash";
        }
    }
    return "Unknown";
}

static const char *tls_rt_type(int type)
{
    switch(type) {
    case SSL3_RT_HEADER:
        return "TLS header";
    case SSL3_RT_CHANGE_CIPHER_SPEC:
        return "TLS change cipher";
    case SSL3_RT_ALERT:
        return "TLS alert";
    case SSL3_RT_HANDSHAKE:
        return "TLS handshake";
    case SSL3_RT_APPLICATION_DATA:
        return "TLS app data";
    default:
        return "TLS Unknown";
    }
}

/*
 *  Our callback from the SSL/TLS layers.
 *  Taken from curl, under its license (see THIRD-PARTY-NOTICES)
 */
PRIVATE void ssl_tls_trace(
    int direction,
    int ssl_ver,
    int content_type,
    const void *buf,
    size_t len,
    SSL *ssl,
    void *userp
)
{
    hgobj gobj = 0;
    char unknown[32];
    const char *verstr = NULL;

    switch(ssl_ver) {
    case SSL2_VERSION:
        verstr = "SSLv2";
        break;
    case SSL3_VERSION:
        verstr = "SSLv3";
        break;
    case TLS1_VERSION:
        verstr = "TLSv1.0";
        break;
    case TLS1_1_VERSION:
        verstr = "TLSv1.1";
        break;
    case TLS1_2_VERSION:
        verstr = "TLSv1.2";
        break;
    case TLS1_3_VERSION:
        verstr = "TLSv1.3";
        break;
    case 0:
        break;
    default:
        snprintf(unknown, sizeof(unknown), "(%x)", ssl_ver);
        verstr = unknown;
        break;
    }

    /* Log progress for interesting records only (like Handshake or Alert), skip
     * all raw record headers (content_type == SSL3_RT_HEADER or ssl_ver == 0).
     * For TLS 1.3, skip notification of the decrypted inner Content Type.
     */
    if(ssl_ver
#ifdef SSL3_RT_INNER_CONTENT_TYPE
         && content_type != SSL3_RT_INNER_CONTENT_TYPE
#endif
        ) {
        const char *msg_name, *tls_rt_name;
        int msg_type;

        /* the info given when the version is zero is not that useful for us */

        ssl_ver >>= 8; /* check the upper 8 bits only below */

        /* SSLv2 doesn't seem to have TLS record-type headers, so OpenSSL
         * always pass-up content-type as 0. But the interesting message-type
         * is at 'buf[0]'.
         */
        if(ssl_ver == SSL3_VERSION_MAJOR && content_type)
            tls_rt_name = tls_rt_type(content_type);
        else
            tls_rt_name = "";

        if(content_type == SSL3_RT_CHANGE_CIPHER_SPEC) {
            msg_type = *(char *)buf;
            msg_name = "Change cipher spec";
        }
        else if(content_type == SSL3_RT_ALERT) {
            msg_type = (((char *)buf)[0] << 8) + ((char *)buf)[1];
            msg_name = SSL_alert_desc_string_long(msg_type);
        }
        else {
            msg_type = *(char *)buf;
            msg_name = ssl_msg_type(ssl_ver, msg_type);
        }

        gobj_trace_msg(gobj, "%s (%s), %s, %s (%d), userp %p, len %zu",
            verstr, direction?"OUT":"IN",
            tls_rt_name, msg_name, msg_type, userp, len
        );
    } else {
        gobj_trace_msg(gobj, "%s ssl_ver %d, content_type %d, userp %p, len %zu",
            direction?"OUT":"IN", ssl_ver, content_type, userp, len
        );
    }
}

/***************************************************************************
 *  Verify callbacks. Both log the chain error (no silent verify failures).
 *  The strict one (REQUIRED) propagates preverify_ok so a bad cert aborts the
 *  handshake; the tolerant one (OPTIONAL) returns 1 so the handshake completes
 *  and the failure is surfaced post-handshake via SSL_get_verify_result().
 ***************************************************************************/
PRIVATE void log_chain_verify_error(X509_STORE_CTX *x509_ctx)
{
    int err = X509_STORE_CTX_get_error(x509_ctx);
    if(err == X509_V_OK) {
        return;
    }
    gobj_log_warning(0, 0,
        "function",     "%s", "ytls_verify_callback",
        "msgset",       "%s", MSGSET_OPENSSL,
        "msg",          "%s", "TLS peer certificate chain verify error",
        "error",        "%s", X509_verify_cert_error_string(err),
        "depth",        "%d", X509_STORE_CTX_get_error_depth(x509_ctx),
        NULL
    );
}
PRIVATE int verify_cb_strict(int preverify_ok, X509_STORE_CTX *x509_ctx)
{
    if(!preverify_ok) {
        log_chain_verify_error(x509_ctx);
    }
    return preverify_ok;
}
PRIVATE int verify_cb_tolerant(int preverify_ok, X509_STORE_CTX *x509_ctx)
{
    if(!preverify_ok) {
        log_chain_verify_error(x509_ctx);
    }
    return 1;   /* tolerate; reported via SSL_get_verify_result() post-handshake */
}

/*
 *  "request" (a server only): the client's certificate is asked for and
 *  taken as it comes, its chain neither verified nor reported. The owner
 *  pins it (spki_sha256 in peer_cert): a self-signed certificate is the
 *  point, so a chain error is no news.
 */
PRIVATE int verify_cb_request(int preverify_ok, X509_STORE_CTX *x509_ctx)
{
    return 1;
}

/***************************************************************************
 *  Build a fully-configured SSL_CTX from jn_config.
 *
 *  Returns a new SSL_CTX * (refcount=1) on success, or NULL on failure,
 *  with the ERROR of its cause. Never fatal, for a server too: a server
 *  whose certificate, key or trusted certificate cannot be loaded gets no
 *  context, and its owner degrades that listener -- the yuno goes on
 *  (C_TCP_S does not listen, and tries again). Up to 7.30.17 a server
 *  exited the yuno with code 0 at its first init (LOG_OPT_EXIT_ZERO): an
 *  agent without its pair died, and on a sealed node only SSH could fix it.
 *  A hot reload that fails keeps the previous context (its caller's).
 ***************************************************************************/
PRIVATE SSL_CTX *build_ssl_ctx(
    hgobj gobj,
    json_t *jn_config,
    BOOL server,
    BOOL trace_tls,
    void *trace_arg
)
{
    const SSL_METHOD *method = server ? TLS_server_method() : TLS_client_method();
    SSL_CTX *ctx = SSL_CTX_new(method);
    if(!ctx) {
        unsigned long err = ERR_get_error();
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_OPENSSL,
            "msg",          "%s", "SSL_CTX_new() FAILED",
            "error",        "%s", ERR_error_string(err, NULL),
            NULL
        );
        return NULL;
    }

    SSL_CTX_set_options(ctx, SSL_OP_SINGLE_DH_USE);
    SSL_CTX_clear_options(ctx, SSL_OP_NO_SSLv2|SSL_OP_NO_SSLv3|SSL_OP_NO_TLSv1);

    /*
     *  Protocol floor. Secure-by-default: when "ssl_min_version" is unset the
     *  floor is TLS1.2 (matches the mbedTLS backend, which cannot go lower).
     *  The knob can RAISE it (TLS1.3) or, for legacy IoT gates that need it,
     *  LOWER it to SSLv3 / TLS1.0 (alias TLS1) / TLS1.1 — paired with an
     *  ssl_ciphers "@SECLEVEL=0" so OpenSSL actually negotiates the old suite.
     *  A floor below TLS1.2 is an explicit, auditable downgrade and is logged
     *  (yuneta "no silent permissive defaults"); and any peer rejected by the
     *  floor leaves a trace in do_handshake() below.
     *  Accepts: SSLv3, TLS1.0 (alias TLS1), TLS1.1, TLS1.2, TLS1.3.
     */
    int min_proto_version = TLS1_2_VERSION;
    const char *ssl_min_version = kw_get_str(gobj, jn_config, "ssl_min_version", "", 0);
    if(!empty_string(ssl_min_version)) {
        if(strcasecmp(ssl_min_version, "SSLv3")==0) {
            min_proto_version = SSL3_VERSION;
        } else if(strcasecmp(ssl_min_version, "TLS1.0")==0 ||
                  strcasecmp(ssl_min_version, "TLS1")==0) {
            min_proto_version = TLS1_VERSION;
        } else if(strcasecmp(ssl_min_version, "TLS1.1")==0) {
            min_proto_version = TLS1_1_VERSION;
        } else if(strcasecmp(ssl_min_version, "TLS1.2")==0) {
            min_proto_version = TLS1_2_VERSION;
        } else if(strcasecmp(ssl_min_version, "TLS1.3")==0) {
            min_proto_version = TLS1_3_VERSION;
        } else {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_OPENSSL,
                "msg",          "%s", "Unknown ssl_min_version, keeping TLS1.2 floor",
                "ssl_min_version", "%s", ssl_min_version,
                NULL
            );
        }
    }
    if(min_proto_version != 0 && min_proto_version < TLS1_2_VERSION) {
        /*
         *  Explicit legacy downgrade. Make the gate enumerable in the logs so
         *  the reduced-security surface is auditable (not silent).
         */
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_OPENSSL,
            "msg",          "%s", "TLS gate configured with a legacy floor below TLS1.2 (IoT-compat downgrade)",
            "ssl_min_version", "%s", ssl_min_version,
            "server",       "%d", server?1:0,
            NULL
        );
    }
    SSL_CTX_set_min_proto_version(ctx, min_proto_version);
    SSL_CTX_set_max_proto_version(ctx, TLS1_3_VERSION);

    /*
     *  TLS renegotiation. Secure-by-default: DISABLED (closes the
     *  renegotiation-based DoS/abuse surface; TLS1.3 has no renegotiation at
     *  all). The "ssl_disable_renegotiation" knob defaults to true now; set it
     *  to false to re-enable renegotiation on a gate that genuinely needs it —
     *  that is an explicit, auditable downgrade and is logged (yuneta "no
     *  silent" norm).
     */
    if(kw_get_bool(gobj, jn_config, "ssl_disable_renegotiation", 1, 0)) {
        SSL_CTX_set_options(ctx, SSL_OP_NO_RENEGOTIATION);
    } else {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_OPENSSL,
            "msg",          "%s", "TLS renegotiation explicitly enabled (DoS/abuse surface)",
            "server",       "%d", server?1:0,
            NULL
        );
    }

    SSL_CTX_set_read_ahead(ctx, 1);

    if(trace_tls) {
        SSL_CTX_set_msg_callback(ctx, ssl_tls_trace);
        SSL_CTX_set_msg_callback_arg(ctx, trace_arg);
    }

    const char *ssl_certificate = kw_get_str(gobj,
        jn_config, "ssl_certificate", "", server?KW_REQUIRED:0
    );
    const char *ssl_certificate_key = kw_get_str(gobj,
        jn_config, "ssl_certificate_key", "", server?KW_REQUIRED:0
    );
    const char *ssl_ciphers = kw_get_str(gobj, jn_config, "ssl_ciphers", DEFAULT_CIPHERS, 0);
    const char *ssl_trusted_certificate = kw_get_str(gobj,
        jn_config, "ssl_trusted_certificate", "", 0
    );
    /*
     *  Default 2: the minimal verification path against a public CA is
     *  leaf(0) -> intermediate(1) -> root(2), so depth 1 rejects every
     *  normal modern chain as X509_V_ERR_CERT_CHAIN_TOO_LONG. 2 is the
     *  de-facto floor; raise it for cross-signed / extra-intermediate chains.
     */
    int ssl_verify_depth = kw_get_int(gobj, jn_config, "ssl_verify_depth", 2, 0);

    /*
     *  A list that selects no cipher of TLS 1.2 is set anyway (OpenSSL): the
     *  context speaks TLS 1.3 only. One that cannot be parsed leaves the list
     *  of OpenSSL, which is wider than the default here.
     */
    if(SSL_CTX_set_cipher_list(ctx, ssl_ciphers)!=1) {
        unsigned long err = ERR_get_error();
        BOOL no_match = ERR_GET_REASON(err)==SSL_R_NO_CIPHER_MATCH;
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_OPENSSL,
            "msg",          "%s", no_match?
                "ssl_ciphers selects no cipher of TLS 1.2: only TLS 1.3 connects" :
                "Cannot parse ssl_ciphers, using the default list",
            "error",        "%s", ERR_error_string(err, NULL),
            "ssl_ciphers",  "%s", ssl_ciphers,
            NULL
        );
        ERR_clear_error();
        if(!no_match) {
            SSL_CTX_set_cipher_list(ctx, DEFAULT_CIPHERS);
        }
    }

    /*
     *  The server always has its certificate. A client has one when it is
     *  given (mutual TLS: the server asks it and verifies it), as in the
     *  mbedTLS backend. One that cannot be loaded is refused (NULL), never
     *  fatal: a client's connection fails, a server's listener degrades.
     */
    if(server || !empty_string(ssl_certificate)) {
        if(SSL_CTX_use_certificate_chain_file(ctx, ssl_certificate)!=1) {
            unsigned long err = ERR_get_error();
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_OPENSSL,
                "msg",          "%s", "SSL_CTX_use_certificate_chain_file() FAILED",
                "error",        "%s", ERR_error_string(err, NULL),
                "cert",         "%s", ssl_certificate,
                NULL
            );
            ERR_clear_error();
            SSL_CTX_free(ctx);
            return NULL;
        }
        if(SSL_CTX_use_PrivateKey_file(ctx, ssl_certificate_key, SSL_FILETYPE_PEM)!=1) {
            unsigned long err = ERR_get_error();
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_OPENSSL,
                "msg",          "%s", "SSL_CTX_use_PrivateKey_file() FAILED",
                "error",        "%s", ERR_error_string(err, NULL),
                "cert",         "%s", ssl_certificate_key,
                NULL
            );
            ERR_clear_error();
            SSL_CTX_free(ctx);
            return NULL;
        }

        /* Sanity-check: private key must match certificate. */
        if(SSL_CTX_check_private_key(ctx) != 1) {
            unsigned long err = ERR_get_error();
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_OPENSSL,
                "msg",          "%s", "SSL_CTX_check_private_key() FAILED: key does not match cert",
                "error",        "%s", ERR_error_string(err, NULL),
                "cert",         "%s", ssl_certificate,
                "cert_key",     "%s", ssl_certificate_key,
                NULL
            );
            ERR_clear_error();
            SSL_CTX_free(ctx);
            return NULL;
        }

        /* Certificate/key ops may leave non-fatal entries in the error queue. */
        ERR_clear_error();
    }
    /* (client SNI is per-connection: applied on the SSL object in
     *  new_secure_filter(), not here on the SSL_CTX.) */

    /*
     *  Peer verification (both client and server). Computed default mirrors
     *  the mbedTLS backend:
     *    - no CA configured -> NONE     (preserves historical behavior; IoT /
     *                                    self-signed / PSK keep working)
     *    - server + CA      -> OPTIONAL (request + verify the client cert if
     *                                    presented; tolerate absent)
     *    - client + CA      -> REQUIRED (validate the server cert + hostname;
     *                                    closes the MITM hole)
     *  The "ssl_verify_mode" knob (required/optional/none) overrides; an
     *  optional "ssl_use_system_ca" bool adds the OS trust store. Nothing is
     *  silent: a tolerated failure (OPTIONAL) is logged in do_handshake() via
     *  SSL_get_verify_result(), a rejected one by the verify callback, and a
     *  client left unverified is logged here. Hostname is checked
     *  per-connection in new_secure_filter() (SSL_set1_host).
     */
    {
        BOOL use_system_ca = kw_get_bool(gobj, jn_config, "ssl_use_system_ca", 0, 0);
        BOOL has_ca = !empty_string(ssl_trusted_certificate) || use_system_ca;

        int vmode; /* 0=NONE 1=OPTIONAL 2=REQUIRED 3=REQUEST */
        const char *ssl_verify_mode = kw_get_str(gobj, jn_config, "ssl_verify_mode", "", 0);
        if(!empty_string(ssl_verify_mode)) {
            if(strcasecmp(ssl_verify_mode, "none")==0) {
                vmode = 0;
            } else if(strcasecmp(ssl_verify_mode, "optional")==0) {
                vmode = 1;
            } else if(strcasecmp(ssl_verify_mode, "required")==0) {
                vmode = 2;
            } else if(strcasecmp(ssl_verify_mode, "request")==0 && server) {
                vmode = 3;
            } else if(strcasecmp(ssl_verify_mode, "request")==0) {
                gobj_log_error(gobj, 0,
                    "function",         "%s", __FUNCTION__,
                    "msgset",           "%s", MSGSET_OPENSSL,
                    "msg",              "%s", "ssl_verify_mode 'request' is of a server: a client always verifies",
                    NULL
                );
                SSL_CTX_free(ctx);
                return NULL;
            } else {
                vmode = has_ca ? (server ? 1 : 2) : 0;
                gobj_log_error(gobj, 0,
                    "function",         "%s", __FUNCTION__,
                    "msgset",           "%s", MSGSET_OPENSSL,
                    "msg",              "%s", "Unknown ssl_verify_mode, keeping computed default",
                    "ssl_verify_mode",  "%s", ssl_verify_mode,
                    NULL
                );
            }
        } else {
            vmode = has_ca ? (server ? 1 : 2) : 0;
        }

        if(server && vmode != 0) {
            /*
             *  A server that verifies its clients resumes no session: no
             *  session cache, no tickets. OpenSSL refuses to resume a
             *  session of a context that verifies and has no session id
             *  context (a fatal alert: "session id context uninitialized"),
             *  while it goes on sending the tickets: up to 7.33.0 a client
             *  that kept one (a browser, Python, curl, another OpenSSL)
             *  had its next connection aborted, and each one after it
             *  while it kept offering the ticket. Setting a session id
             *  context would resume instead, and a resumed handshake runs
             *  no verify callback: a client certificate that expired, or
             *  whose CA was replaced at a reload, would go on entering
             *  until its ticket expires. So each connection of a verifying
             *  server is a full handshake. A server that does not verify
             *  resumes as always.
             */
            SSL_CTX_set_session_cache_mode(ctx, SSL_SESS_CACHE_OFF);
            SSL_CTX_set_options(ctx, SSL_OP_NO_TICKET);
            SSL_CTX_set_num_tickets(ctx, 0);
        }

        if(!server && vmode == 1) {
            /*
             *  "optional" is of a server (ask for the certificate of the
             *  client, take a client without one). In a client it verifies
             *  and then accepts whatever the server shows: no more than
             *  "none", so it is refused as "none" is below, unless
             *  ssl_allow_insecure_client says the risk is taken; then it
             *  is said here, once per context.
             */
            if(!kw_get_bool(gobj, jn_config, "ssl_allow_insecure_client", 0, 0)) {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_OPENSSL,
                    "msg",          "%s", "TLS client refused: ssl_verify_mode 'optional' accepts a server certificate that does not verify. Set 'required' (recommended), or ssl_allow_insecure_client=true to accept the MITM risk",
                    NULL
                );
                SSL_CTX_free(ctx);
                return NULL;
            }
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_OPENSSL,
                "msg",          "%s", "TLS client with ssl_verify_mode 'optional': a server certificate that does not verify is ACCEPTED (MITM surface): set 'required'",
                NULL
            );
        }

        if(vmode == 3) {
            SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, verify_cb_request);
        } else if(vmode != 0) {
            SSL_CTX_set_verify_depth(ctx, ssl_verify_depth);
            if(!empty_string(ssl_trusted_certificate)) {
                if(SSL_CTX_load_verify_locations(ctx, ssl_trusted_certificate, NULL)!=1) {
                    /*
                     *  As the own certificate above: a client whose trusted
                     *  certificate cannot be loaded fails its connection, a
                     *  server's listener degrades, never the yuno. Up to
                     *  7.30.3 a client exited the yuno -- an agent without
                     *  the file of its controlcenter link died --, and up to
                     *  7.30.17 a server did.
                     */
                    unsigned long err = ERR_get_error();
                    gobj_log_error(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_OPENSSL,
                        "msg",          "%s", "SSL_CTX_load_verify_locations() FAILED",
                        "error",        "%s", ERR_error_string(err, NULL),
                        "cert",         "%s", ssl_trusted_certificate,
                        NULL
                    );
                    ERR_clear_error();
                    SSL_CTX_free(ctx);
                    return NULL;
                }
            }
            if(use_system_ca) {
                /*
                 *  Portable system trust: probe the well-known CA bundle files
                 *  across distros and load the first one found. A fully-static
                 *  binary does NOT inherit the host OPENSSLDIR / SSL_CERT_FILE,
                 *  so SSL_CTX_set_default_verify_paths() loads an empty store
                 *  and a perfectly valid public cert fails to verify. Fall back
                 *  to the default paths for dynamic builds / hosts where they
                 *  are correct.
                 */
                const char *ca_bundle = ytls_get_system_ca_bundle();
                int loaded = ca_bundle &&
                    SSL_CTX_load_verify_locations(ctx, ca_bundle, NULL)==1;
                if(!loaded) {
                    SSL_CTX_set_default_verify_paths(ctx);
                    gobj_log_warning(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_OPENSSL,
                        "msg",          "%s", "ssl_use_system_ca: no portable CA bundle loaded, using default verify paths",
                        "probed",       "%s", ca_bundle?ca_bundle:"(none found)",
                        NULL
                    );
                }
            }
            ERR_clear_error();

            int vflags = SSL_VERIFY_PEER;
            if(vmode==2 && server) {
                vflags |= SSL_VERIFY_FAIL_IF_NO_PEER_CERT;
            }
            SSL_CTX_set_verify(ctx, vflags, (vmode==1) ? verify_cb_tolerant : verify_cb_strict);
        } else {
            /*
             *  vmode==0 -> SSL_VERIFY_NONE. For a CLIENT this means the server
             *  certificate is never validated = a standing MITM hole. Fail
             *  closed by default (soft failure: return NULL so the connection
             *  is refused but the yuno stays up); an embedder that genuinely
             *  needs an unverified client (self-signed / PSK / IoT bring-up)
             *  must opt in explicitly with ssl_allow_insecure_client=true.
             *  Servers with no CA legitimately accept anonymous clients and
             *  are unaffected.
             */
            if(!server && !kw_get_bool(gobj, jn_config, "ssl_allow_insecure_client", 0, 0)) {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_OPENSSL,
                    "msg",          "%s", "TLS client refused: no server-certificate validation. Set ssl_trusted_certificate / ssl_use_system_ca (recommended), or ssl_allow_insecure_client=true to accept the MITM risk",
                    NULL
                );
                SSL_CTX_free(ctx);
                return NULL;
            }
            SSL_CTX_set_verify(ctx, SSL_VERIFY_NONE, NULL);
            if(!server) {
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_OPENSSL,
                    "msg",          "%s", "TLS client WITHOUT server-certificate validation (MITM surface): set ssl_trusted_certificate or ssl_use_system_ca",
                    NULL
                );
            }
        }
    }

    return ctx;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE hytls init(
    hgobj gobj,
    json_t *jn_config,  // not owned
    BOOL server
)
{
    /*--------------------------------*
     *      Alloc memory
     *--------------------------------*/
    ytls_t *ytls = GBMEM_MALLOC(sizeof(ytls_t));
    if(!ytls) {
        gobj_log_error(gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_MEMORY,
            "msg",              "%s", "no memory for sizeof(ytls_t)",
            "sizeof(ytls_t)",   "%d", sizeof(ytls_t),
            NULL
        );
        return 0;
    }

    ytls->api_tls = &api_tls;
    ytls->server = server;
    ytls->handshake_log = server? &ytls->own_handshake_log : &clients_handshake_log;
    ytls->gobj = gobj;
    ytls->trace_tls = kw_get_bool(gobj, jn_config, "trace_tls", 0, KW_WILD_NUMBER);
    ytls->rx_buffer_size = kw_get_int(gobj, jn_config, "rx_buffer_size", 32*1024, 0);
    snprintf(ytls->ssl_server_name, sizeof(ytls->ssl_server_name), "%s",
        kw_get_str(gobj, jn_config, "ssl_server_name", "", 0)
    );

    if(ytls->trace_tls) {
        gobj_log_debug(gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_INFO,
            "msg",              "%s", "OPENSSL: set trace TRUE",
            "ssl_server_name",  "%s", ytls->ssl_server_name,
            NULL
        );
    }

    /*--------------------------------*
     *      Build SSL_CTX
     *--------------------------------*/
    ytls->ctx = build_ssl_ctx(gobj, jn_config, server, ytls->trace_tls, ytls);
    if(!ytls->ctx) {
        // Error already logged: the cause, never fatal (a server too)
        GBMEM_FREE(ytls)
        return 0;
    }

    ytls_count++;
    return (hytls)ytls;
}

/***************************************************************************
 *  Hot-reload certificates: build a fresh SSL_CTX, atomically swap it in,
 *  and release our reference to the old one. Existing SSL objects keep the
 *  old context alive via their own reference (SSL_new() up-refs on creation,
 *  SSL_free() releases it) — so live connections are NOT disrupted.
 *
 *  On failure, the previous context is kept intact.
 ***************************************************************************/
PRIVATE int reload_certificates(hytls ytls_, json_t *jn_config)
{
    ytls_t *ytls = ytls_;
    if(!ytls) {
        return -1;
    }
    hgobj gobj = ytls->gobj;

    BOOL trace_tls = kw_get_bool(gobj, jn_config, "trace_tls", ytls->trace_tls, KW_WILD_NUMBER);

    SSL_CTX *new_ctx = build_ssl_ctx(gobj, jn_config, ytls->server, trace_tls, ytls);
    if(!new_ctx) {
        gobj_log_error(gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_OPENSSL,
            "msg",              "%s", "reload_certificates FAILED: keeping previous SSL_CTX",
            "ssl_server_name",  "%s", ytls->ssl_server_name,
            NULL
        );
        return -1;
    }

    SSL_CTX *old_ctx = ytls->ctx;
    ytls->ctx = new_ctx;
    ytls->trace_tls = trace_tls;

    if(old_ctx) {
        SSL_CTX_free(old_ctx);  // refcount--; live SSL objects keep it alive
    }

    gobj_log_info(gobj, 0,
        "function",         "%s", __FUNCTION__,
        "msgset",           "%s", MSGSET_INFO,
        "msg",              "%s", "TLS certificates reloaded",
        "ssl_server_name",  "%s", ytls->ssl_server_name,
        NULL
    );
    return 0;
}

/***************************************************************************
 *  Convert an OpenSSL ASN1_TIME to Unix time_t.
 *  Returns 0 on failure.
 ***************************************************************************/
PRIVATE time_t asn1_time_to_unix(const ASN1_TIME *t)
{
    if(!t) {
        return 0;
    }
    struct tm tm;
    memset(&tm, 0, sizeof(tm));
    if(ASN1_TIME_to_tm(t, &tm) != 1) {
        return 0;
    }
    /* ASN1_TIME_to_tm fills tm in UTC; use timegm to avoid TZ shift. */
    return timegm(&tm);
}

/***************************************************************************
 *  A text of a certificate as utf8, or FALSE: one that does not convert,
 *  or that holds a NUL (a name cut there would be another name)
 ***************************************************************************/
PRIVATE BOOL asn1_string_to_text(const ASN1_STRING *as, char *bf, size_t bfsize)
{
    unsigned char *utf8 = NULL;
    int len = ASN1_STRING_to_UTF8(&utf8, as);
    if(len < 0 || !utf8) {
        return FALSE;
    }
    BOOL ok = (size_t)len < bfsize && strlen((const char *)utf8) == (size_t)len;
    if(ok) {
        memcpy(bf, utf8, (size_t)len);
        bf[len] = 0;
    }
    OPENSSL_free(utf8);
    return ok;
}

/***************************************************************************
 *  subject, issuer, cn, dns_names, not_before, not_after, serial of a
 *  certificate
 ***************************************************************************/
PRIVATE json_t *cert_info(X509 *cert)
{
    json_t *info = json_object();

    /* Subject / issuer as one-line DN. */
    char buf[512];
    X509_NAME *sn = X509_get_subject_name(cert);
    if(sn) {
        X509_NAME_oneline(sn, buf, sizeof(buf));
        json_object_set_new(info, "subject", json_string(buf));

        int idx = X509_NAME_get_index_by_NID(sn, NID_commonName, -1);
        X509_NAME_ENTRY *entry = (idx >= 0)? X509_NAME_get_entry(sn, idx) : NULL;
        if(entry && asn1_string_to_text(X509_NAME_ENTRY_get_data(entry), buf, sizeof(buf))) {
            json_object_set_new(info, "cn", json_string(buf));
        }
    }
    X509_NAME *in = X509_get_issuer_name(cert);
    if(in) {
        X509_NAME_oneline(in, buf, sizeof(buf));
        json_object_set_new(info, "issuer", json_string(buf));
    }

    /* The DNS names of the subjectAltName. */
    json_t *dns_names = json_array();
    GENERAL_NAMES *sans = X509_get_ext_d2i(cert, NID_subject_alt_name, NULL, NULL);
    if(sans) {
        for(int i = 0; i < sk_GENERAL_NAME_num(sans); i++) {
            const GENERAL_NAME *gn = sk_GENERAL_NAME_value(sans, i);
            if(gn->type == GEN_DNS && asn1_string_to_text(gn->d.dNSName, buf, sizeof(buf))) {
                json_array_append_new(dns_names, json_string(buf));
            }
        }
        GENERAL_NAMES_free(sans);
    }
    json_object_set_new(info, "dns_names", dns_names);

    /* Validity window as Unix timestamps. */
    time_t nb = asn1_time_to_unix(X509_get0_notBefore(cert));
    time_t na = asn1_time_to_unix(X509_get0_notAfter(cert));
    json_object_set_new(info, "not_before", json_integer((json_int_t)nb));
    json_object_set_new(info, "not_after",  json_integer((json_int_t)na));

    /*
     *  sha256 of the public key (SPKI, DER), lowercase hex: what pins a
     *  self-signed certificate (the same as `openssl x509 -pubkey | openssl
     *  pkey -pubin -outform DER | sha256sum`)
     */
    unsigned char *spki = NULL;
    int spki_len = i2d_X509_PUBKEY(X509_get_X509_PUBKEY(cert), &spki);
    if(spki_len > 0 && spki) {
        unsigned char md[EVP_MAX_MD_SIZE];
        unsigned int md_len = 0;
        if(EVP_Digest(spki, (size_t)spki_len, md, &md_len, EVP_sha256(), NULL) == 1) {
            char hex[2*EVP_MAX_MD_SIZE + 1];
            for(unsigned int i = 0; i < md_len; i++) {
                snprintf(hex + 2*i, 3, "%02x", md[i]);
            }
            json_object_set_new(info, "spki_sha256", json_string(hex));
        }
        OPENSSL_free(spki);
    }

    /* Serial as uppercase hex. */
    ASN1_INTEGER *serial = X509_get_serialNumber(cert);
    if(serial) {
        BIGNUM *bn = ASN1_INTEGER_to_BN(serial, NULL);
        if(bn) {
            char *hex = BN_bn2hex(bn);
            if(hex) {
                json_object_set_new(info, "serial", json_string(hex));
                OPENSSL_free(hex);
            }
            BN_free(bn);
        }
    }

    return info;
}

/***************************************************************************
 *  Introspect the certificate currently loaded in ytls->ctx: the server's,
 *  or a client's own (mutual TLS). Caller owns the returned json_t; returns
 *  NULL when no cert is loaded (a client without one, or init failed).
 ***************************************************************************/
PRIVATE json_t *get_cert_info(hytls ytls_)
{
    ytls_t *ytls = ytls_;
    if(!ytls || !ytls->ctx) {
        return NULL;
    }

    X509 *cert = SSL_CTX_get0_certificate(ytls->ctx);
    if(!cert) {
        return NULL;
    }
    return cert_info(cert);
}

/***************************************************************************
 *  The certificate the peer of a connection presented, with "verified":
 *  its chain was verified against the CA. With SSL_VERIFY_NONE the verify
 *  result is X509_V_OK without any verification: not verified.
 ***************************************************************************/
PRIVATE json_t *get_peer_cert_info(hsskt sskt_)
{
    sskt_t *sskt = sskt_;
    if(!sskt || !sskt->ssl) {
        return NULL;
    }
    X509 *cert = SSL_get0_peer_certificate(sskt->ssl);
    if(!cert) {
        return NULL;
    }
    json_t *info = cert_info(cert);
    BOOL verified = (SSL_get_verify_mode(sskt->ssl) & SSL_VERIFY_PEER) &&
        SSL_get_verify_result(sskt->ssl) == X509_V_OK;
    json_object_set_new(info, "verified", json_boolean(verified));
    return info;
}

/***************************************************************************
 *  A key file is never read with a password: no prompt on a terminal
 ***************************************************************************/
PRIVATE int no_password_cb(char *buf, int size, int rwflag, void *u)
{
    (void)buf; (void)size; (void)rwflag; (void)u;
    return -1;
}

/***************************************************************************
 *  The text of the first error that OpenSSL queued, and the queue emptied
 ***************************************************************************/
PRIVATE const char *take_openssl_error(char *bf, size_t bfsize)
{
    unsigned long err = ERR_peek_error();
    if(err) {
        ERR_error_string_n(err, bf, bfsize);
    } else {
        snprintf(bf, bfsize, "%s", "no certificate or key found");
    }
    ERR_clear_error();
    return bf;
}

/***************************************************************************
 *  The certificates of a file: the fields of cert_info() for the first one,
 *  and how many were read. PEM (the blocks that are not a certificate are
 *  skipped, as mbedtls does) or else DER.
 ***************************************************************************/
PRIVATE json_t *read_cert_file(hgobj gobj, const char *path)
{
    ERR_clear_error();
    BIO *bio = BIO_new_file(path, "rb");
    if(!bio) {
        int errno_ = errno;
        ERR_clear_error();
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_OPENSSL,
            "msg",          "%s", "Cannot open the certificate file",
            "path",         "%s", path,
            "errno",        "%d", errno_,
            "serrno",       "%s", strerror(errno_),
            NULL
        );
        return NULL;
    }

    json_t *info = NULL;
    json_int_t count = 0;
    X509 *cert;
    while((cert = PEM_read_bio_X509(bio, NULL, no_password_cb, NULL)) != NULL) {
        if(!info) {
            info = cert_info(cert);
        }
        count++;
        X509_free(cert);
    }
    ERR_clear_error();  // the end of the file is queued as an error

    if(!info && BIO_reset(bio) == 0) {
        cert = d2i_X509_bio(bio, NULL);
        if(cert) {
            info = cert_info(cert);
            count = 1;
            X509_free(cert);
        }
    }
    BIO_free(bio);

    if(!info) {
        char error[256];
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_OPENSSL,
            "msg",          "%s", "No certificate in the file",
            "path",         "%s", path,
            "error",        "%s", take_openssl_error(error, sizeof(error)),
            NULL
        );
        return NULL;
    }

    json_object_set_new(info, "certs_in_file", json_integer(count));
    return info;
}

/***************************************************************************
 *  The sha256 of the public half (SPKI, DER) of a private key file, PEM or
 *  else DER. An encrypted key is not read.
 ***************************************************************************/
PRIVATE json_t *read_key_file(hgobj gobj, const char *path)
{
    ERR_clear_error();
    BIO *bio = BIO_new_file(path, "rb");
    if(!bio) {
        int errno_ = errno;
        ERR_clear_error();
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_OPENSSL,
            "msg",          "%s", "Cannot open the key file",
            "path",         "%s", path,
            "errno",        "%d", errno_,
            "serrno",       "%s", strerror(errno_),
            NULL
        );
        return NULL;
    }

    EVP_PKEY *pkey = PEM_read_bio_PrivateKey(bio, NULL, no_password_cb, NULL);
    if(!pkey && BIO_reset(bio) == 0) {
        ERR_clear_error();
        pkey = d2i_PrivateKey_bio(bio, NULL);
    }
    BIO_free(bio);

    if(!pkey) {
        char error[256];
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_OPENSSL,
            "msg",          "%s", "No key that can be read in the file",
            "path",         "%s", path,
            "error",        "%s", take_openssl_error(error, sizeof(error)),
            NULL
        );
        return NULL;
    }

    json_t *info = NULL;
    unsigned char *spki = NULL;
    int spki_len = i2d_PUBKEY(pkey, &spki);
    char hex[SHA256_HEX_LEN + 1];
    if(spki_len > 0 && spki && sha256_hex(spki, (size_t)spki_len, hex, sizeof(hex)) == 0) {
        info = json_pack("{s:s}", "spki_sha256", hex);
    }
    OPENSSL_free(spki);
    EVP_PKEY_free(pkey);

    if(!info) {
        char error[256];
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_OPENSSL,
            "msg",          "%s", "Cannot write the public half of the key",
            "path",         "%s", path,
            "error",        "%s", take_openssl_error(error, sizeof(error)),
            NULL
        );
        return NULL;
    }
    return info;
}

/***************************************************************************
 *  The failed handshakes of a closed window that no "TLS handshake
 *  rejected" said: said in a warning of their own, when the window has
 *  passed, when a server context ends, or when a client context ends in
 *  the shutdown of the yuno (the first one says the clients' count)
 ***************************************************************************/
PRIVATE void say_suppressed_handshakes(ytls_t *ytls, BOOL at_end)
{
    if(ytls->handshake_log->suppressed == 0) {
        return;
    }
    if(!at_end && !test_msectimer(ytls->handshake_log->t_next)) {
        return;
    }
    gobj_log_warning(ytls->gobj, 0,
        "function",         "%s", __FUNCTION__,
        "msgset",           "%s", MSGSET_OPENSSL,
        "msg",              "%s", "TLS handshakes rejected, not said in their window",
        "ssl_server_name",  "%s", ytls->ssl_server_name,
        "suppressed",       "%ld", (long)ytls->handshake_log->suppressed,
        NULL
    );
    ytls->handshake_log->suppressed = 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void cleanup(hytls ytls_)
{
    ytls_t *ytls = ytls_;

    if(ytls) {
        // a client's window is the process's: said when it has passed,
        // or by the first client context that ends in the shutdown
        say_suppressed_handshakes(ytls, ytls->server || gobj_is_shutdowning());
    }
    if(ytls && ytls->ctx) {
        SSL_CTX_free(ytls->ctx);
    }
    if(ytls && ytls_count > 0) {
        ytls_count--;
        if(ytls_count == 0) {
            GBMEM_FREE(rx_scratch)
            rx_scratch_size = 0;
        }
    }

    GBMEM_FREE(ytls)
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE const char *version(hytls ytls)
{
    return OpenSSL_version(OPENSSL_VERSION);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE hsskt new_secure_filter(
    hytls ytls_,
    int (*on_handshake_done_cb)(void *user_data, int error),
    int (*on_clear_data_cb)(void *user_data, gbuffer_t *gbuf),
    int (*on_encrypted_data_cb)(void *user_data, gbuffer_t *gbuf),
    void *user_data
)
{
    ytls_t *ytls = ytls_;
    hgobj gobj = ytls->gobj;

    /*--------------------------------*
     *      Alloc memory
     *--------------------------------*/
    sskt_t *sskt = GBMEM_MALLOC(sizeof(sskt_t));
    if(!sskt) {
        gobj_log_error(gobj, 0,
            "gobj",             "%s", __FILE__,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_MEMORY,
            "msg",              "%s", "no memory for sizeof(sskt_t)",
            "sizeof(sskt_t)",   "%d", sizeof(sskt_t),
            "ssl_server_name",  "%s", ytls->ssl_server_name,
            NULL
        );
        return 0;
    }

    sskt->ytls = ytls;
    sskt->on_handshake_done_cb = on_handshake_done_cb;
    sskt->on_clear_data_cb = on_clear_data_cb;
    sskt->on_encrypted_data_cb = on_encrypted_data_cb;
    sskt->user_data = user_data;
    sskt->alive = NULL;

    sskt->ssl = SSL_new(ytls->ctx);
    if(!sskt->ssl) {
        sskt->error = ERR_get_error();
        ERR_error_string_n(sskt->error, sskt->last_error, sizeof(sskt->last_error));
        gobj_log_error(gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_OPENSSL,
            "msg",              "%s", "SSL_new() FAILED",
            "error",            "%lu", (unsigned long)sskt->error,
            "serror",           "%s", sskt->last_error,
            "ssl_server_name",  "%s", ytls->ssl_server_name,
            NULL
        );
        GBMEM_FREE(sskt)
        return 0;
    }

    if(ytls->trace_tls) {
        SSL_set_msg_callback(sskt->ssl, ssl_tls_trace);
        SSL_set_msg_callback_arg(sskt->ssl, ytls);
    } else {
        SSL_set_msg_callback(sskt->ssl, 0);
    }

    if(ytls->server) {
        SSL_set_accept_state(sskt->ssl);
    } else {
        SSL_set_connect_state(sskt->ssl);

        /*
         *  SNI: advertise the target hostname in the ClientHello. Required by
         *  virtual-hosted TLS endpoints (CDN/WAF front ends, e.g. ESIOS behind
         *  Imperva) which reject SNI-less handshakes with a 403.
         */
        if(ytls->ssl_server_name[0] != '\0') {
            if(SSL_set_tlsext_host_name(sskt->ssl, ytls->ssl_server_name) != 1) {
                gobj_log_error(gobj, 0,
                    "function",         "%s", __FUNCTION__,
                    "msgset",           "%s", MSGSET_OPENSSL,
                    "msg",              "%s", "SSL_set_tlsext_host_name() FAILED",
                    "ssl_server_name",  "%s", ytls->ssl_server_name,
                    NULL
                );
            }
        }

        /*
         *  Hostname verification. SSL_VERIFY_PEER validates the chain but NOT
         *  that it matches the target host — without this a chain-valid cert
         *  for the wrong host is still a MITM. Apply only when verification is
         *  on (mode inherited from the ctx). A name that cannot be verified
         *  is no connection, as in the mbedtls backend. The exception is the
         *  client that accepts any certificate ('optional' and
         *  ssl_allow_insecure_client).
         */
        if(SSL_get_verify_mode(sskt->ssl) != SSL_VERIFY_NONE) {
            BOOL strict = SSL_get_verify_callback(sskt->ssl) == verify_cb_strict;
            if(ytls->ssl_server_name[0] != '\0') {
                X509_VERIFY_PARAM *vp = SSL_get0_param(sskt->ssl);
                X509_VERIFY_PARAM_set_hostflags(vp, X509_CHECK_FLAG_NO_PARTIAL_WILDCARDS);
                if(SSL_set1_host(sskt->ssl, ytls->ssl_server_name) != 1) {
                    gobj_log_error(gobj, 0,
                        "function",         "%s", __FUNCTION__,
                        "msgset",           "%s", MSGSET_OPENSSL,
                        "msg",              "%s", "SSL_set1_host() FAILED, connection refused",
                        "ssl_server_name",  "%s", ytls->ssl_server_name,
                        NULL
                    );
                    free_secure_filter(sskt);
                    return NULL;
                }
            } else if(strict) {
                gobj_log_error(gobj, 0,
                    "function",         "%s", __FUNCTION__,
                    "msgset",           "%s", MSGSET_OPENSSL,
                    "msg",              "%s", "TLS client refused: it verifies the server, and there is no ssl_server_name to verify",
                    NULL
                );
                free_secure_filter(sskt);
                return NULL;
            } else {
                gobj_log_warning(gobj, 0,
                    "function",         "%s", __FUNCTION__,
                    "msgset",           "%s", MSGSET_OPENSSL,
                    "msg",              "%s", "TLS client verify ON but no ssl_server_name: hostname NOT checked",
                    "ssl_server_name",  "%s", ytls->ssl_server_name,
                    NULL
                );
            }
        }
    }

    // Renegotiation is now controlled at ctx build time by the
    // "ssl_disable_renegotiation" config knob (SSL_OP_NO_RENEGOTIATION).

    sskt->rbio = BIO_new(BIO_s_mem());
    sskt->wbio = BIO_new(BIO_s_mem());

    SSL_set_bio(sskt->ssl, sskt->rbio, sskt->wbio);

    /*
     *  The filter is left "cold": no SSL_do_handshake() here. The caller is
     *  responsible for invoking ytls_do_handshake() once ready (e.g. c_tcp
     *  does so after changing to ST_WAIT_HANDSHAKE).
     */
    return sskt;
}

/***************************************************************************
 *  The marker of a call that hands control to the owner (see alive_t)
 ***************************************************************************/
PRIVATE void alive_push(sskt_t *sskt, alive_t *marker)
{
    marker->alive = TRUE;
    marker->prev = sskt->alive;
    sskt->alive = marker;
}

PRIVATE void alive_pop(sskt_t *sskt, alive_t *marker)
{
    sskt->alive = marker->prev;     // only while the session lives
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void shutdown_sskt(hsskt sskt_)
{
    sskt_t *sskt = sskt_;

    ERR_clear_error(); // see do_handshake() note on stale error-queue entries
    if(SSL_shutdown(sskt->ssl) < 0) {   // 0: our close_notify is sent, the peer's has not come
        char error[256];
        gobj_log_error(sskt->ytls->gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_OPENSSL,
            "msg",              "%s", "SSL_shutdown() FAILED",
            "serror",           "%s", take_openssl_error(error, sizeof(error)),
            "ssl_server_name",  "%s", sskt->ytls->ssl_server_name,
            NULL
        );
    }
    flush_encrypted_data(sskt); // the owner may free the session inside: not touched after
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void free_secure_filter(hsskt sskt_)
{
    sskt_t *sskt = sskt_;

    /*
     *  Freed from inside a callback (the owner's connection ended there): every
     *  call in progress learns it from its marker on the way out
     */
    for(alive_t *marker = sskt->alive; marker; marker = marker->prev) {
        marker->alive = FALSE;
    }

    SSL_free(sskt->ssl);   /* free the SSL object and its BIO's */
    GBMEM_FREE(sskt)
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void set_trace(hsskt sskt_, BOOL set)
{
    sskt_t *sskt = sskt_;
    sskt->ytls->trace_tls = set?TRUE:FALSE;

    if(set) {
        // Only trace when ENABLING; the disable runs on every connection and is noise.
        gobj_log_debug(sskt->ytls->gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_INFO,
            "msg",              "%s", "OPENSSL: set trace",
            "trace",            "%d", set,
            NULL
        );
    }

    if(sskt->ytls->trace_tls) {
        SSL_CTX_set_msg_callback(sskt->ytls->ctx, ssl_tls_trace);
        SSL_CTX_set_msg_callback_arg(sskt->ytls->ctx, sskt->ytls);
        if(sskt->ssl) {
            SSL_set_msg_callback(sskt->ssl, ssl_tls_trace);
            SSL_set_msg_callback_arg(sskt->ssl, sskt->ytls);
        }

    } else {
        SSL_CTX_set_msg_callback(sskt->ytls->ctx, 0);
        SSL_set_msg_callback(sskt->ssl, 0);
    }
}

/***************************************************************************
 *  Set the connection's peer/sock names for self-contained logging.
 ***************************************************************************/
PRIVATE void set_peer_name(hsskt sskt_, const char *peername, const char *sockname)
{
    sskt_t *sskt = sskt_;
    snprintf(sskt->peername, sizeof(sskt->peername), "%s", peername?peername:"");
    snprintf(sskt->sockname, sizeof(sskt->sockname), "%s", sockname?sockname:"");
}

/***************************************************************************
    Do handshake
 ***************************************************************************/
PRIVATE int do_handshake(hsskt sskt_)
{
    sskt_t *sskt = sskt_;
    hgobj gobj = sskt->ytls->gobj;

    if(sskt->ytls->trace_tls) {
        gobj_trace_msg(gobj, "------- do_handshake, userp %p", sskt->user_data);
    }

    /*
     * SSL_get_error() consults the thread-local error queue to classify the
     * result of the SSL operation. Any stale error left by unrelated code
     * (e.g. libjwt RSA signature verification) will make SSL_get_error()
     * misreport a benign WANT_READ/WANT_WRITE as SSL_ERROR_SSL.
     */
    ERR_clear_error();
    int ret = SSL_do_handshake(sskt->ssl);
    if(ret <= 0)  {
        /*
        - return 0
            The TLS/SSL handshake was not successful but was shut down controlled
            and by the specifications of the TLS/SSL protocol.
            Call SSL_get_error() with the return value ret to find out the reason.

        - return < 0
            The TLS/SSL handshake was not successful because a fatal error occurred
            either at the protocol level or a connection failure occurred.
            The shutdown was not clean.
            It can also occur if action is needed to continue the operation for non-blocking BIOs.
            Call SSL_get_error() with the return value ret to find out the reason.
        */
        int detail = SSL_get_error(sskt->ssl, ret);
        switch(detail) {
        case SSL_ERROR_WANT_READ:
        case SSL_ERROR_WANT_WRITE:
            if(sskt->ytls->trace_tls) {
                gobj_trace_msg(gobj, "------- do_handshake: %s, userp %p",
                    detail==SSL_ERROR_WANT_READ?"SSL_ERROR_WANT_READ":"SSL_ERROR_WANT_WRITE",
                    sskt->user_data
                );
            }
            break;

        default:
            sskt->error = ERR_get_error();
            ERR_error_string_n(sskt->error, sskt->last_error, sizeof(sskt->last_error));
            gobj_log_set_last_message("OPENSSL: %s", sskt->last_error);
            /*
             *  Leave a default-on trace of the rejected handshake (not just
             *  under trace_tls). A peer offering a TLS version below the
             *  configured floor lands here with reason "unsupported protocol"
             *  / "wrong version number" / "tlsv1 alert protocol version" — so
             *  the legacy IoT devices that need an explicit ssl_min_version
             *  opt-down are identifiable. The peer address is logged by the
             *  transport gobj on the matching connection drop.
             */
            // peername/sockname come from the transport via set_peer_name()
            // (empty if unset, e.g. in unit tests) -> this default-on line is
            // self-contained without ytls reaching into user_data.
            // One per PEER_LOG_INTERVAL_MS for the context (the clients':
            // one for the process), with the count of the ones not written:
            // up to 7.30.18 each failed handshake wrote one, and a peer
            // wrote the log at its own rate. The count
            // of a window just closed goes in this line; that of an older one
            // in its own (up to 7.30.19 it went in this one however old it
            // was, and the window was the process's).
            ytls_t *ytls = sskt->ytls;
            if(ytls->handshake_log->t_next && !test_msectimer(ytls->handshake_log->t_next)) {
                ytls->handshake_log->suppressed++;
            } else {
                json_int_t suppressed = 0;
                if(test_msectimer(ytls->handshake_log->t_next + PEER_LOG_INTERVAL_MS)) {
                    say_suppressed_handshakes(ytls, FALSE);
                } else {
                    suppressed = ytls->handshake_log->suppressed;
                    ytls->handshake_log->suppressed = 0;
                }
                ytls->handshake_log->t_next = start_msectimer(PEER_LOG_INTERVAL_MS);
                gobj_log_warning(gobj, 0,
                    "function",         "%s", __FUNCTION__,
                    "msgset",           "%s", MSGSET_OPENSSL,
                    "msg",              "%s", "TLS handshake rejected",
                    "error",            "%s", sskt->last_error,
                    "peername",         "%s", sskt->peername,
                    "sockname",         "%s", sskt->sockname,
                    "ssl_server_name",  "%s", sskt->ytls->ssl_server_name,
                    "negotiated_version", "%s", SSL_get_version(sskt->ssl),
                    "suppressed",       "%ld", (long)suppressed,
                    NULL
                );
            }
            alive_t marker;
            alive_push(sskt, &marker);
            sskt->on_handshake_done_cb(sskt->user_data, -1);
            if(!marker.alive) {
                return -2222;   // the session was freed inside the callback
            }
            alive_pop(sskt, &marker);
            return -1;
        }
    }

    if(flush_encrypted_data(sskt) == -2222) {
        return -2222;   // the session was freed inside the callback
    }

    BOOL handshake_end = SSL_is_init_finished(sskt->ssl);
    if(ret==1 || handshake_end) { // Viene los dos a la vez
        /*
        - return 1
            The TLS/SSL handshake was successfully completed,
            a TLS/SSL connection has been established.
        */
        if(!sskt->handshake_informed) {
            sskt->handshake_informed = TRUE;
            /*
             *  No silent verification failures: under VERIFY_OPTIONAL the
             *  handshake completes even if the peer cert did not verify;
             *  SSL_get_verify_result() is the only way to learn it. (With
             *  VERIFY_NONE it returns X509_V_OK, so this never false-fires.)
             */
            long vr = SSL_get_verify_result(sskt->ssl);
            if(vr != X509_V_OK && SSL_get_verify_callback(sskt->ssl) != verify_cb_request) {
                gobj_log_warning(gobj, 0,
                    "function",         "%s", __FUNCTION__,
                    "msgset",           "%s", MSGSET_OPENSSL,
                    "msg",              "%s", "TLS peer certificate did NOT verify (accepted under VERIFY_OPTIONAL; set ssl_verify_mode=required to reject)",
                    "error",            "%s", X509_verify_cert_error_string(vr),
                    "ssl_server_name",  "%s", sskt->ytls->ssl_server_name,
                    "userp",            "%p", sskt->user_data,
                    NULL
                );
            }
            alive_t marker;
            alive_push(sskt, &marker);
            sskt->on_handshake_done_cb(sskt->user_data, 0);
            if(!marker.alive) {
                return -2222;   // the session was freed inside the callback
            }
            alive_pop(sskt, &marker);
        }
        return 1; // handshake done
    }

    return 0; // handshake in progress (WANT_READ/WANT_WRITE)
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int flush_encrypted_data(sskt_t *sskt)
{
    hgobj gobj = sskt->ytls->gobj;

    if(sskt->ytls->trace_tls) {
        gobj_trace_msg(gobj, "------- flush_encrypted_data(), userp %p", sskt->user_data);
    }
    /*
    BIO_read() return
    All these functions return either the amount of data successfully read or written
    (if the return value is positive)
    or that no data was successfully read or written if the result is 0 or -1.
    If the return value is -2 then the operation is not implemented in the specific BIO type.

    A 0 or -1 return is not necessarily an indication of an error.
    In particular when the source/sink is non-blocking or of a certain type
    it may merely be an indication that no data is currently available and
    that the application should retry the operation later.
    */

    int pending;
    while((pending = BIO_pending(sskt->wbio))>0) {
        gbuffer_t *gbuf = gbuffer_create(pending, pending);
        if(!gbuf) {
            gobj_log_error(gobj, 0,
                "function",         "%s", __FUNCTION__,
                "msgset",           "%s", MSGSET_MEMORY,
                "msg",              "%s", "No memory for BIO_pending",
                "ssl_server_name",  "%s", sskt->ytls->ssl_server_name,
                NULL
            );
            return -1;
        }
        char *p = gbuffer_cur_wr_pointer(gbuf);
        const int ret = BIO_read(sskt->wbio, p, pending);
        if(sskt->ytls->trace_tls) {
            gobj_trace_msg(gobj, "------- flush_encrypted_data() %d, userp %p", ret, sskt->user_data);
        }
        if(ret > 0) {
            gbuffer_set_wr(gbuf, ret);
            alive_t marker;
            alive_push(sskt, &marker);
            int cb_ret = sskt->on_encrypted_data_cb(sskt->user_data, gbuf);
            if(!marker.alive) {
                return -2222;   // the session was freed inside the callback
            }
            alive_pop(sskt, &marker);
            if(cb_ret < 0) {
                /*
                 *  gbuf is the callback's, whatever it answers (ytls.h): not
                 *  released here
                 */
                gobj_log_error(gobj, 0,
                    "function",         "%s", __FUNCTION__,
                    "msgset",           "%s", MSGSET_OPENSSL,
                    "msg",              "%s", "on_encrypted_data_cb() FAILED",
                    "ssl_server_name",  "%s", sskt->ytls->ssl_server_name,
                    NULL
                );
                return -1;
            }
        } else {
            /*
             *  Pending bytes that cannot be read: said, and the loop ends
             *  (up to 7.25.21 the gbuffer leaked, and the loop could spin)
             */
            GBUFFER_DECREF(gbuf)
            gobj_log_error(gobj, 0,
                "function",         "%s", __FUNCTION__,
                "msgset",           "%s", MSGSET_OPENSSL,
                "msg",              "%s", "BIO_read() of the pending encrypted bytes FAILED",
                "pending",          "%d", pending,
                "ret",              "%d", ret,
                "ssl_server_name",  "%s", sskt->ytls->ssl_server_name,
                NULL
            );
            return -1;
        }
    }

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int encrypt_data(
    hsskt sskt_,
    gbuffer_t *gbuf // owned
)
{
    sskt_t *sskt = sskt_;
    hgobj gobj = sskt->ytls->gobj;

    if(!SSL_is_init_finished(sskt->ssl)) {
        snprintf(sskt->last_error, sizeof(sskt->last_error), "%s",
            "data to encrypt before the handshake ended"
        );
        gobj_log_error(gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_OPENSSL,
            "msg",              "%s", "TLS handshake PENDING",
            "ssl_server_name",  "%s", sskt->ytls->ssl_server_name,
            NULL
        );
        GBUFFER_DECREF(gbuf)
        return -1;
    }

    size_t len;
    int want_retries = 0;
    while(sskt->ssl && (len = gbuffer_chunk(gbuf))>0) {
        const char *p = gbuffer_cur_rd_pointer(gbuf);    // Don't pop data, be sure it's written
        ERR_clear_error(); // see do_handshake() note on stale error-queue entries
        const int written = SSL_write(sskt->ssl, p, len);
        if(written <= 0) {
            const int ret = SSL_get_error(sskt->ssl, written);
            switch(ret) {
            case SSL_ERROR_WANT_READ:
            case SSL_ERROR_WANT_WRITE:
                if(sskt->ytls->trace_tls) {
                    gobj_trace_msg(gobj, "------- encrypt_data: %s, userp %p",
                        ret==SSL_ERROR_WANT_READ?"SSL_ERROR_WANT_READ":"SSL_ERROR_WANT_WRITE",
                        sskt->user_data
                    );
                }
                if(++want_retries > 5) {
                    /*
                     *  No progress after repeated flushes: the same bound as
                     *  mbedTLS. Up to 7.25.22 this looped with no bound
                     */
                    snprintf(sskt->last_error, sizeof(sskt->last_error), "%s",
                        "the write made no progress (WANT_READ/WANT_WRITE, 5 tries)"
                    );
                    gobj_log_warning(gobj, 0,
                        "function",         "%s", __FUNCTION__,
                        "msgset",           "%s", MSGSET_OPENSSL,
                        "msg",              "%s", "SSL_write() WANT stall, aborting",
                        "ssl_server_name",  "%s", sskt->ytls->ssl_server_name,
                        NULL
                    );
                    int ret2 = flush_encrypted_data(sskt); // Send what we have so far
                    GBUFFER_DECREF(gbuf)
                    return ret2 == -2222? -2222 : -1;
                }
                if(flush_encrypted_data(sskt) == -2222 || flush_clear_data(sskt) == -2222) {
                    // a callback freed sskt re-entrantly;
                    // do NOT touch sskt again (the loop re-test below would deref it),
                    // and tell the caller so: its connection, maybe its gobj, is gone.
                    GBUFFER_DECREF(gbuf)
                    return -2222;
                }
                continue;

            default:
                sskt->error = ERR_get_error();
                ERR_error_string_n(sskt->error, sskt->last_error, sizeof(sskt->last_error));
                gobj_log_error(gobj, 0,
                    "function",         "%s", __FUNCTION__,
                    "msgset",           "%s", MSGSET_OPENSSL,
                    "msg",              "%s", "SSL_write() FAILED",
                    "ret",              "%d", (int)ret,
                    "error",            "%lu", (unsigned long)sskt->error,
                    "serror",           "%s", sskt->last_error,
                    "ssl_server_name",  "%s", sskt->ytls->ssl_server_name,
                    NULL
                );
                GBUFFER_DECREF(gbuf)
                return -1;
            }
            break;
        }
        want_retries = 0;   // progress: the bound is for WANTs in a row, as in mbedTLS
        gbuffer_get(gbuf, written);    // Pop data

        if(sskt->ytls->trace_tls) {
            gobj_trace_msg(gobj, "------- ==> encrypt_data DATA, userp %p, len %d", sskt->user_data, (int)len);
        }
        int ret = flush_encrypted_data(sskt);
        if(ret < 0) {
            // Error already logged (-2222: the session is gone)
            GBUFFER_DECREF(gbuf)
            return ret == -2222? -2222 : -1;
        }
    }
    GBUFFER_DECREF(gbuf)
    return 0;
}

/***************************************************************************
 *  The scratch where flush_clear_data() reads, at least `size` bytes, or
 *  NULL to read into a gbuffer as before: with the global trace of
 *  gbuffers on (it shows every gbuffer created and deleted), or for a size
 *  that is 0 or near the largest block (its failures keep their logs).
 *  Allocated (zeroed) once, as the gbuffer of every read was.
 ***************************************************************************/
PRIVATE char *get_rx_scratch(size_t size)
{
    if(gobj_global_trace_level() & TRACE_GBUFFERS) {
        return NULL;
    }
    if(size == 0 || size > gbmem_get_maximum_block()/2) {
        return NULL;
    }
    if(size > rx_scratch_size) {
        GBMEM_FREE(rx_scratch)
        rx_scratch_size = 0;
        rx_scratch = GBMEM_MALLOC(size);
        if(!rx_scratch) {
            return NULL;
        }
        rx_scratch_size = size;
    }
    return rx_scratch;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int flush_clear_data(sskt_t *sskt)
{
    hgobj gobj = sskt->ytls->gobj;
    int ret = 0;

    alive_t marker;     // on_clear_data_cb may free the session (see alive_t)
    alive_push(sskt, &marker);

    if(sskt->ytls->trace_tls) {
        gobj_trace_msg(gobj, "------- flush_clear_data(), userp %p", sskt->user_data);
    }
    while(sskt->ssl) {
        /*
         *  With the scratch, SSL_read() reads there and the gbuffer is
         *  created only when something was read, of the size read (it can
         *  grow up to rx_buffer_size): up to 7.27.7 every read took a
         *  gbuffer of rx_buffer_size (32 KB zeroed, and kept by whoever
         *  kept the message), the last one of every flush too, the one that
         *  answers WANT_READ and is thrown away. It is filled before the
         *  callback: a flush nested in it reads into the scratch again,
         *  harmlessly.
         */
        char *scratch = get_rx_scratch(sskt->ytls->rx_buffer_size);
        gbuffer_t *gbuf = NULL;
        char *p = scratch;
        if(!scratch) {
            gbuf = gbuffer_create(sskt->ytls->rx_buffer_size, sskt->ytls->rx_buffer_size);
            if(!gbuf) {
                gobj_log_error(gobj, 0,
                    "function",         "%s", __FUNCTION__,
                    "msgset",           "%s", MSGSET_MEMORY,
                    "msg",              "%s", "Failed to create gbuffer",
                    "ssl_server_name",  "%s", sskt->ytls->ssl_server_name,
                    NULL
                );
                alive_pop(sskt, &marker);
                return -1;
            }
            p = gbuffer_cur_wr_pointer(gbuf);
        }
        ERR_clear_error(); // see do_handshake() note on stale error-queue entries
        int nread = SSL_read(sskt->ssl, p, sskt->ytls->rx_buffer_size);
        if(sskt->ytls->trace_tls) {
            gobj_trace_msg(gobj, "------- flush_clear_data() %d, userp %p", nread, sskt->user_data);
        }
        if(nread <= 0) {
            const int ssl_err = SSL_get_error(sskt->ssl, nread);
            if(ssl_err == SSL_ERROR_WANT_READ
                    || ssl_err == SSL_ERROR_WANT_WRITE
                    || ssl_err == SSL_ERROR_ZERO_RETURN) {
                // No more data right now (WANT_*) or peer sent close_notify
                // (ZERO_RETURN — clean TLS shutdown; TCP-level close is
                // reported separately by the read yev_event).
                GBUFFER_DECREF(gbuf)
                break;
            }
            /*
             *  The bytes are the peer's (a record that does not decrypt):
             *  a WARNING, one for the session, that ends with it
             */
            sskt->error = ERR_get_error();
            ERR_error_string_n(sskt->error, sskt->last_error, sizeof(sskt->last_error));
            gobj_log_warning(gobj, 0,
                "function",         "%s", __FUNCTION__,
                "msgset",           "%s", MSGSET_OPENSSL,
                "msg",              "%s", "SSL_read() FAILED",
                "ret",              "%d", (int)nread,
                "ssl_err",          "%d", ssl_err,
                "error",            "%lu", (unsigned long)sskt->error,
                "serror",           "%s", sskt->last_error,
                "peername",         "%s", sskt->peername,
                "sockname",         "%s", sskt->sockname,
                "ssl_server_name",  "%s", sskt->ytls->ssl_server_name,
                NULL
            );
            GBUFFER_DECREF(gbuf)
            alive_pop(sskt, &marker);
            return -1111; // Mark as TLS error
        }

        // Callback clear data
        if(scratch) {
            gbuf = gbuffer_create((size_t)nread, sskt->ytls->rx_buffer_size);
            if(!gbuf) {
                gobj_log_error(gobj, 0,
                    "function",         "%s", __FUNCTION__,
                    "msgset",           "%s", MSGSET_MEMORY,
                    "msg",              "%s", "Failed to create gbuffer, the bytes read are lost",
                    "ssl_server_name",  "%s", sskt->ytls->ssl_server_name,
                    "nread",            "%d", (int)nread,
                    NULL
                );
                alive_pop(sskt, &marker);
                return -1;
            }
            memcpy(gbuffer_cur_wr_pointer(gbuf), scratch, (size_t)nread);
        }
        gbuffer_set_wr(gbuf, nread);
        int cb_ret = sskt->on_clear_data_cb(sskt->user_data, gbuf);
        if(!marker.alive) {
            return -2222; // sskt freed re-entrantly inside on_clear_data_cb; signal callers not to touch it
        }
        if(cb_ret < 0) {
            /*
             *  A subscriber's error, -1 however many: up to 7.25.22 the
             *  answers were summed, into the space of -2222 and of the
             *  "< -1000, a TLS error" band
             */
            ret = -1;
        }
    }
    alive_pop(sskt, &marker);
    return ret;
}

/***************************************************************************
    Use this function decrypt encrypted data.
    The clear data will be returned in on_clear_data_cb callback.
 ***************************************************************************/
PRIVATE int decrypt_data(
    hsskt sskt_,
    gbuffer_t *gbuf // owned
)
{
    sskt_t *sskt = sskt_;
    hgobj gobj = sskt->ytls->gobj;
    int result = 0;

    size_t len;
    while((len = gbuffer_chunk(gbuf))>0) {
        char *p = gbuffer_cur_rd_pointer(gbuf);    // Don't pop data, be sure it's written

        int written = BIO_write(sskt->rbio, p, len);
        if(written < 0) {
            sskt->error = ERR_get_error();
            ERR_error_string_n(sskt->error, sskt->last_error, sizeof(sskt->last_error));
            gobj_log_error(gobj, 0,
                "function",         "%s", __FUNCTION__,
                "msgset",           "%s", MSGSET_OPENSSL,
                "msg",              "%s", "BIO_write() FAILED",
                "ret",              "%d", (int)written,
                "error",            "%lu", (unsigned long)sskt->error,
                "serror",           "%s", sskt->last_error,
                "ssl_server_name",  "%s", sskt->ytls->ssl_server_name,
                NULL
            );
            GBUFFER_DECREF(gbuf)
            return -1111; // Mark as TLS error
        }

        gbuffer_get(gbuf, written);    // Pop data

        if(sskt->ytls->trace_tls) {
            gobj_trace_msg(gobj, "------- <== decrypt_data, userp %p, len %zu", sskt->user_data, len);
        }
        if(!SSL_is_init_finished(sskt->ssl)) {
            int ret = do_handshake(sskt);
            if(ret < 0) {
                // Error already logged (-2222: the session is gone)
                GBUFFER_DECREF(gbuf)
                return ret == -2222? -2222 : -1111; // Mark as TLS error
            }
        } else {
            int ret = flush_clear_data(sskt);
            if(ret < -1000) {
                // Error already logged (-2222: the session is gone)
                GBUFFER_DECREF(gbuf)
                return ret;
            }
            if(ret < 0) {
                result = ret;   // a subscriber's own error: the session is whole
            }
            /*
             *  What OpenSSL answered by itself while it read: the alert to a
             *  renegotiation (TLS 1.2), its KeyUpdate to a KeyUpdate (TLS
             *  1.3). Up to 7.44.5 it waited for the next write of the yuno,
             *  and a peer that repeats them made wbio grow with no limit.
             */
            if(flush_encrypted_data(sskt) == -2222) {
                GBUFFER_DECREF(gbuf)
                return -2222;   // the session was freed inside the callback
            }
        }
    }
    GBUFFER_DECREF(gbuf)
    return result;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE const char *last_error(hsskt sskt_)
{
    sskt_t *sskt = sskt_;
    if(!sskt) {
        return "???";
    }
    return sskt->last_error;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int flush(hsskt sskt)
{
    if(flush_encrypted_data(sskt) == -2222) {
        return -2222;   // the session was freed inside the callback
    }
    int ret = flush_clear_data(sskt);
    if(ret < 0) {
        // Error already logged in flush_clear_data (incl. -2222 re-entrant-free sentinel)
        return ret;
    }
    return 0;
}




            /***************************
             *      Public
             ***************************/




/***************************************************************************
 *  Get api_tls_t
 ***************************************************************************/
PUBLIC api_tls_t *openssl_api_tls(void)
{
    return &api_tls;
}

#endif /* CONFIG_HAVE_OPENSSL */
