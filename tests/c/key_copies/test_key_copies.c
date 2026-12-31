/****************************************************************************
 *          test_key_copies.c
 *
 *          The records of the safe copies of the files of keys (key_copies.c
 *          of the agent), with no agent: what an answer that comes late, or
 *          after the holder or the keys went, leaves noted, when a copy stops
 *          being safe, what a look does with a directory that it cannot read
 *          and with the names that no command takes, who names a file of keys,
 *          and a delete that is half done. See README.md.
 *
 *          With a number, it measures a look at so many files of keys, and
 *          tests nothing.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#define APP "test_key_copies"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <ctype.h>
#include <unistd.h>
#include <sys/stat.h>

#include <yunetas.h>
#include "key_copies.h"

/***************************************************************
 *              Constants
 ***************************************************************/
#define ANSWER_MS   30000
#define RETRY_MS    1
#define NODE_ID     "node-1"
#define HOLDER_ID   "holder-1"
#define DAY         (24*60*60)
#define MAX_MSGS    32

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE int global_result = 0;
PRIVATE char s_root[] = "/tmp/test_key_copies.XXXXXX";
PRIVATE char s_keys_dir[PATH_MAX];
PRIVATE char s_msgs[MAX_MSGS][160];     // of the WARNINGs and the ERRORs, since the last check of them
PRIVATE int s_n_msgs = 0;
PRIVATE int s_n_errors = 0;

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE BOOL check(BOOL ok, const char *what)
{
    printf("%s %s\n", ok? "ok  " : "FAIL", what);
    if(!ok) {
        global_result = -1;
    }
    return ok;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int note_messages(void *h, int priority, const char *bf, size_t len)
{
    const char *mark = "\"msg\": \"";
    const char *msg = priority <= LOG_WARNING? memmem(bf, len, mark, strlen(mark)) : NULL;
    if(priority <= LOG_ERR) {
        s_n_errors++;
    }
    if(msg && s_n_msgs < MAX_MSGS) {
        msg += strlen(mark);
        const char *end = memchr(msg, '"', len - (size_t)(msg - bf));
        snprintf(s_msgs[s_n_msgs++], sizeof(s_msgs[0]), "%.*s", end? (int)(end - msg) : 0, msg);
    }
    return 0;
}

/***************************************************************************
 *  The messages since the last check, NULL at the end
 ***************************************************************************/
PRIVATE void check_messages(const char *what, ...)
{
    va_list ap;
    va_start(ap, what);
    int n = 0;
    BOOL ok = TRUE;
    const char *expected;
    while((expected = va_arg(ap, const char *)) != NULL) {
        ok = ok && n < s_n_msgs && strstr(s_msgs[n], expected);
        n++;
    }
    va_end(ap);
    if(!check(ok && n == s_n_msgs, what)) {
        for(int i = 0; i < s_n_msgs; i++) {
            printf("     said: %s\n", s_msgs[i]);
        }
    }
    s_n_msgs = 0;
}

/***************************************************************************
 *  A path in the directory of the test, one for each call of a statement
 ***************************************************************************/
PRIVATE const char *at(const char *path)
{
    static char paths[8][PATH_MAX];
    static int n = 0;
    n = (n + 1) % 8;
    snprintf(paths[n], sizeof(paths[n]), "%s/%s", s_root, path);
    return paths[n];
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void write_file(const char *path, const char *text)
{
    FILE *f = fopen(path, "w");
    if(!f || fputs(text, f) < 0 || fclose(f) != 0) {
        check(FALSE, path);
    }
}

/***************************************************************************
 *  A file of keys, empty `group`: of the store
 ***************************************************************************/
PRIVATE void create_keys(const char *name, const char *group)
{
    char file[NAME_MAX];
    char path[PATH_MAX];
    snprintf(file, sizeof(file), "%s.keys", name);
    if(!empty_string(group)) {
        snprintf(file, sizeof(file), "%s.groups", name);
        build_path(path, sizeof(path), s_keys_dir, file, NULL);
        mkrdir(path, 0700);
        snprintf(file, sizeof(file), "%s.groups/%s.keys", name, group);
    }
    build_path(path, sizeof(path), s_keys_dir, file, NULL);
    json_t *jn_info = tranger2_keys_file_create(0, path);
    check(jn_info != NULL, path);
    JSON_DECREF(jn_info)
}

/***************************************************************************
 *  The holder `box`, that has the private key `private_file`
 ***************************************************************************/
PRIVATE json_t *holders_with(const char *private_file)
{
    const char *path = at(private_file);
    json_t *jn_public = access(path, F_OK) == 0?
        tranger2_wrap_public_key(0, path) : tranger2_wrap_keypair_create(0, path);
    json_object_set_new(jn_public, "node_id", json_string(HOLDER_ID));
    json_object_set_new(jn_public, "hostname", json_string("holder-box"));
    return json_pack("{s:o}", "box", jn_public);
}

/***************************************************************************
 *  The answer of the holder to a copy that was sent
 ***************************************************************************/
PRIVATE json_t *answer_of(json_t *jn_copy, json_t *jn_result)
{
    json_t *jn_wrapped = json_object_get(jn_copy, "wrapped");
    return json_pack("{s:O, s:s, s:O, s:O, s:O, s:O, s:o, s:s}",
        "holder_id", json_object_get(jn_copy, "holder_id"),
        "holder_hostname", "holder-box",
        "name", json_object_get(jn_copy, "name"),
        "group", json_object_get(jn_copy, "group"),
        "keys_fingerprint", json_object_get(jn_wrapped, "keys_fingerprint"),
        "recipient_fingerprint", json_object_get(jn_wrapped, "recipient_fingerprint"),
        "result", jn_result,
        "comment", "a cause"
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int give_answer(key_copies_t *kc, json_t *holders, json_t *jn_copy, json_t *jn_result)
{
    json_t *jn_answer = answer_of(jn_copy, jn_result);
    int ret = key_copies_answer(kc, holders, jn_answer);
    JSON_DECREF(jn_answer)
    return ret;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE BOOL is_safe(key_copies_t *kc, json_t *holders, const char *name)
{
    json_t *jn_row = key_copies_row(kc, holders, name, "");
    BOOL safe = json_is_true(json_object_get(jn_row, "safe"));
    JSON_DECREF(jn_row)
    return safe;
}

/***************************************************************************
 *  A count of key_copies_names()
 ***************************************************************************/
PRIVATE int count_of(key_copies_t *kc, json_t *holders, const char *name, const char *count)
{
    json_t *jn_names = key_copies_names(kc, holders);
    json_t *jn_name = json_object_get(jn_names, name);
    int n = jn_name? (int)json_integer_value(json_object_get(jn_name, count)) : -1;
    JSON_DECREF(jn_names)
    return n;
}

/***************************************************************************
 *  Is this text in a list of texts?
 ***************************************************************************/
PRIVATE BOOL has_text(json_t *jn_texts, const char *text)
{
    size_t idx; json_t *jn_text;
    json_array_foreach(jn_texts, idx, jn_text) {
        const char *s = json_string_value(jn_text);
        if(s && strstr(s, text)) {
            return TRUE;
        }
    }
    return FALSE;
}

/***************************************************************************
 *  The answers: in their time, late, of a holder with another key, of one
 *  that was deleted, and one that is not good
 ***************************************************************************/
PRIVATE void test_answers(void)
{
    json_t *holders = holders_with("a.private");
    json_t *others = holders_with("b.private");     // the same node, with another key
    json_t *nobody = json_object();
    create_keys("one", "");
    key_copies_t *kc = key_copies_open(0, s_keys_dir, RETRY_MS);

    key_copies_look(kc, holders);
    json_t *jn_copy = key_copies_next(kc, holders, ANSWER_MS);
    check(jn_copy && !key_copies_next(kc, holders, ANSWER_MS), "1. a copy goes, and only one");
    check(give_answer(kc, holders, jn_copy, json_string("0")) == 0 && !is_safe(kc, holders, "one"),
        "1. a result that is not an integer is a refusal");
    check(strcmp(key_copies_why(kc, "box"), "a cause") == 0, "1. with its cause");
    check(give_answer(kc, holders, jn_copy, json_integer(-1)) == -1, "1. a refusal that nobody waits for is of no use");
    check_messages("1. the copy was not made", "The copy of the keys of a store is not made", NULL);
    JSON_DECREF(jn_copy)

    usleep(5*1000);     // more than RETRY_MS
    jn_copy = key_copies_next(kc, holders, 1);
    usleep(5*1000);
    check(jn_copy && key_copies_no_answer(kc), "2. a copy with no answer in its time");
    check(give_answer(kc, holders, jn_copy, json_integer(0)) == 0 && is_safe(kc, holders, "one"),
        "2. its answer comes late, and it is as good");
    check(empty_string(key_copies_why(kc, "box")) && !key_copies_pending(kc), "2. the holder waits no more");
    check(give_answer(kc, holders, jn_copy, json_integer(0)) == -1, "2. the same answer again says nothing: no copy went");

    json_t *jn_row = key_copies_row(kc, others, "one", "");
    json_t *jn_place = json_array_get(json_object_get(jn_row, "copies"), 0);
    check(json_is_false(json_object_get(jn_row, "safe")) && jn_place && !json_is_true(json_object_get(jn_place, "holder")),
        "3. the same node with another key: the copy is not of that holder");
    JSON_DECREF(jn_row)
    JSON_DECREF(jn_copy)

    json_t *jn_info = tranger2_keys_file_rotate(0, at("keys/one.keys"));
    JSON_DECREF(jn_info)
    key_copies_look(kc, holders);
    jn_copy = key_copies_next(kc, holders, ANSWER_MS);
    key_copies_look(kc, others);        // the key of the holder changed while the copy went
    check(give_answer(kc, others, jn_copy, json_integer(0)) == 0 && !is_safe(kc, others, "one"),
        "3. a copy that was wrapped for the key of before does not make it safe");
    JSON_DECREF(jn_copy)
    jn_copy = key_copies_next(kc, others, ANSWER_MS);
    check(jn_copy && give_answer(kc, others, jn_copy, json_integer(0)) == 0 && is_safe(kc, others, "one"),
        "3. the next one is for its new key, and it is safe");
    JSON_DECREF(jn_copy)

    jn_info = tranger2_keys_file_rotate(0, at("keys/one.keys"));
    JSON_DECREF(jn_info)
    key_copies_look(kc, others);
    jn_copy = key_copies_next(kc, others, 1);
    usleep(5*1000);
    check(jn_copy && key_copies_no_answer(kc), "3. a copy for one key of the holder has no answer in its time");
    key_copies_look(kc, holders);       // the holder has another key now
    usleep(5*1000);
    json_t *jn_next = key_copies_next(kc, holders, ANSWER_MS);
    check(jn_next && give_answer(kc, holders, jn_copy, json_integer(0)) == -1 && key_copies_on_its_way(kc) &&
        !is_safe(kc, holders, "one"), "3. its late answer is not the one of the copy for the other key");
    check(jn_next && give_answer(kc, holders, jn_next, json_integer(0)) == 0 && is_safe(kc, holders, "one"),
        "3. the answer of the copy for the other key is");
    JSON_DECREF(jn_next)
    JSON_DECREF(jn_copy)
    check_messages("3. the copy with no answer", "The copy of the keys of a store is not made", NULL);

    jn_info = tranger2_keys_file_rotate(0, at("keys/one.keys"));
    JSON_DECREF(jn_info)
    key_copies_look(kc, others);
    jn_copy = key_copies_next(kc, others, ANSWER_MS);
    key_copies_look(kc, nobody);        // delete-key-holder while the copy went
    check(give_answer(kc, nobody, jn_copy, json_integer(0)) == 0 && !key_copies_on_its_way(kc),
        "4. the holder was deleted while the copy went");
    jn_row = key_copies_row(kc, nobody, "one", "");
    jn_place = json_array_get(json_object_get(jn_row, "copies"), 0);
    check(json_is_false(json_object_get(jn_row, "safe")) && json_is_true(json_object_get(jn_place, "current")) &&
        json_is_false(json_object_get(jn_place, "holder")), "4. it is not safe, and it is noted who has it");
    JSON_DECREF(jn_row)
    JSON_DECREF(jn_copy)

    key_copies_look(kc, others);
    if(key_copies_pending(kc)) {
        jn_copy = key_copies_next(kc, others, ANSWER_MS);
        give_answer(kc, others, jn_copy, json_integer(0));
        JSON_DECREF(jn_copy)
    }
    jn_info = tranger2_keys_file_rotate(0, at("keys/one.keys"));
    JSON_DECREF(jn_info)
    key_copies_look(kc, others);
    jn_copy = key_copies_next(kc, others, ANSWER_MS);
    key_copies_new_session(kc);
    check(give_answer(kc, others, jn_copy, json_integer(0)) == -1, "5. an answer of the session of before");
    key_copies_look(kc, others);
    check(key_copies_pending(kc), "5. the new session sends the copy again");
    JSON_DECREF(jn_copy)
    check_messages("5. nothing else was wrong", NULL);

    /*
     *  A holder that was added with its fingerprint in capital letters
     */
    json_t *in_capitals = holders_with("a.private");
    json_t *jn_box = json_object_get(in_capitals, "box");
    char fingerprint[64];
    snprintf(fingerprint, sizeof(fingerprint), "%s", json_string_value(json_object_get(jn_box, "fingerprint")));
    strntoupper(fingerprint, strlen(fingerprint));
    json_object_set_new(jn_box, "fingerprint", json_string(fingerprint));
    key_copies_look(kc, in_capitals);
    jn_copy = key_copies_next(kc, in_capitals, ANSWER_MS);
    check(jn_copy && give_answer(kc, in_capitals, jn_copy, json_integer(0)) == 0 && is_safe(kc, in_capitals, "one") &&
        !key_copies_pending(kc), "5. a holder with its fingerprint in capital letters");
    JSON_DECREF(jn_copy)
    JSON_DECREF(in_capitals)
    check_messages("5. and nothing is wrong", NULL);

    tranger2_keys_file_delete(0, at("keys/one.keys"));
    key_copies_deleted(kc, "one", "");
    key_copies_look(kc, holders);
    key_copies_close(kc);
    JSON_DECREF(holders)
    JSON_DECREF(others)
    JSON_DECREF(nobody)
}

/***************************************************************************
 *  Keys that are deleted while their copy goes: the holder can have it
 ***************************************************************************/
PRIVATE void test_deleted(void)
{
    json_t *holders = holders_with("a.private");
    key_copies_t *kc = key_copies_open(0, s_keys_dir, RETRY_MS);
    for(int kept = 1; kept >= 0; kept--) {
        const char *name = kept? "kept" : "refused";
        create_keys(name, "");
        key_copies_look(kc, holders);
        json_t *jn_copy = key_copies_next(kc, holders, ANSWER_MS);
        while(jn_copy && strcmp(kw_get_str(0, jn_copy, "name", "", 0), name) != 0) {
            give_answer(kc, holders, jn_copy, json_integer(0));     // of a test before
            JSON_DECREF(jn_copy)
            jn_copy = key_copies_next(kc, holders, ANSWER_MS);
        }
        tranger2_keys_file_delete(0, at(kept? "keys/kept.keys" : "keys/refused.keys"));
        key_copies_deleted(kc, name, "");
        key_copies_look(kc, holders);
        check(jn_copy && give_answer(kc, holders, jn_copy, json_integer(kept? 0 : -1)) == 0, "6. deleted while their copy goes");
        key_copies_look(kc, holders);
        check(count_of(kc, holders, name, "deleted") == (kept? 1 : -1),
            kept? "6. the holder keeps it: it is said" : "6. the holder does not keep it: nothing is left");
        JSON_DECREF(jn_copy)
    }
    check_messages("6. nothing was wrong", NULL);

    /*
     *  The mark of the delete is in the disk yet, and the keys made again with
     *  that name are lost: nobody deleted these ones
     */
    key_copies_close(kc);
    kc = key_copies_open(0, s_keys_dir, RETRY_MS);
    key_copies_look(kc, holders);
    check(count_of(kc, holders, "kept", "deleted") == 1 && count_of(kc, holders, "kept", "lost") == 0,
        "6. deleted by a command, also after a start");
    create_keys("kept", "");
    key_copies_look(kc, holders);
    json_t *jn_copy;
    while((jn_copy = key_copies_next(kc, holders, ANSWER_MS))) {
        give_answer(kc, holders, jn_copy, json_integer(0));
        JSON_DECREF(jn_copy)
    }
    check(is_safe(kc, holders, "kept"), "6. made again, with its copy");
    check_messages("6. and nothing is wrong", NULL);
    check(access(at("keys/kept.gone"), F_OK) == 0 && unlink(at("keys/kept.keys")) == 0, "6. the file is lost, with the mark there");
    key_copies_look(kc, holders);
    check(count_of(kc, holders, "kept", "lost") == 1 && count_of(kc, holders, "kept", "deleted") == 0,
        "6. it is lost, and nobody deleted it");
    check_messages("6. with its ERROR", "A file of keys is not there", NULL);
    key_copies_close(kc);
    JSON_DECREF(holders)
}

/***************************************************************************
 *  A copy is safe for three days after its holder confirmed it
 ***************************************************************************/
PRIVATE void test_ages(void)
{
    json_t *holders = holders_with("a.private");
    create_keys("aged", "");
    key_copies_t *kc = key_copies_open(0, s_keys_dir, RETRY_MS);
    key_copies_look(kc, holders);
    json_t *jn_copy;
    while((jn_copy = key_copies_next(kc, holders, ANSWER_MS))) {
        give_answer(kc, holders, jn_copy, json_integer(0));
        JSON_DECREF(jn_copy)
    }
    key_copies_close(kc);

    struct {
        int seconds;
        BOOL safe;
        BOOL pending;
        const char *what;
    } ages[] = {
        {DAY - 60,          TRUE,   FALSE,  "7. confirmed in the last day: safe, and nobody asks"},
        {DAY + 60,          TRUE,   TRUE,   "7. confirmed more than a day ago: safe, and it is asked for"},
        {3*DAY - 60,        TRUE,   TRUE,   "7. confirmed almost three days ago: safe"},
        {3*DAY + 60,        FALSE,  TRUE,   "7. confirmed more than three days ago: not safe"},
        {-3600,             FALSE,  TRUE,   "7. confirmed in an hour that is to come: the clock says nothing"},
    };
    for(size_t i = 0; i < ARRAY_SIZE(ages); i++) {
        json_t *jn_record = load_json_from_file(0, at("keys/.copies"), "aged.json", 0);
        json_object_set_new(json_object_get(json_object_get(jn_record, "copies"), "box"), "t",
            json_integer((json_int_t)time(NULL) - ages[i].seconds));
        json_dump_file(jn_record, at("keys/.copies/aged.json"), 0);
        JSON_DECREF(jn_record)
        kc = key_copies_open(0, s_keys_dir, RETRY_MS);
        key_copies_look(kc, holders);
        check(is_safe(kc, holders, "aged") == ages[i].safe && key_copies_pending(kc) == ages[i].pending &&
            (key_copies_trust_ends(kc) > 0) == ages[i].safe, ages[i].what);
        key_copies_close(kc);
    }
    check_messages("7. nothing was wrong", NULL);
    JSON_DECREF(holders)
}

/***************************************************************************
 *  What a look does not see
 ***************************************************************************/
PRIVATE void test_not_seen(void)
{
    json_t *holders = holders_with("a.private");
    create_keys("aged", "group-1");
    key_copies_t *kc = key_copies_open(0, s_keys_dir, RETRY_MS);
    key_copies_look(kc, holders);
    json_t *jn_copy;
    while((jn_copy = key_copies_next(kc, holders, ANSWER_MS))) {
        give_answer(kc, holders, jn_copy, json_integer(0));
        JSON_DECREF(jn_copy)
    }

    write_file(at("keys/my keys.keys"), "{}");
    write_file(at("keys/ma\xf1""ana.keys"), "{}");
    mkrdir(at("keys/my store.groups"), 0700);
    write_file(at("keys/my store.groups/g1.keys"), "{}");
    write_file(at("keys/my store.groups/g2.keys"), "{}");
    write_file(at("keys/aged.groups/ma\xf1""ana.keys"), "{}");
    key_copies_look(kc, holders);
    key_copies_look(kc, holders);
    json_t *jn_texts = key_copies_not_seen(kc);
    check(json_array_size(jn_texts) == 4 && has_text(jn_texts, "my keys.keys has a name") &&
        has_text(jn_texts, "ma?ana.keys has a name") && has_text(jn_texts, "my store.groups has a name") &&
        has_text(jn_texts, "(files of keys: 2)") && has_text(jn_texts, "aged.groups/ma?ana.keys"),
        "8. the names that no command takes, a directory of groups once");
    JSON_DECREF(jn_texts)
    check_messages("8. each one is said once", "No command takes the name", "No command takes the name",
        "No command takes the name", "No command takes the name", NULL);
    unlink(at("keys/my keys.keys"));
    unlink(at("keys/ma\xf1""ana.keys"));
    rmrdir(at("keys/my store.groups"));
    unlink(at("keys/aged.groups/ma\xf1""ana.keys"));
    key_copies_look(kc, holders);
    jn_texts = key_copies_not_seen(kc);
    check(json_array_size(jn_texts) == 0, "8. and they are not said when they are gone");
    JSON_DECREF(jn_texts)

    json_t *jn_dirs = key_copies_groups_dirs(kc);
    check(json_array_size(jn_dirs) == 1, "9. a directory of groups to watch");
    JSON_DECREF(jn_dirs)
    create_keys("new", "");
    key_copies_look(kc, holders);
    check_messages("9. nothing is wrong yet", NULL);
    rename(at("keys"), at("keys.moved"));
    write_file(at("keys"), "");
    check(key_copies_look(kc, holders) == -1 && key_copies_look(kc, holders) == -1 &&
        key_copies_unread(kc, "aged", "") && key_copies_unread(kc, "aged", NULL) && key_copies_unread(kc, "aged", "group-1"),
        "9. a directory that cannot be read");
    check(is_safe(kc, holders, "aged") && count_of(kc, holders, "aged", "files") == 2, "9. the keys are the ones of before");
    check(!key_copies_groups_dirs(kc), "9. nobody knows what there is to watch");
    check(!key_copies_next(kc, holders, ANSWER_MS) && key_copies_deadline(kc) == 0, "9. no copy goes");
    jn_texts = key_copies_not_seen(kc);
    check(has_text(jn_texts, "cannot be read"), "9. it is said");
    JSON_DECREF(jn_texts)
    check_messages("9. in the log once", "Cannot read files of keys of the stores", NULL);
    unlink(at("keys"));
    rename(at("keys.moved"), at("keys"));
    check(key_copies_look(kc, holders) == 0 && key_copies_pending(kc), "9. it is read again, and the copy that waited goes");

    /*
     *  With `r` and no `x` the names are read, and nothing of the files
     */
    const char *dirs[] = {"keys", "keys/aged.groups", 0};
    for(int i = 0; dirs[i]; i++) {
        if(geteuid() == 0) {
            printf("skip 9. %s with no permission to look at its files: root looks at them\n", dirs[i]);
            continue;
        }
        chmod(at(dirs[i]), 0600);
        check(key_copies_look(kc, holders) == -1 && key_copies_look(kc, holders) == -1 &&
            key_copies_unread(kc, "aged", "group-1") && key_copies_unread(kc, "aged", "") == (i == 0), dirs[i]);
        json_t *jn_deleted = key_copies_rows(kc, holders, "aged", TRUE);
        check(json_array_size(jn_deleted) == 0 && is_safe(kc, holders, "aged") &&
            count_of(kc, holders, "aged", "files") == 2, "9. its files are not files deleted");
        JSON_DECREF(jn_deleted)
        chmod(at(dirs[i]), 0700);
        check(key_copies_look(kc, holders) == 0, "9. and they are read again");
        check_messages("9. in the log once too", "Cannot read files of keys of the stores", NULL);
    }

    /*
     *  One file that cannot be read: the copies of the others go
     */
    for(int i = 0; i < 2; i++) {
        const char *what = i == 0? "9. a link to a disk that is not there" : "9. a file with no permission to read it";
        const char *name = i == 0? "linked" : "closed";
        char file[NAME_MAX];
        snprintf(file, sizeof(file), "keys/%s.keys", name);
        if(i == 1 && geteuid() == 0) {
            printf("skip %s: root reads it\n", what);
            continue;
        }
        create_keys(i == 0? "other-1" : "other-2", "");
        if(i == 0) {
            check(symlink(at("disk/linked.keys"), at(file)) == 0, what);
        } else {
            create_keys(name, "");
            chmod(at(file), 0);
        }
        check(key_copies_look(kc, holders) == -1 && key_copies_look(kc, holders) == -1 && key_copies_unread(kc, name, "") &&
            !key_copies_unread(kc, "aged", ""), what);
        check(count_of(kc, holders, name, "not_safe") == 1 && count_of(kc, holders, name, "not_read") == 1 &&
            count_of(kc, holders, name, "not_loaded") == 0 && count_of(kc, holders, name, "deleted") == 0,
            "9. it has no safe copy, and the cause is that it is not read");
        json_t *jn_copy;
        int copies = 0;
        while((jn_copy = key_copies_next(kc, holders, ANSWER_MS)) != NULL) {
            check(strcmp(json_string_value(json_object_get(jn_copy, "name")), name) != 0, "9. a copy of another file goes");
            give_answer(kc, holders, jn_copy, json_integer(0));
            JSON_DECREF(jn_copy)
            copies++;
        }
        check(copies > 0 && !key_copies_pending(kc), "9. the copies of the others go");
        jn_texts = key_copies_not_seen(kc);
        check(json_array_size(jn_texts) == 1 && has_text(jn_texts, file), "9. it is said, with its path");
        JSON_DECREF(jn_texts)
        check_messages("9. and in the log once", "Cannot read files of keys of the stores", NULL);

        if(i == 0) {
            mkrdir(at("disk"), 0700);
            json_t *jn_info = tranger2_keys_file_create(0, at("disk/linked.keys"));
            JSON_DECREF(jn_info)
        } else {
            chmod(at(file), 0600);
        }
        check(key_copies_look(kc, holders) == 0 && !key_copies_unread(kc, name, "") && key_copies_pending(kc),
            "9. it can be read: its copy goes");
        jn_copy = key_copies_next(kc, holders, ANSWER_MS);
        check(jn_copy && give_answer(kc, holders, jn_copy, json_integer(0)) == 0 && is_safe(kc, holders, name), "9. and it is safe");
        JSON_DECREF(jn_copy)
        check_messages("9. nothing else was wrong", NULL);
    }

    write_file(at("keys/broken.keys"), "{}");
    key_copies_look(kc, holders);
    check(count_of(kc, holders, "broken", "not_safe") == 1 && count_of(kc, holders, "broken", "not_loaded") == 1 &&
        count_of(kc, holders, "aged", "not_loaded") == 0, "10. a file that does not load: nobody can make a copy of it");
    s_n_msgs = 0;       // what timeranger2 says of the file
    unlink(at("keys/broken.keys"));
    key_copies_look(kc, holders);
    check_messages("10. a file that goes with no delete-store-key", "A file of keys is not there", NULL);
    key_copies_close(kc);
    JSON_DECREF(holders)
}

/***************************************************************************
 *  Has this name, or path, this user?
 ***************************************************************************/
PRIVATE BOOL used(json_t *jn_users, const char *table, const char *key, const char *user)
{
    return has_text(json_object_get(json_object_get(jn_users, table), key), user);
}

/***************************************************************************
 *  Who names the files of keys
 ***************************************************************************/
PRIVATE void test_users(void)
{
    create_keys("users", "");
    if(symlink(at("keys"), at("linked")) < 0 || symlink(at("keys/users.keys"), at("away.keys")) < 0) {
        check(FALSE, "11. two links");
    }
    char bf[8*PATH_MAX];
    snprintf(bf, sizeof(bf), "{"
        "\"yuno\": {\"persistent_attrs_keys_file\": \"%s/secrets.keys\"},"
        "\"global\": {\"C_A.keys_file\": \"%s//users.keys\", \"b.groups_keys_dir\": \"%s/../keys/users.groups/\"},"
        "\"services\": [{\"kw\": {\"keys_file\": \"%s/linked/users.keys\"}},"
        " {\"kw\": {\"keys_file\": \"%s\"}}, {\"kw\": {\"tracks_keys_path\": \"%s/tracks.keys\"}},"
        " {\"kw\": {\"keys_file\": \"%s\"}}, {\"kw\": {\"other\": \"%s\"}}, {\"kw\": {\"keys_file\": \"relative.keys\"}}]"
        "}",
        s_keys_dir, s_keys_dir, s_keys_dir, s_root, at("away.keys"), s_keys_dir, at("elsewhere.keys"), at("nobody.keys")
    );
    json_t *jn_config = json_loads(bf, 0, 0);
    char with_slashes[PATH_MAX];
    snprintf(with_slashes, sizeof(with_slashes), "%s//keys/", s_root);
    const char *dirs[] = {s_keys_dir, with_slashes, at("linked"), 0};
    for(int i = 0; dirs[i]; i++) {
        json_t *jn_users = key_users_new(dirs[i]);
        key_users_of_config(jn_users, jn_config, "app^main");
        json_t *jn_names = json_object_get(jn_users, "names");
        check(json_object_size(jn_names) == 3 && used(jn_users, "names", "users", "app^main") &&
            used(jn_users, "names", "tracks", "app^main") &&
            json_array_size(json_object_get(jn_names, "users")) == 1,
            "11. the same file by five paths, and one of an attribute with another name");
        check(json_object_size(json_object_get(jn_users, "needs")) == 2 && used(jn_users, "needs", "users", "app^main"),
            "11. a keys_file is needed by its store");
        check(used(jn_users, "names", "secrets", "app^main") && used(jn_users, "needs", "secrets", "app^main"),
            "11. and a persistent_attrs_keys_file by the secrets that its yuno saves");
        check(used(jn_users, "outside", at("elsewhere.keys"), "app^main") &&
            used(jn_users, "outside", "relative.keys", "app^main") &&
            json_object_size(json_object_get(jn_users, "outside")) == 2,
            "11. out of the directory: only the attributes of the keys");
        JSON_DECREF(jn_users)
    }
    JSON_DECREF(jn_config)

    json_t *jn_users = key_users_new(at("no/such//dir"));
    json_t *jn_store = json_pack("{s:s, s:s, s:s, s:b}",
        "database", "x.keys",
        "keys_file", at("no//such/dir/first.keys"),
        "groups_keys_dir", "",
        "open", 1
    );
    key_users_of_store(jn_users, jn_store, "app^main");
    json_object_set_new(jn_store, "keys_file", json_string(at("no/such/dir/last.keys")));
    json_object_set_new(jn_store, "open", json_false());
    key_users_of_store(jn_users, jn_store, "app^main");
    check(used(jn_users, "needs", "first", "app^main") && used(jn_users, "names", "last", "app^main") &&
        !used(jn_users, "needs", "last", "app^main") && json_object_size(json_object_get(jn_users, "outside")) == 0,
        "12. the stores that a yuno said, with a directory that is not there yet: a closed one needs no keys");
    key_users_of_secrets(jn_users, at("no/such/dir/words.keys"), "app^main");
    key_users_of_secrets(jn_users, "", "app^other");
    check(used(jn_users, "needs", "words", "app^main") && json_object_size(json_object_get(jn_users, "needs")) == 2,
        "12. and the file of keys of its saved secrets");
    JSON_DECREF(jn_store)
    JSON_DECREF(jn_users)
    check_messages("12. nothing was wrong", NULL);
}

/***************************************************************************
 *  A file that is back, or changed, and that nobody can read, and the
 *  directory of the keys as a link to a disk that is not there
 ***************************************************************************/
PRIVATE void test_back(void)
{
    json_t *holders = holders_with("a.private");
    create_keys("back", "");
    create_keys("swap", "");
    create_keys("swap", "group-1");
    key_copies_t *kc = key_copies_open(0, s_keys_dir, RETRY_MS);
    key_copies_look(kc, holders);
    json_t *jn_copy;
    while((jn_copy = key_copies_next(kc, holders, ANSWER_MS))) {
        give_answer(kc, holders, jn_copy, json_integer(0));
        JSON_DECREF(jn_copy)
    }
    check(is_safe(kc, holders, "back") && is_safe(kc, holders, "swap"), "14. two keys with their copy");
    s_n_msgs = 0;

    rename(at("keys/back.keys"), at("back.away"));
    key_copies_look(kc, holders);
    check(count_of(kc, holders, "back", "lost") == 1, "14. one is deleted, and its holder has a copy");
    check_messages("14. with its ERROR", "A file of keys is not there", NULL);
    check(symlink(at("nodisk/back.keys"), at("keys/back.keys")) == 0, "14. a link");
    key_copies_look(kc, holders);
    check(count_of(kc, holders, "back", "lost") == 0 && count_of(kc, holders, "back", "files") == 1 &&
        count_of(kc, holders, "back", "not_read") == 1 && !is_safe(kc, holders, "back"),
        "14. it is back and cannot be read: its copies are not to be deleted, and nobody knows if they are of it");
    json_t *jn_rows = key_copies_rows(kc, holders, "back", TRUE);
    check(json_array_size(jn_rows) == 0, "14. it is not in the keys deleted");
    JSON_DECREF(jn_rows)
    unlink(at("keys/back.keys"));
    key_copies_look(kc, holders);
    check(count_of(kc, holders, "back", "lost") == 1, "14. deleted again");
    rename(at("back.away"), at("keys/back.keys"));
    check(key_copies_look(kc, holders) == 0 && count_of(kc, holders, "back", "lost") == 0 && is_safe(kc, holders, "back"),
        "14. back with the same keys: its copy is good");
    s_n_msgs = 0;

    /*
     *  Other keys in the place of the ones of the copy
     */
    int not_noted = 0;
    if(geteuid() != 0) {
        check(key_copies_by_hand(kc, "swap", "", FALSE, "usb-1", FALSE, &not_noted) == 1 && not_noted == 0, "14. a copy by hand");
        json_t *jn_info = tranger2_keys_file_create(0, at("other.keys"));
        JSON_DECREF(jn_info)
        rename(at("keys/swap.keys"), at("swap.away"));
        chmod(at("other.keys"), 0);
        rename(at("other.keys"), at("keys/swap.keys"));
        key_copies_look(kc, holders);
        check(!is_safe(kc, holders, "swap") && count_of(kc, holders, "swap", "not_safe") == 1 &&
            count_of(kc, holders, "swap", "not_read") == 1,
            "14. a file that changed and cannot be read is not safe, with a copy in its holder and one by hand");
        check(key_copies_by_hand(kc, "swap", "", FALSE, "usb-2", FALSE, &not_noted) == 0 && not_noted == 1,
            "14. nor can a person say that there is a copy of it");
        check(key_copies_by_hand(kc, "swap", "", TRUE, "usb-2", FALSE, &not_noted) == 1 && not_noted == 1,
            "14. of all its groups: the one that is not noted is said");
        check_messages("14. in the log once", "Cannot read files of keys of the stores", NULL);
        chmod(at("keys"), 0);
        key_copies_look(kc, holders);
        check(!is_safe(kc, holders, "swap"), "14. nor is it when its directory cannot be read either");
        chmod(at("keys"), 0700);
        key_copies_close(kc);
        kc = key_copies_open(0, s_keys_dir, RETRY_MS);
        key_copies_look(kc, holders);
        check(!is_safe(kc, holders, "swap"), "14. nor after a start");
        s_n_msgs = 0;
        chmod(at("keys/swap.keys"), 0600);
        rename(at("swap.away"), at("keys/swap.keys"));
        check(key_copies_look(kc, holders) == 0 && is_safe(kc, holders, "swap"), "14. with its keys again it is");
    } else {
        printf("skip 14. a file that changed and cannot be read: root reads it\n");
    }

    /*
     *  The directory
     */
    int files = count_of(kc, holders, "swap", "files");
    rename(at("keys"), at("keys.moved"));
    check(symlink(at("nodisk"), at("keys")) == 0, "14. the directory of the keys is a link to nothing");
    check(key_copies_look(kc, holders) == -1 && is_safe(kc, holders, "swap") &&
        count_of(kc, holders, "swap", "files") == files && count_of(kc, holders, "back", "lost") == 0,
        "14. its files are not files deleted");
    check_messages("14. in the log once too", "Cannot read files of keys of the stores", NULL);
    key_copies_close(kc);

    kc = key_copies_open(0, s_keys_dir, RETRY_MS);      // an agent that starts then
    key_copies_look(kc, holders);
    check(count_of(kc, holders, "the directory of the keys", "not_safe") == 1 &&
        count_of(kc, holders, "the directory of the keys", "files") == 0, "14. with no record, the directory is what is not safe");
    s_n_msgs = 0;
    key_copies_close(kc);
    unlink(at("keys"));
    rename(at("keys.moved"), at("keys"));

    /*
     *  A file that did not load is looked at again at the next start
     */
    write_file(at("keys/halfway.keys"), "{}");
    kc = key_copies_open(0, s_keys_dir, RETRY_MS);
    key_copies_look(kc, holders);
    check(count_of(kc, holders, "halfway", "not_loaded") == 1, "14. a file that does not load");
    s_n_msgs = 0;
    key_copies_look(kc, holders);
    check_messages("14. it is not said at each look", NULL);
    key_copies_close(kc);
    kc = key_copies_open(0, s_keys_dir, RETRY_MS);
    key_copies_look(kc, holders);
    check(s_n_msgs > 0, "14. it is, at each start");
    unlink(at("keys/halfway.keys"));
    key_copies_look(kc, holders);
    s_n_msgs = 0;
    key_copies_close(kc);
    JSON_DECREF(holders)
}

/***************************************************************************
 *  The directory of the keys that is under a disk that is mounted: it has old
 *  records of the same keys, deleted and with no copy made by hand
 ***************************************************************************/
PRIVATE void make_old_records(const char *from, const char *to)
{
    char dir[PATH_MAX];
    build_path(dir, sizeof(dir), from, ".copies", NULL);
    json_t *jn_record = load_json_from_file(0, dir, "late.json", 0);
    check(json_object_size(json_object_get(jn_record, "by_hand")) == 1, "16. a record with a copy by hand");
    json_object_set_new(jn_record, "by_hand", json_object());
    json_object_set_new(jn_record, "copies", json_pack("{s:{s:s}}", "box", "node_id", "of-before"));
    json_object_set_new(jn_record, "deleted_t", json_integer((json_int_t)time(NULL)));
    build_path(dir, sizeof(dir), to, ".copies", NULL);
    check(save_json_to_file(0, dir, "late.json", 0700, 0600, 0, TRUE, FALSE, jn_record) == 0, "16. an old one of the same keys");
}

/***************************************************************************
 *  What a mount does: `path` is another directory now
 ***************************************************************************/
PRIVATE void swap_directory(const char *path, const char *away, const char *in)
{
    check(rename(path, away) == 0 && rename(in, path) == 0, "16. the disk is mounted, or it is not");
}

/***************************************************************************
 *  A disk that is mounted, or not, on a directory of the keys that has records
 ***************************************************************************/
PRIVATE void test_another_disk(void)
{
    json_t *holders = json_object();
    int not_noted = 0;
    char keys_dir[PATH_MAX];
    snprintf(keys_dir, sizeof(keys_dir), "%s", at("another"));
    mkdir(keys_dir, 0700);
    json_t *jn_info = tranger2_keys_file_create(0, at("another/late.keys"));
    JSON_DECREF(jn_info)
    key_copies_t *kc = key_copies_open(0, keys_dir, RETRY_MS);
    key_copies_look(kc, holders);
    check(key_copies_by_hand(kc, "late", "", TRUE, "usb-1", FALSE, &not_noted) == 1 && not_noted == 0,
        "16. a copy by hand");
    key_copies_close(kc);
    make_old_records(keys_dir, at("another.under"));
    s_n_msgs = 0;

    swap_directory(keys_dir, at("another.disk"), at("another.under"));
    kc = key_copies_open(0, keys_dir, RETRY_MS);
    check(key_copies_look(kc, holders) == 0 && count_of(kc, holders, "late", "lost") == 1,
        "16. an agent starts with no disk, and the directory has old records");
    swap_directory(keys_dir, at("another.under"), at("another.disk"));
    check(key_copies_look(kc, holders) == 0 && is_safe(kc, holders, "late"), "16. the disk comes: the copy by hand is there");
    check_messages("16. in the log", "is another one", NULL);

    swap_directory(keys_dir, at("another.disk"), at("another.under"));
    key_copies_look(kc, holders);
    check(!is_safe(kc, holders, "late") && count_of(kc, holders, "late", "lost") == 1, "16. the disk goes: the keys are not there");
    swap_directory(keys_dir, at("another.under"), at("another.disk"));
    check(key_copies_look(kc, holders) == 0 && is_safe(kc, holders, "late"), "16. and it comes back: the copy by hand is there");
    check_messages("16. each time in the log", "is another one", "is another one", NULL);
    key_copies_close(kc);

    if(geteuid() == 0) {
        printf("skip 16. a record that cannot be read, or saved: root does both\n");
        JSON_DECREF(holders)
        return;
    }
    chmod(at("another/.copies/late.json"), 0);
    kc = key_copies_open(0, keys_dir, RETRY_MS);
    check(key_copies_look(kc, holders) == -1 && !is_safe(kc, holders, "late"), "16. a record cannot be read");
    json_t *jn_texts = key_copies_not_seen(kc);
    check(s_n_msgs == 1 && strstr(json_string_value(json_array_get(jn_texts, 0)), "/.copies/late.json"), "16. it says which one");
    JSON_DECREF(jn_texts)
    s_n_msgs = 0;
    chmod(at("another/.copies/late.json"), 0600);
    check(key_copies_look(kc, holders) == 0 && is_safe(kc, holders, "late"), "16. it can: the copy by hand is there");
    s_n_msgs = 0;

    chmod(at("another/.copies"), 0500);
    check(key_copies_by_hand(kc, "late", "", FALSE, "usb-2", FALSE, &not_noted) == 0 && not_noted == 1,
        "16. what a person says cannot be saved: it is not noted");
    check(s_n_msgs == 1, "16. in the log too");
    json_t *jn_row = key_copies_row(kc, holders, "late", "");
    check(json_array_size(json_object_get(jn_row, "copies")) == 1, "16. nor is it in the answer");
    JSON_DECREF(jn_row)
    check(key_copies_by_hand(kc, "late", "", FALSE, "usb-1", TRUE, &not_noted) == 0 && not_noted == 1,
        "16. nor that a copy is no more");
    chmod(at("another/.copies"), 0700);
    check(is_safe(kc, holders, "late") &&
        key_copies_by_hand(kc, "late", "", FALSE, "usb-1", TRUE, &not_noted) == 1 && not_noted == 0 &&
        !is_safe(kc, holders, "late"), "16. and it can be said again");
    s_n_msgs = 0;

    /*
     *  A command deletes the file while its record cannot be read
     */
    check(key_copies_by_hand(kc, "late", "", FALSE, "usb-3", FALSE, &not_noted) == 1, "16. one more copy by hand");
    key_copies_close(kc);
    chmod(at("another/.copies/late.json"), 0);
    kc = key_copies_open(0, keys_dir, RETRY_MS);
    key_copies_look(kc, holders);
    tranger2_keys_file_delete(0, at("another/late.keys"));
    key_copies_deleted(kc, "late", "");
    key_copies_look(kc, holders);
    chmod(at("another/.copies/late.json"), 0600);
    s_n_msgs = 0;
    check(key_copies_look(kc, holders) == 0 && count_of(kc, holders, "late", "deleted") == 1 &&
        count_of(kc, holders, "late", "lost") == 0, "16. a delete with its record not read: it is one deleted by a command");
    key_copies_close(kc);
    kc = key_copies_open(0, keys_dir, RETRY_MS);
    key_copies_look(kc, holders);
    check(count_of(kc, holders, "late", "deleted") == 1, "16. also after a start");
    key_copies_close(kc);
    JSON_DECREF(holders)
}

/***************************************************************************
 *  A disk that is mounted between two looks: nothing is written over its
 *  records until they are read
 ***************************************************************************/
PRIVATE void test_disk_between_looks(void)
{
    json_t *holders = holders_with("a.private");
    int not_noted = 0;
    char keys_dir[PATH_MAX];
    snprintf(keys_dir, sizeof(keys_dir), "%s", at("between"));
    mkdir(keys_dir, 0700);
    mkdir(at("between.disk"), 0700);
    const char *files[] = {"between/both.keys", "between.disk/both.keys"};
    for(size_t i = 0; i < ARRAY_SIZE(files); i++) {
        json_t *jn_info = tranger2_keys_file_create(0, at(files[i]));
        JSON_DECREF(jn_info)
    }
    key_copies_t *kc = key_copies_open(0, at("between.disk"), RETRY_MS);
    json_t *jn_nobody = json_object();
    key_copies_look(kc, jn_nobody);
    check(key_copies_by_hand(kc, "both", "", FALSE, "usb-1", FALSE, &not_noted) == 1, "17. a copy by hand of the keys of the disk");
    JSON_DECREF(jn_nobody)
    key_copies_close(kc);

    kc = key_copies_open(0, keys_dir, RETRY_MS);
    key_copies_look(kc, holders);
    json_t *jn_copy = key_copies_next(kc, holders, ANSWER_MS);
    check(jn_copy != NULL, "17. a copy goes, of the keys that are under the disk");
    s_n_msgs = 0;
    swap_directory(keys_dir, at("between.under"), at("between.disk"));
    give_answer(kc, holders, jn_copy, json_integer(0));
    JSON_DECREF(jn_copy)
    check(key_copies_by_hand(kc, "both", "", FALSE, "usb-2", FALSE, &not_noted) == 0 && not_noted == 1,
        "17. the disk comes: what a person says of the keys of before is not noted");
    check_messages("17. it is said one time", "is not read yet: nothing is written there", NULL);
    check(key_copies_look(kc, holders) == 0 && is_safe(kc, holders, "both"), "17. the copy by hand of the disk is there");
    json_t *jn_row = key_copies_row(kc, holders, "both", "");
    json_t *jn_copies = json_object_get(jn_row, "copies");
    check(json_array_size(jn_copies) == 1 &&
        strcmp(json_string_value(json_object_get(json_array_get(jn_copies, 0), "where")), "usb-1") == 0,
        "17. and only that one");
    JSON_DECREF(jn_row)
    check_messages("17. and nothing else in the log", NULL);

    /*
     *  The directory of before is there again, a command deletes its file, and
     *  the disk, whose file is lost, comes before a look
     */
    swap_directory(keys_dir, at("between.disk"), at("between.under"));
    tranger2_keys_file_delete(0, at("between/both.keys"));
    key_copies_deleted(kc, "both", "");
    swap_directory(keys_dir, at("between.under"), at("between.disk"));
    unlink(at("between/both.keys"));
    key_copies_look(kc, holders);
    check(count_of(kc, holders, "both", "lost") == 1 && count_of(kc, holders, "both", "deleted") == 0,
        "17. the delete was in the other directory: the file of the disk is lost");
    check_messages("17. with its ERROR", "A file of keys is not there", NULL);
    key_copies_close(kc);
    JSON_DECREF(holders)
}

/***************************************************************************
 *  The keys in a disk that is mounted after the agent starts: what a person
 *  said of their copies is there
 ***************************************************************************/
PRIVATE void test_late_disk(void)
{
    json_t *holders = json_object();
    char keys_dir[PATH_MAX];
    int not_noted = 0;
    snprintf(keys_dir, sizeof(keys_dir), "%s", at("late-link/keys"));
    mkdir(at("late-disk"), 0700);
    mkdir(at("late-disk/keys"), 0700);
    check(symlink(at("late-disk"), at("late-link")) == 0, "15. the disk, by a link");
    const char *files[] = {"late-disk/keys/late.keys", "late-disk/keys/dead.keys"};
    for(size_t i = 0; i < ARRAY_SIZE(files); i++) {
        json_t *jn_info = tranger2_keys_file_create(0, at(files[i]));
        JSON_DECREF(jn_info)
    }
    key_copies_t *kc = key_copies_open(0, keys_dir, RETRY_MS);
    key_copies_look(kc, holders);
    check(key_copies_by_hand(kc, "late", "", FALSE, "usb-1", FALSE, &not_noted) == 1 &&
        key_copies_by_hand(kc, "dead", "", FALSE, "usb-1", FALSE, &not_noted) == 1, "15. two copies by hand");
    unlink(at("late-disk/keys/dead.keys"));
    key_copies_look(kc, holders);
    check(is_safe(kc, holders, "late") && count_of(kc, holders, "dead", "lost") == 1, "15. and one of the keys deleted");
    s_n_msgs = 0;

    rename(at("late-disk"), at("late-disk.away"));
    check(key_copies_look(kc, holders) == -1 && is_safe(kc, holders, "late") &&
        count_of(kc, holders, "late", "lost") == 0, "15. the disk goes: its files are not files deleted");
    check_messages("15. in the log", "Cannot read files of keys of the stores", NULL);
    key_copies_close(kc);

    kc = key_copies_open(0, keys_dir, RETRY_MS);
    check(key_copies_look(kc, holders) == -1, "15. an agent starts with no disk");
    check_messages("15. in the log too", "Cannot read files of keys of the stores", NULL);
    rename(at("late-disk.away"), at("late-disk"));
    check(key_copies_look(kc, holders) == 0 && is_safe(kc, holders, "late"), "15. the disk comes: the copy by hand is there");
    check(count_of(kc, holders, "dead", "lost") == 1, "15. and so are the keys deleted that have a copy");
    s_n_msgs = 0;
    key_copies_close(kc);

    if(geteuid() != 0) {
        chmod(at("late-disk/keys/.copies"), 0);
        kc = key_copies_open(0, keys_dir, RETRY_MS);
        check(key_copies_look(kc, holders) == -1 && !is_safe(kc, holders, "late"), "15. what is known of the copies cannot be read");
        check_messages("15. in the log once", "Cannot read files of keys of the stores", NULL);
        chmod(at("late-disk/keys/.copies"), 0700);
        check(key_copies_look(kc, holders) == 0 && is_safe(kc, holders, "late"), "15. it can: the copy by hand is there");
        s_n_msgs = 0;
        key_copies_close(kc);
    } else {
        printf("skip 15. what is known of the copies cannot be read: root reads it\n");
    }

    mkdir(at("late-mount"), 0700);
    kc = key_copies_open(0, at("late-mount"), RETRY_MS);
    check(key_copies_look(kc, holders) == 0, "15. a disk that is mounted on the directory of the keys: it is empty");
    rmdir(at("late-mount"));
    rename(at("late-disk/keys"), at("late-mount"));
    check(key_copies_look(kc, holders) == 0 && is_safe(kc, holders, "late"), "15. the disk comes there: the copy by hand is there");
    check_messages("15. and nothing in the log", NULL);
    key_copies_close(kc);

    kc = key_copies_open(0, at("late-mount/late.keys/keys"), RETRY_MS);
    check(key_copies_look(kc, holders) == -1, "15. a file in the place of a directory of the path: nobody knows");
    check_messages("15. and it is in the log", "Cannot read files of keys of the stores", NULL);
    key_copies_close(kc);

    kc = key_copies_open(0, at("nothing/keys"), RETRY_MS);
    check(key_copies_look(kc, holders) == 0, "15. a directory that is in no place has no keys, and it is no error");
    check_messages("15. nor in the log", NULL);
    key_copies_close(kc);
    JSON_DECREF(holders)
}

/***************************************************************************
 *  In the holder: a delete that cannot delete everything says it
 ***************************************************************************/
PRIVATE void test_held(void)
{
    json_t *jn_public = tranger2_wrap_public_key(0, at("a.private"));
    key_copies_t *kc = key_copies_open(0, s_keys_dir, RETRY_MS);
    const char *files[][2] = {{"", "keys/aged.keys"}, {"group-1", "keys/aged.groups/group-1.keys"}};
    for(size_t i = 0; i < ARRAY_SIZE(files); i++) {
        json_t *jn_held = json_pack("{s:s, s:s, s:s, s:s, s:o}",
            "node_id", NODE_ID,
            "hostname", "node-box",
            "name", "aged",
            "group", files[i][0],
            "wrapped", tranger2_keys_file_wrap(0, at(files[i][1]), jn_public)
        );
        char fingerprint[NAME_MAX];
        char why[256] = "";
        check(held_key_keep(kc, at("a.private"), jn_held, fingerprint, sizeof(fingerprint), why, sizeof(why)) == 0,
            "13. a copy kept for another node");
        JSON_DECREF(jn_held)
        for(char *p = fingerprint; *p; p++) {
            *p = (char)toupper((unsigned char)*p);
        }
        jn_held = held_key_load(kc, NODE_ID, "aged", files[i][0], fingerprint);
        check(jn_held != NULL, "13. a fingerprint in capitals is the same");
        JSON_DECREF(jn_held)
    }

    /*
     *  A copy of another node that does not open: a WARNING, it is not of here
     */
    json_t *jn_bad = json_pack("{s:s, s:s, s:s, s:o}",
        "node_id", NODE_ID,
        "name", "aged",
        "group", "",
        "wrapped", tranger2_keys_file_wrap(0, at("keys/aged.keys"), jn_public)
    );
    json_object_set_new(json_object_get(jn_bad, "wrapped"), "data", json_string("AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"));
    char no_fingerprint[NAME_MAX];
    char why_not[256] = "";
    s_n_errors = 0;
    check(held_key_keep(kc, at("a.private"), jn_bad, no_fingerprint, sizeof(no_fingerprint), why_not, sizeof(why_not)) == -1 &&
        s_n_errors == 0, "13. a copy that does not open is not kept, with no ERROR");
    check_messages("13. and with its WARNINGs", "do not open", "is not kept", NULL);
    JSON_DECREF(jn_bad)
    JSON_DECREF(jn_public)

    const char *group_dir = at("keys/.held/" NODE_ID "/aged.groups/group-1.keys");
    int failed = 0;
    if(geteuid() != 0) {    // root deletes it all the same
        chmod(group_dir, 0500);
        check(held_keys_delete(kc, NODE_ID, "aged", &failed) == 1 && failed == 1,
            "13. one is deleted, the other cannot be, and the two are said");
        check_messages("13. with its ERROR", "Cannot delete", NULL);
        chmod(group_dir, 0);
        failed = 0;
        check(held_keys_delete(kc, NODE_ID, "", &failed) == 0 && failed == 1, "13. a directory that cannot be read is said too");
        check_messages("13. with its ERROR too", "Cannot read a directory", NULL);
        chmod(group_dir, 0700);
    } else {
        printf("skip 13. a delete that cannot delete, and a directory that cannot be read: root does both\n");
    }
    failed = 0;
    check(held_keys_delete(kc, NODE_ID, "", &failed) >= 1 && failed == 0 && !is_directory(at("keys/.held/" NODE_ID)),
        "13. again, and nothing is left");
    failed = 0;
    check(held_keys_delete(kc, NODE_ID, "", &failed) == 0 && failed == 0, "13. and there is nothing to delete");
    check_messages("13. nothing else was wrong", NULL);
    key_copies_close(kc);
}

/***************************************************************************
 *  How long a look at `n` files of the keys of groups takes
 ***************************************************************************/
PRIVATE void measure(int n)
{
    json_t *holders = holders_with("a.private");
    create_keys("many", "group-0");
    json_t *jn_keys = load_json_from_file(0, at("keys/many.groups"), "group-0.keys", 0);
    for(int i = 1; i < n; i++) {
        char path[64];
        snprintf(path, sizeof(path), "keys/many.groups/group-%d.keys", i);
        json_dump_file(jn_keys, at(path), 0);
        chmod(at(path), 0600);
    }
    JSON_DECREF(jn_keys)
    key_copies_t *kc = key_copies_open(0, s_keys_dir, RETRY_MS);
    const char *what[] = {"the first look, that reads every file", "a look with nothing changed", 0};
    for(int i = 0; what[i]; i++) {
        uint64_t t = time_in_milliseconds_monotonic();
        key_copies_look(kc, holders);
        printf("%d files, %s: %d ms\n", n, what[i], (int)(time_in_milliseconds_monotonic() - t));
    }
    uint64_t t = time_in_milliseconds_monotonic();
    int not_safe = count_of(kc, holders, "many", "not_safe");
    printf("%d files, the count of the ones with no safe copy (%d): %d ms\n",
        n, not_safe, (int)(time_in_milliseconds_monotonic() - t));
    printf("%d files, memory: %d KB\n", n, (int)(get_cur_system_memory()/1024));
    key_copies_close(kc);
    JSON_DECREF(holders)
}

/***************************************************************************
 *
 ***************************************************************************/
int main(int argc, char *argv[])
{
#ifndef CONFIG_HAVE_OPENSSL
    printf("%s: SKIP (a wrap of keys needs OpenSSL)\n", APP);
    return 0;
#endif
    gbmem_setup(512*1024*1024L, 4*1024*1024*1024L);     // as the agent
    sys_malloc_fn_t malloc_func;
    sys_free_fn_t free_func;
    gbmem_get_json_allocators(&malloc_func, &free_func);
    json_set_alloc_funcs(malloc_func, free_func);
    gobj_start_up(argc, argv, NULL, NULL, NULL, NULL, NULL, NULL);
    gobj_log_add_handler("stdout", "stdout", LOG_OPT_UP_WARNING, 0);
    gobj_log_register_handler("note_messages", 0, note_messages, 0);
    gobj_log_add_handler("note_messages", "note_messages", LOG_OPT_ALL, 0);

    if(!mkdtemp(s_root)) {
        printf("FAIL cannot make %s\n", s_root);
        return -1;
    }
    snprintf(s_keys_dir, sizeof(s_keys_dir), "%s/keys", s_root);
    mkrdir(s_keys_dir, 0700);

    if(argc > 1) {
        measure(atoi(argv[1]));
    } else {
        test_answers();
        test_deleted();
        test_ages();
        test_not_seen();
        test_users();
        test_held();
        test_back();
        test_late_disk();
    test_another_disk();
    test_disk_between_looks();
    }
    rmrdir(s_root);

    gobj_end();
    if(get_cur_system_memory() != 0) {
        printf("FAIL system memory not free: %lu\n", (unsigned long)get_cur_system_memory());
        print_track_mem();
        global_result = -1;
    }
    printf("\n%s: %s\n", APP, global_result == 0? "PASS" : "FAIL");
    return global_result == 0? 0 : -1;
}
