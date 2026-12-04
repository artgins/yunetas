/****************************************************************************
 *          test_verifying_server_resume.c
 *
 *          A client that kept a TLS session connects again to a server
 *          that verifies its clients.
 *
 *          The server is ytls' OpenSSL backend. The client is OpenSSL's API
 *          used directly, as a third-party client is (a browser, Python,
 *          curl): it keeps the session the server gives it and offers it at
 *          its next connection. C_TCP, Yuneta's own client, keeps none.
 *          The handshake runs by pumping the encrypted bytes between the
 *          client's memory BIOs and a server filter (no sockets).
 *
 *          Up to 7.33.0 a server context that verified (ssl_verify_mode
 *          "required", "optional" -- the default with a CA -- or "request")
 *          had no session id context: OpenSSL went on sending tickets, and
 *          aborted the handshake of the client that came back with one
 *          ("session id context uninitialized"), each time it offered it.
 *          Now such a server resumes nothing: it sends no ticket and keeps
 *          no session, so every connection is a full handshake, and the
 *          certificate of the client is verified in each one.
 *
 *          For TLS 1.2 and TLS 1.3:
 *              1. a server that does NOT verify: the second connection is
 *                 resumed, as always;
 *              2. "required", "optional" and "request", the client with a
 *                 certificate: the first handshake ends; the client was
 *                 given no session to keep; a second connection ends too;
 *              3. the same servers, the client offering the session a
 *                 server that does not verify gave it: a full handshake.
 *
 *          Needs the OpenSSL backend; skipped without it.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#define APP "test_verifying_server_resume"

#include <stdio.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

#include <yuneta_config.h>
#include <gobj.h>
#include <kwid.h>
#include <helpers.h>
#include <gbuffer.h>
#include <glogger.h>
#include <testing.h>
#include <ytls.h>

#ifndef CONFIG_HAVE_OPENSSL

int main(int argc, char *argv[])
{
    (void)argc; (void)argv;
    printf("%s: SKIP (CONFIG_HAVE_OPENSSL not set)\n", APP);
    return 0;
}

#else /* CONFIG_HAVE_OPENSSL */

#include <openssl/ssl.h>
#include <openssl/err.h>

/***************************************************************
 *              Constants
 ***************************************************************/
#define TMP_DIR     "/tmp/ytls_verifying_server_resume"
#define CERT_PATH   TMP_DIR "/cert.pem"
#define KEY_PATH    TMP_DIR "/key.pem"

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE int global_result = 0;

PRIVATE int tag_server = 1;
PRIVATE gbuffer_t *srv_to_cli = NULL;   /* encrypted bytes server -> client */
PRIVATE int server_done = 0;            /* the server's handshake callback fired */
PRIVATE int server_error = 0;           /* and its error */

PRIVATE SSL_SESSION *kept = NULL;       /* the session the client keeps */

/***************************************************************
 *              Prototypes
 ***************************************************************/
PRIVATE int on_handshake_done(void *user_data, int error);
PRIVATE int on_clear_data(void *user_data, gbuffer_t *gbuf);
PRIVATE int on_encrypted_data(void *user_data, gbuffer_t *gbuf);

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void ok_or_fail(int cond, const char *version, const char *mode, const char *name)
{
    if(cond) {
        printf("ok   [%s, server %s] %s\n", version, mode, name);
    } else {
        printf("FAIL [%s, server %s] %s\n", version, mode, name);
        global_result += -1;
    }
}

/***************************************************************************
 *  A self-signed certificate: the server's, the client's, and the CA of
 *  both
 ***************************************************************************/
PRIVATE int make_cert(void)
{
    if(mkdir(TMP_DIR, 0700) != 0) {
        return -1;
    }
    char cmd[3*PATH_MAX];
    snprintf(cmd, sizeof(cmd),
        "openssl req -x509 -newkey rsa:2048 -nodes -sha256 -days 30 "
        "-keyout '%s' -out '%s' -subj '/CN=localhost' "
        "-addext 'subjectAltName=DNS:localhost' >/dev/null 2>&1",
        KEY_PATH, CERT_PATH
    );
    return system(cmd) == 0? 0 : -1;
}

/***************************************************************************
 *  The client keeps the last session the server gave it
 ***************************************************************************/
PRIVATE int client_new_session(SSL *ssl, SSL_SESSION *session)
{
    (void)ssl;
    if(kept) {
        SSL_SESSION_free(kept);
    }
    kept = session;
    return 1;   // the session is ours
}

/***************************************************************************
 *  A server of ytls, in this verify mode ("" : it does not verify)
 ***************************************************************************/
PRIVATE hytls make_server(const char *mode)
{
    json_t *cfg = json_pack("{s:s, s:s, s:s}",
        "library",              "openssl",
        "ssl_certificate",      CERT_PATH,
        "ssl_certificate_key",  KEY_PATH
    );
    if(!empty_string(mode)) {
        json_object_set_new(cfg, "ssl_trusted_certificate", json_string(CERT_PATH));
        json_object_set_new(cfg, "ssl_verify_mode", json_string(mode));
    }
    hytls ytls = ytls_init(0, cfg, TRUE);
    JSON_DECREF(cfg)
    return ytls;
}

/***************************************************************************
 *  A client of OpenSSL, as a third-party one: it has a certificate, and
 *  keeps the sessions it is given
 ***************************************************************************/
PRIVATE SSL_CTX *make_client(int version)
{
    SSL_CTX *ctx = SSL_CTX_new(TLS_client_method());
    if(!ctx) {
        return NULL;
    }
    SSL_CTX_set_min_proto_version(ctx, version);
    SSL_CTX_set_max_proto_version(ctx, version);
    if(SSL_CTX_use_certificate_chain_file(ctx, CERT_PATH) != 1 ||
            SSL_CTX_use_PrivateKey_file(ctx, KEY_PATH, SSL_FILETYPE_PEM) != 1) {
        SSL_CTX_free(ctx);
        return NULL;
    }
    SSL_CTX_set_session_cache_mode(ctx, SSL_SESS_CACHE_CLIENT|SSL_SESS_CACHE_NO_INTERNAL);
    SSL_CTX_sess_set_new_cb(ctx, client_new_session);
    return ctx;
}

/***************************************************************************
 *  One connection of the client to the server, offering `offer` if any.
 *  Return 1: the handshake ended on both sides, resumed;
 *         0: it ended on both sides, a full handshake;
 *        -1: it did not end.
 ***************************************************************************/
PRIVATE int connect_once(hytls s_ytls, SSL_CTX *c_ctx, SSL_SESSION *offer)
{
    int ret = -1;

    server_done = 0;
    server_error = 0;
    srv_to_cli = gbuffer_create(64*1024, 64*1024);

    hsskt s = ytls_new_secure_filter(
        s_ytls, on_handshake_done, on_clear_data, on_encrypted_data, &tag_server
    );
    SSL *c = SSL_new(c_ctx);
    if(!s || !c) {
        if(s) {
            ytls_free_secure_filter(s_ytls, s);
        }
        if(c) {
            SSL_free(c);
        }
        GBUFFER_DECREF(srv_to_cli)
        return -1;
    }
    SSL_set_bio(c, BIO_new(BIO_s_mem()), BIO_new(BIO_s_mem()));
    SSL_set_connect_state(c);
    if(offer) {
        SSL_set_session(c, offer);
    }

    ytls_do_handshake(s_ytls, s);
    int client_done = 0;
    for(int i = 0; i < 50; i++) {
        /*
         *  The client: its handshake, or after it a read, which takes the
         *  tickets of TLS 1.3 (they come behind the handshake)
         */
        char bf[16*1024];
        if(!client_done) {
            if(SSL_do_handshake(c) == 1) {
                client_done = 1;
            }
        } else {
            SSL_read(c, bf, sizeof(bf));
        }
        ERR_clear_error();

        /*
         *  client -> server
         */
        int n = BIO_read(SSL_get_wbio(c), bf, sizeof(bf));
        if(n > 0) {
            gbuffer_t *g = gbuffer_create(n, n);
            gbuffer_append(g, bf, n);
            ytls_decrypt_data(s_ytls, s, g);    /* takes ownership */
        }

        /*
         *  server -> client
         */
        size_t m = gbuffer_leftbytes(srv_to_cli);
        if(m > 0) {
            BIO_write(SSL_get_rbio(c), gbuffer_cur_rd_pointer(srv_to_cli), (int)m);
            gbuffer_clear(srv_to_cli);
        }

        if(n <= 0 && m == 0 && (server_done || i > 10)) {
            break;
        }
    }
    if(client_done && server_done && server_error == 0) {
        ret = SSL_session_reused(c)? 1 : 0;
    }

    SSL_set_shutdown(c, SSL_SENT_SHUTDOWN|SSL_RECEIVED_SHUTDOWN);
    SSL_free(c);
    ytls_free_secure_filter(s_ytls, s);
    GBUFFER_DECREF(srv_to_cli)
    return ret;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void forget_session(void)
{
    if(kept) {
        SSL_SESSION_free(kept);
        kept = NULL;
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void test_version(int version, const char *version_name)
{
    SSL_CTX *c_ctx = make_client(version);
    if(!c_ctx) {
        ok_or_fail(0, version_name, "", "the client context is made");
        return;
    }

    /*
     *  1. A server that does not verify resumes
     */
    SSL_SESSION *plain_session = NULL;  /* what the plain server gave, for 3 */
    hytls s_ytls = make_server("");
    if(!s_ytls) {
        ok_or_fail(0, version_name, "not verifying", "the server context is made");
    } else {
        forget_session();
        ok_or_fail(connect_once(s_ytls, c_ctx, NULL) == 0,
            version_name, "not verifying", "1 the first handshake ends");
        ok_or_fail(kept != NULL,
            version_name, "not verifying", "1 the client is given a session");
        ok_or_fail(kept && connect_once(s_ytls, c_ctx, kept) == 1,
            version_name, "not verifying", "1 the second connection is resumed");
        plain_session = kept;
        kept = NULL;
        ytls_cleanup(s_ytls);
    }

    /*
     *  2. and 3. A server that verifies does not, and aborts nobody
     */
    static const char *modes[] = {"required", "optional", "request"};
    for(size_t i = 0; i < ARRAY_SIZE(modes); i++) {
        const char *mode = modes[i];
        s_ytls = make_server(mode);
        if(!s_ytls) {
            ok_or_fail(0, version_name, mode, "the server context is made");
            continue;
        }
        forget_session();
        ok_or_fail(connect_once(s_ytls, c_ctx, NULL) == 0,
            version_name, mode, "2 the first handshake ends");
        ok_or_fail(kept == NULL,
            version_name, mode, "2 the client is given no session to resume");
        ok_or_fail(connect_once(s_ytls, c_ctx, kept) == 0,
            version_name, mode, "2 a second connection ends, a full handshake");
        ok_or_fail(plain_session && connect_once(s_ytls, c_ctx, plain_session) == 0,
            version_name, mode, "3 a connection that offers another server's session ends, a full handshake");
        ytls_cleanup(s_ytls);
    }

    forget_session();
    if(plain_session) {
        SSL_SESSION_free(plain_session);
    }
    SSL_CTX_free(c_ctx);
}

/***************************************************************************
 *              Test
 ***************************************************************************/
int main(int argc, char *argv[])
{
    gbmem_setup(
        0,          // mem_max_block, the default
        0,          // mem_max_system_memory, the default
        FALSE,      // use_own_system_memory
        0,          // mem_min_block
        0           // mem_superblock
    );

    sys_malloc_fn_t malloc_func;
    sys_free_fn_t free_func;

    gbmem_get_json_allocators(&malloc_func, &free_func);
    json_set_alloc_funcs(malloc_func, free_func);

    gobj_start_up(
        argc,
        argv,
        NULL,   // jn_global_settings
        NULL,   // persistent_attrs
        NULL,   // global_command_parser
        NULL,   // global_stats_parser
        NULL,   // global_authz_checker
        NULL    // global_authentication_parser
    );

    gobj_log_add_handler("stdout", "stdout", LOG_OPT_ALL, 0);

    if(is_directory(TMP_DIR)) {
        rmrdir(TMP_DIR);
    }
    if(make_cert() != 0) {
        printf("FAIL the certificate cannot be made (is `openssl` installed?)\n");
        global_result += -1;
    } else {
        test_version(TLS1_2_VERSION, "TLS 1.2");
        test_version(TLS1_3_VERSION, "TLS 1.3");
    }
    if(is_directory(TMP_DIR)) {
        rmrdir(TMP_DIR);
    }

    gobj_end();

    if(get_cur_system_memory() != 0) {
        printf("FAIL system memory not free: %lu\n", (unsigned long)get_cur_system_memory());
        print_track_mem();
        global_result += -1;
    }

    printf("\n%s: %s\n", APP, global_result == 0 ? "PASS" : "FAIL");
    return test_exit_code(global_result);
}

/***************************************************************************
 *  Filter callbacks of the server
 ***************************************************************************/
PRIVATE int on_handshake_done(void *user_data, int error)
{
    (void)user_data;
    server_done = 1;
    server_error = error;
    return 0;
}

PRIVATE int on_clear_data(void *user_data, gbuffer_t *gbuf)
{
    (void)user_data;
    GBUFFER_DECREF(gbuf)
    return 0;
}

PRIVATE int on_encrypted_data(void *user_data, gbuffer_t *gbuf)
{
    (void)user_data;
    size_t n = gbuffer_leftbytes(gbuf);
    if(n > 0 && srv_to_cli) {
        gbuffer_append(srv_to_cli, gbuffer_cur_rd_pointer(gbuf), n);
    }
    GBUFFER_DECREF(gbuf)
    return 0;
}

#endif /* CONFIG_HAVE_OPENSSL */
