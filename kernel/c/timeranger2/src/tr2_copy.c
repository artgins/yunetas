/****************************************************************************
 *          tr2_copy.c
 *
 *          A coherent copy of a store that works, with hard links, and its
 *          restore. See DESIGN-store-copy.md.
 *
 *          A file of a store only grows, or is replaced by another one. So
 *          the copy of a file is a hard link to it and the size that it has
 *          at one instant, T1, the same for every file. The job:
 *
 *              CLEAN   removes what a job that died left, and the copies
 *                      that were deleted
 *              WALK    links every file of the store, and lists it
 *              ROUND   looks again at what the store noted since the walk
 *                      began (tr2_copy_note()). The next round has what was
 *                      noted during this one, so each one is smaller, and
 *                      the last one is done in one go: T1 is its end
 *              LIST    writes files.jsonl: the list of the walk with the
 *                      changes of the rounds
 *              MANIFEST and SYNC: the manifest, and what the disk may not
 *                      have yet is written there, by the loop (tr2_sync.h)
 *              END     the name of the copy, and SYNC again
 *              RETIRE  the copies too many go to CLEAN: not before the new
 *                      one is in the disk
 *
 *          Each state works by units: an entry, a path, a line. None of them
 *          but the last round goes on after the time of its slice.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <limits.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <linux/openat2.h>

#include <yuneta_version.h>
#include <gobj.h>
#include <helpers.h>
#include <kwid.h>

#include "tr2_copy.h"
#include "tr2_note.h"
#include "tr2_sync.h"

/***************************************************************
 *              Constants
 ***************************************************************/
#define COPY_LAST_FILES     200     // a round with these paths, or fewer, is the last one
#define COPY_MAX_ROUNDS     10      // and so is this one, whatever it has

#define COPY_WALK_LIST      "walk.jsonl"        // only while the copy is made

/***************************************************************
 *              Structures
 ***************************************************************/
typedef enum {
    COPY_CLEAN = 0,
    COPY_WALK,
    COPY_ROUND,
    COPY_LIST_WALKED,
    COPY_LIST_CHANGED,
    COPY_WRITE_MANIFEST,
    COPY_SYNC,
    COPY_END,
    COPY_RETIRE,
    COPY_DONE
} copy_state_t;

PRIVATE const char *state_names[] = {
    "clean", "walk", "rounds", "list", "list", "list", "sync", "end", "end", "done"
};

struct tranger2_copy_s {
    struct tranger2_copy_s *next;
    hgobj gobj;
    json_t *tranger;            // not owned, NULL: it was closed
    tranger2_copy_op_t op;
    int copies_kept;
    json_t *names;              // of RETIRE: what can be a copy, the oldest first
    size_t names_left;          // the ones not looked at
    int copies_seen;

    char store[PATH_MAX];       // the directory of the store, as its tranger writes it
    size_t store_len;
    char base[PATH_MAX];        // <copy_directory>/<database>
    char work[PATH_MAX];        // <base>/.new-<t0>, "": not made
    char tree[PATH_MAX];        // <work>/store
    time_t t0;

    copy_state_t state;
    copy_state_t after_clean;
    tree_walk_t walk;           // of the store, or of what is removed

    /*
     *  What the store writes meanwhile
     */
    BOOL noting;
    BOOL note_lost;             // a path could not be noted: the copy is not coherent
    json_t *noted;              // {path from the store: replaced}, since the round began
    json_t *paths;              // the ones of the round
    void *iter;                 // the next one
    BOOL last_round;
    int round_walked;           // the entries of the directories walked in the round

    /*
     *  What the rounds changed of the list of the walk
     */
    json_t *changes;            // {path: [size, mtime], or null: it is gone}. A directory ends in '/'
    json_t *removed_dirs;       // {directory: true}: nothing listed under it before is good
    int removed_seq;

    FILE *walk_list;
    FILE *list;
    char *line;                 // gbmem, COPY_LINE_SIZE

    /*
     *  What has to be in the disk before `after_sync`. With no loop, in a
     *  step with no limit of time, or with `sync_whole`, one syncfs() that
     *  blocks.
     */
    yev_loop_h yev_loop;
    int recent_s;               // a file written in these last seconds may not be in the disk
    BOOL sync_whole;            // the names of the copy, or its old files, may not be in the disk
    BOOL to_the_end;            // the step in hand has no limit of time
    json_t *to_sync;            // {path: true}
    tr2_sync_t *sync;           // the run that is on
    BOOL sync_over;             // it ended, with `sync_result`
    int sync_result;
    copy_state_t after_sync;

    /*
     *  The report
     */
    BOOL failed;
    char comment[PATH_MAX + 256];
    char copy_id[32];           // "": there is no copy yet
    char new_id[32];            // the one that it will have
    json_int_t t1;
    json_int_t files;
    json_int_t bytes;
    int rounds;
    uint64_t last_round_us;
    json_t *jn_manifest;        // what it says of the store, taken at T1
};

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE tranger2_copy_t *copy_jobs = NULL;

/***************************************************************
 *              Prototypes
 ***************************************************************/
PRIVATE void copy_failed(tranger2_copy_t *job, const char *msg, const char *path, int err);
PRIVATE int make_copy_parents(tranger2_copy_t *job, const char *rel);
PRIVATE int copy_bytes(int in, int out, off_t size, char *bf);




                    /***************************
                     *      Tools
                     ***************************/




/***************************************************************************
 *  `<root>/<rel>`: 0, or -1 with errno ENAMETOOLONG. Not build_path(): a key
 *  is written as it is.
 ***************************************************************************/
PUBLIC int tr2_join_path(char *bf, size_t bfsize, const char *root, const char *rel)
{
    int len = rel[0]? snprintf(bf, bfsize, "%s/%s", root, rel): snprintf(bf, bfsize, "%s", root);
    if(len < 0 || (size_t)len >= bfsize) {
        errno = ENAMETOOLONG;
        return -1;
    }
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_int_t tr2_mtime_of(const struct stat *st)
{
    return (json_int_t)st->st_mtim.tv_sec*1000000000 + (json_int_t)st->st_mtim.tv_nsec;
}

/***************************************************************************
 *  See tr2_copy.h
 ***************************************************************************/
PUBLIC struct timespec tr2_timespec_of(json_int_t mtime)
{
    json_int_t sec = mtime/1000000000;
    json_int_t nsec = mtime%1000000000;
    if(nsec < 0) {
        nsec += 1000000000;
        sec--;
    }
    return (struct timespec){.tv_sec = (time_t)sec, .tv_nsec = (long)nsec};
}

/***************************************************************************
 *  The entry in hand, and the directory where it is
 ***************************************************************************/
PRIVATE const char *walk_entry(tree_walk_t *walk, int *dir)
{
    size_t len = walk->lens[walk->depth - 1];
    *dir = dirfd(walk->dirs[walk->depth - 1]);
    return walk->rel + len + (len > 0? 1: 0);
}

/***************************************************************************
 *  See tr2_copy.h
 ***************************************************************************/
PUBLIC int tr2_walk_stat(tree_walk_t *walk, struct stat *st)
{
    int dir;
    const char *name = walk_entry(walk, &dir);
    return fstatat(dir, name, st, AT_SYMLINK_NOFOLLOW);
}

/***************************************************************************
 *  Enter in the directory `<root>/<rel>`: 0, or -1 with errno
 ***************************************************************************/
PUBLIC int tr2_walk_enter(tree_walk_t *walk)
{
    char path[PATH_MAX];
    int fd;
    if(walk->depth >= COPY_WALK_DEPTH) {
        errno = ELOOP;
        return -1;
    }
    if(walk->depth > 0) {
        int dir;
        const char *name = walk_entry(walk, &dir);
        fd = openat(dir, name, O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
    } else {
        if(tr2_join_path(path, sizeof(path), walk->root, walk->rel) < 0) {
            return -1;
        }
        fd = open(path, O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
    }
    if(fd < 0) {
        return -1;
    }
    DIR *dir = fdopendir(fd);
    if(!dir) {
        int err = errno;
        close(fd);
        errno = err;
        return -1;
    }
    walk->dirs[walk->depth] = dir;
    walk->lens[walk->depth] = strlen(walk->rel);
    walk->depth++;
    return 0;
}

/***************************************************************************
 *  The next entry. WALK_ERROR: with errno
 ***************************************************************************/
PUBLIC walk_result_t tr2_walk_next(tree_walk_t *walk)
{
    while(walk->depth > 0) {
        size_t len = walk->lens[walk->depth - 1];
        walk->rel[len] = 0;
        errno = 0;
        struct dirent *entry = readdir(walk->dirs[walk->depth - 1]);
        if(!entry) {
            if(errno) {
                return WALK_ERROR;
            }
            closedir(walk->dirs[--walk->depth]);
            return WALK_LEFT;
        }
        if(strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        int added = snprintf(walk->rel + len, sizeof(walk->rel) - len, "%s%s",
            len > 0? "/": "", entry->d_name
        );
        if(added < 0 || (size_t)added >= sizeof(walk->rel) - len) {
            walk->rel[len] = 0;
            errno = ENAMETOOLONG;
            return WALK_ERROR;
        }
        return WALK_ENTRY;
    }
    return WALK_END;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC void tr2_walk_close(tree_walk_t *walk)
{
    while(walk->depth > 0) {
        closedir(walk->dirs[--walk->depth]);
    }
}

/***************************************************************************
 *  The paths of the store that are not in a copy: what is in disks/ of a
 *  topic (the signals to the followers), and a topic or a key that is being
 *  deleted
 ***************************************************************************/
PUBLIC BOOL tr2_is_never_copied(const char *rel)
{
    if(tr2_is_moved_aside(rel, DELETED_TOPIC_PREFIX)) {
        return TRUE;
    }
    const char *second = strchr(rel, '/');
    if(!second || strncmp(rel, ".blobs/", 7) == 0) {
        return FALSE;
    }
    second++;
    if(strncmp(second, "disks/", 6) == 0) {
        return TRUE;
    }
    return tr2_is_moved_aside(second, DELETED_KEY_PREFIX);
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC BOOL tr2_is_moved_aside(const char *name, const char *prefix)
{
    size_t len = strlen(prefix);
    if(strncmp(name, prefix, len) != 0) {
        return FALSE;
    }
    size_t numbers = strspn(name + len, "0123456789.");
    char end = name[len + numbers];
    return (numbers > 0 && (end == 0 || end == '/'))? TRUE: FALSE;
}

/***************************************************************************
 *  A file that is not whole yet: it is renamed when it is
 ***************************************************************************/
PUBLIC BOOL tr2_is_unfinished_file(const char *rel)
{
    size_t len = strlen(rel);
    return (len > 4 && (strcmp(rel + len - 4, ".new") == 0 || strcmp(rel + len - 4, ".tmp") == 0))?
        TRUE: FALSE;
}

/***************************************************************************
 *  A line of a list. A directory ends in '/'
 ***************************************************************************/
PUBLIC int tr2_write_list_line(FILE *file, const char *path, json_int_t size, json_int_t mtime)
{
    json_t *jn_line = json_pack("[s, I, I]", path, size, mtime);
    char *line = jn_line? json_dumps(jn_line, JSON_COMPACT): NULL;
    int ret = (line && fputs(line, file) >= 0 && fputc('\n', file) != EOF)? 0: -1;
    if(line) {
        GBMEM_FREE(line)
    }
    JSON_DECREF(jn_line)
    return ret;
}

/***************************************************************************
 *  Read a line of a list: 1, 0 at its end, -1 when it is damaged.
 *  `pjn_line` is yours, and `ppath` is of it.
 ***************************************************************************/
PUBLIC int tr2_read_list_line(
    FILE *file,
    char *line,
    json_t **pjn_line,
    const char **ppath,
    json_int_t *psize,
    json_int_t *pmtime
)
{
    *pjn_line = NULL;
    if(!fgets(line, COPY_LINE_SIZE, file)) {
        return ferror(file)? -1: 0;
    }
    size_t len = strlen(line);
    if(len == 0 || line[len - 1] != '\n') {
        errno = 0;
        return -1;      // cut, or longer than any line can be
    }
    json_t *jn_line = json_loads(line, 0, NULL);
    const char *path = json_string_value(json_array_get(jn_line, 0));
    json_t *jn_size = json_array_get(jn_line, 1);
    json_t *jn_mtime = json_array_get(jn_line, 2);
    if(empty_string(path) || !json_is_integer(jn_size) || !json_is_integer(jn_mtime) ||
            json_integer_value(jn_size) < 0) {
        JSON_DECREF(jn_line)
        errno = 0;
        return -1;
    }
    *pjn_line = jn_line;
    *ppath = path;
    *psize = json_integer_value(jn_size);
    *pmtime = json_integer_value(jn_mtime);
    return 1;
}

/***************************************************************************
 *  A json file, whole: 0, or -1 with errno
 ***************************************************************************/
PUBLIC int tr2_write_json_file(const char *path, json_t *jn, mode_t mode, BOOL sync)  // jn not owned
{
    int fd = open(path, O_CREAT|O_EXCL|O_WRONLY|O_NOFOLLOW|O_CLOEXEC, mode);
    if(fd < 0) {
        return -1;
    }
    int ret = (json_dumpfd(jn, fd, JSON_INDENT(4)) < 0 || (sync && fsync(fd) < 0))? -1: 0;
    int err = errno;
    close(fd);
    errno = err;
    return ret;
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC json_t *tr2_read_json_file(const char *path)
{
    int fd = open(path, O_RDONLY|O_NOFOLLOW|O_CLOEXEC);
    if(fd < 0) {
        return NULL;
    }
    errno = 0;
    json_error_t error;
    json_t *jn = json_loadfd(fd, 0, &error);
    int err = errno;
    if(jn) {
        err = 0;
    } else if(json_error_code(&error) == json_error_out_of_memory) {
        err = ENOMEM;
    } else if(err == 0 || err == ERANGE) {      // ERANGE: a number that is too big, the read was good
        err = EBADMSG;
    }
    close(fd);
    errno = err;
    return jn;
}

/***************************************************************************
 *  The id of a copy is the time of its T1 in seconds
 ***************************************************************************/
PUBLIC BOOL tr2_is_copy_id(const char *name)
{
    size_t len = strlen(name);
    return (len > 0 && len < 19 && strspn(name, "0123456789") == len)? TRUE: FALSE;
}

/***************************************************************************
 *  The manifest of a copy, yours. NULL: it is not a copy, with errno 0 if it
 *  was read
 ***************************************************************************/
PRIVATE json_t *manifest_of_copy(const char *base, const char *name)
{
    char dir[PATH_MAX];
    char path[PATH_MAX];
    errno = 0;
    if(!tr2_is_copy_id(name) || tr2_join_path(dir, sizeof(dir), base, name) < 0 ||
            tr2_join_path(path, sizeof(path), dir, COPY_MANIFEST) < 0) {
        return NULL;
    }
    json_t *jn_manifest = tr2_read_json_file(path);
    const char *copy_id = json_string_value(json_object_get(jn_manifest, "copy_id"));
    if(jn_manifest && (!copy_id || strcmp(copy_id, name) != 0)) {
        JSON_DECREF(jn_manifest)
        errno = 0;
    }
    return jn_manifest;
}

/***************************************************************************
 *  A name of digits is not enough: the directory can have things of others,
 *  and a copy that is not one of ours is never removed. FALSE has its errno
 ***************************************************************************/
PUBLIC BOOL tr2_is_copy(const char *base, const char *name)
{
    json_t *jn_manifest = manifest_of_copy(base, name);
    if(!jn_manifest) {
        return FALSE;
    }
    JSON_DECREF(jn_manifest)
    return TRUE;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int cmp_copy_names(const void *a, const void *b)
{
    long long ta = atoll(json_string_value(*(json_t * const *)a));
    long long tb = atoll(json_string_value(*(json_t * const *)b));
    return ta < tb? -1: ta > tb? 1: 0;
}

/***************************************************************************
 *  The names of a directory of copies that can be a copy, the oldest first:
 *  tr2_is_copy() says which ones are. An empty list too when no copy was made
 ***************************************************************************/
PUBLIC json_t *tr2_list_copy_names(const char *base)
{
    json_t *jn_names = json_array();
    DIR *dir = opendir(base);
    if(!dir) {
        return jn_names;
    }
    struct dirent *entry;
    while((errno = 0, entry = readdir(dir)) != NULL) {
        if(tr2_is_copy_id(entry->d_name)) {
            json_array_append_new(jn_names, json_string(entry->d_name));
        }
    }
    int err = errno;
    closedir(dir);

    size_t n = json_array_size(jn_names);
    json_t **sorted = n > 1? GBMEM_MALLOC(n * sizeof(json_t *)): NULL;
    if(sorted) {
        for(size_t i = 0; i < n; i++) {
            sorted[i] = json_incref(json_array_get(jn_names, i));
        }
        qsort(sorted, n, sizeof(json_t *), cmp_copy_names);
        json_array_clear(jn_names);
        for(size_t i = 0; i < n; i++) {
            json_array_append_new(jn_names, sorted[i]);
        }
        GBMEM_FREE(sorted)
    }
    errno = err;
    return jn_names;
}

/***************************************************************************
 *  The first entry of a directory of copies, by name and after `after`, that
 *  begins with one of `prefixes`. FALSE: none
 ***************************************************************************/
PRIVATE BOOL find_entry(const char *base, const char **prefixes, const char *after, char *name, size_t name_size)
{
    BOOL found = FALSE;
    DIR *dir = opendir(base);
    if(!dir) {
        return FALSE;   // no copy was made here
    }
    struct dirent *entry;
    while((entry = readdir(dir)) != NULL) {
        if(strcmp(entry->d_name, after) <= 0 || (found && strcmp(entry->d_name, name) >= 0)) {
            continue;
        }
        for(int i = 0; prefixes[i]; i++) {
            if(strncmp(entry->d_name, prefixes[i], strlen(prefixes[i])) == 0) {
                snprintf(name, name_size, "%s", entry->d_name);
                found = TRUE;
            }
        }
    }
    closedir(dir);
    return found;
}




                    /***************************
                     *      What the store notes
                     ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void note_path(const char *path, BOOL replaced)
{
    for(tranger2_copy_t *job = copy_jobs; job; job = job->next) {
        if(!job->noting || strncmp(path, job->store, job->store_len) != 0 ||
                path[job->store_len] != '/') {
            continue;
        }
        const char *rel = path + job->store_len + 1;
        if(!rel[0] || tr2_is_never_copied(rel)) {
            continue;
        }
        if(!replaced && json_object_get(job->noted, rel)) {
            continue;
        }
        if(json_object_set_new(job->noted, rel, replaced? json_true(): json_false()) < 0) {
            job->note_lost = TRUE;  // logged by the next step, that fails
        }
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC void tr2_copy_note(const char *path)
{
    if(copy_jobs) {
        note_path(path, FALSE);
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC void tr2_copy_note_replaced(const char *path)
{
    if(copy_jobs) {
        note_path(path, TRUE);
    }
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC void tranger2_file_replaced(const char *path)
{
    tr2_note_replaced(path);
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC void tr2_copy_store_closed(json_t *tranger)
{
    for(tranger2_copy_t *job = copy_jobs; job; job = job->next) {
        if(job->tranger == tranger) {
            job->tranger = NULL;
        }
    }
}




                    /***************************
                     *      The copy
                     ***************************/




/***************************************************************************
 *  A file or a directory of the copy, for its list
 ***************************************************************************/
PRIVATE int list_entry(tranger2_copy_t *job, const char *rel, const struct stat *st)
{
    char name[PATH_MAX + 1];
    BOOL is_dir = S_ISDIR(st->st_mode)? TRUE: FALSE;
    snprintf(name, sizeof(name), "%s%s", rel, is_dir? "/": "");
    json_int_t size = is_dir? 0: (json_int_t)st->st_size;

    int ret;
    if(job->state == COPY_WALK) {
        ret = tr2_write_list_line(job->walk_list, name, size, tr2_mtime_of(st));
    } else {
        ret = json_object_set_new(job->changes, name, json_pack("[I, I]", size, tr2_mtime_of(st)));
    }
    if(ret < 0) {
        copy_failed(job, "Cannot copy the store, a file cannot be listed", rel, errno);
    }
    return ret;
}

/***************************************************************************
 *  The directory `rel` in the copy, as it is in the store
 ***************************************************************************/
PRIVATE int make_copy_directory(tranger2_copy_t *job, const char *rel, const struct stat *st)
{
    char path[PATH_MAX];
    if(tr2_join_path(path, sizeof(path), job->tree, rel) < 0) {
        copy_failed(job, "Cannot copy the store, a path is too long", rel, errno);
        return -1;
    }
    if(mkdir(path, st->st_mode & 07777) < 0) {
        if(errno != EEXIST) {
            copy_failed(job, "Cannot copy the store, a directory cannot be made", rel, errno);
            return -1;
        }
        if(job->state == COPY_WALK) {
            return 0;   // it came twice (see link_copy_file()), and it is listed
        }
    }
    return list_entry(job, rel, st);
}

/***************************************************************************
 *  The directories above `rel`, the ones that are not in the copy
 ***************************************************************************/
PRIVATE int make_copy_parents(tranger2_copy_t *job, const char *rel)
{
    char parent[PATH_MAX];
    char path[PATH_MAX];
    struct stat st;
    for(const char *slash = strchr(rel, '/'); slash; slash = strchr(slash + 1, '/')) {
        snprintf(parent, sizeof(parent), "%.*s", (int)(slash - rel), rel);
        if(tr2_join_path(path, sizeof(path), job->tree, parent) == 0 && lstat(path, &st) == 0) {
            continue;
        }
        if(tr2_join_path(path, sizeof(path), job->store, parent) < 0 || lstat(path, &st) < 0) {
            copy_failed(job, "Cannot copy the store, a directory cannot be read", parent, errno);
            return -1;
        }
        if(make_copy_directory(job, parent, &st) < 0) {
            return -1;  // Error already logged
        }
    }
    return 0;
}

/***************************************************************************
 *  A file that the store can make shorter: the copy has its own one, or it
 *  would be shorter than its list says. See tr2_md2_can_be_cut().
 ***************************************************************************/
PRIVATE int copy_file_apart(
    tranger2_copy_t *job,
    const char *rel,
    const char *from,
    const char *to,
    const struct stat *st
)
{
    if(make_copy_parents(job, rel) < 0) {
        return -1;  // Error already logged
    }
    if(unlink(to) < 0 && errno != ENOENT) {
        copy_failed(job, "Cannot copy the store, a file that was replaced cannot be removed", rel, errno);
        return -1;
    }
    char *bf = GBMEM_MALLOC(COPY_IO_SIZE);
    int in = open(from, O_RDONLY|O_NOFOLLOW|O_CLOEXEC);
    int out = open(to, O_CREAT|O_EXCL|O_RDWR|O_NOFOLLOW|O_CLOEXEC, 0600);
    int ret = (!bf || in < 0 || out < 0 || copy_bytes(in, out, st->st_size, bf) < 0 ||
        fchmod(out, st->st_mode & 0777) < 0 || json_object_set_new(job->to_sync, to, json_true()) < 0)? -1: 0;
    int err = errno;
    if(in >= 0) {
        close(in);
    }
    if(out >= 0) {
        close(out);
    }
    GBMEM_FREE(bf)
    if(ret < 0) {
        copy_failed(job, "Cannot copy the store, a file cannot be copied", rel, err);
        return -1;
    }
    return list_entry(job, rel, st);
}

/***************************************************************************
 *  The file `rel` in the copy: a link to the one that the store has now
 ***************************************************************************/
PRIVATE int link_copy_file(tranger2_copy_t *job, const char *rel, const struct stat *st)
{
    char from[PATH_MAX];
    char to[PATH_MAX];
    struct stat st_to;
    size_t len = strlen(rel);
    if(tr2_join_path(from, sizeof(from), job->store, rel) < 0 ||
            tr2_join_path(to, sizeof(to), job->tree, rel) < 0) {
        copy_failed(job, "Cannot copy the store, a path is too long", rel, errno);
        return -1;
    }
    int can_be_cut = (len > 4 && strcmp(rel + len - 4, ".md2") == 0)? tr2_md2_can_be_cut(from, st->st_size): 0;
    if(can_be_cut < 0) {
        copy_failed(job, "Cannot copy the store, a file cannot be read", rel, errno);
        return -1;
    }
    BOOL in_copy = ((can_be_cut || job->state != COPY_WALK) && lstat(to, &st_to) == 0)? TRUE: FALSE;
    if(can_be_cut) {
        if(in_copy && job->state == COPY_WALK) {
            tr2_copy_note(from);    // it came twice: see below
            return 0;
        }
        return copy_file_apart(job, rel, from, to, st);     // Error already logged
    }
    if(in_copy) {
        if(st_to.st_ino == st->st_ino && st_to.st_dev == st->st_dev) {
            return list_entry(job, rel, st);
        }
        if(unlink(to) < 0) {
            copy_failed(job, "Cannot copy the store, a file that was replaced cannot be removed", rel, errno);
            return -1;
        }
    }
    if(link(from, to) < 0) {
        if(errno == EEXIST && job->state == COPY_WALK) {
            /*
             *  A name made again while its directory is read can come twice:
             *  a round looks at what it is now
             */
            tr2_copy_note(from);
            return 0;
        }
        if(errno == ENOENT) {
            if(make_copy_parents(job, rel) < 0) {
                return -1;  // Error already logged
            }
        }
        if(link(from, to) < 0) {
            copy_failed(job, "Cannot copy the store, a file cannot be linked", rel, errno);
            return -1;
        }
    }
    return list_entry(job, rel, st);
}

/***************************************************************************
 *  `rel` is not in the store any more, or it is another tree: out of the
 *  copy. A directory goes away whole with one rename(), CLEAN removes it
 ***************************************************************************/
PRIVATE int remove_from_copy(tranger2_copy_t *job, const char *rel)
{
    char path[PATH_MAX];
    struct stat st;
    if(tr2_join_path(path, sizeof(path), job->tree, rel) < 0) {
        copy_failed(job, "Cannot copy the store, a path is too long", rel, errno);
        return -1;
    }
    if(lstat(path, &st) < 0) {
        if(errno == ENOENT || errno == ENOTDIR) {
            return 0;
        }
        copy_failed(job, "Cannot copy the store, a file of the copy cannot be read", rel, errno);
        return -1;
    }
    if(!S_ISDIR(st.st_mode)) {
        if(unlink(path) < 0 || json_object_set_new(job->changes, rel, json_null()) < 0) {
            copy_failed(job, "Cannot copy the store, a file that is gone cannot be removed", rel, errno);
            return -1;
        }
        return 0;
    }

    char away_name[NAME_MAX];
    char away[PATH_MAX];
    snprintf(away_name, sizeof(away_name), OLD_PREFIX "%lld-%d",
        (long long)job->t0, ++job->removed_seq
    );
    if(tr2_join_path(away, sizeof(away), job->base, away_name) < 0 || rename(path, away) < 0 ||
            json_object_set_new(job->removed_dirs, rel, json_true()) < 0) {
        copy_failed(job, "Cannot copy the store, a directory that is gone cannot be removed", rel, errno);
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  An entry of the store that the walk found
 ***************************************************************************/
PRIVATE void copy_walked_entry(tranger2_copy_t *job)
{
    const char *rel = job->walk.rel;
    char path[PATH_MAX];
    struct stat st;

    if(tr2_is_never_copied(rel)) {
        return;
    }
    if(tr2_join_path(path, sizeof(path), job->store, rel) < 0 || lstat(path, &st) < 0) {
        if(errno == ENOENT) {
            return;     // it went away after the directory was read, and that was noted
        }
        copy_failed(job, "Cannot copy the store, a file cannot be read", rel, errno);
        return;
    }
    if(S_ISDIR(st.st_mode)) {
        if(make_copy_directory(job, rel, &st) < 0) {
            return;     // Error already logged
        }
        if(tr2_walk_enter(&job->walk) < 0 && errno != ENOENT) {
            copy_failed(job, "Cannot copy the store, a directory cannot be opened", rel, errno);
        }
    } else if(!S_ISREG(st.st_mode)) {
        copy_failed(job, "Cannot copy the store, it has something that is neither a file nor a directory", rel, 0);
    } else if(!tr2_is_unfinished_file(rel)) {
        link_copy_file(job, rel, &st);  // Error already logged
    }
}

/***************************************************************************
 *  A path that the store noted: the copy has what the store has now
 ***************************************************************************/
PRIVATE void copy_noted_path(tranger2_copy_t *job, const char *rel, BOOL replaced)
{
    char path[PATH_MAX];
    struct stat st;
    if(tr2_join_path(path, sizeof(path), job->store, rel) < 0 || lstat(path, &st) < 0) {
        if(errno != ENOENT && errno != ENOTDIR) {
            copy_failed(job, "Cannot copy the store, a file cannot be read", rel, errno);
            return;
        }
        remove_from_copy(job, rel);     // Error already logged
        return;
    }
    if(S_ISREG(st.st_mode)) {
        if(!tr2_is_unfinished_file(rel)) {
            link_copy_file(job, rel, &st);  // Error already logged
        }
        return;
    }
    if(!S_ISDIR(st.st_mode)) {
        copy_failed(job, "Cannot copy the store, it has something that is neither a file nor a directory", rel, 0);
        return;
    }

    if(replaced && remove_from_copy(job, rel) < 0) {
        return;     // Error already logged
    }
    if(make_copy_parents(job, rel) < 0 || make_copy_directory(job, rel, &st) < 0) {
        return;     // Error already logged
    }
    if(replaced) {
        snprintf(job->walk.rel, sizeof(job->walk.rel), "%s", rel);
        if(tr2_walk_enter(&job->walk) < 0) {
            copy_failed(job, "Cannot copy the store, a directory cannot be opened", rel, errno);
        }
    }
}

/***************************************************************************
 *  Make the directory of the copy, and begin to note and to walk
 ***************************************************************************/
PRIVATE void begin_walk(tranger2_copy_t *job)
{
    char path[PATH_MAX];
    char work_name[NAME_MAX];
    struct stat st;

    job->t0 = time_in_seconds();
    snprintf(work_name, sizeof(work_name), NEW_PREFIX "%lld", (long long)job->t0);
    if(tr2_join_path(job->work, sizeof(job->work), job->base, work_name) < 0 ||
            tr2_join_path(job->tree, sizeof(job->tree), job->work, COPY_TREE) < 0 ||
            stat(job->store, &st) < 0 ||
            mkdir(job->work, st.st_mode & 07777) < 0 ||
            mkdir(job->tree, st.st_mode & 07777) < 0 ||
            tr2_join_path(path, sizeof(path), job->work, COPY_WALK_LIST) < 0 ||
            !(job->walk_list = open_file_to_write(path, 0660))) {
        copy_failed(job, "Cannot copy the store, the directory of the copy cannot be made", job->work, errno);
        return;
    }

    job->noted = json_object();
    job->changes = json_object();
    job->removed_dirs = json_object();
    job->to_sync = json_object();
    job->recent_s = tr2_sync_seconds_of_kernel();
    job->sync_whole = (job->recent_s < 0 || !tr2_sync_keeps_order_of_names(job->work))? TRUE: FALSE;
    job->noting = TRUE;
    tr2_close_wr_files(job->tranger);

    job->state = COPY_WALK;
    snprintf(job->walk.root, sizeof(job->walk.root), "%s", job->store);
    job->walk.rel[0] = 0;
    if(tr2_walk_enter(&job->walk) < 0) {
        copy_failed(job, "Cannot copy the store, its directory cannot be opened", job->store, errno);
    }
}

/***************************************************************************
 *  What was noted is the work of this round, and the store notes for the
 *  next one
 ***************************************************************************/
PRIVATE void begin_round(tranger2_copy_t *job)
{
    json_t *paths = job->noted;
    job->noted = json_object();
    JSON_DECREF(job->paths)
    job->paths = paths;
    job->iter = json_object_iter(job->paths);
    job->rounds++;
    job->round_walked = 0;
    job->last_round = (json_object_size(paths) <= COPY_LAST_FILES || job->rounds >= COPY_MAX_ROUNDS)?
        TRUE: FALSE;
    job->last_round_us = time_in_microseconds_monotonic();
    tr2_close_wr_files(job->tranger);
}

/***************************************************************************
 *  Every entry of the store is linked, or was noted
 ***************************************************************************/
PRIVATE void end_walk(tranger2_copy_t *job)
{
    char path[PATH_MAX];
    FILE *written = job->walk_list;
    job->walk_list = NULL;
    if(fclose(written) != 0 || tr2_join_path(path, sizeof(path), job->work, COPY_WALK_LIST) < 0 ||
            !(job->walk_list = fopen(path, "re"))) {
        copy_failed(job, "Cannot copy the store, the list of its walk cannot be written", COPY_WALK_LIST, errno);
        return;
    }
    job->state = COPY_ROUND;
    begin_round(job);
}

/***************************************************************************
 *  T1: the copy is what the store is now. Nothing of the store is looked at
 *  from here on.
 ***************************************************************************/
PRIVATE void end_rounds(tranger2_copy_t *job)
{
    char path[PATH_MAX];

    job->last_round_us = time_in_microseconds_monotonic() - job->last_round_us;
    job->noting = FALSE;
    JSON_DECREF(job->noted)
    JSON_DECREF(job->paths)
    job->iter = NULL;
    job->t1 = (json_int_t)time_in_seconds();

    const char *min_read = json_string_value(json_object_get(job->tranger, "min_read_version"));
    job->jn_manifest = json_pack("{s:s, s:I, s:s, s:b, s:s, s:s}",
        "database", json_string_value(json_object_get(job->tranger, "database")),
        "t", job->t1,
        "directory", job->store,
        "encrypted", json_is_true(json_object_get(job->tranger, "cipher_required"))? 1: 0,
        "min_read_version", min_read? min_read: "",
        "sdk", YUNETA_VERSION
    );

    if(tr2_join_path(path, sizeof(path), job->work, COPY_LIST) < 0 ||
            !(job->list = open_file_to_write(path, 0660))) {
        copy_failed(job, "Cannot copy the store, its list cannot be written", COPY_LIST, errno);
        return;
    }
    job->state = COPY_LIST_WALKED;
}

/***************************************************************************
 *  Was the line of the walk under a directory that went away later?
 ***************************************************************************/
PRIVATE BOOL under_removed_directory(tranger2_copy_t *job, const char *rel)
{
    if(json_object_size(job->removed_dirs) == 0) {
        return FALSE;
    }
    for(const char *slash = strchr(rel, '/'); slash; slash = strchr(slash + 1, '/')) {
        if(json_object_getn(job->removed_dirs, rel, (size_t)(slash - rel))) {
            return TRUE;
        }
    }
    return FALSE;
}

/***************************************************************************
 *  A line of the list of the copy
 ***************************************************************************/
PRIVATE void write_copy_line(tranger2_copy_t *job, const char *name, json_int_t size, json_int_t mtime)
{
    if(tr2_write_list_line(job->list, name, size, mtime) < 0) {
        copy_failed(job, "Cannot copy the store, its list cannot be written", COPY_LIST, errno);
        return;
    }
    if(name[strlen(name) - 1] == '/') {
        return;
    }
    job->files++;
    job->bytes += size;
    if(job->sync_whole) {
        return;
    }
    /*
     *  The directories of the copy are not synced one by one, there can be a
     *  million: ext4 and XFS write the names in the order they were made, so
     *  with the manifest, the last one, all of them are in the disk
     */
    if(mtime/1000000000 >= job->t1 - job->recent_s) {
        char path[PATH_MAX];
        if(tr2_join_path(path, sizeof(path), job->tree, name) < 0 ||
                json_object_set_new(job->to_sync, path, json_true()) < 0) {
            copy_failed(job, "Cannot copy the store, a file cannot be noted for its sync", name, errno);
        }
    }
}

/***************************************************************************
 *  The list of the walk, without what changed after it
 ***************************************************************************/
PRIVATE void list_walked_line(tranger2_copy_t *job)
{
    json_t *jn_line = NULL;
    const char *name = NULL;
    json_int_t size = 0;
    json_int_t mtime = 0;
    int ret = tr2_read_list_line(job->walk_list, job->line, &jn_line, &name, &size, &mtime);
    if(ret < 0) {
        copy_failed(job, "Cannot copy the store, the list of its walk cannot be read", COPY_WALK_LIST, errno);
        return;
    }
    if(ret == 0) {
        job->iter = json_object_iter(job->changes);
        job->state = COPY_LIST_CHANGED;
        return;
    }
    if(!json_object_get(job->changes, name) && !under_removed_directory(job, name)) {
        write_copy_line(job, name, size, mtime);    // Error already logged
    }
    JSON_DECREF(jn_line)
}

/***************************************************************************
 *  And what changed. A file listed by a round, under a directory that went
 *  away in a later one, is not in the copy.
 ***************************************************************************/
PRIVATE void list_changed_path(tranger2_copy_t *job)
{
    if(!job->iter) {
        job->state = COPY_WRITE_MANIFEST;
        return;
    }
    const char *name = json_object_iter_key(job->iter);
    json_t *jn_entry = json_object_iter_value(job->iter);
    job->iter = json_object_iter_next(job->changes, job->iter);
    if(json_is_null(jn_entry)) {
        return;
    }
    char path[PATH_MAX];
    struct stat st;
    if(tr2_join_path(path, sizeof(path), job->tree, name) < 0 || lstat(path, &st) < 0) {
        if(errno != ENOENT) {
            copy_failed(job, "Cannot copy the store, a file of the copy cannot be read", name, errno);
        }
        return;
    }
    write_copy_line(job, name,      // Error already logged
        json_integer_value(json_array_get(jn_entry, 0)),
        json_integer_value(json_array_get(jn_entry, 1))
    );
}

/***************************************************************************
 *  A copy goes out of the list at once, and CLEAN removes its files
 ***************************************************************************/
PUBLIC int tr2_retire_copy(hgobj gobj, const char *base, const char *copy_id)
{
    char from_path[PATH_MAX];
    char to_path[PATH_MAX];
    char to_name[NAME_MAX];
    snprintf(to_name, sizeof(to_name), OLD_PREFIX "%s", copy_id);
    if(tr2_join_path(from_path, sizeof(from_path), base, copy_id) < 0 ||
            tr2_join_path(to_path, sizeof(to_path), base, to_name) < 0 ||
            rename(from_path, to_path) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot delete a copy of a store",
            "path",         "%s", from_path,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  The copy has all its files: its list is closed, and its manifest written
 ***************************************************************************/
PRIVATE void finish_files(tranger2_copy_t *job)
{
    char path[PATH_MAX];
    char manifest_path[PATH_MAX];

    fclose(job->walk_list);
    job->walk_list = NULL;
    if(tr2_join_path(path, sizeof(path), job->work, COPY_WALK_LIST) < 0 || unlink(path) < 0) {
        copy_failed(job, "Cannot copy the store, the list of its walk cannot be removed", COPY_WALK_LIST, errno);
        return;
    }
    int ret = fclose(job->list);
    job->list = NULL;
    if(ret != 0 || tr2_join_path(path, sizeof(path), job->work, COPY_LIST) < 0) {
        copy_failed(job, "Cannot copy the store, its list cannot be written", COPY_LIST, errno);
        return;
    }

    /*
     *  The ids go up, also with two copies in the same second or with a clock
     *  set back: the copies too many are the ones of the lowest ids
     */
    json_int_t newest = 0;
    json_t *jn_names = tr2_list_copy_names(job->base);
    for(size_t i = json_array_size(jn_names); newest == 0 && i > 0; i--) {
        const char *name = json_string_value(json_array_get(jn_names, i - 1));
        if(tr2_is_copy(job->base, name)) {
            newest = atoll(name);
        }
    }
    JSON_DECREF(jn_names)
    json_int_t new_id = MAX(job->t1, newest + 1);
    struct stat st;
    do {
        snprintf(job->new_id, sizeof(job->new_id), "%lld", (long long)new_id++);
    } while(tr2_join_path(manifest_path, sizeof(manifest_path), job->base, job->new_id) == 0 &&
            lstat(manifest_path, &st) == 0);    // a name of somebody else

    json_object_set_new(job->jn_manifest, "copy_id", json_string(job->new_id));
    json_object_set_new(job->jn_manifest, "files", json_integer(job->files));
    json_object_set_new(job->jn_manifest, "bytes", json_integer(job->bytes));
    if(tr2_join_path(manifest_path, sizeof(manifest_path), job->work, COPY_MANIFEST) < 0 ||
            tr2_write_json_file(manifest_path, job->jn_manifest, 0660, FALSE) < 0 ||
            json_object_set_new(job->to_sync, path, json_true()) < 0 ||
            json_object_set_new(job->to_sync, manifest_path, json_true()) < 0 ||
            json_object_set_new(job->to_sync, job->work, json_true()) < 0) {
        copy_failed(job, "Cannot copy the store, its manifest cannot be written", COPY_MANIFEST, errno);
        return;
    }
    job->state = COPY_SYNC;
    job->after_sync = COPY_END;
}

/***************************************************************************
 *  Its name: from here on it is a copy
 ***************************************************************************/
PRIVATE void name_copy(tranger2_copy_t *job)
{
    char final_path[PATH_MAX];
    if(tr2_join_path(final_path, sizeof(final_path), job->base, job->new_id) < 0 ||
            rename(job->work, final_path) < 0) {
        copy_failed(job, "Cannot copy the store, the copy cannot be named", job->new_id, errno);
        return;
    }
    job->work[0] = 0;
    snprintf(job->copy_id, sizeof(job->copy_id), "%s", job->new_id);

    json_object_set_new(job->to_sync, job->base, json_true());
    job->state = COPY_SYNC;
    job->after_sync = COPY_RETIRE;
}

/***************************************************************************
 *  Is it a copy of this store? Its directory can have the ones of another store
 ***************************************************************************/
PRIVATE BOOL is_own_copy(const tranger2_copy_t *job, const char *name)
{
    json_t *jn_manifest = manifest_of_copy(job->base, name);
    if(!jn_manifest && errno != 0 && errno != ENOENT && errno != ENOTDIR) {
        gobj_log_warning(job->gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "The manifest of a copy cannot be read: the copy is not counted, and it is not removed when it is too old",
            "path",         "%s", job->base,
            "copy_id",      "%s", name,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
    }
    const char *directory = json_string_value(json_object_get(jn_manifest, "directory"));
    BOOL own = (directory && strcmp(directory, job->store) == 0)? TRUE: FALSE;
    JSON_DECREF(jn_manifest)
    return own;
}

/***************************************************************************
 *  The copies too many go: the newest ones are counted first, and one name is
 *  looked at in each call
 ***************************************************************************/
PRIVATE void retire_copies(tranger2_copy_t *job)
{
    if(job->copies_kept > 0 && !job->names) {
        job->names = tr2_list_copy_names(job->base);
        job->names_left = json_array_size(job->names);
        job->copies_seen = 0;
        return;
    }
    if(job->names_left > 0) {
        const char *name = json_string_value(json_array_get(job->names, --job->names_left));
        if(!is_own_copy(job, name) || ++job->copies_seen <= job->copies_kept ||
                tr2_retire_copy(job->gobj, job->base, name) == 0) {
            return;
        }
        // Error already logged, and the others would fail too
    }
    JSON_DECREF(job->names)
    job->names_left = 0;
    job->state = COPY_CLEAN;
    job->after_clean = COPY_DONE;
}

/***************************************************************************
 *  Callback of tr2_sync_start()
 ***************************************************************************/
PRIVATE void copy_synced(json_t *tranger, uint64_t gen, int result, void *user_data)
{
    tranger2_copy_t *job = user_data;
    job->sync_over = TRUE;
    job->sync_result = result;
}

/***************************************************************************
 *  A new mark <copy_directory>/.ready/<database> tells that there is a new
 *  copy, to who sends the copies to another machine: it watches that directory
 ***************************************************************************/
PRIVATE void say_copy_ready(tranger2_copy_t *job)
{
    char path[PATH_MAX];
    char mark[PATH_MAX];
    snprintf(path, sizeof(path), "%s", job->base);
    char *slash = strrchr(path, '/');
    const char *database = strrchr(job->base, '/') + 1;
    int fd = -1;
    *slash = 0;
    if(tr2_join_path(mark, sizeof(mark), path, COPY_READY) == 0 &&
            (mkdir(mark, 02770) == 0 || errno == EEXIST) &&
            (size_t)snprintf(path, sizeof(path), "%s", mark) < sizeof(path) &&
            tr2_join_path(mark, sizeof(mark), path, database) == 0) {
        unlink(mark);
        fd = open(mark, O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC, 0660);
    }
    if(fd < 0) {
        gobj_log_error(job->gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "The copy of the store is whole, but its mark cannot be written: who sends it to another machine sees it later",
            "path",         "%s", mark,
            "copy_id",      "%s", job->copy_id,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return;
    }
    close(fd);
}

/***************************************************************************
 *  Everything of to_sync is in the disk, or it cannot be
 ***************************************************************************/
PRIVATE void end_sync(tranger2_copy_t *job, int result)
{
    tr2_sync_free(job->sync);
    job->sync = NULL;
    json_object_clear(job->to_sync);
    if(job->after_sync == COPY_RETIRE) {
        say_copy_ready(job);    // Error already logged
    }
    if(result == 0) {
        job->state = job->after_sync;
        return;
    }
    if(job->after_sync == COPY_END) {
        copy_failed(job, "Cannot copy the store, the copy cannot be synced to its disk", job->work, 0);
        return;
    }
    /*
     *  The copy is good now, but a power cut can take its name: the ones of
     *  before stay
     */
    gobj_log_error(job->gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_SYSTEM,
        "msg",          "%s", "The copy of the store is whole, but its name cannot be synced to the disk: no older copy is removed",
        "path",         "%s", job->base,
        "copy_id",      "%s", job->copy_id,
        NULL
    );
    job->state = COPY_CLEAN;
    job->after_clean = COPY_DONE;
}

/***************************************************************************
 *  Return FALSE when there is nothing to do but wait for the loop
 ***************************************************************************/
PRIVATE BOOL sync_unit(tranger2_copy_t *job)
{
    if(!job->yev_loop || job->to_the_end || job->sync_whole) {
        /*
         *  One call for all of them: an fsync() for each file takes minutes
         *  in a store of many keys
         */
        int fd = open(job->base, O_RDONLY|O_DIRECTORY|O_CLOEXEC);
        int ret = (fd < 0 || syncfs(fd) < 0)? -1: 0;
        if(ret < 0) {
            gobj_log_error(job->gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot sync the copy of a store to its disk",
                "path",         "%s", job->base,
                "errno",        "%d", errno,
                "serrno",       "%s", strerror(errno),
                NULL
            );
        }
        if(fd >= 0) {
            close(fd);
        }
        end_sync(job, ret);
        return TRUE;
    }

    if(!job->sync) {
        job->sync_over = FALSE;
        job->sync = tr2_sync_new(job->gobj, NULL, job->yev_loop);
        if(!job->sync) {
            end_sync(job, -1);  // Error already logged
            return TRUE;
        }
        const char *path; json_t *jn_value;
        json_object_foreach(job->to_sync, path, jn_value) {
            tr2_sync_touch(job->sync, path);
        }
        int ret = tr2_sync_start(job->sync, 0, copy_synced, job);
        if(ret <= 0) {
            end_sync(job, ret);     // Error already logged
            return TRUE;
        }
    }
    if(!job->sync_over) {
        return FALSE;
    }
    end_sync(job, job->sync_result);
    return TRUE;
}

/***************************************************************************
 *  See tr2_copy.h
 ***************************************************************************/
PUBLIC int tr2_remove_unit(hgobj gobj, tree_walk_t *walk, const char *base, const char **prefixes)
{
    char path[PATH_MAX];
    char name[NAME_MAX + 1];
    const char *failed = NULL;

    if(walk->depth == 0) {
        if(!find_entry(base, prefixes, walk->failed, name, sizeof(name))) {
            int ret = walk->failed[0]? -1: 0;   // Error already logged
            walk->failed[0] = 0;
            return ret;
        }
        walk->rel[0] = 0;
        if(tr2_join_path(walk->root, sizeof(walk->root), base, name) < 0 || tr2_walk_enter(walk) < 0) {
            failed = "Cannot open";
        }
    } else {
        struct stat st;
        snprintf(name, sizeof(name), "%s", strrchr(walk->root, '/') + 1);
        walk_result_t result = tr2_walk_next(walk);
        if(result == WALK_ERROR || tr2_join_path(path, sizeof(path), walk->root, walk->rel) < 0) {
            failed = "Cannot read";
        } else if(result == WALK_LEFT) {
            if(rmdir(path) < 0) {
                failed = "Cannot remove";
            }
        } else if(lstat(path, &st) < 0) {
            failed = "Cannot read";
        } else if(S_ISDIR(st.st_mode)) {
            if(tr2_walk_enter(walk) < 0) {
                failed = "Cannot open";
            }
        } else if(unlink(path) < 0) {
            failed = "Cannot remove";
        }
    }
    if(!failed) {
        return 1;
    }
    if(errno == ENOENT) {
        return 1;   // somebody else removes the same
    }
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_SYSTEM,
        "msg",          "%s", "Cannot remove the files of a copy that is not a copy any more: they keep their disk",
        "step",         "%s", failed,
        "directory",    "%s", base,
        "entry",        "%s", name,
        "path",         "%s", walk->rel,
        "errno",        "%d", errno,
        "serrno",       "%s", strerror(errno),
        NULL
    );
    tr2_walk_close(walk);
    snprintf(walk->failed, sizeof(walk->failed), "%s", name);
    return 1;
}

/***************************************************************************
 *  A unit of the removal of what is not a copy, `.new-*` and `.old-*`. With
 *  a failure the next job tries it again: it is not a cause to have no copy
 ***************************************************************************/
PRIVATE void clean_unit(tranger2_copy_t *job)
{
    static const char *prefixes[] = {NEW_PREFIX, OLD_PREFIX, NULL};
    if(tr2_remove_unit(job->gobj, &job->walk, job->base, prefixes) > 0) {
        return;
    }
    job->state = job->after_clean;  // Error already logged
    if(job->state == COPY_WALK) {
        begin_walk(job);            // Error already logged
    }
}

/***************************************************************************
 *  Close what the job has open, and forget what it noted
 ***************************************************************************/
PRIVATE void release_job(tranger2_copy_t *job)
{
    tr2_walk_close(&job->walk);
    if(job->walk_list) {
        fclose(job->walk_list);
        job->walk_list = NULL;
    }
    if(job->list) {
        fclose(job->list);
        job->list = NULL;
    }
    job->noting = FALSE;
    job->iter = NULL;
    JSON_DECREF(job->noted)
    JSON_DECREF(job->paths)
    JSON_DECREF(job->changes)
    JSON_DECREF(job->removed_dirs)
    JSON_DECREF(job->jn_manifest)
    JSON_DECREF(job->names)
    job->names_left = 0;
    tr2_sync_free(job->sync);
    job->sync = NULL;
    JSON_DECREF(job->to_sync)
}

/***************************************************************************
 *  There is no copy: what was made is removed by CLEAN
 ***************************************************************************/
PRIVATE void copy_failed(tranger2_copy_t *job, const char *msg, const char *path, int err)
{
    gobj_log_error(job->gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", err? MSGSET_SYSTEM: MSGSET_TRANGER,
        "msg",          "%s", msg,
        "store",        "%s", job->store,
        "path",         "%s", path,
        "errno",        "%d", err,
        "serrno",       "%s", err? strerror(err): "",
        NULL
    );
    job->failed = TRUE;
    snprintf(job->comment, sizeof(job->comment), "%s: '%s'%s%s",
        msg, path, err? ", ": "", err? strerror(err): ""
    );
    release_job(job);
    job->state = COPY_CLEAN;
    job->after_clean = COPY_DONE;
}

/***************************************************************************
 *  A unit of work of the walk, or of a directory walked again by a round
 ***************************************************************************/
PRIVATE walk_result_t walk_unit(tranger2_copy_t *job)
{
    walk_result_t result = tr2_walk_next(&job->walk);
    if(result == WALK_ERROR) {
        copy_failed(job, "Cannot copy the store, a directory cannot be read", job->walk.rel, errno);
    } else if(result == WALK_ENTRY) {
        copy_walked_entry(job);     // Error already logged
    }
    return result;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void round_unit(tranger2_copy_t *job)
{
    if(job->walk.depth > 0) {
        /*
         *  One path can be a directory with all its files (a topic that was
         *  renamed): then this round is not a small one
         */
        if(++job->round_walked > COPY_LAST_FILES && job->rounds < COPY_MAX_ROUNDS) {
            job->last_round = FALSE;
        }
        walk_unit(job);     // Error already logged
        return;
    }
    if(!job->iter) {
        if(job->last_round) {
            end_rounds(job);    // Error already logged
        } else {
            begin_round(job);
        }
        return;
    }
    const char *rel = json_object_iter_key(job->iter);
    BOOL replaced = json_is_true(json_object_iter_value(job->iter))? TRUE: FALSE;
    job->iter = json_object_iter_next(job->paths, job->iter);
    copy_noted_path(job, rel, replaced);    // Error already logged
}

/***************************************************************************
 *  Can the copies of the store go to `copy_directory`? As the archive of a
 *  purge: an absolute path of a directory that exists, on the filesystem of
 *  the store, neither inside it nor holding it. Return 0, or -1 (logged).
 ***************************************************************************/
PRIVATE int check_copy_directory(hgobj gobj, const char *store, const char *copy_directory)
{
    const char *refusal = NULL;
    char real_copy[PATH_MAX];
    char real_store[PATH_MAX];
    struct stat st_copy;
    struct stat st_store;
    int err = 0;

    if(copy_directory[0] != '/') {
        refusal = "Cannot copy the store, copy_directory is not an absolute path";
    } else if(!realpath(copy_directory, real_copy) || stat(real_copy, &st_copy) < 0) {
        refusal = "Cannot copy the store, copy_directory cannot be resolved: it must exist";
        err = errno;
    } else if(!S_ISDIR(st_copy.st_mode)) {
        refusal = "Cannot copy the store, copy_directory is not a directory";
    } else if(!realpath(store, real_store) || stat(real_store, &st_store) < 0) {
        refusal = "Cannot copy the store, its directory cannot be resolved";
        err = errno;
    } else if(st_copy.st_dev != st_store.st_dev) {
        refusal = "Cannot copy the store, copy_directory is on another filesystem: a hard link cannot cross it";
    } else {
        size_t lc = strlen(real_copy);
        size_t ls = strlen(real_store);
        if((strncmp(real_copy, real_store, ls) == 0 && (real_copy[ls] == '/' || real_copy[ls] == 0)) ||
                (strncmp(real_store, real_copy, lc) == 0 && (real_store[lc] == '/' || lc == 1))) {
            refusal = "Cannot copy the store, copy_directory is inside its directory, or holds it";
        }
    }
    if(refusal) {
        gobj_log_error(gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_PARAMETER,
            "msg",              "%s", refusal,
            "store",            "%s", store,
            "copy_directory",   "%s", copy_directory,
            "errno",            "%d", err,
            "serrno",           "%s", err? strerror(err): "",
            NULL
        );
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  `<copy_directory>/<database>` has the copies of ONE store, and says which
 *  one: many stores have a database of the same name, and the copies too
 *  many of one of them are not to be the good ones of another.
 *  Return 0, or -1 (logged).
 ***************************************************************************/
PRIVATE int own_copies_directory(hgobj gobj, json_t *tranger, const char *base, const char *store)
{
    char path[PATH_MAX];
    int xpermission = (int)kw_get_int(gobj, tranger, "xpermission", 02770, KW_REQUIRED);
    if(!is_directory(base) && mkrdir(base, xpermission) < 0) {
        return -1;  // Error already logged
    }
    if(tr2_join_path(path, sizeof(path), base, COPY_OWNER) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Cannot copy the store, the path of its copies is too long",
            "path",         "%s", base,
            NULL
        );
        return -1;
    }
    json_t *jn_owner = tr2_read_json_file(path);
    if(!jn_owner && errno != ENOENT && errno != EBADMSG) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot copy the store, the file that says of which store are the copies cannot be read",
            "path",         "%s", path,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return -1;
    }
    const char *owner = json_string_value(json_object_get(jn_owner, "directory"));
    if(owner) {
        int ret = 0;
        if(strcmp(owner, store) != 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "Cannot copy the store, the copies of this directory are of another store: give each store its copy_directory",
                "path",         "%s", path,
                "store",        "%s", store,
                "owner",        "%s", owner,
                NULL
            );
            ret = -1;
        }
        JSON_DECREF(jn_owner)
        return ret;
    }
    JSON_DECREF(jn_owner)

    jn_owner = json_pack("{s:s}", "directory", store);
    unlink(path);   // damaged, or not there
    int ret = tr2_write_json_file(path, jn_owner, 0660, TRUE);
    if(ret < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot copy the store, the directory of its copies cannot be written",
            "path",         "%s", path,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
    }
    JSON_DECREF(jn_owner)
    return ret;
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC tranger2_copy_t *tranger2_open_copy(
    json_t *tranger,
    const char *copy_directory,
    int copies_kept,
    tranger2_copy_op_t op
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));
    const char *store = json_string_value(json_object_get(tranger, "directory"));
    const char *database = json_string_value(json_object_get(tranger, "database"));

    if(tranger) {
        tr2_revive_tranger(gobj, tranger);  // a copy is a use of the store as any other
    }
    if(!store || !json_is_true(json_object_get(tranger, "master"))) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Cannot copy the store, only its master can",
            "store",        "%s", store? store: "",
            NULL
        );
        return NULL;
    }
    for(tranger2_copy_t *other = copy_jobs; other; other = other->next) {
        if(strcmp(other->store, store) == 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "Cannot copy the store, a copy of it is on",
                "store",        "%s", store,
                NULL
            );
            return NULL;
        }
    }
    if(check_copy_directory(gobj, store, copy_directory? copy_directory: "") < 0) {
        return NULL;    // Error already logged
    }

    tranger2_copy_t *job = GBMEM_MALLOC(sizeof(tranger2_copy_t));
    char *line = GBMEM_MALLOC(COPY_LINE_SIZE);
    if(!job || !line) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MEMORY,
            "msg",          "%s", "No memory to copy the store",
            "store",        "%s", store,
            NULL
        );
        GBMEM_FREE(job)
        GBMEM_FREE(line)
        return NULL;
    }
    job->gobj = gobj;
    job->tranger = tranger;
    job->op = op;
    job->copies_kept = copies_kept;
    job->yev_loop = (yev_loop_h)(size_t)json_integer_value(json_object_get(tranger, "yev_loop"));
    job->line = line;
    snprintf(job->store, sizeof(job->store), "%s", store);
    job->store_len = strlen(job->store);
    if(!build_path(job->base, sizeof(job->base), copy_directory, database, NULL) ||
            own_copies_directory(gobj, tranger, job->base, store) < 0) {
        GBMEM_FREE(job->line)
        GBMEM_FREE(job)
        return NULL;    // Error already logged
    }
    job->state = COPY_CLEAN;
    job->after_clean = op == TRANGER2_COPY? COPY_WALK: COPY_DONE;

    job->next = copy_jobs;
    copy_jobs = job;
    return job;
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC int tranger2_copy_step(tranger2_copy_t *job, int max_ms)
{
    if(job->state == COPY_DONE) {
        return 0;
    }

    /*
     *  Before T1 the store has to be the one of its master, all the time
     */
    if(job->noting || (job->state == COPY_CLEAN && job->after_clean == COPY_WALK)) {
        if(!job->tranger || !json_is_true(json_object_get(job->tranger, "master")) ||
                json_is_true(json_object_get(job->tranger, "__closed__"))) {
            copy_failed(job, "Cannot copy the store, it is closed, or its master is another one", job->store, 0);
        } else if(job->note_lost) {
            copy_failed(job, "Cannot copy the store, a file written meanwhile cannot be noted", job->store, 0);
        }
    }

    uint64_t t_slice = max_ms > 0? start_msectimer((uint64_t)max_ms): 0;
    job->to_the_end = max_ms > 0? FALSE: TRUE;
    BOOL wait_loop = FALSE;
    while(job->state != COPY_DONE && !wait_loop) {
        switch(job->state) {
            case COPY_CLEAN:
                clean_unit(job);
                break;
            case COPY_WALK:
                if(walk_unit(job) == WALK_END) {
                    end_walk(job);  // Error already logged
                }
                break;
            case COPY_ROUND:
                round_unit(job);
                break;
            case COPY_LIST_WALKED:
                list_walked_line(job);
                break;
            case COPY_LIST_CHANGED:
                list_changed_path(job);
                break;
            case COPY_WRITE_MANIFEST:
                finish_files(job);
                break;
            case COPY_SYNC:
                wait_loop = !sync_unit(job);
                break;
            case COPY_END:
                name_copy(job);
                break;
            case COPY_RETIRE:
                retire_copies(job);
                break;
            case COPY_DONE:
                break;
        }
        BOOL one_go = (job->state == COPY_ROUND && job->last_round)? TRUE: FALSE;
        if(!one_go && test_msectimer(t_slice)) {
            break;
        }
    }
    return job->state != COPY_DONE? 1: 0;
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC json_t *tranger2_copy_report(tranger2_copy_t *job)
{
    return json_pack("{s:s, s:s, s:b, s:b, s:s, s:I, s:I, s:i, s:I}",
        "copy_id", job->copy_id,
        "step", state_names[job->state],
        "finished", job->state == COPY_DONE? 1: 0,
        "failed", job->failed? 1: 0,
        "comment", job->comment,
        "files", job->files,
        "bytes", job->bytes,
        "rounds", job->rounds,
        "last_round_us", (json_int_t)(job->copy_id[0]? job->last_round_us: 0)
    );
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC void tranger2_close_copy(tranger2_copy_t *job)
{
    if(!job) {
        return;
    }
    for(tranger2_copy_t **pjob = &copy_jobs; *pjob; pjob = &(*pjob)->next) {
        if(*pjob == job) {
            *pjob = job->next;
            break;
        }
    }
    release_job(job);
    GBMEM_FREE(job->line)
    GBMEM_FREE(job)
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC json_t *tranger2_list_copies(hgobj gobj, const char *copy_directory, const char *database)
{
    char base[PATH_MAX];
    json_t *jn_copies = json_array();
    if(!build_path(base, sizeof(base), copy_directory, database, NULL)) {
        return jn_copies;   // Error already logged
    }
    json_t *jn_names = tr2_list_copy_names(base);
    int idx; json_t *jn_name;
    json_array_foreach(jn_names, idx, jn_name) {
        const char *name = json_string_value(jn_name);
        char path[PATH_MAX];
        char manifest_path[PATH_MAX];
        struct stat st;
        if(tr2_join_path(path, sizeof(path), base, name) < 0 ||
                tr2_join_path(manifest_path, sizeof(manifest_path), path, COPY_MANIFEST) < 0 ||
                (lstat(manifest_path, &st) < 0 && (errno == ENOENT || errno == ENOTDIR))) {
            continue;   // it is of somebody else
        }
        json_t *jn_manifest = tr2_read_json_file(manifest_path);
        const char *copy_id = json_string_value(json_object_get(jn_manifest, "copy_id"));
        if(!copy_id || strcmp(copy_id, name) != 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TRANGER,
                "msg",          "%s", "The manifest of a copy of a store is not good: the copy is not listed, and never removed",
                "path",         "%s", manifest_path,
                NULL
            );
            JSON_DECREF(jn_manifest)
            continue;
        }
        json_object_set_new(jn_manifest, "path", json_string(path));
        json_array_append_new(jn_copies, jn_manifest);
    }
    JSON_DECREF(jn_names)
    return jn_copies;
}

/***************************************************************************
 *  See tr2_copy.h
 ***************************************************************************/
PUBLIC BOOL tr2_is_copy_tree(const char *directory)
{
    char path[PATH_MAX];
    struct stat st;
    const char *name = strrchr(directory, '/');
    if(!name || strcmp(name + 1, COPY_TREE) != 0) {
        return FALSE;
    }
    int len = (int)(name - directory);
    if(snprintf(path, sizeof(path), "%.*s/" COPY_LIST, len, directory) >= (int)sizeof(path) ||
            lstat(path, &st) < 0) {
        return FALSE;
    }
    return (snprintf(path, sizeof(path), "%.*s/" COPY_MANIFEST, len, directory) < (int)sizeof(path) &&
        lstat(path, &st) == 0)? TRUE: FALSE;
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC int tranger2_delete_copy(
    hgobj gobj,
    const char *copy_directory,
    const char *database,
    const char *copy_id
)
{
    char base[PATH_MAX];
    if(!tr2_is_copy_id(copy_id)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Cannot delete a copy of a store, its id is not good",
            "copy_id",      "%s", copy_id,
            NULL
        );
        return -1;
    }
    if(!build_path(base, sizeof(base), copy_directory, database, NULL)) {
        return -1;  // Error already logged
    }
    if(!tr2_is_copy(base, copy_id)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Cannot delete a copy of a store, there is no copy with that id",
            "directory",    "%s", base,
            "copy_id",      "%s", copy_id,
            NULL
        );
        return -1;
    }
    return tr2_retire_copy(gobj, base, copy_id);
}




                    /***************************
                     *      The restore
                     ***************************/




/***************************************************************************
 *  The restore of a copy, in hand.
 *
 *  Root restores in a directory of the user of the yunos, for that user, and
 *  the copy is of that user too. So that user cannot be able to put a link in
 *  the way of what root reads or writes: every path of the copy is opened
 *  from `top` or `tree` with no link in it, and every path of the new store
 *  from `target`, whose directories are only of who restores until the last
 *  file is written. The two paths given are followed as they are: who
 *  restores answers for them.
 ***************************************************************************/
typedef struct {
    hgobj gobj;
    const char *copy;       // the directory of the copy, for the log
    int top;                // and its descriptor: it is looked up once
    int tree;               // <copy>/store
    int parent;             // the directory where the new store goes
    int target;             // <directory>.new, -1: only look at the copy
    char *bf;               // gbmem, COPY_IO_SIZE
} restore_t;

/***************************************************************************
 *  Return -1, always
 ***************************************************************************/
PRIVATE int restore_failed(restore_t *restore, const char *msg, const char *path, int err)
{
    gobj_log_error(restore->gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", err? MSGSET_SYSTEM: MSGSET_TRANGER,
        "msg",          "%s", msg,
        "copy",         "%s", restore->copy,
        "path",         "%s", path,
        "errno",        "%d", err,
        "serrno",       "%s", err? strerror(err): "",
        NULL
    );
    return -1;
}

/***************************************************************************
 *  See tr2_copy.h
 ***************************************************************************/
PUBLIC BOOL tr2_path_is_deep(const char *rel)
{
    int directories = 0;
    for(const char *p = strchr(rel, '/'); p; p = strchr(p + 1, '/')) {
        directories++;
    }
    return directories > COPY_PATH_DEPTH? TRUE: FALSE;
}

/***************************************************************************
 *  A path of the list stays inside the tree
 ***************************************************************************/
PUBLIC BOOL tr2_path_is_inside(const char *rel)
{
    if(rel[0] == '/' || strstr(rel, "//")) {
        return FALSE;
    }
    for(const char *p = rel; p; p = strchr(p, '/')) {
        if(*p == '/') {
            p++;
        }
        size_t len = strcspn(p, "/");
        if((len == 1 && p[0] == '.') || (len == 2 && p[0] == '.' && p[1] == '.')) {
            return FALSE;
        }
    }
    return TRUE;
}

/***************************************************************************
 *  The first `size` bytes of `in`, with the holes that it has. 0, or -1 with
 *  errno (0: the file ended before)
 ***************************************************************************/
PRIVATE int copy_bytes(int in, int out, off_t size, char *bf)
{
    off_t offset = 0;
    while(offset < size) {
        off_t data = lseek(in, offset, SEEK_DATA);
        if(data < 0) {
            if(errno == ENXIO) {
                break;      // a hole up to the end
            }
            return -1;
        }
        off_t hole = lseek(in, data, SEEK_HOLE);
        if(hole < 0) {
            return -1;
        }
        off_t end = hole < size? hole: size;
        while(data < end) {
            size_t room = (end - data) < COPY_IO_SIZE? (size_t)(end - data): COPY_IO_SIZE;
            ssize_t got = pread(in, bf, room, data);
            if(got <= 0) {
                if(got == 0) {
                    errno = 0;
                }
                return -1;
            }
            for(ssize_t done = 0; done < got; ) {
                ssize_t put = pwrite(out, bf + done, (size_t)(got - done), data + done);
                if(put <= 0) {
                    return -1;
                }
                done += put;
            }
            data += got;
        }
        offset = hole;
    }
    return ftruncate(out, size);
}

/***************************************************************************
 *  Root restores for the owner of the store: with its own files the yuno
 *  could not open them. Before the mode: a chown takes bits of it.
 *  Return 0, or -1 with errno
 ***************************************************************************/
PRIVATE int give_owner(int fd, const struct stat *st)
{
    return geteuid() == 0? fchown(fd, st->st_uid, st->st_gid): 0;
}

/***************************************************************************
 *  See tr2_copy.h
 ***************************************************************************/
PUBLIC int tr2_open_inside(int dir, const char *rel, struct stat *st)
{
    struct open_how how = {
        .flags = O_RDONLY|O_NONBLOCK|O_CLOEXEC,     // nor wait for a fifo
        .resolve = RESOLVE_BENEATH|RESOLVE_NO_SYMLINKS
    };
    int fd = (int)syscall(SYS_openat2, dir, rel[0]? rel: ".", &how, sizeof(how));
    if(fd >= 0 && fstat(fd, st) < 0) {
        int err = errno;
        close(fd);
        errno = err;
        return -1;
    }
    return fd;
}

/***************************************************************************
 *  The owner and the mode of a directory of the new store: the ones of the
 *  copy. `rel` "": the store itself. Return 0, or -1 with errno
 ***************************************************************************/
PRIVATE int dress_directory(restore_t *restore, const char *rel)
{
    struct stat st;
    int in = tr2_open_inside(restore->tree, rel, &st);
    if(in < 0) {
        return -1;
    }
    close(in);
    int fd = rel[0]?
        openat(restore->target, rel, O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC):
        fcntl(restore->target, F_DUPFD_CLOEXEC, 0);
    if(fd < 0) {
        return -1;
    }
    int ret = (give_owner(fd, &st) < 0 || fchmod(fd, st.st_mode & 02777) < 0)? -1: 0;
    int err = errno;
    close(fd);
    errno = err;
    return ret;
}

/***************************************************************************
 *  Remove `name` of the directory `parent`, and all that it has. It follows
 *  no link. Return 0, or -1 with errno
 ***************************************************************************/
PRIVATE int remove_tree_at(int parent, const char *name, int depth)
{
    int fd = openat(parent, name, O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
    if(fd < 0) {
        return unlinkat(parent, name, 0);
    }
    if(depth >= COPY_WALK_DEPTH) {
        close(fd);
        errno = ELOOP;
        return -1;
    }
    DIR *dir = fdopendir(fd);
    if(!dir) {
        int err = errno;
        close(fd);
        errno = err;
        return -1;
    }
    int ret = 0;
    struct dirent *entry;
    while(ret == 0 && (errno = 0, entry = readdir(dir))) {
        if(strcmp(entry->d_name, ".") != 0 && strcmp(entry->d_name, "..") != 0) {
            ret = remove_tree_at(fd, entry->d_name, depth + 1);
        }
    }
    int err = errno;
    closedir(dir);
    if(ret < 0 || err != 0) {
        errno = err;
        return -1;
    }
    return unlinkat(parent, name, AT_REMOVEDIR);
}

/***************************************************************************
 *  A file or a directory of the list. Return 0, or -1 (logged)
 ***************************************************************************/
PRIVATE int restore_entry(restore_t *restore, const char *name, json_int_t size, json_int_t mtime)
{
    char rel[PATH_MAX];
    struct stat st;

    size_t len = strlen(name);
    BOOL is_dir = name[len - 1] == '/'? TRUE: FALSE;
    if(len >= sizeof(rel) || !tr2_path_is_inside(name)) {
        return restore_failed(restore, "Copy of a store not good, its list has a path that is not of a store", name, 0);
    }
    snprintf(rel, sizeof(rel), "%.*s", (int)(is_dir? len - 1: len), name);
    int in = tr2_open_inside(restore->tree, rel, &st);
    if(in < 0) {
        return restore_failed(restore, "Copy of a store not good, a file of its list cannot be read", rel, errno);
    }
    if(is_dir? !S_ISDIR(st.st_mode): (!S_ISREG(st.st_mode) || st.st_size < (off_t)size)) {
        close(in);
        return restore_failed(restore, "Copy of a store not good, a file is shorter than its list says, or is not a file", rel, 0);
    }
    if(restore->target < 0) {
        close(in);
        return 0;
    }
    if(is_dir) {
        close(in);
        if(mkdirat(restore->target, rel, 0700) < 0) {
            return restore_failed(restore, "Cannot restore the copy of a store, a directory cannot be made", rel, errno);
        }
        return 0;
    }

    struct timespec times[2] = {
        {.tv_nsec = UTIME_OMIT},
        tr2_timespec_of(mtime)
    };
    int out = openat(restore->target, rel, O_CREAT|O_EXCL|O_RDWR|O_NOFOLLOW|O_CLOEXEC, 0600);
    int ret = (out < 0 || copy_bytes(in, out, (off_t)size, restore->bf) < 0 ||
        give_owner(out, &st) < 0 || fchmod(out, st.st_mode & 0777) < 0 || futimens(out, times) < 0)? -1: 0;
    int err = errno;
    if(out >= 0 && close(out) < 0 && ret == 0) {
        ret = -1;
        err = errno;
    }
    close(in);
    if(ret < 0) {
        return restore_failed(restore, "Cannot restore the copy of a store, a file cannot be written", rel, err);
    }
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int cmp_strings(const void *a, const void *b)
{
    return strcmp(*(const char * const *)a, *(const char * const *)b);
}

/***************************************************************************
 *  The directories above each file: the list of the walk has them before it,
 *  the changes of the rounds have not. So the directories go first.
 *  Return 0, or -1 (logged).
 ***************************************************************************/
PRIVATE int restore_list(restore_t *restore, json_t *jn_manifest)
{
    struct stat st;
    int fd = tr2_open_inside(restore->top, COPY_LIST, &st);
    FILE *list = fd >= 0? fdopen(fd, "r"): NULL;
    if(fd >= 0 && !list) {
        close(fd);
    }
    char *line = GBMEM_MALLOC(COPY_LINE_SIZE);
    json_t *jn_dirs = json_array();
    json_int_t files = 0;
    json_int_t bytes = 0;
    int ret = 0;
    if(!list || !line) {
        ret = restore_failed(restore, "Copy of a store not good, its list cannot be read", COPY_LIST, errno);
    }

    json_t *jn_line = NULL;
    const char *name = NULL;
    json_int_t size = 0;
    json_int_t mtime = 0;
    while(ret == 0) {
        int got = tr2_read_list_line(list, line, &jn_line, &name, &size, &mtime);
        if(got <= 0) {
            if(got < 0) {
                ret = restore_failed(restore, "Copy of a store not good, its list is damaged", COPY_LIST, errno);
            }
            break;
        }
        if(name[strlen(name) - 1] == '/') {
            json_array_append_new(jn_dirs, json_string(name));
        }
        JSON_DECREF(jn_line)
    }

    /*
     *  A directory sorts before what is in it
     */
    size_t n_dirs = json_array_size(jn_dirs);
    const char **dirs = (ret == 0 && n_dirs > 0)? GBMEM_MALLOC(n_dirs * sizeof(char *)): NULL;
    if(ret == 0 && n_dirs > 0 && !dirs) {
        ret = restore_failed(restore, "Cannot restore the copy of a store, no memory", COPY_LIST, 0);
    }
    if(dirs) {
        for(size_t i = 0; i < n_dirs; i++) {
            dirs[i] = json_string_value(json_array_get(jn_dirs, i));
        }
        qsort(dirs, n_dirs, sizeof(char *), cmp_strings);
        for(size_t i = 0; ret == 0 && i < n_dirs; i++) {
            ret = restore_entry(restore, dirs[i], 0, 0);    // Error already logged
        }
    }

    if(ret == 0) {
        rewind(list);
    }
    while(ret == 0) {
        int got = tr2_read_list_line(list, line, &jn_line, &name, &size, &mtime);
        if(got <= 0) {
            if(got < 0) {
                ret = restore_failed(restore, "Copy of a store not good, its list is damaged", COPY_LIST, errno);
            }
            break;
        }
        if(name[strlen(name) - 1] != '/') {
            files++;
            bytes += size;
            ret = restore_entry(restore, name, size, mtime);    // Error already logged
        }
        JSON_DECREF(jn_line)
    }
    if(ret == 0 && (files != json_integer_value(json_object_get(jn_manifest, "files")) ||
            bytes != json_integer_value(json_object_get(jn_manifest, "bytes")))) {
        ret = restore_failed(restore, "Copy of a store not good, its list is not the one of its manifest", COPY_LIST, 0);
    }

    /*
     *  The deepest ones first: one that has its owner is reached only
     *  through the ones that do not have it yet
     */
    for(size_t i = n_dirs; ret == 0 && restore->target >= 0 && i > 0; i--) {
        char rel[PATH_MAX];
        snprintf(rel, sizeof(rel), "%.*s", (int)(strlen(dirs[i - 1]) - 1), dirs[i - 1]);
        if(dress_directory(restore, rel) < 0) {
            ret = restore_failed(restore, "Cannot restore the copy of a store, a directory cannot have its owner and its mode", rel, errno);
        }
    }
    if(ret == 0 && restore->target >= 0 && dress_directory(restore, "") < 0) {
        ret = restore_failed(restore, "Cannot restore the copy of a store, a directory cannot have its owner and its mode", COPY_TREE, errno);
    }
    GBMEM_FREE(dirs)
    JSON_DECREF(jn_dirs)
    if(list) {
        fclose(list);
    }
    GBMEM_FREE(line)
    return ret;
}

/***************************************************************************
 *  Make `new_name` in the directory of `final_path`, for who restores only.
 *  Return NULL, or why it cannot be, with errno
 ***************************************************************************/
PRIVATE const char *open_target(restore_t *restore, const char *final_path, const char *new_name)
{
    char parent[PATH_MAX];
    struct stat st;

    snprintf(parent, sizeof(parent), "%s", final_path);
    char *slash = strrchr(parent, '/');
    const char *name = slash? final_path + (slash - parent) + 1: final_path;
    if(!slash) {
        snprintf(parent, sizeof(parent), ".");
    } else {
        slash[slash == parent? 1: 0] = 0;
    }
    restore->parent = open(parent, O_RDONLY|O_DIRECTORY|O_CLOEXEC);
    if(restore->parent < 0) {
        return "Cannot restore the copy of a store, the directory above it cannot be opened";
    }
    errno = 0;
    if(!name[0] || fstatat(restore->parent, name, &st, AT_SYMLINK_NOFOLLOW) == 0) {
        return "Cannot restore the copy of a store, the directory exists: move it away";
    }
    if(fstatat(restore->parent, new_name, &st, AT_SYMLINK_NOFOLLOW) == 0) {
        errno = 0;
        return "Cannot restore the copy of a store, a restore that did not finish left its directory: remove it";
    }
    if(mkdirat(restore->parent, new_name, 0700) < 0) {
        return "Cannot restore the copy of a store, its directory cannot be made";
    }
    restore->target = openat(restore->parent, new_name, O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
    if(restore->target < 0) {
        return "Cannot restore the copy of a store, its directory cannot be opened";
    }
    if(fstat(restore->target, &st) < 0 || st.st_uid != geteuid() || (st.st_mode & 0077)) {
        close(restore->target);
        restore->target = -1;
        errno = 0;
        return "Cannot restore the copy of a store, somebody changed its directory";
    }
    return NULL;
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC json_t *tranger2_restore_copy(hgobj gobj, const char *copy_path, const char *directory)
{
    restore_t restore = {.top = -1, .tree = -1, .parent = -1, .target = -1};
    char copy[PATH_MAX];
    struct stat st;
    char final_path[PATH_MAX] = {0};
    char new_name[NAME_MAX + 1] = {0};
    const char *final_name = "";
    BOOL only_look = empty_string(directory);

    restore.gobj = gobj;
    restore.copy = copy;
    if(!build_path(copy, sizeof(copy), copy_path, NULL)) {
        return NULL;    // Error already logged
    }
    json_t *jn_manifest = NULL;
    restore.top = open(copy, O_RDONLY|O_DIRECTORY|O_CLOEXEC);
    int fd = restore.top >= 0? tr2_open_inside(restore.top, COPY_MANIFEST, &st): -1;
    if(fd >= 0) {
        jn_manifest = json_loadfd(fd, 0, NULL);
        close(fd);
    }
    if(!json_is_object(jn_manifest)) {
        restore_failed(&restore, "It is not a copy of a store, or it is not whole: no manifest", COPY_MANIFEST, 0);
        JSON_DECREF(jn_manifest)
        if(restore.top >= 0) {
            close(restore.top);
        }
        return NULL;
    }

    int ret = 0;
    restore.tree = tr2_open_inside(restore.top, COPY_TREE, &st);
    if(restore.tree < 0) {
        ret = restore_failed(&restore, "Copy of a store not good, its files cannot be read", COPY_TREE, errno);
    }
    if(ret == 0 && !only_look) {
        if(!build_path(final_path, sizeof(final_path), directory, NULL)) {
            close(restore.tree);
            close(restore.top);
            JSON_DECREF(jn_manifest)
            return NULL;    // Error already logged
        }
        const char *slash = strrchr(final_path, '/');
        final_name = slash? slash + 1: final_path;
        const char *refusal;
        if(snprintf(new_name, sizeof(new_name), "%s.new", final_name) >= (int)sizeof(new_name)) {
            errno = ENAMETOOLONG;
            refusal = "Cannot restore the copy of a store, the path is too long";
        } else {
            refusal = open_target(&restore, final_path, new_name);
        }
        if(refusal) {
            ret = restore_failed(&restore, refusal, final_path, errno);
        } else {
            restore.bf = GBMEM_MALLOC(COPY_IO_SIZE);
            if(!restore.bf) {
                ret = restore_failed(&restore, "Cannot restore the copy of a store, no memory", final_path, 0);
            }
        }
    }

    if(ret == 0) {
        ret = restore_list(&restore, jn_manifest);      // Error already logged
    }
    if(ret == 0 && !only_look) {
        if(syncfs(restore.target) < 0 ||
                renameat(restore.parent, new_name, restore.parent, final_name) < 0) {
            ret = restore_failed(&restore, "Cannot restore the copy of a store, its files cannot be synced and named", final_path, errno);
        } else if(fsync(restore.parent) < 0) {
            /*
             *  The store is whole and in its disk: only its name can be
             *  lost, and only with a power cut now
             */
            restore_failed(&restore, "The copy of a store is restored, but the directory above it cannot be synced", final_path, errno);
        }
    }
    if(ret < 0 && restore.target >= 0 && remove_tree_at(restore.parent, new_name, 0) < 0) {
        restore_failed(&restore, "Cannot remove what a restore that failed left", new_name, errno);
    }
    close(restore.top);
    if(restore.tree >= 0) {
        close(restore.tree);
    }
    if(restore.target >= 0) {
        close(restore.target);
    }
    if(restore.parent >= 0) {
        close(restore.parent);
    }
    GBMEM_FREE(restore.bf)
    if(ret < 0) {
        JSON_DECREF(jn_manifest)
        return NULL;
    }
    return jn_manifest;
}
