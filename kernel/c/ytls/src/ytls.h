/****************************************************************************
 *          YTLS.H
 *
 *          TLS for Yuneta
 *
 *          Copyright (c) 2018 Niyamaka.
 *          Copyright (c) 2024-2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#pragma once

#include <gobj.h>

#ifdef __cplusplus
extern "C"{
#endif

/***************************************************************
 *              Constants
 ***************************************************************/
/* Compile-time TLS backend names — single source of truth.
 *
 *  TLS_LIBRARY_NAME    : preferred backend (OpenSSL wins when both)
 *  TLS_LIBRARIES_NAME  : every backend compiled in, joined with '+'
 *
 *  These strings are pushed into gobj's global variables pool by
 *  yunetas_register_c_core() so kw configs can substitute them via
 *  (^^__tls_library__^^) / (^^__tls_libraries__^^).
 */
#include <yuneta_config.h>
#if defined(CONFIG_HAVE_OPENSSL)
    #define TLS_LIBRARY_NAME "openssl"
#elif defined(CONFIG_HAVE_MBEDTLS)
    #define TLS_LIBRARY_NAME "mbedtls"
#else
    #define TLS_LIBRARY_NAME ""
#endif

#if defined(CONFIG_HAVE_OPENSSL) && defined(CONFIG_HAVE_MBEDTLS)
    #define TLS_LIBRARIES_NAME "openssl+mbedtls"
#elif defined(CONFIG_HAVE_OPENSSL)
    #define TLS_LIBRARIES_NAME "openssl"
#elif defined(CONFIG_HAVE_MBEDTLS)
    #define TLS_LIBRARIES_NAME "mbedtls"
#else
    #define TLS_LIBRARIES_NAME ""
#endif

/***************************************************************
 *              Structures
 ***************************************************************/
typedef void * hytls;
typedef void * hsskt;

/*
 *  Fields of jn_config
 *      - "library"                     str, default TLS_LIBRARY_NAME (compile-time backend)
 *
 *          Fields for library "openssl"
 *              - "trace"                       bool
 *              - "ssl_certificate"             str
 *              - "ssl_certificate_key"         str
 *              - "ssl_ciphers"                 str, default "HIGH:!aNULL:!kRSA:!PSK:!SRP:!MD5:!RC4"
 *              - "rx_buffer_size"              int, default 32*1024
 *              - "ssl_trusted_certificate"     str
 *              - "ssl_verify_depth"            int, default 2
 *              - "ssl_server_name"             str  (client only: hostname for SNI + cert verification.
 *                                                    A client that verifies is refused without it)
 *
 *          Fields for library "mbedtls"
 *              - "trace"                       bool
 *              - "ssl_certificate"             str
 *              - "ssl_certificate_key"         str
 *              - "rx_buffer_size"              int, default 32*1024
 *              - "ssl_trusted_certificate"     str
 *              - "ssl_server_name"             str  (client only: hostname for SNI + cert verification.
 *                                                    A client that verifies is refused without it)
 */

typedef struct api_tls_s {
    const char *name;
    hytls (*init)(
        hgobj gobj,
        json_t *jn_config,  // not owned
        BOOL server
    );
    void (*cleanup)(hytls ytls);
    int (*reload_certificates)(hytls ytls, json_t *jn_config /* not owned */);
    json_t *(*get_cert_info)(hytls ytls);
    const char * (*version)(hytls ytls);
    hsskt (*new_secure_filter)(
        hytls ytls,
        int (*on_handshake_done_cb)(void *user_data, int error),
        int (*on_clear_data_cb)(
            void *user_data,
            gbuffer_t *gbuf  // owned by the callback, whatever it answers
        ),
        int (*on_encrypted_data_cb)(
            void *user_data,
            gbuffer_t *gbuf // owned by the callback, whatever it answers
        ),
        void *user_data
    );
    void (*free_secure_filter)(hsskt sskt);
    int (*do_handshake)(hsskt sskt); // Must return 1 (done), 0 (in progress), -1 (failure), -2222 (sskt freed inside a callback)
    int (*encrypt_data)(                // return 0 on success, -2222 sskt freed inside, <-1000 on TLS error (c_tcp closes socket)
        hsskt sskt,
        gbuffer_t *gbuf  // owned
    );
    int (*decrypt_data)(                // return 0 on success, -2222 sskt freed inside, <-1000 on TLS error (c_tcp closes socket)
        hsskt sskt,
        gbuffer_t *gbuf  // owned
    );
    const char * (*get_last_error)(hsskt sskt);
    void (*set_trace)(hsskt sskt, BOOL set);
    int (*flush)(hsskt sskt); // flush clear and encrypted data: 0, -2222 (sskt freed inside a callback), < 0 failure
    void (*shutdown)(hsskt sskt);
    void (*set_peer_name)(hsskt sskt, const char *peername, const char *sockname);
    json_t *(*get_peer_cert_info)(hsskt sskt);
    json_t *(*read_cert_file)(hgobj gobj, const char *path);
    json_t *(*read_key_file)(hgobj gobj, const char *path);
} api_tls_t;

typedef struct { // Common to all ytls_t types
    api_tls_t *api_tls;     // HACK must be the first item in the ytls_t structures
} __ytls_t__;

/***************************************************************
 *              Prototypes
 ***************************************************************/

/**rst**
    Startup tls context

    "library"   library to use, default: TLS_LIBRARY_NAME (compile-time backend: openssl or mbedtls)
    "trace_tls" True to verbose trace.

    OPENSSL jn_config
    -----------------
        ssl_certificate         (string, required in server side)
        ssl_certificate_key     (string, required in server side)
        ssl_trusted_certificate (string, required in server side)
        ssl_verify_depth        (integer, default:2)
        ssl_ciphers             (string, default: "HIGH:!aNULL:!kRSA:!PSK:!SRP:!MD5:!RC4")
        rx_buffer_size          (integer, default: 32*1024)

**rst**/
PUBLIC hytls ytls_init(
    hgobj gobj,
    json_t *jn_config,  // not owned
    BOOL server
);

/**rst**
    Cleanup tls context
**rst**/
PUBLIC void ytls_cleanup(hytls ytls);

/**rst**
    Reload certificates without disrupting live connections.

    Builds a fresh TLS context from jn_config (same keys as ytls_init) and
    atomically swaps it into ytls. Existing secure filters (live connections)
    keep the old context alive via refcount until they close; new filters
    created after the call use the new context with the fresh certificates.

    Returns 0 on success, -1 on failure (the previous context is kept intact).
**rst**/
PUBLIC int ytls_reload_certificates(
    hytls ytls,
    json_t *jn_config   // not owned
);

/**rst**
    Return metadata about the currently loaded certificate: the server's,
    or a client's own (a client given ssl_certificate, mutual TLS).

    Fields in the returned JSON (missing when no cert is loaded):
      - "subject"    (string)  X.509 subject DN, one-line form
      - "issuer"     (string)  X.509 issuer DN, one-line form
      - "cn"         (string)  Common name of the subject (absent if none,
                               or if it holds a NUL)
      - "dns_names"  (list)    DNS names of the subjectAltName
      - "not_before" (integer) Unix ts of certificate's notBefore
      - "not_after"  (integer) Unix ts of certificate's notAfter
      - "serial"     (string)  Serial number, uppercase hex
      - "spki_sha256" (string) sha256 of its public key (SPKI, DER),
                               lowercase hex

    Returns a new json object owned by the caller, or NULL if no cert info
    is available (e.g. a client without a certificate, or backend that
    can't introspect).
**rst**/
PUBLIC json_t *ytls_get_cert_info(hytls ytls);

/**rst**
    Return the certificate that the PEER of a connection presented, after
    its handshake: the fields of ytls_get_cert_info(), and
      - "verified"   (bool)    its chain was verified against the CA
                               (ssl_trusted_certificate / ssl_use_system_ca).
                               false under ssl_verify_mode "optional" for a
                               certificate that did not verify, under
                               "request", and under "none", where nothing is
                               verified.
      - "spki_sha256" (string) sha256 of its public key (SPKI, DER), lowercase
                               hex: the same in both backends, and what
                               `openssl x509 -pubkey | openssl pkey -pubin
                               -outform DER | sha256sum` says.

    A server asks the client for a certificate when it has a CA (mode
    "optional" or "required"), or with ssl_verify_mode "request": the
    client's certificate taken as it comes, its chain not verified and not
    reported, for the owner to PIN by its spki_sha256 (a self-signed one is
    the point). Under "request" a ssl_trusted_certificate is not used, in
    both backends: "verified" is false even for a client it signs. Trust an identity read here only with "verified" true, or
    with a spki_sha256 you pinned.

    Returns a new json object owned by the caller, or NULL when the peer
    presented no certificate.
**rst**/
PUBLIC json_t *ytls_get_peer_cert_info(hytls ytls, hsskt sskt);

/**rst**
    Read the certificates of a file, with no TLS context: a certificate that
    is on disk, used by a server or not (an inventory of the certificates of
    a node). The file is PEM (one or more certificates, other PEM blocks
    such as a key are skipped) or DER (one certificate).

    "library" is the backend that reads it: "openssl" or "mbedtls", NULL or
    "" for TLS_LIBRARY_NAME. Both give the same fields and values, but the
    text of "subject" and "issuer": each library writes a DN its own way
    ("/C=US/O=Org/CN=x" and "C=US, O=Org, CN=x"), as in
    ytls_get_cert_info().

    Returns a new json object owned by the caller: the fields of
    ytls_get_cert_info() for the FIRST certificate of the file (the leaf of
    a fullchain), and
      - "certs_in_file" (integer) how many certificates were read from it

    Returns NULL, with a WARNING, when the file cannot be read or holds no
    certificate.
**rst**/
PUBLIC json_t *ytls_read_cert_file(
    hgobj gobj,
    const char *path,
    const char *library
);

/**rst**
    Read the public half of a private key file (PEM or DER, PKCS#1, PKCS#8
    or SEC1; never an encrypted one: no password is asked), to tell whether
    it is the key of a certificate. Nothing of the private half is answered.

    "library" as in ytls_read_cert_file().

    Returns a new json object owned by the caller:
      - "spki_sha256" (string) sha256 of its public key (SPKI, DER),
                               lowercase hex: the key is the one of a
                               certificate when it equals that certificate's
                               "spki_sha256"

    Returns NULL, with a WARNING, when the file cannot be read or holds no
    key that can be read without a password.
**rst**/
PUBLIC json_t *ytls_read_key_file(
    hgobj gobj,
    const char *path,
    const char *library
);

/**rst**
    Version tls
**rst**/
PUBLIC const char * ytls_version(hytls ytls);

/**rst**
    Get new secure filter.
    The filter is returned "cold": no handshake is started automatically.
    The caller must invoke ytls_do_handshake() once ready to kick off
    the TLS handshake (on the client side this emits the ClientHello;
    on the server side it is a no-op until the peer speaks first).
**rst**/
PUBLIC hsskt ytls_new_secure_filter(
    hytls ytls,
    int (*on_handshake_done_cb)(void *user_data, int error),
    int (*on_clear_data_cb)(
        void *user_data,
        gbuffer_t *gbuf  // owned by the callback, whatever it answers
    ),
    int (*on_encrypted_data_cb)(
        void *user_data,
        gbuffer_t *gbuf  // owned by the callback, whatever it answers
    ),
    void *user_data
);

/**rst**
    Shutdown secure connection: sends the close_notify, the last record of
    this side. It comes by on_encrypted_data_cb, inside this call, and the
    owner may free the session there. After it nothing more can be encrypted.
**rst**/
PUBLIC void ytls_shutdown(hytls ytls, hsskt sskt);

/**rst**
    Free secure filter
**rst**/
PUBLIC void ytls_free_secure_filter(hytls ytls, hsskt sskt);

/**rst**
    Do handshake
    Return
        1   (handshake done),
        0   (handshake in progress),
        -1  (handshake failure),
        -2222 (the sskt was freed inside a callback -- on_handshake_done_cb,
            or on_encrypted_data_cb with the handshake's bytes: its owner
            ended the connection there; touch neither the sskt nor its
            owner, which may be gone too).
    Callback on_handshake_done_cb will be called once for successfully case, or more for failure case.
    Any of the three callbacks may free the sskt (ytls_free_secure_filter())
    from inside: every call in progress then returns -2222 on its way out,
    without touching it again. Up to 7.25.21 only on_clear_data_cb was
    covered.
**rst**/
PUBLIC int ytls_do_handshake(hytls ytls, hsskt sskt);

/**rst**
    Use this function to encrypt clear data.
    The encrypted data will be returned in on_encrypted_data_cb callback.
    Return
        0       success,
        -2222   the sskt was freed inside a callback (a subscriber of the
                clear data it published while it waited dropped the
                connection, or the write of the encrypted data could not
                start): touch neither the sskt nor its owner, which may be
                gone too,
        < 0     failure (< -1000: a TLS error).
**rst**/
PUBLIC int ytls_encrypt_data(
    hytls ytls,
    hsskt sskt,
    gbuffer_t *gbuf // owned
);

/**rst**
    Use this function decrypt encrypted data.
    The clear data will be returned in on_clear_data_cb callback.
    Return
        0       success,
        -2222   the sskt was freed inside a callback (its owner dropped
                the connection there: on_clear_data_cb, on_handshake_done_cb
                or on_encrypted_data_cb): touch neither the sskt nor its
                owner, which may be gone too,
        -1      on_clear_data_cb answered an error (once or more: the
                answers are not summed: up to 7.25.22 they were),
        < -1000 a TLS error.
**rst**/
PUBLIC int ytls_decrypt_data(
    hytls ytls,
    hsskt sskt,
    gbuffer_t *gbuf // owned
);

/**rst**
    Get last error
**rst**/
PUBLIC const char *ytls_get_last_error(hytls ytls, hsskt sskt);

/**rst**
    Set trace
**rst**/
PUBLIC void ytls_set_trace(hytls ytls, hsskt sskt, BOOL set);

/**rst**
    Set the connection's peer/sock names so the backend's default-on TLS
    logs (e.g. a rejected handshake) are self-contained. Optional: callers
    that don't set them get empty names in those logs.
**rst**/
PUBLIC void ytls_set_peer_name(hytls ytls, hsskt sskt, const char *peername, const char *sockname);

/**rst**
    Flush data
    Return
        0       success,
        -2222   the sskt was freed inside a callback: touch neither the
                sskt nor its owner,
        -1      on_clear_data_cb answered an error (not a TLS error: the
                connection goes on),
        < -1000 a TLS error.
**rst**/
PUBLIC int ytls_flush(hytls ytls, hsskt sskt);

/**rst**
    Locate a readable system CA bundle file, portable across Linux distros
    (Debian/Ubuntu, RHEL/Rocky/Alma/Fedora, SUSE, Alpine). Returns a static
    string or NULL. Used by both TLS backends for "ssl_use_system_ca": a
    fully-static binary does not get the host OPENSSLDIR / SSL_CERT_FILE, and
    mbedTLS has no system trust store.
**rst**/
PUBLIC const char *ytls_get_system_ca_bundle(void);


#ifdef __cplusplus
}
#endif
