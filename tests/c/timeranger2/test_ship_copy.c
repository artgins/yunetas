/****************************************************************************
 *          test_ship_copy.c
 *
 *  A copy of a store that goes to another machine (tr2_ship.h), with the two
 *  sides joined here, in memory.
 *
 *      1. A store of timeranger2: what arrives is the copy, with its times,
 *         and tranger2_restore_copy() restores it.
 *      2. The next copy brings only what changed: the links, the tail of a
 *         file that grew, and the whole of one that grew and changed.
 *      3. RANDOM: many copies of a tree that changes, with links that are cut
 *         anywhere, copies that never end, and lists in any order. Each one that
 *         ends is, byte by byte, the one of its node. One seed of three has an
 *         event loop.
 *      4. A large file that was cut goes on from where it was. If its bytes are
 *         not good, it comes whole.
 *      5. What is refused at the begin, and a disk with no room: for the
 *         list, for the files, and when others write in it meanwhile.
 *      6. A node that lies: paths out of the tree, a list that is not its own, a
 *         part that nobody asked for, bytes that changed on their way. Nothing
 *         is written out of the directory of the copy, and its list does not
 *         keep its disk.
 *      7. The disk of the keeper damages a file: the check says it, and the
 *         next copy brings it again.
 *      8. A plain directory, whose files change while they go.
 *      9. The copy is removed at its node while it goes.
 *     10. The lists, the delete, and the copies too many.
 *     11. With an event loop: the disk works meanwhile. Closed in the middle,
 *         nothing is left in the loop, and the next time ends.
 *     12. The disk does not confirm: the file is not marked, and there is no
 *         copy.
 *     13. What the node does not do: a line that is not in the list, or one that
 *         is a directory.
 *     14. A name of the tree that is a symbolic link now, or a directory above
 *         it: the sender does not follow it.
 *     15. An entry that cannot be removed: the others are.
 *     16. The list of a plain directory: what goes in it, what does not, and
 *         the versions that the keeper has.
 *     17. The limits of a node: its sources, its copies that do not end, the
 *         inodes, and the copies of a day. A disk that is full of copies that did
 *         not end, and one that is a little low. A path with no byte to spare.
 *     18. What a link that ends leaves: the list and the directories go to the
 *         disk with the next one, a file whose mark is not there does not come
 *         again, and a short start does not win over a kept file.
 *     19. The check: a list, a directory or an empty file that is not there is
 *         damage. An error of this machine is not.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <stdlib.h>
#include <limits.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <sys/xattr.h>

#include <gobj.h>
#include <kwid.h>
#include <yev_loop.h>
#include <timeranger2.h>
#include <tr2_ship.h>
#include <helpers.h>
#include <testing.h>

#define APP         "test_ship_copy"
#define N_DIRS      6
#define N_FILES     60
#define DIRECTORY   "/origin/of/the/store"
#define DEEP_10     "a/a/a/a/a/a/a/a/a/a/"
#define DEEP_30     DEEP_10 DEEP_10 DEEP_10

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE char path_test[PATH_MAX];
PRIVATE char path_kept[PATH_MAX];
PRIVATE uint32_t seed = 1;
PRIVATE BOOL one_unit = FALSE;
PRIVATE int syncfs_to_fail = 0;
PRIVATE long room_said = -1;                // free bytes of a disk of 1000000, -1: the real ones
PRIVATE int room_after = 0;                 // looks at the room before that
PRIVATE long inodes_said = -1;              // free inodes of a disk of 1000, -1: the real ones
PRIVATE const char *full_with = NULL;       // the disk is full while this is there
PRIVATE json_t *jn_touched = NULL;          // what goes to the disk, NULL: nobody looks
PRIVATE yev_loop_h yev_loop = 0;
PRIVATE const char *list_order = "sort";    // of the lists that make_copy() writes
PRIVATE const char *origin_said = DIRECTORY;

/*
 *  The link between the two sides
 */
typedef struct {
    json_int_t cut_after;       // cut it when it sent these bytes, 0: never
    json_int_t damage_at;       // change this byte on its way, 0: none
    const char *remove_at_first;    // a command, at the first part of a file that is not the list
    size_t part;                // bytes of each part, 0: 10000
    json_int_t sent;            // bytes
    int files;                  // how many were sent, with no list
    json_int_t last_offset;     // of the first part of the last file
    char why[TR2_SHIP_WHY_SIZE];
    BOOL own_fault;
    BOOL no_space;
    json_t *jn_report;
} ship_t;

/***************************************************************
 *              Prototypes
 ***************************************************************/
BOOL __real_test_msectimer(uint64_t value);
BOOL __wrap_test_msectimer(uint64_t value);
int __real_syncfs(int fd);
int __wrap_syncfs(int fd);
typedef struct tr2_sync_s tr2_sync_t;       // tr2_sync.h is not installed
void __real_tr2_sync_touch(tr2_sync_t *sync, const char *path);
void __wrap_tr2_sync_touch(tr2_sync_t *sync, const char *path);
int __real_statvfs(const char *path, struct statvfs *buf);
int __wrap_statvfs(const char *path, struct statvfs *buf);

BOOL __wrap_test_msectimer(uint64_t value)
{
    return one_unit? TRUE: __real_test_msectimer(value);
}

int __wrap_syncfs(int fd)
{
    if(syncfs_to_fail > 0 && --syncfs_to_fail == 0) {
        errno = EIO;
        return -1;
    }
    return 0;   // the disk of a test does not need it
}

int __wrap_statvfs(const char *path, struct statvfs *buf)
{
    int ret = __real_statvfs(path, buf);
    if(room_said >= 0 && --room_after < 0) {
        buf->f_frsize = 1;
        buf->f_blocks = 1000000;
        buf->f_bavail = (fsblkcnt_t)room_said;
    }
    if(inodes_said >= 0) {
        buf->f_files = 1000;
        buf->f_favail = (fsfilcnt_t)inodes_said;
    }
    if(full_with && access(full_with, F_OK) == 0) {
        buf->f_bavail = 0;
    }
    return ret;
}

void __wrap_tr2_sync_touch(tr2_sync_t *sync, const char *path)
{
    if(jn_touched) {
        json_object_set_new(jn_touched, path, json_true());
    }
    __real_tr2_sync_touch(sync, path);
}

/***************************************************************
 *              Helpers
 ***************************************************************/
PRIVATE int fail(const char *what, const char *why)
{
    printf("%sERROR%s --> %s: %s\n", On_Red BWhite, Color_Off, what, why);
    return -1;
}

PRIVATE int expect_int(const char *what, long long found, long long expected)
{
    if(found != expected) {
        printf("%sERROR%s --> %s: %lld, expected %lld\n",
            On_Red BWhite, Color_Off, what, found, expected);
        return -1;
    }
    return 0;
}

PRIVATE int expect_text(const char *what, const char *found, const char *part)
{
    if(!strstr(found, part)) {
        printf("%sERROR%s --> %s: '%s', expected '%s'\n",
            On_Red BWhite, Color_Off, what, found, part);
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  A command in the directory of the test. Return its exit code
 ***************************************************************************/
PRIVATE int in_root(const char *format, ...)
{
    char command[2*PATH_MAX];
    char cmd[4*PATH_MAX];
    va_list ap;
    va_start(ap, format);
    vsnprintf(command, sizeof(command), format, ap);
    va_end(ap);
    snprintf(cmd, sizeof(cmd), "cd '%s' && { %s; }", path_test, command);
    fflush(stdout);
    int status = system(cmd);
    return WIFEXITED(status)? WEXITSTATUS(status): -1;
}

PRIVATE int pick(int n)
{
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return (int)(seed % (uint32_t)n);
}

/***************************************************************************
 *  Write `size` bytes at `offset` of a file (-1: at its end) of the origin. With
 *  offset 0 it is a new file
 ***************************************************************************/
PRIVATE void put_bytes(const char *rel, json_int_t offset, size_t size)
{
    char path[PATH_MAX];
    build_path(path, sizeof(path), path_test, rel, NULL);
    int fd = open(path, O_WRONLY|O_CREAT|(offset == 0? O_TRUNC: 0), 0664);
    if(fd < 0) {
        fail("cannot write", path);
        return;
    }
    lseek(fd, offset < 0? 0: (off_t)offset, offset < 0? SEEK_END: SEEK_SET);
    char bf[4096];
    while(size > 0) {
        size_t n = MIN(size, sizeof(bf));
        for(size_t i = 0; i < n; i += sizeof(uint32_t)) {
            pick(2);
            memcpy(bf + i, &seed, sizeof(uint32_t));
        }
        if(write(fd, bf, n) < 0) {
            fail("cannot write", path);
            break;
        }
        size -= n;
    }
    close(fd);
}

/***************************************************************************
 *  A copy of `origin`, as tranger2_open_copy() leaves it. With no files: the
 *  one of a plain directory
 ***************************************************************************/
PRIVATE void make_copy_of(const char *database, const char *copy_id, BOOL with_files)
{
    in_root("rm -rf 'copies/%s/%s'; mkdir -p 'copies/%s/%s'", database, copy_id, database, copy_id);
    if(with_files) {
        in_root("cp -a origin 'copies/%s/%s/store'", database, copy_id);
    }
    in_root("cd origin && find . -mindepth 1 '(' -type d -printf '[\"%%P/\", 0, %%T@]\\n' ')' -o "
        "'(' -type f -printf '[\"%%P\", %%s, %%T@]\\n' ')' | sed -E 's/\\.([0-9]{9})[0-9]*\\]$/\\1]/; "
        "s/^\\[\"old\".*/[\"old\", 0, -21250799500000000]/' | %s "  // find writes the fraction of a negative time badly
        "> '../copies/%s/%s/files.jsonl'", list_order, database, copy_id);
    char numbers[PATH_MAX];
    build_path(numbers, sizeof(numbers), path_test, "numbers", NULL);
    in_root("cd origin && find . -type f -printf '%%s\\n' | awk '{f++; b+=$1} END {printf \"%%d %%d\\n\", f, b}' > ../numbers");
    long long files = 0;
    long long bytes = 0;
    FILE *file = fopen(numbers, "r");
    if(!file || fscanf(file, "%lld %lld", &files, &bytes) != 2) {
        fail("the numbers of a copy", copy_id);
    }
    if(file) {
        fclose(file);
    }
    char path[PATH_MAX];
    build_path(path, sizeof(path), path_test, "copies", database, copy_id, "manifest.json", NULL);
    json_t *jn_manifest = json_pack("{s:s, s:s, s:I, s:s, s:I, s:I, s:b, s:s, s:s}",
        "database", database,
        "copy_id", copy_id,
        "t", (json_int_t)atoll(copy_id),
        "directory", origin_said,
        "files", (json_int_t)files,
        "bytes", (json_int_t)bytes,
        "encrypted", 0,
        "min_read_version", "7.0.0",
        "sdk", "7.41.0"
    );
    json_dump_file(jn_manifest, path, JSON_INDENT(4));
    JSON_DECREF(jn_manifest)
}

PRIVATE void make_copy(const char *copy_id)
{
    make_copy_of("db", copy_id, TRUE);
}

/***************************************************************************
 *  Is the kept copy the one of its node?
 ***************************************************************************/
PRIVATE int compare_copy(const char *what, const char *database, const char *copy_id)
{
    int ret = in_root(
        "cd kept/%s/%s && test -f manifest.json && cmp files.jsonl ../../../copies/%s/%s/files.jsonl && "
        "diff -r store ../../../copies/%s/%s/store && "
        "find store -type f -printf '%%P %%T@\\n' | sort > ../../../times.kept && "
        "cd ../../../copies/%s/%s && find store -type f -printf '%%P %%T@\\n' | sort > ../../../times.copy && "
        "cmp ../../../times.kept ../../../times.copy",
        database, copy_id, database, copy_id, database, copy_id, database, copy_id
    );
    return expect_int(what, ret, 0);
}

PRIVATE tr2_arriving_cfg_t default_cfg(void)
{
    tr2_arriving_cfg_t cfg = {
        .yev_loop = yev_loop,
        .copies_kept = 2,
        .min_free_percent = 0,
        .window = 300000
    };
    return cfg;
}

PRIVATE json_t *json_of(const char *text)   // with ' in place of "
{
    char *line = gbmem_strdup(text);
    helper_quote2doublequote(line);
    json_t *jn = json_loads(line, 0, NULL);
    GBMEM_FREE(line)
    return jn;
}

PRIVATE json_t *through_text(json_t *jn)    // jn owned: a frame of the link
{
    char *text = json_dumps(jn, JSON_COMPACT);
    JSON_DECREF(jn)
    jn = json_loads(text, 0, NULL);
    GBMEM_FREE(text)
    return jn;
}

/***************************************************************************
 *  The two sides, until the end or the cut (IDLE). `tree`: of a plain
 *  directory
 ***************************************************************************/
PRIVATE tr2_ship_t ship_of(
    const char *database,
    const char *copy_id,
    const char *tree,
    const tr2_arriving_cfg_t *cfg,
    ship_t *link
)
{
    char path[PATH_MAX];
    static char bf[100000];
    link->why[0] = 0;
    link->sent = 0;
    link->files = 0;
    build_path(path, sizeof(path), path_test, "copies", database, copy_id, NULL);
    tr2_outgoing_t *out = tr2_open_outgoing(0, path, NULL, tree);
    if(!out) {
        return TR2_SHIP_FAILED;
    }
    tr2_ship_t ret;
    while((ret = tr2_outgoing_step(out, 5)) == TR2_SHIP_BUSY) {
    }
    json_t *jn_begin = tr2_outgoing_begin(out);
    json_object_set_new(jn_begin, "node_uuid", json_string("uuid-of-the-node"));
    jn_begin = through_text(jn_begin);
    tr2_arriving_t *arriving = tr2_open_arriving(0, path_kept, jn_begin, cfg, link->why, &link->own_fault, &link->no_space);
    JSON_DECREF(jn_begin)
    if(!arriving) {
        tr2_close_outgoing(out);
        return TR2_SHIP_FAILED;
    }
    int turns_idle = 0;
    while(1) {
        ret = tr2_arriving_step(arriving, 5);
        if(ret == TR2_SHIP_DONE || ret == TR2_SHIP_FAILED) {
            break;
        }
        json_t *jn_want;
        while((jn_want = tr2_arriving_want(arriving)) != NULL) {
            jn_want = through_text(jn_want);
            if(tr2_outgoing_want(out, jn_want) < 0) {
                fail("the node does not take what the keeper asks", copy_id);
            }
            JSON_DECREF(jn_want)
        }
        tr2_chunk_t chunk;
        tr2_ship_t out_ret = tr2_outgoing_read(out, bf, link->part? link->part: 10000, 5, &chunk);
        if(out_ret == TR2_SHIP_IDLE) {
            if(ret == TR2_SHIP_IDLE) {
                if(yev_loop && ++turns_idle < 100000) {
                    usleep(100);    // the disk works
                    yev_loop_run_once(yev_loop);
                    continue;
                }
                fail("both sides wait for the other one", copy_id);
                ret = TR2_SHIP_FAILED;
                break;
            }
            continue;
        }
        if(out_ret == TR2_SHIP_BUSY) {
            continue;
        }
        if(out_ret != TR2_SHIP_CHUNK) {
            snprintf(link->why, sizeof(link->why), "%s", tr2_outgoing_why(out));
            ret = out_ret;
            break;
        }
        turns_idle = 0;
        if(chunk.line > 0 && link->remove_at_first) {
            in_root("%s", link->remove_at_first);
            link->remove_at_first = NULL;
        }
        if(link->damage_at > link->sent && link->damage_at <= link->sent + (json_int_t)chunk.size) {
            bf[link->damage_at - link->sent - 1] ^= 1;
        }
        link->sent += (json_int_t)chunk.size;
        if(chunk.last && chunk.line > 0) {
            link->files++;
        }
        if(chunk.offset == 0 || chunk.last) {
            link->last_offset = chunk.offset;
        }
        json_t *kw = json_pack("{s:I, s:I}", "line", chunk.line, "offset", chunk.offset);
        if(chunk.last) {
            json_object_set_new(kw, "sha256", json_string(chunk.sha256));
        }
        kw = through_text(kw);
        int taken = tr2_arriving_data(arriving, kw, bf, chunk.size);
        JSON_DECREF(kw)
        if(taken < 0) {
            ret = TR2_SHIP_FAILED;
            break;
        }
        if(link->cut_after && link->sent >= link->cut_after) {
            ret = TR2_SHIP_IDLE;
            break;
        }
    }
    if(ret == TR2_SHIP_FAILED && !link->why[0]) {
        snprintf(link->why, sizeof(link->why), "%s",
            tr2_arriving_why(arriving, &link->own_fault, &link->no_space));
    }
    JSON_DECREF(link->jn_report)
    link->jn_report = tr2_arriving_report(arriving);
    tr2_close_arriving(arriving);
    tr2_close_outgoing(out);
    return ret;
}

PRIVATE tr2_ship_t ship(const char *copy_id, ship_t *link)
{
    tr2_arriving_cfg_t cfg = default_cfg();
    return ship_of("db", copy_id, NULL, &cfg, link);
}

PRIVATE json_int_t reported(ship_t *link, const char *field)
{
    return kw_get_int(0, link->jn_report, field, -1, KW_REQUIRED);
}

PRIVATE void end_ship(ship_t *link)
{
    JSON_DECREF(link->jn_report)
}

PRIVATE json_int_t size_of(const char *rel)
{
    char path[PATH_MAX];
    struct stat st;
    build_path(path, sizeof(path), path_test, rel, NULL);
    return stat(path, &st) == 0? (json_int_t)st.st_size: -1;
}

PRIVATE void clean_all(void)
{
    in_root("rm -rf origin copies kept store restored outside; mkdir -p origin copies");
    origin_said = DIRECTORY;
    list_order = "sort";
}

/***************************************************************************
 *  Case 1
 ***************************************************************************/
PRIVATE int test_store(void)
{
    int result = 0;
    set_expected_results("1. a store", NULL, NULL, NULL, 1);
    clean_all();
    json_t *tranger = tranger2_startup(0, json_pack("{s:s, s:s, s:b, s:i, s:s}",
        "path", path_test,
        "database", "ship_store",
        "master", 1,
        "on_critical_error", 0,
        "filename_mask", "%Y-%m-%d"
    ), 0);
    tranger2_create_topic(tranger, "tracks", "id", "tm", NULL, sf_string_key, NULL, NULL);
    for(int i = 0; i < 3000; i++) {
        char key[32];
        snprintf(key, sizeof(key), "K%03d", pick(40));
        md2_record_ex_t md = {0};
        uint64_t t = 946684800 + (uint64_t)pick(5)*86400;
        tranger2_append_record(tranger, "tracks", t, 0, &md,
            json_pack("{s:s, s:I, s:i}", "id", key, "tm", (json_int_t)t, "n", i));
    }
    char path[PATH_MAX];
    build_path(path, sizeof(path), path_test, "copies", NULL);
    tranger2_copy_t *job = tranger2_open_copy(tranger, path, 1, TRANGER2_COPY);
    while(job && tranger2_copy_step(job, 5) > 0) {
    }
    json_t *jn_copy = tranger2_copy_report(job);
    tranger2_close_copy(job);
    tranger2_shutdown(tranger);

    const char *copy_id = kw_get_str(0, jn_copy, "copy_id", "", 0);
    tr2_arriving_cfg_t cfg = default_cfg();
    ship_t link = {0};
    result += expect_int("1. it arrives", ship_of("ship_store", copy_id, NULL, &cfg, &link), TR2_SHIP_DONE);
    result += expect_text("1. no error", link.why, "");
    result += compare_copy("1. it is the copy", "ship_store", copy_id);
    result += expect_int("1. the files", reported(&link, "files_here"), kw_get_int(0, jn_copy, "files", 0, 0));
    result += expect_int("1. the bytes", reported(&link, "bytes_here"), kw_get_int(0, jn_copy, "bytes", 0, 0));
    result += expect_int("1. all of them are new", reported(&link, "bytes_new"), kw_get_int(0, jn_copy, "bytes", 0, 0));

    char kept[PATH_MAX];
    build_path(kept, sizeof(kept), path_kept, "ship_store", copy_id, NULL);
    build_path(path, sizeof(path), path_test, "restored", NULL);
    json_t *jn_manifest = tranger2_restore_copy(0, kept, path);
    result += expect_int("1. the restore", jn_manifest != NULL, TRUE);
    JSON_DECREF(jn_manifest)
    result += expect_int("1. the restore is the store",
        in_root("diff -r -x __timeranger2__.json -x disks -x '.deleted*' ship_store restored"), 0);

    json_int_t sent = link.sent;
    result += expect_int("1. again", ship_of("ship_store", copy_id, NULL, &cfg, &link), TR2_SHIP_DONE);
    result += expect_int("1. it is here already", link.sent, 0);
    printf("    %lld bytes sent\n", (long long)sent);
    JSON_DECREF(jn_copy)
    end_ship(&link);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  Case 2
 ***************************************************************************/
PRIVATE int test_next_copy(void)
{
    int result = 0;
    set_expected_results("2. the next copy", NULL, NULL, NULL, 1);
    clean_all();
    in_root("mkdir -p origin/a/b 'origin/with space ñ' origin/empty_dir");
    put_bytes("origin/a/same", 0, 5000);
    put_bytes("origin/a/b/grows", 0, 700000);
    put_bytes("origin/a/b/grows_little", 0, 1000);
    put_bytes("origin/a/b/changes", 0, 200000);
    put_bytes("origin/with space ñ/file", 0, 70000);
    put_bytes("origin/removed", 0, 3000);
    in_root("touch origin/empty; touch -d @-21250799.5 origin/old");
    make_copy("1001");

    ship_t link = {0};
    result += expect_int("2. the first one", ship("1001", &link), TR2_SHIP_DONE);
    result += compare_copy("2. the first one is good", "db", "1001");
    result += expect_int("2. the files sent", link.files, 6);

    put_bytes("origin/a/b/grows", -1, 1234);
    put_bytes("origin/a/b/grows_little", -1, 10);
    put_bytes("origin/a/b/changes", 100, 4);
    put_bytes("origin/a/b/changes", -1, 77);
    put_bytes("origin/new", 0, 9);
    in_root("rm origin/removed; touch -d '2020-01-01' 'origin/with space ñ/file'");
    make_copy("1002");
    result += expect_int("2. the second one", ship("1002", &link), TR2_SHIP_DONE);
    result += compare_copy("2. the second one is good", "db", "1002");
    result += compare_copy("2. the first one is still good", "db", "1001");
    result += expect_int("2. only what changed", link.sent,
        1234 + 1010 + 200077 + 9 + 70000 + size_of("copies/db/1002/files.jsonl"));
    result += expect_int("2. it is said", reported(&link, "bytes_new"), 1234 + 1010 + 200077 + 9 + 70000);
    result += expect_int("2. the rest are links",
        in_root("test kept/db/1001/store/a/same -ef kept/db/1002/store/a/same"), 0);
    result += expect_int("2. a file that grew is another one",
        in_root("! test kept/db/1001/store/a/b/grows -ef kept/db/1002/store/a/b/grows"), 0);

    make_copy("1003");
    result += expect_int("2. with no change", ship("1003", &link), TR2_SHIP_DONE);
    result += expect_int("2. only the list", link.sent, size_of("copies/db/1003/files.jsonl"));
    result += compare_copy("2. the third one is good", "db", "1003");
    result += expect_int("2. two are kept", in_root("test \"$(ls -A kept/db | sort | tr '\\n' ' ')\" = '1002 1003 store.json '"), 0);
    end_ship(&link);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  Case 3
 ***************************************************************************/
PRIVATE void change_origin(void)
{
    char rel[64];
    int n = pick(N_FILES);
    snprintf(rel, sizeof(rel), "origin/d%d/s/f%d", n % N_DIRS, n);
    switch(pick(9)) {
        case 0:
            put_bytes(rel, 0, 0);
            break;
        case 1:
        case 2:
            put_bytes(rel, 0, (size_t)pick(200000));
            break;
        case 3:
        case 4:
        case 5:
            put_bytes(rel, -1, (size_t)pick(90000));
            break;
        case 6:
            put_bytes(rel, 1 + pick(1000), (size_t)pick(3000));
            put_bytes(rel, -1, 4);
            break;
        case 7:
            in_root("rm -f %s", rel);
            break;
        case 8:
            if(pick(8) == 0) {
                in_root("rm -rf origin/d%d/s/*; mkdir -p origin/d%d/s", n % N_DIRS, n % N_DIRS);
            }
            break;
    }
}

PRIVATE int test_random(uint32_t with_seed)
{
    int result = 0;
    char what[80];
    snprintf(what, sizeof(what), "3. random, seed %u", with_seed);
    set_expected_results(what, NULL, NULL, NULL, 1);
    seed = with_seed;
    clean_all();
    if(with_seed % 3 == 0 && yev_loop_create(0, 2024, 10, 0, &yev_loop) < 0) {
        return fail(what, "no loop");
    }
    for(int i = 0; i < N_DIRS; i++) {
        in_root("mkdir -p origin/d%d/s", i);
    }
    for(int i = 0; i < 100; i++) {
        change_origin();
    }

    static const char *orders[] = {"sort", "sort -r", "sort -k3"};
    ship_t link = {0};
    int whole = 0;
    int cuts = 0;
    int left = 0;
    for(int n = 0; n < 12 && result == 0; n++) {
        char copy_id[32];
        snprintf(copy_id, sizeof(copy_id), "%d", 2000 + n);
        list_order = orders[pick(3)];
        make_copy(copy_id);
        one_unit = pick(2);
        link.part = (size_t)(1 + pick(100000));
        BOOL ends = n == 11 || pick(3) != 0;
        int tries = pick(5);
        for(int i = 0; i < tries; i++) {
            link.cut_after = 1 + pick(400000);
            tr2_ship_t ret = ship(copy_id, &link);
            if(ret == TR2_SHIP_DONE) {
                break;
            }
            result += expect_int("3. a link that is cut", ret, TR2_SHIP_IDLE);
            cuts++;
        }
        link.cut_after = 0;
        if(ends) {
            result += expect_int(what, ship(copy_id, &link), TR2_SHIP_DONE);
            result += expect_text(what, link.why, "");
            result += compare_copy(what, "db", copy_id);
            result += expect_int("3. nothing else is left",
                in_root("! ls -d kept/db/.[a-z]* 2>/dev/null"), 0);
            whole++;
        } else {
            left++;
        }
        for(int i = pick(40); i > 0; i--) {
            change_origin();
        }
    }
    one_unit = FALSE;
    printf("    %d whole, %d left, %d links cut%s\n", whole, left, cuts, yev_loop? ", with a loop": "");
    if(yev_loop) {
        yev_loop_run_once(yev_loop);
        yev_loop_destroy(yev_loop);
        yev_loop = 0;
    }
    end_ship(&link);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  Case 4
 ***************************************************************************/
PRIVATE int test_cut_file(void)
{
    int result = 0;
    set_expected_results("4. a large file that was cut", NULL, NULL, NULL, 1);
    clean_all();
    put_bytes("origin/large", 0, 3000000);
    make_copy("1001");
    json_int_t list = size_of("copies/db/1001/files.jsonl");

    ship_t link = {.cut_after = 2000000};
    result += expect_int("4. cut", ship("1001", &link), TR2_SHIP_IDLE);
    result += expect_int("4. what is here", size_of("kept/db/.part-1001/store/large"), 2000000);
    link.cut_after = 0;
    result += expect_int("4. it goes on", ship("1001", &link), TR2_SHIP_DONE);
    result += expect_int("4. from there", link.sent, 1000000);
    result += compare_copy("4. it is good", "db", "1001");

    in_root("rm -rf kept/db");
    link.cut_after = 2000000;
    result += expect_int("4. cut again", ship("1001", &link), TR2_SHIP_IDLE);
    in_root("printf XXXXXXXX | dd of=kept/db/.part-1001/store/large bs=1 seek=1000 conv=notrunc status=none");
    link.cut_after = 0;
    result += expect_int("4. with other bytes", ship("1001", &link), TR2_SHIP_DONE);
    result += expect_int("4. it comes whole", link.sent, 3000000);
    result += compare_copy("4. it is good too", "db", "1001");

    /*
     *  A power cut that lost the sha256 of a file that was marked
     */
    in_root("rm -rf kept/db");
    put_bytes("origin/zlast", 0, 1000000);
    make_copy("1001");
    link.cut_after = 3500000;
    result += expect_int("4. cut after the first file", ship("1001", &link), TR2_SHIP_IDLE);
    char marked[PATH_MAX];
    build_path(marked, sizeof(marked), path_kept, "db", ".part-1001", "store", "large", NULL);
    result += expect_int("4. it was marked", lremovexattr(marked, "user.sha256"), 0);
    link.cut_after = 0;
    result += expect_int("4. with no sha256", ship("1001", &link), TR2_SHIP_DONE);
    result += expect_int("4. it comes again", link.files, 2);
    result += compare_copy("4. it is good again", "db", "1001");
    in_root("rm origin/zlast");

    /*
     *  The file of the copy that never ended is the old one of the next copy: it has
     *  no sha256, so it is not taken
     */
    put_bytes("origin/large", -1, 100);
    make_copy("1002");
    link.cut_after = 500000;
    in_root("rm -rf kept/db/1001");
    result += expect_int("4. cut, the second one", ship("1002", &link), TR2_SHIP_IDLE);
    put_bytes("origin/large", -1, 100);
    make_copy("1003");
    link.cut_after = 0;
    result += expect_int("4. the third one", ship("1003", &link), TR2_SHIP_DONE);
    result += expect_int("4. the third one is whole", link.sent,
        3000200 + size_of("copies/db/1003/files.jsonl"));
    result += compare_copy("4. the third one is good", "db", "1003");
    (void)list;
    end_ship(&link);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  Case 5
 ***************************************************************************/
PRIVATE int refused(const char *what, json_t *jn_begin, const char *cause)  // jn_begin owned
{
    char why[TR2_SHIP_WHY_SIZE];
    BOOL own_fault = FALSE;
    BOOL no_space = FALSE;
    tr2_arriving_cfg_t cfg = default_cfg();
    tr2_arriving_t *arriving = tr2_open_arriving(0, path_kept, jn_begin, &cfg, why, &own_fault, &no_space);
    JSON_DECREF(jn_begin)
    if(arriving) {
        tr2_close_arriving(arriving);
        return fail(what, "not refused");
    }
    return expect_text(what, why, cause) + expect_int(what, own_fault, FALSE);
}

#define NAME_OF_BEGIN   "db"

PRIVATE json_t *begin_with(const char *path, json_t *jn_value)
{
    json_t *jn_begin = json_pack("{s:s, s:s, s:i, s:s, s:{s:s, s:s, s:s, s:i, s:i}}",
        "copy", NAME_OF_BEGIN "/1500",
        "node_uuid", "uuid",
        "list_size", 10,
        "list_sha256", "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
        "manifest",
            "database", NAME_OF_BEGIN,
            "copy_id", "1500",
            "directory", DIRECTORY,
            "files", 0,
            "bytes", 0
    );
    if(path) {
        kw_set_dict_value(0, jn_begin, path, jn_value);
    }
    return jn_begin;
}

PRIVATE int test_refused(void)
{
    int result = 0;
    set_expected_results("5. what is refused", NULL, NULL, NULL, 1);
    clean_all();
    put_bytes("origin/file", 0, 100000);
    make_copy("2000");
    ship_t link = {0};
    result += expect_int("5. a good one", ship("2000", &link), TR2_SHIP_DONE);

    static const char *names[] = {
        "", "db", "/1500", "../1500", "./1500", ".db/1500", "a/b/1500", "db/", "db/..", "db/15x", "db/-1", "/db/1500"
    };
    for(size_t i = 0; i < ARRAY_SIZE(names); i++) {
        result += refused(names[i], begin_with("copy", json_string(names[i])), "its name");
    }
    result += refused("5. no name", begin_with("copy", json_null()), "its name");
    result += refused("5. a name that is a number", begin_with("copy", json_integer(5)), "its name");
    result += refused("5. a short sha256", begin_with("list_sha256", json_string("abc")), "its list");
    result += refused("5. a negative list", begin_with("list_size", json_integer(-1)), "its list");
    result += refused("5. no manifest", begin_with("manifest", json_null()), "its manifest");
    result += refused("5. a bad database", begin_with("manifest`database", json_string("a/b")), "its manifest");
    char long_uuid[300];
    memset(long_uuid, 'x', sizeof(long_uuid) - 1);
    long_uuid[sizeof(long_uuid) - 1] = 0;
    result += refused("5. a long node_uuid", begin_with("node_uuid", json_string(long_uuid)), "its node_uuid");
    result += refused("5. another copy", begin_with("manifest`copy_id", json_string("1501")), "its manifest");
    result += refused("5. a directory that is relative", begin_with("manifest`directory", json_string("x")), "its manifest");
    result += refused("5. negative files", begin_with("manifest`files", json_integer(-1)), "its manifest");
    result += refused("5. bytes that are text", begin_with("manifest`bytes", json_string("1")), "its manifest");
    result += refused("5. an older copy", begin_with(NULL, NULL), "there is a newer copy");
    json_t *jn_other = begin_with("manifest`directory", json_string("/another/store"));
    result += refused("5. another store with that name", jn_other, "its copies are of another directory");
    result += expect_int("5. nothing was made", in_root("test \"$(ls -A kept kept/db | tr '\\n' ' ')\" = 'kept: db  kept/db: 2000 store.json '"), 0);

    /*
     *  No room
     */
    put_bytes("origin/file", 0, 100000);
    make_copy("2001");
    tr2_arriving_cfg_t cfg = default_cfg();
    cfg.min_free_percent = 10;
    room_said = 50000;  // the list needs the half of them, and it has some bytes
    link.no_space = FALSE;
    result += expect_int("5. no room", ship_of("db", "2001", NULL, &cfg, &link), TR2_SHIP_FAILED);
    result += expect_text("5. no room, why", link.why, "no room in the disk of the copies: ");
    result += expect_int("5. no room, it is said", link.no_space, TRUE);
    result += expect_int("5. no list was asked for", in_root("test -e kept/db/.part-2001/files.jsonl"), 1);

    room_said = 150000;
    link.no_space = FALSE;
    result += expect_int("5. room for the list", ship_of("db", "2001", NULL, &cfg, &link), TR2_SHIP_FAILED);
    result += expect_text("5. room for the list, why", link.why, "no room in the disk of the copies: 100000 bytes");
    result += expect_int("5. room for the list, it is said", link.no_space, TRUE);
    result += expect_int("5. no file was asked for", link.files, 0);
    room_said = 100001;
    room_after = 2;     // the files, and the first part
    link.no_space = FALSE;
    result += expect_int("5. the room goes", ship_of("db", "2001", NULL, &cfg, &link), TR2_SHIP_FAILED);
    result += expect_text("5. the room goes, why", link.why, "no room in the disk of the copies: ");
    result += expect_int("5. the room goes, it is said", link.no_space, TRUE);
    result += expect_int("5. the room goes, at the second part", link.sent, 20000);
    room_said = -1;
    room_after = 0;
    make_copy("2001");
    in_root("rm -rf kept/db/.part-2001; touch -r copies/db/2000/store/file origin/file");
    make_copy_of("db", "2002", TRUE);
    end_ship(&link);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  Case 6
 ***************************************************************************/
PRIVATE int lying_list(const char *what, const char *lines, int files, int bytes, const char *cause)
{
    clean_all();
    in_root("mkdir -p outside copies/db/1001/store; printf '%s' > copies/db/1001/files.jsonl", lines);
    in_root("printf '{\"database\":\"db\",\"copy_id\":\"1001\",\"directory\":\"" DIRECTORY "\",\"files\":%d,\"bytes\":%d}'"
        " > copies/db/1001/manifest.json", files, bytes);
    ship_t link = {0};
    int result = expect_int(what, ship("1001", &link), TR2_SHIP_FAILED);
    result += expect_text(what, link.why, cause);
    result += expect_int(what, link.own_fault, FALSE);
    result += expect_int("6. its list is not kept", in_root("test -e kept/db/.part-1001/files.jsonl"), 1);
    result += expect_int("6. nothing out of its directory",
        in_root("test -z \"$(ls -A outside)\" && test \"$(ls -A kept)\" = db && ! ls -d kept/db/[0-9]* 2>/dev/null"), 0);
    end_ship(&link);
    return result;
}

PRIVATE int test_liar(void)
{
    int result = 0;
    set_expected_results("6. a node that lies", NULL, NULL, NULL, 1);
    result += lying_list("6. up", "[\"../../../../outside/x\",0,0]\\n", 1, 0, "a path that is not of a copy");
    result += lying_list("6. up in the middle", "[\"a/\",0,0]\\n[\"a/../../../x\",0,0]\\n", 1, 0, "a path that is not of a copy");
    result += lying_list("6. absolute", "[\"/tmp/x\",0,0]\\n", 1, 0, "a path that is not of a copy");
    result += lying_list("6. only a slash", "[\"/\",0,0]\\n", 0, 0, "a path that is not of a copy");
    result += lying_list("6. twice a slash", "[\"a//b\",0,0]\\n", 1, 0, "a path that is not of a copy");
    result += lying_list("6. the tree itself", "[\"./\",0,0]\\n", 0, 0, "a path that is not of a copy");
    result += lying_list("6. too deep", "[\"" DEEP_30 "a/\",0,0]\\n", 0, 0, "too many directories");
    result += lying_list("6. too deep for a file", "[\"" DEEP_30 "a/f\",0,0]\\n", 1, 0, "too many directories");
    result += lying_list("6. no path", "[\"\",0,0]\\n", 1, 0, "its list is damaged");
    result += lying_list("6. not a list", "hello\\n", 1, 0, "its list is damaged");
    result += lying_list("6. a line that was cut", "[\"a\",0,0]", 1, 0, "its list is damaged");
    result += lying_list("6. a negative size", "[\"a\",-5,0]\\n", 1, 0, "its list is damaged");
    char long_name[400];
    snprintf(long_name, sizeof(long_name), "[\"a/%0300d\",0,0]\\n", 0);
    result += lying_list("6. a name too long", long_name, 1, 0, "a path that is not of a copy");
    result += lying_list("6. more bytes", "[\"a\",9223372036854775807,0]\\n[\"b\",9223372036854775807,0]\\n", 2, 5, "not the one of its manifest");
    result += lying_list("6. fewer files", "[\"a\",0,0]\\n", 2, 0, "not the one of its manifest");
    result += lying_list("6. a file and a directory", "[\"a\",0,0]\\n[\"a/\",0,0]\\n", 1, 0, "a directory cannot be made");
    result += lying_list("6. a directory and a file", "[\"a/\",0,0]\\n[\"a\",0,0]\\n", 1, 0, "a file and a directory of the same name");

    clean_all();
    put_bytes("origin/file", 0, 100000);
    make_copy("1001");
    json_int_t list = size_of("copies/db/1001/files.jsonl");
    ship_t link = {.damage_at = list + 50000};
    result += expect_int("6. bytes that changed", ship("1001", &link), TR2_SHIP_FAILED);
    result += expect_text("6. bytes that changed, why", link.why, "its sha256 is another one");
    link.damage_at = 5;
    in_root("rm -rf kept");
    result += expect_int("6. a list that changed", ship("1001", &link), TR2_SHIP_FAILED);
    result += expect_text("6. a list that changed, why", link.why, "its sha256 is another one");
    link.damage_at = 0;
    result += expect_int("6. and good", ship("1001", &link), TR2_SHIP_DONE);
    result += compare_copy("6. it is good", "db", "1001");
    end_ship(&link);

    /*
     *  Parts that nobody asked for
     */
    struct {
        const char *what;
        json_t *kw;
        size_t size;
    } parts[] = {
        {"another line", json_pack("{s:i, s:i}", "line", 7, "offset", 0), 5},
        {"no line", json_pack("{s:i}", "offset", 0), 5},
        {"another offset", json_pack("{s:i, s:i}", "line", 0, "offset", 3), 5},
        {"a negative offset", json_pack("{s:i, s:i}", "line", 0, "offset", -3), 5},
        {"too long", json_pack("{s:i, s:i}", "line", 0, "offset", 0), 11},
        {"an end too soon", json_pack("{s:i, s:i, s:s}", "line", 0, "offset", 0, "sha256", "x"), 5},
        {"an end with no sha256", json_pack("{s:i, s:i}", "line", 0, "offset", 0), 10}
    };
    in_root("rm -rf kept");
    for(size_t i = 0; i < ARRAY_SIZE(parts); i++) {
        char why[TR2_SHIP_WHY_SIZE];
        BOOL own_fault;
        BOOL no_space;
        tr2_arriving_cfg_t cfg = default_cfg();
        json_t *jn_begin = begin_with(NULL, NULL);
        tr2_arriving_t *arriving = tr2_open_arriving(0, path_kept, jn_begin, &cfg, why, &own_fault, &no_space);
        JSON_DECREF(jn_begin)
        while(tr2_arriving_step(arriving, 5) == TR2_SHIP_BUSY) {
        }
        result += expect_int(parts[i].what, tr2_arriving_data(arriving, parts[i].kw, "12345678901", parts[i].size), -1);
        result += expect_text(parts[i].what, tr2_arriving_why(arriving, &own_fault, &no_space), "a part of a file");
        result += expect_int(parts[i].what, own_fault, FALSE);
        result += expect_int(parts[i].what, tr2_arriving_step(arriving, 5), TR2_SHIP_FAILED);
        tr2_close_arriving(arriving);
        JSON_DECREF(parts[i].kw)
    }
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  Case 7
 ***************************************************************************/
PRIVATE json_t *check_kept(const char *copy_id)
{
    char path[PATH_MAX];
    build_path(path, sizeof(path), path_kept, "db", copy_id, NULL);
    tr2_check_t *check = tr2_open_check(0, path);
    if(!check) {
        return NULL;
    }
    tr2_ship_t ret;
    while((ret = tr2_check_step(check, 5)) == TR2_SHIP_BUSY) {
    }
    json_t *jn_report = ret == TR2_SHIP_DONE? tr2_check_report(check): NULL;
    tr2_close_check(check);
    return jn_report;
}

PRIVATE int expect_check(const char *what, const char *copy_id, const char *state, int damaged)
{
    json_t *jn_report = check_kept(copy_id);
    int result = expect_text(what, kw_get_str(0, jn_report, "check", "", 0), state);
    result += expect_int(what, kw_get_int(0, jn_report, "damaged_files", -1, 0), damaged);
    JSON_DECREF(jn_report)
    return result;
}

PRIVATE int test_damaged(void)
{
    int result = 0;
    set_expected_results("7. a disk that damages",
        json_pack("[{s:s}, {s:s}, {s:s}, {s:s}, {s:s}]",
            "msg", "A file of a kept copy is damaged",
            "msg", "A file of a kept copy is damaged",
            "msg", "A file of a kept copy is damaged",
            "msg", "A file of a kept copy is damaged",
            "msg", "A file of a kept copy is not the one that arrived: its disk damaged it, or somebody wrote in it"
        ),
        NULL, NULL, 1
    );
    clean_all();
    in_root("mkdir origin/a; touch origin/empty");
    put_bytes("origin/a/damaged", 0, 400000);
    put_bytes("origin/a/grows", 0, 300000);
    put_bytes("origin/a/cut", 0, 5000);
    put_bytes("origin/good", 0, 5000);
    make_copy("1001");
    ship_t link = {0};
    result += expect_int("7. it arrives", ship("1001", &link), TR2_SHIP_DONE);
    result += expect_check("7. it is good", "1001", "ok", 0);

    in_root("cd kept/db/1001/store/a; touch -r damaged ../t; "
        "printf XXXXXXXX | dd of=damaged bs=1 seek=300000 conv=notrunc status=none; touch -r ../t damaged; rm ../t; truncate -s 4999 cut");
    result += expect_check("7. two files are damaged", "1001", "damaged", 2);
    result += expect_check("7. and they are still so", "1001", "damaged", 2);
    result += expect_int("7. it is written", in_root("grep -q a/damaged kept/db/1001/check.json"), 0);

    make_copy("1002");
    result += expect_int("7. the next one", ship("1002", &link), TR2_SHIP_DONE);
    result += expect_int("7. brings both again", link.files, 2);
    result += compare_copy("7. the next one is good", "db", "1002");
    result += expect_check("7. the next one is good, read", "1002", "ok", 0);

    in_root("cd kept/db/1002/store/a; touch -r grows ../t; "
        "printf XXXXXXXX | dd of=grows bs=1 seek=3000 conv=notrunc status=none; touch -r ../t grows; rm ../t");
    put_bytes("origin/a/grows", -1, 50);
    make_copy("1003");
    result += expect_int("7. a damaged file that grew", ship("1003", &link), TR2_SHIP_DONE);
    result += expect_int("7. it comes whole", link.sent, 300050 + size_of("copies/db/1003/files.jsonl"));
    result += compare_copy("7. the third one is good", "db", "1003");
    end_ship(&link);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  Case 8
 ***************************************************************************/
PRIVATE int test_plain_directory(void)
{
    int result = 0;
    char tree[PATH_MAX];
    set_expected_results("8. a plain directory", NULL, NULL, NULL, 1);
    clean_all();
    build_path(tree, sizeof(tree), path_test, "origin", NULL);
    in_root("mkdir origin/a");
    put_bytes("origin/a/one", 0, 100000);
    put_bytes("origin/b", 0, 100000);
    make_copy_of("dir", "1001", FALSE);
    tr2_arriving_cfg_t cfg = default_cfg();
    ship_t link = {0};
    result += expect_int("8. it arrives", ship_of("dir", "1001", tree, &cfg, &link), TR2_SHIP_DONE);
    result += expect_int("8. it is the directory", in_root("diff -r origin kept/dir/1001/store"), 0);

    static const char *changes[] = {
        "touch origin/b",
        "printf X >> origin/b",
        "rm origin/b",
        "truncate -s 5 origin/b"
    };
    for(size_t i = 0; i < ARRAY_SIZE(changes); i++) {
        char copy_id[32];
        snprintf(copy_id, sizeof(copy_id), "%d", 1010 + (int)i);
        in_root("rm -rf kept");
        put_bytes("origin/b", 0, 100000);
        make_copy_of("dir", copy_id, FALSE);
        link.remove_at_first = changes[i];
        result += expect_int(changes[i], ship_of("dir", copy_id, tree, &cfg, &link), TR2_SHIP_CHANGED);
        result += expect_int("8. it is no copy", in_root("ls -d kept/dir/[0-9]* 2>/dev/null"), 2);
    }
    end_ship(&link);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  Case 9
 ***************************************************************************/
PRIVATE int test_gone(void)
{
    int result = 0;
    set_expected_results("9. the copy is removed at its node", NULL, NULL, NULL, 1);
    clean_all();
    for(int i = 0; i < 10; i++) {
        char rel[64];
        snprintf(rel, sizeof(rel), "origin/f%d", i);
        put_bytes(rel, 0, 100000);
    }
    make_copy("1001");
    ship_t link = {.remove_at_first = "mv copies/db/1001 copies/db/.old-1001; rm -rf copies/db/.old-1001"};
    result += expect_int("9. gone", ship("1001", &link), TR2_SHIP_GONE);
    make_copy("1002");
    result += expect_int("9. the next one", ship("1002", &link), TR2_SHIP_DONE);
    result += compare_copy("9. the next one is good", "db", "1002");
    end_ship(&link);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  Case 10
 ***************************************************************************/
PRIVATE int test_lists(void)
{
    int result = 0;
    set_expected_results("10. the lists",
        json_pack("[{s:s}, {s:s}]",
            "msg", "There is no copy with that id",
            "msg", "The name of a copy, or its id, is not good"
        ),
        NULL, NULL, 1
    );
    clean_all();
    json_t *jn_rows = tr2_list_kept_copies(0, path_kept, NULL);
    result += expect_int("10. no node", (long long)json_array_size(jn_rows), 0);
    JSON_DECREF(jn_rows)

    in_root("mkdir origin/a");
    put_bytes("origin/a/one", 0, 100000);
    ship_t link = {0};
    tr2_arriving_cfg_t cfg = default_cfg();
    cfg.copies_kept = 0;
    for(int i = 0; i < 4; i++) {
        char copy_id[32];
        snprintf(copy_id, sizeof(copy_id), "%d", 1001 + i);
        make_copy(copy_id);
        result += expect_int("10. it arrives", ship_of("db", copy_id, NULL, &cfg, &link), TR2_SHIP_DONE);
    }
    put_bytes("origin/a/one", 0, 100000);
    make_copy("1005");
    link.cut_after = 20000;
    result += expect_int("10. one that is arriving", ship("1005", &link), TR2_SHIP_IDLE);
    in_root("mkdir -p kept/not_ours/1001 kept/db/77777");

    jn_rows = tr2_list_kept_copies(0, path_kept, "another");
    result += expect_int("10. of another name", (long long)json_array_size(jn_rows), 0);
    JSON_DECREF(jn_rows)
    jn_rows = tr2_list_kept_copies(0, path_kept, "db");
    json_t *jn_expected = json_array();
    for(int i = 0; i < 5; i++) {
        char path[PATH_MAX];
        char copy_id[32];
        snprintf(copy_id, sizeof(copy_id), "%d", 1001 + i);
        build_path(path, sizeof(path), path_kept, "db", NULL);
        snprintf(path + strlen(path), sizeof(path) - strlen(path), "/%s%s", i == 4? ".part-": "", copy_id);
        json_array_append_new(jn_expected, json_pack(
            "{s:s, s:s, s:s, s:s, s:s, s:i, s:s, s:i, s:i, s:i, s:i, s:i, s:s, s:b, s:s, s:s, s:i, s:i, s:[]}",
            "node_uuid", "uuid-of-the-node",
            "name", "db",
            "kind", "store",
            "origin", DIRECTORY,
            "copy_id", copy_id,
            "t", 1001 + i,
            "state", i == 4? "arriving": "whole",
            "files", 1,
            "bytes", 100000,
            "bytes_new", i == 0? 100000: 0,
            "files_here", 0,
            "bytes_here", 0,
            "path", path,
            "encrypted", 0,
            "min_read_version", "7.0.0",
            "check", "",
            "checked_t", 0,
            "damaged_files", 0,
            "damaged"
        ));
    }
    int idx; json_t *jn_row;
    json_array_foreach(jn_rows, idx, jn_row) {
        result += expect_int("10. when it arrived", kw_get_int(0, jn_row, "arrived_t", 0, KW_REQUIRED) > 0, idx < 4);
        json_object_del(jn_row, "arrived_t");
    }
    if(!json_equal(jn_rows, jn_expected)) {
        result += fail("10. the rows", "not the expected ones");
        print_json("found", jn_rows);
        print_json("expected", jn_expected);
    }
    JSON_DECREF(jn_rows)
    JSON_DECREF(jn_expected)

    result += expect_int("10. delete", tr2_delete_kept_copy(0, path_kept, "db", "1002"), 0);
    result += expect_int("10. delete the one that is arriving", tr2_delete_kept_copy(0, path_kept, "db", "1005"), 0);
    result += expect_int("10. delete it again", tr2_delete_kept_copy(0, path_kept, "db", "1005"), -1);
    result += expect_int("10. delete out of there", tr2_delete_kept_copy(0, path_kept, "../kept/db", "1001"), -1);
    one_unit = TRUE;
    tr2_removal_t *removal = tr2_open_removal(0, path_kept, "db");
    int slices = 1;
    while(tr2_removal_step(removal, 5) == TR2_SHIP_BUSY) {
        slices++;
    }
    tr2_close_removal(removal);
    one_unit = FALSE;
    result += expect_int("10. in slices", slices > 10, TRUE);
    result += expect_int("10. their files are not there",
        in_root("test \"$(ls -A kept/db | sort | tr '\\n' ' ')\" = '1001 1003 1004 77777 store.json '"), 0);

    link.cut_after = 0;
    cfg.copies_kept = 1;
    cfg.min_kept_days = 2;
    make_copy("1006");
    result += expect_int("10. one behind another", ship_of("db", "1006", NULL, &cfg, &link), TR2_SHIP_DONE);
    result += expect_int("10. the ones of these days stay",
        in_root("test \"$(ls -A kept/db | sort | tr '\\n' ' ')\" = '1001 1003 1004 1006 77777 store.json '"), 0);
    in_root("sed -i 's/\"arrived_t\": *[0-9]*/\"arrived_t\": 1700000000/' kept/db/100[14]/arrival.json");
    in_root("sed -i 's/\"arrived_t\": *[0-9]*/\"arrived_t\": 4000000000/' kept/db/1003/arrival.json");   // of a wrong clock
    make_copy("1007");
    result += expect_int("10. later", ship_of("db", "1007", NULL, &cfg, &link), TR2_SHIP_DONE);
    result += expect_int("10. of the ones of before those days, one stays",
        in_root("test \"$(ls -A kept/db | sort | tr '\\n' ' ')\" = '1004 1006 1007 77777 store.json '"), 0);

    char future[32];
    snprintf(future, sizeof(future), "%lld", (long long)time_in_seconds() + 2*60*60);
    make_copy(future);
    result += expect_int("10. of a time that has not come", ship_of("db", future, NULL, &cfg, &link), TR2_SHIP_FAILED);
    result += expect_int("10. its cause", strstr(link.why, "has not come here")? TRUE: FALSE, TRUE);
    result += expect_int("10. nothing of it",
        in_root("test \"$(ls -A kept/db | sort | tr '\\n' ' ')\" = '1004 1006 1007 77777 store.json '"), 0);

    cfg.min_kept_days = 0;
    make_copy("1008");
    result += expect_int("10. only one", ship_of("db", "1008", NULL, &cfg, &link), TR2_SHIP_DONE);
    result += expect_int("10. only one is there",
        in_root("test \"$(ls -A kept/db | sort | tr '\\n' ' ')\" = '1008 77777 store.json '"), 0);
    end_ship(&link);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  Case 11
 ***************************************************************************/
PRIVATE int test_with_loop(void)
{
    int result = 0;
    set_expected_results("11. with an event loop", NULL, NULL, NULL, 1);
    if(yev_loop_create(0, 2024, 10, 0, &yev_loop) < 0) {
        return fail("11. the loop", "not created");
    }
    clean_all();
    in_root("mkdir -p origin/a/b");
    for(int i = 0; i < 300; i++) {
        char rel[64];
        snprintf(rel, sizeof(rel), "origin/a/b/f%d", i);
        put_bytes(rel, 0, (size_t)(1 + pick(20000)));
    }
    make_copy("1001");
    syncfs_to_fail = 1;
    ship_t link = {.cut_after = 1000000};
    result += expect_int("11. closed in the middle", ship("1001", &link), TR2_SHIP_IDLE);
    yev_loop_run_once(yev_loop);
    json_int_t first = link.sent;
    link.cut_after = 0;
    result += expect_int("11. it ends", ship("1001", &link), TR2_SHIP_DONE);
    result += compare_copy("11. it is good", "db", "1001");
    result += expect_int("11. some were marked before the cut", reported(&link, "bytes") - link.sent > 0, TRUE);
    result += expect_int("11. no syncfs()", syncfs_to_fail, 1);
    syncfs_to_fail = 0;
    printf("    %lld bytes, and %lld after the cut\n", (long long)first, (long long)link.sent);
    end_ship(&link);
    yev_loop_run_once(yev_loop);
    yev_loop_destroy(yev_loop);
    yev_loop = 0;
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  Case 12
 ***************************************************************************/
PRIVATE int test_disk_fails(void)
{
    int result = 0;
    set_expected_results("12. a disk that does not confirm", NULL, NULL, NULL, 1);
    clean_all();
    put_bytes("origin/file", 0, 100000);
    make_copy("1001");
    ship_t link = {0};
    for(int n = 1; n <= 3; n++) {
        in_root("rm -rf kept");
        syncfs_to_fail = n;     // of the file, of the end, of the name
        result += expect_int("12. it fails", ship("1001", &link), TR2_SHIP_FAILED);
        result += expect_int("12. by this machine", link.own_fault, TRUE);
        if(n == 1) {
            result += expect_int("12. it is not marked",
                in_root("test \"$(stat -c %%y kept/db/.part-1001/store/file)\" != \"$(stat -c %%y copies/db/1001/store/file)\""), 0);
        }
        if(n < 3) {
            result += expect_int("12. it is no copy", in_root("ls -d kept/db/[0-9]* 2>/dev/null"), 2);
        }
    }
    syncfs_to_fail = 0;
    result += expect_int("12. it is there", ship("1001", &link), TR2_SHIP_DONE);
    result += compare_copy("12. it is good", "db", "1001");
    end_ship(&link);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  Case 13
 ***************************************************************************/
PRIVATE int test_bad_keeper(void)
{
    int result = 0;
    char path[PATH_MAX];
    char bf[1000];
    tr2_chunk_t chunk;
    set_expected_results("13. a keeper that asks badly", NULL, NULL, NULL, 1);
    clean_all();
    in_root("mkdir origin/a");
    put_bytes("origin/b", 0, 500);
    make_copy("1001");
    build_path(path, sizeof(path), path_test, "copies", "db", "1001", NULL);

    static const char *wants[] = {
        "{}", "{'line': 1}", "{'lines': 5}", "{'lines': [5]}", "{'lines': [[2, 1]]}", "{'lines': [[-1, 1]]}",
        "{'lines': [['1', '1']]}", "{'line': 2, 'have': 100, 'have_sha256': 'x'}",
        "{'line': 0, 'have': 100, 'have_sha256': 'e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855'}"
    };
    tr2_outgoing_t *out = tr2_open_outgoing(0, path, NULL, NULL);
    while(tr2_outgoing_step(out, 5) == TR2_SHIP_BUSY) {
    }
    for(size_t i = 0; i < ARRAY_SIZE(wants); i++) {
        json_t *jn_want = json_of(wants[i]);
        result += expect_int(wants[i], tr2_outgoing_want(out, jn_want), -1);
        JSON_DECREF(jn_want)
    }
    result += expect_int("13. nothing is asked for", tr2_outgoing_read(out, bf, sizeof(bf), 5, &chunk), TR2_SHIP_IDLE);

    json_t *jn_want = json_of("{'line': 2, 'have': 9999, "
        "'have_sha256': 'e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855'}");
    result += expect_int("13. more than the file", tr2_outgoing_want(out, jn_want), 0);
    JSON_DECREF(jn_want)
    result += expect_int("13. it comes whole", tr2_outgoing_read(out, bf, sizeof(bf), 5, &chunk), TR2_SHIP_CHUNK);
    result += expect_int("13. it comes whole, its size", (long long)chunk.size, 500);

    jn_want = json_of("{'lines': [[1, 1]]}");
    tr2_outgoing_want(out, jn_want);
    JSON_DECREF(jn_want)
    result += expect_int("13. a directory", tr2_outgoing_read(out, bf, sizeof(bf), 5, &chunk), TR2_SHIP_FAILED);
    result += expect_text("13. a directory, why", tr2_outgoing_why(out), "is not a file");
    tr2_close_outgoing(out);

    out = tr2_open_outgoing(0, path, NULL, NULL);
    while(tr2_outgoing_step(out, 5) == TR2_SHIP_BUSY) {
    }
    jn_want = json_of("{'lines': [[50, 60]]}");
    tr2_outgoing_want(out, jn_want);
    JSON_DECREF(jn_want)
    result += expect_int("13. past the end", tr2_outgoing_read(out, bf, sizeof(bf), 5, &chunk), TR2_SHIP_FAILED);
    result += expect_text("13. past the end, why", tr2_outgoing_why(out), "a line that the list does not have");
    tr2_close_outgoing(out);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  Case 14
 ***************************************************************************/
PRIVATE int test_links(void)
{
    int result = 0;
    char tree[PATH_MAX];
    set_expected_results("14. a symbolic link in the tree", NULL, NULL, NULL, 1);
    tr2_arriving_cfg_t cfg = default_cfg();
    ship_t link = {0};
    build_path(tree, sizeof(tree), path_test, "origin", NULL);

    /*
     *  What is outside has the size and the time of the list
     */
    static const char *changes[] = {
        "mv origin/a outside/ && ln -s ../outside/a origin/a",
        "mv origin/a/one outside/ && ln -s ../../outside/one origin/a/one",
        "rm origin/a/one && mkfifo origin/a/one",
        "rm origin/a/one && mkdir origin/a/one"
    };
    for(size_t i = 0; i < ARRAY_SIZE(changes); i++) {
        for(int plain = 0; plain <= 1; plain++) {
            clean_all();
            in_root("rm -rf outside; mkdir -p outside origin/a");
            put_bytes("origin/a/one", 0, 100000);
            make_copy_of("db", "1001", TRUE);
            if(plain) {
                in_root("%s", changes[i]);
            } else {
                in_root("mv origin origin.old && mv copies/db/1001/store origin && %s; "
                    "mv origin copies/db/1001/store && mv origin.old origin", changes[i]);
            }
            result += expect_int(changes[i], ship_of("db", "1001", plain? tree: NULL, &cfg, &link),
                plain? TR2_SHIP_CHANGED: TR2_SHIP_FAILED);
            result += expect_int("14. no file was sent", link.files, 0);
            if(!plain) {
                result += expect_text(changes[i], link.why, i >= 2? "is not the one of its list": "cannot be opened");
            }
        }
    }
    in_root("rm -rf outside");
    end_ship(&link);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  Case 15
 ***************************************************************************/
PRIVATE int test_removal(void)
{
    int result = 0;
    set_expected_results("15. an entry that cannot be removed", json_pack("[{s:s}]",
        "msg", "Cannot remove the files of a copy that is not a copy any more: they keep their disk"
    ), NULL, NULL, 1);
    clean_all();
    in_root("mkdir -p kept/db/1001/store kept/db/.old-1000/store/" DEEP_30 "a/a kept/db/.old-0999/store/a "
        "kept/db/.old-1000a/store/" DEEP_30 "; touch kept/db/.old-1000a/store/b");
    static const char *lefts[] = {".old-1000 1001 ", "1001 "};
    for(int i = 0; i < 2; i++) {
        tr2_removal_t *removal = tr2_open_removal(0, path_kept, "db");
        if(!removal) {
            return fail("15. the removal", "cannot be opened");
        }
        tr2_ship_t ret;
        while((ret = tr2_removal_step(removal, 5)) == TR2_SHIP_BUSY) {
        }
        tr2_close_removal(removal);
        result += expect_int("15. the removal", ret, i == 0? TR2_SHIP_FAILED: TR2_SHIP_DONE);
        result += expect_int(lefts[i], in_root("test \"$(ls -A kept/db | tr '\\n' ' ')\" = '%s'", lefts[i]), 0);
        in_root("rm -rf kept/db/.old-1000/store/a/a/a/a");
    }
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  Case 16
 ***************************************************************************/
PRIVATE tr2_ship_t make_listing(const char *directory, char *copy_id, size_t size, char *text)
{
    char base[PATH_MAX];
    build_path(base, sizeof(base), path_test, "copies", "dir", NULL);
    json_t *jn_exclude = json_pack("[s, s]", "*.part", "tmp");
    tr2_listing_cfg_t cfg = {
        .directory = directory,
        .base = base,
        .name = "dir",
        .jn_exclude = jn_exclude,
        .after = "1500",
        .yev_loop = yev_loop
    };
    tr2_listing_t *listing = tr2_open_listing(0, &cfg);
    JSON_DECREF(jn_exclude)
    if(!listing) {
        return TR2_SHIP_FAILED;
    }
    tr2_ship_t ret;
    while((ret = tr2_listing_step(listing, 5)) == TR2_SHIP_BUSY || ret == TR2_SHIP_IDLE) {
        if(ret == TR2_SHIP_IDLE) {
            usleep(100);
            yev_loop_run_once(yev_loop);
        }
    }
    json_t *jn_report = tr2_listing_report(listing);
    snprintf(copy_id, size, "%s", kw_get_str(0, jn_report, "copy_id", "", KW_REQUIRED));
    snprintf(text, 200, "%lld files, %lld bytes, %lld links, %lld others",
        (long long)kw_get_int(0, jn_report, "files", 0, KW_REQUIRED),
        (long long)kw_get_int(0, jn_report, "bytes", 0, KW_REQUIRED),
        (long long)kw_get_int(0, jn_report, "links", 0, KW_REQUIRED),
        (long long)kw_get_int(0, jn_report, "others", 0, KW_REQUIRED)
    );
    if(ret == TR2_SHIP_FAILED) {
        snprintf(text, 200, "%s", tr2_listing_why(listing));
    }
    JSON_DECREF(jn_report)
    tr2_close_listing(listing);
    return ret;
}

PRIVATE int test_listing(BOOL with_loop)
{
    int result = 0;
    char tree[PATH_MAX];
    char base[PATH_MAX];
    char text[200];
    char ids[3][32];
    set_expected_results(with_loop? "16. a plain directory, with a loop": "16. a plain directory", NULL, NULL, NULL, 1);
    if(with_loop) {
        yev_loop_create(0, 128, 10, 0, &yev_loop);
    }
    clean_all();
    tr2_arriving_cfg_t cfg = default_cfg();
    cfg.yev_loop = yev_loop;
    ship_t link = {0};

    /*
     *  The path of the configuration is a link to it
     */
    in_root("rm -rf linked; ln -s origin linked; mkdir -p origin/a/b origin/empty origin/tmp");
    build_path(tree, sizeof(tree), path_test, "linked", NULL);
    build_path(base, sizeof(base), path_test, "copies", "dir", NULL);
    put_bytes("origin/a/b/one", 0, 100000);
    put_bytes("origin/two", 0, 5000);
    in_root("touch origin/zero origin/x.part origin/a/y.part origin/tmp/no 'origin/a\"b' \"origin/$(printf 'latin\\361')\"; "
        "mkfifo origin/fifo; ln -s two origin/soft; ln -s /etc origin/a/etc; "
        "mkdir copies/dir copies/dir/.new-5; touch copies/dir/.new-5/files.jsonl");
    result += expect_int("16. the list", make_listing(tree, ids[0], sizeof(ids[0]), text), TR2_SHIP_DONE);
    result += expect_text("16. what is in it", text, "4 files, 105000 bytes, 2 links, 2 others");
    json_t *jn_newest = tr2_newest_copy(base);
    result += expect_text("16. the newest one", kw_get_str(0, jn_newest, "copy_id", "", KW_REQUIRED), ids[0]);
    result += expect_text("16. its kind", kw_get_str(0, jn_newest, "kind", "", KW_REQUIRED), "directory");
    result += expect_text("16. it goes after", kw_get_str(0, jn_newest, "after", "", KW_REQUIRED), "1500");
    result += expect_text("16. where it is", kw_get_str(0, jn_newest, "directory", "", KW_REQUIRED), tree);
    JSON_DECREF(jn_newest)
    result += expect_int("16. it arrives", ship_of("dir", ids[0], tree, &cfg, &link), TR2_SHIP_DONE);
    result += expect_int("16. it is the directory", in_root(
        "test \"$(cd kept/dir/%s/store && find . | LC_ALL=C sort | tr '\\n' ' ')\" = '. ./a ./a\"b ./a/b ./a/b/one ./empty ./two ./zero ' && "
        "cmp origin/a/b/one kept/dir/%s/store/a/b/one && test -z \"$(ls -A copies/dir | grep -v ^%s$)\"",
        ids[0], ids[0], ids[0]), 0);
    result += expect_int("16. nobody else can write in the list", in_root(
        "test -s copies/dir/%s/files.jsonl && test -z \"$(find copies/dir -type f -perm /002)\"", ids[0]), 0);

    /*
     *  Another version, with only what is new
     */
    in_root("rm origin/a/b/one");
    put_bytes("origin/three", 0, 7000);
    result += expect_int("16. another list", make_listing(tree, ids[1], sizeof(ids[1]), text), TR2_SHIP_DONE);
    result += expect_int("16. its id is higher", atoll(ids[1]) > atoll(ids[0]), TRUE);
    result += expect_int("16. another version", ship_of("dir", ids[1], tree, &cfg, &link), TR2_SHIP_DONE);
    result += expect_int("16. only what is new", reported(&link, "bytes_new"), 7000);
    result += expect_int("16. the old version has the file that was removed", in_root(
        "test -f kept/dir/%s/store/a/b/one && test ! -e kept/dir/%s/store/a/b/one && "
        "test \"$(ls copies/dir)\" = %s", ids[0], ids[1], ids[1]), 0);

    in_root("mkdir -p origin/" DEEP_30 "a");
    result += expect_int("16. too deep", make_listing(tree, ids[2], sizeof(ids[2]), text), TR2_SHIP_FAILED);
    result += expect_text("16. too deep, why", text, "too many directories");
    build_path(tree, sizeof(tree), path_test, "nothing", NULL);
    result += expect_int("16. no directory", make_listing(tree, ids[2], sizeof(ids[2]), text), TR2_SHIP_FAILED);
    result += expect_text("16. no directory, why", text, "the directory cannot be opened");
    result += expect_int("16. the list of before is there", in_root("test -f copies/dir/%s/manifest.json", ids[1]), 0);
    in_root("rm -rf linked");
    end_ship(&link);
    if(with_loop) {
        yev_loop_destroy(yev_loop);
        yev_loop = 0;
    }
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  Case 17
 ***************************************************************************/
PRIVATE int test_limits(void)
{
    int result = 0;
    char path[PATH_MAX];
    char full_path[PATH_MAX];
    set_expected_results("17. the limits", NULL, NULL, NULL, 1);
    clean_all();
    put_bytes("origin/file", 0, 100000);
    tr2_arriving_cfg_t cfg = default_cfg();
    cfg.max_sources = 2;
    ship_t link = {0};
    static const char *names[] = {"db1", "db2", "db3"};
    for(int i = 0; i < 3; i++) {
        make_copy_of(names[i], "1001", TRUE);
        result += expect_int(names[i], ship_of(names[i], "1001", NULL, &cfg, &link), i < 2? TR2_SHIP_DONE: TR2_SHIP_FAILED);
    }
    result += expect_text("17. one source more, why", link.why, "no more are taken");
    result += expect_int("17. it is of the peer", link.own_fault, FALSE);
    result += expect_int("17. nothing of it", in_root("test -e kept/db3"), 1);
    make_copy_of("db1", "1002", TRUE);
    result += expect_int("17. another copy of one", ship_of("db1", "1002", NULL, &cfg, &link), TR2_SHIP_DONE);

    /*
     *  Two stores with the same database: the name is another one
     */
    build_path(path, sizeof(path), path_test, "copies", "db1", "1002", NULL);
    tr2_outgoing_t *out = tr2_open_outgoing(0, path, "cc-com.db1", NULL);
    json_t *jn_begin = tr2_outgoing_begin(out);
    result += expect_text("17. the name of the copy", kw_get_str(0, jn_begin, "copy", "", KW_REQUIRED), "cc-com.db1/1002");
    char why[TR2_SHIP_WHY_SIZE];
    BOOL own_fault;
    BOOL no_space;
    cfg.max_sources = 0;
    json_object_set_new(jn_begin, "list_sha256", json_string(
        "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    tr2_arriving_t *arriving = tr2_open_arriving(0, path_kept, jn_begin, &cfg, why, &own_fault, &no_space);
    result += expect_int("17. it is taken", arriving? TRUE: FALSE, TRUE);
    result += expect_int("17. its database is the one of the store",
        in_root("grep -q '\"database\": \"db1\"' kept/cc-com.db1/.part-1002/arriving.json"), 0);
    tr2_close_arriving(arriving);
    JSON_DECREF(jn_begin)
    tr2_close_outgoing(out);

    /*
     *  The copies that did not end
     */
    in_root("rm -rf kept");
    link.cut_after = 10000;
    for(int i = 1; i <= 6; i++) {
        char copy_id[32];
        snprintf(copy_id, sizeof(copy_id), "%d", 1000 + i);
        put_bytes("origin/file", 0, 100000);
        make_copy(copy_id);
        result += expect_int("17. it does not end", ship(copy_id, &link), TR2_SHIP_IDLE);
    }
    result += expect_int("17. the last ones are there",
        in_root("test \"$(ls -A kept/db | sort | tr '\\n' ' ')\" = '.part-1003 .part-1004 .part-1005 .part-1006 store.json '"), 0);

    /*
     *  They fill the disk
     */
    build_path(full_path, sizeof(full_path), path_kept, "db", ".part-1004", NULL);
    full_with = full_path;
    link.cut_after = 0;
    result += expect_int("17. they go, to have room", ship("1006", &link), TR2_SHIP_DONE);
    result += compare_copy("17. it is good", "db", "1006");
    build_path(full_path, sizeof(full_path), path_kept, "db", "1006", NULL);
    make_copy("1007");
    result += expect_int("17. nothing can go", ship("1007", &link), TR2_SHIP_FAILED);
    result += expect_text("17. nothing can go, why", link.why, "no room in the disk");
    full_with = NULL;

    in_root("mkdir origin/d; touch origin/empty");
    put_bytes("origin/new", 0, 1000);
    make_copy("1008");
    inodes_said = 49;
    cfg.min_free_percent = 10;
    link.no_space = FALSE;
    result += expect_int("17. no inodes", ship_of("db", "1008", NULL, &cfg, &link), TR2_SHIP_FAILED);
    result += expect_int("17. no inodes, it is said", link.no_space, TRUE);
    result += expect_int("17. no inodes, not for the list", link.sent, 0);
    inodes_said = 100;
    result += expect_int("17. one file is to come", ship_of("db", "1008", NULL, &cfg, &link), TR2_SHIP_FAILED);
    result += expect_int("17. it was not asked for", link.files, 0);
    inodes_said = 101;
    result += expect_int("17. enough inodes", ship_of("db", "1008", NULL, &cfg, &link), TR2_SHIP_DONE);
    inodes_said = -1;

    /*
     *  A disk that is a little low: the files that a copy that did not end
     *  brought are in the next one
     */
    put_bytes("origin/a_long_one", 0, 200000);
    put_bytes("origin/b_long_one", 0, 200000);
    make_copy("1020");
    link.cut_after = size_of("copies/db/1020/files.jsonl") + 200001;
    result += expect_int("17. it has one of the two", ship("1020", &link), TR2_SHIP_IDLE);
    link.cut_after = 0;
    make_copy("1021");
    room_said = 99999;
    result += expect_int("17. a disk a little low", ship_of("db", "1021", NULL, &cfg, &link), TR2_SHIP_FAILED);
    result += expect_text("17. a disk a little low, why", link.why, "200000 bytes are to come");
    result += expect_int("17. the other one gave its room", in_root("test -e kept/db/.part-1020"), 1);
    room_said = -1;
    result += expect_int("17. there is room again", ship_of("db", "1021", NULL, &cfg, &link), TR2_SHIP_DONE);
    result += expect_int("17. what came the first time does not come again", link.sent, 200000);

    /*
     *  A path with no byte to spare, in a copy that did not end
     */
    {
        char rel[PATH_MAX] = "a";
        size_t room = PATH_MAX - 1 - strlen(path_kept) - strlen("/db/.part-1030/store/");
        while(strlen(rel) < room) {
            size_t len = strlen(rel);
            size_t left = room - len;       // a '/' and a digit, at least: never leave one byte
            snprintf(rel + len, sizeof(rel) - len, "/%0*d", (int)(left == 202? 200: MIN(left, (size_t)201)) - 1, 0);
        }
        in_root("mkdir -p \"origin/$(dirname %s)\" && echo long >origin/%s", rel, rel);
        put_bytes("origin/z", 0, 20000);
        make_copy("1030");
        link.cut_after = size_of("copies/db/1030/files.jsonl") + 10000;
        result += expect_int("17. a long path does not end", ship("1030", &link), TR2_SHIP_IDLE);
        result += expect_int("17. the long path is there", in_root("test -e kept/db/.part-1030/store/%s", rel), 0);
        in_root("rm -rf origin/a");
    }
    link.cut_after = 10000;
    for(int i = 1; i <= 4; i++) {
        char copy_id[32];
        snprintf(copy_id, sizeof(copy_id), "%d", 1030 + i);
        put_bytes("origin/file", 0, 100000);
        make_copy(copy_id);
        result += expect_int("17. nor the next ones", ship(copy_id, &link), TR2_SHIP_IDLE);
    }
    link.cut_after = 0;
    result += expect_int("17. its files are not there",
        in_root("test \"$(ls -A kept/db | grep '^[.]' | sort | tr '\n' ' ')\" = '.part-1031 .part-1032 .part-1033 .part-1034 '"), 0);

    /*
     *  Many copies in a day
     */
    in_root("rm -rf kept/db/.part*; for i in $(seq 1100 1148); do cp -a kept/db/1021 kept/db/$i; "
        "sed -i \"s/\\\"1021\\\"/\\\"$i\\\"/\" kept/db/$i/manifest.json; done");
    make_copy("1200");
    result += expect_int("17. too many in a day, with the one of before", ship("1200", &link), TR2_SHIP_FAILED);
    result += expect_text("17. too many in a day, why", link.why, "50 copies of it arrived in the last day");
    result += expect_int("17. too many in a day, by the peer", link.own_fault, FALSE);
    in_root("sed -i 's/\"arrived_t\": *[0-9]*/\"arrived_t\": 1700000000/' kept/db/1021/arrival.json");
    result += expect_int("17. a day later", ship("1200", &link), TR2_SHIP_DONE);

    /*
     *  A directory needs room too
     */
    in_root("mkdir origin/d2");
    make_copy("1209");
    room_said = 0;
    room_after = 2;     // the list
    result += expect_int("17. no room for a directory", ship("1209", &link), TR2_SHIP_FAILED);
    result += expect_text("17. no room for a directory, why", link.why, ": 1 bytes are to come");
    result += expect_int("17. it was not made", in_root("test -e kept/db/.part-1209/store/d"), 1);
    room_after = 0;
    in_root("mv origin origin_full; mkdir origin");
    make_copy("1210");
    result += expect_int("17. no room for a copy with nothing", ship("1210", &link), TR2_SHIP_FAILED);
    room_said = -1;
    result += expect_int("17. a copy with nothing", ship("1210", &link), TR2_SHIP_DONE);
    in_root("rm -rf origin; mv origin_full origin");

    /*
     *  Of which store are the copies, in a file that cannot be read now
     */
    if(geteuid() != 0) {
        in_root("chmod 000 kept/db/store.json");
        result += expect_int("17. it cannot be read", ship("1210", &link), TR2_SHIP_FAILED);
        result += expect_int("17. it cannot be read, by this machine", link.own_fault, TRUE);
        result += expect_int("17. it is there", in_root("chmod 660 kept/db/store.json && grep -q " DIRECTORY " kept/db/store.json"), 0);
    }
    end_ship(&link);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  Case 18
 ***************************************************************************/
PRIVATE BOOL was_touched(const char *rel)
{
    char path[PATH_MAX];
    build_path(path, sizeof(path), path_kept, "db", rel, NULL);
    return json_object_get(jn_touched, path)? TRUE: FALSE;
}

PRIVATE int test_link_ends(void)
{
    int result = 0;
    set_expected_results("18. a link that ends", NULL, NULL, NULL, 1);
    clean_all();
    in_root("mkdir -p origin/a/b origin/c; touch origin/c/empty");
    put_bytes("origin/a/b/first", 0, 200000);
    put_bytes("origin/z", 0, 300000);
    make_copy("1001");
    json_int_t list = size_of("copies/db/1001/files.jsonl");

    /*
     *  The first file came whole, and the link ends before its mark
     */
    ship_t link = {.cut_after = list + 200000};
    result += expect_int("18. the link ends", ship("1001", &link), TR2_SHIP_IDLE);
    result += expect_int("18. the file is whole", size_of("kept/db/.part-1001/store/a/b/first"), 200000);
    json_t *jn_rows = tr2_list_kept_copies(0, path_kept, NULL);
    result += expect_int("18. what is here, with no link",
        kw_get_int(0, json_array_get(jn_rows, 0), "bytes_here", 0, KW_REQUIRED), 200000);
    JSON_DECREF(jn_rows)

    if(yev_loop_create(0, 2024, 10, 0, &yev_loop) < 0) {
        return fail("18. the loop", "not created");
    }
    char list_path[PATH_MAX];
    build_path(list_path, sizeof(list_path), path_kept, "db", ".part-1001", "files.jsonl", NULL);
    result += expect_int("18. the link ends before the mark of the list", removexattr(list_path, "user.sha256"), 0);
    jn_touched = json_object();
    link.cut_after = 0;
    result += expect_int("18. it ends", ship("1001", &link), TR2_SHIP_DONE);
    result += compare_copy("18. it is good", "db", "1001");
    result += expect_int("18. one byte of the first file came again", link.sent, 300001);
    result += expect_int("18. the list goes to the disk", was_touched(".part-1001/files.jsonl"), TRUE);
    result += expect_int("18. the tree", was_touched(".part-1001/store"), TRUE);
    result += expect_int("18. its directory", was_touched(".part-1001"), TRUE);
    result += expect_int("18. the directory of the node", json_object_get(jn_touched, path_kept)? TRUE: FALSE, TRUE);
    result += expect_int("18. and the one of the nodes", json_object_get(jn_touched, path_test)? TRUE: FALSE, TRUE);
    result += expect_int("18. a directory of the last link", was_touched(".part-1001/store/a"), TRUE);
    result += expect_int("18. the one of a file that was whole", was_touched(".part-1001/store/c"), TRUE);
    JSON_DECREF(jn_touched)
    yev_loop_run_once(yev_loop);
    yev_loop_destroy(yev_loop);
    yev_loop = 0;
    result += expect_check("18. its list is not damaged", "1001", "ok", 0);

    /*
     *  The link ended while the start of the old file was copied
     */
    put_bytes("origin/z", -1, 50);
    make_copy("1002");
    in_root("mkdir -p kept/db/.part-1002/store && head -c 70000 origin/z >kept/db/.part-1002/store/z");
    result += expect_int("18. a file that grew", ship("1002", &link), TR2_SHIP_DONE);
    result += compare_copy("18. the second one is good", "db", "1002");
    result += expect_int("18. only the end comes", link.sent, 50 + size_of("copies/db/1002/files.jsonl"));
    end_ship(&link);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  Case 19
 ***************************************************************************/
PRIVATE int test_check(void)
{
    int result = 0;
    json_t *jn_expected = json_array();
    for(int i = 0; i < 8; i++) {
        json_array_append_new(jn_expected, json_pack("{s:s}", "msg", "A file of a kept copy is damaged"));
    }
    json_array_append_new(jn_expected, json_pack("{s:s}", "msg", "Cannot check a kept copy"));
    json_array_append_new(jn_expected, json_pack("{s:s}", "msg", "Cannot check a kept copy"));
    set_expected_results("19. the check", jn_expected, NULL, NULL, 1);
    clean_all();
    in_root("mkdir -p origin/a/empty_dir; touch origin/a/empty");
    put_bytes("origin/a/file", 0, 5000);
    put_bytes("origin/b", 0, 5000);
    make_copy("1001");
    ship_t link = {0};
    result += expect_int("19. it arrives", ship("1001", &link), TR2_SHIP_DONE);
    result += expect_check("19. it is good", "1001", "ok", 0);

    static const char *damages[] = {
        "rmdir store/a/empty_dir",
        "rm store/a/empty",
        "rmdir store/a/empty_dir; ln -s ../a store/a/empty_dir",
        "truncate -s 0 files.jsonl",
        "sed '$d' files.jsonl >t; cat t >files.jsonl; rm t",    // sed -i loses the attribute
        "tr 1 2 <files.jsonl >t; cat t >files.jsonl; rm t",     // the times
        "printf X >>files.jsonl",
        "rm files.jsonl"
    };
    for(size_t i = 0; i < ARRAY_SIZE(damages); i++) {
        in_root("cp -a kept kept.good; cd kept/db/1001; %s", damages[i]);
        result += expect_check(damages[i], "1001", "damaged", 1);
        in_root("rm -rf kept; mv kept.good kept");
    }

    /*
     *  With no descriptors, a check says nothing of the copy
     */
    char path[PATH_MAX];
    build_path(path, sizeof(path), path_kept, "db", "1001", NULL);
    tr2_check_t *check = tr2_open_check(0, path);
    struct rlimit limit;
    getrlimit(RLIMIT_NOFILE, &limit);
    struct rlimit none = {.rlim_cur = 0, .rlim_max = limit.rlim_max};
    setrlimit(RLIMIT_NOFILE, &none);
    tr2_ship_t ret;
    while((ret = tr2_check_step(check, 5)) == TR2_SHIP_BUSY) {
    }
    tr2_check_t *check_none = tr2_open_check(0, path);
    setrlimit(RLIMIT_NOFILE, &limit);
    tr2_close_check(check);
    result += expect_int("19. with no descriptors", ret, TR2_SHIP_FAILED);
    result += expect_int("19. with no descriptors from its start", check_none? TRUE: FALSE, FALSE);
    tr2_close_check(check_none);
    result += expect_check("19. it is good after it", "1001", "ok", 0);
    end_ship(&link);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *              Main
 ***************************************************************************/
int main(int argc, char *argv[])
{
    setenv("LC_ALL", "C", 1);       // the order of `ls` and of `sort`
    sys_malloc_fn_t malloc_func;
    sys_free_fn_t free_func;
    gbmem_get_json_allocators(&malloc_func, &free_func);
    json_set_alloc_funcs(malloc_func, free_func);

    unsigned long memory_check_list[] = {0, 0};
    set_memory_check_list(memory_check_list);

    init_backtrace_with_backtrace(argv[0]);
    set_show_backtrace_fn(show_backtrace_with_backtrace);

    gobj_start_up(argc, argv, NULL, NULL, NULL, NULL, NULL, NULL);

    /*
     *  The INFOs of the writes are not of this test
     */
    gobj_log_add_handler("stdout", "stdout", LOG_OPT_UP_WARNING, 0);
    gobj_log_register_handler("testing", 0, capture_log_write, 0);
    gobj_log_add_handler("test_capture", "testing", LOG_OPT_UP_WARNING, 0);

    build_path(path_test, sizeof(path_test), getenv("HOME"), "tests_yuneta", "tr_ship_copy", NULL);
    build_path(path_kept, sizeof(path_kept), path_test, "kept", NULL);
    mkrdir(path_test, 02770);

    int result = test_store();
    result += test_next_copy();
    for(uint32_t with_seed = 1; with_seed <= 6 && result == 0; with_seed++) {
        result += test_random(argc > 1? (uint32_t)atoi(argv[1]) + with_seed: with_seed);
    }
    result += test_cut_file();
    result += test_refused();
    result += test_liar();
    result += test_damaged();
    result += test_plain_directory();
    result += test_gone();
    result += test_lists();
    result += test_with_loop();
    result += test_disk_fails();
    result += test_bad_keeper();
    result += test_links();
    result += test_removal();
    result += test_listing(FALSE);
    result += test_listing(TRUE);
    result += test_limits();
    result += test_link_ends();
    result += test_check();
    if(result == 0) {
        rmrdir(path_test);
    }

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
