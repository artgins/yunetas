/****************************************************************************
 *          test_control_answers.c
 *
 *  What the TLS engine answers by itself, while it reads, goes to the peer
 *  at once.
 *
 *  After the handshake a peer can ask the engine for things that are no data
 *  of the yuno: a renegotiation (TLS 1.2; it is refused with an alert) or a
 *  change of keys (TLS 1.3; it is answered with another). The engine leaves
 *  its answer in the memory where the encrypted bytes wait to be sent. Up to
 *  7.44.5 nobody sent them until the next write of the yuno: a peer that
 *  repeats the request made that memory grow (with OpenSSL with no limit),
 *  before any login.
 *
 *  The client is OpenSSL, as a third-party one. The server is each backend
 *  of ytls compiled in.
 *
 *      1. TLS 1.2, a renegotiation: the alert is sent inside
 *         ytls_decrypt_data(), and the session goes on.
 *      2. TLS 1.3, 100 changes of keys (OpenSSL; mbedTLS does not know
 *         them): the answers are sent while they come.
 *      3. A record that does not decrypt: a WARNING with the name of the
 *         peer, no ERROR, and the session ends.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#define APP "test_control_answers"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <syslog.h>
#include <unistd.h>
#include <sys/stat.h>

#include <yuneta_config.h>
#include <gobj.h>
#include <kwid.h>
#include <gbuffer.h>
#include <glogger.h>
#include <helpers.h>
#include <testing.h>
#include <ytls.h>

#ifndef CONFIG_HAVE_OPENSSL

int main(int argc, char *argv[])
{
    (void)argc;
    (void)argv;
    printf("%s: SKIP (CONFIG_HAVE_OPENSSL not set)\n", APP);
    return 0;
}

#else /* CONFIG_HAVE_OPENSSL */

#include <openssl/ssl.h>
#include <openssl/err.h>

/***************************************************************
 *              Constants
 ***************************************************************/
#define TMP_DIR     "/tmp/ytls_control_answers"
#define CERT_PATH   TMP_DIR "/cert.pem"
#define KEY_PATH    TMP_DIR "/key.pem"
#define PEERNAME    "10.1.1.1:5555"

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE int global_result = 0;

PRIVATE hytls s_ytls = NULL;
PRIVATE hsskt s_sskt = NULL;
PRIVATE SSL_CTX *c_ctx = NULL;
PRIVATE SSL *c_ssl = NULL;

PRIVATE gbuffer_t *srv_to_cli = NULL;   // encrypted bytes server -> client
PRIVATE int server_done = 0;
PRIVATE int server_error = 0;
PRIVATE char clear_text[256];           // what the server read last

PRIVATE int warnings = 0;
PRIVATE int warnings_with_peer = 0;
PRIVATE int errors = 0;

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void ok_or_fail(int cond, const char *library, const char *name)
{
    if(cond) {
        printf("ok   [%s] %s\n", library, name);
    } else {
        printf("FAIL [%s] %s\n", library, name);
        global_result += -1;
    }
}

PRIVATE int count_log(void *h, int priority, const char *bf, size_t len)
{
    (void)h;
    (void)len;
    if(priority <= LOG_ERR) {
        errors++;
    } else if(priority == LOG_WARNING) {
        warnings++;
        if(strstr(bf, PEERNAME)) {
            warnings_with_peer++;
        }
    }
    return 0;
}

/***************************************************************************
 *  Callbacks of the server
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
    size_t n = gbuffer_leftbytes(gbuf);
    snprintf(clear_text, sizeof(clear_text), "%.*s", (int)n, (char *)gbuffer_cur_rd_pointer(gbuf));
    GBUFFER_DECREF(gbuf)
    return 0;
}

PRIVATE int on_encrypted_data(void *user_data, gbuffer_t *gbuf)
{
    (void)user_data;
    gbuffer_append(srv_to_cli, gbuffer_cur_rd_pointer(gbuf), gbuffer_leftbytes(gbuf));
    GBUFFER_DECREF(gbuf)
    return 0;
}

/***************************************************************************
 *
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
 *  What the client has to send, into the server. Return the answer of
 *  ytls_decrypt_data(), or 1 when there was nothing.
 ***************************************************************************/
PRIVATE int client_to_server(BOOL spoil)
{
    char bf[16*1024];
    int n = BIO_read(SSL_get_wbio(c_ssl), bf, sizeof(bf));
    if(n <= 0) {
        return 1;
    }
    if(spoil) {
        bf[n-1] ^= 0x55;
    }
    gbuffer_t *gbuf = gbuffer_create((size_t)n, (size_t)n);
    gbuffer_append(gbuf, bf, (size_t)n);
    return ytls_decrypt_data(s_ytls, s_sskt, gbuf);
}

/***************************************************************************
 *  What the server sent, into the client. Return the bytes.
 ***************************************************************************/
PRIVATE int server_to_client(void)
{
    int n = (int)gbuffer_leftbytes(srv_to_cli);
    if(n > 0) {
        BIO_write(SSL_get_rbio(c_ssl), gbuffer_cur_rd_pointer(srv_to_cli), n);
        gbuffer_clear(srv_to_cli);
    }
    return n;
}

PRIVATE void client_reads(void)
{
    char bf[16*1024];
    SSL_read(c_ssl, bf, sizeof(bf));
    ERR_clear_error();
}

/***************************************************************************
 *  A session of the client with the server, its handshake done and nothing
 *  on its way
 ***************************************************************************/
PRIVATE int open_session(const char *library, int version)
{
    server_done = 0;
    server_error = 0;
    clear_text[0] = 0;
    warnings = 0;
    warnings_with_peer = 0;
    errors = 0;
    srv_to_cli = gbuffer_create(64*1024, 64*1024);

    json_t *cfg = json_pack("{s:s, s:s, s:s}",
        "library",              library,
        "ssl_certificate",      CERT_PATH,
        "ssl_certificate_key",  KEY_PATH
    );
    s_ytls = ytls_init(0, cfg, TRUE);
    JSON_DECREF(cfg)
    if(!s_ytls) {
        return -1;
    }
    s_sskt = ytls_new_secure_filter(s_ytls, on_handshake_done, on_clear_data, on_encrypted_data, NULL);
    if(!s_sskt) {
        return -1;
    }
    ytls_set_peer_name(s_ytls, s_sskt, PEERNAME, "10.1.1.2:443");

    c_ctx = SSL_CTX_new(TLS_client_method());
    SSL_CTX_set_min_proto_version(c_ctx, version);
    SSL_CTX_set_max_proto_version(c_ctx, version);
    c_ssl = SSL_new(c_ctx);
    SSL_set_bio(c_ssl, BIO_new(BIO_s_mem()), BIO_new(BIO_s_mem()));
    SSL_set_connect_state(c_ssl);

    ytls_do_handshake(s_ytls, s_sskt);
    int client_done = 0;
    for(int i = 0; i < 20; i++) {
        if(!client_done) {
            client_done = SSL_do_handshake(c_ssl) == 1? 1 : 0;
            ERR_clear_error();
        } else {
            client_reads();     // the tickets of TLS 1.3
        }
        client_to_server(FALSE);
        server_to_client();
    }
    return client_done && server_done && server_error == 0? 0 : -1;
}

PRIVATE void close_session(void)
{
    if(c_ssl) {
        SSL_set_shutdown(c_ssl, SSL_SENT_SHUTDOWN|SSL_RECEIVED_SHUTDOWN);
        SSL_free(c_ssl);
        c_ssl = NULL;
    }
    if(c_ctx) {
        SSL_CTX_free(c_ctx);
        c_ctx = NULL;
    }
    if(s_sskt) {
        ytls_free_secure_filter(s_ytls, s_sskt);
        s_sskt = NULL;
    }
    if(s_ytls) {
        ytls_cleanup(s_ytls);
        s_ytls = NULL;
    }
    GBUFFER_DECREF(srv_to_cli)
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void test_library(const char *library)
{
    /*
     *  1. A renegotiation
     */
    if(open_session(library, TLS1_2_VERSION) < 0) {
        ok_or_fail(0, library, "1 the handshake of TLS 1.2 ends");
    } else {
        SSL_renegotiate(c_ssl);
        SSL_do_handshake(c_ssl);
        ERR_clear_error();
        int ret = client_to_server(FALSE);
        ok_or_fail(ret == 0, library, "1 a renegotiation does not end the session");
        ok_or_fail(gbuffer_leftbytes(srv_to_cli) > 0, library, "1 its alert is sent at once");
        ok_or_fail(errors == 0, library, "1 no ERROR");
    }
    close_session();

    /*
     *  2. The changes of keys
     */
    if(strcmp(library, "openssl") == 0) {
        if(open_session(library, TLS1_3_VERSION) < 0) {
            ok_or_fail(0, library, "2 the handshake of TLS 1.3 ends");
        } else {
            int asked = 0;
            int answered = 0;
            for(int i = 0; i < 100; i++) {
                SSL_key_update(c_ssl, SSL_KEY_UPDATE_REQUESTED);
                SSL_do_handshake(c_ssl);
                ERR_clear_error();
                int ret = client_to_server(FALSE);
                if(ret != 1) {
                    asked++;
                }
                if(ret == 0 && server_to_client() > 0) {
                    answered++;
                }
                client_reads();
            }
            /*  OpenSSL writes the answer to the first one with the second  */
            ok_or_fail(asked == 100 && answered == 99, library, "2 the changes of keys are answered while they come");
            SSL_write(c_ssl, "hello", 5);
            client_to_server(FALSE);
            ok_or_fail(strcmp(clear_text, "hello") == 0, library, "2 the session goes on");
            ok_or_fail(errors == 0 && warnings == 0, library, "2 no log");
        }
        close_session();
    }

    /*
     *  3. A record that does not decrypt
     */
    if(open_session(library, TLS1_2_VERSION) < 0) {
        ok_or_fail(0, library, "3 the handshake of TLS 1.2 ends");
    } else {
        SSL_write(c_ssl, "hello", 5);
        int ret = client_to_server(TRUE);
        ok_or_fail(ret == -1111, library, "3 a bad record ends the session");
        ok_or_fail(errors == 0, library, "3 no ERROR");
        ok_or_fail(warnings == 1 && warnings_with_peer == 1, library, "3 one WARNING, with the peer");
    }
    close_session();
}

/***************************************************************************
 *              Test
 ***************************************************************************/
int main(int argc, char *argv[])
{
    gbmem_setup(
        0,          // mem_max_block, the default
        0           // mem_max_system_memory, the default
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
    gobj_log_register_handler("count", 0, count_log, 0);
    gobj_log_add_handler("count", "count", LOG_OPT_ALL, 0);

    if(is_directory(TMP_DIR)) {
        rmrdir(TMP_DIR);
    }
    if(make_cert() != 0) {
        printf("FAIL the certificate cannot be made (is `openssl` installed?)\n");
        global_result += -1;
    } else {
        test_library("openssl");
#ifdef CONFIG_HAVE_MBEDTLS
        test_library("mbedtls");
#endif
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

#endif /* CONFIG_HAVE_OPENSSL */
