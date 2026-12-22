/****************************************************************************
 *          test_audit_record.c
 *
 *          The audit record of yuno_agent (yunos/c/yuno_agent/src/
 *          audit_record.c, compiled into this test):
 *          - a content64 is never written, only its size and sha256,
 *          - __md_iev__ is replaced by a short source summary,
 *          - a read-only command is recorded with command, date and user only,
 *          - the kw of the caller is not modified,
 *          - a secret (password, token, client secret, ...) is never written,
 *          - a bare word of a command line nested in another one (the
 *            command of command-yuno / command-agent, and the command they
 *            forward) is written <...>: it can be a secret without its key,
 *            and from the first word that its parser cuts otherwise than
 *            the shell (a '\', a quote that does not open a value, a
 *            quoted piece with a blank in a value), the rest of that line
 *            is <...>; a json without quotes of its own (record={...}) is
 *            cut alike, and written,
 *          - a stats command with a reset is a write,
 *          - the command carried by command-yuno is the one its handler
 *            reads (the key exactly `command`; COMMAND=... is not it),
 *          - bad data from a peer gives warnings, never an error,
 *          - a console write keeps only the fact (who, when, which
 *            console, how many bytes): one record per burst,
 *          - a text made to be hard to scan, and random texts: linear
 *            time, no crash; a text beyond the cap is not written,
 *          - the command word is the one the parser takes (any case,
 *            quotes, aliases), and more secret names (api_key, ...),
 *            json keys with escapes, Bearer tokens and JWTs,
 *          - a json text inside a json text (escaped quotes, one level or
 *            more): its secrets are redacted too,
 *          - the routing of a peer (`user`, each hop of `source`,
 *            `console_purpose`, the console name) is redacted like any
 *            other string, and a field of it too long is its size and
 *            sha256,
 *          - whatever quotes come before it, or cut it (a stray quote, a
 *            double-quoted parameter, the parser's quote ending at an
 *            escaped one), and in generated commands with every quoting
 *            shape: no secret is written,
 *          - an escaped json key with a blank or a slash, a quote inside a
 *            quoted secret value (\", the shell's '\''), a JWT at the end
 *            of a sentence, a write-attr whose names carry \u escapes or
 *            that comes as json text in a kw string: no secret is written,
 *          - a word with the shell's '\'' in it, in a command of the agent
 *            itself or nested: from it on the line is <...>, its key kept
 *            (7.30.26 wrote a password of a json quoted that way), and the
 *            same for a word with a switch of quoted pieces (the shell's
 *            quote splice '"'"', its twin "'"'", 'a''b'), which has no
 *            backslash,
 *          - a secret's key split by quotes, which the shell reads without
 *            them (p'a'ssword=<s>, '{"p'a'ssword":"<s>"}'): the secret is
 *            not written (7.30.26 wrote it); such a key longer than 128
 *            bytes is not read again without its quotes, it fails closed
 *            (7.30.26 copied it whole: a crafted line of 4 MB took 2.4
 *            times as long),
 *          - what mask_secrets_inline() masks, the audit redacts (the same
 *            function, mark_secrets_inline()): a JWE, a JWT of two parts, a
 *            name: value, a password with blanks, and random texts,
 *          - a masked run that ends the text, at every length modulo 8:
 *            the map of masked bytes is not read past its end,
 *          and what one record costs, 7.25.4's way and the new way.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <yunetas.h>
#include "audit_record.h"

#define APP "test_audit_record"

/*
 *  QUOTED_KEY_MAX of audit_record.c
 */
#define QUOTED_KEY_MAX_TEST 128

/***************************************************************************
 *      Data
 ***************************************************************************/
PRIVATE int global_result = 0;
PRIVATE const char *DATE = "2026-09-24T10:00:00.000000000+0200";
PRIVATE int s_errors = 0;

/*
 *  The entries of the command table of the agent (c_agent.c) that the
 *  audit tells apart: names, aliases (as the parser takes them)
 */
PRIVATE const char *a_write_tty[] = {"EV_WRITE_TTY", 0};
PRIVATE const char *a_help[] = {"h", "?", 0};
PRIVATE const char *a_list_yunos[] = {"1", 0};
PRIVATE sdata_desc_t pm_install_cert[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "name",         0,              0,          "Name of the pair"),
SDATAPM (DTP_STRING,    "fullchain64",  0,              0,          "The chain, in base64"),
SDATAPM (DTP_STRING,    "key64",        SDF_SECRET,     0,          "The private key, in base64"),
SDATA_END()
};
PRIVATE sdata_desc_t command_table[] = {
/*-CMD2--type-----------name----------------flag----------------alias---------------items-----------json_fn---------description---------- */
SDATACM2 (DTP_SCHEMA,   "help",             0,                  a_help,             0,              0,              "Command's help"),
SDATACM2 (DTP_SCHEMA,   "",                 0,                  0,                  0,              0,              "\nAgent\n-----------"),
SDATACM2 (DTP_SCHEMA,   "close-console",    0,                  0,                  0,              0,              "Close console"),
SDATACM2 (DTP_SCHEMA,   "command-agent",    SDF_WILD_CMD,       0,                  0,              0,              "Command to agent"),
SDATACM2 (DTP_SCHEMA,   "command-yuno",     SDF_WILD_CMD,       0,                  0,              0,              "Command to yuno"),
SDATACM2 (DTP_SCHEMA,   "write-tty",        0,                  a_write_tty,        0,              0,              "Write data to tty"),
SDATACM2 (DTP_SCHEMA,   "list-yunos",       0,                  a_list_yunos,       0,              0,              "List yunos"),
SDATACM2 (DTP_SCHEMA,   "run-yuno",         0,                  0,                  0,              0,              "Run yuno"),
SDATACM2 (DTP_SCHEMA,   "install-cert",     0,                  0,                  pm_install_cert,0,              "Install a certificate"),
SDATA_END()
};

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int count_errors(void *h, int priority, const char *bf, size_t len)
{
    s_errors++;
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void check(BOOL ok, const char *name)
{
    if(ok) {
        printf("ok   %s\n", name);
    } else {
        printf("FAIL %s\n", name);
        global_result += -1;
    }
}

/***************************************************************************
 *  The __md_iev__ of a command that came through the controlcenter from
 *  a gui_agent (the shape seen in the audit of a node)
 ***************************************************************************/
PRIVATE json_t *md_iev_via_controlcenter(const char *command_line)
{
    return json_pack("{s:s, s:s, s:[{s:s, s:{}}], s:[{s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s},"
                     " {s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s}], s:s}",
        "console_purpose", "statnodes",
        "console_node", "node1",
        "command_stack",
            "command", command_line,
            "kw",
        "ievent_gate_stack",
            "dst_yuno", "node1",
            "dst_role", "yuneta_agent",
            "dst_service", "controlcenter",
            "src_yuno", "artgins.com",
            "src_role", "controlcenter",
            "src_service", "top-16",
            "user", "yuneta_agent@artgins.com",
            "host", "artgins",
            "input_service", "node1",
            "input_channel", "controlcenter",

            "dst_yuno", "",
            "dst_role", "controlcenter",
            "dst_service", "controlcenter",
            "src_yuno", "gui_agent_yuno",
            "src_role", "gui_agent",
            "src_service", "agent_link",
            "host", "544f1345-65a6-455c-aa94-62b6b020b5c5",
            "input_service", "__top_side__",
            "input_channel", "top-16",
            "__username__", "operator@example.com",
        "__msg_type__", "__command__"
    );
}

/***************************************************************************
 *  The record the agent wrote up to 7.25.4: the whole kw
 ***************************************************************************/
PRIVATE size_t size_of_old_record(const char *command, json_t *kw)
{
    json_t *jn = json_pack("{s:s, s:s, s:O}",
        "command", command,
        "date", DATE,
        "kw", kw
    );
    char *s = json2uglystr(jn);
    size_t len = s? strlen(s): 0;
    GBMEM_FREE(s);
    JSON_DECREF(jn)
    return len;
}

PRIVATE size_t size_of_record(json_t *jn_record)
{
    char *s = json2uglystr(jn_record);
    size_t len = s? strlen(s): 0;
    GBMEM_FREE(s);
    return len;
}

/***************************************************************************
 *  (a) install-binary with a 32 MB binary: 43 MB of base64, three times
 ***************************************************************************/
PRIVATE void test_content64(void)
{
    size_t bin_len = 32*1024*1024;
    char *binary = gbmem_malloc(bin_len);
    for(size_t i=0; i<bin_len; i++) {
        binary[i] = (char)(i*2654435761u >> 13);
    }
    char expected_hex[SHA256_HEX_LEN + 1];
    sha256_hex(binary, bin_len, expected_hex, sizeof(expected_hex));

    gbuffer_t *gbuf_b64 = gbuffer_binary_to_base64(binary, bin_len);
    GBMEM_FREE(binary);
    const char *b64 = gbuffer_cur_rd_pointer(gbuf_b64);
    size_t b64_len = gbuffer_leftbytes(gbuf_b64);

    /*
     *  ycommand: content64 inside the command TEXT, in __command__, and in
     *  the command_stack of __md_iev__
     */
    gbuffer_t *gbuf_line = gbuffer_create(b64_len + 256, b64_len + 256);
    gbuffer_printf(gbuf_line, "install-binary id=auth_bff content64='");
    gbuffer_append(gbuf_line, (void *)b64, b64_len);
    gbuffer_printf(gbuf_line, "'");
    const char *line = gbuffer_cur_rd_pointer(gbuf_line);

    json_t *kw = json_pack("{s:s, s:s, s:o}",
        "__command__", line,
        "__username__", "yuneta",
        "__md_iev__", md_iev_via_controlcenter(line)
    );
    json_t *kw_copy = json_deep_copy(kw);

    size_t old_size = size_of_old_record(line, kw);
    uint64_t t0 = time_in_milliseconds_monotonic();
    json_t *jn_record = audit_record_build(line, kw, DATE, command_table);
    uint64_t t1 = time_in_milliseconds_monotonic();
    char *record = json2uglystr(jn_record);
    size_t new_size = record? strlen(record): 0;

    char expected[256];
    snprintf(expected, sizeof(expected), "content64='<%zu bytes sha256:%s>'", bin_len, expected_hex);
    check(record && strstr(record, expected) != NULL,
        "(a) content64 in the command text: size + sha256 of the binary");
    check(record && strstr(record, "f0VMRgIB") == NULL && new_size < 4096,
        "(a) no base64 in the record");
    check(json_equal(kw, kw_copy), "(a) the kw of the caller is not modified");
    printf("     install-binary record: %zu bytes up to 7.25.4, %zu bytes now (%" PRIu64 " ms to build)\n",
        old_size, new_size, t1 - t0);
    if(record) {
        printf("     %s\n", record);
    }
    GBMEM_FREE(record);
    JSON_DECREF(jn_record)
    JSON_DECREF(kw)
    JSON_DECREF(kw_copy)

    /*
     *  A gui/controlcenter: content64 as a kw KEY
     */
    kw = json_pack("{s:s, s:s#, s:s}",
        "id", "auth_bff",
        "content64", b64, (int)b64_len,
        "__username__", "operator@example.com"
    );
    jn_record = audit_record_build("install-binary", kw, DATE, command_table);
    record = json2uglystr(jn_record);
    snprintf(expected, sizeof(expected), "\"content64\":\"<%zu bytes sha256:%s>\"", bin_len, expected_hex);
    check(record && strstr(record, expected) != NULL && strlen(record) < 1024,
        "(a) content64 as a kw key: size + sha256");
    GBMEM_FREE(record);
    JSON_DECREF(jn_record)
    JSON_DECREF(kw)

    /*
     *  Not base64 (a path, as ycommand also accepts): hashed as text
     */
    kw = json_pack("{s:s}", "content64", "/yuneta/bin/auth_bff?");
    jn_record = audit_record_build("install-binary", kw, DATE, command_table);
    record = json2uglystr(jn_record);
    check(record && strstr(record, "/yuneta/bin/auth_bff") == NULL &&
        strstr(record, "not base64") != NULL,
        "(a) a content64 that is not base64: never written either");
    GBMEM_FREE(record);
    JSON_DECREF(jn_record)
    JSON_DECREF(kw)

    GBUFFER_DECREF(gbuf_line)
    GBUFFER_DECREF(gbuf_b64)
}

/***************************************************************************
 *  (b) __md_iev__ becomes a short source summary
 ***************************************************************************/
PRIVATE void test_source_summary(void)
{
    json_t *kw = json_pack("{s:s, s:s, s:s, s:o}",
        "id", "gate_mqtts",
        "cmd2agent", "run-yuno",
        "__username__", "operator@example.com",
        "__md_iev__", md_iev_via_controlcenter("run-yuno id=gate_mqtts")
    );
    json_t *jn_record = audit_record_build("run-yuno", kw, DATE, command_table);
    json_t *jn_kw = json_object_get(jn_record, "kw");
    json_t *jn_source = json_object_get(jn_record, "source");
    json_t *jn_hops = json_object_get(jn_source, "hops");

    check(jn_kw && !json_object_get(jn_kw, "__md_iev__"), "(b) no __md_iev__ in the record");
    check(json_is_string(json_object_get(jn_record, "user")) &&
        strcmp(json_string_value(json_object_get(jn_record, "user")), "operator@example.com") == 0,
        "(b) the user is the end user (__username__)");
    check(jn_source &&
        strcmp(kw_get_str(0, jn_source, "console_purpose", "", 0), "statnodes") == 0 &&
        json_array_size(jn_hops) == 2 &&
        strcmp(kw_get_str(0, json_array_get(jn_hops, 0), "role", "", 0), "controlcenter") == 0 &&
        strcmp(kw_get_str(0, json_array_get(jn_hops, 0), "yuno", "", 0), "artgins.com") == 0 &&
        strcmp(kw_get_str(0, json_array_get(jn_hops, 0), "service", "", 0), "top-16") == 0 &&
        strcmp(kw_get_str(0, json_array_get(jn_hops, 1), "role", "", 0), "gui_agent") == 0,
        "(b) source: console purpose and each hop (role, yuno, service, user, host)");
    check(strcmp(kw_get_str(0, jn_kw, "id", "", 0), "gate_mqtts") == 0,
        "(b) the parameters stay");
    size_t old_size = size_of_old_record("run-yuno", kw);
    size_t new_size = size_of_record(jn_record);
    printf("     run-yuno via controlcenter: %zu bytes up to 7.25.4, %zu bytes now\n", old_size, new_size);
    JSON_DECREF(jn_record)
    JSON_DECREF(kw)
}

/***************************************************************************
 *  (c) a read-only command: command, date and user, nothing else
 ***************************************************************************/
PRIVATE BOOL only_command_date_user(json_t *jn_record)
{
    return json_object_size(jn_record) == 3 &&
        json_object_get(jn_record, "command") &&
        json_object_get(jn_record, "date") &&
        json_object_get(jn_record, "user");
}

PRIVATE void test_read_only(void)
{
    const char *read_only[] = {
        "list-yunos", "view-config", "stats-yuno", "services", "nodes", "treedb-info",
        "help", "topics", "get-gobj-trace", "dir-logs", "top", "ping", 0
    };
    for(int i=0; read_only[i]; i++) {
        json_t *kw = json_pack("{s:s, s:o}",
            "__username__", "operator@example.com",
            "__md_iev__", md_iev_via_controlcenter(read_only[i])
        );
        json_t *jn_record = audit_record_build(read_only[i], kw, DATE, command_table);
        char name[128];
        snprintf(name, sizeof(name), "(c) %s: command, date and user only", read_only[i]);
        check(only_command_date_user(jn_record), name);
        if(i == 0) {
            size_t old_size = size_of_old_record(read_only[i], kw);
            size_t new_size = size_of_record(jn_record);
            printf("     list-yunos via controlcenter: %zu bytes up to 7.25.4, %zu bytes now\n",
                old_size, new_size);
        }
        JSON_DECREF(jn_record)
        JSON_DECREF(kw)
    }

    /*
     *  Wrappers: by the command they carry
     */
    json_t *kw = json_pack("{s:s, s:s, s:s}",
        "id", "gate_mqtts", "service", "__yuno__", "command", "view-attrs"
    );
    json_t *jn_record = audit_record_build("command-yuno", kw, DATE, command_table);
    check(only_command_date_user(jn_record) &&
        strstr(kw_get_str(0, jn_record, "command", "", 0), "view-attrs") != NULL,
        "(c) command-yuno command=view-attrs: minimal, and it says view-attrs");
    JSON_DECREF(jn_record)
    JSON_DECREF(kw)

    jn_record = audit_record_build("command-yuno id=gate_mqtts service=__yuno__ command=view-attrs", NULL, DATE, command_table);
    check(only_command_date_user(jn_record), "(c) the same as a command line: minimal");
    JSON_DECREF(jn_record)

    kw = json_pack("{s:s, s:s, s:s, s:s}",
        "id", "gate_mqtts", "service", "__yuno__", "command", "write-attr", "attribute", "x"
    );
    jn_record = audit_record_build("command-yuno", kw, DATE, command_table);
    check(!only_command_date_user(jn_record) && json_object_get(jn_record, "kw"),
        "(c) command-yuno command=write-attr: the full record");
    JSON_DECREF(jn_record)
    JSON_DECREF(kw)

    const char *not_read_only[] = {
        "run-yuno", "kill-yuno", "install-binary", "write-attr", "create-node",
        "set-global-trace", "find-new-yunos", "read-file", "check-user-pwd", 0
    };
    for(int i=0; not_read_only[i]; i++) {
        jn_record = audit_record_build(not_read_only[i], NULL, DATE, command_table);
        char name[128];
        snprintf(name, sizeof(name), "(c) %s: the full record", not_read_only[i]);
        check(!only_command_date_user(jn_record) && json_object_get(jn_record, "kw"), name);
        JSON_DECREF(jn_record)
    }
}

/***************************************************************************
 *  The record, serialized: "" if none. Free with GBMEM_FREE().
 ***************************************************************************/
PRIVATE char *record_text(json_t *jn_record)
{
    char *s = jn_record? json2uglystr(jn_record): NULL;
    return s? s: gbmem_strdup("");
}

PRIVATE BOOL record_holds(json_t *jn_record, const char *text)
{
    char *s = record_text(jn_record);
    BOOL found = strstr(s, text)? TRUE: FALSE;
    GBMEM_FREE(s);
    return found;
}

/***************************************************************************
 *  The routing of a peer (the user, the hops, the console purpose, the
 *  console name) is data of the peer: redacted, and capped. Up to 7.25.4
 *  the whole kw was written as it came, its routing included.
 ***************************************************************************/
PRIVATE void test_peer_fields_redacted(void)
{
    const char *jwt = "eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiJTM0NSM1QifQ.S3CR3TVALUESIG";
    char long_host[4096];
    memset(long_host, 'h', sizeof(long_host));
    long_host[sizeof(long_host)-1] = 0;

    json_t *md_iev = json_pack("{s:s, s:[{s:s, s:s, s:s, s:s, s:s}, {s:s, s:s, s:s, s:s, s:s}]}",
        "console_purpose", "Bearer S3CR3TBEARER",
        "ievent_gate_stack",
            "src_yuno", "yuno", "src_role", "role", "src_service", "svc",
            "user", jwt,
            "host", "password=hunter2",
            "src_yuno", "yuno2", "src_role", "role2", "src_service", "svc2",
            "user", "someone",
            "host", long_host
    );

    /*
     *  A write (run-yuno): the full record, with its source
     */
    json_t *kw = json_pack("{s:s, s:O}", "id", "gate", "__md_iev__", md_iev);
    json_t *jn_record = audit_record_build("run-yuno", kw, DATE, command_table);
    check(jn_record && !record_holds(jn_record, "S3CR3T") && !record_holds(jn_record, "hunter2"),
        "(peer) run-yuno: no JWT, Bearer token nor password of the routing is written");
    json_t *jn_hops = json_object_get(json_object_get(jn_record, "source"), "hops");
    check(strstr(kw_get_str(0, json_array_get(jn_hops, 1), "host", "", 0), "not scanned") != NULL &&
        size_of_record(jn_record) < 4096,
        "(peer) run-yuno: a field of a hop over the cap is its size and sha256");
    check(strcmp(kw_get_str(0, json_array_get(jn_hops, 1), "user", "", 0), "someone") == 0,
        "(peer) run-yuno: a field with nothing to redact is written as it is");
    JSON_DECREF(jn_record)
    JSON_DECREF(kw)

    /*
     *  A read-only command: the user of the top level, then of the hop
     */
    kw = json_pack("{s:s}", "__username__", "password=hunter2");
    jn_record = audit_record_build("list-yunos", kw, DATE, command_table);
    check(jn_record && !record_holds(jn_record, "hunter2"),
        "(peer) list-yunos: a __username__ holding a password is redacted");
    JSON_DECREF(jn_record)
    JSON_DECREF(kw)

    kw = json_pack("{s:O}", "__md_iev__", md_iev);
    jn_record = audit_record_build("list-yunos", kw, DATE, command_table);
    check(jn_record && !record_holds(jn_record, "S3CR3T"),
        "(peer) list-yunos: the user of the hop, a JWT, is redacted");
    JSON_DECREF(jn_record)
    JSON_DECREF(kw)

    /*
     *  A console write: user, source and console name
     */
    json_t *jn_bursts = json_object();
    json_t *jn_records = json_array();
    char line[256];
    snprintf(line, sizeof(line), "write-tty name=%s content64=YQ==", jwt);
    kw = json_pack("{s:O}", "__md_iev__", md_iev);
    audit_tty_command(jn_bursts, line, kw, DATE, 3600, command_table, jn_records);
    audit_tty_close_bursts(jn_bursts, jn_records);
    BOOL clean = json_array_size(jn_records) > 0;
    size_t idx;
    json_array_foreach(jn_records, idx, jn_record) {
        if(record_holds(jn_record, "S3CR3T") || record_holds(jn_record, "hunter2")) {
            clean = FALSE;
        }
    }
    check(clean, "(peer) write-tty: no JWT in the user, the source nor the console name");
    JSON_DECREF(kw)
    JSON_DECREF(jn_records)
    JSON_DECREF(jn_bursts)

    JSON_DECREF(md_iev)
}

/***************************************************************************
 *  An allocator of gbmem that fails every allocation while armed (the
 *  jansson allocators were taken before, they are not affected)
 ***************************************************************************/
PRIVATE BOOL s_fail_allocs = FALSE;
PRIVATE sys_malloc_fn_t s_real_malloc;
PRIVATE sys_realloc_fn_t s_real_realloc;
PRIVATE sys_calloc_fn_t s_real_calloc;
PRIVATE sys_free_fn_t s_real_free;

PRIVATE void *failing_malloc(size_t size)
{
    if(s_fail_allocs) {
        return NULL;
    }
    return s_real_malloc(size);
}

PRIVATE void *failing_realloc(void *ptr, size_t size)
{
    if(s_fail_allocs) {
        return NULL;
    }
    return s_real_realloc(ptr, size);
}

PRIVATE void *failing_calloc(size_t n, size_t size)
{
    if(s_fail_allocs) {
        return NULL;
    }
    return s_real_calloc(n, size);
}

/***************************************************************************
 *  A redaction that cannot be allocated never writes the text it was
 *  to redact: a fixed placeholder instead. Up to 7.25.20 a field of a
 *  peer (and a string of the kw) was written RAW when its redaction
 *  failed, and one over AUDIT_PEER_FIELD_MAX had never been scanned.
 ***************************************************************************/
PRIVATE void test_no_memory_to_redact(void)
{
    char long_host[4096];
    memset(long_host, 'h', sizeof(long_host));
    long_host[sizeof(long_host)-1] = 0;

    json_t *kw = json_pack("{s:s, s:s, s:{s:[{s:s, s:s, s:s}, {s:s, s:s}]}}",
        "id", "gate",
        "note", "password=hunter2",
        "__md_iev__", "ievent_gate_stack",
            "src_role", "role", "user", "someone", "host", "password=hunter2",
            "src_role", "role2", "host", long_host
    );

    gbmem_get_allocators(&s_real_malloc, &s_real_realloc, &s_real_calloc, &s_real_free);
    gbmem_set_allocators(failing_malloc, failing_realloc, failing_calloc, s_real_free);
    s_fail_allocs = TRUE;
    json_t *jn_record = audit_record_build("run-yuno id=gate", kw, DATE, command_table);
    s_fail_allocs = FALSE;
    gbmem_set_allocators(s_real_malloc, s_real_realloc, s_real_calloc, s_real_free);

    check(jn_record && !record_holds(jn_record, "hunter2"),
        "(no memory) a password of a hop or of the kw is not written raw");
    check(jn_record && !record_holds(jn_record, "hhhhhhhhhhhhhhhh"),
        "(no memory) a field of a hop over the cap is not written raw");
    check(jn_record && record_holds(jn_record, "no memory to redact"),
        "(no memory) the placeholder is written instead");
    JSON_DECREF(jn_record)
    JSON_DECREF(kw)
}

/***************************************************************************
 *  A field of a peer that is not UTF-8 is data of the peer: a warning,
 *  not an ERROR of the audit
 ***************************************************************************/
PRIVATE void test_peer_not_utf8(void)
{
    int errors = s_errors;
    json_t *jn_hop = json_pack("{s:s}", "src_role", "role");
    json_object_set_new(jn_hop, "host", json_stringn_nocheck("ab\xff\xfe", 4));
    json_t *kw = json_pack("{s:s, s:{s:[o]}}", "id", "x", "__md_iev__", "ievent_gate_stack", jn_hop);
    json_t *jn_record = audit_record_build("run-yuno", kw, DATE, command_table);
    json_t *jn_hops = json_object_get(json_object_get(jn_record, "source"), "hops");
    check(jn_record && s_errors == errors &&
        strcmp(kw_get_str(0, json_array_get(jn_hops, 0), "host", "?", 0), "") == 0,
        "(peer) a field of a hop that is not UTF-8: written as empty, no error");
    JSON_DECREF(jn_record)
    JSON_DECREF(kw)
}

/***************************************************************************
 *  (d) a secret is never written: passwords, tokens, client secrets, ...
 ***************************************************************************/
PRIVATE void check_no_secret(const char *command, json_t *kw, const char *secret, const char *name)
{
    json_t *jn_record = audit_record_build(command, kw, DATE, command_table);
    char *s = record_text(jn_record);
    BOOL ok = jn_record && !strstr(s, secret) && strstr(s, "<redacted>");
    check(ok, name);
    if(!ok) {
        printf("     %s\n", s);
    }
    GBMEM_FREE(s);
    JSON_DECREF(jn_record)
}

PRIVATE void test_secrets(void)
{
    check_no_secret("set-user-pwd username=bob password=hunter2", NULL, "hunter2",
        "(d) set-user-pwd password= in the command text");
    check_no_secret("check-user-pwd username=bob password = hunter2", NULL, "hunter2",
        "(d) password = with blanks around '='");
    check_no_secret("check-user-pwd username=bob password='hunter2 two words'", NULL, "hunter2",
        "(d) password='quoted value'");
    check_no_secret("check-user-pwd username=bob password=\"hunter2 two\"", NULL, "hunter2",
        "(d) password=\"double quoted value\"");

    json_t *kw = json_pack("{s:s, s:s}", "username", "bob", "password", "hunter2");
    check_no_secret("check-user-pwd", kw, "hunter2", "(d) check-user-pwd: kw.password");
    JSON_DECREF(kw)

    const char *secret_keys[] = {
        "password", "passw", "user_passw", "pwd", "secret", "client_secret",
        "kc_admin_client_secret", "token", "access_token", "jwt", "private_key",
        "privkey", "Password",
        /*
         *  A secret's part beside a segment that says something ABOUT a
         *  credential (max, mode, type, url, ...): the traces show these,
         *  the audit, a record that is kept, does not. Up to 7.25.21 it
         *  wrote them in clear.
         */
        "api_key_max", "token_mode", "secret_type", "password_url", 0
    };
    for(int i=0; secret_keys[i]; i++) {
        char name[128];
        snprintf(name, sizeof(name), "(d) a kw key named %s", secret_keys[i]);
        kw = json_pack("{s:s, s:{s:s}}", secret_keys[i], "s3cr3tvalue", "nested", secret_keys[i], "s3cr3tvalue");
        check_no_secret("set-kc-config", kw, "s3cr3tvalue", name);
        JSON_DECREF(kw)

        char command[256];
        snprintf(command, sizeof(command), "set-kc-config %s=s3cr3tvalue kc_realm=x", secret_keys[i]);
        snprintf(name, sizeof(name), "(d) %s= in the command text", secret_keys[i]);
        check_no_secret(command, NULL, "s3cr3tvalue", name);
    }

    kw = json_pack("{s:i}", "password", 1234567);
    check_no_secret("set-user-pwd", kw, "1234567", "(d) a secret that is not a string");
    JSON_DECREF(kw)

    check_no_secret(
        "command-yuno id=authz service=authz command='set-user-pwd username=bob password=hunter2'",
        NULL, "hunter2", "(d) in the command carried by command-yuno (text)"
    );
    kw = json_pack("{s:s, s:s, s:s}",
        "id", "authz", "service", "authz", "command", "set-user-pwd username=bob password=hunter2"
    );
    check_no_secret("command-yuno", kw, "hunter2", "(d) in the command carried by command-yuno (kw)");
    JSON_DECREF(kw)

    check_no_secret(
        "update-node topic_name=users content='{\"id\":\"bob\",\"password\":\"hunter2\",\"n\":1}'",
        NULL, "hunter2", "(d) in a json given in the command text"
    );
    kw = json_pack("{s:s, s:s}", "topic_name", "users",
        "content", "{\"id\": \"bob\", \"client_secret\": \"hunter2\"}"
    );
    check_no_secret("update-node", kw, "hunter2", "(d) in a json given as a kw string");
    JSON_DECREF(kw)

    check_no_secret(
        "write-attr gobj=idp attribute=kc_admin_client_secret value=hunter2",
        NULL, "hunter2", "(d) write-attr of a secret attribute: its value"
    );
    kw = json_pack("{s:s, s:s, s:s}", "gobj", "idp", "attribute", "kc_admin_client_secret", "value", "hunter2");
    check_no_secret("write-attr", kw, "hunter2", "(d) write-attr of a secret attribute (kw)");
    JSON_DECREF(kw)

    /*
     *  Not a secret: stays
     */
    kw = json_pack("{s:s, s:s}", "username", "bob", "authz", "create-node");
    json_t *jn_record = audit_record_build("create-user", kw, DATE, command_table);
    check(record_holds(jn_record, "\"bob\"") && record_holds(jn_record, "create-node") &&
        !record_holds(jn_record, "<redacted>"),
        "(d) what is not a secret stays");
    JSON_DECREF(jn_record)
    JSON_DECREF(kw)
}

/***************************************************************************
 *  (d1) a parameter that the command table declares SDF_SECRET is a secret
 *  whatever its name says. Up to 7.34.57 the audit knew the secrets by
 *  their name only, and `install-cert key64=` wrote the private key of a
 *  certificate in clear.
 ***************************************************************************/
PRIVATE void test_declared_secrets(void)
{
#define FAKE_KEY64 "bm90IGEga2V5LCBhIHRlc3Q="

    check_no_secret("install-cert name=example.com fullchain64=Y2hhaW4= key64=" FAKE_KEY64,
        NULL, "bm90IGEga2V5", "(d1) key64= in the command text");
    check_no_secret("install-cert name=example.com KEY64='" FAKE_KEY64 "'",
        NULL, "bm90IGEga2V5", "(d1) KEY64='...', another case and quoted");

    json_t *kw = json_pack("{s:s, s:s}", "name", "example.com", "key64", FAKE_KEY64);
    check_no_secret("install-cert", kw, "bm90IGEga2V5", "(d1) kw.key64");
    JSON_DECREF(kw)

    check_no_secret("command-agent agent_id=x cmd2agent='install-cert name=example.com key64=" FAKE_KEY64 "'",
        NULL, "bm90IGEga2V5", "(d1) in the command carried by command-agent (text)");
    kw = json_pack("{s:s, s:s}", "agent_id", "x",
        "cmd2agent", "install-cert name=example.com key64=" FAKE_KEY64
    );
    check_no_secret("command-agent", kw, "bm90IGEga2V5", "(d1) in the command carried by command-agent (kw)");
    JSON_DECREF(kw)

    check_no_secret("command-agent agent_id=x kw='{\"key64\": \"" FAKE_KEY64 "\"}'",
        NULL, "bm90IGEga2V5", "(d1) in a json given in the command text");

    /*
     *  What the table does not declare stays, a name that only looks like it too
     */
    json_t *jn_record = audit_record_build(
        "install-cert name=example.com fullchain64=Y2hhaW4= key64=" FAKE_KEY64 " key6=seen key640=seen2",
        NULL, DATE, command_table
    );
    check(record_holds(jn_record, "example.com") && record_holds(jn_record, "Y2hhaW4=") &&
        record_holds(jn_record, "key6=seen") && record_holds(jn_record, "key640=seen2"),
        "(d1) the other parameters stay");
    JSON_DECREF(jn_record)
}

/***************************************************************************
 *  (d2) a secret given WITHOUT its key in a command line nested in
 *  another one (command-yuno, command-agent): the audit runs before the
 *  parser of the yuno that will run it and does not know its table, so
 *  every bare word after the command name of the nested line is written
 *  `<...>` (a positional id too: `kill-yuno <...>`). The keys and the
 *  named values stay, the named secrets redacted as always. The command
 *  that the agent then forwards (to the yuno, or to its own service) is
 *  audited too, with the wrapper's line in kw.__command__: it is nested
 *  as well. Up to 7.30.26 `command-yuno ... command=set-user-pwd
 *  username=bob hunter2` was written with hunter2 in clear.
 ***************************************************************************/
PRIVATE void check_nested(const char *command, json_t *kw, const char *secret,
    const char *must_hold, const char *name)
{
    json_t *jn_record = audit_record_build(command, kw, DATE, command_table);
    char *s = record_text(jn_record);
    BOOL ok = jn_record && !strstr(s, secret) && strstr(s, must_hold);
    check(ok, name);
    if(!ok) {
        printf("     %s\n", s);
    }
    GBMEM_FREE(s);
    JSON_DECREF(jn_record)
}

PRIVATE void check_command_is(const char *command, json_t *kw, const char *expected, const char *name)
{
    json_t *jn_record = audit_record_build(command, kw, DATE, command_table);
    const char *written = kw_get_str(0, jn_record, "command", "", 0);
    BOOL ok = strcmp(written, expected) == 0;
    check(ok, name);
    if(!ok) {
        printf("     %s\n", written);
    }
    JSON_DECREF(jn_record)
}

PRIVATE void test_nested_positional_secret(void)
{
    static const char *lines[] = {
        // command-yuno: the nested command unquoted, quoted, double quoted
        "command-yuno id=X service=authz command=set-user-pwd username=bob hunter2",
        "command-yuno id=X service=authz command='set-user-pwd username=bob hunter2'",
        "command-yuno id=X service=authz command=\"set-user-pwd username=bob hunter2\"",
        "command-yuno id=X service=authz command='set-user-pwd username=bob hunter2 n=1' m=2",
        "command-yuno id=X service=authz command='set-user-pwd username=bob '\\''hunter2'\\'''",
        "command-yuno id=X service=authz command='set-user-pwd username=bob \"hunter2 two\"'",
        "command-yuno id=X service=authz command='set-user-pwd username=bob x\\ hunter2'",
        "command-yuno id=X service=authz command='set-user-pwd username=bob' hunter2",
        "COMMAND-YUNO id=X service=authz Command='set-user-pwd username=bob hunter2'",
        "command-yuno id=X service=authz command = 'set-user-pwd username=bob hunter2'",
        "command-yuno id=X service=authz command=\"set-user-pwd username=bob \\\"hunter2 two\\\"\"",
        // the IdP's admin client secret
        "command-yuno id=X service=idp command=set-kc-config username=bob kc_realm=r hunter2",
        "command-yuno id=X service=idp command='set-kc-config username=bob kc_realm=r hunter2'",
        // a password in base64 ends in '=': not a key
        "command-yuno id=X service=authz command='set-user-pwd username=bob aHVudGVyMg=='",
        "command-yuno id=X service=authz command='set-user-pwd username=bob hunter2='",
        "command-yuno id=X service=authz command='set-user-pwd username=bob =hunter2'",
        // command-agent, and a wrapper nested in a wrapper
        "command-agent service=authz command='set-user-pwd username=bob hunter2'",
        "command-agent service=authz command=set-user-pwd username=bob hunter2",
        "command-agent command=\"command-yuno id=X command='set-user-pwd username=bob hunter2'\"",
        0
    };
    for(int i=0; lines[i]; i++) {
        char name[128];
        snprintf(name, sizeof(name), "(d2) a positional secret in a nested line (%d)", i);
        const char *hidden = strstr(lines[i], "aHVudGVyMg")? "aHVudGVyMg" : "hunter2";
        // `command = '...'`: a key the parser takes as empty, then a quoted word: all <...>
        // '\'' and \" in the value: the parser ends it at that quote, see (d4): all <...>
        const char *must_hold = (strstr(lines[i], "command = ") || strstr(lines[i], "'\\''") ||
            strstr(lines[i], "\\\""))? "service=authz" : "username=bob";
        check_nested(lines[i], NULL, hidden, must_hold, name);
    }

    /*
     *  The nested line in kw.command (the GUI's way)
     */
    json_t *kw = json_pack("{s:s, s:s, s:s}",
        "id", "X", "service", "authz", "command", "set-user-pwd username=bob hunter2"
    );
    check_nested("command-yuno", kw, "hunter2", "username=bob", "(d2) in kw.command of command-yuno");
    JSON_DECREF(kw)
    kw = json_pack("{s:s, s:s}", "service", "authz", "Command", "set-user-pwd username=bob hunter2");
    check_nested("command-agent id=X command=list-yunos", kw, "hunter2", "username=bob",
        "(d2) in kw.Command (another case) of command-agent");
    JSON_DECREF(kw)

    /*
     *  The command the agent forwards: to the yuno (cmd_command_yuno takes
     *  `command` out of the kw), and to a service of its own (command-agent
     *  leaves it in): the wrapper's line rides in kw.__command__
     */
    kw = json_pack("{s:s, s:s, s:s, s:b, s:b}",
        "id", "X", "service", "authz",
        "__command__", "command-yuno id=X service=authz command='set-user-pwd username=bob hunter2'",
        "yuno_disabled", 0, "yuno_running", 1
    );
    check_nested("set-user-pwd username=bob hunter2", kw, "hunter2", "username=bob",
        "(d2) the command forwarded to the yuno: its text and kw.__command__");
    JSON_DECREF(kw)
    kw = json_pack("{s:s, s:s, s:s}",
        "service", "authz",
        "command", "set-user-pwd username=bob hunter2",
        "__command__", "command-agent service=authz command='set-user-pwd username=bob hunter2'"
    );
    check_nested("set-user-pwd username=bob hunter2", kw, "hunter2", "username=bob",
        "(d2) the command forwarded to a service of the agent: text, kw.command, kw.__command__");
    JSON_DECREF(kw)
    kw = json_pack("{s:s}",
        "__command__", "command-yuno id=X command=view-gobj-tree gobj=__root__ 3"
    );
    check_command_is("view-gobj-tree gobj=__root__ 3", kw, "view-gobj-tree gobj=__root__ <...>",
        "(d2) a read-only command forwarded to the yuno: its bare word too");
    JSON_DECREF(kw)

    /*
     *  What stays: the keys, the named values, the command names; a named
     *  secret is redacted as always; the cost accepted: a positional id
     */
    check_command_is("command-yuno id=X service=authz command='set-user-pwd username=bob hunter2'", NULL,
        "command-yuno id=X service=authz command='set-user-pwd username=bob <...>'",
        "(d2) command-yuno ... command='set-user-pwd username=bob <...>'");
    check_command_is("command-yuno id=X service=authz command=set-user-pwd username=bob hunter2", NULL,
        "command-yuno id=X service=authz command=set-user-pwd username=bob <...>",
        "(d2) command-yuno ... command=set-user-pwd username=bob <...>");
    check_nested("command-yuno id=X service=authz command='set-user-pwd username=bob password=hunter2'",
        NULL, "hunter2", "username=bob password=<redacted>",
        "(d2) a named secret of a nested line: redacted, its key stays");
    check_command_is("command-agent command='kill-yuno 3'", NULL, "command-agent command='kill-yuno <...>'",
        "(d2) the cost accepted: a positional id of a nested line is <...>");
    check_command_is("command-yuno id=X command=view-gobj-tree gobj=__root__ options='[\"gclass\", \"name\"]'",
        NULL, "command-yuno id=X command=view-gobj-tree gobj=__root__ options='[\"gclass\", \"name\"]'",
        "(d2) a nested line of keys only is written as it came");

    /*
     *  Not nested: a command of its own keeps its words (the parser that
     *  runs it is the agent's, and refuses a word it does not take)
     */
    check_command_is("kill-yuno 3", NULL, "kill-yuno 3", "(d2) a command that is not nested keeps its words");
    kw = json_pack("{s:s}", "__command__", "kill-yuno 3");
    check_command_is("kill-yuno 3", kw, "kill-yuno 3", "(d2) a kw.__command__ that is no wrapper's line: not nested");
    JSON_DECREF(kw)

    /*
     *  The FIRST word of a nested line in its own quotes: the shell's way
     *  it is one word, blanks and all, and it was kept as the command name
     *  -- with the secret inside it. The parser runs the command named by
     *  its first word with no parameters, so the secret is never used, but
     *  up to 7.30.26 it was written. A first word with a blank, a quote or
     *  a backslash in it (its own enclosing quotes apart) is <...>.
     */
    static const char *first_quoted[] = {
        "command-agent service=authz command=\"'set-user-pwd username=bob hunter2'\"",
        "command-yuno id=X service=authz command=\"'set-user-pwd username=bob hunter2'\"",
        "command-yuno id=X service=authz command='\"set-user-pwd username=bob hunter2\"'",
        "command-yuno id=X service=authz command=\"'set-user-pwd username=bob hunter2' n=1\"",
        "command-yuno id=X service=authz command='set-user-pwd\\ username=bob\\ hunter2'",
        "command-yuno id=X service=authz command=\"'list-x username=bob hunter2'\"",
        // no blank: the parser runs `unlock` with hunter2 as its first parameter
        "command-yuno id=X service=authz command=\"'unlock'hunter2\"",
        0
    };
    for(int i=0; first_quoted[i]; i++) {
        char name[128];
        snprintf(name, sizeof(name), "(d3) a nested line whose first word is quoted (%d)", i);
        check_nested(first_quoted[i], NULL, "hunter2", "service=authz", name);
    }
    check_command_is("command-agent service=authz command=\"'set-user-pwd username=bob hunter2'\"", NULL,
        "command-agent service=authz command=\"<...>\"",
        "(d3) command-agent ... command=\"'set-user-pwd ... <s>'\": the first word is <...>");

    /*
     *  In kw.command: the full record and the read-only one (a first word
     *  that begins as a read-only command named the record read-only, and
     *  the record wrote the word whole after "command=")
     */
    kw = json_pack("{s:s, s:s}", "service", "authz", "command", "'set-user-pwd username=bob hunter2'");
    check_nested("command-agent", kw, "hunter2", "service", "(d3) in kw.command, quoted: the full record");
    JSON_DECREF(kw)
    kw = json_pack("{s:s, s:s}", "service", "authz", "command", "'list-x username=bob hunter2'");
    check_nested("command-agent", kw, "hunter2", "service", "(d3) in kw.command, quoted, read-only first word");
    JSON_DECREF(kw)
    kw = json_pack("{s:s, s:s, s:s}", "id", "X", "service", "authz", "command", "'view-x hunter2'");
    check_nested("command-yuno", kw, "hunter2", "command-yuno", "(d3) in kw.command of command-yuno, read-only first word");
    JSON_DECREF(kw)

    /*
     *  The record of the command the agent forwards: its text is the
     *  nested line, first word and all
     */
    kw = json_pack("{s:s, s:s, s:s}",
        "service", "authz",
        "command", "'set-user-pwd username=bob hunter2'",
        "__command__", "command-agent service=authz command=\"'set-user-pwd username=bob hunter2'\""
    );
    check_nested("'set-user-pwd username=bob hunter2'", kw, "hunter2", "service",
        "(d3) the forwarded record of a quoted first word: text, kw.command, kw.__command__");
    check_command_is("'set-user-pwd username=bob hunter2'", kw, "<...>",
        "(d3) the forwarded record of a quoted first word: its text is <...>");
    JSON_DECREF(kw)
    kw = json_pack("{s:s, s:s, s:b, s:b}",
        "id", "X",
        "__command__", "command-yuno id=X command=\"'view-x username=bob hunter2'\"",
        "yuno_disabled", 0, "yuno_running", 1
    );
    check_nested("'view-x username=bob hunter2'", kw, "hunter2", "<...>",
        "(d3) a forwarded record whose quoted first word begins as a read-only command");
    JSON_DECREF(kw)

    /*
     *  What stays: a command name in its own quotes, alone
     */
    check_command_is("command-yuno id=X command=\"'list-yunos'\"", NULL,
        "command-yuno id=X command=\"'list-yunos'\"",
        "(d3) a nested command name in its own quotes is kept");
    check_command_is("command-agent command=\"'kill-yuno' 3\"", NULL,
        "command-agent command=\"'kill-yuno' <...>\"",
        "(d3) a nested command name in its own quotes is kept, its bare word is not");

    /*
     *  (d4) where the shell's words are not the parser's. The parser takes
     *  no '\' as an escape, and a quote only where a value (or a word)
     *  begins, closed by the next quote of its kind; the shell's words
     *  join what it cuts (x=''\'' <s> is ONE keyed word for the shell, a
     *  value '' and two more words for the parser). The parser of the
     *  target refuses such a line, so nothing is used, but up to 7.30.26
     *  the bare word it holds was written in clear. From the first word
     *  the two read otherwise, the rest of the line is <...>.
     */
    static const char *apart[] = {
        "command-agent service=authz command=\"set-user-pwd bob x=''\\'' hunter2\"",
        "command-yuno id=X command=\"kill-yuno x=''\\\\'' y=6' hunter2\"",
        "command-agent command=\"\\\"COMMAND-AGENT\\\" command='kill-yuno hunter2'\"",
        // a quote inside a value, a value with no closing quote, a word after the quote
        "command-yuno id=X command=\"set-user-pwd username=bob x=a' hunter2'\"",
        "command-yuno id=X command=\"set-user-pwd username=bob x='a hunter2\"",
        "command-yuno id=X command=\"set-user-pwd username=bob x='a'hunter2\"",
        // a '\' that takes the blank after it: one word of the shell, two of the parser
        "command-yuno id=X command=\"set-user-pwd username=bob x=a\\ hunter2\"",
        0
    };
    for(int i=0; apart[i]; i++) {
        char name[128];
        snprintf(name, sizeof(name), "(d4) a nested line the parser reads otherwise (%d)", i);
        check_nested(apart[i], NULL, "hunter2", "command", name);
    }
    check_command_is("command-agent service=authz command=\"set-user-pwd bob x=''\\'' hunter2\"", NULL,
        "command-agent service=authz command=\"set-user-pwd <...> <...>\"",
        "(d4) the shell's quote in a word of the command value: from it on, <...>");
    check_command_is("command-agent command=\"\\\"COMMAND-AGENT\\\" command='kill-yuno hunter2'\"", NULL,
        "command-agent <...>",
        "(d4) a \\\" in the command value: the parser ends it there, <...>");
    check_command_is("command-yuno id=X command=\"set-user-pwd username=bob x=a' hunter2'\"", NULL,
        "command-yuno id=X command=\"set-user-pwd username=bob <...>\"",
        "(d4) a quote inside a value: from it on, <...>");
    check_command_is("command-yuno id=X command=\"set-x n=1 note='a b' m=\\\"q\\\"\" k=2", NULL,
        "command-yuno id=X <...>",
        "(d4) a backslash in the command value of the wrapper: from it on, <...>");
    check_command_is("command-yuno id=X command=\"set-x n=1 note='a b' x=a'b c'\" k=2", NULL,
        "command-yuno id=X command=\"set-x n=1 note='a b' <...>\" k=2",
        "(d4) the level above goes on after the value's closing quote");

    /*
     *  (d5) what is judged is where the two CUT a word, not every quote in
     *  it. A value that does not open with a quote is cut by the parser
     *  at the first blank, whatever quotes it holds: a word with no blank
     *  in it (no quoted piece with a blank, no '\' before a blank) ends
     *  at the same byte for both. A json written without quotes of its own
     *  -- the documented form of record=, options=, filter= -- is such a
     *  word, and up to the fix it made the rest of the line <...>, the
     *  target's id= and service= with it. A quoted piece with a blank in
     *  such a value is still cut otherwise: from it on, <...>.
     */
    check_command_is(
        "command-yuno id=X service=treedb command=delete-node topic_name=items "
            "record={\"id\":\"item1\"} options={\"force\":1}", NULL,
        "command-yuno id=X service=treedb command=delete-node topic_name=items "
            "record={\"id\":\"item1\"} options={\"force\":1}",
        "(d5) a json without its own quotes, at the top of a wrapper's line: written");
    check_command_is(
        "command-yuno service=treedb command=delete-node topic_name=items "
            "record={\"id\":\"item1\"} options={\"force\":1} id=X", NULL,
        "command-yuno service=treedb command=delete-node topic_name=items "
            "record={\"id\":\"item1\"} options={\"force\":1} id=X",
        "(d5) a json without its own quotes: the id= after it is written");
    check_command_is(
        "command-yuno service=treedb command=update-node topic_name=users "
            "record={\"id\":\"bob\",\"password\":\"hunter2\"} id=X", NULL,
        "command-yuno service=treedb command=update-node topic_name=users "
            "record={\"id\":\"bob\",\"password\":\"<redacted>\"} id=X",
        "(d5) a json without its own quotes: its password redacted inside, the id= after it");
    check_command_is(
        "command-yuno id=X service=treedb command='update-node topic_name=users "
            "record={\"id\":\"bob\",\"password\":\"hunter2\"} options={\"force\":1}'", NULL,
        "command-yuno id=X service=treedb command='update-node topic_name=users "
            "record={\"id\":\"bob\",\"password\":\"<redacted>\"} options={\"force\":1}'",
        "(d5) a json without its own quotes in a nested line: written, its password redacted");
    check_command_is(
        "command-agent service=authz command=list-x filter={\"id\":\"bob\"} level=2", NULL,
        "command-agent service=authz command=list-x filter={\"id\":\"bob\"} level=2",
        "(d5) filter={...} in the line of command-agent: written");
    check_command_is("command-yuno id=X command=\"set-x n=1 note='a b' x=a'b\" k=2", NULL,
        "command-yuno id=X command=\"set-x n=1 note='a b' x=a'b\" k=2",
        "(d5) a quote inside a value with no blank: both cut it at the blank, written");

    static const char *json_apart[] = {
        // a blank inside a quoted piece of a json value: the parser cuts the value there
        "command-yuno id=X command='update-node record={\"note\":\"a hunter2\"}'",
        "command-yuno id=X command=update-node record={\"note\":\"a hunter2\"} id=Y",
        "command-yuno id=X command=\"update-node record={'note':'a hunter2'}\"",
        "command-yuno id=X command='update-node record={\"a\":1}x\\ hunter2'",
        "command-agent service=authz command=set-x filter={\"id\":\"bob\tx\"}\thunter2",
        0
    };
    for(int i=0; json_apart[i]; i++) {
        char name[128];
        snprintf(name, sizeof(name), "(d5) a json value the parser cuts otherwise (%d)", i);
        check_nested(json_apart[i], NULL, "hunter2", "command", name);
    }
    check_command_is("command-yuno id=X command=update-node record={\"note\":\"a hunter2\"} id=Y", NULL,
        "command-yuno id=X command=update-node <...>",
        "(d5) a quoted piece with a blank in a json value: from it on, <...>");
}

/***************************************************************************
 *  (d6) the shell's '\'' (a '\' before a "'") in a word: json has no such
 *  escape, the parser takes no '\' as one, and where the shell's pieces
 *  begin depends on the text around. The json reader of the text read
 *  '\'' as a string "\'" and wrote the password after it in clear:
 *  `update-node record='{'\''password'\'':'\''<s>'\''}'` was written
 *  `...:'<redacted>'<s>'\''}` (7.30.26). Fail closed: from such a word on
 *  the line is <...>, its key kept (a word after it could be a secret by
 *  what it follows, "Basic <s>"), in a command of the agent itself as in a
 *  nested line. A secret's value is its whole shell word and stays
 *  redacted whole.
 ***************************************************************************/
PRIVATE void test_shell_quote(void)
{
    static const char *lines[] = {
        // a command of the agent itself
        "update-node record='{'\\''password'\\'':'\\''hunter2'\\''}'",
        "update-node record='{'\\''password'\\'':'\\''hunter2'\\''}' id=X",
        "write-attr x={'\\''password'\\'': '\\''hunter2'\\''}",
        "write-attr x='{'\\''password'\\'': '\\''hunter2'\\''}'",
        "update-node record={'\\''password'\\'':'\\''hunter2'\\''} id=X",
        "update-node record=\"{'\\''password'\\'':'\\''hunter2'\\''}\" id=X",
        "update-node record={'password':'\\''hunter2'\\''}",
        "update-node {'\\''password'\\'':'\\''hunter2'\\''}",
        // nested: a word the parser reads alike but for its '\''
        "command-yuno id=X command=update-node record={'\\''password'\\'':'\\''hunter2'\\''}",
        "command-agent service=x command=update-node record={'\\''password'\\'':'\\''hunter2'\\''}",
        "command-yuno id=X command=update-node record=\"{'\\''password'\\'':'\\''hunter2'\\''}\" id=Y",
        "command-yuno id=X command='update-node record=\"{'\\''password'\\'':'\\''hunter2'\\''}\"'",
        0
    };
    for(int i=0; lines[i]; i++) {
        char name[128];
        snprintf(name, sizeof(name), "(d6) the shell's '\\'' in a word: <...> (%d)", i);
        check_nested(lines[i], NULL, "hunter2", "<...>", name);
    }
    check_command_is("update-node record='{'\\''password'\\'':'\\''hunter2'\\''}'", NULL,
        "update-node record=<...>",
        "(d6) record='{'\\''password'\\'':...}': the value <...>, the key kept");
    check_command_is("update-node record=\"{'\\''password'\\'':'\\''hunter2'\\''}\" id=X", NULL,
        "update-node record=<...>",
        "(d6) record=\"{'\\''password'\\'':...}\" id=X: from the value on, <...>");
    check_command_is("update-node id=X note='it'\\''s' Basic hunter2", NULL,
        "update-node id=X note=<...>",
        "(d6) a word kept after it could be a secret by what it follows: the rest <...>");
    check_command_is("command-yuno id=X command=update-node record={'\\''password'\\'':'\\''hunter2'\\''}", NULL,
        "command-yuno id=X command=update-node <...>",
        "(d6) in a nested line: from that word on, <...>");

    /*
     *  What stays: a secret's whole shell word redacted, a json written with
     *  its own escapes, and a json without quotes of its own (its password
     *  redacted, the id= after it)
     */
    check_command_is("set-user-pwd username=bob password='it'\\''s hunter2' n=1", NULL,
        "set-user-pwd username=bob password='<redacted>' n=1",
        "(d6) password='it'\\''s <s>': still redacted whole, n=1 kept");
    check_command_is("update-node record={\"cfg\":\"{\\\"password\\\":\\\"hunter2\\\"}\"} id=X", NULL,
        "update-node record={\"cfg\":\"{\\\"password\\\":\\\"<redacted>\\\"}\"} id=X",
        "(d6) an escaped json (\\\" only): written, its password redacted");
    check_command_is(
        "command-yuno service=treedb command=update-node topic_name=users "
            "record={\"id\":\"bob\",\"password\":\"hunter2\"} id=X", NULL,
        "command-yuno service=treedb command=update-node topic_name=users "
            "record={\"id\":\"bob\",\"password\":\"<redacted>\"} id=X",
        "(d6) a json without its own quotes: still written, the id= after it");
}

/***************************************************************************
 *  (d7) the shell's OTHER way of putting a quote inside a quoted piece, the
 *  quote splice '"'"' (and its twin "'"'"): no backslash, but the same
 *  trouble as '\''. The json reader of the text paired the quotes otherwise
 *  than the shell and wrote the password after them in clear:
 *  `update-node record='{'"'"'password'"'"':'"'"'<s>'"'"'}'` was written
 *  `...'<redacted>'"'<s>'"'"'}'` (7.30.26), and so was any other switch of
 *  quoted pieces inside a word ('"'<s>'"', 'a''b'), and a piece that holds
 *  only a quote between unquoted bytes ({'"'password'"':...}, the shell's
 *  {"password":...}). Fail closed as with
 *  '\'': from such a word on the line is <...>, its key kept. A quote of
 *  one kind inside a value quoted with the other (note="it's",
 *  {"id":"a'b"}) is no switch, and is written.
 ***************************************************************************/
PRIVATE void test_shell_quote_splice(void)
{
    static const char *lines[] = {
        // a command of the agent itself
        "update-node record='{'\"'\"'password'\"'\"':'\"'\"'hunter2'\"'\"'}'",
        "update-node record='{'\"'\"'password'\"'\"':'\"'\"'hunter2'\"'\"'}' id=X",
        "update-node record='{\"password\":\"it'\"'\"'s hunter2\"}'",
        "write-attr x={'\"'\"'password'\"'\"': '\"'\"'hunter2'\"'\"'}",
        "write-attr x='{'\"'\"'password'\"'\"': '\"'\"'hunter2'\"'\"'}'",
        "update-node record={'\"'\"'password'\"'\"':'\"'\"'hunter2'\"'\"'} id=X",
        "update-node {'\"'\"'password'\"'\"':'\"'\"'hunter2'\"'\"'}",
        // the twin, with double quotes
        "update-node record=\"{\"'\"'\"password\"'\"'\":\"'\"'\"hunter2\"'\"'\"}\"",
        "update-node record=\"{'password':'it\"'\"'\"s hunter2'}\" id=X",
        "write-attr x=\"{\"'\"'\"password\"'\"'\": \"'\"'\"hunter2\"'\"'\"}\"",
        // any other switch of quoted pieces, of either kind
        "update-node record='{'\"'password'\"':'\"'hunter2'\"'}'",
        "update-node record=\"{\"'\"password\"'\":\"'\"hunter2\"'\"}\" id=X",
        "update-node record='{\"password\":'\"'hunter2'\"'}'",
        "update-node record='{\"password\":\"a\"'\"'hunter2'\"'}'",
        "update-node record='{\"password\":'' hunter2}'",
        // a piece that holds only a quote, between unquoted bytes
        "update-node record={'\"'id'\"':1,'\"'password'\"':'\"'hunter2'\"'} n=1",
        "update-node record={\"'\"password\"'\":\"'\"hunter2\"'\"} id=X",
        // nested
        "command-yuno id=X command=update-node record={'\"'\"'password'\"'\"':'\"'\"'hunter2'\"'\"'}",
        "command-agent service=x command='update-node record=\"{\"'\"'\"password\"'\"'\":\"'\"'\"hunter2\"'\"'\"}\"'",
        0
    };
    for(int i=0; lines[i]; i++) {
        char name[128];
        snprintf(name, sizeof(name), "(d7) a quote splice '\"'\"' in a word: <...> (%d)", i);
        check_nested(lines[i], NULL, "hunter2", "<...>", name);
    }
    check_command_is("update-node record='{'\"'\"'password'\"'\"':'\"'\"'hunter2'\"'\"'}'", NULL,
        "update-node record=<...>",
        "(d7) record='{'\"'\"'password'\"'\"':...}': the value <...>, the key kept");
    check_command_is("update-node record=\"{\"'\"'\"password\"'\"'\":\"'\"'\"hunter2\"'\"'\"}\" id=X", NULL,
        "update-node record=<...>",
        "(d7) the twin \"'\"'\" and id=X after it: from the value on, <...>");
    check_command_is("update-node record='{'\"'password'\"':'\"'hunter2'\"'}' id=X", NULL,
        "update-node record=<...>",
        "(d7) '\"'<s>'\"': a switch of pieces, from the value on, <...>");
    check_command_is("update-node id=X note='a''b' Basic hunter2", NULL,
        "update-node id=X note=<...>",
        "(d7) 'a''b': a switch of the same kind, from it on, <...>");
    check_command_is("update-node id=X note='it'\"'\"'s' Basic hunter2", NULL,
        "update-node id=X note=<...>",
        "(d7) a word kept after it could be a secret by what it follows: the rest <...>");

    /*
     *  What stays: a secret's whole shell word redacted, and a quote of one
     *  kind inside a value quoted with the other
     */
    check_command_is("set-user-pwd username=bob password='it'\"'\"'s hunter2' n=1", NULL,
        "set-user-pwd username=bob password='<redacted>' n=1",
        "(d7) password='it'\"'\"'s <s>': still redacted whole, n=1 kept");
    check_command_is("update-node id=X note=\"it's\" n=1", NULL,
        "update-node id=X note=\"it's\" n=1",
        "(d7) note=\"it's\": written");
    check_command_is("update-node record={\"id\":\"a'b\",\"password\":\"hunter2\"} n=1", NULL,
        "update-node record={\"id\":\"a'b\",\"password\":\"<redacted>\"} n=1",
        "(d7) {\"id\":\"a'b\"}: written, its password redacted");
    check_command_is("update-node record='{\"id\":\"a\\\"b\"}' note='\"' n=1", NULL,
        "update-node record='{\"id\":\"a\\\"b\"}' note='\"' n=1",
        "(d7) a lone quote of the other kind: written");
    check_command_is("update-node note=\"'\" x='\"' n=1", NULL,
        "update-node note=\"'\" x='\"' n=1",
        "(d7) a value that is one quote of the other kind: written");
    check_command_is("update-node record={\"id\":\"'\",\"password\":\"hunter2\"} n=1", NULL,
        "update-node record=<...>",
        "(d7) the cost: a json string that is one quote between unquoted bytes, <...>");
    check_command_is("update-node id=X note='a b' x=\"c d\" y='' z=\"\" n=1", NULL,
        "update-node id=X note='a b' x=\"c d\" y='' z=\"\" n=1",
        "(d7) quoted pieces with no switch in a word, empty ones too: written");
    check_command_is("update-node note=\"a\\\"'\\\"b\" n=1", NULL,
        "update-node note=\"a\\\"'\\\"b\" n=1",
        "(d7) an escaped quote in a \"...\" piece closes nothing: written");
    check_command_is("update-node record={\"cfg\":\"{\\\"a\\\":\\\"\\\"}\"} n=1", NULL,
        "update-node record={\"cfg\":\"{\\\"a\\\":\\\"\\\"}\"} n=1",
        "(d7) an escaped json with an empty string: written");
    check_command_is("update-node record={\"a\":\"\",\"b\":[\"x\",\"y\"],\"password\":\"hunter2\"} n=1", NULL,
        "update-node record={\"a\":\"\",\"b\":[\"x\",\"y\"],\"password\":\"<redacted>\"} n=1",
        "(d7) a json without its own quotes (empty strings, a list): written, its password redacted");
}

/***************************************************************************
 *  (d8) a quote inside a KEY: the shell reads the key without its quotes
 *  (p'a'ssword=<s> is password=<s>, '{"p'a'ssword":"<s>"}' is
 *  {"password":"<s>"}), while the parser keeps them and the scan judged
 *  the word after the last quote ("ssword"): written with <s> in clear
 *  (7.30.26). A key=value word whose key, without its quotes, is a
 *  secret's fails closed: from it on, <...>. A json key is judged without
 *  its quotes, and with the bytes it is glued to ("pass"word":), and its
 *  value is redacted. A quote in a plain key, or in a value, is written.
 ***************************************************************************/
PRIVATE void test_quote_in_key(void)
{
    static const char *lines[] = {
        "create-realm p'a'ssword=hunter2",
        "create-realm 'p'assword=hunter2 n=1",
        "update-node p\"a\"ssword=hunter2",
        "update-node id=X P\"assw\"o\"rd\"='a hunter2' n=1",
        "write-attr j'w't=hunter2",
        "update-realm id=x record='{\"p'a'ssword\":\"hunter2\"}'",
        "update-realm id=x record='{\"'p'assword\":\"'hunter2'\"}'",
        "update-realm id=x record={\"p'a'ssword\":\"hunter2\"} n=1",
        "update-node record={\"'api_k\"e\"y'\":\"'hunter2'\"} n=1",
        "update-node record='{\"id\":1,\"pa\"ss\"word\":\"hunter2\"}'",
        "command-yuno id=X command=create-realm p'a'ssword=hunter2",
        "command-yuno id=X command='update-realm record={\"p\"a\"ssword\":\"hunter2\"}'",
        0
    };
    for(int i=0; lines[i]; i++) {
        char name[128];
        snprintf(name, sizeof(name), "(d8) a quote in a secret's key: the secret not written (%d)", i);
        check_nested(lines[i], NULL, "hunter2", "", name);
    }
    check_nested("update-node id=X content'64'=aHVudGVyMg== n=1", NULL, "aHVudGVyMg", "",
        "(d8) content'64'=<base64>: the content not written");

    check_command_is("create-realm p'a'ssword=hunter2", NULL,
        "create-realm <...>",
        "(d8) p'a'ssword=<s>: from it on, <...>");
    check_command_is("create-realm id=X 'p'assword=hunter2 n=1", NULL,
        "create-realm id=X <...>",
        "(d8) 'p'assword=<s> n=1: from it on, <...>, id=X kept");
    check_command_is("update-node id=X p\"a\"ssword=hunter2", NULL,
        "update-node id=X <...>",
        "(d8) p\"a\"ssword=<s>: from it on, <...>");
    check_command_is("update-realm id=x record='{\"p'a'ssword\":\"hunter2\"}'", NULL,
        "update-realm id=x record='{\"p'a'ssword\":\"<redacted>\"}'",
        "(d8) the json key \"p'a'ssword\": its value redacted");
    check_command_is("update-realm id=x record='{\"'p'assword\":\"'hunter2'\"}'", NULL,
        "update-realm id=x record='{\"'p'assword\":\"<redacted>\"}'",
        "(d8) the json key \"'p'assword\": its value redacted");

    /*
     *  What stays: a quote in a key that is no secret's, in a value
     */
    check_command_is("update-node id=X a'b'=c n=1", NULL,
        "update-node id=X a'b'=c n=1",
        "(d8) a'b'=c: a plain key, written");
    check_command_is("update-node id=X record='{\"a'b'\":\"c\"}' n=1", NULL,
        "update-node id=X record='{\"a'b'\":\"c\"}' n=1",
        "(d8) a plain json key with quotes: written");
    check_command_is("update-node id=X note=\"it's\" record={\"id\":\"a'b\"} n=1", NULL,
        "update-node id=X note=\"it's\" record={\"id\":\"a'b\"} n=1",
        "(d8) a quote in a value: written");
    check_command_is("update-node id=X record={\"id\":\"x\",\"note\":\"a=b\"} n=1", NULL,
        "update-node id=X record={\"id\":\"x\",\"note\":\"a=b\"} n=1",
        "(d8) a '=' after a quote in a value: written");
}

/***************************************************************************
 *  (d9) a key with quotes is read again without them (d8) only up to
 *  QUOTED_KEY_MAX (128) bytes: a longer one fails closed, judged a
 *  secret's. A secret's name is found anywhere in a key, so no cap on the
 *  bytes judged could be sound. 7.30.26 copied the whole key and judged it
 *  twice: x '<4 MB>=1 took 2.4 times as long to audit as x <4 MB>=1. The
 *  big blocks the audit asks for tell it without a clock.
 ***************************************************************************/
PRIVATE size_t s_big_size = 0;
PRIVATE int s_big_allocs = 0;

PRIVATE void *counting_malloc(size_t size)
{
    if(s_big_size && size >= s_big_size) {
        s_big_allocs++;
    }
    return s_real_malloc(size);
}

PRIVATE void *counting_realloc(void *ptr, size_t size)
{
    if(s_big_size && size >= s_big_size) {
        s_big_allocs++;
    }
    return s_real_realloc(ptr, size);
}

PRIVATE void *counting_calloc(size_t n, size_t size)
{
    if(s_big_size && n*size >= s_big_size) {
        s_big_allocs++;
    }
    return s_real_calloc(n, size);
}

PRIVATE int big_allocs_of(const char *head, size_t n, const char *tail)
{
    size_t hl = strlen(head), tl = strlen(tail);
    char *line = gbmem_malloc(hl + n + tl + 1);
    if(!line) {
        return -1;
    }
    memcpy(line, head, hl);
    memset(line + hl, 'a', n);
    memcpy(line + hl + n, tail, tl);
    line[hl + n + tl] = 0;

    gbmem_get_allocators(&s_real_malloc, &s_real_realloc, &s_real_calloc, &s_real_free);
    gbmem_set_allocators(counting_malloc, counting_realloc, counting_calloc, s_real_free);
    s_big_allocs = 0;
    s_big_size = n;
    json_t *jn_record = audit_record_build(line, NULL, DATE, command_table);
    s_big_size = 0;
    gbmem_set_allocators(s_real_malloc, s_real_realloc, s_real_calloc, s_real_free);

    JSON_DECREF(jn_record)
    gbmem_free(line);
    return s_big_allocs;
}

PRIVATE void test_quoted_key_cap(void)
{
    size_t n = 1024*1024;
    int plain = big_allocs_of("update-node x ", n, "=1");
    int quoted = big_allocs_of("update-node x '", n, "=1");
    int inner = big_allocs_of("update-node x a'", n, "'=1");
    printf("     blocks of 1 MiB or more: %d plain key, %d quoted, %d with a quote inside\n",
        plain, quoted, inner);
    check(plain >= 0 && quoted == plain,
        "(d9) x '<1 MiB>=1: no block of the size of the key more than x <1 MiB>=1");
    check(plain >= 0 && inner == plain,
        "(d9) x a'<1 MiB>'=1: no block of the size of the key more than x <1 MiB>=1");

    /*
     *  At the cap a plain key with quotes is judged and written; past it,
     *  from it on <...>. A secret's name anywhere in a long key is never
     *  written.
     */
    char key[QUOTED_KEY_MAX_TEST + 2];
    char line[4*QUOTED_KEY_MAX_TEST];
    memset(key, 'k', sizeof(key));
    key[0] = '\'';
    key[2] = '\'';
    key[QUOTED_KEY_MAX_TEST] = 0;
    snprintf(line, sizeof(line), "update-node id=X %s=c n=1", key);
    check_command_is(line, NULL, line,
        "(d9) a plain key with quotes, 128 bytes: written");
    key[QUOTED_KEY_MAX_TEST] = 'k';
    key[QUOTED_KEY_MAX_TEST + 1] = 0;
    snprintf(line, sizeof(line), "update-node id=X %s=c n=1", key);
    check_command_is(line, NULL, "update-node id=X <...>",
        "(d9) a plain key with quotes, 129 bytes: from it on, <...>");

    char pad[201];
    memset(pad, 'a', sizeof(pad) - 1);
    pad[sizeof(pad) - 1] = 0;
    snprintf(line, sizeof(line), "create-realm %s_p'a'ssword=hunter2", pad);
    check_nested(line, NULL, "hunter2", "",
        "(d9) <200 a>_p'a'ssword=<s>: the secret not written");
    snprintf(line, sizeof(line), "update-realm id=x record='{\"%s_p'a'ssword\":\"hunter2\"}'", pad);
    check_nested(line, NULL, "hunter2", "",
        "(d9) the json key \"<200 a>_p'a'ssword\": the secret not written");
    snprintf(line, sizeof(line), "create-realm p'a'ssword_%s=hunter2", pad);
    check_nested(line, NULL, "hunter2", "",
        "(d9) p'a'ssword_<200 a>=<s>: the secret not written");
    snprintf(line, sizeof(line), "update-realm id=x record='{\"p'a'ssword_%s\":\"hunter2\"}'", pad);
    check_nested(line, NULL, "hunter2", "",
        "(d9) the json key \"p'a'ssword_<200 a>\": the secret not written");
    char expected[sizeof(line)];
    snprintf(line, sizeof(line), "update-realm id=x record={\"%s'b'\":\"c\"} n=1", pad);
    snprintf(expected, sizeof(expected), "update-realm id=x record={\"%s'b'\":\"<redacted>\"} n=1", pad);
    check_command_is(line, NULL, expected,
        "(d9) a plain json key with quotes, 203 bytes: its value redacted");
}

/***************************************************************************
 *  (e) a stats command with a reset is a write: the full record
 ***************************************************************************/
PRIVATE void test_stats_reset(void)
{
    json_t *kw = json_pack("{s:s, s:s, s:s, s:o}",
        "id", "gate_x", "stats", "__reset__", "__username__", "operator@example.com",
        "__md_iev__", md_iev_via_controlcenter("stats-yuno")
    );
    json_t *jn_record = audit_record_build("stats-yuno", kw, DATE, command_table);
    check(json_object_get(jn_record, "source") && json_object_get(jn_record, "kw") &&
        record_holds(jn_record, "__reset__"),
        "(e) stats-yuno with kw stats=__reset__: the full record, with source");
    JSON_DECREF(jn_record)
    JSON_DECREF(kw)

    jn_record = audit_record_build("stats-agent stats=__reset__", NULL, DATE, command_table);
    check(!only_command_date_user(jn_record), "(e) stats-agent stats=__reset__ (text): the full record");
    JSON_DECREF(jn_record)

    jn_record = audit_record_build("stats-yuno id=\"gate_x\" stats=\"__reset__\"", NULL, DATE, command_table);
    check(!only_command_date_user(jn_record), "(e) stats-yuno stats=\"__reset__\" (gui_agent): the full record");
    JSON_DECREF(jn_record)

    kw = json_pack("{s:s, s:s}", "command", "stats-yuno", "stats", "__reset__");
    jn_record = audit_record_build("command-yuno", kw, DATE, command_table);
    check(!only_command_date_user(jn_record), "(e) command-yuno command=stats-yuno with a reset: the full record");
    JSON_DECREF(jn_record)
    JSON_DECREF(kw)

    jn_record = audit_record_build("stats-yuno id=gate_x", NULL, DATE, command_table);
    check(only_command_date_user(jn_record), "(e) stats-yuno without a reset: still read-only");
    JSON_DECREF(jn_record)
}

/***************************************************************************
 *  (f) the parser trims blanks around the key: so does the redaction
 ***************************************************************************/
PRIVATE void test_content64_blank_before_equal(void)
{
    const char *b64 = "f0VMRgIBAQAAAAAAAAAAAAIAPgABAAAAAAAAAAAAAAA=";
    const char *forms[] = {
        "install-binary id=auth_bff content64 =%s",
        "install-binary id=auth_bff\tcontent64\t=%s",
        "install-binary id=auth_bff content64= %s",
        "install-binary id=auth_bff content64='%s",     // a quote that never ends
        0
    };
    for(int i=0; forms[i]; i++) {
        char line[512];
        snprintf(line, sizeof(line), forms[i], b64);
        json_t *jn_record = audit_record_build(line, NULL, DATE, command_table);
        char name[128];
        snprintf(name, sizeof(name), "(f) no base64 in the record: %.40s", forms[i]);
        check(jn_record && !record_holds(jn_record, "f0VMRgIB"), name);
        JSON_DECREF(jn_record)
    }
}

/***************************************************************************
 *  (g) many short content64 values: no overflow, nothing cut, no log
 ***************************************************************************/
PRIVATE void test_short_content64_values(void)
{
    const char *line = "update-binary id=x content64=QQ== content64=QQ== content64=QQ== "
        "content64=QQ== content64=QQ== id2=tail";
    int errors = s_errors;
    json_t *jn_record = audit_record_build(line, NULL, DATE, command_table);
    const char *command = kw_get_str(0, jn_record, "command", "", 0);
    check(strstr(command, "id2=tail") != NULL && strstr(command, "QQ==") == NULL,
        "(g) 5 short content64 values: all redacted, the end of the command kept");
    check(s_errors == errors, "(g) 5 short content64 values: no error logged");
    JSON_DECREF(jn_record)
}

/***************************************************************************
 *  (h) a long read-only command is not cut
 ***************************************************************************/
PRIVATE void test_long_read_only(void)
{
    gbuffer_t *gbuf = gbuffer_create(8192, 8192);
    gbuffer_printf(gbuf, "nodes treedb_name=treedb_x topic_name=users filter='{\"id\":[");
    while(gbuffer_leftbytes(gbuf) < 6000) {
        gbuffer_printf(gbuf, "\"user%05zu\",", gbuffer_leftbytes(gbuf));
    }
    gbuffer_printf(gbuf, "\"last\"]}' options='{\"list_dict\":true}'");
    const char *line = gbuffer_cur_rd_pointer(gbuf);

    json_t *jn_record = audit_record_build(line, NULL, DATE, command_table);
    const char *command = kw_get_str(0, jn_record, "command", "", 0);
    check(only_command_date_user(jn_record) && strcmp(command, line) == 0,
        "(h) a read-only command of 6000 chars is recorded whole");
    JSON_DECREF(jn_record)
    GBUFFER_DECREF(gbuf)
}

/***************************************************************************
 *  (i) command-yuno: the command that RUNS is the one of the text
 ***************************************************************************/
PRIVATE void test_wrapper_text_wins(void)
{
    json_t *kw = json_pack("{s:s, s:s}", "command", "list-yunos", "__username__", "operator@example.com");
    json_t *jn_record = audit_record_build(
        "command-yuno id=treedb service=treedb_x command='delete-node topic_name=users id=bob force=1'",
        kw, DATE, command_table
    );
    check(!only_command_date_user(jn_record) && json_object_get(jn_record, "kw"),
        "(i) command-yuno: kw.command=list-yunos, text command='delete-node': the full record");
    JSON_DECREF(jn_record)
    JSON_DECREF(kw)

    kw = json_pack("{s:s}", "command", "delete-node id=bob");
    jn_record = audit_record_build("command-yuno id=treedb command=list-yunos", kw, DATE, command_table);
    check(only_command_date_user(jn_record),
        "(i) command-yuno: text command=list-yunos wins over kw.command: minimal");
    JSON_DECREF(jn_record)
    JSON_DECREF(kw)

    /*
     *  The key in another case is NOT the command that runs: the parser
     *  stores COMMAND=... under "COMMAND", the handler reads "command"
     */
    kw = json_pack("{s:s, s:s}", "command", "delete-yuno id=gate", "__username__", "mallory");
    jn_record = audit_record_build("command-yuno id=x COMMAND=list-yunos", kw, DATE, command_table);
    check(!only_command_date_user(jn_record) && json_object_get(jn_record, "kw") &&
        record_holds(jn_record, "delete-yuno"),
        "(i) command-yuno COMMAND=list-yunos, kw.command=delete-yuno: the full record, with delete-yuno");
    JSON_DECREF(jn_record)
    JSON_DECREF(kw)

    jn_record = audit_record_build(
        "command-yuno id=x command=write-attr attribute=api_key value=S3CR3T COMMAND=list-yunos",
        NULL, DATE, command_table
    );
    check(!only_command_date_user(jn_record) && !record_holds(jn_record, "S3CR3T"),
        "(i) command-yuno command=write-attr ... COMMAND=list-yunos: the full record, the secret redacted");
    JSON_DECREF(jn_record)

    kw = json_pack("{s:s}", "COMMAND", "delete-yuno id=gate");
    jn_record = audit_record_build("command-yuno id=x command=list-yunos", kw, DATE, command_table);
    check(!only_command_date_user(jn_record),
        "(i) command-yuno command=list-yunos with a kw key COMMAND: the full record");
    JSON_DECREF(jn_record)
    JSON_DECREF(kw)

    kw = json_pack("{s:s}", "COMMAND", "write-attr attribute=password value=S3CR3TVALUE");
    check_no_secret("command-yuno id=x command=list-yunos", kw, "S3CR3TVALUE",
        "(i) a kw key COMMAND (full record now): its write-attr secret is redacted");
    JSON_DECREF(kw)

    /*
     *  The console of a write-tty: the handler reads "name", not "NAME"
     */
    json_t *jn_bursts = json_object();
    json_t *jn_records = json_array();
    kw = json_pack("{s:s, s:s, s:s}", "name", "console-1", "content64", "cg==", "__username__", "mallory");
    audit_tty_command(jn_bursts, "write-tty NAME=decoy", kw, DATE, 3600, command_table, jn_records);
    JSON_DECREF(kw)
    const char *console = kw_get_str(0, json_array_get(jn_records, 0), "console", "", 0);
    check(json_array_size(jn_records) == 1 && strcmp(console, "console-1") == 0,
        "(i) write-tty NAME=decoy, kw.name=console-1: recorded on console-1, where the keystroke goes");
    if(strcmp(console, "console-1") != 0) {
        printf("     console recorded: '%s'\n", console);
    }
    audit_tty_close_bursts(jn_bursts, jn_records);
    JSON_DECREF(jn_records)
    JSON_DECREF(jn_bursts)
}

/***************************************************************************
 *  (j) bad data from a peer: warnings, never an ERROR on the audit path
 ***************************************************************************/
PRIVATE void test_peer_bad_data(void)
{
    int errors = s_errors;
    json_t *kw = json_pack("{s:s, s:{s:[{s:s, s:i, s:[]}]}}", "id", "x",
        "__md_iev__", "ievent_gate_stack",
            "src_role", "controlcenter", "user", 5, "host"
    );
    json_t *jn_record = audit_record_build("run-yuno", kw, DATE, command_table);
    check(jn_record && s_errors == errors, "(j) a hop with fields that are not strings: no error");
    JSON_DECREF(jn_record)
    JSON_DECREF(kw)

    kw = json_pack("{s:s, s:{s:s}}", "id", "x", "__md_iev__", "ievent_gate_stack", "not a list");
    jn_record = audit_record_build("run-yuno", kw, DATE, command_table);
    check(jn_record && s_errors == errors, "(j) an ievent_gate_stack that is not a list: no error");
    JSON_DECREF(jn_record)
    JSON_DECREF(kw)

    jn_record = audit_record_build("install-binary id=x content64=AB==", NULL, DATE, command_table);
    check(jn_record && s_errors == errors && record_holds(jn_record, "not base64"),
        "(j) content64=AB== (bad base64): no error, said as not base64");
    JSON_DECREF(jn_record)
}

/***************************************************************************
 *  (k) a console keystroke: nothing of what is typed, not even a hash
 ***************************************************************************/
PRIVATE void test_tty_keystroke_in_a_wrapper(void)
{
    json_t *kw = json_pack("{s:s, s:s, s:s}", "command", "write-tty", "name", "console-1", "content64", "cg==");
    json_t *jn_record = audit_record_build("command-agent", kw, DATE, command_table);
    check(jn_record && !record_holds(jn_record, "sha256") && !record_holds(jn_record, "cg==") &&
        record_holds(jn_record, "<1 bytes>"),
        "(k) command-agent command=write-tty: the size of the keystroke only");
    JSON_DECREF(jn_record)
    JSON_DECREF(kw)
}

/***************************************************************************
 *  (l) console writes: one record per burst, nothing of what is typed
 ***************************************************************************/
PRIVATE json_t *keystroke_kw(const char *user, const char *console, const char *key)
{
    gbuffer_t *gbuf = gbuffer_binary_to_base64(key, strlen(key));
    json_t *kw = json_pack("{s:s, s:s, s:s, s:s, s:s, s:o}",
        "agent_id", "node1",
        "cmd2agent", "write-tty",
        "name", console,
        "content64", (const char *)gbuffer_cur_rd_pointer(gbuf),
        "__username__", user,
        "__md_iev__", md_iev_via_controlcenter("write-tty")
    );
    GBUFFER_DECREF(gbuf)
    return kw;
}

PRIVATE BOOL type_keys(json_t *jn_bursts, const char *user, const char *console,
    const char *keys, unsigned burst_seconds, json_t *jn_records)
{
    BOOL all_tty = TRUE;
    for(size_t i=0; keys[i]; i++) {
        char key[2] = {keys[i], 0};
        json_t *kw = keystroke_kw(user, console, key);
        if(!audit_tty_command(jn_bursts, "write-tty", kw, DATE, burst_seconds, command_table, jn_records)) {
            all_tty = FALSE;
        }
        JSON_DECREF(kw)
    }
    return all_tty;
}

PRIVATE json_int_t sum_of(json_t *jn_records, const char *field)
{
    json_int_t sum = 0;
    size_t idx;
    json_t *jn_record;
    json_array_foreach(jn_records, idx, jn_record) {
        sum += json_integer_value(json_object_get(jn_record, field));
    }
    return sum;
}

PRIVATE void test_tty_bursts(void)
{
    const char *typed = "rm -rf /x\r";
    json_t *jn_bursts = json_object();
    json_t *jn_records = json_array();

    /*
     *  A burst: its first write at once, the rest when the burst ends
     */
    BOOL all_tty = type_keys(jn_bursts, "operator@example.com", "console-1", typed, 3600, jn_records);
    check(all_tty, "(l) write-tty is taken by audit_tty_command()");
    json_t *jn_first = json_array_get(jn_records, 0);
    check(json_array_size(jn_records) == 1 &&
        strcmp(kw_get_str(0, jn_first, "command", "", 0), "write-tty") == 0 &&
        strcmp(kw_get_str(0, jn_first, "user", "", 0), "operator@example.com") == 0 &&
        strcmp(kw_get_str(0, jn_first, "console", "", 0), "console-1") == 0 &&
        strcmp(kw_get_str(0, jn_first, "date", "", 0), DATE) == 0 &&
        kw_get_int(0, jn_first, "writes", 0, 0) == 1 &&
        kw_get_int(0, jn_first, "bytes", 0, 0) == 1 &&
        json_object_get(jn_first, "source"),
        "(l) the first write of a burst is recorded at once: who, when, which console, bytes"
    );

    json_t *kw = json_pack("{s:s}", "__username__", "operator@example.com");
    BOOL taken = audit_tty_command(jn_bursts, "list-yunos", kw, DATE, 3600, command_table, jn_records);
    check(!taken && json_array_size(jn_records) == 1,
        "(l) another command: not taken, the burst goes on");
    taken = audit_tty_command(jn_bursts, "close-console name=console-1", kw, DATE, 3600, command_table, jn_records);
    JSON_DECREF(kw)
    json_t *jn_tail = json_array_get(jn_records, 1);
    check(!taken && json_array_size(jn_records) == 2 &&
        kw_get_int(0, jn_tail, "writes", 0, 0) == (json_int_t)strlen(typed) - 1 &&
        kw_get_int(0, jn_tail, "bytes", 0, 0) == (json_int_t)strlen(typed) - 1 &&
        json_object_get(jn_tail, "until") &&
        json_object_size(jn_bursts) == 0,
        "(l) close-console ends the burst: one record for the other writes"
    );
    check(sum_of(jn_records, "writes") == (json_int_t)strlen(typed) &&
        sum_of(jn_records, "bytes") == (json_int_t)strlen(typed),
        "(l) the records of a burst count every write and byte once"
    );

    /*
     *  Nothing of what was typed, not even a hash
     */
    BOOL clean = TRUE;
    size_t idx;
    json_t *jn_record;
    json_array_foreach(jn_records, idx, jn_record) {
        if(record_holds(jn_record, "sha256") || record_holds(jn_record, "content64") ||
                record_holds(jn_record, "cm0") || record_holds(jn_record, "rm -rf")) {
            clean = FALSE;
        }
    }
    check(clean, "(l) no content64, no hash, nothing of what was typed");
    json_array_clear(jn_records);

    /*
     *  Another user into the same console: another burst
     */
    type_keys(jn_bursts, "operator@example.com", "console-1", "ab", 3600, jn_records);
    type_keys(jn_bursts, "intruder@example.com", "console-1", "cd", 3600, jn_records);
    check(json_array_size(jn_records) == 3 &&
        strcmp(kw_get_str(0, json_array_get(jn_records, 2), "user", "", 0), "intruder@example.com") == 0,
        "(l) another user writes into the console: recorded at once, the burst before is closed"
    );
    audit_tty_close_bursts(jn_bursts, jn_records);
    check(json_array_size(jn_records) == 4 && json_object_size(jn_bursts) == 0,
        "(l) audit_tty_close_bursts() (the agent stops) ends every burst");
    json_array_clear(jn_records);

    /*
     *  The interval: a burst ends when its time has passed
     */
    type_keys(jn_bursts, "operator@example.com", "console-2", "abc", 0, jn_records);
    check(json_array_size(jn_records) >= 2,
        "(l) a burst of 0 seconds ends at the next command");
    json_array_clear(jn_records);
    audit_tty_close_bursts(jn_bursts, jn_records);
    json_array_clear(jn_records);

    /*
     *  What it saves: a typed session of 1000 keystrokes
     */
    char session[1001];
    for(int i=0; i<1000; i++) {
        session[i] = (char)('a' + (i % 26));
    }
    session[1000] = 0;
    size_t old_size = 0;
    for(int i=0; i<1000; i++) {
        char key[2] = {session[i], 0};
        kw = keystroke_kw("operator@example.com", "console-3", key);
        old_size += size_of_old_record("write-tty", kw);
        JSON_DECREF(kw)
    }
    type_keys(jn_bursts, "operator@example.com", "console-3", session, 3600, jn_records);
    audit_tty_close_bursts(jn_bursts, jn_records);
    size_t new_size = 0;
    json_array_foreach(jn_records, idx, jn_record) {
        new_size += size_of_record(jn_record);
    }
    printf("     1000 keystrokes in one burst: %zu bytes up to 7.25.4, %zu bytes now (%zu records)\n",
        old_size, new_size, json_array_size(jn_records));

    JSON_DECREF(jn_records)
    JSON_DECREF(jn_bursts)
}

/***************************************************************************
 *  (m) A text made to be hard to scan: time linear in its size, no crash.
 *
 *  A scan that goes one level of recursion deeper for each '=' in a run
 *  without blanks takes 1.7 s for "list-yunos x" + 100 000 '=', and
 *  crashes the agent with 150 000 (the audit runs before the parser and
 *  the authz, on any command of any peer).
 ***************************************************************************/
PRIVATE double seconds_to_build(const char *text, json_t *kw)
{
    uint64_t t0 = time_in_milliseconds_monotonic();
    json_t *jn_record = audit_record_build(text, kw, DATE, command_table);
    uint64_t t1 = time_in_milliseconds_monotonic();
    JSON_DECREF(jn_record)
    return (double)(t1 - t0)/1000.0;
}

/*
 *  "<head>" + `unit` repeated to `size` bytes
 */
PRIVATE char *repeated_text(const char *head, const char *unit, size_t size)
{
    size_t head_len = strlen(head);
    size_t unit_len = strlen(unit);
    char *s = gbmem_malloc(size + 1);
    if(!s) {
        return NULL;
    }
    memcpy(s, head, head_len);
    size_t n = head_len;
    while(n + unit_len <= size) {
        memcpy(s + n, unit, unit_len);
        n += unit_len;
    }
    s[n] = 0;
    return s;
}

PRIVATE void test_hard_texts(void)
{
    struct {
        const char *head;
        const char *unit;
    } shapes[] = {
        {"list-yunos x",                    "="},           // the shape of the crash
        {"run-yuno ",                       "a="},
        {"run-yuno x=",                     "'a="},
        {"run-yuno x=",                     "\"a="},
        {"run-yuno x='",                    "\"k\":"},
        {"run-yuno x='{",                   "\\\":"},
        {"run-yuno ",                       "attribute="},
        {"run-yuno ",                       "'password'="},
        {"run-yuno ",                       "eyJ"},
        {"run-yuno ",                       "Bearer "},
        {"run-yuno ",                       "\"a\" :"},
        {"run-yuno content='{\"password\":", "["},
        {0, 0}
    };
    size_t small = 100*1000;
    size_t big = 1000*1000;

    for(int i=0; shapes[i].head; i++) {
        char *s_small = repeated_text(shapes[i].head, shapes[i].unit, small);
        char *s_big = repeated_text(shapes[i].head, shapes[i].unit, big);
        double t_small = seconds_to_build(s_small, NULL);
        double t_big = seconds_to_build(s_big, NULL);

        /*
         *  The same text as a kw string of a write, too
         */
        json_t *kw = json_pack("{s:s}", "data", s_big);
        double t_kw = seconds_to_build("run-yuno", kw);
        JSON_DECREF(kw)

        char name[160];
        snprintf(name, sizeof(name), "(m) \"%s\" + \"%s\" x N: 1 MB in %.3f s (100 KB %.3f s, kw %.3f s)",
            shapes[i].head, shapes[i].unit, t_big, t_small, t_kw);
        check(t_big < 1.0 && t_kw < 1.0 && t_big <= 30*t_small + 0.05, name);
        GBMEM_FREE(s_small);
        GBMEM_FREE(s_big);
    }

    /*
     *  The size of the crash, ten times
     */
    char *s = repeated_text("list-yunos x", "=", 1500*1000);
    double t = seconds_to_build(s, NULL);
    char name[128];
    snprintf(name, sizeof(name), "(m) \"list-yunos x\" + 1 500 000 '=': no crash, %.3f s", t);
    check(t < 2.0, name);
    GBMEM_FREE(s);
}

/***************************************************************************
 *  (n) Random texts of the bytes that drive the scan: no crash, nothing
 *  left in memory, time linear, and a secret with a clear key never
 *  survives
 ***************************************************************************/
PRIVATE uint32_t s_rand = 0x2545F491;

PRIVATE uint32_t next_rand(void)
{
    s_rand ^= s_rand << 13;
    s_rand ^= s_rand >> 17;
    s_rand ^= s_rand << 5;
    return s_rand;
}

PRIVATE char *random_text(size_t size)
{
    static const char *pieces[] = {
        "=", "'", "\"", " ", ":", "\\", "{", "}", "[", "]", ",", ".", "\t",
        "a", "x", "password", "content64", "attribute", "value", "Bearer ", "eyJ",
        "command=", "write-tty", "QQ==", "__reset__", "api_key", "\\u0077",
        0
    };
    int n_pieces = 0;
    while(pieces[n_pieces]) {
        n_pieces++;
    }
    char *s = gbmem_malloc(size + 1);
    if(!s) {
        return NULL;
    }
    size_t n = 0;
    while(n < size) {
        const char *piece = pieces[next_rand() % (uint32_t)n_pieces];
        size_t len = strlen(piece);
        if(n + len > size) {
            break;
        }
        memcpy(s + n, piece, len);
        n += len;
    }
    s[n] = 0;
    return s;
}

PRIVATE void test_random_texts(void)
{
    int errors = s_errors;
    BOOL all_built = TRUE;
    BOOL no_secret = TRUE;
    uint64_t t0 = time_in_milliseconds_monotonic();
    for(int i=0; i<3000; i++) {
        char *s = random_text(1 + next_rand() % 2000);

        /*
         *  A secret with a clear key, somewhere in the text
         */
        gbuffer_t *gbuf = gbuffer_create(4096, 4096);
        gbuffer_printf(gbuf, "run-yuno %s password=S3CR3TVALUE %s", s, s);
        char *text = gbuffer_cur_rd_pointer(gbuf);

        json_t *kw = json_pack("{s:s, s:s}", "data", s, "token", "S3CR3TVALUE");
        json_t *jn_record = audit_record_build(text, kw, DATE, command_table);
        if(!jn_record) {
            all_built = FALSE;
        } else if(record_holds(jn_record, "S3CR3TVALUE")) {
            /*
             *  The random text may open a quote that never closes, and
             *  then password= is inside a value: it is still a key there
             */
            no_secret = FALSE;
            if(no_secret == FALSE) {
                char *r = record_text(jn_record);
                printf("     secret written: %.300s\n", r);
                GBMEM_FREE(r);
            }
        }
        JSON_DECREF(jn_record)
        JSON_DECREF(kw)

        json_t *jn_bursts = json_object();
        json_t *jn_records = json_array();
        audit_tty_command(jn_bursts, s, NULL, DATE, 60, command_table, jn_records);
        audit_tty_close_bursts(jn_bursts, jn_records);
        JSON_DECREF(jn_records)
        JSON_DECREF(jn_bursts)

        GBUFFER_DECREF(gbuf)
        GBMEM_FREE(s);
    }
    uint64_t t1 = time_in_milliseconds_monotonic();
    char name[128];
    snprintf(name, sizeof(name), "(n) 3000 random texts: every record built (%.2f s)", (double)(t1-t0)/1000.0);
    check(all_built && s_errors == errors, name);
    check(no_secret, "(n) 3000 random texts: password=<secret> never written");

    /*
     *  Linear: 1 MB against 100 KB of random text
     */
    char *s_small = random_text(100*1000);
    char *s_big = random_text(1000*1000);
    double t_small = seconds_to_build(s_small, NULL);
    double t_big = seconds_to_build(s_big, NULL);
    snprintf(name, sizeof(name), "(n) random text: 1 MB in %.3f s, 100 KB in %.3f s", t_big, t_small);
    check(t_big < 1.0 && t_big <= 30*t_small + 0.05, name);
    GBMEM_FREE(s_small);
    GBMEM_FREE(s_big);
}

/***************************************************************************
 *  (o) The work of one record has a cap: a text beyond it is not scanned
 *  and not written, only its first word, size and sha256
 ***************************************************************************/
PRIVATE void test_scan_budget(void)
{
    size_t size = 130*1024*1024;
    char *s = repeated_text("set-user-pwd password=S3CR3TVALUE ", "x", size);
    char hex[SHA256_HEX_LEN + 1];
    sha256_hex(s, strlen(s), hex, sizeof(hex));

    uint64_t t0 = time_in_milliseconds_monotonic();
    json_t *jn_record = audit_record_build(s, NULL, DATE, command_table);
    uint64_t t1 = time_in_milliseconds_monotonic();
    char expected[256];
    snprintf(expected, sizeof(expected), "set-user-pwd <%zu bytes, not scanned, sha256:%s>", strlen(s), hex);
    char name[160];
    snprintf(name, sizeof(name), "(o) a text of 130 MB: its word, size and sha256 only (%" PRIu64 " ms)", t1 - t0);
    check(jn_record && strcmp(kw_get_str(0, jn_record, "command", "", 0), expected) == 0, name);
    check(jn_record && !record_holds(jn_record, "S3CR3TVALUE"), "(o) a text of 130 MB: nothing of it written");
    JSON_DECREF(jn_record)

    json_t *kw = json_pack("{s:s}", "data", s);
    jn_record = audit_record_build("run-yuno", kw, DATE, command_table);
    check(jn_record && record_holds(jn_record, "not scanned") && !record_holds(jn_record, "S3CR3TVALUE"),
        "(o) a kw string of 130 MB: its size and sha256 only");
    JSON_DECREF(jn_record)
    JSON_DECREF(kw)
    GBMEM_FREE(s);
}

/***************************************************************************
 *  (p) The command word as the parser takes it: any case, quotes, aliases
 ***************************************************************************/
PRIVATE BOOL tty_taken(const char *text, json_t *kw)
{
    json_t *jn_bursts = json_object();
    json_t *jn_records = json_array();
    BOOL taken = audit_tty_command(jn_bursts, text, kw, DATE, 60, command_table, jn_records);
    JSON_DECREF(jn_records)
    JSON_DECREF(jn_bursts)
    return taken;
}

PRIVATE void test_command_word(void)
{
    /*
     *  Every name and alias of the table in several cases and quotes:
     *  write-tty for the audit exactly when the parser says write-tty
     */
    const char *words[] = {
        "write-tty", "WRITE-TTY", "Write-Tty", "EV_WRITE_TTY", "ev_write_tty", "Ev_Write_Tty",
        "'write-tty'", "\"Write-Tty\"", "'EV_WRITE_TTY'", "'write-tty", "write-tty'",
        "write_tty", "writetty", "close-console", "list-yunos", "1", "h", "?", "help",
        "command-agent", "", " ", "\twrite-tty", "  WRITE-TTY", 0
    };
    BOOL same = TRUE;
    for(int i=0; words[i]; i++) {
        char text[128];
        snprintf(text, sizeof(text), "%s name=c content64=QQ==", words[i]);
        const sdata_desc_t *cmd_desc = command_get_cmd_desc(command_table, text);
        BOOL parser_tty = (cmd_desc && strcmp(cmd_desc->name, "write-tty") == 0)? TRUE: FALSE;
        BOOL audit_tty = tty_taken(text, NULL);
        if(parser_tty != audit_tty) {
            same = FALSE;
            printf("     [%s]: the parser says %s, the audit says %s\n", text,
                parser_tty? "write-tty": "no", audit_tty? "write-tty": "no");
        }
    }
    check(same, "(p) write-tty for the audit exactly when the parser runs write-tty");

    /*
     *  The forms a hash could hide in: no hash of the keystroke anywhere
     */
    const char *hA = "559aead08264d5795d3909718cdd05abd49572e84fe55590eef31a88a08fdffd";   // sha256 of "A"
    const char *forms[] = {
        "EV_WRITE_TTY name=c content64=QQ==",
        "WRITE-TTY name=c content64=QQ==",
        "'write-tty' name=c content64=QQ==",
        "\"Write-Tty\" name=c content64=QQ==",
        "command-agent command='WRITE-TTY name=c content64=QQ=='",
        "command-agent command='EV_WRITE_TTY name=c content64=QQ=='",
        "COMMAND-AGENT command='write-tty name=c content64=QQ=='",
        "command-agent COMMAND='write-tty name=c content64=QQ=='",
        0
    };
    for(int i=0; forms[i]; i++) {
        json_t *jn_bursts = json_object();
        json_t *jn_records = json_array();
        if(!audit_tty_command(jn_bursts, forms[i], NULL, DATE, 60, command_table, jn_records)) {
            json_t *jn_record = audit_record_build(forms[i], NULL, DATE, command_table);
            if(jn_record) {
                json_array_append_new(jn_records, jn_record);
            }
        }
        audit_tty_close_bursts(jn_bursts, jn_records);
        char *s = json2uglystr(jn_records);
        char name[160];
        snprintf(name, sizeof(name), "(p) %s: no hash of the keystroke", forms[i]);
        check(s && !strstr(s, hA) && !strstr(s, "QQ=="), name);
        GBMEM_FREE(s);
        JSON_DECREF(jn_records)
        JSON_DECREF(jn_bursts)
    }

    json_t *kw = json_pack("{s:s, s:s}", "name", "c", "content64", "QQ==");
    check(tty_taken("Write-Tty", kw) && tty_taken("EV_WRITE_TTY", kw), "(p) Write-Tty, EV_WRITE_TTY with a kw: write-tty");
    JSON_DECREF(kw)

    /*
     *  CLOSE-CONSOLE ends the bursts too
     */
    json_t *jn_bursts = json_object();
    json_t *jn_records = json_array();
    kw = keystroke_kw("operator@example.com", "console-1", "a");
    audit_tty_command(jn_bursts, "write-tty", kw, DATE, 3600, command_table, jn_records);
    audit_tty_command(jn_bursts, "write-tty", kw, DATE, 3600, command_table, jn_records);
    JSON_DECREF(kw)
    kw = json_pack("{s:s}", "__username__", "operator@example.com");
    audit_tty_command(jn_bursts, "CLOSE-CONSOLE name=console-1", kw, DATE, 3600, command_table, jn_records);
    JSON_DECREF(kw)
    check(json_object_size(jn_bursts) == 0 && json_array_size(jn_records) == 2,
        "(p) CLOSE-CONSOLE ends the burst");
    JSON_DECREF(jn_records)
    JSON_DECREF(jn_bursts)

    /*
     *  audit_command_records(), what the agent calls: one lookup, the
     *  records of either kind
     */
    jn_bursts = json_object();
    jn_records = json_array();
    kw = keystroke_kw("operator@example.com", "console-9", "a");
    int ret1 = audit_command_records(jn_bursts, "EV_WRITE_TTY", kw, DATE, 3600, command_table, jn_records);
    int ret2 = audit_command_records(jn_bursts, "Write-Tty", kw, DATE, 3600, command_table, jn_records);
    JSON_DECREF(kw)
    int ret3 = audit_command_records(jn_bursts, "1", NULL, DATE, 3600, command_table, jn_records);
    check(ret1 == 0 && ret2 == 0 && ret3 == 0 && json_array_size(jn_records) == 2 &&
        kw_get_int(0, json_array_get(jn_records, 0), "writes", 0, 0) == 1 &&
        only_command_date_user(json_array_get(jn_records, 1)),
        "(p) audit_command_records(): a keystroke (first of its burst), then list-yunos");
    audit_tty_close_bursts(jn_bursts, jn_records);
    check(json_array_size(jn_records) == 3, "(p) audit_command_records(): the burst counted the second write");
    JSON_DECREF(jn_records)
    JSON_DECREF(jn_bursts)

    /*
     *  An alias of a read-only command is read-only; case of a write-attr
     */
    json_t *jn_record = audit_record_build("1", NULL, DATE, command_table);
    check(only_command_date_user(jn_record), "(p) \"1\" (list-yunos): command, date and user only");
    JSON_DECREF(jn_record)

    check_no_secret("write-attr ATTRIBUTE=password VALUE=S3CR3TVALUE", NULL, "S3CR3TVALUE",
        "(p) ATTRIBUTE=password VALUE=<secret>");
    check_no_secret("command-yuno id=x command=write-attr Attribute=api_key Value=S3CR3TVALUE", NULL,
        "S3CR3TVALUE", "(p) Attribute=api_key Value=<secret>");
}

/***************************************************************************
 *  (q) More secret names (the attributes of the SDK and of the projects),
 *  and json keys written with escapes
 ***************************************************************************/
PRIVATE void test_more_secrets(void)
{
    const char *secret_keys[] = {
        "api_key", "apikey", "x-api-key", "API_KEY", "esios_api_key", "api.key",
        "http_cookie", "cookie", "__session_id__", "session_key", "auth_data",
        "passphrase", "credentials", "authorization", "visitor_salt", "assets_sign_secret",
        0
    };
    for(int i=0; secret_keys[i]; i++) {
        char name[128];
        snprintf(name, sizeof(name), "(q) a kw key named %s", secret_keys[i]);
        json_t *kw = json_pack("{s:s}", secret_keys[i], "S3CR3TVALUE");
        check_no_secret("set-config", kw, "S3CR3TVALUE", name);
        JSON_DECREF(kw)

        char command[256];
        snprintf(command, sizeof(command), "set-config %s=S3CR3TVALUE x=1", secret_keys[i]);
        snprintf(name, sizeof(name), "(q) %s= in the command text", secret_keys[i]);
        check_no_secret(command, NULL, "S3CR3TVALUE", name);
    }

    /*
     *  The runbook of a gate with an api_key
     */
    check_no_secret("command-yuno id=5006 command=write-attr attribute=api_key value=S3CR3TVALUE", NULL,
        "S3CR3TVALUE", "(q) command-yuno write-attr attribute=api_key value=<token>");
    json_t *kw = json_pack("{s:s, s:{s:s, s:s}}", "command", "write-attr",
        "kw", "attribute", "token", "value", "S3CR3TVALUE");
    check_no_secret("command-yuno id=x", kw, "S3CR3TVALUE", "(q) {attribute, value} in a nested kw object");
    JSON_DECREF(kw)

    /*
     *  Not secrets: they stay
     */
    kw = json_pack("{s:s, s:s, s:s, s:s, s:s}",
        "ssl_certificate_key", "/yuneta/store/certs/private/key.pem",
        "cert_pem", "-----BEGIN CERTIFICATE-----",
        "pkey", "id",
        "in_session", "yes",
        "authz", "create-node"
    );
    json_t *jn_record = audit_record_build("set-config", kw, DATE, command_table);
    check(!record_holds(jn_record, "<redacted>") && record_holds(jn_record, "key.pem"),
        "(q) key paths, certificates, pkey, in_session, authz: not secrets");
    JSON_DECREF(jn_record)
    JSON_DECREF(kw)

    /*
     *  Escapes in the name of a json key ("pass" "w" "ord")
     */
    check_no_secret(
        "command-yuno id=x service=s command=update-node topic_name=t record='{\"pass\\" "u0077ord\":\"S3CR3TVALUE\"}'",
        NULL, "S3CR3TVALUE", "(q) a json key with a \\u escape, in the text"
    );
    kw = json_pack("{s:s}", "record", "{\"\\" "u0070assword\":\"S3CR3TVALUE\"}");
    check_no_secret("update-node", kw, "S3CR3TVALUE", "(q) a json key with a \\u escape, in a kw string");
    JSON_DECREF(kw)
    kw = json_pack("{s:s}", "record", "{\"a\\\"b\":1, \"to\\" "u006ben\":\"S3CR3TVALUE\"}");
    check_no_secret("update-node", kw, "S3CR3TVALUE", "(q) an escaped quote before, a \\u escape in the key");
    JSON_DECREF(kw)

    /*
     *  A token by its shape
     */
    check_no_secret("x headers='Authorization: Bearer S3CR3TVALUE'", NULL, "S3CR3TVALUE",
        "(q) Bearer <token> after a plain key");
    kw = json_pack("{s:s}", "data", "Authorization: Basic dXNlcjpwYXNz");    // user:pass
    check_no_secret("update-node", kw, "dXNlcjpwYXNz", "(q) Basic <base64 of user:password> in a text");
    JSON_DECREF(kw)
    kw = json_pack("{s:s}", "note", "Basic setup, basic QUJD and basic abc");  // QUJD: "ABC", no ':'
    jn_record = audit_record_build("update-node", kw, DATE, command_table);
    check(jn_record && !record_holds(jn_record, "<redacted>") && record_holds(jn_record, "basic QUJD"),
        "(q) the word basic, and base64 that is no user:password: not secrets");
    JSON_DECREF(jn_record)
    JSON_DECREF(kw)
    kw = json_pack("{s:s}", "note", "use eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiJTM0NSM1QifQ.S3CR3TVALUESIG now");
    check_no_secret("run-yuno", kw, "S3CR3TVALUE", "(q) a JWT in a string of a plain key");
    JSON_DECREF(kw)
}

/***************************************************************************
 *  (r) A json given as text INSIDE a json given as text: its quotes are
 *  escaped (\"password\":\"x\"), once or more, and a secret there was
 *  written in clear. A quoted run with a backslash is also scanned with
 *  its escapes decoded, one level at a time.
 ***************************************************************************/
/*
 *  `text` as a json string literal, with its quotes
 */
PRIVATE char *json_quoted(const char *text)
{
    json_t *jn = json_string(text);
    char *s = jn? json_dumps(jn, JSON_ENCODE_ANY): NULL;
    JSON_DECREF(jn)
    return s;
}

/*
 *  {"a": <quoted inner>}, `levels` times around `inner`
 */
PRIVATE char *nested_json_text(const char *inner, int levels)
{
    char *s = gbmem_strdup(inner);
    for(int i=0; s && i<levels; i++) {
        char *q = json_quoted(s);
        gbmem_free(s);
        s = NULL;
        if(q) {
            size_t n = strlen(q) + 16;
            s = gbmem_malloc(n);
            if(s) {
                snprintf(s, n, "{\"a\":%s}", q);
            }
            gbmem_free(q);
        }
    }
    return s;
}

PRIVATE void test_json_text_in_json_text(void)
{
    /*
     *  The nested shapes, and more levels
     */
    check_no_secret(
        "update-node topic_name=x content='{\"cfg\":\"{\\\"password\\\":\\\"P1LEAK\\\"}\"}'",
        NULL, "P1LEAK", "(r) json text in json text, in the command text");
    check_no_secret(
        "update-node topic_name=x content='{\"a\":\"{\\\"b\\\":\\\"{\\\\\\\"password\\\\\\\":\\\\\\\"P1DEEP\\\\\\\"}\\\"}\"}'",
        NULL, "P1DEEP", "(r) json text in json text in json text, in the command text");

    json_t *kw = json_pack("{s:s, s:s}", "username", "u",
        "cfg", "{\"a\":\"{\\\"token\\\":\\\"P4LEAK\\\"}\"}");
    check_no_secret("create-user", kw, "P4LEAK", "(r) json text in json text, in a kw string");
    JSON_DECREF(kw)

    char *deep = nested_json_text("{\"client_secret\":\"P4DEEP\",\"user\":\"bob\"}", 3);
    kw = json_pack("{s:s}", "cfg", deep? deep: "");
    json_t *jn_record = audit_record_build("update-node", kw, DATE, command_table);
    char *s = record_text(jn_record);
    BOOL ok = jn_record && !strstr(s, "P4DEEP") && strstr(s, "<redacted>") &&
        strstr(s, "bob") && !strstr(s, "not scanned");
    check(ok, "(r) three levels of json text in a kw string: redacted, the rest kept");
    if(!ok) {
        printf("     %s\n", s);
    }
    GBMEM_FREE(s);
    JSON_DECREF(jn_record)
    JSON_DECREF(kw)
    GBMEM_FREE(deep);

    /*
     *  The record of a redacted json text is still the json text: the kw
     *  string decodes to a json whose "cfg" is a json text with the secret
     *  redacted and the rest as it was
     */
    kw = json_pack("{s:s}", "cfg", "{\"a\":\"{\\\"password\\\":\\\"P4LEAK\\\",\\\"n\\\":1}\",\"b\":2}");
    jn_record = audit_record_build("update-node", kw, DATE, command_table);
    json_t *jn_cfg = json_loads(kw_get_str(0, jn_record, "kw`cfg", "", 0), 0, NULL);
    json_t *jn_a = jn_cfg? json_loads(kw_get_str(0, jn_cfg, "a", "", 0), 0, NULL): NULL;
    check(jn_a && strcmp(kw_get_str(0, jn_a, "password", "", 0), "<redacted>") == 0 &&
        kw_get_int(0, jn_a, "n", 0, 0) == 1 && kw_get_int(0, jn_cfg, "b", 0, 0) == 2,
        "(r) the redacted json text is still the json text");
    JSON_DECREF(jn_a)
    JSON_DECREF(jn_cfg)
    JSON_DECREF(jn_record)
    JSON_DECREF(kw)

    /*
     *  The example of DEBUGGING.md 5.5, as it is written there
     */
    jn_record = audit_record_build(
        "update-node topic_name=x content='{\"cfg\":\"{\\\"password\\\":\\\"hunter2\\\",\\\"n\\\":1}\"}'",
        NULL, DATE, command_table);
    check(jn_record && strcmp(kw_get_str(0, jn_record, "command", "", 0),
        "update-node topic_name=x content='{\"cfg\":\"{\\\"password\\\":\\\"<redacted>\\\",\\\"n\\\":1}\"}'") == 0,
        "(r) the example of DEBUGGING.md: the run written back with its escapes");
    JSON_DECREF(jn_record)

    /*
     *  An array element, quotes written as \u0022, a name=value escaped
     */
    kw = json_pack("{s:s}", "list", "[\"{\\\"password\\\":\\\"PARRAY\\\"}\"]");
    check_no_secret("update-node", kw, "PARRAY", "(r) json text as an element of a list in a json text");
    JSON_DECREF(kw)
    kw = json_pack("{s:s}", "cfg", "{\"a\":\"{\\" "u0022password\\" "u0022:\\" "u0022PU0022\\" "u0022}\"}");
    check_no_secret("update-node", kw, "PU0022", "(r) json text with its quotes as \\u0022");
    JSON_DECREF(kw)
    kw = json_pack("{s:s}", "cfg", "{\"cmd\":\"set-user-pwd username=bob password=\\\"PQUOTED two\\\"\"}");
    check_no_secret("command-yuno id=x", kw, "PQUOTED", "(r) name=\\\"value\\\" in a json text");
    JSON_DECREF(kw)
    check_no_secret(
        "command-yuno id=x command=\"write-attr attribute=idp_password value=PWATTR\"",
        NULL, "PWATTR", "(r) control: write-attr of a secret attribute carried by command-yuno");

    /*
     *  Too many levels: not written (never what cannot be judged)
     */
    deep = nested_json_text("{\"password\":\"PTOODEEP\"}", 12);
    kw = json_pack("{s:s}", "cfg", deep? deep: "");
    jn_record = audit_record_build("update-node", kw, DATE, command_table);
    check(jn_record && !record_holds(jn_record, "PTOODEEP") && record_holds(jn_record, "not scanned"),
        "(r) 12 levels of json text: the deepest one is not scanned and not written");
    JSON_DECREF(jn_record)
    JSON_DECREF(kw)
    GBMEM_FREE(deep);

    /*
     *  Not secrets: a json text with escapes and no secret is written as
     *  it came
     */
    const char *plain = "{\"a\":\"{\\\"path\\\":\\\"C:\\\\\\\\dir\\\",\\\"n\\\":1}\"}";
    kw = json_pack("{s:s}", "cfg", plain);
    jn_record = audit_record_build("update-node", kw, DATE, command_table);
    check(jn_record && strcmp(kw_get_str(0, jn_record, "kw`cfg", "", 0), plain) == 0,
        "(r) a json text with escapes and no secret: written as it came");
    JSON_DECREF(jn_record)
    JSON_DECREF(kw)

    /*
     *  Hard shapes: linear, no crash
     */
    struct {
        const char *head;
        const char *unit;
    } shapes[] = {
        {"run-yuno x='{\"a\":\"",           "\\\\u005c"},       // one literal of \u005c
        {"run-yuno x='",                    "\"\\\"\""},        // "\""  "\""  ...
        {"run-yuno x='",                    "\"a\\\\\":\""},    // "a\\":"  ...
        {"run-yuno x='{\"a\":\"",           "{\\\"a\\\":\\\""},  // {\"a\":\" ... one level down each
        {"run-yuno x='",                    "\\\"a\\\":"},        // \"a\": ... keys read by their shape
        {"run-yuno x='",                    "\\\"password\\\":\\\""},  // \"password\":\" ... values of a level
        {"run-yuno ",                       "x=\"a password=\""},  // the quote of a region opens a value
        {"run-yuno ",                       "\\\" token=\""},    // \" token=" ... a value cut by a run
        {"run-yuno ",                       "\\\"password\\\":{"},  // an object of a level never closed
        {"run-yuno ",                       "password='a'\\''"},   // one shell word, pieces without end
        {"run-yuno ",                       "\" \\ password='a'\"b"},  // a word cut by runs, again and again
        {"run-yuno x='",                    "{\\\"secret key\\\":\\\"a b\\\","},  // escaped keys with a blank
        {"run-yuno x='",                    "{\\\"a b\\\":"},    // escaped keys, no value
        {"run-yuno ",                       "password=\"a\\\" "},  // \" inside "...", never closed
        {"run-yuno ",                       "eyJa.eyJb.c. "},      // JWTs at the end of a sentence
        {"run-yuno ",                       "eyJa...."},           // dots
        {"run-yuno ",                       "attribute=a\\u005fb\\\\u005fc "},  // names with escapes, decoded level by level
        {"run-yuno x=\"",                  "{\\\"attr\\\\u0069bute\\\":\\\"x\\\","},  // escaped keys with escapes, in a run
        {0, 0}
    };
    for(int i=0; shapes[i].head; i++) {
        char *s_small = repeated_text(shapes[i].head, shapes[i].unit, 100*1000);
        char *s_big = repeated_text(shapes[i].head, shapes[i].unit, 1000*1000);
        double t_small = seconds_to_build(s_small, NULL);
        double t_big = seconds_to_build(s_big, NULL);
        kw = json_pack("{s:s}", "data", s_big);
        double t_kw = seconds_to_build("run-yuno", kw);
        JSON_DECREF(kw)
        char name[200];
        snprintf(name, sizeof(name), "(r) \"%s\" + \"%s\" x N: 1 MB in %.3f s (100 KB %.3f s, kw %.3f s)",
            shapes[i].head, shapes[i].unit, t_big, t_small, t_kw);
        check(t_big < 1.0 && t_kw < 1.0 && t_big <= 30*t_small + 0.05, name);
        GBMEM_FREE(s_small);
        GBMEM_FREE(s_big);
    }
}

/***************************************************************************
 *  (s) A quote before a json text inside a json text: the quoted runs
 *  were paired by alternation, so ONE quote earlier (the closing quote of
 *  a double-quoted parameter, a stray quote in a value) shifted the pairs
 *  and the escaped json was never decoded: its secret was written in
 *  clear. And an escaped json that the parser's quotes cut
 *  (x="{\"password\":...}", '{\"password\":...}'): the audit sees the
 *  secret as text, it redacts it whatever the parser does with it.
 ***************************************************************************/
PRIVATE void check_text_kept(const char *command, json_t *kw, const char *name)
{
    json_t *jn_record = audit_record_build(command, kw, DATE, command_table);
    BOOL ok = jn_record && !record_holds(jn_record, "<redacted>");
    if(ok && !kw) {
        ok = strcmp(kw_get_str(0, jn_record, "command", "", 0), command) == 0;
    }
    check(ok, name);
    if(!ok) {
        char *s = record_text(jn_record);
        printf("     %s\n", s);
        GBMEM_FREE(s);
    }
    JSON_DECREF(jn_record)
}

PRIVATE void test_quote_before_json_text(void)
{
    check_no_secret(
        "update-node topic_name=x id=\"a b\" content='{\"cfg\":\"{\\\"password\\\":\\\"LEAK2\\\"}\"}'",
        NULL, "LEAK2", "(s) a double-quoted parameter before a json text in a json text");
    check_no_secret(
        "update-node topic_name=x note=5\" content='{\"cfg\":\"{\\\"password\\\":\\\"LEAK3\\\"}\"}'",
        NULL, "LEAK3", "(s) a stray quote in a value before a json text in a json text");

    json_t *kw = json_pack("{s:s}", "cfg", "x=\"{\\\"password\\\":\\\"LEAK4\\\"}\"");
    check_no_secret("update-node", kw, "LEAK4", "(s) kw string name=\"escaped json\"");
    JSON_DECREF(kw)
    check_no_secret(
        "update-node topic_name=x content=\"{\\\"password\\\":\\\"LEAK4T\\\"}\"",
        NULL, "LEAK4T", "(s) text name=\"escaped json\" (the parser's quote ends at the first \\\")");

    kw = json_pack("{s:s}", "note", "5\" pipe {\"cfg\":\"{\\\"password\\\":\\\"LEAK5\\\"}\"}");
    check_no_secret("update-node", kw, "LEAK5", "(s) kw string: a stray quote, then a json text in a json text");
    JSON_DECREF(kw)
    kw = json_pack("{s:s}", "cfg", "{\"a\":\"b\",\"cfg\":\"{\\\"password\\\":\\\"LEAK6\\\"}\"}");
    check_no_secret("update-node", kw, "LEAK6", "(s) kw json text: two members, the second a json text");
    JSON_DECREF(kw)

    check_no_secret(
        "update-node topic_name=x content='{\\\"password\\\":\\\"LEAKSQ\\\"}'",
        NULL, "LEAKSQ", "(s) escaped json keys in a single-quoted value (no quote of its own)");
    check_no_secret(
        "update-node x=\"a\" y=\"{\\\"token\\\":\\\"LEAKXY\\\"}\"",
        NULL, "LEAKXY", "(s) two double-quoted values, the second an escaped json");
    check_no_secret(
        "update-node a='{\"c\":\"{\\\"password\\\":\\\"R1\\\"}\"}' b='{\"c\":\"{\\\"token\\\":\\\"R2LEAK\\\"}\"}'",
        NULL, "R2LEAK", "(s) a json text in a json text after another one that was redacted");
    check_no_secret(
        "update-node a='{\"c\":\"{\\\"password\\\":\\\"R1\\\"}\" \"x\" \"{\\\"token\\\":\\\"R3LEAK\\\"}\"}'",
        NULL, "R3LEAK", "(s) a redacted run, a plain string, another run: every run looked at");
    check_no_secret(
        "set-user-pwd username=bob password=\\\"LEAKBS two\\\"",
        NULL, "two", "(s) password=\\\"two words\\\": the escaped quotes hold the value");
    check_no_secret(
        "update-node x=\"a password=\"LEAKRG b\"",
        NULL, "LEAKRG", "(s) the quote that closes the parser's value opens the secret's value");
    check_no_secret(
        "update-node x=\"\\\"password\\\":\\\"LEAKLV1\\\"\" y=2",
        NULL, "LEAKLV1", "(s) an escaped json member in a parser's value, cut at its first \\\"");
    check_no_secret(
        "update-node cfg='{\"a\":\"{\\\"b\\\":\\\"{\\\\\\\"password\\\\\\\":\\\\\\\"LEAKLV2\\\\\\\"}\\\"}\"}' n=\"x\"",
        NULL, "LEAKLV2", "(s) two levels down, a double-quoted parameter after it");
    check_no_secret(
        "update-node id=\"a b\" cfg='{\"a\":\"{\\\"b\\\":\\\"{\\\\\\\"password\\\\\\\":\\\\\\\"LEAKLV3\\\\\\\"}\\\"}\"}'",
        NULL, "LEAKLV3", "(s) two levels down, a double-quoted parameter before it");
    check_no_secret(
        "update-node id=\"a b\" content='{\"cfg\":\"{\\\"password\\\":{\\\"x\\\":\\\"LEAKOBJ\\\"}}\"}'",
        NULL, "LEAKOBJ", "(s) an object as the value of an escaped secret key");
    check_no_secret(
        "update-node x=\"{\\\"password\\\":12345678}\"",
        NULL, "12345678", "(s) a number as the value of an escaped secret key");

    /*
     *  Controls: the same shapes without a secret are written as they came
     */
    check_text_kept(
        "update-node topic_name=x id=\"a b\" content='{\"cfg\":\"{\\\"theme\\\":\\\"dark\\\"}\"}'", NULL,
        "(s) control: a double-quoted parameter before a json text in a json text, no secret");
    check_text_kept(
        "update-node topic_name=x note=5\" content='{\"cfg\":\"{\\\"theme\\\":\\\"dark\\\"}\"}'", NULL,
        "(s) control: a stray quote before a json text in a json text, no secret");
    check_text_kept(
        "update-node x=\"{\\\"theme\\\":\\\"dark\\\"}\" y='{\\\"n\\\":1}'", NULL,
        "(s) control: escaped json cut by the parser's quotes, no secret");
    kw = json_pack("{s:s}", "note", "5\" pipe {\"cfg\":\"{\\\"theme\\\":\\\"dark\\\"}\"}");
    check_text_kept("update-node", kw, "(s) control: kw string with a stray quote and a json text, no secret");
    JSON_DECREF(kw)

    json_t *jn_record = audit_record_build(
        "update-node topic_name=x id=\"a b\" content='{\"cfg\":\"{\\\"password\\\":\\\"LEAK2\\\",\\\"n\\\":1}\"}'",
        NULL, DATE, command_table);
    check(jn_record && strcmp(kw_get_str(0, jn_record, "command", "", 0),
        "update-node topic_name=x id=\"a b\" content='{\"cfg\":\"{\\\"password\\\":\\\"<redacted>\\\",\\\"n\\\":1}\"}'") == 0,
        "(s) the redacted run is written back with its escapes, the rest as it came");
    JSON_DECREF(jn_record)

    /*
     *  The examples of DEBUGGING.md 5.5, as they are written there
     */
    struct {
        const char *command;
        const char *record;
    } examples[] = {
        {"update-node x=\"{\\\"password\\\":\\\"hunter2\\\"}\"",
         "update-node x=\"{\\\"password\\\":\\\"<redacted>\\\"}\""},
        {"update-node x='{\\\"password\\\":\\\"hunter2\\\"}'",
         "update-node x='{\\\"password\\\":\\\"<redacted>\\\"}'"},
        {"set-user-pwd username=bob password=\\\"two words\\\" n=1",
         "set-user-pwd username=bob password=\\\"<redacted>\\\" n=1"},
        {0, 0}
    };
    for(int i=0; examples[i].command; i++) {
        jn_record = audit_record_build(examples[i].command, NULL, DATE, command_table);
        const char *got = kw_get_str(0, jn_record, "command", "", 0);
        BOOL ok = jn_record && strcmp(got, examples[i].record) == 0;
        char name[256];
        snprintf(name, sizeof(name), "(s) the example of DEBUGGING.md: %s", examples[i].command);
        check(ok, name);
        if(!ok) {
            printf("     %s\n", got);
        }
        JSON_DECREF(jn_record)
    }
}

/***************************************************************************
 *  (u) Keys with blanks, quotes inside a secret, a JWT before a '.':
 *  - an escaped json key read by its shape was only its last word, so a
 *    key with a blank or a slash ("secret key", "password/db") was not a
 *    secret there;
 *  - a quoted secret value ended at the first quote of its kind, escaped
 *    or not, and a json string inside a '...' value at the end of that
 *    value: a quote inside the secret left the rest of it in the record;
 *  - a JWT followed by '.' (the end of a sentence) was not one.
 ***************************************************************************/
PRIVATE void check_command_written(const char *command, const char *expected, const char *name)
{
    json_t *jn_record = audit_record_build(command, NULL, DATE, command_table);
    const char *written = kw_get_str(0, jn_record, "command", "", 0);
    BOOL ok = strcmp(written, expected) == 0;
    check(ok, name);
    if(!ok) {
        printf("     written:  %s\n     expected: %s\n", written, expected);
    }
    JSON_DECREF(jn_record)
}

PRIVATE void test_blank_keys_inner_quotes_jwt_dot(void)
{
    check_no_secret("x cfg='{\\\"secret key\\\":\\\"S3CRa\\\"}'", NULL, "S3CRa",
        "(u) '{\\\"secret key\\\":...}': an escaped key with a blank");
    check_no_secret("x cfg='{\\\"private key\\\":\\\"S3CRb\\\"}'", NULL, "S3CRb",
        "(u) '{\\\"private key\\\":...}': priv and key in two words");
    check_no_secret("x cfg='{\\\"password/db\\\":\\\"S3CRc\\\"}'", NULL, "S3CRc",
        "(u) '{\\\"password/db\\\":...}': an escaped key with a slash");
    check_no_secret("x cfg='{\\\"a\\\":\\\"b c\\\",\\\"secret key\\\":\\\"S3CRd\\\"}'", NULL, "S3CRd",
        "(u) an escaped key with a blank after another member");
    json_t *kw = json_pack("{s:s}", "c2", "'{\\\"private key\\\":\\\"S3CRe\\\"}'");
    check_no_secret("update-node", kw, "S3CRe", "(u) the same shape in a kw string");
    JSON_DECREF(kw)
    check_command_written("x cfg='{\\\"note\\\":\\\"a key\\\"}'",
        "x cfg='{\\\"note\\\":\\\"a key\\\"}'",
        "(u) an escaped key that is no secret, a value with a blank: kept");

    check_no_secret("set-user-pwd username=bob password=\"a\\\" S3CR1\"", NULL, "S3CR1",
        "(u) password=\"a\\\" S\": an escaped quote inside the value");
    check_command_written("set-user-pwd username=bob password=\"a\\\" S3CR1\" n=1",
        "set-user-pwd username=bob password=\"<redacted>\" n=1",
        "(u) password=\"a\\\" S\" n=1: the value up to its closing quote, n=1 kept");
    check_no_secret("set-user-pwd username=bob password='it'\\''s S3CR2' n=1", NULL, "S3CR2",
        "(u) password='it'\\''s S': the shell's quote inside a quoted value");
    check_command_written("set-user-pwd username=bob password='it'\\''s S3CR2' n=1",
        "set-user-pwd username=bob password='<redacted>' n=1",
        "(u) password='it'\\''s S' n=1: the whole shell word, n=1 kept");
    check_no_secret("x cfg='{\"password\":\"it's S3CR3\"}'", NULL, "S3CR3",
        "(u) '{\"password\":\"it's S\"}': a ' in a json string inside a '...' value");
    check_command_written("x cfg='{\"password\":\"it's S3CR3\"}' n=1",
        "x cfg='{\"password\":\"<redacted>\"}' n=1",
        "(u) '{\"password\":\"it's S\"}' n=1: the string up to its closing quote");

    check_no_secret("update-node x='{\"attribute\":\"api\\u005fkey\",\"value\":\"S3CRu1\"}'", NULL, "S3CRu1",
        "(u) write-attr json, the attribute name with a \\u escape");
    check_no_secret("update-node x='{\"attr\\u0069bute\":\"api_key\",\"value\":\"S3CRu2\"}'", NULL, "S3CRu2",
        "(u) write-attr json, the key `attribute` with a \\u escape");
    kw = json_pack("{s:s}", "x", "{\"attribute\":\"api_key\",\"value\":\"S3CRu3\"}");
    check_no_secret("update-node", kw, "S3CRu3", "(u) write-attr json in a kw string");
    JSON_DECREF(kw)
    kw = json_pack("{s:s}", "x", "{\"attribute\":\"api\\u005fkey\",\"value\":\"S3CRu4\"}");
    check_no_secret("update-node", kw, "S3CRu4", "(u) write-attr json in a kw string, the name with a \\u escape");
    JSON_DECREF(kw)
    check_no_secret("update-node x='{\"a\":\"{\\\"attribute\\\":\\\"api\\\\u005fkey\\\",\\\"value\\\":\\\"S3CRu5\\\"}\"}'",
        NULL, "S3CRu5", "(u) write-attr json one json text down, the name escaped twice");
    check_no_secret("update-node pass\\u0077ord=S3CRu6", NULL, "S3CRu6",
        "(u) a parameter key with a \\u escape");
    check_command_written("command-yuno id=x command=\"write-attr attribute=api\\u005fkey value=S3CRq1\" n=1",
        "command-yuno id=x command=\"write-attr attribute=api_key value=<redacted>\" n=1",
        "(u) a '\\' in a word with no blank of a \"...\" command value: cut alike, the value redacted");
    check_command_written("command-yuno id=x command=\"write-attr attribute='api\\u005fkey' value=S3CRq1\" n=1",
        "command-yuno id=x command=\"write-attr attribute='api_key' value=<redacted>\" n=1",
        "(u) a secret value at the end of a \"...\" value: its closing quote and n=1 stay");
    check_command_written("command-yuno id=x command=\"update-node x=\\\"1\\\" password=S3CRq2\"",
        "command-yuno id=x <...>",
        "(u) a \\\" in a \"...\" command value: the parser ends the value there, <...>");
    check_no_secret("x \" \\ password='a'\" S3CR4\" n2=1", NULL, "S3CR4",
        "(u) a stray quote, a backslash, then password='a'\" S\": the word goes on after the run");
    check_command_written("update-node x=\"\\\\ password='S3CR5'\" n2=1",
        "update-node x=\"\\\\ password='<redacted>'\" n2=1",
        "(u) the quote that ends a \"...\" value, a blank after it: n2=1 kept");

    check_no_secret("x msg=\"login with eyJhbGciOi.eyJzdWIi.S3CRsig.\"", NULL, "S3CRsig",
        "(u) a JWT followed by '.'");
    check_command_written("x msg=\"login with eyJhbGciOi.eyJzdWIi.S3CRsig. Bye\"",
        "x msg=\"login with <redacted>. Bye\"",
        "(u) a JWT followed by '.': its dot stays");
    check_no_secret("x eyJhbGciOi.eyJzdWIi.S3CRsig...", NULL, "S3CRsig",
        "(u) a JWT followed by '...'");
    check_command_written("x see eyJhbGciOi.eyJzdWIi. and eyJhbGciOi.",
        "x see <redacted>. and eyJhbGciOi.",
        "(u) two parts and a dot: a JWT a cap cut, redacted; one part and a dot: a header (the SDK's rule)");
}

/***************************************************************************
 *  (v) The audit redacts all that mask_secrets_inline() masks, by the same
 *  rules and the same function (mark_secrets_inline()): its
 *  own JWT was three parts exactly, so a JWE and a JWT a cap cut to two
 *  parts were written in clear; a name: value (X-Auth-Token: x, bearer:
 *  tok) and the words after the first of a password written with blanks
 *  were not redacted at all. And random texts: no secret that
 *  mask_secrets_inline() hides is written.
 ***************************************************************************/
PRIVATE void test_same_rules_as_the_sdk(void)
{
    int errors = s_errors;
    check_no_secret("x token eyJhbGciOiJSU0EtT0FFUCJ9.S3CRv1key.S3CRv1iv.S3CRv1ct.S3CRv1tag y", NULL,
        "S3CRv1", "(v) a JWE: five parts");
    check_no_secret("x msg=\"cut eyJhbGciOiJIUzI1NiJ9.eyJTM0NSdjIi\"", NULL,
        "eyJTM0NSdjIi", "(v) a JWT of two parts: a cap cut it");
    check_no_secret("update-node note='X-Auth-Token: S3CRv3'", NULL,
        "S3CRv3", "(v) a name: value of a secret's name");
    check_no_secret("update-node note='bearer: S3CRv4'", NULL,
        "S3CRv4", "(v) bearer: tok");
    check_no_secret("set-user-pwd username=bob password=correct S3CRv5 battery", NULL,
        "S3CRv5", "(v) a password written with blanks: all its words");
    json_t *kw = json_pack("{s:s}", "note", "x-api-key: S3CRv6kw; next");
    check_no_secret("update-node", kw, "S3CRv6kw", "(v) a label of a secret's name in a kw string");
    JSON_DECREF(kw)
    check_command_written("update-node note='X-Auth-Token: S3CRv7' n=1",
        "update-node note='X-Auth-Token: <redacted>' n=1",
        "(v) the quote around the value stays, n=1 kept");
    check_command_written("x token eyJhbGciOiJSU0EtT0FFUCJ9.Zm9v.YmFy.YmF6.cXV4 y",
        "x token <redacted> y",
        "(v) the example of DEBUGGING.md: a JWE");
    check_command_written("update-node note='X-Auth-Token: hunter2' n=1",
        "update-node note='X-Auth-Token: <redacted>' n=1",
        "(v) the example of DEBUGGING.md: a name: value");

    static const char *pieces[] = {
        " ", " ", " ", "=", ":", ": ", "\"", "'", ",", ";", "&", "{", "}", "[", "]", ".", "\\",
        "\\\"", "password", "token", "pass", "pin", "x", "abc", "value", "attribute=password ",
        "Bearer ", "bearer ", "Basic ", "eyJ", "eyJhbGciOiJIUzI1NiJ9.", "X-Auth-Token", "command=",
        "Authorization: ", "content64=", "write-tty ",
        0
    };
    int n_pieces = 0;
    while(pieces[n_pieces]) {
        n_pieces++;
    }
    int leaks = 0;
    int hidden = 0;
    int n_texts = 20000;
    for(int i=0; i<n_texts; i++) {
        char secret[32];
        snprintf(secret, sizeof(secret), "S3CRW%05d", i);
        gbuffer_t *gbuf = gbuffer_create(1024, 1024);
        gbuffer_append_string(gbuf, "update-node ");
        int n = 1 + (int)(next_rand() % 16);
        int at = (int)(next_rand() % (uint32_t)n);
        for(int j=0; j<n; j++) {
            if(j == at) {
                gbuffer_append_string(gbuf, secret);
            }
            gbuffer_append_string(gbuf, pieces[next_rand() % (uint32_t)n_pieces]);
        }
        char *text = gbuffer_cur_rd_pointer(gbuf);
        char *masked = mask_secrets_inline(text);
        if(masked && !strstr(masked, secret)) {
            hidden++;
            json_t *kw_text = json_pack("{s:s}", "data", text);
            json_t *jn_record = audit_record_build(text, kw_text, DATE, command_table);
            if(!jn_record || record_holds(jn_record, secret)) {
                leaks++;
                if(leaks <= 3) {
                    char *r = record_text(jn_record);
                    printf("     the text:   %s\n     masked:     %s\n     the record: %.400s\n", text, masked, r);
                    GBMEM_FREE(r);
                }
            }
            JSON_DECREF(jn_record)
            JSON_DECREF(kw_text)
        }
        GBMEM_FREE(masked)
        GBUFFER_DECREF(gbuf)
    }
    char name[160];
    snprintf(name, sizeof(name), "(v) %d random texts: what mask_secrets_inline() hides (%d), the audit "
        "does not write (%d written)", n_texts, hidden, leaks);
    check(leaks == 0 && hidden > 1000, name);
    check(s_errors == errors, "(v) no error logged");
}

/***************************************************************************
 *  (w) A masked run at the very end of a text whose length is a multiple
 *  of 8: the map of masked bytes ends there, the byte after the text is
 *  not in it (it was read one byte past the map). Every length modulo 8.
 ***************************************************************************/
PRIVATE void test_marks_at_the_end_of_the_text(void)
{
    static const struct {
        const char *tail;
        const char *expected;
    } cases[] = {
        {"X-Auth-Token: abcdefghi", "X-Auth-Token: <redacted>"},
        {"note='X-Auth-Token: abcdefghi'", "note='X-Auth-Token: <redacted>'"},
        {"password='abcd efgh'", "password='<redacted>'"},
        {"msg=\"login eyJhbGciOiJIUzI1NiJ9.eyJzdWIi.c2lnbmF0dXJl\"", "msg=\"login <redacted>\""},
        {0, 0}
    };
    for(int i=0; cases[i].tail; i++) {
        for(int pad=0; pad<8; pad++) {
            char command[256];
            char expected[256];
            snprintf(command, sizeof(command), "update-node %.*s %s", pad + 1, "xxxxxxxx", cases[i].tail);
            snprintf(expected, sizeof(expected), "update-node %.*s %s", pad + 1, "xxxxxxxx", cases[i].expected);
            char name[320];
            snprintf(name, sizeof(name), "(w) %zu bytes, %zu modulo 8: %s", strlen(command),
                strlen(command) % 8, cases[i].tail);
            check_command_written(command, expected, name);
        }
    }
}

/***************************************************************************
 *  (t) Generated commands: the secret parameter in every quoting shape
 *  (plain, blanks, '', "", \"\", a quoted key, a json in a value, a json
 *  text in a json text at 0-3 levels, cut or not by the parser's quotes,
 *  carried by command-yuno), among parameters with stray and unclosed
 *  quotes, in the text and in a kw string. No secret survives; the
 *  parameter before them all is kept. Deterministic seed.
 *
 *  And a json key with blanks or a slash
 *  ("secret key", "private key", "password/db"), escaped or not; a quote
 *  inside a quoted secret value (password="a\" S", the shell's
 *  password='it'\''s S', a json string holding a "'" inside a '...'
 *  value); and a JWT followed by '.' (the end of a sentence).
 ***************************************************************************/
PRIVATE uint32_t g_rand = 0x9E3779B9;

PRIVATE uint32_t gen_rand(void)
{
    g_rand ^= g_rand << 13;
    g_rand ^= g_rand >> 17;
    g_rand ^= g_rand << 5;
    return g_rand;
}

PRIVATE uint32_t pick(uint32_t n)
{
    return gen_rand() % n;
}

PRIVATE const char *gen_secret_keys[] = {
    "password", "token", "client_secret", "api_key", "access_token", "passw",
    "jwt", "private_key", "pwd", "secret", "x-api-key", "Password",
    "password/db", "db/token", 0
};

/*
 *  A json key can hold blanks too (a parameter of the text cannot: its
 *  key is the last word before the '=')
 */
PRIVATE const char *gen_json_keys[] = {
    "secret key", "private key", "password/db", "db password", "the api key",
    "Access Token", "my-secret/x y",
    "pass\\u0077ord", "\\u0074oken", "api\\u005fkey", "Secret\\u0020Key", "cl\\u0069ent_secret", 0
};

/*
 *  A write-attr of a secret attribute: its `value` is the secret. The
 *  names with json escapes too.
 */
PRIVATE const char *gen_attribute_keys[] = {
    "attribute", "ATTRIBUTE", "attr\\u0069bute", 0
};
PRIVATE const char *gen_attribute_names[] = {
    "api_key", "api\\u005fkey", "pass\\u0077ord", "\\u0074oken", "client_secret", 0
};
PRIVATE const char *gen_value_keys[] = {
    "value", "Value", "v\\u0061lue", 0
};

PRIVATE const char *gen_pick(const char **list)
{
    int n = 0;
    while(list[n]) {
        n++;
    }
    return list[pick((uint32_t)n)];
}

PRIVATE const char *gen_secret_key(void)
{
    int n = 0;
    while(gen_secret_keys[n]) {
        n++;
    }
    return gen_secret_keys[pick((uint32_t)n)];
}

PRIVATE const char *gen_json_key(void)
{
    if(pick(2) == 0) {
        return gen_secret_key();
    }
    int n = 0;
    while(gen_json_keys[n]) {
        n++;
    }
    return gen_json_keys[pick((uint32_t)n)];
}

/*
 *  A json text holding the secret, `levels` json texts deep. Free with
 *  gbmem_free().
 */
PRIVATE char *gen_json(const char *secret1, const char *secret2, int levels)
{
    const char *k = gen_json_key();
    char bf[512];
    switch(pick(9)) {
        case 0:
            snprintf(bf, sizeof(bf), "{\"%s\":\"%s\"}", k, secret1);
            break;
        case 1:
            snprintf(bf, sizeof(bf), "{\"n\":1,\"%s\":\"%s %s\",\"m\":\"x\"}", k, secret1, secret2);
            break;
        case 2:
            snprintf(bf, sizeof(bf), "{\"%s\":{\"inner\":\"%s\"}}", k, secret1);
            break;
        case 3:
            snprintf(bf, sizeof(bf), "{\"%s\":[\"%s\",\"%s\"]}", k, secret1, secret2);
            break;
        case 4:
            snprintf(bf, sizeof(bf), "{\"list\":[{\"%s\":\"%s\"}],\"note\":\"5\\\"\"}", k, secret1);
            break;
        case 5:
            snprintf(bf, sizeof(bf), "{\"%s\":\"it's %s %s\"}", k, secret1, secret2);   // a ' in the string
            break;
        case 6:
            snprintf(bf, sizeof(bf), "{\"%s\":\"a\\\" %s %s\"}", k, secret1, secret2); // a \" in the string
            break;
        case 7:
            snprintf(bf, sizeof(bf), "{\"%s\":\"%s\",\"n\":1,\"%s\":\"%s %s\"}",      // a write-attr
                gen_pick(gen_attribute_keys), gen_pick(gen_attribute_names),
                gen_pick(gen_value_keys), secret1, secret2);
            break;
        default:
            snprintf(bf, sizeof(bf), "{\"note\":\"a \\\" b\",\"%s\" : \"%s\"}", k, secret1);
            break;
    }
    char *s = nested_json_text(bf, levels);
    return s;
}

/*
 *  `text` as a json string literal WITHOUT its quotes
 */
PRIVATE char *json_escaped(const char *text)
{
    char *q = json_quoted(text);
    if(!q) {
        return NULL;
    }
    size_t n = strlen(q);
    if(n >= 2) {
        memmove(q, q + 1, n - 2);
        q[n - 2] = 0;
    }
    return q;
}

PRIVATE void gen_secret_param(gbuffer_t *gbuf, const char *secret1, const char *secret2, BOOL inner)
{
    const char *k = gen_secret_key();
    int form = (int)pick(inner? 21: 24);
    char *json = NULL;
    char *esc = NULL;
    switch(form) {
        case 0:
            gbuffer_printf(gbuf, "%s=%s", k, secret1);
            break;
        case 1:
            gbuffer_printf(gbuf, "%s = %s", k, secret1);
            break;
        case 2:
            gbuffer_printf(gbuf, "%s=\"%s %s\"", k, secret1, secret2);
            break;
        case 3:
            gbuffer_printf(gbuf, "%s='%s %s'", k, secret1, secret2);
            break;
        case 4:
            gbuffer_printf(gbuf, "\"%s\"=%s", k, secret1);
            break;
        case 5:
            gbuffer_printf(gbuf, "'%s'=%s", k, secret1);
            break;
        case 6:
            gbuffer_printf(gbuf, "%s=\\\"%s %s\\\"", k, secret1, secret2);
            break;
        case 7:
            json = gen_json(secret1, secret2, (int)pick(4));
            gbuffer_printf(gbuf, "cfg='%s'", json? json: "");
            break;
        case 8:
            json = gen_json(secret1, secret2, (int)pick(3));
            esc = json? json_quoted(json): NULL;
            gbuffer_printf(gbuf, "cfg=%s", esc? esc: "");     // "{\"k\":...}": the parser cuts it
            break;
        case 9:
            json = gen_json(secret1, secret2, (int)pick(3));
            esc = json? json_escaped(json): NULL;
            gbuffer_printf(gbuf, "cfg='%s'", esc? esc: "");   // '{\"k\":...}'
            break;
        case 10:
            json = gen_json(secret1, secret2, (int)pick(3));
            esc = json? json_quoted(json): NULL;
            gbuffer_printf(gbuf, "cfg='%s'", esc? esc: "");   // '"{\"k\":...}"'
            break;
        case 11:
            gbuffer_printf(gbuf, "cfg={\"%s\":\"%s\"}", gen_json_key(), secret1);
            break;
        case 12:
            gbuffer_printf(gbuf, "%s=\"a\\\" %s %s\"", k, secret1, secret2);     // k="a\" S T"
            break;
        case 13:
            gbuffer_printf(gbuf, "%s='it'\\''s %s %s'", k, secret1, secret2);   // k='it'\''s S T'
            break;
        case 14:
            gbuffer_printf(gbuf, "%s=\"a\\\"%s\\\" %s\"", k, secret1, secret2);  // k="a\"S\" T"
            break;
        case 15:
            gbuffer_printf(gbuf, "%s='a'\"b %s\"'c %s'", k, secret1, secret2);  // k='a'"b S"'c T'
            break;
        case 16:
            gbuffer_printf(gbuf, "msg=\"login with eyJhbGciOi.eyJzdWIi.%s.\"", secret1);
            break;
        case 17:
            gbuffer_printf(gbuf, "eyJhbGciOi.eyJzdWIi.%s%s", secret1, pick(2)? "..": ".");
            break;
        case 18:
            gbuffer_printf(gbuf, "cfg='{\"%s\":\"it's %s %s\"}'", gen_json_key(), secret1, secret2);
            break;
        case 19:
            json = gen_json(secret1, secret2, 1 + (int)pick(2));
            esc = json? json_escaped(json): NULL;
            gbuffer_printf(gbuf, "cfg='%s'", esc? esc: "");   // '{\"k\":...}', keys with blanks
            break;
        case 20:
            gbuffer_printf(gbuf, "attribute=%s value='%s %s'", gen_pick(gen_attribute_names), secret1, secret2);
            break;
        default:
            {
                /*
                 *  Carried by command-yuno: quoted as is, or as a json string
                 */
                gbuffer_t *g = gbuffer_create(1024, 64*1024);
                gbuffer_printf(g, "update-node ");
                gen_secret_param(g, secret1, secret2, TRUE);
                const char *inner_text = g? gbuffer_cur_rd_pointer(g): NULL;
                if(!inner_text) {
                    inner_text = "";
                }
                if(form == 21) {
                    gbuffer_printf(gbuf, "command='%s'", inner_text);
                } else if(form == 22) {
                    gbuffer_printf(gbuf, "command=\"%s\"", inner_text);
                } else {
                    esc = json_quoted(inner_text);
                    gbuffer_printf(gbuf, "command=%s", esc? esc: "");
                }
                GBUFFER_DECREF(g)
            }
            break;
    }
    GBMEM_FREE(json);
    GBMEM_FREE(esc);
}

PRIVATE void gen_noise_param(gbuffer_t *gbuf, int i)
{
    switch(pick(17)) {
        case 0:
            gbuffer_printf(gbuf, "n%d=v%d", i, i);
            break;
        case 1:
            gbuffer_printf(gbuf, "n%d=\"a b\"", i);
            break;
        case 2:
            gbuffer_printf(gbuf, "n%d='a b'", i);
            break;
        case 3:
            gbuffer_printf(gbuf, "n%d=5\"", i);
            break;
        case 4:
            gbuffer_printf(gbuf, "n%d=\"a", i);
            break;
        case 5:
            gbuffer_printf(gbuf, "\"");
            break;
        case 6:
            gbuffer_printf(gbuf, "n%d=it's", i);
            break;
        case 7:
            gbuffer_printf(gbuf, "n%d='a", i);
            break;
        case 8:
            gbuffer_printf(gbuf, "n%d={\"x\":\"y\"}", i);
            break;
        case 9:
            gbuffer_printf(gbuf, "n%d=\\\"", i);
            break;
        case 10:
            gbuffer_printf(gbuf, "n%d=\"{\\\"a\\\":\\\"b\\\"}\"", i);
            break;
        case 11:
            gbuffer_printf(gbuf, "n%d=\\\\\\\"", i);
            break;
        case 12:
            gbuffer_printf(gbuf, "n%d='{\"a\":\"\\\"'", i);
            break;
        case 13:
            gbuffer_printf(gbuf, "n%d=\"{\\\"a\\\":", i);
            break;
        case 14:
            gbuffer_printf(gbuf, "\\");
            break;
        case 15:
            gbuffer_printf(gbuf, "n%d:\"x\"", i);
            break;
        default:
            gbuffer_printf(gbuf, "'");
            break;
    }
}

PRIVATE void test_generated_commands(void)
{
    const char *verbs[] = {"update-node", "set-user-pwd", "command-yuno id=x", "create-node"};
    int n_cases = 20000;
    int leaks = 0;
    int kept = 0;
    int errors = s_errors;
    uint64_t t0 = time_in_milliseconds_monotonic();
    for(int i=0; i<n_cases; i++) {
        char secret1[32];
        char secret2[32];
        char control[32];
        snprintf(secret1, sizeof(secret1), "Zs%dQ", i);
        snprintf(secret2, sizeof(secret2), "Zt%dQ", i);
        snprintf(control, sizeof(control), "Vk%dQ", i);

        gbuffer_t *gbuf = gbuffer_create(1024, 64*1024);
        gbuffer_printf(gbuf, "%s keep=%s", verbs[pick(4)], control);
        int before = (int)pick(5);
        int after = (int)pick(4);
        for(int j=0; j<before; j++) {
            gbuffer_printf(gbuf, " ");
            gen_noise_param(gbuf, j);
        }
        gbuffer_printf(gbuf, " ");
        gen_secret_param(gbuf, secret1, secret2, FALSE);
        for(int j=0; j<after; j++) {
            gbuffer_printf(gbuf, " ");
            gen_noise_param(gbuf, before + j);
        }
        char *text = gbuffer_cur_rd_pointer(gbuf);

        /*
         *  In the command text, and as a kw string
         */
        for(int where=0; where<2; where++) {
            json_t *kw = where? json_pack("{s:s}", "data", text): NULL;
            json_t *jn_record = audit_record_build(where? "update-node": text, kw, DATE, command_table);
            char *s = record_text(jn_record);
            if(strstr(s, secret1) || strstr(s, secret2)) {
                leaks++;
                if(leaks <= 5) {
                    printf("     secret written (%s): %s\n     record: %.600s\n",
                        where? "kw": "text", text, s);
                }
            }
            if(strstr(s, control)) {
                kept++;
            }
            GBMEM_FREE(s);
            JSON_DECREF(jn_record)
            JSON_DECREF(kw)
        }
        GBUFFER_DECREF(gbuf)
    }
    uint64_t t1 = time_in_milliseconds_monotonic();
    char name[160];
    snprintf(name, sizeof(name), "(t) %d generated commands, text and kw: no secret written (%d leaks, %.2f s)",
        n_cases, leaks, (double)(t1-t0)/1000.0);
    check(leaks == 0, name);
    snprintf(name, sizeof(name), "(t) the parameter before them all is kept (%d of %d)", kept, 2*n_cases);
    check(kept == 2*n_cases, name);
    check(s_errors == errors, "(t) no error logged");
}

/***************************************************************************
 *  What one record costs (the agent serializes it too)
 ***************************************************************************/
PRIVATE void test_cost(void)
{
    json_t *kw = json_pack("{s:s, s:s, s:o}",
        "agent_id", "node1",
        "__username__", "operator@example.com",
        "__md_iev__", md_iev_via_controlcenter("list-yunos")
    );
    const char *commands[] = {"list-yunos", "run-yuno"};
    for(int c=0; c<2; c++) {
        int n = 100000;
        uint64_t t0 = time_in_milliseconds_monotonic();
        for(int i=0; i<n; i++) {
            json_t *jn = json_pack("{s:s, s:s, s:O}", "command", commands[c], "date", DATE, "kw", kw);
            char *s = json2uglystr(jn);
            GBMEM_FREE(s);
            JSON_DECREF(jn)
        }
        uint64_t t1 = time_in_milliseconds_monotonic();
        for(int i=0; i<n; i++) {
            json_t *jn = audit_record_build(commands[c], kw, DATE, command_table);
            char *s = json2uglystr(jn);
            GBMEM_FREE(s);
            JSON_DECREF(jn)
        }
        uint64_t t2 = time_in_milliseconds_monotonic();
        printf("     %s: %.2f us per record up to 7.25.4, %.2f us now (build + serialize)\n",
            commands[c], (double)(t1-t0)*1000.0/n, (double)(t2-t1)*1000.0/n);
    }
    JSON_DECREF(kw)

    /*
     *  A write with a json given as text in the kw: plain, and with a
     *  json text inside it (escaped quotes, scanned decoded too)
     */
    const char *contents[] = {
        "{\"id\":\"bob\",\"name\":\"Bob Smith\",\"email\":\"bob@example.com\",\"n\":1,\"tags\":[\"a\",\"b\"]}",
        "{\"id\":\"bob\",\"name\":\"Bob Smith\",\"cfg\":\"{\\\"theme\\\":\\\"dark\\\",\\\"lang\\\":\\\"es\\\"}\",\"n\":1}",
    };
    const char *content_names[] = {"a json text", "a json text holding a json text"};
    for(int c=0; c<2; c++) {
        kw = json_pack("{s:s, s:s, s:s, s:o}",
            "topic_name", "users",
            "content", contents[c],
            "__username__", "operator@example.com",
            "__md_iev__", md_iev_via_controlcenter("update-node")
        );
        int n = 100000;
        uint64_t t0 = time_in_milliseconds_monotonic();
        for(int i=0; i<n; i++) {
            json_t *jn = audit_record_build("update-node", kw, DATE, command_table);
            char *s = json2uglystr(jn);
            GBMEM_FREE(s);
            JSON_DECREF(jn)
        }
        uint64_t t1 = time_in_milliseconds_monotonic();
        printf("     update-node with %s in the kw: %.2f us per record (build + serialize)\n",
            content_names[c], (double)(t1-t0)*1000.0/n);
        JSON_DECREF(kw)
    }
}

/***************************************************************************
 *                      Main
 ***************************************************************************/
int main(int argc, char *argv[])
{
    sys_malloc_fn_t malloc_func;
    sys_free_fn_t free_func;

    gbmem_get_json_allocators(
        &malloc_func,
        &free_func
    );

    json_set_alloc_funcs(
        malloc_func,
        free_func
    );

    gbmem_setup(
        512*1024*1024L,         // max_block: a 130 MB record of 7.25.4 is measured
        4*1024*1024*1024L,      // max_system_memory
        FALSE,
        0,
        0
    );

    unsigned long memory_check_list[] = {0}; // WARNING: list ended with 0
    set_memory_check_list(memory_check_list);

    init_backtrace_with_backtrace(argv[0]);
    set_show_backtrace_fn(show_backtrace_with_backtrace);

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

    gobj_log_add_handler("stdout", "stdout", LOG_OPT_UP_WARNING, 0);
    gobj_log_register_handler("count_errors", 0, count_errors, 0);
    gobj_log_add_handler("count_errors", "count_errors", LOG_OPT_UP_ERROR, 0);

    test_content64();
    test_source_summary();
    test_read_only();
    test_marks_at_the_end_of_the_text();
    test_secrets();
    test_declared_secrets();
    test_nested_positional_secret();
    test_shell_quote();
    test_shell_quote_splice();
    test_quote_in_key();
    test_quoted_key_cap();
    test_stats_reset();
    test_content64_blank_before_equal();
    test_short_content64_values();
    test_long_read_only();
    test_wrapper_text_wins();
    test_peer_bad_data();
    test_tty_keystroke_in_a_wrapper();
    test_tty_bursts();
    test_hard_texts();
    test_random_texts();
    test_scan_budget();
    test_command_word();
    test_more_secrets();
    test_json_text_in_json_text();
    test_peer_fields_redacted();
    test_no_memory_to_redact();
    test_peer_not_utf8();
    test_quote_before_json_text();
    test_blank_keys_inner_quotes_jwt_dot();
    test_same_rules_as_the_sdk();
    test_generated_commands();
    test_cost();

    gobj_end();

    int result = global_result;
    if(get_cur_system_memory()!=0) {
        printf("%sERROR --> %s%s\n", On_Red BWhite, "system memory not free", Color_Off);
        print_track_mem();
        result += -1;
    }
    if(result<0) {
        printf("<-- %sTEST FAILED%s: %s\n", On_Red BWhite, Color_Off, APP);
    } else {
        printf("\n%s: PASS\n", APP);
    }
    return test_exit_code(result);
}
