/***********************************************************************
 *          MBEDTLS.C
 *
 *          Mbed-TLS specific code for the TLS/SSL layer
 *
 *          Copyright (c) 2025-2026, ArtGins.
 *          All Rights Reserved.
 *
Flow of encrypted & unencrypted bytes
-------------------------------------

In mbedTLS, the data flow can be implemented similarly using a pair of buffers
to simulate the behavior of OpenSSL's BIO layers.
Instead of BIO, mbedTLS allows you to use the mbedtls_ssl_set_bio function
to set custom read and write callbacks.
Here's how the schema translates to mbedTLS:

  +------+                                      +-----+
  |......|--> read(fd) --> custom_recv_cb()  -->|.....|--> mbedtls_ssl_read()  --> IN
  |......|                                      |.....|
  |.sock.|                                      |.SSL.|
  |......|                                      |.....|
  |......|<-- write(fd) <-- custom_send_cb() <--|.....|<-- mbedtls_ssl_write() <-- OUT
  +------+                                      +-----+

          |                                    |       |                     |
          |<---------------------------------->|       |<------------------->|
          |         encrypted bytes            |       |  unencrypted bytes  |


    Custom Callbacks (custom_recv_cb, custom_send_cb):
        These simulate the role of BIO in OpenSSL. The custom_recv_cb reads encrypted bytes (from a socket or another source) and feeds them into mbedTLS. The custom_send_cb takes encrypted data produced by mbedTLS and writes it to a socket or other transport layer.

    Encrypted Data Flow:
        The custom_recv_cb reads data from the socket and feeds it to mbedtls_ssl_read, which decrypts it.
        mbedtls_ssl_write encrypts data and passes it to custom_send_cb for transmission.

    Unencrypted Data Flow:
        Unencrypted application data is passed to mbedtls_ssl_write for encryption and transmission.
        Decrypted data is received from mbedtls_ssl_read and passed to the application.


***********************************************************************/
#include <yuneta_config.h>

#ifdef CONFIG_HAVE_MBEDTLS

#include <time.h>
#include <strings.h>
#include <errno.h>
#include <unistd.h>

#include <mbedtls/ssl.h>
#include <mbedtls/error.h>
#include <mbedtls/x509_crt.h>
#include <mbedtls/pk.h>
#include <mbedtls/debug.h>  /* mbedtls_debug_set_threshold() */
#include <mbedtls/oid.h>    /* MBEDTLS_OID_* for DN printing */
#include <psa/crypto.h>     /* psa_crypto_init() required by mbedtls v4.0 */

#include <kwid.h>
#include "../ytls.h"
#include "mbedtls.h"

/***************************************************************
 *              Constants
 ***************************************************************/
#define PEER_LOG_INTERVAL_MS (10*1000)  // one "TLS handshake rejected" per interval, with the count of the rest

/*
 *  The size the output buffer of a session is created with. It grows as
 *  the records are appended (gbuffer_append() doubles it, up to the max
 *  block of the yuno), so the output of an encrypt still goes out in one
 *  write whatever its size. A new one is made at each flush, zeroed as
 *  every gbmem block is: up to 7.33.0 it was created with 64 KB, so every
 *  TLS write zeroed 64 KB to send a record of a few hundred bytes, and a
 *  session held them while it was idle.
 */
#define OUTPUT_BUFFER_SIZE (4*1024)

/***************************************************************
 *              Structures
 ***************************************************************/
/*
 * Refcounted TLS material shared between the live ytls_t "current" pointer
 * and any sskt_t that was created while this state was current. This lets us
 * hot-reload certificates without tearing down live connections: we build a
 * fresh state, swap it into ytls->state, and decref the old one — live
 * sessions keep the old state alive via their own ref until they close.
 */
typedef struct mbedtls_state_s {
    int refcount;
    mbedtls_ssl_config conf;
    mbedtls_x509_crt cert;
    mbedtls_pk_context pkey;
    mbedtls_x509_crt ca_cert;
    BOOL has_own_cert;
    BOOL has_ca_cert;
    int authmode;       // effective MBEDTLS_SSL_VERIFY_* applied to conf
    BOOL request_only;  // ssl_verify_mode "request": the client's cert taken as it comes, for the owner to pin
} mbedtls_state_t;

typedef struct handshake_log_s {
    uint64_t t_next;        // msectimer: no "TLS handshake rejected" before it
    json_int_t suppressed;  // not written since the last one
} handshake_log_t;

typedef struct ytls_s {
    api_tls_t *api_tls;     // Must be the first item
    BOOL server;
    mbedtls_state_t *state; // current TLS state (ytls owns one ref)

    // mbedtls_ctr_drbg_context ctr_drbg;
    // mbedtls_entropy_context entropy;

    BOOL trace_tls;
    size_t rx_buffer_size;
    hgobj gobj;
    char ssl_server_name[256]; // Server name for SNI (client-side TLS only)
    /*
     *  Of the context, not of one session: a peer that opens many
     *  connections and fails each handshake is one cause, and a listener's
     *  count is not another's. A client's is the process's (see
     *  clients_handshake_log)
     */
    handshake_log_t own_handshake_log;  // a server's
    handshake_log_t *handshake_log;     // its own, or clients_handshake_log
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
    mbedtls_state_t *state_ref; // pinned state for this session (owns one ref)
    mbedtls_ssl_context ssl; // mbedTLS SSL context
    BOOL handshake_informed;
    int (*on_handshake_done_cb)(void *user_data, int error);
    int (*on_clear_data_cb)(void *user_data, gbuffer_t *gbuf);
    int (*on_encrypted_data_cb)(void *user_data, gbuffer_t *gbuf);
    void *user_data;
    char last_error[256];
    gbuffer_t *encrypted_buffer; // Receives encrypted bytes from the network (recv path)
    gbuffer_t *output_buffer;    // Accumulates encrypted bytes from send_callback (send path)
    alive_t *alive; // the markers of the calls in progress that hand control to the owner
    char peername[64]; // Set by the transport via set_peer_name(), for self-contained logs ("" if unset)
    char sockname[64];
} sskt_t;

/*
 *  Where flush_clear_data() reads: one buffer for the whole process (a yuno
 *  has no threads), grown to the largest rx_buffer_size asked, freed with
 *  the last ytls. See get_rx_scratch(). It is the one of the OpenSSL
 *  backend, that has its own.
 */
PRIVATE char *rx_scratch = NULL;
PRIVATE size_t rx_scratch_size = 0;
PRIVATE size_t ytls_count = 0;

/***************************************************************
 *              Prototypes
 ***************************************************************/
PRIVATE char *get_rx_scratch(size_t size);
PRIVATE int flush_clear_data(sskt_t *sskt);
PRIVATE BOOL key_matches_cert(mbedtls_x509_crt *cert, mbedtls_pk_context *pkey);
PRIVATE void mbedtls_debug_callback(
    void *ctx,
    int level,
    const char *file,
    int line,
    const char *str
);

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
    "MBEDTLS",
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

/***************************************************************
 *              Data
 ***************************************************************/
/*
 *  The window of "TLS handshake rejected" of the CLIENT contexts: one for
 *  the process. C_TCP makes a context at each start of a client, so a
 *  client that connects again and again (an IdP client, per request) had a
 *  window per connection in 7.30.20, and a bad certificate wrote a line per
 *  connection. A server context (a listener) keeps its own.
 */
PRIVATE handshake_log_t clients_handshake_log = {0};

/***************************************************************************
 *  Refcount helpers for mbedtls_state_t
 ***************************************************************************/
PRIVATE mbedtls_state_t *state_incref(mbedtls_state_t *s)
{
    if(s) {
        s->refcount++;
    }
    return s;
}

PRIVATE void state_decref(mbedtls_state_t *s)
{
    if(!s) {
        return;
    }
    s->refcount--;
    if(s->refcount <= 0) {
        mbedtls_ssl_config_free(&s->conf);
        mbedtls_x509_crt_free(&s->cert);
        mbedtls_pk_free(&s->pkey);
        mbedtls_x509_crt_free(&s->ca_cert);
        GBMEM_FREE(s);
    }
}

/***************************************************************************
 *  Is `pkey` the private key of `cert`? Their public keys compared, as
 *  SubjectPublicKeyInfo (DER). Not mbedtls_pk_check_pair(): in this mbedTLS
 *  (4.2) it answers PSA_ERROR_INVALID_ARGUMENT for an RSA key read from
 *  PKCS#8, whose public half the parser leaves empty -- a good pair too.
 ***************************************************************************/
PRIVATE BOOL key_matches_cert(mbedtls_x509_crt *cert, mbedtls_pk_context *pkey)
{
    unsigned char der_cert[MBEDTLS_PK_MAX_PUBKEY_RAW_LEN + 64];   // + the algorithm and the headers
    unsigned char der_key[MBEDTLS_PK_MAX_PUBKEY_RAW_LEN + 64];

    int len_cert = mbedtls_pk_write_pubkey_der(&cert->pk, der_cert, sizeof(der_cert));
    int len_key = mbedtls_pk_write_pubkey_der(pkey, der_key, sizeof(der_key));
    if(len_cert <= 0 || len_cert != len_key) {
        return FALSE;   // the caller logs it
    }
    // written at the END of each buffer
    return memcmp(
        der_cert + sizeof(der_cert) - len_cert,
        der_key + sizeof(der_key) - len_key,
        (size_t)len_cert
    ) == 0;
}

/***************************************************************************
 *  A key of the crypto config that this backend does not apply
 ***************************************************************************/
PRIVATE void warn_ignored_key(hgobj gobj, const char *key, BOOL server)
{
    gobj_log_warning(gobj, 0,
        "function",         "%s", __FUNCTION__,
        "msgset",           "%s", MSGSET_MBEDTLS,
        "msg",              "%s", "Key of the crypto config not applied by the mbedtls backend: use the openssl one if it is needed",
        "key",              "%s", key,
        "server",           "%d", server?1:0,
        NULL
    );
}

/***************************************************************************
 *  Build a fully-configured mbedtls_state_t from jn_config.
 *  Returns a new state with refcount=1 on success, or NULL on failure.
 *
 *  trace_arg is the ytls_t* used by the mbedtls debug callback; pass NULL
 *  when called before ytls_t exists (init path) — the caller rewires the
 *  debug callback afterwards if needed.
 ***************************************************************************/
PRIVATE mbedtls_state_t *build_state(
    hgobj gobj,
    json_t *jn_config,
    BOOL server,
    BOOL trace_tls,
    void *trace_arg
)
{
    mbedtls_state_t *s = GBMEM_MALLOC(sizeof(mbedtls_state_t));
    if(!s) {
        gobj_log_error(gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_MEMORY,
            "msg",              "%s", "no memory for sizeof(mbedtls_state_t)",
            NULL
        );
        return NULL;
    }
    s->refcount = 1;
    mbedtls_ssl_config_init(&s->conf);
    mbedtls_x509_crt_init(&s->cert);
    mbedtls_pk_init(&s->pkey);
    mbedtls_x509_crt_init(&s->ca_cert);

    if(mbedtls_ssl_config_defaults(
        &s->conf,
        server ? MBEDTLS_SSL_IS_SERVER : MBEDTLS_SSL_IS_CLIENT,
        MBEDTLS_SSL_TRANSPORT_STREAM,
        MBEDTLS_SSL_PRESET_DEFAULT
    ) != 0) {
        gobj_log_error(gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_MBEDTLS,
            "msg",              "%s", "mbedtls_ssl_config_defaults() FAILED",
            NULL
        );
        state_decref(s);
        return NULL;
    }

    /*
     *  Protocol floor. The mbedTLS default preset already floors at TLS1.2
     *  (mbedTLS 4.x dropped SSLv3/TLS1.0/TLS1.1 entirely), so this backend is
     *  secure-by-default and there is no permissive floor to warn about. The
     *  optional "ssl_min_version" knob mirrors the OpenSSL backend so the same
     *  config is portable; it can only RAISE the floor here. Accepts "TLS1.2"
     *  or "TLS1.3". A lower value (legacy IoT) is impossible on mbedTLS — use
     *  the OpenSSL backend for those gates.
     */
    const char *ssl_min_version = kw_get_str(gobj, jn_config, "ssl_min_version", "", 0);
    if(!empty_string(ssl_min_version)) {
        if(strcasecmp(ssl_min_version, "TLS1.2")==0) {
            mbedtls_ssl_conf_min_tls_version(&s->conf, MBEDTLS_SSL_VERSION_TLS1_2);
        } else if(strcasecmp(ssl_min_version, "TLS1.3")==0) {
            mbedtls_ssl_conf_min_tls_version(&s->conf, MBEDTLS_SSL_VERSION_TLS1_3);
        } else {
            gobj_log_error(gobj, 0,
                "function",         "%s", __FUNCTION__,
                "msgset",           "%s", MSGSET_MBEDTLS,
                "msg",              "%s", "ssl_min_version unsupported on mbedTLS (TLS1.2+ only); keeping TLS1.2 floor. Use the OpenSSL backend for legacy TLS",
                "ssl_min_version",  "%s", ssl_min_version,
                NULL
            );
        }
    }

    /*
     *  The keys that only the openssl backend applies. The same config serves
     *  both, so one that is given and does nothing here is said.
     */
    if(!empty_string(kw_get_str(gobj, jn_config, "ssl_ciphers", "", 0))) {
        warn_ignored_key(gobj, "ssl_ciphers", server);
    }
    if(json_object_get(jn_config, "ssl_verify_depth")) {
        warn_ignored_key(gobj, "ssl_verify_depth", server);
    }
    if(!kw_get_bool(gobj, jn_config, "ssl_disable_renegotiation", 1, 0)) {
        warn_ignored_key(gobj, "ssl_disable_renegotiation", server);
    }

    const char *ssl_certificate = kw_get_str(
        gobj, jn_config, "ssl_certificate", "", server ? KW_REQUIRED : 0
    );
    const char *ssl_certificate_key = kw_get_str(
        gobj, jn_config, "ssl_certificate_key", "", server ? KW_REQUIRED : 0
    );

    /*
     *  The server always has its certificate. A client has one when it is
     *  given (mutual TLS), as in the OpenSSL backend. One that cannot be
     *  loaded, or whose key is not its key, is refused (NULL), never fatal:
     *  a client's connection fails, a server's listener degrades, a reload
     *  keeps the previous state. Up to 7.30.18 a server without
     *  ssl_certificate, or with the key of another certificate, got a
     *  context, and every handshake failed.
     */
    if(server || !empty_string(ssl_certificate)) {
        if(mbedtls_x509_crt_parse_file(&s->cert, ssl_certificate) != 0) {
            gobj_log_error(gobj, 0,
                "function",         "%s", __FUNCTION__,
                "msgset",           "%s", MSGSET_MBEDTLS,
                "msg",              "%s", "mbedtls_x509_crt_parse_file() FAILED",
                "cert",             "%s", ssl_certificate,
                NULL
            );
            state_decref(s);
            return NULL;
        }

        if(mbedtls_pk_parse_keyfile(
            &s->pkey,
            ssl_certificate_key,
            NULL
        ) != 0) {
            gobj_log_error(gobj, 0,
                "function",         "%s", __FUNCTION__,
                "msgset",           "%s", MSGSET_MBEDTLS,
                "msg",              "%s", "mbedtls_pk_parse_keyfile() FAILED",
                "cert_key",         "%s", ssl_certificate_key,
                NULL
            );
            state_decref(s);
            return NULL;
        }

        if(!key_matches_cert(&s->cert, &s->pkey)) {
            gobj_log_error(gobj, 0,
                "function",         "%s", __FUNCTION__,
                "msgset",           "%s", MSGSET_MBEDTLS,
                "msg",              "%s", "Key does not match cert",
                "cert",             "%s", ssl_certificate,
                "cert_key",         "%s", ssl_certificate_key,
                NULL
            );
            state_decref(s);
            return NULL;
        }

        if(mbedtls_ssl_conf_own_cert(&s->conf, &s->cert, &s->pkey) != 0) {
            gobj_log_error(gobj, 0,
                "function",         "%s", __FUNCTION__,
                "msgset",           "%s", MSGSET_MBEDTLS,
                "msg",              "%s", "mbedtls_ssl_conf_own_cert() FAILED",
                "cert",             "%s", ssl_certificate,
                "cert_key",         "%s", ssl_certificate_key,
                NULL
            );
            state_decref(s);
            return NULL;
        }
        s->has_own_cert = TRUE;
    }

    int authmode;
    const char *ssl_trusted_certificate = kw_get_str(
        gobj, jn_config, "ssl_trusted_certificate", "", 0
    );
    if(ssl_trusted_certificate && ssl_trusted_certificate[0] != '\0') {
        // 0: all of it, >0: the certificates that this library cannot read, <0: nothing
        int ret = mbedtls_x509_crt_parse_file(&s->ca_cert, ssl_trusted_certificate);
        if(ret < 0) {
            gobj_log_error(gobj, 0,
                "function",         "%s", __FUNCTION__,
                "msgset",           "%s", MSGSET_MBEDTLS,
                "msg",              "%s", "mbedtls_x509_crt_parse_file() FAILED for trusted cert",
                "ssl_trusted_certificate", "%s", ssl_trusted_certificate,
                "error_code",       "%d", ret,
                NULL
            );
            state_decref(s);
            return NULL;
        }
        if(ret > 0) {
            gobj_log_warning(gobj, 0,
                "function",         "%s", __FUNCTION__,
                "msgset",           "%s", MSGSET_MBEDTLS,
                "msg",              "%s", "ssl_trusted_certificate: some certificates not loaded",
                "ssl_trusted_certificate", "%s", ssl_trusted_certificate,
                "not_loaded",       "%d", ret,
                NULL
            );
        }
        s->has_ca_cert = TRUE;
    }

    /*
     *  "ssl_use_system_ca", alone or with a trusted certificate (the two are
     *  loaded, as in the openssl backend): mbedTLS has no system trust store
     *  of its own, so the portable CA bundle of the system is probed. Up to
     *  7.44.5 a trusted certificate left the bundle out.
     */
    if(kw_get_bool(gobj, jn_config, "ssl_use_system_ca", 0, 0)) {
        const char *ca_bundle = ytls_get_system_ca_bundle();
        // 0: all of it, >0: the certificates that this library cannot read, <0: nothing
        int ret = ca_bundle? mbedtls_x509_crt_parse_file(&s->ca_cert, ca_bundle) : -1;
        if(ret >= 0) {
            s->has_ca_cert = TRUE;
        }
        if(ret != 0) {
            gobj_log_warning(gobj, 0,
                "function",         "%s", __FUNCTION__,
                "msgset",           "%s", MSGSET_MBEDTLS,
                "msg",              "%s", ret > 0?
                    "ssl_use_system_ca: some certificates of the system CA bundle not loaded" :
                    "ssl_use_system_ca: no system CA bundle loaded",
                "ca_bundle",        "%s", ca_bundle? ca_bundle : "(none found)",
                "not_loaded",       "%d", ret > 0? ret : 0,
                NULL
            );
        }
    }

    if(s->has_ca_cert) {
        mbedtls_ssl_conf_ca_chain(&s->conf, &s->ca_cert, NULL);
        authmode = server? MBEDTLS_SSL_VERIFY_OPTIONAL : MBEDTLS_SSL_VERIFY_REQUIRED;
    } else {
        authmode = MBEDTLS_SSL_VERIFY_NONE;     // a client is refused below
    }
    mbedtls_ssl_conf_authmode(&s->conf, authmode);

    /*
     *  Optional override of the verify mode computed above. Default "" keeps
     *  the historical behavior (no CA -> NONE; server+CA -> OPTIONAL; client+CA
     *  -> REQUIRED). The "ssl_verify_mode" knob lets an embedder force a posture
     *  without a code change: "required" (fail-closed — note it rejects all
     *  peers unless a CA chain is also configured), "optional", or "none".
     */
    const char *ssl_verify_mode = kw_get_str(gobj, jn_config, "ssl_verify_mode", "", 0);
    if(!empty_string(ssl_verify_mode)) {
        if(strcasecmp(ssl_verify_mode, "required")==0) {
            authmode = MBEDTLS_SSL_VERIFY_REQUIRED;
            mbedtls_ssl_conf_authmode(&s->conf, authmode);
        } else if(strcasecmp(ssl_verify_mode, "optional")==0) {
            authmode = MBEDTLS_SSL_VERIFY_OPTIONAL;
            mbedtls_ssl_conf_authmode(&s->conf, authmode);
        } else if(strcasecmp(ssl_verify_mode, "none")==0) {
            authmode = MBEDTLS_SSL_VERIFY_NONE;
            mbedtls_ssl_conf_authmode(&s->conf, authmode);
        } else if(strcasecmp(ssl_verify_mode, "request")==0 && server) {
            /*
             *  The client's certificate is asked for and taken as it comes,
             *  its chain neither verified nor reported: the owner pins it
             *  (spki_sha256 in peer_cert). A self-signed one is the point.
             */
            authmode = MBEDTLS_SSL_VERIFY_OPTIONAL;
            mbedtls_ssl_conf_authmode(&s->conf, authmode);
            s->request_only = TRUE;
        } else if(strcasecmp(ssl_verify_mode, "request")==0) {
            gobj_log_error(gobj, 0,
                "function",         "%s", __FUNCTION__,
                "msgset",           "%s", MSGSET_MBEDTLS,
                "msg",              "%s", "ssl_verify_mode 'request' is of a server: a client always verifies",
                NULL
            );
            state_decref(s);
            return NULL;
        } else {
            gobj_log_error(gobj, 0,
                "function",         "%s", __FUNCTION__,
                "msgset",           "%s", MSGSET_MBEDTLS,
                "msg",              "%s", "Unknown ssl_verify_mode, keeping computed default",
                "ssl_verify_mode",  "%s", ssl_verify_mode,
                NULL
            );
        }
    }

    /*
     *  "optional" is of a server. In a client it verifies and then accepts
     *  whatever the server shows: no more than "none", so it is refused as
     *  "none" is below, unless ssl_allow_insecure_client says the risk is
     *  taken; then it is said here, once per context (mirrors the openssl
     *  backend).
     */
    if(!server && authmode == MBEDTLS_SSL_VERIFY_OPTIONAL) {
        if(!kw_get_bool(gobj, jn_config, "ssl_allow_insecure_client", 0, 0)) {
            gobj_log_error(gobj, 0,
                "function",         "%s", __FUNCTION__,
                "msgset",           "%s", MSGSET_MBEDTLS,
                "msg",              "%s", "TLS client refused: ssl_verify_mode 'optional' accepts a server certificate that does not verify. Set 'required' (recommended), or ssl_allow_insecure_client=true to accept the MITM risk",
                NULL
            );
            state_decref(s);
            return NULL;
        }
        gobj_log_warning(gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_MBEDTLS,
            "msg",              "%s", "TLS client with ssl_verify_mode 'optional': a server certificate that does not verify is ACCEPTED (MITM surface): set 'required'",
            NULL
        );
    }

    /*
     *  Fail-closed for an unverified CLIENT (mirrors the openssl backend).
     *  A client whose EFFECTIVE authmode is NONE cannot validate the server
     *  certificate = a standing MITM hole. Gate on the effective authmode, not
     *  just on a missing CA, so an explicit ssl_verify_mode="none" on a client
     *  (even with a CA configured) is refused too — parity with the openssl
     *  backend, where vmode==0 takes the same path. Require an explicit
     *  ssl_allow_insecure_client=true opt-out for self-signed / PSK / IoT
     *  gates. Servers with no CA legitimately accept anonymous clients.
     *  (mbedTLS build_state has no `fatal` flag; the NULL return makes
     *  ytls_init fail so the connection is refused, the yuno stays up.)
     */
    if(!server && authmode == MBEDTLS_SSL_VERIFY_NONE &&
            !kw_get_bool(gobj, jn_config, "ssl_allow_insecure_client", 0, 0)) {
        gobj_log_error(gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_MBEDTLS,
            "msg",              "%s", "TLS client refused: no server-certificate validation. Set ssl_trusted_certificate (recommended), or ssl_allow_insecure_client=true to accept the MITM risk",
            NULL
        );
        state_decref(s);
        return NULL;
    }

    /*
     *  Insecure client accepted by explicit opt-out: never silent (parity with
     *  the openssl backend, which warns here too). Run the handshake under
     *  VERIFY_OPTIONAL instead of NONE so mbedTLS still computes the verify
     *  result and do_handshake() can log the tolerated failure — openssl
     *  records it even under VERIFY_NONE, mbedTLS skips verification entirely.
     *  The accept decision is unchanged: under OPTIONAL a failed verification
     *  (including no CA chain -> NOT_TRUSTED) is tolerated; CA_CHAIN_REQUIRED
     *  fires only under REQUIRED.
     */
    if(!server && authmode == MBEDTLS_SSL_VERIFY_NONE) {
        authmode = MBEDTLS_SSL_VERIFY_OPTIONAL;
        mbedtls_ssl_conf_authmode(&s->conf, authmode);
        gobj_log_warning(gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_MBEDTLS,
            "msg",              "%s", "TLS client WITHOUT server-certificate validation (MITM surface): set ssl_trusted_certificate or ssl_use_system_ca",
            NULL
        );
    }

    s->authmode = authmode;

    if(trace_tls && trace_arg) {
        mbedtls_debug_set_threshold(1);
        mbedtls_ssl_conf_dbg(&s->conf, mbedtls_debug_callback, trace_arg);
    }

    return s;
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
    /* PSA must be initialised before any crypto operation in mbedtls v4.0 */
    psa_status_t psa_ret = psa_crypto_init();
    if(psa_ret != PSA_SUCCESS) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MBEDTLS,
            "msg",          "%s", "psa_crypto_init() FAILED",
            "error_code",   "%d", (int)psa_ret,
            NULL
        );
        return NULL;
    }

    ytls_t *ytls = GBMEM_MALLOC(sizeof(ytls_t));
    if(!ytls) {
        gobj_log_error(gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_MEMORY,
            "msg",              "%s", "no memory for sizeof(ytls_t)",
            "sizeof(ytls_t)",   "%d", sizeof(ytls_t),
            NULL
        );
        return NULL;
    }

    ytls->api_tls = &api_tls;
    ytls->server = server;
    ytls->handshake_log = server? &ytls->own_handshake_log : &clients_handshake_log;
    ytls->gobj = gobj;
    ytls->rx_buffer_size = kw_get_int(gobj, jn_config, "rx_buffer_size", 32*1024, 0);
    ytls->trace_tls = kw_get_bool(gobj, jn_config, "trace_tls", 0, KW_WILD_NUMBER);
    snprintf(ytls->ssl_server_name, sizeof(ytls->ssl_server_name), "%s",
        kw_get_str(gobj, jn_config, "ssl_server_name", "", 0)
    );

    if(ytls->trace_tls) {
        gobj_log_debug(gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_INFO,
            "msg",              "%s", "MBEDTLS: set trace TRUE",
            "ssl_server_name",  "%s", ytls->ssl_server_name,
            NULL
        );
    }

    ytls->state = build_state(gobj, jn_config, server, ytls->trace_tls, ytls);
    if(!ytls->state) {
        /*
         *  Error already logged: the cause, never fatal (a server too, as
         *  the openssl backend). The owner of a server degrades its listener:
         *  C_TCP_S does not listen without a context, and tries again. Up to
         *  7.30.14 C_TCP_S listened with none and the first peer crashed the
         *  yuno; 7.30.15-7.30.17 exited it with code 0 here.
         */
        GBMEM_FREE(ytls);
        return NULL;
    }

    ytls_count++;
    return (hytls)ytls;
}

/***************************************************************************
 *  Hot-reload certificates: build a fresh state, swap it in, and release
 *  our reference to the old one. Existing sessions keep the old state alive
 *  via their own ref (state_ref in sskt_t) until they close.
 *
 *  On failure, the previous state is kept intact.
 ***************************************************************************/
PRIVATE int reload_certificates(hytls ytls_, json_t *jn_config)
{
    ytls_t *ytls = (ytls_t *)ytls_;
    if(!ytls) {
        return -1;
    }
    hgobj gobj = ytls->gobj;

    BOOL trace_tls = kw_get_bool(gobj, jn_config, "trace_tls", ytls->trace_tls, KW_WILD_NUMBER);

    mbedtls_state_t *new_state = build_state(gobj, jn_config, ytls->server, trace_tls, ytls);
    if(!new_state) {
        gobj_log_error(gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_MBEDTLS,
            "msg",              "%s", "reload_certificates FAILED: keeping previous state",
            "ssl_server_name",  "%s", ytls->ssl_server_name,
            NULL
        );
        return -1;
    }

    mbedtls_state_t *old_state = ytls->state;
    ytls->state = new_state;
    ytls->trace_tls = trace_tls;

    state_decref(old_state);  // live sskts keep their own ref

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
 *  Convert mbedtls_x509_time to Unix time_t.
 *  Returns 0 on failure.
 ***************************************************************************/
PRIVATE time_t mbedtls_time_to_unix(const mbedtls_x509_time *t)
{
    if(!t) {
        return 0;
    }
    struct tm tm;
    memset(&tm, 0, sizeof(tm));
    tm.tm_year = t->year - 1900;
    tm.tm_mon  = t->mon  - 1;
    tm.tm_mday = t->day;
    tm.tm_hour = t->hour;
    tm.tm_min  = t->min;
    tm.tm_sec  = t->sec;
    /* mbedtls_x509_time is UTC; use timegm to avoid local-TZ shift. */
    return timegm(&tm);
}

/***************************************************************************
 *  A text of a certificate (raw bytes of its value): FALSE when it holds a
 *  NUL (a name cut there would be another name) or does not fit
 ***************************************************************************/
PRIVATE BOOL x509_buf_to_text(const unsigned char *p, size_t len, char *bf, size_t bfsize)
{
    if(!p || len >= bfsize || memchr(p, 0, len)) {
        return FALSE;
    }
    memcpy(bf, p, len);
    bf[len] = 0;
    return TRUE;
}

/***************************************************************************
 *  Append one character to a utf8 text: FALSE when it is no character
 *  (NUL, a surrogate, past U+10FFFF) or it does not fit
 ***************************************************************************/
PRIVATE BOOL append_utf8(char *bf, size_t bfsize, size_t *len, uint32_t cp)
{
    unsigned char u[4];
    size_t n;
    if(cp == 0 || (cp >= 0xD800 && cp <= 0xDFFF) || cp > 0x10FFFF) {
        return FALSE;
    }
    if(cp < 0x80) {
        u[0] = (unsigned char)cp;
        n = 1;
    } else if(cp < 0x800) {
        u[0] = (unsigned char)(0xC0 | (cp >> 6));
        u[1] = (unsigned char)(0x80 | (cp & 0x3F));
        n = 2;
    } else if(cp < 0x10000) {
        u[0] = (unsigned char)(0xE0 | (cp >> 12));
        u[1] = (unsigned char)(0x80 | ((cp >> 6) & 0x3F));
        u[2] = (unsigned char)(0x80 | (cp & 0x3F));
        n = 3;
    } else {
        u[0] = (unsigned char)(0xF0 | (cp >> 18));
        u[1] = (unsigned char)(0x80 | ((cp >> 12) & 0x3F));
        u[2] = (unsigned char)(0x80 | ((cp >> 6) & 0x3F));
        u[3] = (unsigned char)(0x80 | (cp & 0x3F));
        n = 4;
    }
    if(*len + n >= bfsize) {
        return FALSE;
    }
    memcpy(bf + *len, u, n);
    *len += n;
    bf[*len] = 0;
    return TRUE;
}

/***************************************************************************
 *  A string of a distinguished name as utf8, converted by its ASN.1 type
 *  as the OpenSSL backend does (ASN1_STRING_to_UTF8()): a UTF8String as it
 *  is, a BMPString as UCS-2, a UniversalString as UCS-4, and the one-byte
 *  types (PrintableString, T61String, IA5String, ...) as Latin-1. FALSE
 *  for another type, a NUL, or a text that does not fit. Whether a
 *  UTF8String is valid utf8 is left to json_string(), as before.
 ***************************************************************************/
PRIVATE BOOL x509_name_to_text(const mbedtls_x509_buf *val, char *bf, size_t bfsize)
{
    const unsigned char *p = val->p;
    size_t n = val->len;
    size_t len = 0;
    if(!p || bfsize == 0) {
        return FALSE;
    }
    bf[0] = 0;
    switch(val->tag) {
        case MBEDTLS_ASN1_UTF8_STRING:
            return x509_buf_to_text(p, n, bf, bfsize);

        case MBEDTLS_ASN1_BMP_STRING:
            if(n % 2) {
                return FALSE;
            }
            for(size_t i = 0; i < n; i += 2) {
                if(!append_utf8(bf, bfsize, &len, ((uint32_t)p[i] << 8) | p[i + 1])) {
                    return FALSE;
                }
            }
            return TRUE;

        case MBEDTLS_ASN1_UNIVERSAL_STRING:
            if(n % 4) {
                return FALSE;
            }
            for(size_t i = 0; i < n; i += 4) {
                uint32_t cp = ((uint32_t)p[i] << 24) | ((uint32_t)p[i + 1] << 16) |
                    ((uint32_t)p[i + 2] << 8) | p[i + 3];
                if(!append_utf8(bf, bfsize, &len, cp)) {
                    return FALSE;
                }
            }
            return TRUE;

        case 0x12:  // NumericString
        case MBEDTLS_ASN1_PRINTABLE_STRING:
        case MBEDTLS_ASN1_T61_STRING:
        case MBEDTLS_ASN1_IA5_STRING:
        case 0x1A:  // VisibleString
            for(size_t i = 0; i < n; i++) {
                if(!append_utf8(bf, bfsize, &len, p[i])) {
                    return FALSE;
                }
            }
            return TRUE;

        default:
            return FALSE;
    }
}

/***************************************************************************
 *  subject, issuer, cn, dns_names, not_before, not_after, serial of a
 *  certificate
 ***************************************************************************/
PRIVATE json_t *cert_info(const mbedtls_x509_crt *cert)
{
    json_t *info = json_object();

    /* Subject / issuer as one-line DN. */
    char buf[512];
    int n;
    n = mbedtls_x509_dn_gets(buf, sizeof(buf), &cert->subject);
    if(n > 0) {
        json_object_set_new(info, "subject", json_string(buf));
    }
    n = mbedtls_x509_dn_gets(buf, sizeof(buf), &cert->issuer);
    if(n > 0) {
        json_object_set_new(info, "issuer", json_string(buf));
    }

    /* The common name: the first one of the subject. */
    for(const mbedtls_x509_name *name = &cert->subject; name; name = name->next) {
        if(name->oid.p && MBEDTLS_OID_CMP(MBEDTLS_OID_AT_CN, &name->oid) == 0) {
            if(x509_name_to_text(&name->val, buf, sizeof(buf))) {
                json_t *jn_cn = json_string(buf);   // NULL if not utf8: no cn
                if(jn_cn) {
                    json_object_set_new(info, "cn", jn_cn);
                }
            }
            break;
        }
    }

    /* The DNS names of the subjectAltName. */
    json_t *dns_names = json_array();
    for(const mbedtls_x509_sequence *seq = &cert->subject_alt_names; seq && seq->buf.p; seq = seq->next) {
        mbedtls_x509_subject_alternative_name san;
        memset(&san, 0, sizeof(san));
        if(mbedtls_x509_parse_subject_alt_name(&seq->buf, &san) != 0) {
            continue;   // a type not supported: not a DNS name
        }
        if(san.type == MBEDTLS_X509_SAN_DNS_NAME &&
                x509_buf_to_text(san.san.unstructured_name.p, san.san.unstructured_name.len, buf, sizeof(buf))) {
            json_t *jn_dns = json_string(buf);
            if(jn_dns) {
                json_array_append_new(dns_names, jn_dns);
            }
        }
        mbedtls_x509_free_subject_alt_name(&san);
    }
    json_object_set_new(info, "dns_names", dns_names);

    /* Validity window as Unix timestamps. */
    json_object_set_new(info, "not_before",
        json_integer((json_int_t)mbedtls_time_to_unix(&cert->valid_from)));
    json_object_set_new(info, "not_after",
        json_integer((json_int_t)mbedtls_time_to_unix(&cert->valid_to)));

    /* Serial as uppercase hex. mbedtls_x509_serial_gets renders it with a
     * colon separator (e.g. "03:A4:..."), which is human friendly; we
     * strip the colons to match the OpenSSL backend's format. */
    n = mbedtls_x509_serial_gets(buf, sizeof(buf), &cert->serial);
    if(n > 0) {
        char serial_hex[256];
        size_t j = 0;
        for(size_t i = 0; buf[i] && j < sizeof(serial_hex) - 1; i++) {
            if(buf[i] != ':') {
                char c = buf[i];
                if(c >= 'a' && c <= 'f') {
                    c = (char)(c - 'a' + 'A');
                }
                serial_hex[j++] = c;
            }
        }
        serial_hex[j] = '\0';
        json_object_set_new(info, "serial", json_string(serial_hex));
    }

    /*
     *  sha256 of the public key (SPKI, DER: pk_raw), lowercase hex: what pins
     *  a self-signed certificate, the same value as the openssl backend's
     */
    if(cert->pk_raw.p && cert->pk_raw.len > 0) {
        uint8_t md[PSA_HASH_LENGTH(PSA_ALG_SHA_256)];
        size_t md_len = 0;
        if(psa_hash_compute(PSA_ALG_SHA_256, cert->pk_raw.p, cert->pk_raw.len,
                md, sizeof(md), &md_len) == PSA_SUCCESS) {
            char hex[2*sizeof(md) + 1];
            for(size_t i = 0; i < md_len; i++) {
                snprintf(hex + 2*i, 3, "%02x", md[i]);
            }
            json_object_set_new(info, "spki_sha256", json_string(hex));
        }
    }

    return info;
}

/***************************************************************************
 *  A name with an underscore in the subjectAltName of the certificate.
 *
 *  mbedTLS 4 compares a name with the DNS names of the subjectAltName only if
 *  it is of letters, digits, '-' and '.': a name with an underscore is of no
 *  type, and every certificate with a subjectAltName was refused for it. The
 *  certificate of the control center is of such a name, and the openssl
 *  backend accepts it. Here the same name is accepted, without its case, and
 *  nothing else: no wildcard stands for it.
 *
 *  Called with each certificate of the chain, and what is wrong in it. Every
 *  other flag stays, and the certificate is refused for it.
 ***************************************************************************/
PRIVATE BOOL is_dns_name_of_cert(const mbedtls_x509_crt *cert, const char *name)
{
    size_t name_len = strlen(name);
    for(const mbedtls_x509_sequence *seq = &cert->subject_alt_names; seq && seq->buf.p; seq = seq->next) {
        mbedtls_x509_subject_alternative_name san;
        memset(&san, 0, sizeof(san));
        if(mbedtls_x509_parse_subject_alt_name(&seq->buf, &san) != 0) {
            continue;   // a type not supported: not a DNS name
        }
        BOOL same = san.type == MBEDTLS_X509_SAN_DNS_NAME &&
            san.san.unstructured_name.len == name_len &&
            strncasecmp((const char *)san.san.unstructured_name.p, name, name_len) == 0;
        mbedtls_x509_free_subject_alt_name(&san);
        if(same) {
            return TRUE;
        }
    }
    return FALSE;
}

PRIVATE int verify_name_with_underscore(void *ytls_, mbedtls_x509_crt *cert, int depth, uint32_t *flags)
{
    const ytls_t *ytls = ytls_;
    if(depth == 0 && (*flags & MBEDTLS_X509_BADCERT_CN_MISMATCH) &&
            strchr(ytls->ssl_server_name, '_') &&
            is_dns_name_of_cert(cert, ytls->ssl_server_name)) {
        *flags &= ~(uint32_t)MBEDTLS_X509_BADCERT_CN_MISMATCH;
    }
    return 0;
}

/***************************************************************************
 *  Introspect the certificate currently loaded in ytls->state->cert: the
 *  server's, or a client's own (mutual TLS). Caller owns the returned
 *  json_t; returns NULL when no cert is loaded.
 ***************************************************************************/
PRIVATE json_t *get_cert_info(hytls ytls_)
{
    ytls_t *ytls = (ytls_t *)ytls_;
    if(!ytls || !ytls->state || !ytls->state->has_own_cert) {
        return NULL;
    }
    return cert_info(&ytls->state->cert);
}

/***************************************************************************
 *  The certificate the peer of a connection presented, with "verified":
 *  its chain was verified against the CA. Under MBEDTLS_SSL_VERIFY_NONE
 *  nothing was verified. Under "request" the CA is not used, as in the
 *  openssl backend: a chain that verifies against one is not "verified".
 ***************************************************************************/
PRIVATE json_t *get_peer_cert_info(hsskt sskt_)
{
    sskt_t *sskt = (sskt_t *)sskt_;
    if(!sskt) {
        return NULL;
    }
    const mbedtls_x509_crt *cert = mbedtls_ssl_get_peer_cert(&sskt->ssl);
    if(!cert || !cert->raw.p) {
        return NULL;
    }
    json_t *info = cert_info(cert);
    BOOL verified = sskt->state_ref &&
        sskt->state_ref->authmode != MBEDTLS_SSL_VERIFY_NONE &&
        !sskt->state_ref->request_only &&
        mbedtls_ssl_get_verify_result(&sskt->ssl) == 0;
    json_object_set_new(info, "verified", json_boolean(verified));
    return info;
}

/***************************************************************************
 *  PSA ready for a reading with no context (init() does it for one)
 ***************************************************************************/
PRIVATE BOOL psa_ready(hgobj gobj)
{
    psa_status_t psa_ret = psa_crypto_init();
    if(psa_ret != PSA_SUCCESS) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MBEDTLS,
            "msg",          "%s", "psa_crypto_init() FAILED",
            "error_code",   "%d", (int)psa_ret,
            NULL
        );
        return FALSE;
    }
    return TRUE;
}

/***************************************************************************
 *  A file that can be read, or FALSE with a WARNING: mbedtls says only
 *  "file io error", by a code that mbedtls_strerror() does not name
 ***************************************************************************/
PRIVATE BOOL file_readable(hgobj gobj, const char *path, const char *what)
{
    if(access(path, R_OK) != 0) {
        int errno_ = errno;
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MBEDTLS,
            "msg",          "%s", what,
            "path",         "%s", path,
            "errno",        "%d", errno_,
            "serrno",       "%s", strerror(errno_),
            NULL
        );
        return FALSE;
    }
    return TRUE;
}

/***************************************************************************
 *  The certificates of a file: the fields of cert_info() for the first one,
 *  and how many were read. PEM (only its certificate blocks are read) or
 *  else DER.
 ***************************************************************************/
PRIVATE json_t *read_cert_file(hgobj gobj, const char *path)
{
    if(!psa_ready(gobj)) {
        return NULL;    // Error already logged
    }
    if(!file_readable(gobj, path, "Cannot open the certificate file")) {
        return NULL;    // Error already logged
    }

    mbedtls_x509_crt chain;
    mbedtls_x509_crt_init(&chain);
    /*
     *  > 0: that many certificates of the file did not parse, and the
     *  others are in the chain
     */
    int ret = mbedtls_x509_crt_parse_file(&chain, path);
    if(ret < 0 || !chain.raw.p) {
        char error_buf[256] = "no certificate found";
        if(ret < 0) {
            mbedtls_strerror(ret, error_buf, sizeof(error_buf));
        }
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MBEDTLS,
            "msg",          "%s", "No certificate in the file",
            "path",         "%s", path,
            "error",        "%s", error_buf,
            NULL
        );
        mbedtls_x509_crt_free(&chain);
        return NULL;
    }

    json_t *info = cert_info(&chain);
    json_int_t count = 0;
    for(const mbedtls_x509_crt *crt = &chain; crt && crt->raw.p; crt = crt->next) {
        count++;
    }
    json_object_set_new(info, "certs_in_file", json_integer(count));
    mbedtls_x509_crt_free(&chain);
    return info;
}

/***************************************************************************
 *  The sha256 of the public half (SPKI, DER) of a private key file, PEM or
 *  DER. An encrypted key is not read (no password given).
 ***************************************************************************/
PRIVATE json_t *read_key_file(hgobj gobj, const char *path)
{
    if(!psa_ready(gobj)) {
        return NULL;    // Error already logged
    }
    if(!file_readable(gobj, path, "Cannot open the key file")) {
        return NULL;    // Error already logged
    }

    mbedtls_pk_context pk;
    mbedtls_pk_init(&pk);
    int ret = mbedtls_pk_parse_keyfile(&pk, path, NULL);
    if(ret != 0) {
        char error_buf[256];
        mbedtls_strerror(ret, error_buf, sizeof(error_buf));
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MBEDTLS,
            "msg",          "%s", "No key that can be read in the file",
            "path",         "%s", path,
            "error",        "%s", error_buf,
            NULL
        );
        mbedtls_pk_free(&pk);
        return NULL;
    }

    json_t *info = NULL;
    unsigned char der[MBEDTLS_PK_MAX_PUBKEY_RAW_LEN + 64];   // + the algorithm and the headers
    int len = mbedtls_pk_write_pubkey_der(&pk, der, sizeof(der));
    char hex[SHA256_HEX_LEN + 1];
    // written at the END of the buffer
    if(len > 0 && sha256_hex(der + sizeof(der) - len, (size_t)len, hex, sizeof(hex)) == 0) {
        info = json_pack("{s:s}", "spki_sha256", hex);
    }
    mbedtls_pk_free(&pk);

    if(!info) {
        char error_buf[256] = "";
        if(len < 0) {
            mbedtls_strerror(len, error_buf, sizeof(error_buf));
        }
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MBEDTLS,
            "msg",          "%s", "Cannot write the public half of the key",
            "path",         "%s", path,
            "error",        "%s", error_buf,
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
        "msgset",           "%s", MSGSET_MBEDTLS,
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
    ytls_t *ytls = (ytls_t *)ytls_;
    if(!ytls) {
        return;
    }

    // a client's window is the process's: said when it has passed,
    // or by the first client context that ends in the shutdown
    say_suppressed_handshakes(ytls, ytls->server || gobj_is_shutdowning());

    // Release our ref on the current state. If any sskt still holds a ref,
    // the state lives until the last one is freed.
    state_decref(ytls->state);
    ytls->state = NULL;

    if(ytls_count > 0) {
        ytls_count--;
        if(ytls_count == 0) {
            GBMEM_FREE(rx_scratch)
            rx_scratch_size = 0;
        }
    }

    // Free the ytls structure itself
    GBMEM_FREE(ytls);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE const char *version(hytls ytls)
{
    return MBEDTLS_VERSION_STRING;
}

PRIVATE int mbedtls_ssl_send_callback(
    void *ctx,
    const unsigned char *buf,
    size_t len
) {
    sskt_t *sskt = (sskt_t *)ctx;
    hgobj gobj = sskt->ytls->gobj;

    /*
     * Accumulate encrypted data in output_buffer.
     * flush_encrypted_data() will send it all at once via on_encrypted_data_cb.
     *
     * This is critical: mbedtls_ssl_write() calls this callback once per TLS
     * record (~16 KB). For a large payload (e.g. 138 MB) that means ~8000+
     * individual calls. If each call triggered a separate io_uring write,
     * the writes could be reordered on the wire, corrupting TLS record order
     * and causing bad_record_mac on the peer.
     *
     * By accumulating here and flushing once, we produce a single write
     * to the transport — the same approach OpenSSL uses with its memory BIO.
     */
    size_t appended = gbuffer_append(sskt->output_buffer, (void *)buf, len);
    if(appended < len) {
        gobj_log_error(gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_MEMORY,
            "msg",              "%s", "output_buffer append failed",
            "requested",        "%d", (int)len,
            "appended",         "%d", (int)appended,
            "ssl_server_name",  "%s", sskt->ytls->ssl_server_name,
            NULL
        );
        return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    }

    return (int)len;
}

PRIVATE int mbedtls_ssl_recv_callback(void *ctx, unsigned char *buf, size_t len) {
    sskt_t *sskt = (sskt_t *)ctx;

    // Check if there is encrypted data available
    size_t available = gbuffer_chunk(sskt->encrypted_buffer);
    if(sskt->ytls->trace_tls) {
        hgobj gobj = sskt->ytls->gobj;
        gobj_trace_msg(gobj, "------- recv_callback: available=%zu, requested=%zu, userp %p",
            available, len, sskt->user_data);
    }
    if(available == 0) {
        return MBEDTLS_ERR_SSL_WANT_READ; // No data available, try again later
    }

    // Read the encrypted data from the buffer
    size_t to_read = (available < len) ? available : len;
    const char *src = gbuffer_cur_rd_pointer(sskt->encrypted_buffer);
    memcpy(buf, src, to_read);
    gbuffer_get(sskt->encrypted_buffer, to_read);

    return (int)to_read; // Return the number of bytes read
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
    ytls_t *ytls = (ytls_t *)ytls_;

    sskt_t *sskt = GBMEM_MALLOC(sizeof(sskt_t));
    if(!sskt) {
        gobj_log_error(ytls->gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_MEMORY,
            "msg",              "%s", "no memory for sizeof(sskt_t)",
            "sizeof(sskt_t)",   "%d", sizeof(sskt_t),
            "ssl_server_name",  "%s", ytls->ssl_server_name,
            NULL
        );
        return NULL;
    }

    // Pin the current TLS state for the lifetime of this session. The state
    // may be swapped by reload_certificates() later, but this session keeps
    // using the state it was created with.
    sskt->state_ref = state_incref(ytls->state);
    if(!sskt->state_ref) {
        gobj_log_error(ytls->gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_MBEDTLS,
            "msg",              "%s", "no TLS state (ytls not initialised?)",
            "ssl_server_name",  "%s", ytls->ssl_server_name,
            NULL
        );
        GBMEM_FREE(sskt);
        return NULL;
    }

    // Initialize the mbedTLS SSL context
    mbedtls_ssl_init(&sskt->ssl);

    if(mbedtls_ssl_setup(&sskt->ssl, &sskt->state_ref->conf) != 0) {
        gobj_log_error(ytls->gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_MBEDTLS,
            "msg",              "%s", "mbedtls_ssl_setup() FAILED",
            "ssl_server_name",  "%s", ytls->ssl_server_name,
            NULL
        );
        state_decref(sskt->state_ref);
        GBMEM_FREE(sskt);
        return NULL;
    }

    // Set user-defined callbacks and user data
    sskt->ytls = ytls;
    sskt->on_handshake_done_cb = on_handshake_done_cb;
    sskt->on_clear_data_cb = on_clear_data_cb;
    sskt->on_encrypted_data_cb = on_encrypted_data_cb;
    sskt->user_data = user_data;
    sskt->alive = NULL;
    sskt->handshake_informed = FALSE;

    // Initialize encrypted data buffer (receives encrypted bytes from the network)
    sskt->encrypted_buffer = gbuffer_create(32 * 1024, 32 * 1024);
    if(!sskt->encrypted_buffer) {
        gobj_log_error(ytls->gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_MEMORY,
            "msg",              "%s", "no memory for encrypted_buffer",
            "ssl_server_name",  "%s", ytls->ssl_server_name,
            NULL
        );
        free_secure_filter(sskt);
        return NULL;
    }

    // Initialize output buffer (accumulates encrypted bytes from send_callback)
    sskt->output_buffer = gbuffer_create(OUTPUT_BUFFER_SIZE, gbmem_get_maximum_block());
    if(!sskt->output_buffer) {
        gobj_log_error(ytls->gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_MEMORY,
            "msg",              "%s", "no memory for output_buffer",
            "ssl_server_name",  "%s", ytls->ssl_server_name,
            NULL
        );
        free_secure_filter(sskt);
        return NULL;
    }

    // Set SNI hostname for client connections (enables server_name extension in ClientHello)
    if(!ytls->server && ytls->ssl_server_name[0] != '\0') {
        int ret = mbedtls_ssl_set_hostname(&sskt->ssl, ytls->ssl_server_name);
        if(ret != 0) {
            char error_buf[256];
            mbedtls_strerror(ret, error_buf, sizeof(error_buf));
            gobj_log_error(ytls->gobj, 0,
                "function",         "%s", __FUNCTION__,
                "msgset",           "%s", MSGSET_MBEDTLS,
                "msg",              "%s", "mbedtls_ssl_set_hostname() FAILED",
                "ssl_server_name",  "%s", ytls->ssl_server_name,
                "error_code",       "%d", ret,
                "error_message",    "%s", error_buf,
                NULL
            );
            free_secure_filter(sskt);
            return NULL;
        }
        mbedtls_ssl_set_verify(&sskt->ssl, verify_name_with_underscore, ytls);
    }

    // Set BIO callbacks for mbedTLS
    mbedtls_ssl_set_bio(
        &sskt->ssl,
        sskt,
        mbedtls_ssl_send_callback,  // mbedTLS calls this to output encrypted bytes
        mbedtls_ssl_recv_callback,  // mbedTLS calls this to read from encrypted_buffer
        NULL                        // Function for receive timeout (optional)
    );

    /*
     *  The filter is left "cold": no mbedtls_ssl_handshake() here. The caller
     *  is responsible for invoking ytls_do_handshake() once ready (e.g. c_tcp
     *  does so after changing to ST_WAIT_HANDSHAKE). On the client side this
     *  triggers the ClientHello; on the server side it is a no-op that returns
     *  WANT_READ until the peer sends its ClientHello.
     */
    return sskt;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void shutdown_sskt(hsskt sskt_)
{
    sskt_t *sskt = (sskt_t *)sskt_;

    // Perform a proper SSL/TLS shutdown
    int ret = mbedtls_ssl_close_notify(&sskt->ssl);
    if(ret < 0) {
        char error_buf[256];
        mbedtls_strerror(ret, error_buf, sizeof(error_buf));
        gobj_log_error(sskt->ytls->gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_MBEDTLS,
            "msg",              "%s", "mbedtls_ssl_close_notify() FAILED",
            "error_code",       "%d", ret,
            "error_message",    "%s", error_buf,
            "ssl_server_name",  "%s", sskt->ytls->ssl_server_name,
            NULL
        );
    }

    // Flush any remaining encrypted data
    flush_encrypted_data(sskt);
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
PRIVATE void free_secure_filter(hsskt sskt_)
{
    sskt_t *sskt = (sskt_t *)sskt_;

    /*
     *  Freed from inside a callback (the owner's connection ended there): every
     *  call in progress learns it from its marker on the way out
     */
    for(alive_t *marker = sskt->alive; marker; marker = marker->prev) {
        marker->alive = FALSE;
    }

    // Free the mbedTLS SSL context (must happen BEFORE releasing the state
    // reference, since ssl still points into state->conf).
    mbedtls_ssl_free(&sskt->ssl);

    // Free the encrypted buffer if it exists
    if(sskt->encrypted_buffer) {
        gbuffer_decref(sskt->encrypted_buffer);
    }

    // Free the output buffer if it exists
    if(sskt->output_buffer) {
        gbuffer_decref(sskt->output_buffer);
    }

    // Release this session's ref on the TLS state. If ytls has already been
    // cleaned up and/or a newer state is current, the old state is freed here.
    state_decref(sskt->state_ref);

    // Free the sskt structure itself
    GBMEM_FREE(sskt);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void mbedtls_debug_callback(
    void *ctx,
    int level,
    const char *file,
    int line,
    const char *str
) {
    ytls_t *ytls = (ytls_t *)ctx;

    // Log the debug message
    gobj_trace_msg(ytls->gobj,
        "mbedtls debug: level %d, file %s, line %d, msg '%s'",
        level, file, line, str
    );
}

PRIVATE void set_trace(hsskt sskt_, BOOL set)
{
    sskt_t *sskt = (sskt_t *)sskt_;
    ytls_t *ytls = sskt->ytls;
    ytls->trace_tls = set ? TRUE : FALSE;

    if(set) {
        // Only trace when ENABLING; the disable runs on every connection and is noise.
        gobj_log_debug(ytls->gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_INFO,
            "msg",              "%s", "MBEDTLS: set trace",
            "trace",            "%d", set,
            "ssl_server_name",  "%s", ytls->ssl_server_name,
            NULL
        );
    }

    // Apply the trace setting to this session's pinned state config.
    if(sskt->state_ref) {
        if(ytls->trace_tls) {
            mbedtls_debug_set_threshold(1);
            mbedtls_ssl_conf_dbg(&sskt->state_ref->conf, mbedtls_debug_callback, ytls);
        } else {
            mbedtls_debug_set_threshold(0);
            mbedtls_ssl_conf_dbg(&sskt->state_ref->conf, NULL, NULL);
        }
    }
}

/***************************************************************************
 *  Set the connection's peer/sock names for self-contained logging.
 ***************************************************************************/
PRIVATE void set_peer_name(hsskt sskt_, const char *peername, const char *sockname)
{
    sskt_t *sskt = (sskt_t *)sskt_;
    snprintf(sskt->peername, sizeof(sskt->peername), "%s", peername?peername:"");
    snprintf(sskt->sockname, sizeof(sskt->sockname), "%s", sockname?sockname:"");
}

/***************************************************************************
    Do handshake
 ***************************************************************************/
PRIVATE int do_handshake(hsskt sskt_)
{
    sskt_t *sskt = (sskt_t *)sskt_;
    hgobj gobj = sskt->ytls->gobj;

    if(sskt->ytls->trace_tls) {
        gobj_trace_msg(gobj, "------- do_handshake, userp %p", sskt->user_data);
    }

    int ret = mbedtls_ssl_handshake(&sskt->ssl);

    if(ret != 0) {
        if(ret == MBEDTLS_ERR_SSL_WANT_READ || ret == MBEDTLS_ERR_SSL_WANT_WRITE) {
            if(sskt->ytls->trace_tls) {
                gobj_trace_msg(gobj, "------- handshake: %s, userp %p",
                    ret == MBEDTLS_ERR_SSL_WANT_READ ? "WANT_READ" : "WANT_WRITE",
                    sskt->user_data
                );
            }
            if(flush_encrypted_data(sskt) == -2222) { // Send accumulated handshake bytes
                return -2222;   // the session was freed inside the callback
            }
            return 0; // Handshake in progress
        } else {
            char error_buf[256];
            mbedtls_strerror(ret, error_buf, sizeof(error_buf));
            snprintf(sskt->last_error, sizeof(sskt->last_error), "%s", error_buf);
            gobj_log_set_last_message("MBEDTLS: %s", error_buf);
            /*
             *  Default-on trace of the rejected handshake (not just under
             *  trace_tls). A peer offering a TLS version below the floor lands
             *  here (mbedTLS floors at TLS1.2 and cannot go lower), so legacy
             *  peers that must use the OpenSSL backend are identifiable. The
             *  peer address is logged by the transport gobj on the drop.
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
                    "msgset",           "%s", MSGSET_MBEDTLS,
                    "msg",              "%s", "TLS handshake rejected",
                    "error",            "%s", error_buf,
                    "peername",         "%s", sskt->peername,
                    "sockname",         "%s", sskt->sockname,
                    "ssl_server_name",  "%s", sskt->ytls->ssl_server_name,
                    "negotiated_version", "%s", mbedtls_ssl_get_version(&sskt->ssl),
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
            return -1; // Handshake failure (vtable contract: 1/0/-1, -2222)
        }
    }

    if(flush_encrypted_data(sskt) == -2222) { // Send accumulated handshake bytes
        return -2222;   // the session was freed inside the callback
    }

    if(!sskt->handshake_informed) {
        sskt->handshake_informed = TRUE;
        /*
         *  No silent verification failures. Under VERIFY_OPTIONAL (the
         *  computed default for a server WITH a CA, and for an insecure client
         *  accepted via ssl_allow_insecure_client) the handshake completes
         *  even if the peer certificate did not verify; mbedtls_ssl_get_verify_result()
         *  is the only way to learn that. Surface it as a warning so a
         *  tolerated-but-invalid peer cert is not swallowed. Guarded by the
         *  effective authmode: under NONE (server with no CA accepting
         *  anonymous clients) verification was never meant to run, so there is
         *  nothing to report (and verify_result holds BADCERT_SKIP_VERIFY,
         *  which must not false-fire). The accept/reject decision itself is
         *  unchanged (that is the configured ssl_verify_mode's job).
         */
        if(sskt->state_ref && sskt->state_ref->authmode != MBEDTLS_SSL_VERIFY_NONE &&
                !sskt->state_ref->request_only) {
            uint32_t vrfy = mbedtls_ssl_get_verify_result(&sskt->ssl);
            if(vrfy != 0xFFFFFFFFu) {
                /*  No certificate is not a bad one: OPTIONAL accepts it, and the openssl backend says nothing  */
                vrfy &= ~(uint32_t)MBEDTLS_X509_BADCERT_MISSING;
            }
            if(vrfy != 0 && vrfy != 0xFFFFFFFFu) {
                char vrfy_buf[512];
                mbedtls_x509_crt_verify_info(vrfy_buf, sizeof(vrfy_buf), "  ", vrfy);
                gobj_log_warning(gobj, 0,
                    "function",         "%s", __FUNCTION__,
                    "msgset",           "%s", MSGSET_MBEDTLS,
                    "msg",              "%s", "TLS peer certificate did NOT verify (accepted under VERIFY_OPTIONAL; set ssl_verify_mode=required to reject)",
                    "verify_flags",     "%s", vrfy_buf,
                    "ssl_server_name",  "%s", sskt->ytls->ssl_server_name,
                    "userp",            "%p", sskt->user_data,
                    NULL
                );
            }
        }
        alive_t marker;
        alive_push(sskt, &marker);
        sskt->on_handshake_done_cb(sskt->user_data, 0); // Indicate success
        if(!marker.alive) {
            return -2222;   // the session was freed inside the callback
        }
        alive_pop(sskt, &marker);
    }

    return 1; // Handshake done
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int flush_encrypted_data(sskt_t *sskt)
{
    hgobj gobj = sskt->ytls->gobj;

    size_t pending = gbuffer_leftbytes(sskt->output_buffer);
    if(pending == 0) {
        return 0;
    }

    if(sskt->ytls->trace_tls) {
        gobj_trace_msg(gobj, "------- flush_encrypted_data() %zu, userp %p",
            pending, sskt->user_data);
    }

    /*
     * Hand over the accumulated output_buffer to the transport callback
     * and replace it with a fresh one for future writes.
     * This avoids copying potentially large amounts of data.
     */
    gbuffer_t *to_send = sskt->output_buffer;

    sskt->output_buffer = gbuffer_create(OUTPUT_BUFFER_SIZE, gbmem_get_maximum_block());
    if(!sskt->output_buffer) {
        gobj_log_error(gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_MEMORY,
            "msg",              "%s", "Cannot allocate new output_buffer",
            "ssl_server_name",  "%s", sskt->ytls->ssl_server_name,
            NULL
        );
        sskt->output_buffer = to_send; // Restore — don't lose data
        return -1;
    }

    alive_t marker;
    alive_push(sskt, &marker);
    int cb_ret = sskt->on_encrypted_data_cb(sskt->user_data, to_send);
    if(!marker.alive) {
        return -2222;   // the session was freed inside the callback
    }
    alive_pop(sskt, &marker);
    if(cb_ret < 0) {
        /*
         *  to_send is the callback's, whatever it answers (ytls.h): it was
         *  released there. Released again here, it was a double free
         *  (up to 7.25.21; C_TCP's kw of EV_SEND_ENCRYPTED_DATA owns it)
         */
        gobj_log_error(gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_MBEDTLS,
            "msg",              "%s", "on_encrypted_data_cb() FAILED",
            "ssl_server_name",  "%s", sskt->ytls->ssl_server_name,
            NULL
        );
        return -1;
    }

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int encrypt_data(
    hsskt sskt_,
    gbuffer_t *gbuf // owned
) {
    sskt_t *sskt = (sskt_t *)sskt_;
    hgobj gobj = sskt->ytls->gobj;

    if(!mbedtls_ssl_is_handshake_over(&sskt->ssl)) {
        snprintf(sskt->last_error, sizeof(sskt->last_error), "%s",
            "data to encrypt before the handshake ended"
        );
        gobj_log_error(gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_MBEDTLS,
            "msg",              "%s", "TLS handshake PENDING",
            "ssl_server_name",  "%s", sskt->ytls->ssl_server_name,
            NULL
        );
        GBUFFER_DECREF(gbuf);
        return -1;
    }

    size_t len;
    int want_retries = 0;
    while((len = gbuffer_chunk(gbuf)) > 0) {
        const char *p = gbuffer_cur_rd_pointer(gbuf); // Don't pop data, be sure it's written
        int written = mbedtls_ssl_write(&sskt->ssl, (const unsigned char *)p, len);

        if(written <= 0) {
            if(written == MBEDTLS_ERR_SSL_WANT_READ || written == MBEDTLS_ERR_SSL_WANT_WRITE) {
                if(sskt->ytls->trace_tls) {
                    gobj_trace_msg(gobj, "------- encrypt_data: WANT_READ/WANT_WRITE, userp %p", sskt->user_data);
                }
                if(++want_retries > 5) {
                    // Network stalled: no progress after repeated flush attempts.
                    // Caller will retry when new data arrives via the event loop.
                    snprintf(sskt->last_error, sizeof(sskt->last_error), "%s",
                        "the write made no progress (WANT_READ/WANT_WRITE, 5 tries)"
                    );
                    gobj_log_warning(gobj, 0,
                        "function",         "%s", __FUNCTION__,
                        "msgset",           "%s", MSGSET_MBEDTLS,
                        "msg",              "%s", "mbedtls_ssl_write() WANT stall, aborting",
                        "ssl_server_name",  "%s", sskt->ytls->ssl_server_name,
                        NULL
                    );
                    int ret = flush_encrypted_data(sskt); // Send what we have so far
                    GBUFFER_DECREF(gbuf);
                    return ret == -2222? -2222 : -1;
                }
                if(flush_encrypted_data(sskt) == -2222 || flush_clear_data(sskt) == -2222) {
                    // a callback freed sskt re-entrantly;
                    // do NOT touch sskt again (the loop re-test below would deref it),
                    // and tell the caller so: its connection, maybe its gobj, is gone.
                    GBUFFER_DECREF(gbuf);
                    return -2222;
                }
                continue;
#ifdef MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET
            } else if(written == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) {
                /*
                 *  TLS 1.3 client: the read leaves the last NewSessionTicket
                 *  of the server pending (WANT_READ), and the write processes
                 *  it first and says so. Not an error: write again. In 7.30.20
                 *  (since 7.28.0) it was taken for one, and a client that
                 *  wrote after the server's tickets arrived never wrote.
                 */
                if(sskt->ytls->trace_tls) {
                    gobj_trace_msg(gobj, "------- encrypt_data: TLS1.3 NewSessionTicket received, writing again, userp %p", sskt->user_data);
                }
                continue;
#endif
            } else {
                char error_buf[256];
                mbedtls_strerror(written, error_buf, sizeof(error_buf));
                snprintf(sskt->last_error, sizeof(sskt->last_error), "%s", error_buf);
                gobj_log_error(gobj, 0,
                    "function",         "%s", __FUNCTION__,
                    "msgset",           "%s", MSGSET_MBEDTLS,
                    "msg",              "%s", "mbedtls_ssl_write() FAILED",
                    "error_code",       "%d", written,
                    "error_message",    "%s", error_buf,
                    "ssl_server_name",  "%s", sskt->ytls->ssl_server_name,
                    NULL
                );
                int ret = flush_encrypted_data(sskt); // Send what we have so far
                GBUFFER_DECREF(gbuf);
                return ret == -2222? -2222 : -1;
            }
        }

        want_retries = 0;
        gbuffer_get(gbuf, written); // Pop data

        if(sskt->ytls->trace_tls) {
            gobj_trace_msg(gobj, "------- ==> encrypt_data DATA, userp %p, len %d", sskt->user_data, written);
        }

        /*
         * Do NOT flush here — let send_callback accumulate all TLS records
         * in output_buffer. Flushing once after the loop produces a single
         * write to the transport, avoiding io_uring write reordering.
         */
    }

    /*
     * All data encrypted — flush the accumulated output as a single write.
     */
    int ret = flush_encrypted_data(sskt);
    if(ret < 0) {
        // Error already logged (-2222: the session is gone)
        GBUFFER_DECREF(gbuf);
        return ret == -2222? -2222 : -1;
    }

    GBUFFER_DECREF(gbuf);
    return 0;
}

/***************************************************************************
 *  The buffer flush_clear_data() reads into, or NULL to read into a
 *  gbuffer as before: with the trace of the gbuffers on, and with a size
 *  that would hold half of the maximum block of the process or more.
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

    BOOL delivered = FALSE;
    while(TRUE) {
        /*
         *  After a read was delivered, with nothing left to read: the bytes
         *  the transport gave are all consumed (encrypted_buffer), and
         *  mbedTLS holds nothing read and not processed (the rest of a
         *  record, another message of it). mbedtls_ssl_read() would answer
         *  WANT_READ: up to 7.33.0 every read delivered cost a second
         *  gbuffer for that.
         */
        if(delivered && gbuffer_chunk(sskt->encrypted_buffer) == 0 &&
                !mbedtls_ssl_check_pending(&sskt->ssl)) {
            break;
        }

        /*
         *  With the scratch the gbuffer is created only when something was
         *  read, of the size read (it can grow up to rx_buffer_size): up to
         *  7.34.57 every read took a gbuffer of rx_buffer_size (32 KB
         *  zeroed, and kept by whoever kept the message). It is filled
         *  before the callback: a flush nested in it reads into the scratch
         *  again, harmlessly.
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
        int nread = mbedtls_ssl_read(&sskt->ssl, (unsigned char *)p, sskt->ytls->rx_buffer_size);

        if(sskt->ytls->trace_tls) {
            gobj_trace_msg(gobj, "------- flush_clear_data() %d, userp %p", nread, sskt->user_data);
        }

        if(nread > 0) {
            if(scratch) {
                gbuf = gbuffer_create((size_t)nread, sskt->ytls->rx_buffer_size);
                if(!gbuf) {
                    gobj_log_error(gobj, 0,
                        "function",         "%s", __FUNCTION__,
                        "msgset",           "%s", MSGSET_MEMORY,
                        "msg",              "%s", "Failed to create gbuffer, the bytes read are lost",
                        "ssl_server_name",  "%s", sskt->ytls->ssl_server_name,
                        "nread",            "%d", nread,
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
            delivered = TRUE;
        } else {
            GBUFFER_DECREF(gbuf)

            if(nread == MBEDTLS_ERR_SSL_WANT_READ || nread == MBEDTLS_ERR_SSL_WANT_WRITE) {
                if(sskt->ytls->trace_tls) {
                    gobj_trace_msg(gobj, "------- flush_clear_data WANT_READ/WANT_WRITE, userp %p", sskt->user_data);
                }
                /*
                 * mbedTLS may return WANT_READ after silently consuming a
                 * TLS 1.3 NewSessionTicket (without returning the NST code).
                 * If data still sits in encrypted_buffer, loop again so
                 * mbedTLS can parse the next record (e.g. the actual
                 * application data that follows the NSTs).
                 */
                if(gbuffer_chunk(sskt->encrypted_buffer) > 0) {
                    continue;
                }
                break; // Buffer empty — genuinely waiting for more network data
#ifdef MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET
            } else if(nread == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) {
                /*
                 * TLS 1.3: server sent a NewSessionTicket post-handshake message.
                 * mbedTLS processed the ticket internally and returns this code
                 * to inform us — it is NOT a fatal error.  Continue reading;
                 * application data may follow immediately.
                 */
                if(sskt->ytls->trace_tls) {
                    gobj_trace_msg(gobj, "------- flush_clear_data: TLS1.3 NewSessionTicket received, continuing, userp %p", sskt->user_data);
                }
                continue;
#endif
            } else if(nread < 0) {
                char error_buf[256];
                mbedtls_strerror(nread, error_buf, sizeof(error_buf));
                if(nread == -30848) {
                    // SSL - The peer notified us that the connection is going to be closed
                    snprintf(sskt->last_error, sizeof(sskt->last_error), "%s",
                        "the peer closed the TLS session (close_notify)"    // the cause had no reason up to 7.25.21
                    );
                    if(sskt->ytls->trace_tls) {
                        gobj_trace_msg(gobj, "------- flush_clear_data: The peer notified connection is going to be closed, userp %p", sskt->user_data);
                    }
                } else {
                    /*
                     *  The bytes are the peer's (a record that does not
                     *  decrypt): a WARNING, one for the session, that ends
                     *  with it
                     */
                    snprintf(sskt->last_error, sizeof(sskt->last_error), "%s", error_buf);
                    gobj_log_warning(gobj, 0,
                        "function",         "%s", __FUNCTION__,
                        "msgset",           "%s", MSGSET_MBEDTLS,
                        "msg",              "%s", "mbedtls_ssl_read() FAILED",
                        "error_code",       "%d", nread,
                        "error_message",    "%s", error_buf,
                        "peername",         "%s", sskt->peername,
                        "sockname",         "%s", sskt->sockname,
                        "ssl_server_name",  "%s", sskt->ytls->ssl_server_name,
                        NULL
                    );
                }
                alive_pop(sskt, &marker);
                return -1111; // Mark as TLS error
            } else {
                // No more data
                break;
            }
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
) {
    sskt_t *sskt = (sskt_t *)sskt_;
    hgobj gobj = sskt->ytls->gobj;

    /*
     *  The encrypted bytes reach the TLS engine through encrypted_buffer
     *  (mbedtls_ssl_recv_callback reads them from there), which holds 32 KB.
     *  What the caller hands over is fed in pieces of the room it has, and
     *  the engine is driven after each piece, which empties it: so a gbuf of
     *  any size is taken whole and the memory stays at those 32 KB.
     *  Up to 7.33.0 the bytes beyond the room were dropped with an ERROR
     *  ("encrypted_buffer full, dropping data") and the session broke at the
     *  next record: a C_TCP with an rx_buffer_size above 32 KB lost the
     *  connection at its first full read.
     *
     *  Drive the TLS engine:
     *  - During handshake: delegate to do_handshake() (same pattern as
     *    openssl backend). recv_callback pulls data from encrypted_buffer;
     *    send_callback forwards outgoing handshake bytes via on_encrypted_data_cb.
     *  - After handshake: read decrypted application data via flush_clear_data.
     */
    int result = 0;
    do {
        size_t len = gbuffer_chunk(gbuf);
        if(len > 0) {
            /* Reset the buffer when empty to reclaim linear space */
            if(gbuffer_leftbytes(sskt->encrypted_buffer) == 0) {
                gbuffer_clear(sskt->encrypted_buffer);
            }

            size_t room = gbuffer_freebytes(sskt->encrypted_buffer);
            if(len > room) {
                len = room;
            }
            if(len == 0) {
                /*
                 *  The engine left the buffer full: it takes what it is
                 *  given until it has no more, so this is not expected.
                 *  The stream cannot go on with a hole in it.
                 */
                snprintf(sskt->last_error, sizeof(sskt->last_error), "%s",
                    "encrypted_buffer full, the TLS engine does not read it"
                );
                gobj_log_error(gobj, 0,
                    "function",         "%s", __FUNCTION__,
                    "msgset",           "%s", MSGSET_MBEDTLS,
                    "msg",              "%s", "encrypted_buffer full, the TLS engine does not read it",
                    "ssl_server_name",  "%s", sskt->ytls->ssl_server_name,
                    NULL
                );
                GBUFFER_DECREF(gbuf);
                return -1111; // Mark as TLS error
            }

            gbuffer_append(sskt->encrypted_buffer, gbuffer_cur_rd_pointer(gbuf), len);
            gbuffer_get(gbuf, len);

            if(sskt->ytls->trace_tls) {
                gobj_trace_msg(gobj, "------- <== decrypt_data, userp %p, len %zu", sskt->user_data, len);
            }
        }

        if(!mbedtls_ssl_is_handshake_over(&sskt->ssl)) {
            int ret = do_handshake(sskt);
            if(ret < 0) {
                // Error already logged; callback already invoked (-2222: the session is gone)
                GBUFFER_DECREF(gbuf);
                return ret == -2222? -2222 : -1111; // Mark as TLS error (must be < -1000 for c_tcp to close the socket)
            }
        } else {
            /* Handshake already done — read decrypted application data */
            int ret = flush_clear_data(sskt);
            if(ret < -1000) {
                // Error already logged in flush_clear_data() (or silenced for close_notify)
                // (-2222: the session is gone)
                GBUFFER_DECREF(gbuf);
                return ret;
            }
            if(ret < 0) {
                /*
                 *  A subscriber's own error: the session is whole, and the
                 *  rest of the bytes are its stream too
                 */
                result = ret;
            }
            /*
             *  What mbedTLS answered by itself while it read: the alert to a
             *  renegotiation (TLS 1.2). Up to 7.44.5 it waited for the next
             *  write of the yuno, and a peer that repeats it made
             *  output_buffer grow up to the largest block.
             */
            if(flush_encrypted_data(sskt) == -2222) {
                GBUFFER_DECREF(gbuf);
                return -2222;   // the session was freed inside the callback
            }
        }
    } while(gbuffer_chunk(gbuf) > 0);

    GBUFFER_DECREF(gbuf);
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
        // Error already logged in flush_clear_data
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
PUBLIC api_tls_t *mbed_api_tls(void)
{
    return &api_tls;
}

#endif /* CONFIG_HAVE_MBEDTLS */
