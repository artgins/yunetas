/****************************************************************************
 *          test_cipher_records.c
 *
 *  Encryption at rest: a store that was given keys (tranger2_set_keys())
 *  writes each record as a frame, and its md2 row carries
 *  sf_cipher_record.
 *
 *      1. a master with keys appends: the content file holds no text of
 *         the records, each one is 32 bytes larger, the rows carry the
 *         flag, and the master reads them back. Also after a restart
 *         with the keys. The append of a text
 *         (tranger2_append_record_text()) writes a frame too.
 *      2. the restart WITHOUT the keys: no record is read (a CRITICAL,
 *         and the load of the key stops), and an append is refused, because the store kept its
 *         marker. No plain record is written.
 *      3. another key under the same version: no record is read.
 *      4. a frame copied over another one of its file: the one at the
 *         wrong place does not verify, and the load of the key stops
 *         there.
 *      5. a store of plain records that gets keys: old and new records
 *         are read; without keys the plain ones are still read. Then
 *         the rotation: a second key version writes the new records,
 *         both versions read them all, and the new one alone stops at
 *         the first record of the old one.
 *      6. the md2 torn after encrypted records: the master with keys
 *         cuts it back, and the master without keys, or with the keys of
 *         another store, does not (it cannot check the rows before it):
 *         it says that the keys are missing, not to repair the file.
 *      7. a deleted instance with its payload zeroed reads as an empty
 *         record, as a plain one does.
 *      8. keys with "encrypt" false: the old records are read and the
 *         new ones are plain again, and the marker is gone.
 *         8b. The store knows those keys all the same: other keys under
 *         the same version are refused, also for a topic created with
 *         sf_cipher_record, which encrypts in that store. When what it
 *         knows cannot be written, the marker stays and the store goes
 *         on encrypting.
 *         8c. The same file in the cases of every day: left beside the
 *         marker by a crash, not written in a store that never encrypted
 *         (its keys are taken), not a json (they are refused), and read
 *         by a replica, which writes nothing.
 *      9. a bad keyring, and a key file that others can read, are
 *         refused. So is a version that is not written as its decimal
 *         digits ("01", " 2", "+3" would be other names of the versions
 *         1, 2 and 3), and a file with a version written twice.
 *     10. plain records whose rows carry the flag (a topic created with
 *         sf_cipher_record up to 7.35.0, when the flag did nothing) are
 *         read as the plain records they are.
 *     11. the files of keys of the keeper: tranger2_keys_file_create()
 *         makes a file 0600 and never replaces one; after
 *         tranger2_keys_file_rotate() the store goes on with its key
 *         until it reads the file again, and then writes with the new
 *         one and reads the records of both; a file that is no keyring
 *         is left as it is.
 *     12. a topic whose directory was renamed (its topic_desc.json keeps
 *         its name, as after tranger2_backup_topic()): its records are
 *         read, what is appended to it is read too, and its torn md2 is
 *         cut back. The frames are bound to the name of topic_desc.json
 *         in the append, in the read and in the check of the torn tail.
 *     13. many keys written in turn (each one its file, and its data
 *         key): the cache of the data keys grows with them, and every
 *         record is read back, in the same handle and after a restart.
 *     14. the times of the row are authenticated with the record: a row
 *         whose __t__ or __tm__ was changed in the md2 file names a
 *         frame that does not verify, and the load of the key stops
 *         there. The flags of the row are not: a record whose user_flag
 *         was changed is read.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <signal.h>
#include <limits.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>

#include <gobj.h>
#include <kwid.h>
#include <timeranger2.h>
#include <helpers.h>
#include <yev_loop.h>
#include <testing.h>

#define APP         "test_cipher_records"
#define DATABASE    "tr_cipher_records"
#define TOPIC_NAME  "topic_cipher"
#define TOPIC_RENAMED "topic_cipher_renamed"
#define MANY_KEYS   300
#define DAY1        946684800   // 2000-01-01
#define ROW         32          // sizeof(md2_record_t)
#define TORN        13          // the bytes of the torn row
#define OVERHEAD    32          // header, nonce and tag of a frame
#define MARK        "PLAINTEXT-MARK"

#define KEY_1       "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f"
#define KEY_1_BAD   "ff0102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f"
#define KEY_2       "202122232425262728292a2b2c2d2e2f303132333435363738393a3b3c3d3e3f"

#define MSG_CUT     "md2 file of the key ends in a part of a row: an append that was never acknowledged was cut back"
#define MSG_NOT_READ "Cannot read the record, it is encrypted and it cannot be decrypted"
#define MSG_NOT_APPENDED "Cannot append record, it must be encrypted and it cannot be: nothing written"
#define MSG_LOAD_STOPS "Cannot load the whole history of a key of the list: the records read before the failure were handed, the list goes on with the next key"
#define MSG_NOT_CUT "md2 file of the key ends in a part of a row, and its last whole rows cannot be checked with the keys of this process: not cut, give the store its keys and open it again"
#define MSG_UNREADABLE_CACHE "md2 file of the key unreadable when its cache was built: every load of the key says load_failed"
#define MSG_NO_MARKER "Cannot write the marker of a store that encrypts: its keys are not taken, its appends are refused"
#define MSG_NO_MARKER_KEPT "Cannot write the marker of a store that encrypts: its new keys are not taken, it goes on with those it had"
#define MSG_NOT_KNOWN "Cannot write the fingerprints of the keys of the store: its marker stays, and it goes on encrypting"
#define MSG_NOT_NOTED "Cannot write the fingerprints of the keys of the store: other keys of the same version would not be refused"
#define MSG_LACKING "The keys of this store lack versions it was written with: the records of those versions are not read"
#define MSG_INSIDE "The keys of a store cannot be inside the directory of the store, its copies would carry them: refused"
#define MSG_MIN_SDK "An SDK older than this cannot open the store from now on"
#define CAUSE_NO_KEY_ROW "its content is the frame of an encrypted record, and this process has not its key (tranger2_set_keys): it cannot be checked"
#define CAUSE_BAD_TAG "the content of the row is the frame of an encrypted record, and its tag does not verify: the keys given are of another store, or the content is damaged"
#define MSG_OTHER_KEYS "These are not the keys of this store: a version of them is another key than the one it was written with. Refused"
#define MSG_BAD_MARKER "The marker of a store that encrypts has not the fingerprints of its keys: they cannot be checked, refused"
#define MSG_BAD_KEY "Bad keyring: a key is {\"<version 1..65535>\": \"<64 hex digits>\"}"

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE yev_loop_h yev_loop;
PRIVATE char path_root[PATH_MAX];
PRIVATE char path_database[PATH_MAX];
PRIVATE char got[512];

/***************************************************************
 *              Helpers
 ***************************************************************/
PRIVATE json_t *new_record(int v)
{
    return json_pack("{s:s, s:I, s:i, s:s}",
        "id", "A",
        "tm", (json_int_t)(DAY1 + v),
        "v", v,
        "text", MARK
    );
}

PRIVATE int on_record(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list,
    json_int_t rowid,
    md2_record_ex_t *md_record,
    json_t *record
)
{
    size_t ln = strlen(got);
    if(!record) {
        snprintf(got + ln, sizeof(got) - ln, "%s%s@NULL", ln? " ": "", key);
        return 0;
    }
    if(json_object_size(record) == 1) {     // only its __md_tranger__
        snprintf(got + ln, sizeof(got) - ln, "%s%s@EMPTY", ln? " ": "", key);
        JSON_DECREF(record)
        return 0;
    }
    int v = (int)kw_get_int(0, record, "v", 0, 0);
    const char *text = kw_get_str(0, record, "text", "", 0);
    snprintf(got + ln, sizeof(got) - ln, "%s%s@%d%s", ln? " ": "", key, v,
        strcmp(text, MARK) == 0? "": "?");
    JSON_DECREF(record)
    return 0;
}

PRIVATE json_t *keys(const char *key1, const char *key2, int current, int encrypt)
{
    json_t *jn_keys = json_pack("{s:b, s:{}}", "encrypt", encrypt, "keys");
    if(key1) {
        json_object_set_new(json_object_get(jn_keys, "keys"), "1", json_string(key1));
    }
    if(key2) {
        json_object_set_new(json_object_get(jn_keys, "keys"), "2", json_string(key2));
    }
    if(current) {
        json_object_set_new(jn_keys, "current", json_integer(current));
    }
    return jn_keys;
}

PRIVATE json_t *startup(json_t *jn_keys)    // owned
{
    json_t *tranger = tranger2_startup(0, json_pack("{s:s, s:s, s:b, s:i, s:s}",
        "path", path_root,
        "database", DATABASE,
        "master", 1,
        "on_critical_error", LOG_OPT_TRACE_STACK,
        "filename_mask", "%Y-%m-%d"
    ), 0);
    if(tranger && jn_keys) {
        if(tranger2_set_keys(tranger, jn_keys) < 0) {
            printf("%sERROR%s --> the keys were refused\n", On_Red BWhite, Color_Off);
        }
    } else {
        JSON_DECREF(jn_keys)
    }
    return tranger;
}

PRIVATE int append(json_t *tranger, int v)
{
    md2_record_ex_t md = {0};
    return tranger2_append_record(tranger, TOPIC_NAME, (uint64_t)(DAY1 + v), 0, &md,
        new_record(v)
    );
}

PRIVATE const char *file_path(char *path, size_t size, const char *ext)
{
    char name[NAME_MAX];
    snprintf(name, sizeof(name), "2000-01-01.%s", ext);
    build_path(path, size, path_database, TOPIC_NAME, "keys", "A", name, NULL);
    return path;
}

PRIVATE off_t file_size_of(const char *ext)
{
    char path[PATH_MAX];
    return filesize(file_path(path, sizeof(path), ext));
}

/*
 *  The content file, whole. Return is yours (gbmem), NULL on error.
 */
PRIVATE char *read_content(size_t *psize)
{
    char path[PATH_MAX];
    file_path(path, sizeof(path), "json");
    off_t size = filesize(path);
    int fd = open(path, O_RDONLY|O_CLOEXEC);
    char *p = gbmem_malloc(size + 1);
    if(fd < 0 || !p || read(fd, p, size) != size) {
        printf("%sERROR%s --> cannot read %s\n", On_Red BWhite, Color_Off, path);
        if(fd >= 0) {
            close(fd);
        }
        GBMEM_FREE(p)
        return NULL;
    }
    close(fd);
    *psize = (size_t)size;
    return p;
}

PRIVATE int count_mark(void)
{
    size_t size = 0;
    char *p = read_content(&size);
    if(!p) {
        return -1;
    }
    int count = 0;
    size_t mark_len = strlen(MARK);
    for(size_t i = 0; i + mark_len <= size; i++) {
        if(memcmp(p + i, MARK, mark_len) == 0) {
            count++;
        }
    }
    gbmem_free(p);
    return count;
}

PRIVATE int expect(const char *what, const char *found, const char *expected)
{
    if(strcmp(found, expected) != 0) {
        printf("%sERROR%s --> %s: [%s], expected [%s]\n",
            On_Red BWhite, Color_Off, what, found, expected);
        return -1;
    }
    return 0;
}

PRIVATE int expect_int(const char *what, long found, long expected)
{
    if(found != expected) {
        printf("%sERROR%s --> %s: %ld, expected %ld\n",
            On_Red BWhite, Color_Off, what, found, expected);
        return -1;
    }
    return 0;
}

/*
 *  The keyless list forward of a topic: what it hands
 */
PRIVATE int check_list_of(json_t *tranger, const char *topic_name, const char *what, const char *expected)
{
    int result = 0;
    got[0] = 0;
    json_t *match_cond = json_pack("{s:I, s:b, s:I}",
        "to_rowid", (json_int_t)1000000,   // no realtime
        "backward", 0,
        "load_record_callback", (json_int_t)(uintptr_t)on_record
    );
    json_t *list = tranger2_open_list(tranger, topic_name, match_cond, json_object(), "", FALSE, "");
    if(!list) {
        printf("%sERROR%s --> %s: list REFUSED\n", On_Red BWhite, Color_Off, what);
        return -1;
    }
    result += expect(what, got, expected);
    tranger2_close_list(tranger, list);
    return result;
}

PRIVATE int check_list(json_t *tranger, const char *what, const char *expected)
{
    return check_list_of(tranger, TOPIC_NAME, what, expected);
}

/*
 *  A new store with `n` records of key A, written with `jn_keys` (owned,
 *  or NULL: plain)
 */
PRIVATE json_t *build_store(json_t *jn_keys, int n)
{
    rmrdir(path_database);
    json_t *tranger = startup(jn_keys);
    if(!tranger || !tranger2_create_topic(
            tranger, TOPIC_NAME, "id", "tm", NULL, sf_string_key,
            json_pack("{s:s, s:I, s:I, s:s}",
                "id", "", "tm", (json_int_t)0, "v", (json_int_t)0, "text", ""),
            0)) {
        printf("%sERROR%s --> cannot create the store\n", On_Red BWhite, Color_Off);
        if(tranger) {
            tranger2_shutdown(tranger);
        }
        return NULL;
    }
    for(int v = 1; v <= n; v++) {
        if(append(tranger, v) < 0) {
            printf("%sERROR%s --> the append of v %d was refused\n", On_Red BWhite, Color_Off, v);
        }
    }
    return tranger;
}

PRIVATE json_t *reopen(json_t *jn_keys)
{
    json_t *tranger = startup(jn_keys);
    if(tranger) {
        tranger2_open_topic(tranger, TOPIC_NAME, FALSE);
    }
    return tranger;
}

/*
 *  What the load of a key logs at its first record that cannot be read:
 *  the load of the key stops there, as at any record that cannot be read
 */
PRIVATE int check_not_read(json_t *tranger, const char *what, int no_key, int bad_tag)
{
    json_t *jn_info = tranger2_keys_info(tranger);
    json_t *jn_not_read = kw_get_dict(0, jn_info, "not_read", 0, 0);
    int result = expect_int(what, (long)kw_get_int(0, jn_not_read, "no_key", -1, 0), no_key);
    result += expect_int(what, (long)kw_get_int(0, jn_not_read, "bad_tag", -1, 0), bad_tag);
    JSON_DECREF(jn_info)
    return result;
}

PRIVATE json_t *not_read(void)
{
    return json_pack("[{s:s}, {s:s}]", "msg", MSG_NOT_READ, "msg", MSG_LOAD_STOPS);
}

PRIVATE json_t *store_created(void)
{
    return json_pack("[{s:s}, {s:s}, {s:s}]",
        "msg", "Creating __timeranger2__.json",
        "msg", MSG_MIN_SDK,
        "msg", "Creating topic"
    );
}

/***************************************************************************
 *  1. A master with keys: frames on disk, records read back
 ***************************************************************************/
PRIVATE int test_encrypted_store(void)
{
    int result = 0;

    set_expected_results("1. setup: a plain store, for the sizes", NULL, NULL, NULL, 0);
    json_t *tranger = build_store(NULL, 4);
    if(!tranger) {
        return -1;
    }
    tranger2_shutdown(tranger);
    off_t plain_size = file_size_of("json");
    result += expect_int("1. marks in a plain content file", count_mark(), 4);
    discard_expected_results();

    set_expected_results("1. a master with keys appends and reads", store_created(), NULL, NULL, 1);
    tranger = build_store(keys(KEY_1, NULL, 0, 1), 4);
    if(!tranger) {
        return -1;
    }
    result += check_list(tranger, "1. the list", "A@1 A@2 A@3 A@4");
    result += expect_int("1. marks in an encrypted content file", count_mark(), 0);
    /*
     *  A frame has 32 bytes more than the text, and no NUL after it
     */
    result += expect_int("1. size of the encrypted content file",
        (long)file_size_of("json"), (long)plain_size + 4*(OVERHEAD - 1));
    result += expect_int("1. size of the md2", (long)file_size_of("md2"), 4*ROW);

    json_t *jn_info = tranger2_keys_info(tranger);
    json_t *jn_expected = json_pack("{s:b, s:b, s:b, s:b, s:i, s:[i], s:{s:i, s:i}}",
        "keys", 1, "encrypt", 1, "required", 1, "reads_all", 1, "current", 1, "versions", 1,
        "not_read", "no_key", 0, "bad_tag", 0);
    result += expect_int("1. the fingerprint of the keys",
        (long)strlen(kw_get_str(0, jn_info, "fingerprint", "", 0)), 32);
    json_object_del(jn_info, "fingerprint");
    if(!json_equal(jn_info, jn_expected)) {
        printf("%sERROR%s --> 1: keys info\n", On_Red BWhite, Color_Off);
        gobj_trace_json(0, jn_info, "found");
        result += -1;
    }
    JSON_DECREF(jn_info)
    JSON_DECREF(jn_expected)

    /*
     *  The append of a text writes a frame too
     */
    md2_record_ex_t md = {0};
    const char *text = "{\"id\":\"A\",\"tm\":946684805,\"v\":5,\"text\":\"" MARK "\"}";
    if(tranger2_append_record_text(
            tranger, TOPIC_NAME, (uint64_t)(DAY1 + 5), 0, &md, text, strlen(text)) < 0) {
        printf("%sERROR%s --> 1: the append of a text was refused\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    if(!(md.system_flag & sf_cipher_record)) {
        printf("%sERROR%s --> 1: the row of the record has no sf_cipher_record\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    result += expect_int("1. marks after the append of a text", count_mark(), 0);
    result += check_list(tranger, "1. the list with the text", "A@1 A@2 A@3 A@4 A@5");
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    set_expected_results("1. the restart with the keys reads them", NULL, NULL, NULL, 1);
    tranger = reopen(keys(KEY_1, NULL, 0, 1));
    result += check_list(tranger, "1. the list after the restart", "A@1 A@2 A@3 A@4 A@5");
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    return result;
}

/***************************************************************************
 *  2. Without the keys: nothing is read, nothing is written
 ***************************************************************************/
PRIVATE int test_without_keys(void)
{
    int result = 0;

    set_expected_results("2. setup", NULL, NULL, NULL, 0);
    json_t *tranger = build_store(keys(KEY_1, NULL, 0, 1), 3);
    if(!tranger) {
        return -1;
    }
    tranger2_shutdown(tranger);
    off_t size = file_size_of("json");
    discard_expected_results();

    json_t *errors = not_read();
    json_array_append_new(errors, json_pack("{s:s}", "msg", MSG_NOT_APPENDED));
    set_expected_results("2. a master without the keys", errors, NULL, NULL, 1);
    tranger = reopen(NULL);
    result += check_list(tranger, "2. the list", "");
    result += check_not_read(tranger, "2. not read, no key", 1, 0);
    if(append(tranger, 4) == 0) {
        printf("%sERROR%s --> 2: an append with no keys was taken\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    result += expect_int("2. size of the content file", (long)file_size_of("json"), (long)size);
    result += expect_int("2. size of the md2", (long)file_size_of("md2"), 3*ROW);
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    set_expected_results("2. the keys back: read, and appended", NULL, NULL, NULL, 1);
    tranger = reopen(keys(KEY_1, NULL, 0, 1));
    if(append(tranger, 4) < 0) {
        printf("%sERROR%s --> 2: the append with the keys was refused\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    result += check_list(tranger, "2. the list with the keys", "A@1 A@2 A@3 A@4");
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    return result;
}

/***************************************************************************
 *  3. Another key under the same version
 ***************************************************************************/
PRIVATE int test_wrong_key(void)
{
    int result = 0;

    set_expected_results("3. setup", NULL, NULL, NULL, 0);
    json_t *tranger = build_store(keys(KEY_1, NULL, 0, 1), 3);
    if(!tranger) {
        return -1;
    }
    tranger2_shutdown(tranger);
    discard_expected_results();

    set_expected_results("3. the store knows that they are not its keys",
        json_pack("[{s:s, s:s}, {s:s}, {s:s}, {s:s}]",
            "msg", MSG_OTHER_KEYS, "version", "1",
            "msg", MSG_NOT_READ,
            "msg", MSG_LOAD_STOPS,
            "msg", MSG_NOT_APPENDED
        ), NULL, NULL, 1
    );
    off_t size = file_size_of("json");
    tranger = reopen(NULL);
    result += expect_int("3. a wrong key is refused",
        tranger2_set_keys(tranger, keys(KEY_1_BAD, NULL, 0, 1)), -1);
    json_t *jn_info = tranger2_keys_info(tranger);
    result += expect_int("3. the tranger has no keys", kw_get_bool(0, jn_info, "keys", 1, 0), 0);
    JSON_DECREF(jn_info)
    result += check_list(tranger, "3. the list", "");
    result += expect_int("3. nothing is appended", append(tranger, 4), -1);
    result += expect_int("3. size of the content file", (long)file_size_of("json"), (long)size);
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    /*
     *  The good keys back, then a second version: the store learns it. From
     *  then on another key 2 is refused, alone or with the good key 1, and
     *  the keys the tranger has stay
     */
    set_expected_results("3. the versions of the store",
        json_pack("[{s:s, s:s}, {s:s, s:s}]",
            "msg", MSG_OTHER_KEYS, "version", "2",
            "msg", MSG_OTHER_KEYS, "version", "2"
        ), NULL, NULL, 1
    );
    tranger = reopen(keys(KEY_1, NULL, 0, 1));
    result += expect_int("3. appended with the good key", append(tranger, 4), 0);
    result += expect_int("3. a new version is taken",
        tranger2_set_keys(tranger, keys(KEY_1, KEY_2, 2, 1)), 0);
    result += expect_int("3. appended with the version 2", append(tranger, 5), 0);
    result += expect_int("3. another key 2 is refused",
        tranger2_set_keys(tranger, keys(KEY_1, KEY_1_BAD, 2, 1)), -1);
    result += expect_int("3. alone too",
        tranger2_set_keys(tranger, keys(NULL, KEY_1_BAD, 2, 1)), -1);
    result += expect_int("3. appended with the keys it had", append(tranger, 6), 0);
    tranger2_shutdown(tranger);
    tranger = reopen(keys(KEY_1, KEY_2, 2, 1));
    result += check_list(tranger, "3. all of them", "A@1 A@2 A@3 A@4 A@5 A@6");
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    /*
     *  The marker is not taken for good when it is not
     */
    char marker[PATH_MAX];
    build_path(marker, sizeof(marker), path_database, "__timeranger2__.encrypted", NULL);
    set_expected_results("3. a marker that does not load",
        json_pack("[{s:s}]", "msg", MSG_BAD_MARKER), NULL, NULL, 1
    );
    int fd = open(marker, O_WRONLY|O_TRUNC|O_CLOEXEC);
    if(fd < 0 || write(fd, "{}", 2) != 2) {
        printf("%sERROR%s --> 3: cannot write %s\n", On_Red BWhite, Color_Off, marker);
        result += -1;
    }
    if(fd >= 0) {
        close(fd);
    }
    tranger = startup(NULL);
    result += expect_int("3. its keys cannot be checked: refused",
        tranger2_set_keys(tranger, keys(KEY_1, KEY_2, 2, 1)), -1);
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    /*
     *  With no marker (its keys were lost, and somebody took it away to go
     *  on with new ones) the tag of each record is what says it
     */
    unlink(marker);
    set_expected_results("3. a wrong key reads nothing", not_read(), NULL, NULL, 1);
    tranger = reopen(keys(KEY_1_BAD, NULL, 0, 1));
    result += check_list(tranger, "3. the list with no marker", "");
    result += check_not_read(tranger, "3. not read, bad tag", 0, 1);
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    return result;
}

/***************************************************************************
 *  4. A frame copied to another offset of its file
 ***************************************************************************/
PRIVATE int test_moved_frame(void)
{
    int result = 0;

    set_expected_results("4. setup", NULL, NULL, NULL, 0);
    json_t *tranger = build_store(keys(KEY_1, NULL, 0, 1), 3);
    if(!tranger) {
        return -1;
    }
    tranger2_shutdown(tranger);
    discard_expected_results();

    /*
     *  The three records have the same size: the frame of the first is
     *  written over the second
     */
    size_t size = 0;
    char *p = read_content(&size);
    char path[PATH_MAX];
    file_path(path, sizeof(path), "json");
    int fd = open(path, O_WRONLY|O_CLOEXEC);
    size_t frame = size/3;
    if(!p || fd < 0 || size % 3 != 0 || pwrite(fd, p, frame, (off_t)frame) != (ssize_t)frame) {
        printf("%sERROR%s --> 4: cannot move a frame\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    if(fd >= 0) {
        close(fd);
    }
    GBMEM_FREE(p)

    set_expected_results("4. a moved frame does not verify", not_read(), NULL, NULL, 1);
    tranger = reopen(keys(KEY_1, NULL, 0, 1));
    result += check_list(tranger, "4. the list", "A@1");
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    return result;
}

/***************************************************************************
 *  5. A plain store that gets keys, and the rotation of the key
 ***************************************************************************/
PRIVATE int test_mixed_and_rotation(void)
{
    int result = 0;

    set_expected_results("5. setup", NULL, NULL, NULL, 0);
    json_t *tranger = build_store(NULL, 2);
    if(!tranger) {
        return -1;
    }
    tranger2_shutdown(tranger);
    discard_expected_results();

    set_expected_results("5. a plain store gets keys",
        json_pack("[{s:s}]", "msg", MSG_MIN_SDK), NULL, NULL, 1);
    tranger = reopen(keys(KEY_1, NULL, 0, 1));
    result += (append(tranger, 3) < 0)? -1: 0;
    result += (append(tranger, 4) < 0)? -1: 0;
    result += check_list(tranger, "5. plain and encrypted", "A@1 A@2 A@3 A@4");
    result += expect_int("5. marks: the two plain records", count_mark(), 2);
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    set_expected_results("5. the rotation: version 2 writes, both read", NULL, NULL, NULL, 1);
    tranger = reopen(keys(KEY_1, KEY_2, 2, 1));
    result += (append(tranger, 5) < 0)? -1: 0;
    result += check_list(tranger, "5. two versions", "A@1 A@2 A@3 A@4 A@5");
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    json_t *jn_said = not_read();
    json_array_insert_new(jn_said, 0, json_pack("{s:s}",
        "msg", "The keys of this store lack versions it was written with: the records of those versions are not read"
    ));
    set_expected_results("5. version 2 alone reads its own and the plain ones",
        jn_said, NULL, NULL, 1);
    tranger = reopen(keys(NULL, KEY_2, 0, 1));
    result += check_list(tranger, "5. version 2 alone", "A@1 A@2");
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    return result;
}

/***************************************************************************
 *  6. A torn md2 after encrypted records
 ***************************************************************************/
PRIVATE int test_torn_md2(void)
{
    int result = 0;
    char path[PATH_MAX];
    file_path(path, sizeof(path), "md2");

    set_expected_results("6. setup", NULL, NULL, NULL, 0);
    json_t *tranger = build_store(keys(KEY_1, NULL, 0, 1), 4);
    if(!tranger) {
        return -1;
    }
    tranger2_shutdown(tranger);
    discard_expected_results();

    if(truncate(path, 3*ROW + TORN) < 0) {
        printf("%sERROR%s --> cannot tear %s\n", On_Red BWhite, Color_Off, path);
        return -1;
    }

    /*
     *  Without the keys the rows before the torn one cannot be checked:
     *  the file is not cut
     */
    set_expected_results("6. a master without the keys does not cut",
        json_pack("[{s:s, s:s, s:i}, {s:s}]",
            "msg", MSG_NOT_CUT, "cause", CAUSE_NO_KEY_ROW, "md2_size", 3*ROW + TORN,
            "msg", MSG_UNREADABLE_CACHE
        ), NULL, NULL, 1
    );
    tranger = reopen(NULL);
    tranger2_shutdown(tranger);
    result += test_json(NULL);
    result += expect_int("6. md2 size, not cut", (long)file_size_of("md2"), 3*ROW + TORN);

    /*
     *  With its marker the store refuses the keys of another one (case 3)
     */
    char marker[PATH_MAX];
    build_path(marker, sizeof(marker), path_database, "__timeranger2__.encrypted", NULL);
    unlink(marker);
    set_expected_results("6. nor a master with the keys of another store",
        json_pack("[{s:s, s:s, s:i}, {s:s}]",
            "msg", MSG_NOT_CUT, "cause", CAUSE_BAD_TAG, "md2_size", 3*ROW + TORN,
            "msg", MSG_UNREADABLE_CACHE
        ), NULL, NULL, 1
    );
    tranger = reopen(keys(KEY_1_BAD, NULL, 0, 1));
    tranger2_shutdown(tranger);
    result += test_json(NULL);
    result += expect_int("6. md2 size, not cut either", (long)file_size_of("md2"), 3*ROW + TORN);

    unlink(marker);     // it has the wrong keys now
    set_expected_results("6. the master with the keys cuts the torn row back",
        json_pack("[{s:s, s:s, s:s, s:i, s:i}]",
            "msg", MSG_CUT,
            "key", "A",
            "file_id", "2000-01-01",
            "old_size", 3*ROW + TORN,
            "new_size", 3*ROW
        ), NULL, NULL, 1
    );
    tranger = reopen(keys(KEY_1, NULL, 0, 1));
    result += test_json(NULL);

    set_expected_results("6. the key loads", NULL, NULL, NULL, 1);
    result += expect_int("6. md2 size, cut", (long)file_size_of("md2"), 3*ROW);
    result += check_list(tranger, "6. the list", "A@1 A@2 A@3");
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    return result;
}

/***************************************************************************
 *  7. A deleted instance with its payload zeroed
 ***************************************************************************/
PRIVATE int test_deleted_instance(void)
{
    int result = 0;

    set_expected_results("7. a zeroed payload", store_created(), NULL, NULL, 1);
    json_t *tranger = build_store(keys(KEY_1, NULL, 0, 1), 3);
    if(!tranger) {
        return -1;
    }
    if(tranger2_delete_instance(tranger, TOPIC_NAME, "A", (uint64_t)(DAY1 + 2), 2, TRUE) < 0) {
        printf("%sERROR%s --> 7: delete_instance failed\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    tranger2_shutdown(tranger);
    tranger = reopen(keys(KEY_1, NULL, 0, 1));
    got[0] = 0;
    json_t *match_cond = json_pack("{s:I, s:b, s:I}",
        "to_rowid", (json_int_t)1000000,
        "backward", 0,
        "load_record_callback", (json_int_t)(uintptr_t)on_record
    );
    json_t *list = tranger2_open_list(tranger, TOPIC_NAME, match_cond, json_object(), "", FALSE, "");
    if(list) {
        tranger2_close_list(tranger, list);
    }
    if(strcmp(got, "A@1 A@3") != 0 && strcmp(got, "A@1 A@EMPTY A@3") != 0) {
        printf("%sERROR%s --> 7: the list [%s]\n", On_Red BWhite, Color_Off, got);
        result += -1;
    }
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    return result;
}

/***************************************************************************
 *  8. The way back: keys that do not encrypt
 ***************************************************************************/
PRIVATE int test_way_back(void)
{
    int result = 0;
    char marker[PATH_MAX];
    build_path(marker, sizeof(marker), path_database, "__timeranger2__.encrypted", NULL);

    set_expected_results("8. setup", NULL, NULL, NULL, 0);
    json_t *tranger = build_store(keys(KEY_1, NULL, 0, 1), 2);
    if(!tranger) {
        return -1;
    }
    tranger2_shutdown(tranger);
    discard_expected_results();
    result += expect_int("8. the marker of a store that encrypts", access(marker, F_OK), 0);

    set_expected_results("8. keys that only read", NULL, NULL, NULL, 1);
    tranger = reopen(keys(KEY_1, NULL, 0, 0));
    result += (append(tranger, 3) < 0)? -1: 0;
    result += check_list(tranger, "8. the list", "A@1 A@2 A@3");
    result += expect_int("8. marks: the new record is plain", count_mark(), 1);
    result += expect_int("8. the marker is gone", access(marker, F_OK), -1);
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    return result;
}

/***************************************************************************
 *  8b. A store with keys that only read knows them. Up to 7.44.5 it did not:
 *      a lost file made again was taken, and what was written with it was
 *      lost with the good keys.
 ***************************************************************************/
PRIVATE int test_way_back_keys_known(void)
{
    int result = 0;
    char marker[PATH_MAX];
    char known[PATH_MAX];
    char in_the_way[PATH_MAX];
    char inside[PATH_MAX];
    build_path(marker, sizeof(marker), path_database, "__timeranger2__.encrypted", NULL);
    build_path(known, sizeof(known), path_database, "__timeranger2__.known_keys", NULL);
    build_path(in_the_way, sizeof(in_the_way), path_database, "__timeranger2__.known_keys.tmp", NULL);
    build_path(inside, sizeof(inside), in_the_way, "x", NULL);

    set_expected_results("8b. setup", NULL, NULL, NULL, 0);
    json_t *tranger = build_store(keys(KEY_1, NULL, 0, 1), 1);
    if(!tranger) {
        return -1;
    }
    discard_expected_results();
    result += expect_int("8b. a store that encrypts has its marker only", access(known, F_OK), -1);

    /*
     *  The way back with a disk that does not take what the store knows
     */
    set_expected_results("8b. what it knows cannot be written: the marker stays",
        json_pack("[{s:s}]", "msg", MSG_NOT_KNOWN), NULL, NULL, 1);
    mkrdir(inside, 0770);
    result += expect_int("8b. keys that only read", tranger2_set_keys(tranger, keys(KEY_1, NULL, 0, 0)), 0);
    result += expect_int("8b. the marker", access(marker, F_OK), 0);
    result += expect_int("8b. append", append(tranger, 2), 0);
    result += expect_int("8b. it goes on encrypting", count_mark(), 0);
    rmrdir(in_the_way);
    result += expect_int("8b. again", tranger2_set_keys(tranger, keys(KEY_1, NULL, 0, 0)), 0);
    result += expect_int("8b. no marker", access(marker, F_OK), -1);
    result += expect_int("8b. what it knows", access(known, F_OK), 0);
    result += expect_int("8b. append plain", append(tranger, 3), 0);
    result += expect_int("8b. a plain record", count_mark(), 1);
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    set_expected_results("8b. other keys under the same version are refused",
        json_pack("[{s:s, s:s, s:s}, {s:s, s:s, s:s}]",
            "msg", MSG_OTHER_KEYS, "version", "1", "known_by", "__timeranger2__.known_keys",
            "msg", MSG_OTHER_KEYS, "version", "1", "known_by", "__timeranger2__.known_keys"
        ), NULL, NULL, 1
    );
    tranger = startup(NULL);
    result += expect_int("8b. to read only", tranger2_set_keys(tranger, keys(KEY_1_BAD, NULL, 0, 0)), -1);
    result += expect_int("8b. to encrypt", tranger2_set_keys(tranger, keys(KEY_1_BAD, NULL, 0, 1)), -1);
    result += expect_int("8b. and no marker is left", access(marker, F_OK), -1);
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    /*
     *  It encrypts again, with a new version alone: the one that is not
     *  given is said, and it is still known after that
     */
    set_expected_results("8b. it encrypts again",
        json_pack("[{s:s}, {s:s, s:s}]",
            "msg", MSG_LACKING,
            "msg", MSG_OTHER_KEYS, "version", "1"
        ), NULL, NULL, 1
    );
    tranger = startup(keys(NULL, KEY_2, 2, 1));
    result += expect_int("8b. the marker again", access(marker, F_OK), 0);
    result += expect_int("8b. another key 1",
        tranger2_set_keys(tranger, keys(KEY_1_BAD, KEY_2, 2, 1)), -1);
    result += expect_int("8b. the good ones",
        tranger2_set_keys(tranger, keys(KEY_1, KEY_2, 2, 1)), 0);
    tranger2_open_topic(tranger, TOPIC_NAME, FALSE);
    result += expect_int("8b. append", append(tranger, 4), 0);
    result += expect_int("8b. encrypted", count_mark(), 1);
    result += check_list(tranger, "8b. the list", "A@1 A@2 A@3 A@4");
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    /*
     *  A topic that encrypts by itself, in a store that never encrypted
     */
    set_expected_results("8b. a topic with sf_cipher_record: setup", NULL, NULL, NULL, 0);
    rmrdir(path_database);
    tranger = startup(keys(KEY_1, NULL, 0, 0));
    if(!tranger || !tranger2_create_topic(
            tranger, TOPIC_NAME, "id", "tm", NULL, sf_string_key|sf_cipher_record,
            json_pack("{s:s, s:I, s:I, s:s}",
                "id", "", "tm", (json_int_t)0, "v", (json_int_t)0, "text", ""),
            0)) {
        printf("%sERROR%s --> 8b: cannot create the store\n", On_Red BWhite, Color_Off);
        return -1;
    }
    discard_expected_results();

    set_expected_results("8b. a topic with sf_cipher_record: other keys are refused",
        json_pack("[{s:s, s:s}, {s:s}]",
            "msg", MSG_OTHER_KEYS, "version", "1",
            "msg", MSG_NOT_APPENDED
        ), NULL, NULL, 1
    );
    result += expect_int("8b. append in the topic", append(tranger, 1), 0);
    result += expect_int("8b. the topic encrypts", count_mark(), 0);
    result += expect_int("8b. the store has no marker", access(marker, F_OK), -1);
    tranger2_shutdown(tranger);
    tranger = reopen(NULL);
    result += expect_int("8b. a file made again",
        tranger2_set_keys(tranger, keys(KEY_1_BAD, NULL, 0, 0)), -1);
    result += expect_int("8b. nothing is written with it", append(tranger, 2), -1);
    tranger2_shutdown(tranger);
    tranger = reopen(keys(KEY_1, NULL, 0, 0));
    result += expect_int("8b. append with the good keys", append(tranger, 2), 0);
    result += check_list(tranger, "8b. the list of the topic", "A@1 A@2");
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    return result;
}

/***************************************************************************
 *  8c. What the store knows of its keys, in the cases of every day
 ***************************************************************************/
PRIVATE int write_text(const char *path, const char *text)
{
    int fd = open(path, O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC, 0660);
    int ret = (fd >= 0 && write(fd, text, strlen(text)) == (ssize_t)strlen(text))? 0: -1;
    if(fd >= 0) {
        close(fd);
    }
    return expect_int("8c. a file is written", ret, 0);
}

PRIVATE int test_known_keys_file(void)
{
    int result = 0;
    char marker[PATH_MAX];
    char known[PATH_MAX];
    char inside[PATH_MAX];
    char in_the_way[PATH_MAX];
    char command[2*PATH_MAX + 128];
    build_path(marker, sizeof(marker), path_database, "__timeranger2__.encrypted", NULL);
    build_path(known, sizeof(known), path_database, "__timeranger2__.known_keys", NULL);
    build_path(in_the_way, sizeof(in_the_way), path_database, "__timeranger2__.known_keys.tmp", NULL);
    build_path(inside, sizeof(inside), in_the_way, "x", NULL);

    /*
     *  A crash after the file was written and before the marker went away
     */
    set_expected_results("8c. setup", NULL, NULL, NULL, 0);
    json_t *tranger = build_store(keys(KEY_1, NULL, 0, 1), 1);
    if(!tranger) {
        return -1;
    }
    tranger2_shutdown(tranger);
    discard_expected_results();
    set_expected_results("8c. a crash left the two files",
        json_pack("[{s:s, s:s}, {s:s}]",
            "msg", MSG_OTHER_KEYS, "known_by", "__timeranger2__.encrypted",
            "msg", MSG_NOT_APPENDED
        ), NULL, NULL, 1);
    snprintf(command, sizeof(command), "cp '%s' '%s'", marker, known);
    result += expect_int("8c. the two files", system(command), 0);
    tranger = reopen(NULL);
    result += expect_int("8c. other keys", tranger2_set_keys(tranger, keys(KEY_1_BAD, NULL, 0, 0)), -1);
    result += expect_int("8c. with no keys it writes nothing", append(tranger, 2), -1);
    result += expect_int("8c. the good keys", tranger2_set_keys(tranger, keys(KEY_1, NULL, 0, 0)), 0);
    result += expect_int("8c. the marker went away", access(marker, F_OK), -1);
    result += expect_int("8c. the other one is there", access(known, F_OK), 0);
    result += expect_int("8c. append plain", append(tranger, 2), 0);
    result += expect_int("8c. a plain record", count_mark(), 1);
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    /*
     *  A replica compares its keys with the file, and writes nothing
     */
    set_expected_results("8c. a replica",
        json_pack("[{s:s, s:s}]",
            "msg", MSG_OTHER_KEYS, "known_by", "__timeranger2__.known_keys"
        ), NULL, NULL, 1);
    /*
     *  With find, not `ls -a`: it lists `..` too, the directory of every
     *  test, and one that runs at the same time changes its time
     */
    snprintf(command, sizeof(command), "find '%s' -printf '%%p %%s %%m %%i %%T@ %%C@\\n' | sort | cksum > '%s/../8c.before'",
        path_database, path_database);
    result += expect_int("8c. the files of before", system(command), 0);
    json_t *replica = tranger2_startup(0, json_pack("{s:s, s:s, s:b, s:i}",
        "path", path_root, "database", DATABASE, "master", 0,
        "on_critical_error", LOG_OPT_TRACE_STACK), 0);
    result += expect_int("8c. a replica with other keys",
        tranger2_set_keys(replica, keys(KEY_1_BAD, NULL, 0, 0)), -1);
    result += expect_int("8c. a replica with a new version",
        tranger2_set_keys(replica, keys(KEY_1, KEY_2, 0, 0)), 0);
    tranger2_open_topic(replica, TOPIC_NAME, FALSE);
    result += check_list(replica, "8c. the list of the replica", "A@1 A@2");
    tranger2_shutdown(replica);
    snprintf(command, sizeof(command), "find '%s' -printf '%%p %%s %%m %%i %%T@ %%C@\\n' | sort | cksum | cmp -s - '%s/../8c.before'",
        path_database, path_database);
    result += expect_int("8c. it wrote nothing", system(command), 0);
    snprintf(command, sizeof(command), "%s/../8c.before", path_database);
    unlink(command);
    result += test_json(NULL);

    /*
     *  It cannot be read: the keys cannot be checked
     */
    set_expected_results("8c. it is not a json",
        json_pack("[{s:s, s:s}]", "msg", MSG_BAD_MARKER, "path", known), NULL, NULL, 1);
    result += write_text(known, "{\"fingerprints\"");
    tranger = startup(NULL);
    result += expect_int("8c. the keys are refused", tranger2_set_keys(tranger, keys(KEY_1, NULL, 0, 0)), -1);
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    /*
     *  It cannot be written in a store that never encrypted: its keys are
     *  taken, they are needed to read
     */
    set_expected_results("8c. a store that never encrypted: setup", NULL, NULL, NULL, 0);
    tranger = build_store(NULL, 1);
    if(!tranger) {
        return -1;
    }
    discard_expected_results();
    set_expected_results("8c. a store that never encrypted",
        json_pack("[{s:s}, {s:s}]", "msg", MSG_NOT_NOTED, "msg", MSG_MIN_SDK), NULL, NULL, 1);
    mkrdir(inside, 0770);
    result += expect_int("8c. its keys are taken", tranger2_set_keys(tranger, keys(KEY_1, NULL, 0, 0)), 0);
    result += expect_int("8c. no marker", access(marker, F_OK), -1);
    result += expect_int("8c. append", append(tranger, 2), 0);
    result += expect_int("8c. plain", count_mark(), 2);
    rmrdir(in_the_way);
    result += expect_int("8c. the same keys again", tranger2_set_keys(tranger, keys(KEY_1, NULL, 0, 0)), 0);
    result += expect_int("8c. now it is noted", access(known, F_OK), 0);
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    return result;
}

/***************************************************************************
 *  9. Keys that are refused
 ***************************************************************************/
PRIVATE int test_refused_keys(void)
{
    int result = 0;

    set_expected_results("9. setup", NULL, NULL, NULL, 0);
    json_t *tranger = build_store(NULL, 1);
    if(!tranger) {
        return -1;
    }
    discard_expected_results();

    set_expected_results("9. refused keys",
        json_pack("[{s:s}, {s:s}, {s:s}, {s:s, s:s}, {s:s, s:s}, {s:s, s:s}, {s:s}, {s:s}]",
            "msg", "Bad keyring: 'keys' must be a dict of {\"<version>\": \"<64 hex digits>\"} with a key at least",
            "msg", MSG_BAD_KEY,
            "msg", "Bad keyring: 'current' is not the version of one of its keys",
            "msg", MSG_BAD_KEY, "version", "01",
            "msg", MSG_BAD_KEY, "version", " 2",
            "msg", MSG_BAD_KEY, "version", "+3",
            "msg", "The file of keys of the store must be a file that only its owner reads (0600 or 0400): refused",
            "msg", "The file of keys of the store has a name twice"
        ), NULL, NULL, 1
    );
    if(tranger2_set_keys(tranger, json_object()) == 0) {
        result += -1;
    }
    if(tranger2_set_keys(tranger, keys("0011", NULL, 0, 1)) == 0) {
        result += -1;
    }
    if(tranger2_set_keys(tranger, keys(KEY_1, NULL, 7, 1)) == 0) {
        result += -1;
    }
    /*
     *  A version has one name: "01" beside "1" would be two keys of one
     *  version
     */
    static const char *bad_versions[] = {"01", " 2", "+3", NULL};
    for(int i = 0; bad_versions[i]; i++) {
        if(tranger2_set_keys(tranger, json_pack("{s:{s:s}}", "keys", bad_versions[i], KEY_1)) == 0) {
            printf("%sERROR%s --> 9: the version \"%s\" was taken\n", On_Red BWhite, Color_Off, bad_versions[i]);
            result += -1;
        }
    }

    char path[PATH_MAX];
    build_path(path, sizeof(path), path_root, "tr_cipher_records.keys", NULL);
    unlink(path);
    int fd = open(path, O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC, 0600);
    const char *text = "{\"keys\": {\"1\": \"" KEY_1 "\"}}";
    if(fd < 0 || write(fd, text, strlen(text)) != (ssize_t)strlen(text)) {
        printf("%sERROR%s --> 9: cannot write %s\n", On_Red BWhite, Color_Off, path);
        result += -1;
    }
    if(fd >= 0) {
        close(fd);
    }
    chmod(path, 0640);
    if(tranger2_set_keys_from_file(tranger, path) == 0) {
        result += -1;
    }

    /*
     *  A version written twice in the file: the parser would keep the last
     */
    char twice_path[PATH_MAX];
    build_path(twice_path, sizeof(twice_path), path_root, "tr_cipher_records.twice.keys", NULL);
    unlink(twice_path);
    fd = open(twice_path, O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC, 0600);
    const char *twice = "{\"keys\": {\"1\": \"" KEY_1 "\", \"1\": \"" KEY_2 "\"}}";
    if(fd < 0 || write(fd, twice, strlen(twice)) != (ssize_t)strlen(twice)) {
        printf("%sERROR%s --> 9: cannot write %s\n", On_Red BWhite, Color_Off, twice_path);
        result += -1;
    }
    if(fd >= 0) {
        close(fd);
    }
    if(tranger2_set_keys_from_file(tranger, twice_path) == 0) {
        result += -1;
    }
    unlink(twice_path);
    if(result < 0) {
        printf("%sERROR%s --> 9: bad keys were taken\n", On_Red BWhite, Color_Off);
    }
    result += test_json(NULL);

    set_expected_results("9. a key file of its owner alone is taken",
        json_pack("[{s:s}]", "msg", MSG_MIN_SDK), NULL, NULL, 1);
    chmod(path, 0600);
    if(tranger2_set_keys_from_file(tranger, path) < 0) {
        printf("%sERROR%s --> 9: the key file was refused\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    result += (append(tranger, 2) < 0)? -1: 0;
    result += check_list(tranger, "9. the list", "A@1 A@2");
    result += expect_int("9. marks: one plain record", count_mark(), 1);
    unlink(path);
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    return result;
}

/***************************************************************************
 *  10. Plain records with the flag in their rows (a topic created with
 *      sf_cipher_record up to 7.35.0, when the flag did nothing)
 ***************************************************************************/
PRIVATE int test_flagged_plain_records(void)
{
    int result = 0;

    set_expected_results("10. setup", NULL, NULL, NULL, 0);
    json_t *tranger = build_store(NULL, 2);
    if(!tranger) {
        return -1;
    }
    tranger2_shutdown(tranger);
    discard_expected_results();

    /*
     *  sf_cipher_record (0x0020) in the system flag of each row: bits 44
     *  to 59 of its __tm__, the second 8 bytes of the row, big endian
     */
    char path[PATH_MAX];
    file_path(path, sizeof(path), "md2");
    int fd = open(path, O_RDWR|O_CLOEXEC);
    for(int row = 0; row < 2 && fd >= 0; row++) {
        unsigned char byte = 0;
        off_t at = (off_t)row*ROW + 9;
        if(pread(fd, &byte, 1, at) != 1) {
            result += -1;
        }
        byte |= 0x02;
        if(pwrite(fd, &byte, 1, at) != 1) {
            result += -1;
        }
    }
    if(fd < 0 || result < 0) {
        printf("%sERROR%s --> 10: cannot flag the rows\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    if(fd >= 0) {
        close(fd);
    }

    set_expected_results("10. plain records flagged as encrypted are read", NULL, NULL, NULL, 1);
    tranger = reopen(NULL);
    result += check_list(tranger, "10. the list", "A@1 A@2");
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    return result;
}

/***************************************************************************
 *  11. The files of keys of the keeper: created, rotated, read again
 ***************************************************************************/
PRIVATE int test_keys_files(void)
{
    int result = 0;
    char path[PATH_MAX];
    build_path(path, sizeof(path), path_root, "tr_cipher_records.keeper.keys", NULL);
    unlink(path);

    set_expected_results("11. setup", NULL, NULL, NULL, 0);
    json_t *tranger = build_store(NULL, 0);
    if(!tranger) {
        return -1;
    }
    discard_expected_results();

    set_expected_results("11. a file of keys is created, and never replaced",
        json_pack("[{s:s}]", "msg", "Cannot create the file of keys, it exists"),
        NULL, NULL, 1
    );
    json_t *jn_info = tranger2_keys_file_create(0, path);
    json_t *jn_expected = json_pack("{s:i, s:[i], s:b, s:s}",
        "current", 1, "versions", 1, "encrypt", 1, "suite", "aes-256-gcm");
    /*
     *  The fingerprint of the keys: 32 hex digits, another one after a
     *  rotation, and never a key
     */
    char fp1[64];
    snprintf(fp1, sizeof(fp1), "%s", kw_get_str(0, jn_info, "fingerprint", "", 0));
    result += expect_int("11. the fingerprint of the keys", (long)strlen(fp1), 32);
    json_object_del(jn_info, "fingerprint");
    if(!json_equal(jn_info, jn_expected)) {
        printf("%sERROR%s --> 11: info of the new file\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    JSON_DECREF(jn_info)
    JSON_DECREF(jn_expected)
    struct stat st;
    if(stat(path, &st) < 0 || (st.st_mode & 07777) != 0600) {
        printf("%sERROR%s --> 11: the file is not 0600\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    off_t size = filesize(path);
    jn_info = tranger2_keys_file_create(0, path);
    if(jn_info || filesize(path) != size) {
        printf("%sERROR%s --> 11: a file that exists was replaced\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    JSON_DECREF(jn_info)
    result += test_json(NULL);

    set_expected_results("11. the store writes with the key, and with the next one after a rotation",
        json_pack("[{s:s}]", "msg", MSG_MIN_SDK), NULL, NULL, 1);
    result += (tranger2_set_keys_from_file(tranger, path) < 0)? -1: 0;
    result += (append(tranger, 1) < 0)? -1: 0;

    jn_info = tranger2_keys_file_rotate(0, path);
    jn_expected = json_pack("{s:i, s:[i, i], s:b, s:s}",
        "current", 2, "versions", 1, 2, "encrypt", 1, "suite", "aes-256-gcm");
    if(strlen(kw_get_str(0, jn_info, "fingerprint", "", 0)) != 32 ||
            strcmp(kw_get_str(0, jn_info, "fingerprint", "", 0), fp1) == 0) {
        printf("%sERROR%s --> 11: the fingerprint of the rotated keys\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    json_object_del(jn_info, "fingerprint");
    if(!json_equal(jn_info, jn_expected)) {
        printf("%sERROR%s --> 11: info of the rotated file\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    JSON_DECREF(jn_info)
    JSON_DECREF(jn_expected)
    if(stat(path, &st) < 0 || (st.st_mode & 07777) != 0600) {
        printf("%sERROR%s --> 11: the rotated file is not 0600\n", On_Red BWhite, Color_Off);
        result += -1;
    }

    /*
     *  The store goes on with the key it has until it reads the file again
     */
    result += (append(tranger, 2) < 0)? -1: 0;
    jn_info = tranger2_keys_info(tranger);
    result += expect_int("11. current before the reload", (long)kw_get_int(0, jn_info, "current", 0, 0), 1);
    JSON_DECREF(jn_info)
    result += (tranger2_set_keys_from_file(tranger, path) < 0)? -1: 0;
    jn_info = tranger2_keys_info(tranger);
    result += expect_int("11. current after the reload", (long)kw_get_int(0, jn_info, "current", 0, 0), 2);
    JSON_DECREF(jn_info)
    result += (append(tranger, 3) < 0)? -1: 0;
    result += check_list(tranger, "11. the three records", "A@1 A@2 A@3");
    result += expect_int("11. marks", count_mark(), 0);

    jn_info = tranger2_keys_file_info(0, path);
    result += expect_int("11. info: current", (long)kw_get_int(0, jn_info, "current", 0, 0), 2);
    JSON_DECREF(jn_info)
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    set_expected_results("11. a file that is no keyring is not rotated",
        json_pack("[{s:s}]", "msg", "The file of keys of the store is not json"),
        NULL, NULL, 1
    );
    char bad_path[PATH_MAX];
    build_path(bad_path, sizeof(bad_path), path_root, "tr_cipher_records.bad.keys", NULL);
    unlink(bad_path);
    int fd = open(bad_path, O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC, 0600);
    if(fd < 0 || write(fd, "not json", 8) != 8) {
        result += -1;
    }
    if(fd >= 0) {
        close(fd);
    }
    jn_info = tranger2_keys_file_rotate(0, bad_path);
    if(jn_info || filesize(bad_path) != 8) {
        printf("%sERROR%s --> 11: a bad file was rotated\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    JSON_DECREF(jn_info)
    unlink(bad_path);
    unlink(path);
    result += test_json(NULL);

    return result;
}

/***************************************************************************
 *  12. A topic whose directory was renamed
 ***************************************************************************/
PRIVATE int test_renamed_topic(void)
{
    int result = 0;
    char from[PATH_MAX];
    char to[PATH_MAX];
    char md2_path[PATH_MAX];
    build_path(from, sizeof(from), path_database, TOPIC_NAME, NULL);
    build_path(to, sizeof(to), path_database, TOPIC_RENAMED, NULL);
    build_path(md2_path, sizeof(md2_path), to, "keys", "A", "2000-01-01.md2", NULL);

    set_expected_results("12. setup", NULL, NULL, NULL, 0);
    json_t *tranger = build_store(keys(KEY_1, NULL, 0, 1), 2);
    if(!tranger) {
        return -1;
    }
    tranger2_shutdown(tranger);
    discard_expected_results();

    /*
     *  The topic_desc.json of the directory keeps the name of the topic
     */
    if(rename(from, to) < 0) {
        printf("%sERROR%s --> 12: cannot rename %s\n", On_Red BWhite, Color_Off, from);
        return -1;
    }

    set_expected_results("12. the records of a renamed topic are read, and what is appended to it",
        NULL, NULL, NULL, 1);
    tranger = startup(keys(KEY_1, NULL, 0, 1));
    tranger2_open_topic(tranger, TOPIC_RENAMED, FALSE);
    result += check_list_of(tranger, TOPIC_RENAMED, "12. the records of before", "A@1 A@2");
    for(int v = 3; v <= 4; v++) {
        md2_record_ex_t md = {0};
        if(tranger2_append_record(
                tranger, TOPIC_RENAMED, (uint64_t)(DAY1 + v), 0, &md, new_record(v)) < 0) {
            printf("%sERROR%s --> 12: the append of v %d was refused\n", On_Red BWhite, Color_Off, v);
            result += -1;
        }
    }
    result += check_list_of(tranger, TOPIC_RENAMED, "12. with the records appended after",
        "A@1 A@2 A@3 A@4");
    tranger2_shutdown(tranger);

    tranger = startup(keys(KEY_1, NULL, 0, 1));
    tranger2_open_topic(tranger, TOPIC_RENAMED, FALSE);
    result += check_list_of(tranger, TOPIC_RENAMED, "12. after a restart", "A@1 A@2 A@3 A@4");
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    /*
     *  The check of a torn md2 verifies the frames with the same name
     */
    if(truncate(md2_path, 3*ROW + TORN) < 0) {
        printf("%sERROR%s --> 12: cannot tear %s\n", On_Red BWhite, Color_Off, md2_path);
        return -1;
    }
    set_expected_results("12. the torn md2 of a renamed topic is cut back",
        json_pack("[{s:s, s:s, s:s, s:i, s:i}]",
            "msg", MSG_CUT,
            "key", "A",
            "file_id", "2000-01-01",
            "old_size", 3*ROW + TORN,
            "new_size", 3*ROW
        ), NULL, NULL, 1
    );
    tranger = startup(keys(KEY_1, NULL, 0, 1));
    tranger2_open_topic(tranger, TOPIC_RENAMED, FALSE);
    result += test_json(NULL);

    set_expected_results("12. the key loads", NULL, NULL, NULL, 1);
    result += expect_int("12. md2 size, cut", (long)filesize(md2_path), 3*ROW);
    result += check_list_of(tranger, TOPIC_RENAMED, "12. the list", "A@1 A@2 A@3");
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    return result;
}

/***************************************************************************
 *  13. Many keys in turn
 ***************************************************************************/
PRIVATE int check_many_keys(json_t *tranger, const char *what)
{
    int bad = 0;
    for(int k = 0; k < MANY_KEYS; k++) {
        char key[32];
        char expected[128];
        snprintf(key, sizeof(key), "K%03d", k);
        snprintf(expected, sizeof(expected), "%s@1 %s@2 %s@3", key, key, key);
        got[0] = 0;
        json_t *match_cond = json_pack("{s:s, s:I, s:b, s:I}",
            "key", key,
            "to_rowid", (json_int_t)1000000,   // no realtime
            "backward", 0,
            "load_record_callback", (json_int_t)(uintptr_t)on_record
        );
        json_t *list = tranger2_open_list(tranger, TOPIC_NAME, match_cond, json_object(), "", FALSE, "");
        if(list) {
            tranger2_close_list(tranger, list);
        }
        if(!list || strcmp(got, expected) != 0) {
            bad++;
        }
    }
    if(bad) {
        printf("%sERROR%s --> %s: %d keys of %d were not read back\n",
            On_Red BWhite, Color_Off, what, bad, MANY_KEYS);
        return -1;
    }
    return 0;
}

PRIVATE int test_many_keys(void)
{
    int result = 0;

    set_expected_results("13. setup", NULL, NULL, NULL, 0);
    json_t *tranger = build_store(keys(KEY_1, NULL, 0, 1), 0);
    if(!tranger) {
        return -1;
    }
    discard_expected_results();

    set_expected_results("13. many keys written in turn are read back", NULL, NULL, NULL, 1);
    for(int v = 1; v <= 3; v++) {
        for(int k = 0; k < MANY_KEYS; k++) {
            char key[32];
            snprintf(key, sizeof(key), "K%03d", k);
            md2_record_ex_t md = {0};
            if(tranger2_append_record(tranger, TOPIC_NAME, (uint64_t)(DAY1 + v), 0, &md,
                    json_pack("{s:s, s:I, s:i, s:s}",
                        "id", key, "tm", (json_int_t)(DAY1 + v), "v", v, "text", MARK)) < 0) {
                result += -1;
            }
        }
    }
    if(result < 0) {
        printf("%sERROR%s --> 13: an append was refused\n", On_Red BWhite, Color_Off);
    }
    result += check_many_keys(tranger, "13. in the handle that wrote them");
    tranger2_shutdown(tranger);

    tranger = reopen(keys(KEY_1, NULL, 0, 1));
    result += check_many_keys(tranger, "13. after a restart");
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    return result;
}

/***************************************************************************
 *  14. The times of the row are authenticated, its flags are not
 ***************************************************************************/
/*
 *  Add one second to a time of the row `rowid`: `field` is 0 for __t__ and
 *  1 for __tm__, the first two of the four big-endian fields of a row
 */
PRIVATE int change_row_time(int rowid, int field)
{
    char path[PATH_MAX];
    int fd = open(file_path(path, sizeof(path), "md2"), O_RDWR|O_CLOEXEC);
    uint64_t value = 0;
    off_t at = (off_t)((rowid - 1)*32 + field*8);
    int result = 0;
    if(fd < 0 || pread(fd, &value, sizeof(value), at) != sizeof(value)) {
        result = -1;
    } else {
        value = htonll(ntohll(value) + 1);
        if(pwrite(fd, &value, sizeof(value), at) != sizeof(value)) {
            result = -1;
        }
    }
    if(fd >= 0) {
        close(fd);
    }
    if(result < 0) {
        printf("%sERROR%s --> 14: cannot change a time of %s\n", On_Red BWhite, Color_Off, path);
    }
    return result;
}

PRIVATE int test_changed_time(void)
{
    int result = 0;

    for(int field = 0; field < 2; field++) {
        const char *what = field == 0?
            "14. a changed __t__ does not verify":
            "14. a changed __tm__ does not verify";
        set_expected_results("14. setup", NULL, NULL, NULL, 0);
        json_t *tranger = build_store(keys(KEY_1, NULL, 0, 1), 3);
        if(!tranger) {
            return -1;
        }
        tranger2_shutdown(tranger);
        discard_expected_results();

        result += change_row_time(2, field);

        set_expected_results(what, not_read(), NULL, NULL, 1);
        tranger = reopen(keys(KEY_1, NULL, 0, 1));
        result += check_list(tranger, what, "A@1");
        result += check_not_read(tranger, what, 0, 1);
        tranger2_shutdown(tranger);
        result += test_json(NULL);
    }

    set_expected_results("14. setup of the flag", NULL, NULL, NULL, 0);
    json_t *tranger = build_store(keys(KEY_1, NULL, 0, 1), 3);
    if(!tranger) {
        return -1;
    }
    discard_expected_results();

    set_expected_results("14. a changed user_flag is read", NULL, NULL, NULL, 1);
    result += tranger2_write_user_flag(tranger, TOPIC_NAME, "A", (uint64_t)(DAY1 + 2), 2, 0x0123);
    result += check_list(tranger, "14. the flag, in the same handle", "A@1 A@2 A@3");
    tranger2_shutdown(tranger);
    tranger = reopen(keys(KEY_1, NULL, 0, 1));
    result += expect_int("14. the flag was written",
        (long)tranger2_read_user_flag(tranger, TOPIC_NAME, "A", (uint64_t)(DAY1 + 2), 2), 0x0123);
    result += check_list(tranger, "14. the flag, after a restart", "A@1 A@2 A@3");
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    return result;
}

/***************************************************************************
 *  15. The marker comes before the first keys: a store whose marker cannot
 *  be written does not take them. Up to 7.44.5 it wrote encrypted records
 *  with no marker, and opened again with no keys it wrote plain ones.
 ***************************************************************************/
PRIVATE int test_marker_not_written(void)
{
    int result = 0;
    char marker[PATH_MAX];
    char in_the_way[PATH_MAX];
    char inside[PATH_MAX];
    build_path(marker, sizeof(marker), path_database, "__timeranger2__.encrypted", NULL);
    build_path(in_the_way, sizeof(in_the_way), path_database, "__timeranger2__.encrypted.tmp", NULL);
    build_path(inside, sizeof(inside), in_the_way, "x", NULL);

    set_expected_results("15. setup", NULL, NULL, NULL, 0);
    json_t *tranger = build_store(NULL, 1);
    if(!tranger) {
        return -1;
    }
    mkrdir(inside, 0770);
    discard_expected_results();

    set_expected_results("15. its marker cannot be written: the keys are not taken, the appends are refused",
        json_pack("[{s:s}, {s:s}]", "msg", MSG_NO_MARKER, "msg", MSG_NOT_APPENDED),
        NULL, NULL, 1
    );
    long size = (long)file_size_of("json");
    result += expect_int("15. set_keys", tranger2_set_keys(tranger, keys(KEY_1, NULL, 1, -1)), -1);
    result += expect_int("15. append", append(tranger, 2), -1);
    result += expect_int("15. nothing written", (long)file_size_of("json"), size);
    result += test_json(NULL);

    set_expected_results("15. it can be written: the keys are taken",
        json_pack("[{s:s}]", "msg", MSG_MIN_SDK), NULL, NULL, 1);
    rmrdir(in_the_way);
    result += expect_int("15. set_keys again", tranger2_set_keys(tranger, keys(KEY_1, NULL, 1, -1)), 0);
    result += expect_int("15. the marker", access(marker, F_OK), 0);
    result += expect_int("15. append again", append(tranger, 2), 0);
    result += expect_int("15. marks", count_mark(), 1);
    result += check_list(tranger, "15. the two records", "A@1 A@2");
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    /*
     *  The same in a store with keys that only read: it stays as it was
     */
    set_expected_results("15b. setup", NULL, NULL, NULL, 0);
    tranger = build_store(keys(KEY_1, NULL, 1, 0), 1);
    if(!tranger) {
        return -1;
    }
    mkrdir(inside, 0770);
    discard_expected_results();

    set_expected_results("15b. keys that only read, and no marker for the new ones: the store goes on as it was",
        json_pack("[{s:s}]", "msg", MSG_NO_MARKER_KEPT), NULL, NULL, 1);
    result += expect_int("15b. set_keys", tranger2_set_keys(tranger, keys(KEY_1, KEY_2, 2, 1)), -1);
    result += expect_int("15b. no marker", access(marker, F_OK), -1);
    result += expect_int("15b. append", append(tranger, 2), 0);
    result += expect_int("15b. plain, as before", count_mark(), 2);
    result += check_list(tranger, "15b. the two records", "A@1 A@2");
    tranger2_shutdown(tranger);
    result += test_json(NULL);
    rmrdir(in_the_way);

    return result;
}

/***************************************************************************
 *  16. The keys are never inside the store: its copies would carry them
 ***************************************************************************/
PRIVATE int test_keys_inside_the_store(void)
{
    int result = 0;
    char path[PATH_MAX];
    char link_path[PATH_MAX];
    char linked[PATH_MAX];
    char groups[PATH_MAX];
    build_path(path, sizeof(path), path_database, "mydb.keys", NULL);
    build_path(link_path, sizeof(link_path), path_root, "tr_cipher_records.link", NULL);
    build_path(linked, sizeof(linked), link_path, "mydb.keys", NULL);
    build_path(groups, sizeof(groups), path_database, "a", "groups", NULL);    // not made yet

    set_expected_results("16. setup", NULL, NULL, NULL, 0);
    json_t *tranger = build_store(NULL, 0);
    if(!tranger) {
        return -1;
    }
    json_t *jn_info = tranger2_keys_file_create(0, path);
    JSON_DECREF(jn_info)
    unlink(link_path);
    if(symlink(path_database, link_path) < 0) {
        result += -1;
    }
    discard_expected_results();

    set_expected_results("16. a file of keys, or the directory of the groups, inside the store: refused",
        json_pack("[{s:s}, {s:s}, {s:s}]",
            "msg", MSG_INSIDE, "msg", MSG_INSIDE, "msg", MSG_INSIDE),
        NULL, NULL, 1
    );
    result += expect_int("16. its path", tranger2_set_keys_from_file(tranger, path), -1);
    result += expect_int("16. through a link", tranger2_set_keys_from_file(tranger, linked), -1);
    result += expect_int("16. the groups", tranger2_set_groups_dir(tranger, groups, TRUE), -1);
    result += expect_int("16. no directory made", access(groups, F_OK), -1);
    tranger2_shutdown(tranger);
    result += test_json(NULL);
    unlink(link_path);

    return result;
}

/***************************************************************************
 *  17. A refused record that goes encrypted is not shown in the log: of a
 *  store that encrypts, of a topic that encrypts by itself, and of a topic
 *  that is not open (nobody knows if it encrypts). Appended as a json and
 *  as a text, whose trace is a dump that splits the mark: the log says
 *  whether the record was hidden.
 ***************************************************************************/
PRIVATE int shown_marks;
PRIVATE int hidden_records;
PRIVATE int look_for_the_mark(void *v, int priority, const char *bf, size_t len)
{
    if(strstr(bf, MARK)) {
        shown_marks++;
    }
    if(strstr(bf, "the record is not shown")) {
        hidden_records++;
    }
    return 0;
}

PRIVATE int test_refused_record_not_shown(void)
{
    #define OWN_TOPIC "own"     // created with sf_cipher_record
    const struct {
        const char *what;
        BOOL with_keys;
        BOOL encrypt;
        const char *topic_name;
        BOOL shown;
    } cases[] = {
        {"17. plain: in the log",                                   FALSE,  FALSE,  TOPIC_NAME, TRUE},
        {"17. encrypted: not in the log",                           TRUE,   TRUE,   TOPIC_NAME, FALSE},
        {"17. encrypted, no topic: not in the log",                 TRUE,   TRUE,   "no_topic", FALSE},
        {"17. a topic that encrypts by itself: not in the log",     TRUE,   FALSE,  OWN_TOPIC,  FALSE},
        {"17. the same with no keys: not in the log",               FALSE,  FALSE,  OWN_TOPIC,  FALSE},
        {"17. plain, a topic not open: not in the log",             FALSE,  FALSE,  "no_topic", FALSE},
    };
    int result = 0;
    for(size_t i = 0; i < sizeof(cases)/sizeof(cases[0]); i++) {
        set_expected_results("17. setup", NULL, NULL, NULL, 0);
        json_t *tranger = build_store(
            cases[i].with_keys? keys(KEY_1, NULL, 1, cases[i].encrypt): NULL, 0);
        if(!tranger || !tranger2_create_topic(
                tranger, OWN_TOPIC, "id", "tm", NULL, sf_string_key|sf_cipher_record,
                json_pack("{s:s, s:I, s:I, s:s}",
                    "id", "", "tm", (json_int_t)0, "v", (json_int_t)0, "text", ""),
                0)) {
            printf("%sERROR%s --> 17. cannot create the store\n", On_Red BWhite, Color_Off);
            if(tranger) {
                tranger2_shutdown(tranger);
            }
            discard_expected_results();
            return -1;
        }
        shown_marks = 0;
        hidden_records = 0;
        gobj_log_register_handler("mark", 0, look_for_the_mark, 0);
        gobj_log_add_handler("mark", "mark", LOG_OPT_ALL, 0);
        md2_record_ex_t md = {0};
        /*
         *  Refused with no master: the trace has the whole record as a json
         *  (the one of a record with no key is a dump of its first bytes)
         */
        json_object_set_new(tranger, "master", json_false());
        result += expect_int(cases[i].what,
            tranger2_append_record(tranger, cases[i].topic_name, DAY1, 0, &md, new_record(1)), -1);
        int json_hidden = hidden_records;

        json_t *record = new_record(1);
        char *text = json_dumps(record, JSON_COMPACT);
        JSON_DECREF(record)
        result += expect_int(cases[i].what,
            tranger2_append_record_text(
                tranger, cases[i].topic_name, DAY1, 0, &md, text, text? strlen(text): 0), -1);
        gbmem_free(text);
        json_object_set_new(tranger, "master", json_true());
        gobj_log_del_handler("mark");
        tranger2_shutdown(tranger);
        discard_expected_results();
        result += expect_int(cases[i].what, shown_marks > 0, cases[i].shown);
        result += expect_int(cases[i].what, json_hidden, cases[i].shown? 0: 1);
        result += expect_int(cases[i].what, hidden_records - json_hidden, cases[i].shown? 0: 1);
    }
    return result;
}

/***************************************************************************
 *  do_test
 ***************************************************************************/
PRIVATE int do_test(void)
{
    int result = 0;
    build_path(path_root, sizeof(path_root), getenv("HOME"), "tests_yuneta", NULL);
    mkrdir(path_root, 02770);
    build_path(path_database, sizeof(path_database), path_root, DATABASE, NULL);

    result += test_encrypted_store();
    result += test_without_keys();
    result += test_wrong_key();
    result += test_moved_frame();
    result += test_mixed_and_rotation();
    result += test_torn_md2();
    result += test_deleted_instance();
    result += test_way_back();
    result += test_way_back_keys_known();
    result += test_known_keys_file();
    result += test_refused_keys();
    result += test_flagged_plain_records();
    result += test_keys_files();
    result += test_renamed_topic();
    result += test_many_keys();
    result += test_changed_time();
    result += test_marker_not_written();
    result += test_keys_inside_the_store();
    result += test_refused_record_not_shown();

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
