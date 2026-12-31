/****************************************************************************
 *          test_tr_treedb_files_encrypted.c
 *
 *  The files of the `file` columns of a treedb, in a store with keys.
 *
 *      1. a file stored before the keys stays in clear and is read. The
 *         same bytes again do not write it again.
 *      2. a new file is encrypted: only `<id>.<ext>.enc` is on disk, no
 *         file under `.blobs` shows its bytes, the row says the size of the
 *         file and treedb_read_blob() gives the bytes.
 *      3. the same bytes again: the file on disk is not written again.
 *      4. a file with a changed byte, a file cut, and the file of another
 *         asset in its place are not read, and count in "not_read". The
 *         same bytes again make it good. The same for a file in clear with
 *         a changed byte, which is encrypted then.
 *         An empty file (a power cut leaves one) is made good too. A file
 *         that cannot be read now is not: nobody knows if it is good, so
 *         the bytes are refused and the file stays as it is.
 *         With the two files of an asset on disk, the encrypted one is the
 *         one that is read. The same bytes again, when it is not good,
 *         write it and take the one in clear away, once the new file and
 *         its directory are in the disk. If they cannot be synced, the file
 *         is refused and the one in clear stays.
 *      5. after a rotation of the keys the old file is read, and a new one
 *         has the new version of the key.
 *      6. with no keys nothing is stored, encrypted or in clear, and an
 *         encrypted file is not read. The files in clear are. The same bytes
 *         of an encrypted file change nothing on disk, and neither does the
 *         gc, which is refused.
 *      7. a replica with the keys reads the two.
 *      8. the way back ("encrypt" false): a new file is in clear and the
 *         encrypted ones are read. An encrypted file that cannot be read
 *         is replaced by one in clear, and it goes.
 *      9. the gc takes the bytes of an asset that nobody links, encrypted
 *         or not, and the files that no row names.
 *     10. a group for the topic of the assets: the file is of the group,
 *         and when the keys of the group are deleted it is not read, and
 *         the files of the store are. The gc and the same bytes again leave
 *         every file as it is.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <signal.h>
#include <errno.h>
#include <limits.h>
#include <fcntl.h>
#include <unistd.h>
#include <ftw.h>
#include <sys/stat.h>

#include <gobj.h>
#include <timeranger2.h>
#include <tr_treedb.h>
#include <yev_loop.h>
#include <testing.h>
#include <helpers.h>

#include "schema_sample.c"

#define APP "test_tr_treedb_files_encrypted"

/***************************************************************
 *              Constants
 ***************************************************************/
#define DATABASE    "tr_files_encrypted"
#define KEYS_DIR    "tr_files_encrypted_keys"
#define TREEDB_NAME "treedb_files"

#define PNG_OLD     "\x89PNG\r\n\x1a\n" "IHDR stored before the keys"
#define PNG_OLD_2   "\x89PNG\r\n\x1a\n" "IHDR stored before the keys, the second"
#define PNG_1       "\x89PNG\r\n\x1a\n" "IHDR stored with the keys, one"
#define PNG_2       "\x89PNG\r\n\x1a\n" "IHDR stored with the keys, two"
#define PNG_3       "\x89PNG\r\n\x1a\n" "IHDR stored after the rotation"
#define PNG_4       "\x89PNG\r\n\x1a\n" "IHDR refused, there are no keys"
#define PNG_5       "\x89PNG\r\n\x1a\n" "IHDR stored with the keys of a group"
#define PNG_6       "\x89PNG\r\n\x1a\n" "IHDR stored in the way back"
#define LEN(s)      (sizeof(s) - 1)

#define FRAME_OVERHEAD          32
#define FRAME_GROUP_OVERHEAD    40

#define NOT_ITS_BYTES "The bytes of the file are not the ones of its asset"
#define NOT_READ    "Cannot read the file, it is encrypted and it cannot be decrypted"

/***************************************************************
 *              Prototypes
 ***************************************************************/
PRIVATE void yuno_catch_signals(void);

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE yev_loop_h yev_loop;
PRIVATE char path_root[PATH_MAX];
PRIVATE char path_database[PATH_MAX];
PRIVATE char path_keys_dir[PATH_MAX];
PRIVATE char path_keys[PATH_MAX];
PRIVATE char path_groups[PATH_MAX];
PRIVATE int s_result;

/*
 *  The syncs that the store asks (--wrap=fsync), and the files that it
 *  deletes (--wrap=unlink)
 */
PRIVATE int s_fsyncs = 0;
PRIVATE int s_fsync_that_fails = 0;     // 1: the next one, 2: the one after it, 0: none
PRIVATE char s_unlinked[PATH_MAX];      // the last file deleted
PRIVATE int s_fsyncs_at_unlink = 0;     // and the syncs that there were before

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void check(BOOL ok, const char *what)
{
    if(!ok) {
        printf("%s  FAIL: %s%s\n", On_Red BWhite, what, Color_Off);
        s_result += -1;
    }
}

/***************************************************************************
 *  The syncs and the deletes of the store
 ***************************************************************************/
int __real_fsync(int fd);
int __wrap_fsync(int fd);
int __wrap_fsync(int fd)
{
    s_fsyncs++;
    if(s_fsync_that_fails && --s_fsync_that_fails == 0) {
        errno = EIO;
        return -1;
    }
    return __real_fsync(fd);
}

int __real_unlink(const char *path);
int __wrap_unlink(const char *path);
int __wrap_unlink(const char *path)
{
    snprintf(s_unlinked, sizeof(s_unlinked), "%s", path);
    s_fsyncs_at_unlink = s_fsyncs;
    return __real_unlink(path);
}

/***************************************************************************
 *  A step with the errors and warnings that it must log, and no more
 ***************************************************************************/
PRIVATE void expect(const char *step, json_t *jn_errors)
{
    set_expected_results(step, jn_errors, NULL, NULL, 1);
}

PRIVATE void expect_end(void)
{
    s_result += test_json(NULL);
}

PRIVATE const char *sha(const char *data, size_t len)
{
    static char bf[4][SHA256_HEX_LEN + 1];
    static int next;
    next = (next + 1) % 4;
    sha256_hex(data, len, bf[next], sizeof(bf[next]));
    return bf[next];
}

/***************************************************************************
 *  The two files that the bytes of an image can have
 ***************************************************************************/
PRIVATE const char *plain_path(json_t *tranger, const char *id)
{
    static char path[PATH_MAX];
    path[0] = 0;
    treedb_blob_path(tranger, id, "image/png", path, sizeof(path));
    return path;
}

PRIVATE const char *encrypted_path(json_t *tranger, const char *id)
{
    static char path[PATH_MAX + 8];
    snprintf(path, sizeof(path), "%s.enc", plain_path(tranger, id));
    return path;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *create_item(json_t *tranger, const char *id, const char *data, size_t len)
{
    gbuffer_t *gbuf = gbuffer_binary_to_base64(data, len);
    json_t *kw = json_pack("{s:s, s:s, s:s, s:s, s:{s:{s:s, s:s, s:s}}}",
        "id", id,
        "name", id,
        "image", "",
        "label_code", "",
        "__files__",
            "image",
                "content64", gbuffer_cur_rd_pointer(gbuf),
                "original_name", "image.png",
                "content_type", "image/png"
    );
    GBUFFER_DECREF(gbuf)
    return treedb_create_node(tranger, TREEDB_NAME, "items", kw);
}

PRIVATE BOOL reads(json_t *tranger, const char *data, size_t len)
{
    gbuffer_t *gbuf = treedb_read_blob(tranger, sha(data, len), "image/png");
    BOOL same = gbuf && gbuffer_leftbytes(gbuf) == len &&
        memcmp(gbuffer_cur_rd_pointer(gbuf), data, len) == 0;
    GBUFFER_DECREF(gbuf)
    return same;
}

PRIVATE treedb_blob_t found(json_t *tranger, const char *data, size_t len)
{
    return treedb_find_blob(tranger, sha(data, len), "image/png", NULL, 0);
}

PRIVATE json_int_t not_read(json_t *tranger, const char *why)
{
    json_t *info = tranger2_keys_info(tranger);
    json_int_t n = kw_get_int(0, kw_get_dict(0, info, "not_read", 0, 0), why, -1, 0);
    JSON_DECREF(info)
    return n;
}

/***************************************************************************
 *  Change one byte of a file, at `at` (from its end when it is negative)
 ***************************************************************************/
PRIVATE void change_byte(const char *path, off_t at)
{
    int fd = open(path, O_RDWR);
    off_t offset = lseek(fd, at, at < 0? SEEK_END: SEEK_SET);
    char c = 0;
    check(fd >= 0 && pread(fd, &c, 1, offset) == 1, "the byte is read");
    c ^= 1;
    check(pwrite(fd, &c, 1, offset) == 1, "the byte is changed");
    close(fd);
}

PRIVATE BOOL file_shows(const char *path, const char *text)
{
    char bf[4096];
    int fd = open(path, O_RDONLY);
    ssize_t n = fd >= 0? read(fd, bf, sizeof(bf)): -1;
    if(fd >= 0) {
        close(fd);
    }
    return n > 0 && memmem(bf, (size_t)n, text, strlen(text))? TRUE: FALSE;
}

/***************************************************************************
 *  Every file under `.blobs`, whatever its name
 ***************************************************************************/
PRIVATE int s_files;
PRIVATE int s_files_with_text;
PRIVATE const char *s_text;
PRIVATE uint64_t s_files_sum;       // of what each one is: it changes when one of them does

PRIVATE int look_at_file(const char *path, const struct stat *st, int type, struct FTW *ftw)
{
    if(type == FTW_F) {
        s_files++;
        s_files_sum += (uint64_t)st->st_ino * 31 + (uint64_t)st->st_size * 7 + (uint64_t)st->st_mtim.tv_nsec;
        if(s_text && file_shows(path, s_text)) {
            printf("  in clear: %s\n", path);
            s_files_with_text++;
        }
    }
    return 0;
}

PRIVATE void walk_files(const char *text)
{
    char blobs[PATH_MAX];
    build_path(blobs, sizeof(blobs), path_database, ".blobs", NULL);
    s_files = s_files_with_text = 0;
    s_files_sum = 0;
    s_text = text;
    check(nftw(blobs, look_at_file, 16, FTW_PHYS) == 0 && s_files > 0, "the files are walked");
}

PRIVATE void write_file(const char *path, const char *data, size_t len)
{
    int fd = newfile(path, 0660, TRUE);
    check(fd >= 0 && write(fd, data, len) == (ssize_t)len, "a file is written");
    if(fd >= 0) {
        close(fd);
    }
}

PRIVATE int first_byte(const char *path)
{
    uint8_t c = 0;
    int fd = open(path, O_RDONLY);
    if(fd < 0 || read(fd, &c, 1) != 1) {
        c = 0;
    }
    if(fd >= 0) {
        close(fd);
    }
    return c;
}

/***************************************************************************
 *  A version of the key in the header of a frame of the store: bytes 2 and 3
 ***************************************************************************/
PRIVATE int key_version(const char *path)
{
    uint8_t head[4] = {0};
    int fd = open(path, O_RDONLY);
    if(fd < 0 || read(fd, head, sizeof(head)) != (ssize_t)sizeof(head)) {
        memset(head, 0, sizeof(head));
    }
    if(fd >= 0) {
        close(fd);
    }
    return (head[2] << 8) | head[3];
}

/***************************************************************************
 *  Open the store and its treedb. What the open logs is of other tests.
 ***************************************************************************/
typedef enum {
    NO_KEYS,
    WITH_KEYS,
    WAY_BACK,           // the keys with "encrypt" false
} keys_t;

PRIVATE json_t *open_store(BOOL master, keys_t keys, const char *group)
{
    set_expected_results("open", NULL, NULL, NULL, 0);
    json_t *tranger = tranger2_startup(0, json_pack("{s:s, s:s, s:b, s:i}",
        "path", path_root,
        "database", DATABASE,
        "master", master,
        "on_critical_error", LOG_OPT_TRACE_STACK
    ), 0);
    int ret = tranger? 0: -1;
    if(ret == 0 && keys == WITH_KEYS) {
        ret = tranger2_set_keys_from_file(tranger, path_keys);
    } else if(ret == 0 && keys == WAY_BACK) {
        json_t *jn_keys = load_json_from_file(0, path_keys_dir, "store.keys", 0);
        json_object_set_new(jn_keys, "encrypt", json_false());
        ret = tranger2_set_keys(tranger, jn_keys);
    }
    if(ret == 0 && group) {
        ret = tranger2_set_groups_dir(tranger, path_groups, TRUE);
        ret += tranger2_set_topic_group(tranger, TREEDB_ASSETS_TOPIC, group);
    }
    helper_quote2doublequote(schema_sample);
    if(ret == 0 && !treedb_open_db(tranger, TREEDB_NAME, legalstring2json(schema_sample, TRUE), 0)) {
        ret = -1;
    }
    discard_expected_results();
    check(ret == 0, "the store opens");
    return tranger;
}

PRIVATE void close_store(json_t *tranger)
{
    set_expected_results("close", NULL, NULL, NULL, 0);
    treedb_close_db(tranger, TREEDB_NAME);
    tranger2_shutdown(tranger);
    discard_expected_results();
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int do_test(void)
{
    char path[PATH_MAX + 8];
    char stray[PATH_MAX + 16];
    struct stat before = {0};
    struct stat after = {0};

    build_path(path_root, sizeof(path_root), getenv("HOME"), "tests_yuneta", NULL);
    mkrdir(path_root, 02770);
    build_path(path_database, sizeof(path_database), path_root, DATABASE, NULL);
    build_path(path_keys_dir, sizeof(path_keys_dir), path_root, KEYS_DIR, NULL);
    build_path(path_keys, sizeof(path_keys), path_keys_dir, "store.keys", NULL);
    build_path(path_groups, sizeof(path_groups), path_keys_dir, "groups", NULL);
    rmrdir(path_database);
    rmrdir(path_keys_dir);
    mkrdir(path_keys_dir, 0700);

    /*-----------------------------------*
     *      Before the keys
     *-----------------------------------*/
    json_t *tranger = open_store(TRUE, NO_KEYS, NULL);
    expect("a file with no keys", NULL);
    check(create_item(tranger, "old", PNG_OLD, LEN(PNG_OLD)) != NULL, "the item 'old' is created");
    check(found(tranger, PNG_OLD, LEN(PNG_OLD)) == TREEDB_BLOB_PLAIN, "with no keys the file is in clear");
    check(reads(tranger, PNG_OLD, LEN(PNG_OLD)), "with no keys the file is read");
    check(create_item(tranger, "old-2", PNG_OLD_2, LEN(PNG_OLD_2)) != NULL, "the item 'old-2' is created");
    check(treedb_find_blob(tranger, sha(PNG_1, LEN(PNG_1)), "image/png", path, sizeof(path)) == TREEDB_BLOB_NONE &&
        strcmp(path, plain_path(tranger, sha(PNG_1, LEN(PNG_1)))) == 0, "a file that is not there says so");
    expect_end();
    close_store(tranger);

    json_t *info = tranger2_keys_file_create(0, path_keys);
    check(info != NULL, "a file of keys");
    JSON_DECREF(info)
    tranger = open_store(TRUE, WITH_KEYS, NULL);

    /*-----------------------------------*
     *      1. The old file
     *-----------------------------------*/
    expect("1. a file stored before the keys", NULL);
    check(reads(tranger, PNG_OLD, LEN(PNG_OLD)), "1. the old file is read");
    check(create_item(tranger, "old-b", PNG_OLD, LEN(PNG_OLD)) != NULL, "1. the same bytes arrive again");
    check(is_regular_file(plain_path(tranger, sha(PNG_OLD, LEN(PNG_OLD)))) &&
        !is_regular_file(encrypted_path(tranger, sha(PNG_OLD, LEN(PNG_OLD)))), "1. the old file is not written again");
    expect_end();

    /*-----------------------------------*
     *      2. A new file
     *-----------------------------------*/
    expect("2. a new file", NULL);
    const char *id_1 = "";
    char bf_1[SHA256_HEX_LEN + 1];
    snprintf(bf_1, sizeof(bf_1), "%s", sha(PNG_1, LEN(PNG_1)));
    id_1 = bf_1;
    check(create_item(tranger, "one", PNG_1, LEN(PNG_1)) != NULL, "2. the item 'one' is created");
    check(found(tranger, PNG_1, LEN(PNG_1)) == TREEDB_BLOB_ENCRYPTED, "2. the file is encrypted");
    check(!is_regular_file(plain_path(tranger, id_1)), "2. there is no file in clear");
    check(filesize(encrypted_path(tranger, id_1)) == (off_t)(LEN(PNG_1) + FRAME_OVERHEAD), "2. the file is one frame");
    check(!file_shows(encrypted_path(tranger, id_1), "stored with") &&
        !file_shows(encrypted_path(tranger, id_1), "PNG"), "2. the bytes on disk do not show the file");
    walk_files("stored with the keys");
    check(s_files_with_text == 0, "2. no file on disk shows it, whatever its name");
    walk_files("stored before the keys");
    check(s_files == 3 && s_files_with_text == 2, "2. there are the two files of before, in clear, and the new one");
    check(reads(tranger, PNG_1, LEN(PNG_1)), "2. the file is read");
    json_t *asset = treedb_get_node(tranger, TREEDB_NAME, TREEDB_ASSETS_TOPIC, id_1);
    check(kw_get_int(0, asset, "size", 0, 0) == (json_int_t)LEN(PNG_1), "2. the row says the size of the file");
    expect_end();

    /*-----------------------------------*
     *      3. The same bytes again
     *-----------------------------------*/
    expect("3. the same bytes again", NULL);
    stat(encrypted_path(tranger, id_1), &before);
    check(create_item(tranger, "one-b", PNG_1, LEN(PNG_1)) != NULL, "3. the same bytes arrive again");
    stat(encrypted_path(tranger, id_1), &after);
    check(before.st_ino == after.st_ino && before.st_mtim.tv_nsec == after.st_mtim.tv_nsec,
        "3. the file is not written again");
    expect_end();

    /*-----------------------------------*
     *      4. Files that are not good
     *-----------------------------------*/
    expect("4. files that are not good", json_pack("[{s:s},{s:s},{s:s},{s:s},{s:s}]",
        "msg", NOT_READ, "msg", NOT_READ, "msg", NOT_READ, "msg", NOT_READ, "msg", NOT_READ));
    check(create_item(tranger, "two", PNG_2, LEN(PNG_2)) != NULL, "4. the item 'two' is created");
    check(not_read(tranger, "bad_tag") == 0, "4. no read failed before");
    change_byte(encrypted_path(tranger, id_1), -20);
    check(!reads(tranger, PNG_1, LEN(PNG_1)), "4. a file with a changed byte is not read");
    check(not_read(tranger, "bad_tag") == 1, "4. the failed read counts");
    check(create_item(tranger, "one-c", PNG_1, LEN(PNG_1)) != NULL, "4. the bytes arrive again");
    check(reads(tranger, PNG_1, LEN(PNG_1)), "4. the file is good again");

    snprintf(path, sizeof(path), "%s", encrypted_path(tranger, sha(PNG_2, LEN(PNG_2))));
    check(copyfile(path, encrypted_path(tranger, id_1), 0660, TRUE) >= 0, "4. the file of 'two' in the place of 'one'");
    check(!reads(tranger, PNG_1, LEN(PNG_1)), "4. the file of another asset is not read");
    check(truncate(encrypted_path(tranger, id_1), 20) == 0, "4. the file is cut");
    check(!reads(tranger, PNG_1, LEN(PNG_1)), "4. a file that is cut is not read");
    check(create_item(tranger, "one-d", PNG_1, LEN(PNG_1)) != NULL && reads(tranger, PNG_1, LEN(PNG_1)),
        "4. the bytes arrive again, and the file is good");
    expect_end();

    expect("4. a file in clear that is not good", json_pack("[{s:s},{s:s}]",
        "msg", NOT_ITS_BYTES, "msg", NOT_ITS_BYTES));
    char bf_old_2[SHA256_HEX_LEN + 1];
    snprintf(bf_old_2, sizeof(bf_old_2), "%s", sha(PNG_OLD_2, LEN(PNG_OLD_2)));
    check(reads(tranger, PNG_OLD_2, LEN(PNG_OLD_2)), "4. the file in clear is read");
    change_byte(plain_path(tranger, bf_old_2), -3);
    check(!reads(tranger, PNG_OLD_2, LEN(PNG_OLD_2)), "4. a file in clear with a changed byte is not read");
    check(create_item(tranger, "old-2b", PNG_OLD_2, LEN(PNG_OLD_2)) != NULL && reads(tranger, PNG_OLD_2, LEN(PNG_OLD_2)),
        "4. the bytes arrive again, and the file is good");
    check(is_regular_file(encrypted_path(tranger, bf_old_2)) && !is_regular_file(plain_path(tranger, bf_old_2)),
        "4. it is encrypted, and the one in clear is gone");
    expect_end();

    expect("4. an empty file", json_pack("[{s:s}]", "msg", "File is empty or cannot be stat'ed"));
    check(truncate(encrypted_path(tranger, id_1), 0) == 0, "4. the file is empty");
    check(create_item(tranger, "one-empty", PNG_1, LEN(PNG_1)) != NULL && reads(tranger, PNG_1, LEN(PNG_1)),
        "4. the bytes arrive again, and the file is good");
    expect_end();

    /*
     *  Nobody knows if a file that is not read is good: it stays
     */
    if(geteuid() == 0) {
        printf("skip 4. a file with no permission to read it: root reads it\n");
    } else {
        for(int i = 0; i < 2; i++) {
            snprintf(path, sizeof(path), "%s",
                i == 0? encrypted_path(tranger, id_1): plain_path(tranger, sha(PNG_OLD, LEN(PNG_OLD))));
            expect("4. a file that cannot be read now", json_pack("[{s:s}]", "msg", "Cannot open file"));
            stat(path, &before);
            chmod(path, 0);
            check((i == 0? create_item(tranger, "one-f", PNG_1, LEN(PNG_1)):
                create_item(tranger, "old-1b", PNG_OLD, LEN(PNG_OLD))) == NULL,
                "4. the bytes arrive again: refused");
            chmod(path, 0660);
            stat(path, &after);
            check(before.st_ino == after.st_ino && before.st_mtim.tv_nsec == after.st_mtim.tv_nsec,
                "4. the file is the one of before");
            check(i == 0? reads(tranger, PNG_1, LEN(PNG_1)): reads(tranger, PNG_OLD, LEN(PNG_OLD)), "4. and it is good");
            expect_end();
        }
    }

    expect("4. the two files of an asset", json_pack("[{s:s},{s:s}]", "msg", NOT_READ, "msg", NOT_READ));
    write_file(plain_path(tranger, id_1), PNG_2, LEN(PNG_2));
    check(found(tranger, PNG_1, LEN(PNG_1)) == TREEDB_BLOB_ENCRYPTED && reads(tranger, PNG_1, LEN(PNG_1)),
        "4. with the two files, the encrypted one is read");
    write_file(plain_path(tranger, id_1), PNG_1, LEN(PNG_1));
    change_byte(encrypted_path(tranger, id_1), -20);
    check(!reads(tranger, PNG_1, LEN(PNG_1)), "4. also when it is not good");
    s_fsyncs = 0;
    s_unlinked[0] = 0;
    check(create_item(tranger, "one-2", PNG_1, LEN(PNG_1)) != NULL && reads(tranger, PNG_1, LEN(PNG_1)),
        "4. the bytes arrive again, and the encrypted one is good");
    check(!is_regular_file(plain_path(tranger, id_1)), "4. the one in clear is gone");
    check(strcmp(s_unlinked, plain_path(tranger, id_1)) == 0 && s_fsyncs_at_unlink == 2,
        "4. it went after the sync of the new file and of its directory");
    expect_end();

    const char *sync_errors[] = {
        "Cannot write blob file, fsync() FAILED",
        "Cannot fsync() the directory of a blob file"
    };
    for(int i = 0; i < 2; i++) {
        expect("4. the new file cannot be synced", json_pack("[{s:s},{s:s}]", "msg", NOT_READ, "msg", sync_errors[i]));
        write_file(plain_path(tranger, id_1), PNG_1, LEN(PNG_1));
        if(i == 0) {
            change_byte(encrypted_path(tranger, id_1), -20);    // the refused write leaves it as it is
        }
        s_fsync_that_fails = i + 1;
        check(create_item(tranger, i == 0? "one-3s": "one-4s", PNG_1, LEN(PNG_1)) == NULL, "4. the bytes arrive again: refused");
        check(is_regular_file(plain_path(tranger, id_1)), "4. the one in clear stays");
        s_fsync_that_fails = 0;
        expect_end();
    }
    expect("4. the new file is good, and the one in clear is there", NULL);
    check(create_item(tranger, "one-5s", PNG_1, LEN(PNG_1)) != NULL && reads(tranger, PNG_1, LEN(PNG_1)),
        "4. the bytes arrive again, and the file is good");
    unlink(plain_path(tranger, id_1));
    expect_end();
    close_store(tranger);

    /*-----------------------------------*
     *      5. The rotation
     *-----------------------------------*/
    info = tranger2_keys_file_rotate(0, path_keys);
    check(info != NULL, "5. a new version of the keys");
    JSON_DECREF(info)
    tranger = open_store(TRUE, WITH_KEYS, NULL);
    expect("5. after a rotation", NULL);
    check(create_item(tranger, "three", PNG_3, LEN(PNG_3)) != NULL, "5. the item 'three' is created");
    check(reads(tranger, PNG_1, LEN(PNG_1)) && reads(tranger, PNG_3, LEN(PNG_3)), "5. the old and the new are read");
    check(key_version(encrypted_path(tranger, id_1)) == 1 &&
        key_version(encrypted_path(tranger, sha(PNG_3, LEN(PNG_3)))) == 2, "5. each one with its version of the key");
    expect_end();
    close_store(tranger);

    /*-----------------------------------*
     *      6. With no keys
     *-----------------------------------*/
    set_expected_results("6. open with no keys", NULL, NULL, NULL, 0);
    tranger = tranger2_startup(0, json_pack("{s:s, s:s, s:b, s:i}",
        "path", path_root, "database", DATABASE, "master", 1,
        "on_critical_error", LOG_OPT_TRACE_STACK), 0);
    treedb_open_db(tranger, TREEDB_NAME, legalstring2json(schema_sample, TRUE), 0);
    check(create_item(tranger, "four", PNG_4, LEN(PNG_4)) == NULL, "6. an item with a file is refused");
    check(found(tranger, PNG_4, LEN(PNG_4)) == TREEDB_BLOB_NONE, "6. nothing is written");
    check(!reads(tranger, PNG_1, LEN(PNG_1)), "6. an encrypted file is not read");
    check(not_read(tranger, "no_key") >= 1, "6. the failed read counts");
    check(reads(tranger, PNG_OLD, LEN(PNG_OLD)), "6. a file in clear is read");
    walk_files(NULL);
    int files = s_files;
    uint64_t sum = s_files_sum;
    check(create_item(tranger, "one-3", PNG_1, LEN(PNG_1)) == NULL, "6. the bytes of an encrypted file are refused");
    json_t *collected = treedb_gc_files(tranger, TREEDB_NAME, FALSE);
    check(!collected, "6. the gc is refused");
    collected = treedb_gc_files2(tranger, TREEDB_NAME, FALSE);
    check(json_array_size(json_object_get(collected, "assets")) == 0 &&
        json_array_size(json_object_get(collected, "blobs")) == 0 &&
        kw_get_str(0, collected, "blobs_refused", NULL, 0) != NULL, "6. the gc of the bytes with no row too");
    JSON_DECREF(collected)
    walk_files("stored with the keys");
    check(s_files == files && s_files_sum == sum && s_files_with_text == 0, "6. every file is as it was");
    discard_expected_results();
    close_store(tranger);

    /*-----------------------------------*
     *      7. A replica
     *-----------------------------------*/
    tranger = open_store(FALSE, WITH_KEYS, NULL);
    expect("7. a replica", NULL);
    check(reads(tranger, PNG_1, LEN(PNG_1)) && reads(tranger, PNG_OLD, LEN(PNG_OLD)), "7. a replica reads the two");
    expect_end();
    close_store(tranger);

    /*-----------------------------------*
     *      8. The way back
     *-----------------------------------*/
    tranger = open_store(TRUE, WAY_BACK, NULL);
    expect("8. the way back", json_pack("[{s:s}]", "msg", NOT_READ));
    check(create_item(tranger, "six", PNG_6, LEN(PNG_6)) != NULL, "8. the item 'six' is created");
    check(found(tranger, PNG_6, LEN(PNG_6)) == TREEDB_BLOB_PLAIN, "8. the new file is in clear");
    check(reads(tranger, PNG_1, LEN(PNG_1)) && reads(tranger, PNG_6, LEN(PNG_6)), "8. the two are read");
    write_file(plain_path(tranger, id_1), PNG_1, LEN(PNG_1));
    change_byte(encrypted_path(tranger, id_1), -20);
    check(create_item(tranger, "one-e", PNG_1, LEN(PNG_1)) != NULL, "8. the bytes arrive again");
    check(!is_regular_file(encrypted_path(tranger, id_1)) && reads(tranger, PNG_1, LEN(PNG_1)),
        "8. a file in clear is in the place of the one that was not good");
    expect_end();

    /*-----------------------------------*
     *      9. The gc
     *-----------------------------------*/
    const char *ghost = "5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a";
    set_expected_results("9. the gc", NULL, NULL, NULL, 0);
    snprintf(path, sizeof(path), "%s", plain_path(tranger, ghost));
    *strrchr(path, '/') = 0;
    mkrdir(path, 02770);
    snprintf(path, sizeof(path), "%s", encrypted_path(tranger, sha(PNG_2, LEN(PNG_2))));
    check(copyfile(path, encrypted_path(tranger, ghost), 0660, TRUE) >= 0, "9. an encrypted file that no row names");
    snprintf(stray, sizeof(stray), "%s.tmp", path);
    check(copyfile(path, stray, 0660, TRUE) >= 0, "9. a write that did not end");

    write_file(plain_path(tranger, sha(PNG_3, LEN(PNG_3))), PNG_3, LEN(PNG_3));
    treedb_delete_node(tranger, treedb_get_node(tranger, TREEDB_NAME, "items", "six"), json_pack("{s:b}", "force", 1));
    treedb_delete_node(tranger, treedb_get_node(tranger, TREEDB_NAME, "items", "three"), json_pack("{s:b}", "force", 1));
    json_t *taken = treedb_gc_files(tranger, TREEDB_NAME, FALSE);
    check(json_str_in_list(0, taken, sha(PNG_6, LEN(PNG_6)), 0) &&
        json_str_in_list(0, taken, sha(PNG_3, LEN(PNG_3)), 0) &&
        json_str_in_list(0, taken, ghost, 0), "9. the gc says what it takes");
    JSON_DECREF(taken)
    check(found(tranger, PNG_6, LEN(PNG_6)) == TREEDB_BLOB_NONE, "9. a file in clear goes");
    check(found(tranger, PNG_3, LEN(PNG_3)) == TREEDB_BLOB_NONE, "9. an encrypted file goes, and the one in clear beside it");
    check(!is_regular_file(encrypted_path(tranger, ghost)), "9. a file that no row names goes");
    check(!is_regular_file(stray), "9. what a write left goes");
    check(reads(tranger, PNG_2, LEN(PNG_2)), "9. a file that a record links stays");
    discard_expected_results();
    close_store(tranger);

    /*-----------------------------------*
     *      10. A group
     *-----------------------------------*/
    tranger = open_store(TRUE, WITH_KEYS, "photos");
    set_expected_results("10. a group for the assets", NULL, NULL, NULL, 0);     // the keys of the group are made
    check(create_item(tranger, "five", PNG_5, LEN(PNG_5)) != NULL, "10. the item 'five' is created");
    discard_expected_results();
    const char *path_5 = encrypted_path(tranger, sha(PNG_5, LEN(PNG_5)));
    check(first_byte(path_5) == 2 && filesize(path_5) == (off_t)(LEN(PNG_5) + FRAME_GROUP_OVERHEAD),
        "10. the file is a frame of the group");
    check(reads(tranger, PNG_5, LEN(PNG_5)) && reads(tranger, PNG_2, LEN(PNG_2)), "10. the two are read");
    close_store(tranger);

    build_path(path, sizeof(path), path_groups, "photos.keys", NULL);
    check(tranger2_keys_file_delete(0, path) == 0, "10. the keys of the group are deleted");
    tranger = open_store(TRUE, WITH_KEYS, "photos");
    expect("10. the keys of the group are deleted", json_pack("[{s:s}]", "msg", NOT_READ));
    check(!reads(tranger, PNG_5, LEN(PNG_5)), "10. the file of the group is not read");
    check(reads(tranger, PNG_2, LEN(PNG_2)), "10. a file of the store is read");
    expect_end();
    set_expected_results("10. with no keys of the group", NULL, NULL, NULL, 0);
    walk_files(NULL);
    files = s_files;
    sum = s_files_sum;
    check(create_item(tranger, "five-b", PNG_5, LEN(PNG_5)) == NULL, "10. the bytes of the file of the group are refused");
    collected = treedb_gc_files(tranger, TREEDB_NAME, FALSE);
    check(!collected, "10. the gc is refused");
    collected = treedb_gc_files2(tranger, TREEDB_NAME, FALSE);
    check(json_array_size(json_object_get(collected, "assets")) == 0 &&
        json_array_size(json_object_get(collected, "blobs")) == 0 &&
        kw_get_str(0, collected, "blobs_refused", NULL, 0) != NULL, "10. the gc of the bytes with no row too");
    JSON_DECREF(collected)
    walk_files(NULL);
    check(s_files == files && s_files_sum == sum, "10. every file is as it was");
    discard_expected_results();
    close_store(tranger);

    rmrdir(path_database);
    rmrdir(path_keys_dir);
    return s_result;
}

/***************************************************************************
 *              Main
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

    unsigned long memory_check_list[] = {0, 0};
    set_memory_check_list(memory_check_list);

    init_backtrace_with_backtrace(argv[0]);
    set_show_backtrace_fn(show_backtrace_with_backtrace);

    gobj_start_up(
        argc,
        argv,
        NULL, NULL, NULL, NULL, NULL, NULL
    );

    yuno_catch_signals();

    /*--------------------------------*
     *      Log handlers
     *--------------------------------*/
    gobj_log_add_handler("stdout", "stdout", LOG_OPT_ALL, 0);

    gobj_log_register_handler(
        "testing",
        0,
        capture_log_write,
        0
    );
    gobj_log_add_handler("test_capture", "testing", LOG_OPT_UP_INFO, 0);

    /*--------------------------------*
     *      Event loop
     *--------------------------------*/
    yev_loop_create(
        0,
        2024,
        10,
        NULL,
        &yev_loop
    );

    /*--------------------------------*
     *      Test
     *--------------------------------*/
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
        printf("%sTEST FAILED%s\n", On_Red BWhite, Color_Off);
    } else {
        printf("%sTEST PASSED%s\n", On_Green BWhite, Color_Off);
    }
    return test_exit_code(result);
}

/***************************************************************************
 *      Signal handlers
 ***************************************************************************/
PRIVATE void quit_sighandler(int sig)
{
    static int xtimes_once = 0;
    xtimes_once++;
    yev_loop_reset_running(yev_loop);
    if(xtimes_once > 1) {
        exit(-1);
    }
}

PRIVATE void yuno_catch_signals(void)
{
    struct sigaction sigIntHandler;

    signal(SIGPIPE, SIG_IGN);

    sigIntHandler.sa_handler = quit_sighandler;
    sigemptyset(&sigIntHandler.sa_mask);
    sigIntHandler.sa_flags = SA_RESTART;
    sigaction(SIGTERM, &sigIntHandler, NULL);
    sigaction(SIGINT, &sigIntHandler, NULL);
    sigaction(SIGQUIT, &sigIntHandler, NULL);
}
