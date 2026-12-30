/****************************************************************************
 *          test_store_journal.c
 *
 *  The journal of a store (tranger2_open_journal()), and a simple program that
 *  makes a second store with it: `replica`. See DESIGN-live-replica.md.
 *
 *      1. A store that nobody writes: the base is the store, with no rounds.
 *      2. With RANDOM writes between each two units of the walk and between
 *         the rounds (random_store.h). After EACH round the replica is the
 *         store, byte by byte, and with the same times. And with each base, a new
 *         replica is too. Plain and encrypted, with epochs that end soon.
 *      3. The controls of case 2: the same with one kind of what the store says
 *         dropped, for each one of the five kinds. The replica must NOT be
 *         the store.
 *      4. The epochs: only the last two stay, one goes after the other, and the
 *         first one of a new open goes after none.
 *      5. What is refused.
 *      6. The store closed: the journal ends, and it says it once.
 *      7. A topic renamed while the base is listed, also in the round that
 *         ends the list: it is listed again.
 *      8. The disk of the journal is full (__wrap_write()): the journal ends,
 *         the store goes on, and another journal can begin.
 *      9. What a round says, and no more: ranges with more rows written again
 *         than what is noted one by one, a file that begins with a hole, and a
 *         topic renamed after an append.
 *     10. What the open of a topic cuts after a power cut.
 *     11. Half done: a directory whose first file cannot be made, a row written
 *         in half, a cut with an fsync() that fails. The replica is the store.
 *         A read of a user flag, that opens a file to write, makes no round.
 *     12. A symbolic link in the store: the journal ends, and it says which one.
 *
 *  Each step of the walk is ONE unit of work: the test makes the timer of the
 *  slice always over (__wrap_test_msectimer()).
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
#include <sys/stat.h>
#include <sys/wait.h>

#include <gobj.h>
#include <kwid.h>
#include <yev_loop.h>
#include <timeranger2.h>
#include <tr2_journal.h>
#include <tr_treedb.h>
#include <helpers.h>
#include <testing.h>

#include "random_store.h"

#define APP         "test_store_journal"
#define DATABASE    "tr_store_journal"
#define BIG         (256*1024*1024)
#define LINE_SIZE   (64*1024)

/***************************************************************
 *              Structures
 ***************************************************************/
/*
 *  Who reads the journal and makes a replica in `<path_test>/<name>`
 */
typedef struct {
    const char *name;
    json_int_t epoch;       // 0: it has nothing
    json_int_t round;
    int segment;
    FILE *file;
    json_t *files;          // [{"file", "ino", "born"}], the first one is the number 1
    BOOL exact;             // the store is the one of the round that is applied
    int rounds;
    int whole;              // files that came whole, that grew, and ranges
    int grown;
    int ranges;
    int holes;              // files that came whole, and begin with a hole
    int renames;
    int epochs;
    char why[PATH_MAX + 200];   // what does not match
} reader_t;

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE char path_journals[PATH_MAX];

PRIVATE BOOL one_unit = FALSE;      // each step of the walk does one unit
PRIVATE int writes_to_fail = 0;     // the disk is full from this write() of the journal
PRIVATE int changes = 0;            // the times that the journal said that there is something
PRIVATE BOOL no_new_file = FALSE;   // no file of the store can be made
PRIVATE BOOL no_fsync = FALSE;
PRIVATE BOOL half_rows = FALSE;     // a write in a md2 file is of the half of its bytes

typedef enum {
    SAY_ALL = 0, DROP_CHANGED, DROP_REPLACED, DROP_RENAMED, DROP_OPENED, DROP_REWRITTEN
} drop_t;
PRIVATE drop_t drop = SAY_ALL;

/***************************************************************
 *              Prototypes
 ***************************************************************/
BOOL __real_test_msectimer(uint64_t value);
BOOL __wrap_test_msectimer(uint64_t value);
ssize_t __real_write(int fd, const void *bf, size_t size);
ssize_t __wrap_write(int fd, const void *bf, size_t size);
int __real_newfile(const char *path, int rpermission, BOOL overwrite);
int __wrap_newfile(const char *path, int rpermission, BOOL overwrite);
int __real_fsync(int fd);
int __wrap_fsync(int fd);
int __real_rmrdir(const char *path);
int __wrap_rmrdir(const char *path);
void tr2_note_replaced(const char *path);   // tr2_note.h is not installed
void __real_tr2_journal_note_changed(const char *path);
void __wrap_tr2_journal_note_changed(const char *path);
void __real_tr2_journal_note_replaced(const char *path);
void __wrap_tr2_journal_note_replaced(const char *path);
void __real_tr2_journal_note_renamed(const char *from, const char *to);
void __wrap_tr2_journal_note_renamed(const char *from, const char *to);
void __real_tr2_journal_note_opened(const char *path, int fd);
void __wrap_tr2_journal_note_opened(const char *path, int fd);
void __real_tr2_journal_note_rewritten(const char *path, off_t offset, size_t size);
void __wrap_tr2_journal_note_rewritten(const char *path, off_t offset, size_t size);

BOOL __wrap_test_msectimer(uint64_t value)
{
    return one_unit? TRUE: __real_test_msectimer(value);
}

ssize_t __wrap_write(int fd, const void *bf, size_t size)
{
    char link[64];
    char path[PATH_MAX];
    if(writes_to_fail > 0 || half_rows) {
        snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
        ssize_t len = readlink(link, path, sizeof(path) - 1);
        path[len > 0? len: 0] = 0;
        if(half_rows && strstr(path, ".md2")) {
            return __real_write(fd, bf, size/2);
        }
        if(writes_to_fail > 0 && strstr(path, ".rounds") && --writes_to_fail == 0) {
            writes_to_fail = 1;     // and all the next ones
            errno = ENOSPC;
            return size > 10 && __real_write(fd, bf, size/2) > 0? (ssize_t)(size/2): -1;
        }
    }
    return __real_write(fd, bf, size);
}

int __wrap_newfile(const char *path, int rpermission, BOOL overwrite)
{
    if(no_new_file) {
        errno = ENOSPC;
        return -1;
    }
    return __real_newfile(path, rpermission, overwrite);
}

int __wrap_fsync(int fd)
{
    if(no_fsync) {
        errno = EIO;
        return -1;
    }
    return __real_fsync(fd);
}

void __wrap_tr2_journal_note_changed(const char *path)
{
    if(drop != DROP_CHANGED) {
        __real_tr2_journal_note_changed(path);
    }
}

void __wrap_tr2_journal_note_replaced(const char *path)
{
    if(drop != DROP_REPLACED) {
        __real_tr2_journal_note_replaced(path);
    }
}

void __wrap_tr2_journal_note_renamed(const char *from, const char *to)
{
    if(drop != DROP_RENAMED) {
        __real_tr2_journal_note_renamed(from, to);
    }
}

void __wrap_tr2_journal_note_opened(const char *path, int fd)
{
    if(drop != DROP_OPENED) {
        __real_tr2_journal_note_opened(path, fd);
    }
}

void __wrap_tr2_journal_note_rewritten(const char *path, off_t offset, size_t size)
{
    if(drop != DROP_REWRITTEN) {
        __real_tr2_journal_note_rewritten(path, offset, size);
    }
}

/***************************************************************
 *              Helpers
 ***************************************************************/
PRIVATE json_t *fill_store(BOOL encrypted, BOOL compressed)
{
    in_root("rm -rf journals replica fresh; mkdir journals");
    return fill_random_store(encrypted, compressed);
}

PRIVATE void on_changed(void *user_data)
{
    changes++;
}

PRIVATE json_int_t in_report(tranger2_journal_t *journal, const char *field)
{
    json_t *jn_report = tranger2_journal_report(journal);
    json_int_t value = kw_get_int(0, jn_report, field, -1, KW_REQUIRED);
    JSON_DECREF(jn_report)
    return value;
}

/***************************************************************************
 *  Is the replica the store? The same tree, bytes and times. The files of
 *  the keys K000..K004 of tracks have times made by the test (age_key())
 ***************************************************************************/
PRIVATE int same_as_store(const char *name, BOOL show)
{
    static const char *list =
        "find . '(' -path './*/disks/*' -o -path './*/.deleted_key.*' ')' -prune -o "
        "-type d -printf '%P/\\n' -o -type f ! -name '*.new' ! -name '*.tmp' "
        "'(' -path './tracks/keys/K00[0-4]/*' -printf '%P %s\\n' -o -printf '%P %s %T@\\n' ')' | sort";
    char command[1200];
    snprintf(command, sizeof(command),
        "(cd store && %s) >list1; (cd '%s' && %s) >list2; diff list1 list2 %s && "
        "! diff -r -x disks -x '.deleted_key.*' store '%s' | grep -vE '^Only in .*[.](new|tmp)$' %s",
        list, name, list, show? "| head -20 >&2 && cmp -s list1 list2": ">/dev/null",
        name, show? ">&2": ">/dev/null"
    );
    return in_root(command);
}

/***************************************************************
 *              Who reads the journal
 ***************************************************************/
PRIVATE int no_match(reader_t *reader, const char *msg, const char *path)
{
    if(!reader->why[0]) {
        snprintf(reader->why, sizeof(reader->why), "%s: '%s', epoch %ld, round %ld",
            msg, path, (long)reader->epoch, (long)reader->round
        );
    }
    return -1;
}

PRIVATE void replica_path(reader_t *reader, char *path, size_t size, const char *rel)
{
    build_path(path, size, path_test, reader->name, rel, NULL);
}

PRIVATE void epoch_path(char *path, size_t size, json_int_t epoch, const char *file)
{
    char name[32];
    snprintf(name, sizeof(name), "%ld", (long)epoch);
    build_path(path, size, path_journals, "store", name, file, NULL);
}

PRIVATE json_t *read_epoch(json_int_t epoch)
{
    char path[PATH_MAX];
    epoch_path(path, sizeof(path), epoch, "epoch.json");
    json_error_t error;
    return json_load_file(path, 0, &error);
}

PRIVATE int expect_epoch(const char *what, json_int_t epoch, const char *min_read_version, BOOL encrypted)
{
    json_t *jn_epoch = read_epoch(epoch);
    int ret = expect_int(what, strcmp(kw_get_str(0, jn_epoch, "min_read_version", "x", 0), min_read_version), 0);
    ret += expect_int(what, kw_get_bool(0, jn_epoch, "encrypted", !encrypted, 0), encrypted);
    JSON_DECREF(jn_epoch)
    return ret;
}

PRIVATE json_t *read_line(FILE *file)
{
    static char line[LINE_SIZE];
    if(!fgets(line, sizeof(line), file) || !strchr(line, '\n')) {
        return NULL;
    }
    return json_loads(line, JSON_DECODE_ANY, NULL);
}

PRIVATE void close_reader(reader_t *reader)
{
    if(reader->file) {
        fclose(reader->file);
        reader->file = NULL;
    }
    JSON_DECREF(reader->files)
}

PRIVATE BOOL open_segment(reader_t *reader, int segment)
{
    char path[PATH_MAX];
    char name[32];
    snprintf(name, sizeof(name), "%06d.rounds", segment);
    epoch_path(path, sizeof(path), reader->epoch, name);
    FILE *file = fopen(path, "r");
    if(!file) {
        return FALSE;
    }
    close_reader(reader);
    reader->file = file;
    reader->files = json_array();
    reader->segment = segment;
    json_t *jn_first = read_line(file);
    if(kw_get_int(0, jn_first, "segment", 0, 0) != segment ||
            kw_get_int(0, jn_first, "round", -1, 0) != reader->round) {
        no_match(reader, "the first line of a segment", path);
    }
    JSON_DECREF(jn_first)
    return TRUE;
}

/***************************************************************************
 *  The lines of the next round, NULL: there is none. What has no end of round
 *  is not read.
 ***************************************************************************/
PRIVATE json_t *next_round(reader_t *reader)
{
    for(;;) {
        long begin = ftell(reader->file);
        json_t *jn_lines = json_array();
        json_t *jn_line;
        while((jn_line = read_line(reader->file))) {
            json_array_append_new(jn_lines, jn_line);
            if(json_object_get(jn_line, "round")) {
                if(kw_get_int(0, jn_line, "round", 0, 0) != reader->round + 1 ||
                        kw_get_int(0, jn_line, "lines", 0, 0) != (json_int_t)json_array_size(jn_lines) - 1) {
                    no_match(reader, "the end of a round", "");
                }
                reader->round++;
                return jn_lines;
            }
        }
        JSON_DECREF(jn_lines)
        fseek(reader->file, begin, SEEK_SET);
        if(!open_segment(reader, reader->segment + 1)) {
            return NULL;
        }
    }
}

/***************************************************************************
 *  Bytes of a file of the store, now, to the same place of the replica
 ***************************************************************************/
PRIVATE int bring_bytes(int from_fd, int to_fd, json_int_t from, json_int_t to)
{
    static char bf[64*1024];
    while(from < to) {
        ssize_t ln = pread(from_fd, bf, (size_t)MIN((json_int_t)sizeof(bf), to - from), (off_t)from);
        if(ln <= 0 || pwrite(to_fd, bf, (size_t)ln, (off_t)from) != ln) {
            return -1;
        }
        from += ln;
    }
    return 0;
}

/***************************************************************************
 *  A file of the store, if it is still the one of the line. -1: it is not
 ***************************************************************************/
PRIVATE int open_in_store(const char *rel, json_int_t ino, json_int_t born, json_int_t *size)
{
    char path[PATH_MAX];
    struct statx stx;
    build_path(path, sizeof(path), path_store, rel, NULL);
    int fd = open(path, O_RDONLY|O_NOFOLLOW|O_CLOEXEC);
    if(fd < 0 || statx(fd, "", AT_EMPTY_PATH, STATX_BASIC_STATS|STATX_BTIME, &stx) < 0 ||
            (json_int_t)stx.stx_ino != ino ||
            (json_int_t)stx.stx_btime.tv_sec*1000000000 + (json_int_t)stx.stx_btime.tv_nsec != born) {
        if(fd >= 0) {
            close(fd);
        }
        return -1;
    }
    *size = (json_int_t)stx.stx_size;
    return fd;
}

PRIVATE void set_mtime(const char *path, json_int_t mtime)
{
    struct timespec times[2];
    times[0].tv_sec = times[1].tv_sec = (time_t)(mtime / 1000000000);
    times[0].tv_nsec = times[1].tv_nsec = (long)(mtime % 1000000000);
    utimensat(AT_FDCWD, path, times, 0);
}

/***************************************************************************
 *  A line with bytes. With `exact`, all that it says must be so
 ***************************************************************************/
PRIVATE int apply_bytes(
    reader_t *reader,
    json_t *jn_file,
    json_int_t from,
    json_int_t to,
    BOOL is_new,
    BOOL in_place,
    json_t *jn_mtimes,
    json_int_t mtime
)
{
    const char *rel = kw_get_str(0, jn_file, "file", "", 0);
    char path[PATH_MAX];
    struct stat st;
    json_int_t size = 0;
    int ret = 0;
    replica_path(reader, path, sizeof(path), rel);
    int from_fd = open_in_store(rel, kw_get_int(0, jn_file, "ino", 0, 0), kw_get_int(0, jn_file, "born", 0, 0), &size);
    if(from_fd < 0) {
        return reader->exact? no_match(reader, "it is not in the store, or it is another one", rel): 0;
    }
    if(is_new) {
        char *slash = strrchr(path, '/');
        *slash = 0;
        mkrdir(path, 02770);    // a new file can have a new directory, that nobody says
        *slash = '/';
        unlink(path);
    }
    int to_fd = open(path, O_WRONLY|O_CLOEXEC|(is_new? O_CREAT|O_EXCL: 0), 0660);
    if(to_fd < 0 || fstat(to_fd, &st) < 0) {
        ret = no_match(reader, "it is not in the replica", rel);
    } else if(reader->exact && !in_place && size != to) {
        ret = no_match(reader, "the size in the store is another one", rel);
    } else if(reader->exact && !is_new && !in_place && (json_int_t)st.st_size != from) {
        ret = no_match(reader, "the size in the replica is another one", rel);
    } else if((json_int_t)st.st_size < (is_new? 0: in_place? to: from)) {
        ret = no_match(reader, "the replica is shorter", rel);
    } else if(size >= to) {
        if(is_new && ftruncate(to_fd, (off_t)to) < 0) {
            ret = no_match(reader, "the size cannot be set", rel);
        }
        if(ret == 0 && bring_bytes(from_fd, to_fd, from, to) < 0) {
            ret = no_match(reader, "the bytes cannot be written", rel);
        }
        if(!in_place) {
            json_object_set_new(jn_mtimes, path, json_integer(mtime));
        } else {
            json_object_set(jn_mtimes, path, json_object_get(jn_mtimes, path));     // after this write
        }
    }   // else it was cut later, and a round says it
    if(to_fd >= 0) {
        close(to_fd);
    }
    close(from_fd);
    return ret;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void apply_round(reader_t *reader, json_t *jn_lines) // owned
{
    json_t *jn_mtimes = json_object();
    json_t *jn_said = json_object();
    int idx; json_t *jn_line;
    BOOL sizes = FALSE;
    json_array_foreach(jn_lines, idx, jn_line) {
        char path[PATH_MAX];
        char to[PATH_MAX];
        const char *rel;
        if(json_is_array(jn_line)) {
            json_int_t v[5] = {0};
            for(size_t i = 0; i < json_array_size(jn_line) && i < ARRAY_SIZE(v); i++) {
                v[i] = json_integer_value(json_array_get(jn_line, i));
            }
            sizes = TRUE;
            rel = kw_get_str(0, json_array_get(reader->files, (size_t)v[0] - 1), "file", "", 0);
            if(json_object_get(jn_said, rel)) {
                no_match(reader, "a file is said twice", rel);
            }
            json_object_set_new(jn_said, rel, json_true());
            reader->holes += v[4] && v[1]? 1: 0;
            reader->whole += v[4]? 1: 0;
            reader->grown += v[4]? 0: 1;
            apply_bytes(reader, json_array_get(reader->files, (size_t)v[0] - 1),
                v[1], v[2], v[4]? TRUE: FALSE, FALSE, jn_mtimes, v[3]);
        } else if(json_object_get(jn_line, "file")) {
            json_array_append(reader->files, jn_line);
        } else if(json_object_get(jn_line, "write")) {
            json_int_t offset = kw_get_int(0, jn_line, "offset", 0, 0);
            reader->ranges++;
            apply_bytes(reader,
                json_array_get(reader->files, (size_t)kw_get_int(0, jn_line, "write", 0, 0) - 1),
                offset, offset + kw_get_int(0, jn_line, "size", 0, 0), FALSE, TRUE, jn_mtimes, 0
            );
        } else if((rel = json_string_value(json_object_get(jn_line, "directory")))) {
            replica_path(reader, path, sizeof(path), rel);
            if(!is_directory(path) && mkrdir(path, 02770) < 0) {     // the ones that it needs, too
                no_match(reader, "the directory cannot be made", rel);
            }
        } else if((rel = json_string_value(json_object_get(jn_line, "removed")))) {
            replica_path(reader, path, sizeof(path), rel);
            if(sizes) {
                no_match(reader, "a name after a size", rel);
            }
            if(is_directory(path)) {
                rmrdir(path);
            } else {
                unlink(path);
            }
        } else if((rel = json_string_value(json_object_get(jn_line, "renamed")))) {
            replica_path(reader, path, sizeof(path), rel);
            replica_path(reader, to, sizeof(to), kw_get_str(0, jn_line, "to", "", 0));
            if(sizes) {
                no_match(reader, "a name after a size", rel);
            }
            reader->renames++;
            if(!reader->exact || (rename(path, to) < 0 && errno != ENOENT)) {   // made and renamed in one round
                no_match(reader, "it cannot be renamed", rel);
            }
        } else if(!json_object_get(jn_line, "round")) {
            no_match(reader, "a line that nobody knows", "");
        }
    }
    const char *path; json_t *jn_mtime;
    json_object_foreach(jn_mtimes, path, jn_mtime) {
        set_mtime(path, json_integer_value(jn_mtime));
    }
    JSON_DECREF(jn_mtimes)
    JSON_DECREF(jn_said)
    JSON_DECREF(jn_lines)
    reader->rounds++;
}

/***************************************************************************
 *  All the rounds that there are after the one that it has, also the ones of the
 *  next epoch
 ***************************************************************************/
PRIVATE int read_rounds(reader_t *reader, json_int_t epoch)
{
    for(;;) {
        json_t *jn_lines;
        while((jn_lines = next_round(reader))) {
            apply_round(reader, jn_lines);
        }
        if(reader->epoch == epoch) {
            return reader->why[0]? -1: 0;
        }
        json_t *jn_epoch = read_epoch(epoch);
        if(kw_get_int(0, jn_epoch, "after`epoch", 0, 0) != reader->epoch ||
                kw_get_int(0, jn_epoch, "after`round", 0, 0) != reader->round) {
            JSON_DECREF(jn_epoch)
            return no_match(reader, "the next epoch does not go after it", "");
        }
        JSON_DECREF(jn_epoch)
        reader->epoch = epoch;
        reader->round = 0;
        reader->epochs++;
        if(!open_segment(reader, 1)) {
            return no_match(reader, "an epoch with no segment", "");
        }
    }
}

/***************************************************************************
 *  A replica from nothing: the base, and the rounds of its walk. The store is
 *  the one of `base_round`
 ***************************************************************************/
PRIVATE int read_base(reader_t *reader, const char *name, json_int_t epoch)
{
    char path[PATH_MAX];
    memset(reader, 0, sizeof(*reader));
    reader->name = name;
    reader->epoch = epoch;
    snprintf(path, sizeof(path), "rm -rf '%s'; mkdir '%s'", name, name);
    in_root(path);

    json_t *jn_epoch = read_epoch(epoch);
    json_int_t walk_round = kw_get_int(0, jn_epoch, "walk_round", -1, 0);
    json_int_t base_round = kw_get_int(0, jn_epoch, "base_round", -1, 0);
    JSON_DECREF(jn_epoch)
    epoch_path(path, sizeof(path), epoch, "files.jsonl");
    FILE *list = fopen(path, "r");
    if(!list || walk_round < 0 || base_round < walk_round) {
        return no_match(reader, "there is no base", path);
    }
    json_t *jn_line;
    while((jn_line = read_line(list))) {
        const char *rel = json_string_value(json_array_get(jn_line, 0));
        json_int_t size = json_integer_value(json_array_get(jn_line, 1));
        json_int_t now = 0;
        replica_path(reader, path, sizeof(path), rel);
        if(rel[strlen(rel) - 1] == '/') {
            mkdir(path, 02770);
        } else {
            int from_fd = open_in_store(rel, json_integer_value(json_array_get(jn_line, 3)),
                json_integer_value(json_array_get(jn_line, 4)), &now
            );
            int to_fd = from_fd < 0? -1: open(path, O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC, 0660);
            if(to_fd >= 0) {
                if(bring_bytes(from_fd, to_fd, 0, MIN(size, now)) < 0) {
                    no_match(reader, "the bytes of the base", rel);
                }
                close(to_fd);
                set_mtime(path, json_integer_value(json_array_get(jn_line, 2)));
            } else if(from_fd >= 0) {
                no_match(reader, "a file of the base cannot be made", rel);
            }
            if(from_fd >= 0) {
                close(from_fd);
            }
        }
        JSON_DECREF(jn_line)
    }
    fclose(list);

    if(!open_segment(reader, 1)) {
        return no_match(reader, "an epoch with no segment", "");
    }
    json_t *jn_lines;
    reader->exact = TRUE;
    while(reader->round < base_round && (jn_lines = next_round(reader))) {
        if(reader->round <= walk_round) {
            int idx;
            json_array_foreach(jn_lines, idx, jn_line) {
                if(json_object_get(jn_line, "file")) {
                    json_array_append(reader->files, jn_line);
                }
            }
            JSON_DECREF(jn_lines)
        } else {
            reader->exact = FALSE;  // the store is the one of a later round
            apply_round(reader, jn_lines);
            reader->exact = TRUE;
        }
    }
    if(reader->round != base_round) {
        no_match(reader, "a round of the base is not there", "");
    }
    return reader->why[0]? -1: 0;
}

/***************************************************************************
 *  Case 1
 ***************************************************************************/
PRIVATE int test_quiet_store(void)
{
    int result = 0;
    reader_t reader = {0};
    set_expected_results("1. a store that nobody writes", NULL, NULL, NULL, 1);
    json_t *tranger = fill_store(FALSE, TRUE);
    changes = 0;
    tranger2_journal_t *journal = tranger2_open_journal(tranger, path_journals, BIG, on_changed, NULL);
    result += expect_int("1. it opens", journal? 1: 0, 1);
    result += expect_int("1. the walk ends", tranger2_journal_step(journal, 0), 0);
    result += expect_int("1. and no more", tranger2_journal_step(journal, 0), 0);
    result += expect_int("1. nothing changed", changes, 0);
    result += expect_int("1. no round", tranger2_journal_round(journal), 0);
    result += expect_int("1. its round", (long)in_report(journal, "round"), 0);
    result += expect_int("1. the round of its base", (long)in_report(journal, "base_round"), 0);
    result += expect_int("1. its files", (long)in_report(journal, "files") > 100, TRUE);
    result += expect_int("1. the base", read_base(&reader, "replica", in_report(journal, "epoch")), 0);
    result += expect_int("1. it is the store", same_as_store("replica", TRUE), 0);
    result += expect_int("1. the mark", in_root(
        "test -f journals/.ready/store && ln journals/.ready/store old_mark"), 0);

    append(tranger, "tracks", "K001", DAY1 + N_DAYS*ONE_DAY);
    append(tranger, "tracks", "K001", DAY1 + N_DAYS*ONE_DAY);
    result += expect_int("1. it is said once", changes, 1);
    result += expect_int("1. a round", tranger2_journal_round(journal), 1);
    result += expect_int("1. one more", (long)in_report(journal, "round"), 1);
    result += expect_int("1. its two files", (long)in_report(journal, "round_files"), 2);
    result += expect_int("1. no other round", tranger2_journal_round(journal), 0);
    result += expect_int("1. the round is read", read_rounds(&reader, in_report(journal, "epoch")), 0);
    result += expect_int("1. it is the store again", same_as_store("replica", TRUE), 0);
    result += expect_int("1. another mark", in_root(
        "! test journals/.ready/store -ef old_mark && rm old_mark"), 0);
    append(tranger, "tracks", "K001", DAY1 + N_DAYS*ONE_DAY);
    result += expect_int("1. and it is said again", changes, 2);
    append(tranger, "tracks", "a \"key\" \\ of Logroño", DAY1);     // its name is not plain in a json
    result += expect_int("1. nobody else can read them", in_root(
        "test -z \"$(find journals -type f -perm /007)\""), 0);

    tranger2_close_journal(journal);        // with its last round
    result += expect_int("1. the last round", read_rounds(&reader, reader.epoch), 0);
    result += expect_int("1. two rounds", reader.rounds, 2);
    result += expect_int("1. it is the store at the end", same_as_store("replica", TRUE), 0);
    close_reader(&reader);
    close_store(tranger);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  Rows that were written before, written again: a flag, or a wipe. The first
 *  WIPED rows of the key are for the wipes
 ***************************************************************************/
#define IN_PLACE_ROWS   300
#define WIPED           100

PRIVATE void write_in_place(json_t *tranger, int *wiped)
{
    for(int i = pick(5); i >= 0; i--) {
        if(pick(4) == 0 && *wiped < WIPED) {
            tranger2_delete_instance(tranger, "tracks", "IN_PLACE", DAY1, (uint64_t)++(*wiped), TRUE);
        } else {
            tranger2_set_user_flag(tranger, "tracks", "IN_PLACE", DAY1,
                (uint64_t)(WIPED + 1 + pick(IN_PLACE_ROWS - WIPED)), 1u << pick(16), pick(2)? TRUE: FALSE);
        }
    }
    if(pick(3) == 0) {
        append(tranger, "tracks", "IN_PLACE", DAY1);
    }
}

/***************************************************************************
 *  Cases 2 and 3. Return 0: the replica was always the store, 1: it was not,
 *  -1: the test does not work
 ***************************************************************************/
PRIVATE int journal_with_writes(
    uint32_t with_seed,
    int writes,
    BOOL encrypted,
    json_int_t max_bytes,
    BOOL show
)
{
    uint64_t t0 = time_in_milliseconds_monotonic();
    reader_t reader = {0};
    reader_t fresh = {0};
    json_int_t base_of = 0;     // the epoch whose base was read
    int bases = 0;
    int wiped = 0;
    int ret = 0;
    seed = with_seed;
    json_t *tranger = fill_store(encrypted, with_seed % 2);
    if(!tranger) {
        return fail("the store", "cannot make it");
    }
    for(int i = 0; i < IN_PLACE_ROWS; i++) {
        append(tranger, "tracks", "IN_PLACE", DAY1);
    }
    changes = 0;
    drop_t to_drop = drop;
    tranger2_journal_t *journal = tranger2_open_journal(tranger, path_journals, max_bytes, on_changed, NULL);
    if(!journal) {
        return fail("the journal", "refused");
    }
    one_unit = TRUE;
    for(int done = 0; done < writes && ret == 0; ) {
        int before = changes;
        if(tranger2_journal_step(journal, 1) < 0) {
            ret = -1;
            break;
        }
        if(pick(100) < 2 || base_of == in_report(journal, "epoch")) {   // some units of the walk with nothing
            one_unit = FALSE;
            if(pick(8)) {
                random_write(tranger, FALSE);
            } else {
                write_in_place(tranger, &wiped);
            }
            one_unit = TRUE;
            done++;
            before = changes;
        }
        BOOL new_base = in_report(journal, "base_round") >= 0 && base_of != in_report(journal, "epoch");
        if(!new_base && pick(3)) {
            continue;
        }
        int written = tranger2_journal_round(journal);
        if(written < 0 || (written > 0 && before == 0)) {
            ret = fail("the round", "it failed, or nobody was told of it");
            break;
        }
        json_int_t epoch = in_report(journal, "epoch");
        if(new_base && in_report(journal, "base_round") >= 0) {
            base_of = epoch;
            bases++;
            close_reader(&fresh);
            if(read_base(&fresh, "fresh", epoch) < 0 || read_rounds(&fresh, epoch) < 0 ||
                    same_as_store("fresh", show) != 0) {
                if(show) {
                    fail("the replica from the base", fresh.why);
                }
                ret = 1;
            }
            if(!reader.name) {
                read_base(&reader, "replica", epoch);
            }
        }
        if(reader.name && ret == 0 && written > 0 &&
                (read_rounds(&reader, epoch) < 0 || same_as_store("replica", show) != 0)) {
            if(show) {
                fail("the replica after a round", reader.why);
            }
            ret = 1;
        }
    }
    one_unit = FALSE;
    drop = to_drop;
    if(show) {
        json_t *jn_report = tranger2_journal_report(journal);
        char *report = json2uglystr(jn_report);
        printf("  %lu ms, seed %u%s: %d rounds, %d bases, %d epochs, %d files whole, %d grown, %d ranges, %d renames; %s\n",
            (unsigned long)(time_in_milliseconds_monotonic() - t0), with_seed, encrypted? ", encrypted": "",
            reader.rounds, bases, reader.epochs, reader.whole, reader.grown, reader.ranges, reader.renames, report);
        GBMEM_FREE(report)
        JSON_DECREF(jn_report)
        if(ret == 0 && (reader.rounds < writes/8 || !reader.whole || !reader.grown || !reader.ranges || !reader.renames ||
                (max_bytes != BIG && (reader.epochs < 2 || bases < 2)))) {
            ret = fail("the run", "it does not have everything");
        }
    }
    close_reader(&reader);
    close_reader(&fresh);
    tranger2_close_journal(journal);
    close_store(tranger);
    return ret;
}

PRIVATE int test_with_writes(void)
{
    static const struct {
        uint32_t seed;
        BOOL encrypted;
        json_int_t max_bytes;
    } runs[] = {
        {1, FALSE, BIG}, {2, TRUE, BIG}, {3, FALSE, 40*1024}, {4, TRUE, 40*1024}
    };
    static const char *kinds[] = {"", "changed", "replaced", "renamed", "opened", "rewritten"};
    int result = 0;
    set_expected_results("2. the replica is the store after each round", NULL, NULL, NULL, 1);
    for(size_t i = 0; i < ARRAY_SIZE(runs); i++) {
        result += expect_int("2. the replica",
            journal_with_writes(runs[i].seed, 300, runs[i].encrypted, runs[i].max_bytes, TRUE), 0);
    }
    result += test_json(NULL);

    set_expected_results("3. the controls: one kind of what the store says is dropped", NULL, NULL, NULL, 1);
    for(drop_t kind = DROP_CHANGED; kind <= DROP_REWRITTEN; kind++) {
        drop = kind;
        int ret = journal_with_writes(1, 300, FALSE, BIG, FALSE);
        drop = SAY_ALL;
        result += expect_int(kinds[kind], ret, 1);
    }
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  An old epoch goes with its epoch.json first: who reads its other files knows it by that
 ***************************************************************************/
PRIVATE int epochs_removed = 0;
PRIVATE int epochs_removed_badly = 0;

int __wrap_rmrdir(const char *path)
{
    char epoch_file[PATH_MAX];
    build_path(epoch_file, sizeof(epoch_file), path, "epoch.json", NULL);
    if(strncmp(path, path_journals, strlen(path_journals)) == 0) {
        epochs_removed++;
        epochs_removed_badly += access(epoch_file, F_OK) == 0? 1: 0;
    }
    return __real_rmrdir(path);
}

/***************************************************************************
 *  Cases 4, 5 and 6
 ***************************************************************************/
PRIVATE int test_epochs(void)
{
    int result = 0;
    char path[PATH_MAX];

    /*----------------------------------*/
    set_expected_results("4. the epochs", NULL, NULL, NULL, 1);
    json_t *tranger = fill_store(FALSE, FALSE);
    tranger2_journal_t *journal = tranger2_open_journal(tranger, path_journals, 4*1024, NULL, NULL);
    json_int_t first = in_report(journal, "epoch");
    json_int_t last = first;
    int epochs = 1;
    for(int i = 0; i < 400; i++) {
        tranger2_journal_step(journal, 0);
        append_to(tranger, TRACKS, i % N_KEYS, 0);
        tranger2_journal_round(journal);
        json_int_t epoch = in_report(journal, "epoch");
        if(epoch != last) {
            json_t *jn_epoch = read_epoch(epoch);
            result += expect_int("4. it goes after the other one",
                (long)kw_get_int(0, jn_epoch, "after`epoch", 0, 0), (long)last);
            JSON_DECREF(jn_epoch)
            result += expect_int("4. a new one has no base", (long)in_report(journal, "base_round"), -1);
            result += expect_int("4. the last two stay",
                in_root("test $(ls journals/store | grep -c '^[0-9]*$') = 2"), 0);
            last = epoch;
            epochs++;
        }
    }
    result += expect_int("4. there are some", epochs > 3, TRUE);
    result += expect_int("4. the old ones were removed", epochs_removed >= epochs - 2, TRUE);
    result += expect_int("4. their epoch.json first", epochs_removed_badly, 0);
    result += expect_int("4. an epoch has some segments", in_root(
        "test $(ls journals/store/*/*.rounds | wc -l) -gt 8"), 0);
    tranger2_journal_step(journal, 0);
    for(int i = 0; i < N_KEYS; i++) {
        append_to(tranger, TRACKS, i, 0);
    }
    tranger2_close_journal(journal);        // its last round is too much for the epoch
    result += expect_int("4. a close begins no epoch", in_root(
        "test -f journals/store/$(ls journals/store | grep '^[0-9]*$' | tail -1)/files.jsonl"), 0);

    in_root("mkdir journals/store/mine");
    journal = tranger2_open_journal(tranger, path_journals, BIG, NULL, NULL);
    json_t *jn_epoch = read_epoch(in_report(journal, "epoch"));
    result += expect_int("4. another open goes after none", json_object_get(jn_epoch, "after")? 1: 0, 0);
    result += expect_int("4. it is a later one", in_report(journal, "epoch") > last, TRUE);
    result += expect_int("4. it says its store", strcmp(kw_get_str(0, jn_epoch, "directory", "", 0), path_store), 0);
    result += expect_int("4. only its epoch, and what is not of a journal", in_root(
        "test \"$(ls journals/store | grep -vc '^[0-9]*$')\" = 2 && test $(ls journals/store | wc -l) = 3"), 0);
    JSON_DECREF(jn_epoch)
    result += test_json(NULL);

    /*----------------------------------*/
    set_expected_results("5. what is refused",
        json_pack("[{s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}]",
            "msg", "The store has a journal already",
            "msg", "The store has no journal, journal_directory is not an absolute path",
            "msg", "The store has no journal, journal_directory cannot be resolved: it must exist",
            "msg", "The store has no journal, journal_directory is inside its directory, or holds it",
            "msg", "The store has no journal, journal_directory is inside its directory, or holds it",
            "msg", "The store has no journal, only its master can write one",
            "msg", "The store has no journal, the directory has the one of another store: give each store its journal_directory"
        ), NULL, NULL, 1
    );
    result += expect_int("5. two of them", tranger2_open_journal(tranger, path_journals, BIG, 0, 0)? 1: 0, 0);
    tranger2_close_journal(journal);
    result += expect_int("5. relative", tranger2_open_journal(tranger, "journals", BIG, 0, 0)? 1: 0, 0);
    build_path(path, sizeof(path), path_test, "nowhere", NULL);
    result += expect_int("5. it is not there", tranger2_open_journal(tranger, path, BIG, 0, 0)? 1: 0, 0);
    build_path(path, sizeof(path), path_store, "tracks", NULL);
    result += expect_int("5. inside", tranger2_open_journal(tranger, path, BIG, 0, 0)? 1: 0, 0);
    result += expect_int("5. it holds it", tranger2_open_journal(tranger, path_test, BIG, 0, 0)? 1: 0, 0);
    json_t *follower = open_store(path_test, "store", FALSE, FALSE);
    result += expect_int("5. a follower", tranger2_open_journal(follower, path_journals, BIG, 0, 0)? 1: 0, 0);
    tranger2_shutdown(follower);
    in_root("mkdir -p other");
    build_path(path, sizeof(path), path_test, "other", NULL);
    json_t *other = open_store(path, "store", TRUE, FALSE);
    result += expect_int("5. another store", tranger2_open_journal(other, path_journals, BIG, 0, 0)? 1: 0, 0);
    tranger2_shutdown(other);
    in_root("rm -rf other");
    result += test_json(NULL);

    /*----------------------------------*/
    set_expected_results("6. the store closed", json_pack("[{s:s}]",
        "msg", "The journal of the store ends, the store is closed, or its master is another one"
    ), NULL, NULL, 1);
    journal = tranger2_open_journal(tranger, path_journals, BIG, on_changed, NULL);
    tranger2_journal_step(journal, 0);
    append_to(tranger, TRACKS, 1, 0);
    close_store(tranger);
    result += expect_int("6. it failed", tranger2_journal_round(journal), -1);
    result += expect_int("6. and it says it once", tranger2_journal_round(journal), -1);
    result += expect_int("6. a step too", tranger2_journal_step(journal, 5), -1);
    json_t *jn_report = tranger2_journal_report(journal);
    result += expect_int("6. its report", kw_get_bool(0, jn_report, "failed", 0, 0), TRUE);
    result += expect_int("6. why", kw_get_str(0, jn_report, "comment", "", 0)[0] != 0, TRUE);
    JSON_DECREF(jn_report)
    tranger2_close_journal(journal);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  Case 7
 ***************************************************************************/
PRIVATE int test_renamed_in_walk(void)
{
    int result = 0;
    set_expected_results("7. a topic renamed while the base is listed", NULL, NULL, NULL, 1);
    for(int at_the_end = 0; at_the_end < 2; at_the_end++) {
        reader_t reader = {0};
        json_t *tranger = fill_store(FALSE, FALSE);
        tranger2_journal_t *journal = tranger2_open_journal(tranger, path_journals, BIG, NULL, NULL);
        json_int_t files = 0;
        json_int_t least = LLONG_MAX;
        int units = 0;
        one_unit = TRUE;
        while(tranger2_journal_step(journal, 1) > 0) {
            json_int_t now = in_report(journal, "files");
            if(now < files) {
                least = MIN(least, now);
            }
            files = now;
            units++;
            if(units == 60 || (at_the_end && units % 5 == 0 && units < 2000)) {     // the last one stays with no round
                one_unit = FALSE;
                tranger2_backup_topic(tranger, "alarms", 0, 0, TRUE, 0);
                append_to(tranger, ALARMS, units % N_KEYS, 0);
                if(!at_the_end || units % 700 == 0) {
                    tranger2_journal_round(journal);
                }
                one_unit = TRUE;
            }
        }
        one_unit = FALSE;
        result += expect_int("7. it was listed again", least < files, TRUE);
        json_t *jn_epoch = read_epoch(in_report(journal, "epoch"));
        result += expect_int("7. from a later round", kw_get_int(0, jn_epoch, "walk_round", 0, 0) > 0, TRUE);
        JSON_DECREF(jn_epoch)
        result += expect_int("7. the base", read_base(&reader, "replica", in_report(journal, "epoch")), 0);
        result += expect_int("7. it is the store", same_as_store("replica", TRUE), 0);
        close_reader(&reader);
        tranger2_close_journal(journal);
        close_store(tranger);
    }
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  Case 8
 ***************************************************************************/
PRIVATE int test_disk_full(void)
{
    int result = 0;
    reader_t reader = {0};
    set_expected_results("8. the disk is full", json_pack("[{s:s}, {s:s}]",
        "msg", "The journal of the store cannot be written",
        "msg", "The store has a journal already"
    ), NULL, NULL, 1);
    json_t *tranger = fill_store(FALSE, FALSE);
    tranger2_journal_t *journal = tranger2_open_journal(tranger, path_journals, BIG, NULL, NULL);
    tranger2_journal_step(journal, 0);
    result += expect_int("8. the base", read_base(&reader, "replica", in_report(journal, "epoch")), 0);
    append_to(tranger, TRACKS, 1, 0);
    result += expect_int("8. a good round", tranger2_journal_round(journal), 1);
    append_to(tranger, TRACKS, 2, 0);
    writes_to_fail = 1;
    result += expect_int("8. a round with half of its lines", tranger2_journal_round(journal), -1);
    result += expect_int("8. the store goes on", append(tranger, "tracks", "K003", DAY1 + ONE_DAY), 0);
    result += expect_int("8. it is over", tranger2_journal_round(journal), -1);
    result += expect_int("8. another one, and this one is not closed", tranger2_open_journal(tranger, path_journals, BIG, 0, 0)? 1: 0, 0);
    writes_to_fail = 0;
    result += expect_int("8. only the good round is read", read_rounds(&reader, reader.epoch), 0);
    result += expect_int("8. the good one", reader.rounds, 1);
    tranger2_close_journal(journal);
    result += test_json(NULL);
    close_reader(&reader);

    set_expected_results("8. there is room again", NULL, NULL, NULL, 1);
    journal = tranger2_open_journal(tranger, path_journals, BIG, NULL, NULL);
    result += expect_int("8. it opens", journal? 1: 0, 1);
    result += expect_int("8. it ends its walk", tranger2_journal_step(journal, 0), 0);
    result += expect_int("8. its base", read_base(&reader, "replica", in_report(journal, "epoch")), 0);
    result += expect_int("8. it is the store", same_as_store("replica", TRUE), 0);
    close_reader(&reader);
    tranger2_close_journal(journal);
    close_store(tranger);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  Case 9
 ***************************************************************************/
PRIVATE int test_what_is_said(void)
{
    int result = 0;
    reader_t reader = {0};
    set_expected_results("9. what a round says", NULL, NULL, NULL, 1);
    json_t *tranger = fill_store(FALSE, FALSE);
    for(int i = 0; i < 400; i++) {
        append(tranger, "tracks", "RANGES", DAY1);
    }
    tranger2_journal_t *journal = tranger2_open_journal(tranger, path_journals, BIG, NULL, NULL);
    tranger2_journal_step(journal, 0);
    result += expect_int("9. the base", read_base(&reader, "replica", in_report(journal, "epoch")), 0);
    static const struct {
        int rows;
        int step;
        int ranges;
        BOOL down;      // from the last row to the first one
    } runs[] = {
        {50, 1, 1, FALSE}, {50, 1, 1, TRUE}, {30, 3, 30, FALSE}, {64, 5, 64, TRUE},
        {65, 6, 1, FALSE}, {65, 6, 1, TRUE},
        {100, 4, 36, FALSE}     // after 65, others begin
    };
    for(size_t i = 0; i < ARRAY_SIZE(runs); i++) {
        int before = reader.ranges;
        for(int n = 0; n < runs[i].rows; n++) {
            uint64_t row = (uint64_t)(1 + (runs[i].down? runs[i].rows - 1 - n: n)*runs[i].step);
            tranger2_set_user_flag(tranger, "tracks", "RANGES", DAY1, row, (uint32_t)(i + 1), TRUE);
        }
        append(tranger, "tracks", "RANGES", DAY1);
        tranger2_set_user_flag(tranger, "tracks", "RANGES", DAY1, 401 + i, 1, TRUE);  // it goes with what grew
        result += expect_int("9. the round", tranger2_journal_round(journal), 1);
        result += expect_int("9. it is read", read_rounds(&reader, reader.epoch), 0);
        result += expect_int("9. it is the store", same_as_store("replica", TRUE), 0);
        result += expect_int("9. its ranges", reader.ranges - before, runs[i].ranges);
    }

    result += expect_epoch("9. a store that any SDK reads", reader.epoch, "", FALSE);
    age_key("K001");
    json_t *jn_zip = tranger2_compress_key_files(tranger, "tracks", "K001", DAY1 + N_DAYS*ONE_DAY);
    result += expect_int("9. files compressed", kw_get_int(0, jn_zip, "files", 0, 0) > 0, TRUE);
    JSON_DECREF(jn_zip)
    tranger2_journal_round(journal);
    append(tranger, "tracks", "K001", DAY1);
    result += expect_int("9. a record after a compressed content", tranger2_journal_round(journal), 1);
    result += expect_int("9. they are read", read_rounds(&reader, reader.epoch), 0);
    result += expect_int("9. it is the store", same_as_store("replica", TRUE), 0);
    result += expect_int("9. a file with a hole", reader.holes, 1);
    result += expect_epoch("9. it began to compress", reader.epoch, "7.36.0", FALSE);

    /*
     *  Names that end as a file that is not whole yet
     */
    create_topic(tranger, "x.new");
    append(tranger, "x.new", "x.tmp", DAY1);
    append(tranger, "tracks", "x.tmp", DAY1);
    tranger2_journal_round(journal);
    result += expect_int("9. they are read", read_rounds(&reader, reader.epoch), 0);
    result += expect_int("9. they are there", in_root(
        "test -d replica/x.new/keys/x.tmp && test -d replica/tracks/keys/x.tmp"), 0);
    result += expect_int("9. a key is deleted", tranger2_delete_key(tranger, "tracks", "x.tmp"), 0);
    tranger2_journal_round(journal);
    result += expect_int("9. it is read", read_rounds(&reader, reader.epoch), 0);
    result += expect_int("9. it is the store", same_as_store("replica", TRUE), 0);
    result += expect_int("9. and it is not there", in_root("test ! -e replica/tracks/keys/x.tmp"), 0);
    result += expect_int("9. a topic is deleted", tranger2_delete_topic(tranger, "x.new"), 0);
    tranger2_journal_round(journal);
    result += expect_int("9. it is read", read_rounds(&reader, reader.epoch), 0);
    result += expect_int("9. it is the store", same_as_store("replica", TRUE), 0);
    result += expect_int("9. and it is not there", in_root("test ! -e replica/x.new"), 0);

    append(tranger, "alarms", "OLD", DAY1);
    tranger2_journal_round(journal);
    result += expect_int("9. it is read", read_rounds(&reader, reader.epoch), 0);
    int whole = reader.whole;
    int grown = reader.grown;
    append(tranger, "alarms", "OLD", DAY1);
    append(tranger, "alarms", "OLD", DAY1 + ONE_DAY);
    append(tranger, "alarms", "NEW", DAY1);
    tranger2_backup_topic(tranger, "alarms", 0, "alarms.away", FALSE, 0);
    append(tranger, "alarms", "OLD", DAY1);
    result += expect_int("9. a topic renamed after an append", tranger2_journal_round(journal), 1);
    result += expect_int("9. it is read", read_rounds(&reader, reader.epoch), 0);
    result += expect_int("9. it is the store", same_as_store("replica", TRUE), 0);
    result += expect_int("9. what the renamed one has goes from its last size", reader.grown - grown, 2);
    result += expect_int("9. only what is new goes whole", reader.whole - whole, 10);   // 3 files of data, and the topic

    tranger2_set_keys(tranger, json_pack("{s:{s:s}}", "keys", "1", KEY_1));
    append(tranger, "tracks", "RANGES", DAY1);
    result += expect_int("9. a store that begins to encrypt", tranger2_journal_round(journal), 1);
    result += expect_int("9. it is read", read_rounds(&reader, reader.epoch), 0);
    result += expect_epoch("9. it began to encrypt", reader.epoch, "7.36.0", TRUE);
    close_reader(&reader);
    tranger2_close_journal(journal);
    close_store(tranger);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  Case 10
 ***************************************************************************/
PRIVATE int test_repair(void)
{
    int result = 0;
    reader_t reader = {0};
    set_expected_results("10. the cuts of the open of a topic", json_pack("[{s:s}, {s:s}]",
        "msg", "Records lost in a power cut, the content of the last rows of the md2 file never reached the disk: the rows were cut",
        "msg", "md2 file of the key ends in a part of a row: an append that was never acknowledged was cut back"
    ), NULL, NULL, 1);
    json_t *tranger = fill_store(FALSE, FALSE);
    close_store(tranger);
    in_root("printf 12345 >> store/tracks/keys/K004/2000-01-04.md2");
    in_root("cd store/tracks/keys/K003 && truncate -s -20 2000-01-04.json && touch -d 2001-01-01 2000-01-04.json "
        "&& touch -d 2001-01-02 2000-01-04.md2");
    tranger = open_store(path_test, "store", TRUE, FALSE);
    tranger2_journal_t *journal = tranger2_open_journal(tranger, path_journals, BIG, NULL, NULL);
    tranger2_journal_step(journal, 0);
    result += expect_int("10. the base", read_base(&reader, "replica", in_report(journal, "epoch")), 0);
    tranger2_open_topic(tranger, "tracks", TRUE);
    result += expect_int("10. the round", tranger2_journal_round(journal), 1);
    result += expect_int("10. it is read", read_rounds(&reader, reader.epoch), 0);
    result += expect_int("10. the files came whole", reader.whole >= 2, TRUE);
    result += expect_int("10. it is the store", same_as_store("replica", TRUE), 0);
    close_reader(&reader);
    tranger2_close_journal(journal);
    tranger2_shutdown(tranger);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  Case 11: what the store did before something failed is said too
 ***************************************************************************/
PRIVATE int test_half_done(void)
{
    int result = 0;
    reader_t reader = {0};
    set_expected_results("11. half done", json_pack("[{s:s}, {s:s}, {s:s}, {s:s}, {s:s}]",
        "msg", "Cannot create json file",
        "msg", "Cannot open file to write",
        "msg", "Cannot re-write record metadata, short write: the file size limit or the disk is full",
        "msg", "Cannot cut from a md2 file the rows whose content was lost: the file is damaged",
        "msg", "md2 file of the key unreadable when its cache was built: every load of the key says load_failed"
    ), NULL, NULL, 1);
    json_t *tranger = fill_store(FALSE, FALSE);
    close_store(tranger);
    in_root("cd store/tracks/keys/K003 && truncate -s -20 2000-01-04.json && touch -d 2001-01-01 2000-01-04.json "
        "&& touch -d 2001-01-02 2000-01-04.md2");
    tranger = open_store(path_test, "store", TRUE, FALSE);
    tranger2_open_topic(tranger, "alarms", TRUE);
    append(tranger, "alarms", "HALF", DAY1);
    tranger2_journal_t *journal = tranger2_open_journal(tranger, path_journals, BIG, NULL, NULL);
    tranger2_journal_step(journal, 0);
    result += expect_int("11. the base", read_base(&reader, "replica", in_report(journal, "epoch")), 0);

    tranger2_read_user_flag(tranger, "alarms", "HALF", DAY1, 1);
    result += expect_int("11. a read makes no round", tranger2_journal_round(journal), 0);

    no_new_file = TRUE;
    result += expect_int("11. no file for a new key", append(tranger, "alarms", "NEWKEY", DAY1) < 0, TRUE);
    no_new_file = FALSE;
    result += expect_int("11. its directory is there", in_root("test -d store/alarms/keys/NEWKEY"), 0);
    result += expect_int("11. the round", tranger2_journal_round(journal), 1);

    half_rows = TRUE;
    result += expect_int("11. half of a row", tranger2_write_user_flag(tranger, "alarms", "HALF", DAY1, 1, 5) < 0, TRUE);
    half_rows = FALSE;
    result += expect_int("11. the round", tranger2_journal_round(journal), 1);

    no_fsync = TRUE;
    tranger2_open_topic(tranger, "tracks", TRUE);
    no_fsync = FALSE;
    result += expect_int("11. the round", tranger2_journal_round(journal), 1);
    result += expect_int("11. they are read", read_rounds(&reader, reader.epoch), 0);
    result += expect_int("11. it is the store", same_as_store("replica", TRUE), 0);
    close_reader(&reader);
    tranger2_close_journal(journal);
    tranger2_shutdown(tranger);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  Case 12: a replica would not have what is behind a link
 ***************************************************************************/
PRIVATE int test_link_in_store(void)
{
    #define MSG_LINK "The journal of the store cannot be written, the store has something that is neither a file nor a directory"
    int result = 0;
    set_expected_results("12. a link in the store", json_pack("[{s:s, s:s}, {s:s, s:s}, {s:s}]",
        "msg", MSG_LINK,
        "path", "tracks",
        "msg", MSG_LINK,
        "path", "alarms/keys/AWAY",
        "msg", MSG_LINK
    ), NULL, NULL, 1);
    json_t *tranger = fill_store(FALSE, FALSE);
    in_root("mv store/tracks tracks.away && ln -s ../tracks.away store/tracks");
    tranger2_journal_t *journal = tranger2_open_journal(tranger, path_journals, BIG, NULL, NULL);
    result += expect_int("12. there is no list without it", tranger2_journal_step(journal, 0), -1);
    result += expect_int("12. it is over", tranger2_journal_round(journal), -1);
    tranger2_close_journal(journal);

    in_root("rm store/tracks && mv tracks.away store/tracks");
    journal = tranger2_open_journal(tranger, path_journals, BIG, NULL, NULL);
    result += expect_int("12. it is good again", tranger2_journal_step(journal, 0), 0);
    in_root("ln -s /tmp store/alarms/keys/AWAY");
    char path[PATH_MAX];
    build_path(path, sizeof(path), path_test, "store", "alarms", NULL);
    tr2_note_replaced(path);
    result += expect_int("12. a new directory with a link in it", tranger2_journal_round(journal), -1);
    tranger2_close_journal(journal);
    in_root("rm store/alarms/keys/AWAY");

    in_root("ln -s /tmp store/alarms/keys/$(printf 'A\\377')");
    journal = tranger2_open_journal(tranger, path_journals, BIG, NULL, NULL);
    result += expect_int("12. a name that is not UTF-8", tranger2_journal_step(journal, 0), -1);
    json_t *jn_report = tranger2_journal_report(journal);
    result += expect_int("12. its report", strstr(kw_get_str(0, jn_report, "comment", "", 0), "'alarms/keys/A?'")? 1: 0, 1);
    JSON_DECREF(jn_report)
    tranger2_close_journal(journal);
    in_root("rm store/alarms/keys/A*");
    close_store(tranger);
    result += test_json(NULL);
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

    /*
     *  The INFOs of the writes are not of this test
     */
    gobj_log_add_handler("stdout", "stdout", LOG_OPT_UP_WARNING, 0);
    gobj_log_register_handler("testing", 0, capture_log_write, 0);
    gobj_log_add_handler("test_capture", "testing", LOG_OPT_UP_WARNING, 0);

    build_path(path_test, sizeof(path_test), getenv("HOME"), "tests_yuneta", DATABASE, NULL);
    build_path(path_store, sizeof(path_store), path_test, "store", NULL);
    build_path(path_journals, sizeof(path_journals), path_test, "journals", NULL);
    mkrdir(path_test, 02770);
    helper_quote2doublequote(schema_files);

    int result = test_quiet_store();
    result += test_with_writes();
    result += test_epochs();
    result += test_renamed_in_walk();
    result += test_disk_full();
    result += test_what_is_said();
    result += test_repair();
    result += test_half_done();
    result += test_link_in_store();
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
