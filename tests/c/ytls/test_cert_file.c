/****************************************************************************
 *          test_cert_file.c
 *
 *          ytls_read_cert_file() and ytls_read_key_file(): a certificate
 *          and a key read from disk with no TLS context, as the agent's
 *          info-certs reads the certificates of a node. On every backend
 *          compiled in (openssl, mbedtls).
 *
 *          A private CA signs an RSA leaf (CN=leaf.example, two DNS names)
 *          and an EC leaf (CN=ec.example). The expected spki_sha256 is what
 *          `openssl x509 -pubkey | openssl pkey -pubin -outform DER |
 *          sha256sum` says of each certificate.
 *
 *          Test 1: a fullchain (leaf + CA): the leaf's fields, two
 *                  certificates, not self-signed, its spki_sha256
 *          Test 2: the leaf in DER: one certificate, the same spki_sha256
 *          Test 3: a PEM with the key block BEFORE the certificate: the
 *                  key block is skipped
 *          Test 4: the key of the RSA leaf in PKCS#8, PKCS#1 and DER, and
 *                  the key of the EC leaf in SEC1 and PKCS#8: each gives
 *                  the spki_sha256 of its certificate. The CA's key does
 *                  not
 *          Test 5: what is not read, each with one WARNING: a text file, a
 *                  missing file, a key file read as a certificate, a
 *                  certificate read as a key, an encrypted key (no password
 *                  is asked)
 *          Test 6: an empty path and a library that is not compiled in:
 *                  NULL with one ERROR
 *          Test 7: with both backends compiled in, the two answers of a
 *                  certificate are the same json, but subject and issuer:
 *                  each library writes a DN its own way
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#define APP "test_cert_file"

#include <stdio.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <syslog.h>
#include <sys/stat.h>

#include <yuneta_config.h>
#include <gobj.h>
#include <kwid.h>
#include <helpers.h>
#include <glogger.h>
#include <ytls.h>

/***************************************************************
 *              Constants
 ***************************************************************/
#define TMP_DIR             "/tmp/ytls_cert_file"
#define CA_PEM              TMP_DIR "/ca.pem"
#define CA_KEY              TMP_DIR "/ca.key"
#define LEAF_PEM            TMP_DIR "/leaf.pem"
#define LEAF_KEY            TMP_DIR "/leaf.key"         // PKCS#8, as `openssl req -nodes` writes it
#define LEAF_KEY_PKCS1      TMP_DIR "/leaf.pkcs1.key"
#define LEAF_KEY_DER        TMP_DIR "/leaf.key.der"
#define LEAF_DER            TMP_DIR "/leaf.der"
#define LEAF_FULLCHAIN      TMP_DIR "/leaf.fullchain.pem"
#define LEAF_KEY_AND_CERT   TMP_DIR "/leaf.key_and_cert.pem"
#define EC_PEM              TMP_DIR "/ec.pem"
#define EC_KEY              TMP_DIR "/ec.key"           // SEC1
#define EC_KEY_PKCS8        TMP_DIR "/ec.pkcs8.key"
#define ENCRYPTED_KEY       TMP_DIR "/encrypted.key"
#define TEXT_FILE           TMP_DIR "/text.crt"
#define MISSING_FILE        TMP_DIR "/missing.crt"

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE int global_result = 0;
PRIVATE int captured_warnings = 0;
PRIVATE int captured_errors = 0;

PRIVATE char spki_leaf[SHA256_HEX_LEN + 1];
PRIVATE char spki_ec[SHA256_HEX_LEN + 1];
PRIVATE char spki_ca[SHA256_HEX_LEN + 1];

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

/***************************************************************************
 *  The log handler of the test: the WARNINGs and ERRORs that are emitted
 ***************************************************************************/
PRIVATE int capture_write(void *h, int priority, const char *bf, size_t len)
{
    if(priority == LOG_WARNING) {
        captured_warnings++;
    } else if(priority <= LOG_ERR) {
        captured_errors++;
    }
    return 0;
}

PRIVATE void reset_captured(void)
{
    captured_warnings = 0;
    captured_errors = 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int run(const char *cmd)
{
    int ret = system(cmd);
    if(ret != 0) {
        printf("FAIL command: %s\n", cmd);
    }
    return ret;
}

/***************************************************************************
 *  The spki_sha256 of a certificate, as openssl's command line computes it
 ***************************************************************************/
PRIVATE int oracle_spki(const char *cert_path, char *hex, size_t hexsize)
{
    char cmd[3*PATH_MAX];
    snprintf(cmd, sizeof(cmd),
        "openssl x509 -in '%s' -pubkey -noout | openssl pkey -pubin -outform DER | sha256sum",
        cert_path
    );
    FILE *fp = popen(cmd, "r");
    if(!fp) {
        return -1;
    }
    char line[256] = "";
    if(!fgets(line, sizeof(line), fp)) {
        line[0] = 0;
    }
    pclose(fp);
    if(strlen(line) < SHA256_HEX_LEN || hexsize < SHA256_HEX_LEN + 1) {
        return -1;
    }
    memcpy(hex, line, SHA256_HEX_LEN);
    hex[SHA256_HEX_LEN] = 0;
    return 0;
}

/***************************************************************************
 *  The CA, the RSA leaf and the EC leaf, in the forms the tests read
 ***************************************************************************/
PRIVATE int make_pki(void)
{
    if(mkdir(TMP_DIR, 0700) != 0) {
        return -1;
    }

    char cmd[4*PATH_MAX];
    int ret = 0;

    ret += run(
        "openssl req -x509 -newkey rsa:2048 -nodes -sha256 -days 30 "
        "-keyout '" CA_KEY "' -out '" CA_PEM "' -subj '/CN=Test CA' >/dev/null 2>&1"
    );

    snprintf(cmd, sizeof(cmd),
        "openssl req -newkey rsa:2048 -nodes -sha256 -keyout '%s' -out '%s.csr' "
        "-subj '/CN=leaf.example' >/dev/null 2>&1 && "
        "printf 'subjectAltName=DNS:leaf.example,DNS:www.leaf.example\\n' > '%s.ext' && "
        "openssl x509 -req -in '%s.csr' -CA '%s' -CAkey '%s' -CAcreateserial "
        "-days 30 -sha256 -extfile '%s.ext' -out '%s' >/dev/null 2>&1",
        LEAF_KEY, LEAF_PEM,
        LEAF_PEM,
        LEAF_PEM, CA_PEM, CA_KEY,
        LEAF_PEM, LEAF_PEM
    );
    ret += run(cmd);

    snprintf(cmd, sizeof(cmd),
        "openssl ecparam -genkey -name prime256v1 -noout -out '%s' >/dev/null 2>&1 && "
        "openssl req -new -key '%s' -out '%s.csr' -subj '/CN=ec.example' >/dev/null 2>&1 && "
        "openssl x509 -req -in '%s.csr' -CA '%s' -CAkey '%s' -CAcreateserial "
        "-days 30 -sha256 -out '%s' >/dev/null 2>&1",
        EC_KEY,
        EC_KEY, EC_PEM,
        EC_PEM, CA_PEM, CA_KEY,
        EC_PEM
    );
    ret += run(cmd);

    snprintf(cmd, sizeof(cmd), "cat '%s' '%s' > '%s'", LEAF_PEM, CA_PEM, LEAF_FULLCHAIN);
    ret += run(cmd);
    snprintf(cmd, sizeof(cmd), "cat '%s' '%s' > '%s'", LEAF_KEY, LEAF_PEM, LEAF_KEY_AND_CERT);
    ret += run(cmd);
    snprintf(cmd, sizeof(cmd), "openssl x509 -in '%s' -outform DER -out '%s'", LEAF_PEM, LEAF_DER);
    ret += run(cmd);
    snprintf(cmd, sizeof(cmd), "openssl pkey -in '%s' -traditional -out '%s'", LEAF_KEY, LEAF_KEY_PKCS1);
    ret += run(cmd);
    snprintf(cmd, sizeof(cmd), "openssl pkey -in '%s' -outform DER -out '%s'", LEAF_KEY, LEAF_KEY_DER);
    ret += run(cmd);
    snprintf(cmd, sizeof(cmd), "openssl pkey -in '%s' -out '%s'", EC_KEY, EC_KEY_PKCS8);
    ret += run(cmd);
    snprintf(cmd, sizeof(cmd),
        "openssl pkey -in '%s' -aes256 -passout pass:secret -out '%s'",
        LEAF_KEY, ENCRYPTED_KEY
    );
    ret += run(cmd);
    snprintf(cmd, sizeof(cmd), "printf 'not a certificate\\n' > '%s'", TEXT_FILE);
    ret += run(cmd);

    ret += oracle_spki(LEAF_PEM, spki_leaf, sizeof(spki_leaf));
    ret += oracle_spki(EC_PEM, spki_ec, sizeof(spki_ec));
    ret += oracle_spki(CA_PEM, spki_ca, sizeof(spki_ca));

    return ret;
}

/***************************************************************************
 *  Does the list of strings `jn_list` hold `str`?
 ***************************************************************************/
PRIVATE BOOL list_has_str(json_t *jn_list, const char *str)
{
    size_t idx;
    json_t *jn_item;
    json_array_foreach(jn_list, idx, jn_item) {
        if(json_is_string(jn_item) && strcmp(json_string_value(jn_item), str) == 0) {
            return TRUE;
        }
    }
    return FALSE;
}

/***************************************************************************
 *  The spki_sha256 that ytls_read_key_file() reads of a key, or ""
 ***************************************************************************/
PRIVATE BOOL key_spki_is(const char *library, const char *key_path, const char *expected)
{
    json_t *jn = ytls_read_key_file(0, key_path, library);
    const char *spki = json_string_value(json_object_get(jn, "spki_sha256"));
    BOOL ok = spki && strcmp(spki, expected) == 0 && json_object_size(jn) == 1;
    JSON_DECREF(jn);
    return ok;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void test_library(const char *library)
{
    printf("\n--- %s ---\n", library);
    time_t now = time(NULL);

    /*
     *  Test 1: a fullchain
     */
    json_t *jn = ytls_read_cert_file(0, LEAF_FULLCHAIN, library);
    ok_or_fail(jn != NULL, library, "1 a fullchain is read");
    ok_or_fail(strcmp(kw_get_str(0, jn, "cn", "", 0), "leaf.example") == 0,
        library, "1 the cn is the leaf's: leaf.example");
    ok_or_fail(list_has_str(json_object_get(jn, "dns_names"), "leaf.example") &&
        list_has_str(json_object_get(jn, "dns_names"), "www.leaf.example") &&
        json_array_size(json_object_get(jn, "dns_names")) == 2,
        library, "1 the two DNS names of the leaf");
    ok_or_fail(kw_get_int(0, jn, "certs_in_file", 0, 0) == 2,
        library, "1 certs_in_file 2");
    ok_or_fail(strstr(kw_get_str(0, jn, "issuer", "", 0), "Test CA") != NULL &&
        strcmp(kw_get_str(0, jn, "issuer", "", 0), kw_get_str(0, jn, "subject", "", 0)) != 0,
        library, "1 issued by the CA: subject and issuer differ");
    ok_or_fail(kw_get_int(0, jn, "not_after", 0, 0) > now &&
        kw_get_int(0, jn, "not_before", 0, 0) <= now + 60,
        library, "1 valid now");
    ok_or_fail(strcmp(kw_get_str(0, jn, "spki_sha256", "", 0), spki_leaf) == 0,
        library, "1 the spki_sha256 of the leaf, as openssl says it");
    ok_or_fail(!empty_string(kw_get_str(0, jn, "serial", "", 0)),
        library, "1 a serial");
    JSON_DECREF(jn);

    /*
     *  Test 2: DER
     */
    jn = ytls_read_cert_file(0, LEAF_DER, library);
    ok_or_fail(jn != NULL && kw_get_int(0, jn, "certs_in_file", 0, 0) == 1 &&
        strcmp(kw_get_str(0, jn, "spki_sha256", "", 0), spki_leaf) == 0,
        library, "2 the leaf in DER: one certificate, the same spki_sha256");
    JSON_DECREF(jn);

    /*
     *  Test 3: the key block first
     */
    jn = ytls_read_cert_file(0, LEAF_KEY_AND_CERT, library);
    ok_or_fail(jn != NULL && kw_get_int(0, jn, "certs_in_file", 0, 0) == 1 &&
        strcmp(kw_get_str(0, jn, "cn", "", 0), "leaf.example") == 0,
        library, "3 a key block before the certificate is skipped");
    JSON_DECREF(jn);

    /*
     *  Test 4: the keys
     */
    reset_captured();
    ok_or_fail(key_spki_is(library, LEAF_KEY, spki_leaf),
        library, "4 the RSA key in PKCS#8 is the leaf's");
    ok_or_fail(key_spki_is(library, LEAF_KEY_PKCS1, spki_leaf),
        library, "4 the RSA key in PKCS#1 is the leaf's");
    ok_or_fail(key_spki_is(library, LEAF_KEY_DER, spki_leaf),
        library, "4 the RSA key in DER is the leaf's");
    ok_or_fail(key_spki_is(library, EC_KEY, spki_ec),
        library, "4 the EC key in SEC1 is the EC leaf's");
    ok_or_fail(key_spki_is(library, EC_KEY_PKCS8, spki_ec),
        library, "4 the EC key in PKCS#8 is the EC leaf's");
    ok_or_fail(!key_spki_is(library, CA_KEY, spki_leaf) && key_spki_is(library, CA_KEY, spki_ca),
        library, "4 the CA's key is not the leaf's");
    ok_or_fail(captured_warnings == 0 && captured_errors == 0,
        library, "4 nothing logged");

    /*
     *  Test 5: what is not read
     */
    const char *not_certs[] = {TEXT_FILE, MISSING_FILE, LEAF_KEY, 0};
    for(int i = 0; not_certs[i]; i++) {
        reset_captured();
        jn = ytls_read_cert_file(0, not_certs[i], library);
        char name[PATH_MAX + 64];
        snprintf(name, sizeof(name), "5 not a certificate, NULL and one WARNING: %s", not_certs[i]);
        ok_or_fail(jn == NULL && captured_warnings == 1 && captured_errors == 0, library, name);
        JSON_DECREF(jn);
    }
    const char *not_keys[] = {LEAF_PEM, MISSING_FILE, ENCRYPTED_KEY, 0};
    for(int i = 0; not_keys[i]; i++) {
        reset_captured();
        jn = ytls_read_key_file(0, not_keys[i], library);
        char name[PATH_MAX + 64];
        snprintf(name, sizeof(name), "5 no key to read, NULL and one WARNING: %s", not_keys[i]);
        ok_or_fail(jn == NULL && captured_warnings == 1 && captured_errors == 0, library, name);
        JSON_DECREF(jn);
    }

    /*
     *  Test 6: the caller's mistakes
     */
    reset_captured();
    jn = ytls_read_cert_file(0, "", library);
    ok_or_fail(jn == NULL && captured_errors == 1, library, "6 an empty path: NULL, one ERROR");
    JSON_DECREF(jn);
    reset_captured();
    jn = ytls_read_key_file(0, NULL, library);
    ok_or_fail(jn == NULL && captured_errors == 1, library, "6 a NULL path: NULL, one ERROR");
    JSON_DECREF(jn);
}

/***************************************************************************
 *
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
    gobj_log_register_handler("capture", 0, capture_write, 0);
    gobj_log_add_handler("capture", "capture", LOG_OPT_ALL, 0);

    if(is_directory(TMP_DIR)) {
        rmrdir(TMP_DIR);
    }
    if(make_pki() != 0) {
        printf("FAIL the certificates cannot be made (is `openssl` installed?)\n");
        global_result += -1;
    } else {
#ifdef CONFIG_HAVE_OPENSSL
        test_library("openssl");
#endif
#ifdef CONFIG_HAVE_MBEDTLS
        test_library("mbedtls");
#endif

        /*
         *  Test 6: a library that is not compiled in
         */
        reset_captured();
        json_t *jn = ytls_read_cert_file(0, LEAF_PEM, "no-such-library");
        ok_or_fail(jn == NULL && captured_errors == 1, "-", "6 a library not compiled in: NULL, one ERROR");
        JSON_DECREF(jn);

#if defined(CONFIG_HAVE_OPENSSL) && defined(CONFIG_HAVE_MBEDTLS)
        /*
         *  Test 7: the same answer from both backends
         */
        json_t *jn_openssl = ytls_read_cert_file(0, LEAF_FULLCHAIN, "openssl");
        json_t *jn_mbedtls = ytls_read_cert_file(0, LEAF_FULLCHAIN, "mbedtls");
        // each library writes a DN its own way: "/CN=x" and "CN=x"
        json_object_del(jn_openssl, "subject");
        json_object_del(jn_openssl, "issuer");
        json_object_del(jn_mbedtls, "subject");
        json_object_del(jn_mbedtls, "issuer");
        ok_or_fail(jn_openssl && jn_mbedtls && json_equal(jn_openssl, jn_mbedtls),
            "both", "7 openssl and mbedtls read the same fields, but the text of the DNs");
        JSON_DECREF(jn_openssl);
        JSON_DECREF(jn_mbedtls);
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
    return global_result == 0 ? 0 : -1;
}
