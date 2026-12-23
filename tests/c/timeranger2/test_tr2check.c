/****************************************************************************
 *          test_tr2check.c
 *
 *  tr2check (utils/c/tr2check) checks a topic filled by a load test: count,
 *  duplicates, gaps, out-of-range sequences, checksums, storage rate and
 *  latency. The test writes a topic whose defects it knows, runs the tool
 *  on it and reads its json result and its exit code:
 *
 *  - key A: seq 1..10, every checksum right, latency 10..100 ms. Clean.
 *  - key B: seq 5 twice, seq 8 never, seq 3 with a wrong checksum.
 *  - key C: seq 1, 3, 2, 4, 5: out of order, and still clean.
 *  - key D: seq 0 (out of range), and one record with no seq at all.
 *
 *  The topic is sf_t_ms|sf_tm_ms, so the latency is exact to the ms.
 *
 *  A second topic, `verdicts`, has the defects the first one cannot hold
 *  without changing its figures:
 *
 *  - key E: a record with no checksum at all (`no_checksum`);
 *  - key U: its md2 file made unreadable (`unreadable_keys`). Not as
 *    root: a mode of 000 does not stop root (CAP_DAC_OVERRIDE), and that
 *    case is skipped.
 *
 *  And a third, `empty`, with no record: nothing checked is not a PASS.
 *
 *  The paths: a topic named relative to the current directory
 *  (`<db>/<topic>` from the parent of the database, and the bare topic
 *  from inside it) is the same topic. Up to 7.25.20 the tool took the
 *  database and its parent from the text of the path, and those two opened
 *  a directory that does not exist.
 *
 *  --output=FILE writes the result in FILE, whole (FILE.tmp, then
 *  renamed), and on an exit 2 it says why: {"result": "ERROR", "error"}.
 *
 *  An encrypted store (a database of its own): without --key-file the
 *  topic could not be checked (exit 2, and the error names the option),
 *  and the same with the key of the store alone when a key is of a group,
 *  and with the keys of another store. With --key-file and --groups-dir it
 *  is a PASS. A damaged record is a defect of the topic, a FAIL.
 *
 *  Nothing of it may write in the store: the store is listed (path, size,
 *  mode, mtime) before the first run of the tool and after the last one.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <limits.h>
#include <errno.h>
#include <unistd.h>
#include <sys/wait.h>

#include <gobj.h>
#include <kwid.h>
#include <timeranger2.h>
#include <helpers.h>
#include <yev_loop.h>
#include <testing.h>

#define APP         "test_tr2check"
#define DATABASE    "tr_tr2check"
#define TOPIC_NAME  "tracks"

/*
 *  The tr2check of this checkout, given by CMakeLists.txt (the target of
 *  this tree, or the one of utils/c/tr2check/build/)
 */
#ifndef TR2CHECK_BIN
#error "TR2CHECK_BIN is not defined: CMakeLists.txt defines it"
#endif

#define T0_MS       1790000000000LL

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE yev_loop_h yev_loop;

/***************************************************************
 *              Helpers
 ***************************************************************/
PRIVATE int expect_int(const char *what, json_int_t got, json_int_t expected)
{
    if(got != expected) {
        printf("%sERROR%s --> %s: %lld, expected %lld\n",
            On_Red BWhite, Color_Off, what, (long long)got, (long long)expected);
        return -1;
    }
    return 0;
}

PRIVATE int expect_str(const char *what, const char *got, const char *expected)
{
    if(strcmp(got? got : "", expected) != 0) {
        printf("%sERROR%s --> %s: '%s', expected '%s'\n",
            On_Red BWhite, Color_Off, what, got? got : "", expected);
        return -1;
    }
    return 0;
}

/*
 *  The checksum the generator writes: sha256 of the record without the
 *  field, compact json with sorted keys.
 */
PRIVATE void set_checksum(json_t *record, BOOL wrong)
{
    char *s = json_dumps(record, JSON_COMPACT|JSON_SORT_KEYS);
    char hex[SHA256_HEX_LEN + 1];
    sha256_hex(s, strlen(s), hex, sizeof(hex));
    GBMEM_FREE(s)
    if(wrong) {
        hex[0] = (hex[0] == '0')? '1' : '0';
    }
    json_object_set_new(record, "checksum", json_string(hex));
}

PRIVATE int append_to(
    json_t *tranger,
    const char *topic_name,
    const char *key,
    json_t *jn_seq,
    json_int_t latency_ms,
    BOOL wrong_checksum,
    BOOL no_checksum
)
{
    static json_int_t n = 0;
    n++;
    json_int_t tm = T0_MS + n * 1000;
    json_t *record = json_pack("{s:s, s:I, s:f}",
        "id", key,
        "tm", tm,
        "value", 123.45
    );
    if(jn_seq) {
        json_object_set_new(record, "seq", jn_seq);
    }
    if(!no_checksum) {
        set_checksum(record, wrong_checksum);
    }

    md2_record_ex_t md;
    return tranger2_append_record(tranger, topic_name, (uint64_t)(tm + latency_ms), 0, &md, record);
}

PRIVATE int append(json_t *tranger, const char *key, json_t *jn_seq, json_int_t latency_ms, BOOL wrong_checksum)
{
    return append_to(tranger, TOPIC_NAME, key, jn_seq, latency_ms, wrong_checksum, FALSE);
}

/*
 *  What the store is: every file and directory with its size, mode and
 *  mtime, sorted (yours)
 */
PRIVATE char *list_store(const char *path)
{
    char cmd[PATH_MAX * 2];
    snprintf(cmd, sizeof(cmd), "find '%s' -printf '%%p %%s %%m %%T@\\n' | sort", path);
    FILE *f = popen(cmd, "r");
    if(!f) {
        printf("%sERROR%s --> cannot run '%s'\n", On_Red BWhite, Color_Off, cmd);
        return NULL;
    }
    size_t size = 256 * 1024;
    char *bf = gbmem_malloc(size);
    size_t len = bf? fread(bf, 1, size - 1, f) : 0;
    pclose(f);
    if(bf) {
        bf[len] = 0;
    }
    return bf;
}

/*
 *  Run tr2check, return its json result (yours) and its exit code
 */
PRIVATE json_t *run_tr2check_in(const char *cwd, const char *topic_path, const char *options, int *exit_code)
{
    char cmd[PATH_MAX * 3];
    if(cwd) {
        snprintf(cmd, sizeof(cmd), "cd '%s' && %s %s %s", cwd, TR2CHECK_BIN, topic_path, options);
    } else {
        snprintf(cmd, sizeof(cmd), "%s %s %s", TR2CHECK_BIN, topic_path, options);
    }

    FILE *f = popen(cmd, "r");
    if(!f) {
        printf("%sERROR%s --> cannot run '%s'\n", On_Red BWhite, Color_Off, cmd);
        *exit_code = -1;
        return NULL;
    }
    size_t size = 256 * 1024;
    char *bf = gbmem_malloc(size);
    size_t len = bf? fread(bf, 1, size - 1, f) : 0;
    int status = pclose(f);
    *exit_code = WIFEXITED(status)? WEXITSTATUS(status) : -1;
    if(!bf) {
        return NULL;
    }
    bf[len] = 0;
    json_error_t error;
    json_t *jn = json_loads(bf, 0, &error);
    if(!jn && *exit_code != 2) {   // 2: the tool could not check, and says so on stderr
        printf("%sERROR%s --> '%s' did not answer json: %s\n%s\n",
            On_Red BWhite, Color_Off, cmd, error.text, bf);
    }
    GBMEM_FREE(bf)
    return jn;
}

PRIVATE json_t *run_tr2check(const char *topic_path, const char *options, int *exit_code)
{
    return run_tr2check_in(NULL, topic_path, options, exit_code);
}

/***************************************************************************
 *  A topic of an encrypted store
 ***************************************************************************/
/*  Run the tool on the topic: its exit code, and its error (exit 2)  */
PRIVATE int check_cipher_run(
    const char *what,
    const char *path_topic,
    const char *options,
    int expected_exit,
    const char *expected_error  // a part of it, "" when there is none
)
{
    char output[PATH_MAX];
    char cmd[PATH_MAX * 4];
    build_path(output, sizeof(output), getenv("HOME"), "tests_yuneta", "tr2check_cipher.json", NULL);
    unlink(output);
    snprintf(cmd, sizeof(cmd), "%s '%s' %s --output='%s' 2>/dev/null",
        TR2CHECK_BIN, path_topic, options, output);
    int status = system(cmd);
    int result = expect_int(what, WIFEXITED(status)? WEXITSTATUS(status) : -1, expected_exit);

    json_t *jn = json_load_file(output, 0, NULL);
    const char *error = kw_get_str(0, jn, "error", "", 0);
    if(!jn || (empty_string(expected_error)? !empty_string(error) : !strstr(error, expected_error))) {
        printf("%sERROR%s --> %s: the error is '%s', expected '%s'\n",
            On_Red BWhite, Color_Off, what, error, expected_error);
        result += -1;
    }
    JSON_DECREF(jn)
    unlink(output);
    return result;
}

PRIVATE int test_encrypted_store(const char *path_root)
{
    int result = 0;
    char path_database[PATH_MAX];
    char path_topic[PATH_MAX];
    char path_keys[PATH_MAX];
    char path_other_keys[PATH_MAX];
    char path_groups[PATH_MAX];
    char path_group[PATH_MAX];
    build_path(path_database, sizeof(path_database), path_root, DATABASE "_cipher", NULL);
    build_path(path_topic, sizeof(path_topic), path_database, TOPIC_NAME, NULL);
    build_path(path_keys, sizeof(path_keys), path_root, DATABASE "_cipher.keys", NULL);
    build_path(path_other_keys, sizeof(path_other_keys), path_root, DATABASE "_other.keys", NULL);
    build_path(path_groups, sizeof(path_groups), path_root, DATABASE "_cipher.groups", NULL);
    build_path(path_group, sizeof(path_group), path_groups, "g1.keys", NULL);
    rmrdir(path_database);
    rmrdir(path_groups);
    unlink(path_keys);
    unlink(path_other_keys);

    set_expected_results("tr2check: an encrypted store, setup", NULL, NULL, NULL, 0);
    mkrdir(path_groups, 0700);
    json_t *jn_info = tranger2_keys_file_create(0, path_keys);
    JSON_DECREF(jn_info)
    jn_info = tranger2_keys_file_create(0, path_other_keys);
    JSON_DECREF(jn_info)
    jn_info = tranger2_keys_file_create(0, path_group);
    JSON_DECREF(jn_info)
    json_t *tranger = tranger2_startup(0, json_pack("{s:s, s:s, s:b, s:i}",
        "path", path_root,
        "database", DATABASE "_cipher",
        "master", 1,
        "on_critical_error", LOG_OPT_TRACE_STACK
    ), 0);
    if(!tranger || tranger2_set_keys_from_file(tranger, path_keys) < 0 ||
            tranger2_set_groups_dir(tranger, path_groups, FALSE) < 0 ||
            !tranger2_create_topic(
                tranger, TOPIC_NAME, "id", "tm", NULL, sf_string_key|sf_t_ms|sf_tm_ms, NULL, NULL) ||
            tranger2_set_key_group(tranger, TOPIC_NAME, "G", "g1") < 0) {
        printf("%sERROR%s --> cannot create the encrypted store\n", On_Red BWhite, Color_Off);
        if(tranger) {
            tranger2_shutdown(tranger);
        }
        discard_expected_results();
        return -1;
    }
    for(int i = 1; i <= 3; i++) {
        result += append(tranger, "P", json_integer(i), 10, FALSE);
        result += append(tranger, "Q", json_integer(i), 10, FALSE);
        result += append(tranger, "G", json_integer(i), 10, FALSE);
    }
    tranger2_shutdown(tranger);
    discard_expected_results();

    char key_file[PATH_MAX + 16];
    char other_file[PATH_MAX + 16];
    char both[PATH_MAX * 2 + 32];
    char groups_only[PATH_MAX + 16];
    char key_p[PATH_MAX + 32];
    snprintf(key_file, sizeof(key_file), "--key-file='%s'", path_keys);
    snprintf(other_file, sizeof(other_file), "--key-file='%s'", path_other_keys);
    snprintf(both, sizeof(both), "%s --groups-dir='%s'", key_file, path_groups);
    snprintf(groups_only, sizeof(groups_only), "--groups-dir='%s'", path_groups);
    snprintf(key_p, sizeof(key_p), "%s --key=P", key_file);

    set_expected_results("tr2check: an encrypted store", NULL, NULL, NULL, 1);
    result += check_cipher_run("no keys", path_topic, "", 2, "--key-file");
    result += check_cipher_run("the key of the store alone", path_topic, key_file, 2, "no --groups-dir");
    result += check_cipher_run("a key of the store alone", path_topic, key_p, 0, "");
    result += check_cipher_run("the keys of the store and of its groups", path_topic, both, 0, "");
    result += check_cipher_run("the groups alone", path_topic, groups_only, 2, "needs --key-file");
    result += check_cipher_run("the keys of another store", path_topic, other_file, 2,
        "not the keys of this store");

    /*
     *  A byte of the last record of P changes: a defect of the topic
     */
    char cmd[PATH_MAX * 2];
    snprintf(cmd, sizeof(cmd),
        "f=$(ls '%s'/keys/P/2*.json) && printf 'x' | dd of=\"$f\" bs=1 seek=$(($(stat -c %%s \"$f\") - 20)) conv=notrunc 2>/dev/null",
        path_topic);
    if(system(cmd) != 0) {
        printf("%sERROR%s --> '%s' failed\n", On_Red BWhite, Color_Off, cmd);
        result += -1;
    }
    result += check_cipher_run("a damaged record", path_topic, both, 1, "");
    result += test_json(NULL);

    rmrdir(path_database);
    rmrdir(path_groups);
    unlink(path_keys);
    unlink(path_other_keys);
    return result;
}

/***************************************************************************
 *  do_test
 ***************************************************************************/
PRIVATE int do_test(void)
{
    /*
     *  The tool first: every call below sends its stderr to /dev/null, and a
     *  tr2check that is not there would fail as "did not answer json"
     */
    if(access(TR2CHECK_BIN, X_OK) != 0) {
        printf("%sERROR%s --> tr2check not found at %s: %s (built by `yunetas build`)\n",
            On_Red BWhite, Color_Off, TR2CHECK_BIN, strerror(errno));
        return -1;
    }

    int result = 0;
    char path_root[PATH_MAX];
    char path_database[PATH_MAX];
    char path_topic[PATH_MAX];
    build_path(path_root, sizeof(path_root), getenv("HOME"), "tests_yuneta", NULL);
    mkrdir(path_root, 02770);
    build_path(path_database, sizeof(path_database), path_root, DATABASE, NULL);
    build_path(path_topic, sizeof(path_topic), path_database, TOPIC_NAME, NULL);
    rmrdir(path_database);

    /*-------------------------------------*
     *  A topic with known defects
     *-------------------------------------*/
    set_expected_results(
        "tr2check: setup",
        json_pack("[{s:s},{s:s}]",
            "msg", "Creating __timeranger2__.json",
            "msg", "Creating topic"
        ),
        NULL, NULL, 1
    );
    json_t *tranger = tranger2_startup(0, json_pack("{s:s, s:s, s:b, s:i}",
        "path", path_root,
        "database", DATABASE,
        "master", 1,
        "on_critical_error", LOG_OPT_TRACE_STACK
    ), 0);
    json_t *topic = tranger? tranger2_create_topic(
        tranger, TOPIC_NAME, "id", "tm", NULL, sf_string_key|sf_t_ms|sf_tm_ms,
        NULL, NULL
    ) : NULL;
    if(!topic) {
        printf("%sERROR%s --> cannot create the topic\n", On_Red BWhite, Color_Off);
        if(tranger) {
            tranger2_shutdown(tranger);
        }
        return -1;
    }
    result += test_json(NULL);

    set_expected_results(
        "tr2check: records",
        json_pack("[{s:s},{s:s}]",
            "msg", "Creating topic",
            "msg", "Creating topic"
        ),
        NULL, NULL, 1
    );
    for(int i = 1; i <= 10; i++) {
        result += append(tranger, "A", json_integer(i), i * 10, FALSE);
    }
    int b_seqs[] = {1, 2, 3, 4, 5, 5, 6, 7, 9, 10};
    for(size_t i = 0; i < ARRAY_SIZE(b_seqs); i++) {
        result += append(tranger, "B", json_integer(b_seqs[i]), 20, b_seqs[i] == 3);
    }
    int c_seqs[] = {1, 3, 2, 4, 5};
    for(size_t i = 0; i < ARRAY_SIZE(c_seqs); i++) {
        result += append(tranger, "C", json_integer(c_seqs[i]), 30, FALSE);
    }
    result += append(tranger, "D", json_integer(0), 40, FALSE);
    result += append(tranger, "D", json_integer(1), 40, FALSE);
    result += append(tranger, "D", NULL, 40, FALSE);

    json_t *verdicts = tranger2_create_topic(
        tranger, "verdicts", "id", "tm", NULL, sf_string_key|sf_t_ms|sf_tm_ms,
        NULL, NULL
    );
    json_t *empty = tranger2_create_topic(
        tranger, "empty", "id", "tm", NULL, sf_string_key|sf_t_ms|sf_tm_ms,
        NULL, NULL
    );
    if(!verdicts || !empty) {
        printf("%sERROR%s --> cannot create the topics verdicts and empty\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    result += append_to(tranger, "verdicts", "E", json_integer(1), 10, FALSE, FALSE);
    result += append_to(tranger, "verdicts", "E", json_integer(2), 10, FALSE, TRUE);
    result += append_to(tranger, "verdicts", "U", json_integer(1), 10, FALSE, FALSE);
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    /*
     *  The md2 files of key U cannot be read. Root reads them all the same
     *  (CAP_DAC_OVERRIDE): as root the case of the unreadable key is skipped.
     */
    char path_u[PATH_MAX];
    build_path(path_u, sizeof(path_u), path_database, "verdicts", "keys", "U", NULL);
    char cmd_chmod[PATH_MAX * 2];
    snprintf(cmd_chmod, sizeof(cmd_chmod), "chmod 000 '%s'/*.md2", path_u);
    if(system(cmd_chmod) != 0) {
        printf("%sERROR%s --> '%s' failed\n", On_Red BWhite, Color_Off, cmd_chmod);
        result += -1;
    }

    char *store_before = list_store(path_database);

    /*-------------------------------------*
     *  The whole topic: every defect
     *-------------------------------------*/
    set_expected_results("tr2check: the whole topic", NULL, NULL, NULL, 1);
    int exit_code = 0;
    json_t *jn = run_tr2check(path_topic, "--checksum-field=checksum 2>/dev/null", &exit_code);
    result += expect_int("exit code of a topic with defects", exit_code, 1);
    result += expect_str("result", kw_get_str(0, jn, "result", "", 0), "FAIL");
    result += expect_int("keys", kw_get_int(0, jn, "keys", -1, 0), 4);
    result += expect_int("records", kw_get_int(0, jn, "records", -1, 0), 28);
    result += expect_int("duplicated", kw_get_int(0, jn, "duplicated", -1, 0), 1);
    result += expect_int("gaps", kw_get_int(0, jn, "gaps", -1, 0), 1);
    result += expect_int("out_of_range", kw_get_int(0, jn, "out_of_range", -1, 0), 1);
    result += expect_int("no_seq", kw_get_int(0, jn, "no_seq", -1, 0), 1);
    result += expect_int("corrupted", kw_get_int(0, jn, "corrupted", -1, 0), 1);
    result += expect_int("unique", kw_get_int(0, jn, "unique", -1, 0), 10 + 9 + 5 + 1);
    result += expect_int("latency resolution", kw_get_int(0, jn, "latency_resolution_ms", -1, 0), 1);
    result += expect_int("latency max", kw_get_int(0, jn, "latency_ms`max", -1, 0), 100);
    json_t *gap = json_array_get(kw_get_list(0, jn, "examples`gaps", 0, 0), 0);
    result += expect_str("the gap is in B", kw_get_str(0, gap, "key", "", 0), "B");
    result += expect_int("the gap is seq 8", kw_get_int(0, gap, "from", -1, 0), 8);
    json_t *dup = json_array_get(kw_get_list(0, jn, "examples`duplicated", 0, 0), 0);
    result += expect_int("the duplicate is seq 5", kw_get_int(0, dup, "seq", -1, 0), 5);
    JSON_DECREF(jn)
    result += test_json(NULL);

    /*-------------------------------------*
     *  A clean key: latency exact to the ms
     *-------------------------------------*/
    set_expected_results("tr2check: a clean key", NULL, NULL, NULL, 1);
    jn = run_tr2check(path_topic, "--key=A --checksum-field=checksum --expected=10 2>/dev/null", &exit_code);
    result += expect_int("exit code of a clean key", exit_code, 0);
    result += expect_str("result", kw_get_str(0, jn, "result", "", 0), "PASS");
    result += expect_int("records", kw_get_int(0, jn, "records", -1, 0), 10);
    result += expect_int("missing", kw_get_int(0, jn, "missing", -1, 0), 0);
    result += expect_int("seq_min", kw_get_int(0, jn, "seq_min", -1, 0), 1);
    result += expect_int("seq_max", kw_get_int(0, jn, "seq_max", -1, 0), 10);
    result += expect_int("p50", kw_get_int(0, jn, "latency_ms`p50", -1, 0), 50);
    result += expect_int("p90", kw_get_int(0, jn, "latency_ms`p90", -1, 0), 90);
    result += expect_int("p99", kw_get_int(0, jn, "latency_ms`p99", -1, 0), 100);
    result += expect_int("mean", (json_int_t)kw_get_real(0, jn, "latency_ms`mean", -1, 0), 55);
    JSON_DECREF(jn)
    result += test_json(NULL);

    /*-------------------------------------*
     *  Out of order is not a duplicate
     *-------------------------------------*/
    set_expected_results("tr2check: out of order", NULL, NULL, NULL, 1);
    jn = run_tr2check(path_topic, "--key=C 2>/dev/null", &exit_code);
    result += expect_int("exit code of an out-of-order key", exit_code, 0);
    result += expect_int("duplicated", kw_get_int(0, jn, "duplicated", -1, 0), 0);
    result += expect_int("gaps", kw_get_int(0, jn, "gaps", -1, 0), 0);
    JSON_DECREF(jn)
    result += test_json(NULL);

    /*-------------------------------------*
     *  --expected sees the losses at the
     *  end, which a gap cannot see
     *-------------------------------------*/
    set_expected_results("tr2check: losses at the end", NULL, NULL, NULL, 1);
    jn = run_tr2check(path_topic, "--key=A --expected=12 2>/dev/null", &exit_code);
    result += expect_int("exit code with 2 records missing at the end", exit_code, 1);
    result += expect_int("gaps", kw_get_int(0, jn, "gaps", -1, 0), 0);
    result += expect_int("missing", kw_get_int(0, jn, "missing", -1, 0), 2);
    JSON_DECREF(jn)

    jn = run_tr2check(path_topic, "--key=A --seq-to=12 2>/dev/null", &exit_code);
    result += expect_int("--seq-to: gaps at the end", kw_get_int(0, jn, "gaps", -1, 0), 2);
    JSON_DECREF(jn)
    result += test_json(NULL);

    /*-------------------------------------*
     *  One sequence for the whole topic
     *-------------------------------------*/
    set_expected_results("tr2check: topic scope", NULL, NULL, NULL, 1);
    jn = run_tr2check(path_topic, "--rkey='^(A|B)$' --seq-scope=topic 2>/dev/null", &exit_code);
    result += expect_int("keys", kw_get_int(0, jn, "keys", -1, 0), 2);
    result += expect_int("the seqs of A and B collide", kw_get_int(0, jn, "duplicated", -1, 0), 10);
    JSON_DECREF(jn)
    result += test_json(NULL);

    /*-------------------------------------*
     *  Not a topic
     *-------------------------------------*/
    set_expected_results("tr2check: not a topic", NULL, NULL, NULL, 1);
    jn = run_tr2check(path_database, "2>/dev/null", &exit_code);
    result += expect_int("exit code of a path that is not a topic", exit_code, 2);
    JSON_DECREF(jn)
    result += test_json(NULL);

    /*-------------------------------------*
     *  A record with no checksum
     *-------------------------------------*/
    set_expected_results("tr2check: no checksum", NULL, NULL, NULL, 1);
    char path_verdicts[PATH_MAX];
    build_path(path_verdicts, sizeof(path_verdicts), path_database, "verdicts", NULL);
    jn = run_tr2check(path_verdicts, "--key=E --checksum-field=checksum 2>/dev/null", &exit_code);
    result += expect_int("exit code of a record with no checksum", exit_code, 1);
    result += expect_str("result", kw_get_str(0, jn, "result", "", 0), "FAIL");
    result += expect_int("no_checksum", kw_get_int(0, jn, "no_checksum", -1, 0), 1);
    result += expect_int("corrupted", kw_get_int(0, jn, "corrupted", -1, 0), 0);
    JSON_DECREF(jn)
    result += test_json(NULL);

    /*-------------------------------------*
     *  A key that cannot be read
     *-------------------------------------*/
    if(geteuid() == 0) {
        printf("     SKIPPED the unreadable key, running as root: a mode of 000 is still read\n");
    } else {
        set_expected_results("tr2check: unreadable key", NULL, NULL, NULL, 1);
        jn = run_tr2check(path_verdicts, "--key=U 2>/dev/null", &exit_code);
        result += expect_int("exit code of an unreadable key", exit_code, 1);
        result += expect_str("result", kw_get_str(0, jn, "result", "", 0), "FAIL");
        result += expect_int("unreadable_keys", kw_get_int(0, jn, "unreadable_keys", -1, 0), 1);
        result += expect_str("the unreadable key is U",
            json_string_value(json_array_get(kw_get_list(0, jn, "examples`unreadable_keys", 0, 0), 0)), "U");
        JSON_DECREF(jn)
        result += test_json(NULL);
    }

    /*-------------------------------------*
     *  An empty topic is not a PASS
     *-------------------------------------*/
    set_expected_results("tr2check: empty topic", NULL, NULL, NULL, 1);
    char path_empty[PATH_MAX];
    build_path(path_empty, sizeof(path_empty), path_database, "empty", NULL);
    jn = run_tr2check(path_empty, "2>/dev/null", &exit_code);
    result += expect_int("exit code of an empty topic", exit_code, 1);
    result += expect_str("result", kw_get_str(0, jn, "result", "", 0), "FAIL");
    result += expect_int("records", kw_get_int(0, jn, "records", -1, 0), 0);
    JSON_DECREF(jn)
    result += test_json(NULL);

    /*-------------------------------------*
     *  Relative paths
     *-------------------------------------*/
    set_expected_results("tr2check: relative paths", NULL, NULL, NULL, 1);
    jn = run_tr2check_in(path_root, DATABASE "/" TOPIC_NAME, "--key=A 2>/dev/null", &exit_code);
    result += expect_int("exit code of <db>/<topic> from the parent of the db", exit_code, 0);
    result += expect_int("records", jn? kw_get_int(0, jn, "records", -1, 0) : -1, 10);
    JSON_DECREF(jn)
    jn = run_tr2check_in(path_database, TOPIC_NAME, "--key=A 2>/dev/null", &exit_code);
    result += expect_int("exit code of <topic> from inside the db", exit_code, 0);
    result += expect_int("records", jn? kw_get_int(0, jn, "records", -1, 0) : -1, 10);
    JSON_DECREF(jn)
    result += test_json(NULL);

    /*-------------------------------------*
     *  --output: the result in a file, whole (no .tmp left), nothing on
     *  stdout; when the topic cannot be checked the file says why
     *-------------------------------------*/
    set_expected_results("tr2check: --output", NULL, NULL, NULL, 1);
    char path_out[PATH_MAX];
    char path_out_tmp[PATH_MAX + 8];
    char cmd_out[PATH_MAX * 5];
    build_path(path_out, sizeof(path_out), path_root, "tr2check-output.json", NULL);
    snprintf(path_out_tmp, sizeof(path_out_tmp), "%s.tmp", path_out);
    unlink(path_out);
    if(snprintf(cmd_out, sizeof(cmd_out), "%s '%s' --key=A --output='%s' > '%s.stdout' 2>/dev/null",
            TR2CHECK_BIN, path_topic, path_out, path_out) >= (int)sizeof(cmd_out)) {
        printf("%sERROR%s --> the command of --output is too long\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    int status_out = system(cmd_out);
    result += expect_int("exit code with --output", WIFEXITED(status_out)? WEXITSTATUS(status_out) : -1, 0);
    char path_stdout[PATH_MAX + 8];
    snprintf(path_stdout, sizeof(path_stdout), "%s.stdout", path_out);
    result += expect_int("nothing on stdout with --output", (json_int_t)file_size(path_stdout), 0);
    jn = json_load_file(path_out, 0, 0);
    result += expect_str("the file holds the result", kw_get_str(0, jn, "result", "", 0), "PASS");
    result += expect_int("records in the file", jn? kw_get_int(0, jn, "records", -1, 0) : -1, 10);
    JSON_DECREF(jn)
    result += expect_int("no .tmp left", access(path_out_tmp, F_OK) == 0? 1 : 0, 0);

    if(snprintf(cmd_out, sizeof(cmd_out), "%s '%s' --output='%s' > '%s.stdout' 2>/dev/null",
            TR2CHECK_BIN, path_database, path_out, path_out) >= (int)sizeof(cmd_out)) {
        printf("%sERROR%s --> the command of --output is too long\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    status_out = system(cmd_out);
    result += expect_int("exit code of a path that is not a topic, with --output",
        WIFEXITED(status_out)? WEXITSTATUS(status_out) : -1, 2);
    jn = json_load_file(path_out, 0, 0);
    result += expect_str("the file says ERROR", kw_get_str(0, jn, "result", "", 0), "ERROR");
    result += expect_int("the file says why",
        strstr(kw_get_str(0, jn, "error", "", 0), "not a timeranger2 topic")? 1 : 0, 1);
    JSON_DECREF(jn)
    unlink(path_out);
    unlink(path_stdout);
    result += test_json(NULL);

    /*-------------------------------------*
     *  The tool wrote nothing
     *-------------------------------------*/
    set_expected_results("tr2check: the store is left as it was", NULL, NULL, NULL, 1);
    char *store_after = list_store(path_database);
    if(!store_before || !store_after || strcmp(store_before, store_after) != 0) {
        printf("%sERROR%s --> the store changed under tr2check:\nBEFORE\n%s\nAFTER\n%s\n",
            On_Red BWhite, Color_Off, store_before? store_before : "", store_after? store_after : "");
        result += -1;
    }
    GBMEM_FREE(store_before)
    GBMEM_FREE(store_after)
    result += test_json(NULL);

    snprintf(cmd_chmod, sizeof(cmd_chmod), "chmod 600 '%s'/*.md2", path_u);
    if(system(cmd_chmod) != 0) {
        printf("%sERROR%s --> '%s' failed\n", On_Red BWhite, Color_Off, cmd_chmod);
        result += -1;
    }
    rmrdir(path_database);

    result += test_encrypted_store(path_root);

    return result;
}

/***************************************************************************
 *              Main
 ***************************************************************************/
int main(int argc, char *argv[])
{
    sys_malloc_fn_t malloc_func;
    sys_free_fn_t free_func;
    gbmem_get_json_allocators(&malloc_func, &free_func);
    json_set_alloc_funcs(malloc_func, free_func);

    unsigned long memory_check_list[] = {0, 0};
    set_memory_check_list(memory_check_list);

    init_backtrace_with_backtrace(argv[0]);
    set_show_backtrace_fn(show_backtrace_with_backtrace);

    gobj_start_up(argc, argv, NULL, NULL, NULL, NULL, NULL, NULL);

    gobj_log_add_handler("stdout", "stdout", LOG_OPT_ALL, 0);
    gobj_log_register_handler("testing", 0, capture_log_write, 0);
    gobj_log_add_handler("test_capture", "testing", LOG_OPT_UP_INFO, 0);

    yev_loop_create(0, 2024, 10, NULL, &yev_loop);

    int result = do_test();

    yev_loop_stop(yev_loop);
    yev_loop_destroy(yev_loop);

    gobj_end();

    if(get_cur_system_memory() != 0) {
        printf("%sERROR --> %s%s\n", On_Red BWhite, "system memory not free", Color_Off);
        print_track_mem();
        result += -1;
    }

    if(result < 0) {
        printf("<-- %sTEST FAILED%s: %s\n", On_Red BWhite, Color_Off, APP);
    } else {
        printf("<-- %sTEST OK%s: %s\n", On_Green BWhite, Color_Off, APP);
    }
    return test_exit_code(result);
}
