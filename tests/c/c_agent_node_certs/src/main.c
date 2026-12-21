/****************************************************************************
 *          MAIN.C
 *
 *          Main of test_c_agent_node_certs
 *          Tests the certificates of the node (node_certs.c), what the
 *          agent's info-certs answers: the rows of a directory, the users
 *          of each certificate, and the certificates named and not there.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#define APP "test_c_agent_node_certs"

#include <stdio.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>

#include <yunetas.h>
#include "node_certs.h"

/***************************************************************
 *              Constants
 ***************************************************************/
#define TMP_DIR     "/tmp/test_c_agent_node_certs"
#define CA_PEM      TMP_DIR "/ca.pem"
#define CA_KEY      TMP_DIR "/ca.key"
#define NODE_DIR    TMP_DIR "/node"
#define NODE_KEYS   TMP_DIR "/node/private"
#define AGENT_DIR   TMP_DIR "/agent"

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE int global_result = 0;
PRIVATE int captured_warnings = 0;
PRIVATE int captured_errors = 0;
PRIVATE BOOL future_made = FALSE;

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void ok_or_fail(int cond, const char *name)
{
    if(cond) {
        printf("ok   %s\n", name);
    } else {
        printf("FAIL %s\n", name);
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
 *  A leaf signed by the CA: <dir>/<name>.crt and <key_dir>/<name>.key.
 *  `dates` are the options of `openssl x509 -req` that give its validity.
 ***************************************************************************/
PRIVATE int make_leaf(const char *dir, const char *key_dir, const char *name, const char *dates)
{
    char cmd[4*PATH_MAX];
    snprintf(cmd, sizeof(cmd),
        "openssl req -newkey rsa:2048 -nodes -sha256 -keyout '%s/%s.key' "
        "-out '%s/%s.csr' -subj '/CN=%s.example' >/dev/null 2>&1 && "
        "openssl x509 -req -in '%s/%s.csr' -CA '%s' -CAkey '%s' -CAcreateserial "
        "-sha256 %s -out '%s/%s.crt' >/dev/null 2>&1 && "
        "rm -f '%s/%s.csr'",
        key_dir, name,
        TMP_DIR, name, name,
        TMP_DIR, name, CA_PEM, CA_KEY,
        dates, dir, name,
        TMP_DIR, name
    );
    return system(cmd) == 0? 0 : -1;
}

/***************************************************************************
 *  The node's store, the agent's directory and their certificates
 ***************************************************************************/
PRIVATE int make_dirs(void)
{
    int ret = 0;
    char cmd[4*PATH_MAX];

    ret += mkdir(TMP_DIR, 0700);
    ret += mkdir(NODE_DIR, 0700);
    ret += mkdir(NODE_KEYS, 0700);
    ret += mkdir(AGENT_DIR, 0700);

    ret += run(
        "openssl req -x509 -newkey rsa:2048 -nodes -sha256 -days 30 "
        "-keyout '" CA_KEY "' -out '" CA_PEM "' -subj '/CN=Test CA' >/dev/null 2>&1"
    );

    /*
     *  The node's store
     */
    ret += make_leaf(NODE_DIR, NODE_KEYS, "valid", "-days 365");
    snprintf(cmd, sizeof(cmd), "cat '%s' >> '%s/valid.crt' && cp '%s' '%s/valid.chain'",
        CA_PEM, NODE_DIR, CA_PEM, NODE_DIR
    );
    ret += run(cmd);
    ret += make_leaf(NODE_DIR, NODE_KEYS, "expiring", "-days 5");

    // -not_before/-not_after: OpenSSL 3.2+. Before it, -days -1 for the expired one.
    if(make_leaf(NODE_DIR, NODE_KEYS, "expired",
            "-not_before 20200101000000Z -not_after 20200102000000Z") != 0) {
        ret += make_leaf(NODE_DIR, NODE_KEYS, "expired", "-days -1");
    }
    future_made = make_leaf(NODE_DIR, NODE_KEYS, "future",
        "-not_before 20990101000000Z -not_after 21000101000000Z") == 0;

    ret += make_leaf(NODE_DIR, NODE_KEYS, "mismatch", "-days 365");
    snprintf(cmd, sizeof(cmd), "cp '%s/valid.key' '%s/mismatch.key'", NODE_KEYS, NODE_KEYS);
    ret += run(cmd);

    ret += make_leaf(NODE_DIR, NODE_KEYS, "nokey", "-days 365");
    snprintf(cmd, sizeof(cmd), "rm '%s/nokey.key'", NODE_KEYS);
    ret += run(cmd);

    ret += make_leaf(NODE_DIR, NODE_KEYS, "encrypted", "-days 365");
    snprintf(cmd, sizeof(cmd),
        "openssl pkey -in '%s/encrypted.key' -aes256 -passout pass:secret "
        "-out '%s/encrypted.key.tmp' && mv '%s/encrypted.key.tmp' '%s/encrypted.key'",
        NODE_KEYS, NODE_KEYS, NODE_KEYS, NODE_KEYS
    );
    ret += run(cmd);

    ret += make_leaf(NODE_DIR, NODE_KEYS, "unreadable", "-days 365");
    snprintf(cmd, sizeof(cmd), "chmod 000 '%s/unreadable.crt'", NODE_DIR);
    ret += run(cmd);

    snprintf(cmd, sizeof(cmd),
        "printf 'not a certificate\\n' > '%s/invalid.crt' && "
        "mkdir '%s/sub.crt' && "
        "cp '%s/valid.crt' '%s/.hidden.crt' && "
        "cp '%s/valid.crt' '%s/valid.crt.replaced-20261107T121547Z' && "
        "printf 'notes\\n' > '%s/notes.txt'",
        NODE_DIR,
        NODE_DIR,
        NODE_DIR, NODE_DIR,
        NODE_DIR, NODE_DIR,
        NODE_DIR
    );
    ret += run(cmd);

    /*
     *  The agent's directory: its self-signed pair, the CA it trusts
     */
    ret += run(
        "openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -sha256 "
        "-days 365 -keyout '" AGENT_DIR "/self.key' -out '" AGENT_DIR "/self.crt' "
        "-subj '/CN=self.example' >/dev/null 2>&1"
    );
    snprintf(cmd, sizeof(cmd), "cp '%s' '%s/trusted.crt'", CA_PEM, AGENT_DIR);
    ret += run(cmd);

    return ret;
}

/***************************************************************************
 *  The row of `name` in `jn_rows`, or NULL
 ***************************************************************************/
PRIVATE json_t *row_of(json_t *jn_rows, const char *name)
{
    size_t idx;
    json_t *row;
    json_array_foreach(jn_rows, idx, row) {
        if(strcmp(json_string_value(json_object_get(row, "name")), name) == 0) {
            return row;
        }
    }
    return NULL;
}

PRIVATE const char *str_of(json_t *jn_rows, const char *name, const char *key)
{
    const char *s = json_string_value(json_object_get(row_of(jn_rows, name), key));
    return s? s : "(none)";
}

PRIVATE json_int_t int_of(json_t *jn_rows, const char *name, const char *key)
{
    return json_integer_value(json_object_get(row_of(jn_rows, name), key));
}

PRIVATE BOOL bool_of(json_t *jn_rows, const char *name, const char *key)
{
    return json_is_true(json_object_get(row_of(jn_rows, name), key));
}

/***************************************************************************
 *  The users of `name`, joined with a comma
 ***************************************************************************/
PRIVATE const char *users_of(json_t *jn_rows, const char *name, char *bf, size_t bfsize)
{
    bf[0] = 0;
    size_t len = 0;
    size_t idx;
    json_t *jn_user;
    json_array_foreach(json_object_get(row_of(jn_rows, name), "used_by"), idx, jn_user) {
        len += (size_t)snprintf(bf + len, bfsize - len, "%s%s", idx? "," : "", json_string_value(jn_user));
        if(len >= bfsize) {
            break;
        }
    }
    return bf;
}

/***************************************************************************
 *  1-3: the node's store
 ***************************************************************************/
PRIVATE void test_node_store(void)
{
    time_t now = time(NULL);
    char why[256] = "";
    char name[256];

    reset_captured();
    json_t *jn_rows = certs_of_dir(0, "node", NODE_DIR, NODE_KEYS, now, 21, why, sizeof(why));
    ok_or_fail(jn_rows != NULL, "1 the node's store is read");

    /*
     *  1: which files are rows, and in order
     */
    const char *expected[] = {
        "encrypted", "expired", "expiring", "future", "invalid", "mismatch",
        "nokey", "unreadable", "valid", 0
    };
    size_t n = 0;
    BOOL in_order = TRUE;
    for(int i = 0; expected[i]; i++) {
        if(!future_made && strcmp(expected[i], "future") == 0) {
            continue;
        }
        json_t *row = json_array_get(jn_rows, n);
        if(!row || strcmp(json_string_value(json_object_get(row, "name")), expected[i]) != 0) {
            in_order = FALSE;
        }
        n++;
    }
    ok_or_fail(in_order && json_array_size(jn_rows) == n,
        "1 one row for each *.crt file, sorted by name: no directory, hidden file, backup or other file");

    /*
     *  2: the status of each
     */
    struct {
        const char *name;
        const char *status;
        const char *key;
        BOOL chain;
    } cases[] = {
        {"valid",       "valid",            "match",        TRUE},
        {"expiring",    "expiring",         "match",        FALSE},
        {"expired",     "expired",          "match",        FALSE},
        {"future",      "not-yet-valid",    "match",        FALSE},
        {"mismatch",    "valid",            "mismatch",     FALSE},
        {"nokey",       "valid",            "none",         FALSE},
        {"encrypted",   "valid",            "unreadable",   FALSE},
        {"invalid",     "invalid",          "",             FALSE},
        {"unreadable",  "unreadable",       "",             FALSE},
    };
    for(size_t i = 0; i < ARRAY_SIZE(cases); i++) {
        if(!future_made && strcmp(cases[i].name, "future") == 0) {
            printf("skip 2 future: this openssl cannot make a certificate of the future (3.2+)\n");
            continue;
        }
        if(getuid() == 0 && strcmp(cases[i].name, "unreadable") == 0) {
            printf("skip 2 unreadable: root reads a file of mode 000\n");
            continue;
        }
        snprintf(name, sizeof(name), "2 %s: status %s, key %s, chain %s",
            cases[i].name, cases[i].status, cases[i].key, cases[i].chain? "yes" : "no");
        ok_or_fail(
            strcmp(str_of(jn_rows, cases[i].name, "status"), cases[i].status) == 0 &&
            strcmp(str_of(jn_rows, cases[i].name, "key"), cases[i].key) == 0 &&
            bool_of(jn_rows, cases[i].name, "chain") == cases[i].chain,
            name
        );
    }

    /*
     *  3: the fields of a certificate read
     */
    ok_or_fail(strcmp(str_of(jn_rows, "valid", "cn"), "valid.example") == 0 &&
        int_of(jn_rows, "valid", "certs_in_file") == 2 &&
        !bool_of(jn_rows, "valid", "self_signed") &&
        int_of(jn_rows, "valid", "days_remaining") >= 360 &&
        int_of(jn_rows, "valid", "mtime") > 0 &&
        strcmp(str_of(jn_rows, "valid", "path"), NODE_DIR "/valid.crt") == 0 &&
        strcmp(str_of(jn_rows, "valid", "key_path"), NODE_KEYS "/valid.key") == 0 &&
        strcmp(str_of(jn_rows, "valid", "chain_path"), NODE_DIR "/valid.chain") == 0 &&
        strcmp(str_of(jn_rows, "valid", "store"), "node") == 0 &&
        strcmp(str_of(jn_rows, "valid", "error"), "") == 0,
        "3 valid: cn, a fullchain of 2, not self-signed, about a year left, its paths");

    time_t not_after = (time_t)int_of(jn_rows, "valid", "not_after");
    struct tm tm;
    char date[32] = "";
    if(gmtime_r(&not_after, &tm)) {
        strftime(date, sizeof(date), "%Y-%m-%d", &tm);
    }
    ok_or_fail(strcmp(str_of(jn_rows, "valid", "expires"), date) == 0,
        "3 expires is not_after as a UTC date");

    json_int_t days = int_of(jn_rows, "expiring", "days_remaining");
    ok_or_fail(days >= 4 && days <= 5, "3 expiring: 4 or 5 days left");
    ok_or_fail(int_of(jn_rows, "expired", "days_remaining") < 0, "3 expired: days_remaining negative");
    ok_or_fail(strcmp(str_of(jn_rows, "nokey", "key_path"), "") == 0, "3 nokey: no key_path");
    ok_or_fail(strcmp(str_of(jn_rows, "encrypted", "key_path"), NODE_KEYS "/encrypted.key") == 0 &&
        strstr(str_of(jn_rows, "encrypted", "error"), "key:") != NULL,
        "3 encrypted: its key_path, and the error says the key");
    if(getuid() != 0) {
        ok_or_fail(strcmp(str_of(jn_rows, "unreadable", "error"), "Permission denied") == 0 &&
            strcmp(str_of(jn_rows, "unreadable", "key_path"), NODE_KEYS "/unreadable.key") == 0,
            "3 unreadable: why, and its key_path");
    }
    ok_or_fail(strstr(str_of(jn_rows, "invalid", "error"), "no certificate") != NULL,
        "3 invalid: the error says it");

    ok_or_fail(captured_warnings == 2 && captured_errors == 0,
        "3 two WARNINGs, of ytls: the file that is no certificate and the encrypted key");

    JSON_DECREF(jn_rows);

    /*
     *  warn_days 0: nothing is expiring
     */
    jn_rows = certs_of_dir(0, "node", NODE_DIR, NODE_KEYS, now, 0, why, sizeof(why));
    ok_or_fail(strcmp(str_of(jn_rows, "expiring", "status"), "valid") == 0,
        "3 with warn_days 0 a certificate of 5 days is valid");
    JSON_DECREF(jn_rows);
}

/***************************************************************************
 *  4-5: the agent's directory, the users, a directory that is not there
 ***************************************************************************/
PRIVATE void test_agent_dir_and_users(void)
{
    time_t now = time(NULL);
    char why[256] = "";
    char users[512];

    json_t *jn_rows = certs_of_dir(0, "agent", AGENT_DIR, AGENT_DIR, now, 21, why, sizeof(why));
    ok_or_fail(json_array_size(jn_rows) == 2 &&
        strcmp(str_of(jn_rows, "self", "key"), "match") == 0 &&
        bool_of(jn_rows, "self", "self_signed") &&
        strcmp(str_of(jn_rows, "self", "store"), "agent") == 0 &&
        strcmp(str_of(jn_rows, "trusted", "key"), "none") == 0 &&
        bool_of(jn_rows, "trusted", "self_signed"),
        "4 the agent's directory: its self-signed pair with its key beside, the trusted CA with none");

    json_t *jn_node = certs_of_dir(0, "node", NODE_DIR, NODE_KEYS, now, 21, why, sizeof(why));
    json_array_extend(jn_rows, jn_node);
    JSON_DECREF(jn_node);

    json_t *config_a = json_pack("{s:{s:[{s:{s:s}}]}}",
        "a", "b", "crypto", "ssl_certificate", NODE_DIR "/valid.crt"
    );
    json_t *config_b = json_pack("{s:{s:s}}",
        "__json_config_variables__", "__ssl_certificate_key__", NODE_KEYS "/expiring.key"
    );
    json_t *config_c = json_pack("{s:s}",
        "ssl_trusted_certificate", NODE_DIR "/valid.chain"
    );
    json_t *config_d = json_pack("{s:s, s:i}",
        "ssl_certificate", NODE_DIR "/other.crt",
        "port", 443
    );
    json_t *config_agent = json_pack("{s:s, s:s}",
        "ssl_trusted_certificate", AGENT_DIR "/trusted.crt",
        "ssl_certificate", AGENT_DIR "/self.crt"
    );

    add_cert_users(jn_rows, config_a, "auth_bff^1801");
    add_cert_users(jn_rows, config_b, "db^1");
    add_cert_users(jn_rows, config_c, "db^1");
    add_cert_users(jn_rows, config_a, "auth_bff^1801");
    add_cert_users(jn_rows, config_d, "web^2");
    add_cert_users(jn_rows, config_agent, "agent");

    ok_or_fail(strcmp(users_of(jn_rows, "valid", users, sizeof(users)), "auth_bff^1801,db^1") == 0,
        "4 valid: named by its path at any depth, and by its chain; each user once");
    ok_or_fail(strcmp(users_of(jn_rows, "expiring", users, sizeof(users)), "db^1") == 0,
        "4 expiring: named by its key, in __json_config_variables__");
    ok_or_fail(strcmp(users_of(jn_rows, "nokey", users, sizeof(users)), "") == 0,
        "4 nokey: named by nobody (another certificate's path is not it)");
    ok_or_fail(strcmp(users_of(jn_rows, "self", users, sizeof(users)), "agent") == 0 &&
        strcmp(users_of(jn_rows, "trusted", users, sizeof(users)), "agent") == 0,
        "4 the agent's pair and the CA it trusts: used by the agent");

    JSON_DECREF(config_a);
    JSON_DECREF(config_b);
    JSON_DECREF(config_c);
    JSON_DECREF(config_d);
    JSON_DECREF(config_agent);
    JSON_DECREF(jn_rows);

    /*
     *  6: the certificates named and not there
     */
    jn_rows = certs_of_dir(0, "node", NODE_DIR, NODE_KEYS, now, 21, why, sizeof(why));
    size_t before = json_array_size(jn_rows);
    json_t *config_e = json_pack("{s:s, s:s, s:s, s:s, s:s}",
        "ssl_certificate", NODE_DIR "/gone.crt",
        "ssl_trusted_certificate", NODE_DIR "/valid.crt",
        "deeper", NODE_DIR "/private/other.crt",
        "a_key", NODE_DIR "/gone.key",
        "elsewhere", "/etc/ssl/certs/gone.crt"
    );
    json_t *config_f = json_pack("{s:[s]}", "list", NODE_DIR "/gone.crt");
    add_missing_certs(jn_rows, config_e, "web^1", "node", NODE_DIR);
    add_missing_certs(jn_rows, config_f, "web^2", "node", NODE_DIR);
    add_missing_certs(jn_rows, config_f, "web^2", "node", NODE_DIR);
    ok_or_fail(json_array_size(jn_rows) == before + 1 &&
        strcmp(str_of(jn_rows, "gone", "status"), "missing") == 0 &&
        strcmp(str_of(jn_rows, "gone", "path"), NODE_DIR "/gone.crt") == 0 &&
        strcmp(str_of(jn_rows, "gone", "store"), "node") == 0,
        "6 one row missing: a *.crt of the top of the store named and not there");
    ok_or_fail(strcmp(users_of(jn_rows, "gone", users, sizeof(users)), "web^1,web^2") == 0,
        "6 its users, each once");
    ok_or_fail(strcmp(str_of(jn_rows, "valid", "status"), "valid") == 0 &&
        strcmp(users_of(jn_rows, "valid", users, sizeof(users)), "") == 0,
        "6 a certificate that is there is not touched");
    JSON_DECREF(config_e);
    JSON_DECREF(config_f);
    JSON_DECREF(jn_rows);

    /*
     *  5: a directory that is not there
     */
    reset_captured();
    why[0] = 0;
    jn_rows = certs_of_dir(0, "node", TMP_DIR "/missing", TMP_DIR "/missing", now, 21, why, sizeof(why));
    ok_or_fail(jn_rows == NULL && strcmp(why, "No such file or directory") == 0 &&
        captured_warnings == 0 && captured_errors == 0,
        "5 a directory that is not there: NULL, why, nothing logged (the caller says it)");
    JSON_DECREF(jn_rows);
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
        run("chmod -R u+rwX '" TMP_DIR "'");
        rmrdir(TMP_DIR);
    }
    if(make_dirs() != 0) {
        printf("FAIL the certificates cannot be made (is `openssl` installed?)\n");
        global_result += -1;
    } else {
        test_node_store();
        test_agent_dir_and_users();
    }
    if(is_directory(TMP_DIR)) {
        run("chmod -R u+rwX '" TMP_DIR "'");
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
