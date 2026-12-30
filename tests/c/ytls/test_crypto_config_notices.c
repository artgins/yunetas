/****************************************************************************
 *          test_crypto_config_notices.c
 *
 *          A key of the crypto config that does not do what it says is said,
 *          on each backend compiled in.
 *
 *          openssl:
 *              - ssl_ciphers that names no cipher: one ERROR, the context is
 *                made and speaks TLS 1.3 only
 *              - ssl_ciphers that cannot be parsed: one ERROR, the default list
 *              - a good list, and none: nothing said
 *          Up to 7.44.5 none of them was said (the answer 0 of
 *          SSL_CTX_set_cipher_list() was taken for a success).
 *
 *          mbedtls:
 *              - ssl_ciphers, ssl_verify_depth and ssl_disable_renegotiation
 *                false are not applied: one WARNING each
 *              - none of them: nothing said
 *              - ssl_trusted_certificate with a CA that it reads and another
 *                that it does not (Ed25519): the context is made, one WARNING
 *                with the count. Up to 7.44.5 the file was refused whole
 *              - only the one that it does not read: refused, one ERROR
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#define APP "test_crypto_config_notices"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <syslog.h>
#include <sys/stat.h>

#include <yuneta_config.h>
#include <gobj.h>
#include <kwid.h>
#include <gbuffer.h>
#include <glogger.h>
#include <ytls.h>

/***************************************************************
 *              Constants
 ***************************************************************/
#define TMP_DIR         "/tmp/ytls_crypto_config_notices"
#define CERT_PATH       (TMP_DIR "/cert.pem")
#define KEY_PATH        (TMP_DIR "/key.pem")
#define ED_CERT_PATH    (TMP_DIR "/ed.pem")
#define ED_KEY_PATH     (TMP_DIR "/ed_key.pem")
#define BOTH_PATH       (TMP_DIR "/both.pem")

#define CAPTURE_BUFSZ   (64 * 1024)

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE char    capture_buf[CAPTURE_BUFSZ];
PRIVATE size_t  capture_len = 0;
PRIVATE int     n_errors = 0;
PRIVATE int     n_warnings = 0;
PRIVATE int     failed = 0;

/***************************************************************************
 *  Counts the errors and warnings, and keeps their text
 ***************************************************************************/
PRIVATE int capture_write_fn(void *v, int priority, const char *bf, size_t len)
{
    if(priority <= LOG_ERR) {
        n_errors++;
    } else if(priority == LOG_WARNING) {
        n_warnings++;
    } else {
        return 0;
    }
    if(capture_len + len + 2 < CAPTURE_BUFSZ) {
        memcpy(capture_buf + capture_len, bf, len);
        capture_len += len;
        capture_buf[capture_len++] = '\n';
        capture_buf[capture_len] = 0;
    }
    return 0;
}

PRIVATE void capture_reset(void)
{
    capture_len = 0;
    capture_buf[0] = 0;
    n_errors = 0;
    n_warnings = 0;
}

/***************************************************************************
 *  Make a context with `cfg` (owned) and look at what was said
 ***************************************************************************/
PRIVATE void check(
    const char *what,
    json_t *cfg,        // owned
    BOOL server,
    BOOL made,
    int errors,
    int warnings,
    const char *text1,
    const char *text2,
    const char *text3
)
{
    capture_reset();
    hytls ytls = ytls_init(0, cfg, server);
    JSON_DECREF(cfg)

    const char *texts[] = {text1, text2, text3};
    BOOL ok = TRUE;
    if((ytls?TRUE:FALSE) != made) {
        printf("%s: %s: context made %d, expected %d\n", APP, what, ytls?1:0, made);
        ok = FALSE;
    }
    if(n_errors != errors || n_warnings != warnings) {
        printf("%s: %s: %d errors and %d warnings, expected %d and %d\n",
            APP, what, n_errors, n_warnings, errors, warnings
        );
        ok = FALSE;
    }
    for(int i=0; i<(int)ARRAY_SIZE(texts); i++) {
        if(texts[i] && !strstr(capture_buf, texts[i])) {
            printf("%s: %s: not said: %s\n", APP, what, texts[i]);
            ok = FALSE;
        }
    }
    if(ok) {
        printf("%s: %s: ok\n", APP, what);
    } else {
        printf("%s", capture_buf);
        failed++;
    }

    if(ytls) {
        ytls_cleanup(ytls);
    }
}

/***************************************************************************
 *  The certificates: one that both libraries read, one that mbedTLS does not
 ***************************************************************************/
PRIVATE void cleanup_tmp(void)
{
    unlink(CERT_PATH);
    unlink(KEY_PATH);
    unlink(ED_CERT_PATH);
    unlink(ED_KEY_PATH);
    unlink(BOTH_PATH);
    rmdir(TMP_DIR);
}

PRIVATE int make_certificates(void)
{
    const char *cmds[] = {
        "openssl req -x509 -newkey rsa:2048 -nodes -sha256 -days 30 "
        "-keyout '" TMP_DIR "/key.pem' -out '" TMP_DIR "/cert.pem' -subj '/CN=rsa' >/dev/null 2>&1",

        "openssl req -x509 -newkey ed25519 -nodes -days 30 "
        "-keyout '" TMP_DIR "/ed_key.pem' -out '" TMP_DIR "/ed.pem' -subj '/CN=ed25519' >/dev/null 2>&1",

        "cat '" TMP_DIR "/cert.pem' '" TMP_DIR "/ed.pem' > '" TMP_DIR "/both.pem'"
    };
    if(mkdir(TMP_DIR, 0700) != 0) {
        return -1;
    }
    for(int i=0; i<(int)ARRAY_SIZE(cmds); i++) {
        if(system(cmds[i]) != 0) {
            return -1;
        }
    }
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *server_config(const char *library)
{
    return json_pack("{s:s, s:s, s:s}",
        "library", library,
        "ssl_certificate", CERT_PATH,
        "ssl_certificate_key", KEY_PATH
    );
}

PRIVATE json_t *client_config(const char *library, const char *trusted)
{
    return json_pack("{s:s, s:s}",
        "library", library,
        "ssl_trusted_certificate", trusted
    );
}

#ifdef CONFIG_HAVE_OPENSSL
PRIVATE void test_openssl(void)
{
    json_t *cfg = server_config("openssl");
    check("openssl, no ssl_ciphers", cfg, TRUE, TRUE, 0, 0, 0, 0, 0);

    cfg = server_config("openssl");
    json_object_set_new(cfg, "ssl_ciphers", json_string("ECDHE-RSA-AES128-GCM-SHA256"));
    check("openssl, a good list", cfg, TRUE, TRUE, 0, 0, 0, 0, 0);

    cfg = server_config("openssl");
    json_object_set_new(cfg, "ssl_ciphers", json_string("NO-SUCH-CIPHER"));
    check("openssl, no cipher selected", cfg, TRUE, TRUE, 1, 0,
        "ssl_ciphers selects no cipher of TLS 1.2: only TLS 1.3 connects", "NO-SUCH-CIPHER", 0
    );

    cfg = server_config("openssl");
    json_object_set_new(cfg, "ssl_ciphers", json_string("HIGH:@NOSUCHCOMMAND"));
    check("openssl, a list that cannot be parsed", cfg, TRUE, TRUE, 1, 0,
        "Cannot parse ssl_ciphers, using the default list", "@NOSUCHCOMMAND", 0
    );

    check("openssl, a CA file with an Ed25519 one",
        client_config("openssl", BOTH_PATH), FALSE, TRUE, 0, 0, 0, 0, 0
    );
}
#endif

#ifdef CONFIG_HAVE_MBEDTLS
PRIVATE void test_mbedtls(void)
{
    json_t *cfg = server_config("mbedtls");
    json_object_set_new(cfg, "ssl_disable_renegotiation", json_true());
    json_object_set_new(cfg, "ssl_ciphers", json_string(""));
    check("mbedtls, no key to ignore", cfg, TRUE, TRUE, 0, 0, 0, 0, 0);

    cfg = server_config("mbedtls");
    json_object_set_new(cfg, "ssl_ciphers", json_string("ECDHE-RSA-AES128-GCM-SHA256"));
    json_object_set_new(cfg, "ssl_verify_depth", json_integer(1));
    json_object_set_new(cfg, "ssl_disable_renegotiation", json_false());
    check("mbedtls, the three keys", cfg, TRUE, TRUE, 0, 3,
        "\"ssl_ciphers\"", "\"ssl_verify_depth\"", "\"ssl_disable_renegotiation\""
    );

    check("mbedtls, a CA file that it reads whole",
        client_config("mbedtls", CERT_PATH), FALSE, TRUE, 0, 0, 0, 0, 0
    );
    check("mbedtls, a CA file with one that it cannot read",
        client_config("mbedtls", BOTH_PATH), FALSE, TRUE, 0, 1,
        "ssl_trusted_certificate: some certificates not loaded", "\"not_loaded\": 1", 0
    );
    check("mbedtls, a CA file that it cannot read",
        client_config("mbedtls", ED_CERT_PATH), FALSE, FALSE, 1, 0,
        "FAILED for trusted cert", 0, 0
    );
}
#endif

/***************************************************************************
 *              Main
 ***************************************************************************/
int main(int argc, char *argv[])
{
    gobj_start_up(argc, argv, NULL, NULL, NULL, NULL, NULL, NULL);
    gobj_log_register_handler("capture", 0, capture_write_fn, 0);
    gobj_log_add_handler("capture", "capture", LOG_OPT_ALL, 0);

    cleanup_tmp();
    if(make_certificates() != 0) {
        printf("%s: cannot make the certificates (is `openssl` installed?)\n", APP);
        failed++;
    } else {
#ifdef CONFIG_HAVE_OPENSSL
        test_openssl();
#endif
#ifdef CONFIG_HAVE_MBEDTLS
        test_mbedtls();
#endif
    }
    cleanup_tmp();

    gobj_log_del_handler("capture");
    gobj_end();

    size_t leaked = get_cur_system_memory();
    if(leaked != 0) {
        printf("%s: memory not free: %zu\n", APP, leaked);
        failed++;
    }

    printf("%s: %s\n", APP, failed? "FAIL" : "PASS");
    return failed? -1 : 0;
}
