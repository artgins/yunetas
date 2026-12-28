/****************************************************************************
 *          test_fs_watcher_overflow.c
 *
 *  fs_watcher when its inotify queue OVERFLOWS, whoever owns it.
 *
 *  After an IN_Q_OVERFLOW the watcher walks the tree and hands every
 *  directory to its owner (FS_RESCAN_DIR_TYPE), a slice per loop turn. The
 *  owner reads what each directory holds, and that can be slow: a
 *  timeranger2 follower of 50000 keys on the busy disk of node B took
 *  minutes, and while one pass held the loop the yuno answered nothing (its
 *  agent, its commands, its timers). The pass gives the loop back every
 *  slice.
 *
 *  The overflow is real: with the loop NOT running, more directories than
 *  the queue holds are created in the watched root (one IN_CREATE each).
 *  The owner here is slow on purpose (OWNER_US per directory, a pass of
 *  seconds), and a periodic timer probes the loop. Then:
 *
 *      - the overflow is announced, and a pass follows;
 *      - every directory is told to the owner, heard or rescanned;
 *      - the loop is never deaf for more than MAX_DEAF_MS, while the pass
 *        takes seconds (in one piece it would be deaf for all of them);
 *      - the watcher's own cost per directory (the pass less the owner's
 *        time) does not grow with the tree: on it, at most MAX_OWN_GROWTH
 *        times the cost of the same pass over SMALL_DIRS directories (+
 *        MAX_OWN_SLACK_US), measured first on the same machine. A cost that
 *        grows with the tree, as an index rebuilt per slice did, makes a
 *        pass of minutes;
 *      - a directory born in the overflow is watched after it: a file
 *        created in it is heard;
 *      - a directory watched BEFORE the overflow, deleted and created again
 *        while the queue was full (its IN_DELETE_SELF and IN_IGNORED lost
 *        with the rest), is watched again: a file created in it is heard.
 *        Up to 7.25.20 the pass found its path in the table of watches,
 *        under the wd of the directory that went, and never watched the
 *        new one.
 *
 *  And an owner that STOPS the watcher from its FS_OVERFLOW_TYPE callback
 *  (do_test_stop_on_overflow): no pass is started for a watcher being
 *  destroyed. Up to 7.25.20 the watcher built the index of the pass and
 *  created and armed its timer, all of it thrown away when the batch ended.
 *  The timer is what shows: yev_loop says each timer it creates under the
 *  global trace `liburing`, and the test counts those lines.
 *
 *  And fs_queued_events_end() of a watcher whose read has COMPLETED and
 *  not been handed over (do_test_queued_events_end): the loop stopped, the
 *  kernel reads the first events at the next system call and keeps them
 *  in the completion ring, where FIONREAD no longer counts them. The
 *  answer must still be where the events end, that read included.
 *
 *  And a root that cannot be watched (do_test_root_unwatchable: mode 000,
 *  SKIPPED as root): no watcher is created. Up to 7.25.20 a watcher was
 *  handed over all the same, watching nothing.
 *
 *  And FS_FLAG_DIR_FDS (do_test_dir_fds): a subdirectory created is told
 *  with `subdir_wd`, whose descriptor (fs_watcher_dir_fd()) is that very
 *  directory; the root has none (ENOTSUP). The subdirectory removed and
 *  made again before the watcher reads anything: its old watch answers
 *  ENOENT, the new one has a descriptor of its own on another inode, an
 *  openat() through the old descriptor does not reach the new directory,
 *  and once the events held by the old descriptor come the table holds the
 *  root and the new directory only (the descriptor held IN_DELETE_SELF and
 *  IN_IGNORED until it was closed). After the stop the process holds the
 *  descriptors it held before the watcher (/proc/self/fd): none leaks.
 *
 *  And the open-files limit (do_test_dir_fds_limit): with a small soft
 *  limit, the directories watched through descriptors are said once when
 *  they reach half of it; out of descriptors (EMFILE), the failure to open
 *  a directory is said ONCE however many fail (they are watched by path,
 *  counted), and when one opens again, how many went by path. The half is
 *  the process's (do_test_dir_fds_limit_process): two watchers of 40
 *  directories each, under a soft limit of 128, say it once. Up to 7.25.21
 *  each watcher counted its own, and neither said it.
 *
 *  And an end of the queued events said past the stream
 *  (do_test_padded_end): FIONREAD fails once (__wrap_ioctl), so
 *  fs_queued_events_end() counts a read whole, unseen. The watcher is quiet
 *  after it, and must still reach that end: an FS_BATCH_END at it, the
 *  stream there, and the next events after it. Up to 7.25.21 an owner
 *  waiting for that end waited for unrelated events, for ever on a quiet
 *  watcher.
 *
 *  The end said when FIONREAD fails is not short
 *  (do_test_padded_end_not_short): with far more than a read queued, every
 *  event queued when it was said ends at it or before. Up to 7.25.21 a
 *  read whole was all that was added, and the owner did too soon what it
 *  left for after them. And a FIONREAD that keeps failing
 *  (do_test_fionread_broken) ends the watcher, its owner told
 *  (FS_WATCHER_GONE): up to 7.25.21 the end was never closed.
 *
 *  A subdirectory whose watch cannot be made (ENOSPC at max_user_watches,
 *  __wrap_inotify_add_watch) is tried again at the end of each batch
 *  (do_test_unwatched_retry): once there are watches again, it is handed
 *  as created with its watch, and what is made in it is heard. Up to
 *  7.25.21 it was never watched: nothing made in it was ever heard. A
 *  subdirectory made in it meanwhile is watched and handed as created too
 *  (up to 7.25.22 it never was). And a subtree made meanwhile is watched
 *  within the batch's bound (do_test_unwatched_subtree_bound): out of
 *  watches again under it, the first failure ends the batch's tries, and
 *  then it is watched UNWATCHED_RETRIES_PER_BATCH (64) per batch at most,
 *  each directory handed once, parent first. Its first form tried every
 *  directory of the subtree at once, each one failing.
 *
 *  And the ROOT deleted and created again while the queue is full
 *  (do_test_root_reborn, recursive and not): after the pass the new root
 *  is watched, a file created in it is heard. Up to 7.25.20 the pass
 *  watched again the directories it met, never the root it started from.
 *  And the entry of the old root, whose IN_IGNORED went with the rest, is
 *  taken out of the table of watches once the stream is past where it
 *  would have come: up to 7.25.21 it stayed for good.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <stdlib.h>
#include <limits.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <time.h>
#include <sys/inotify.h>
#include <dirent.h>
#include <sys/resource.h>
#include <sys/ioctl.h>
#include <stdarg.h>

#include <gobj.h>
#include <kwid.h>
#include <helpers.h>
#include <yev_loop.h>
#include <fs_watcher.h>
#include <testing.h>

#define APP "test_fs_watcher_overflow"

/*
 *  FIONREAD fails `fionread_fails` times (linked with --wrap=ioctl)
 */
int __real_ioctl(int fd, unsigned long request, ...);
int __wrap_ioctl(int fd, unsigned long request, ...);
static int fionread_fails = 0;

int __wrap_ioctl(int fd, unsigned long request, ...)
{
    va_list ap;
    va_start(ap, request);
    void *arg = va_arg(ap, void *);
    va_end(ap);
    if(request == FIONREAD && fionread_fails > 0) {
        fionread_fails--;
        errno = EIO;
        return -1;
    }
    return __real_ioctl(fd, request, arg);
}

int __real_inotify_add_watch(int fd, const char *pathname, uint32_t mask);
int __wrap_inotify_add_watch(int fd, const char *pathname, uint32_t mask);
static const char *watch_enospc_path = NULL;   // its watch fails, ENOSPC
static const char *watch_enospc_under = NULL;  // the watch of everything under it fails, ENOSPC
static int add_watch_calls = 0;

int __wrap_inotify_add_watch(int fd, const char *pathname, uint32_t mask)
{
    add_watch_calls++;
    if(watch_enospc_path && strcmp(pathname, watch_enospc_path) == 0) {
        errno = ENOSPC;
        return -1;
    }
    if(watch_enospc_under && strncmp(pathname, watch_enospc_under, strlen(watch_enospc_under)) == 0 &&
            pathname[strlen(watch_enospc_under)] == '/') {
        errno = ENOSPC;
        return -1;
    }
    return __real_inotify_add_watch(fd, pathname, mask);
}

#define EXTRA_DIRS  4096        // beyond the queue's limit
#define OWNER_US    100         // what the owner spends on each directory of the pass
#define PROBE_MS    50
#define MAX_DEAF_MS 1000
#define MAX_WAIT_MS 10000       // for an overflow or its pass: by time, 200000 empty turns of the loop last 1 ms
#define SMALL_DIRS          4096    // the tree the big pass is held against
#define MAX_OWN_GROWTH      6       // the watcher's cost per directory on the big tree: at most six times the small one's
#define MAX_OWN_SLACK_US    20      // ... plus this, for the noise of a short pass
#define REBORN_DIR  "reborn"    // watched before the flood, deleted and created again in it

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE yev_loop_h yev_loop;
PRIVATE char root[PATH_MAX];
PRIVATE int n_dirs = 0;

PRIVATE json_t *told = NULL;        // directory name -> times told (created or rescanned)
PRIVATE int tells = 0;              // every tell: the progress of a pass, at no cost per turn
PRIVATE int overflows = 0;
PRIVATE int rescan_dirs = 0;
PRIVATE int files_created = 0;

PRIVATE uint64_t owner_us = 0;     // time spent by the owner in the pass
PRIVATE uint64_t rescan_first_t = 0; // the pass, from its first directory told to its last
PRIVATE uint64_t rescan_last_t = 0;

PRIVATE uint64_t probe_last = 0;
PRIVATE uint64_t probe_max_gap = 0;

PRIVATE int stop_overflows = 0;     // FS_OVERFLOW_TYPE told to the owner that stops
PRIVATE int stop_rescanned = 0;     // FS_RESCAN_DIR_TYPE told to it
PRIVATE int timers_created = 0;     // "yev_create_timer_event" lines, under the trace

PRIVATE int end_files = 0;          // FS_FILE_CREATED_TYPE told to the owner of the queued-end test
PRIVATE int root_overflows = 0;     // FS_OVERFLOW_TYPE told to the owner of a reborn root
PRIVATE int root_files = 0;         // FS_FILE_CREATED_TYPE told to it

/***************************************************************
 *              Callbacks
 ***************************************************************/
PRIVATE uint64_t now_us(void)   // a measure, not a timeout: the helpers count ms
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000 + (uint64_t)ts.tv_nsec / 1000;
}

PRIVATE void tell(const char *directory, const char *filename)
{
    /*
     *  A directory of the root is told either by its IN_CREATE (directory
     *  = the root, filename = its name) or by the pass (directory = it)
     */
    const char *name = NULL;
    if(strcmp(directory, root)==0) {
        name = filename;
    } else if(strncmp(directory, root, strlen(root))==0 && directory[strlen(root)]=='/') {
        name = directory + strlen(root) + 1;
    }
    if(!empty_string(name)) {
        tells++;
        json_object_set_new(told, name,
            json_integer(json_integer_value(json_object_get(told, name)) + 1)
        );
    }
}

PRIVATE int fs_callback(fs_event_t *fs_event)
{
    const char *directory = (const char *)fs_event->directory;
    const char *filename = (const char *)fs_event->filename;

    switch(fs_event->fs_type) {
        case FS_SUBDIR_CREATED_TYPE:
            tell(directory, filename);
            break;
        case FS_OVERFLOW_TYPE:
            overflows++;
            break;
        case FS_RESCAN_DIR_TYPE:
            {
                uint64_t t = now_us();
                rescan_dirs++;
                if(rescan_dirs == 1) {
                    rescan_first_t = t;
                }
                rescan_last_t = t;
                tell(directory, "");
                usleep(OWNER_US);   // a slow owner: it reads what the directory holds
                owner_us += now_us() - t;
            }
            break;
        case FS_FILE_CREATED_TYPE:
            files_created++;
            break;
        default:
            break;
    }
    return 0;
}

PRIVATE int fs_callback_stop(fs_event_t *fs_event)
{
    switch(fs_event->fs_type) {
        case FS_OVERFLOW_TYPE:
            stop_overflows++;
            fs_stop_watcher_event(fs_event);
            gobj_set_global_trace2(TRACE_URING, TRUE);  // from here each timer created is said
            break;
        case FS_RESCAN_DIR_TYPE:
            stop_rescanned++;
            break;
        default:
            break;
    }
    return 0;
}

PRIVATE int fs_callback_root(fs_event_t *fs_event)
{
    switch(fs_event->fs_type) {
        case FS_OVERFLOW_TYPE:
            root_overflows++;
            break;
        case FS_FILE_CREATED_TYPE:
            root_files++;
            break;
        default:
            break;
    }
    return 0;
}

PRIVATE int fs_callback_end(fs_event_t *fs_event)
{
    if(fs_event->fs_type == FS_FILE_CREATED_TYPE) {
        end_files++;
    }
    return 0;
}

PRIVATE int count_timers_write(void *v, int priority, const char *bf, size_t len)
{
    if(strstr(bf, "\"yev_create_timer_event\"")) {
        timers_created++;
    }
    return 0;
}

PRIVATE int probe_callback(yev_event_h yev_event)
{
    if(yev_get_state(yev_event) != YEV_ST_IDLE) {
        return 0;   // its stop
    }
    uint64_t now = time_in_milliseconds_monotonic();
    if(now - probe_last > probe_max_gap) {
        probe_max_gap = now - probe_last;
    }
    probe_last = now;
    return 0;
}

/***************************************************************
 *              Helpers
 ***************************************************************/
PRIVATE int max_queued_events(void)
{
    int n = 16384;  // the kernel's default
    FILE *f = fopen("/proc/sys/fs/inotify/max_queued_events", "r");
    if(f) {
        if(fscanf(f, "%d", &n) != 1) {
            n = 16384;
        }
        fclose(f);
    }
    return n;
}

PRIVATE int count_open_fds(void)    // -1: /proc/self/fd cannot be listed
{
    DIR *d = opendir("/proc/self/fd");
    if(!d) {
        return -1;
    }
    int n = 0;
    struct dirent *de;
    while((de = readdir(d)) != NULL) {
        if(de->d_name[0] != '.') {
            n++;
        }
    }
    closedir(d);
    return n;
}

PRIVATE int count_told(void)
{
    int n = 0;
    const char *name; json_t *v;
    json_object_foreach(told, name, v) {
        if(json_integer_value(v) > 0) {
            n++;
        }
    }
    return n;
}

/***************************************************************************
 *  An owner that stops the watcher when it is told of the overflow
 ***************************************************************************/
PRIVATE int do_test_stop_on_overflow(void)
{
    int result = 0;
    char root2[PATH_MAX];
    build_path(root2, sizeof(root2), getenv("HOME"), "tests_yuneta", "fs_watcher_overflow_stop", NULL);
    rmrdir(root2);
    mkrdir(root2, 02770);

    set_expected_results("fs_watcher stopped on overflow: watch", NULL, NULL, NULL, 1);
    fs_event_t *fs_event = fs_create_watcher_event(
        yev_loop,
        root2,
        0,
        fs_callback_stop,
        0,
        NULL,
        NULL
    );
    if(!fs_event) {
        return -1;
    }
    if(fs_start_watcher_event(fs_event) < 0) {
        printf("%sERROR%s --> the watcher could not be started\n", On_Red BWhite, Color_Off);
        fs_stop_watcher_event(fs_event);
        return -1;
    }
    for(int i = 0; i < 5; i++) {
        yev_loop_run_once(yev_loop);
    }
    result += test_json(NULL);

    /*
     *  The queue filled, with the loop stopped, by one directory created
     *  and removed over and over (two events each, no disk left behind)
     */
    set_expected_results(
        "fs_watcher stopped on overflow: no pass",
        json_pack("[{s:s}]",
            "msg", "inotify IN_Q_OVERFLOW: events lost, rescanning the watched tree"
        ),
        NULL, NULL, 1
    );
    gobj_log_register_handler("count_timers", 0, count_timers_write, 0);
    gobj_log_add_handler("count_timers", "count_timers", LOG_OPT_ALL, 0);

    char churn[PATH_MAX];
    build_path(churn, sizeof(churn), root2, "c", NULL);
    for(int i = 0; i < max_queued_events()/2 + 1024; i++) {
        if(mkdir(churn, 0700) < 0 || rmdir(churn) < 0) {
            printf("%sERROR%s --> cannot churn %s: %s\n", On_Red BWhite, Color_Off, churn, strerror(errno));
            result += -1;
            break;
        }
    }
    uint64_t t_overflow = start_msectimer(MAX_WAIT_MS);
    while(stop_overflows == 0 && !test_msectimer(t_overflow)) {
        yev_loop_run_once(yev_loop);
    }
    gobj_set_global_trace2(TRACE_URING, FALSE);
    for(int i = 0; i < 10; i++) {
        yev_loop_run_once(yev_loop);
    }
    gobj_log_del_handler("count_timers");

    if(stop_overflows != 1) {
        printf("%sERROR%s --> the overflow told %d times, expected 1: the test did not test\n",
            On_Red BWhite, Color_Off, stop_overflows);
        result += -1;
    }
    if(timers_created != 0 || stop_rescanned != 0) {
        printf("%sERROR%s --> a watcher stopped on overflow: %d rescan timer(s) created, %d directories rescanned, expected 0/0\n",
            On_Red BWhite, Color_Off, timers_created, stop_rescanned);
        result += -1;
    }
    result += test_json(NULL);

    rmrdir(root2);
    return result;
}

/***************************************************************************
 *  A root that cannot be watched
 ***************************************************************************/
PRIVATE int do_test_root_unwatchable(void)
{
    if(geteuid() == 0) {
        printf("     SKIPPED the unwatchable root, running as root: a mode of 000 is still read\n");
        return 0;
    }
    int result = 0;
    char root5[PATH_MAX];
    build_path(root5, sizeof(root5), getenv("HOME"), "tests_yuneta", "fs_watcher_unwatchable", NULL);
    rmrdir(root5);
    mkrdir(root5, 02770);
    chmod(root5, 0);

    set_expected_results(
        "fs_watcher unwatchable root: no watcher",
        json_pack("[{s:s}]",
            "msg", "inotify_add_watch() FAILED"
        ),
        NULL, NULL, 1
    );
    fs_event_t *fs_event = fs_create_watcher_event(
        yev_loop,
        root5,
        FS_FLAG_RECURSIVE_PATHS,
        fs_callback_end,
        0,
        NULL,
        NULL
    );
    if(fs_event) {
        printf("%sERROR%s --> a watcher of a root that cannot be watched was created\n", On_Red BWhite, Color_Off);
        result += -1;
        fs_stop_watcher_event(fs_event);
        for(int i = 0; i < 5; i++) {
            yev_loop_run_once(yev_loop);
        }
    }
    result += test_json(NULL);

    chmod(root5, 02770);
    rmrdir(root5);
    return result;
}

/***************************************************************************
 *  Where the queued events end, with a read completed and not handed over
 ***************************************************************************/
#define END_FILES   20      // "f00".."f19": 16 bytes of header and 16 of name each
PRIVATE int do_test_queued_events_end(void)
{
    int result = 0;
    char root4[PATH_MAX];
    build_path(root4, sizeof(root4), getenv("HOME"), "tests_yuneta", "fs_watcher_queued_end", NULL);
    rmrdir(root4);
    mkrdir(root4, 02770);
    end_files = 0;

    set_expected_results("fs_watcher queued end: a read completed and not handed over", NULL, NULL, NULL, 1);
    fs_event_t *fs_event = fs_create_watcher_event(
        yev_loop,
        root4,
        0,
        fs_callback_end,
        0,
        NULL,
        NULL
    );
    if(!fs_event) {
        return -1;
    }
    if(fs_start_watcher_event(fs_event) < 0) {
        printf("%sERROR%s --> the watcher could not be started\n", On_Red BWhite, Color_Off);
        fs_stop_watcher_event(fs_event);
        return -1;
    }
    for(int i = 0; i < 5; i++) {
        yev_loop_run_once(yev_loop);    // the read is in the kernel, waiting
    }

    /*
     *  With the loop stopped: each file created is an IN_CREATE of 32
     *  bytes; the first one wakes the read, done at the next system call
     */
    size_t expected = 0;
    for(int i = 0; i < END_FILES; i++) {
        char name[16], path[PATH_MAX];
        snprintf(name, sizeof(name), "f%02d", i);
        build_path(path, sizeof(path), root4, name, NULL);
        int fd = open(path, O_CREAT|O_WRONLY, 0600);
        if(fd >= 0) {
            close(fd);
        }
        expected += sizeof(struct inotify_event) + 16;
    }
    uint64_t end = fs_queued_events_end(fs_event);

    for(int i = 0; i < 50 && end_files < END_FILES; i++) {
        yev_loop_run_once(yev_loop);
    }
    if(end_files != END_FILES) {
        printf("%sERROR%s --> %d files heard, expected %d\n", On_Red BWhite, Color_Off, end_files, END_FILES);
        result += -1;
    }
    if(fs_event->offset != (uint64_t)expected || end != (uint64_t)expected) {
        printf("%sERROR%s --> the queued events end at %lu (the stream at %lu once handed over), expected %lu\n",
            On_Red BWhite, Color_Off, (unsigned long)end, (unsigned long)fs_event->offset,
            (unsigned long)expected);
        result += -1;
    }
    fs_stop_watcher_event(fs_event);
    for(int i = 0; i < 10; i++) {
        yev_loop_run_once(yev_loop);
    }
    result += test_json(NULL);

    rmrdir(root4);
    return result;
}

/***************************************************************************
 *  An end said past the stream, on a quiet watcher
 ***************************************************************************/
PRIVATE int pad_files = 0;
PRIVATE int pad_batch_ends = 0;
PRIVATE uint64_t pad_last_end = 0;

PRIVATE uint64_t pad_last_event_end = 0;
PRIVATE int pad_gone = 0;

PRIVATE int fs_callback_pad(fs_event_t *fs_event)
{
    if(fs_event->fs_type == FS_FILE_CREATED_TYPE) {
        pad_files++;
        if(fs_event->offset_end > pad_last_event_end) {
            pad_last_event_end = fs_event->offset_end;
        }
    }
    if(fs_event->fs_type == FS_WATCHER_GONE_TYPE) {
        pad_gone++;
    }
    if(fs_event->fs_type == FS_BATCH_END_TYPE) {
        pad_batch_ends++;
        pad_last_end = fs_event->offset;
    }
    return 0;
}

PRIVATE int create_file_in(const char *dir, const char *name)
{
    char path[PATH_MAX];
    build_path(path, sizeof(path), dir, name, NULL);
    int fd = open(path, O_CREAT|O_WRONLY, 0600);
    if(fd < 0) {
        return -1;
    }
    close(fd);
    return 0;
}

PRIVATE int do_test_padded_end(void)
{
    int result = 0;
    char root5[PATH_MAX];
    build_path(root5, sizeof(root5), getenv("HOME"), "tests_yuneta", "fs_watcher_padded_end", NULL);
    rmrdir(root5);
    mkrdir(root5, 02770);
    pad_files = 0;

    set_expected_results(
        "fs_watcher padded end: an end said past the stream is reached on a quiet watcher",
        json_pack("[{s:s}]",
            "msg", "ioctl(FIONREAD) FAILED: the events queued by now are not counted"
        ),
        NULL, NULL, 1
    );
    fs_event_t *fs_event = fs_create_watcher_event(
        yev_loop,
        root5,
        FS_FLAG_BATCH_END,
        fs_callback_pad,
        0,
        NULL,
        NULL
    );
    if(!fs_event) {
        return -1;
    }
    if(fs_start_watcher_event(fs_event) < 0) {
        printf("%sERROR%s --> the watcher could not be started\n", On_Red BWhite, Color_Off);
        fs_stop_watcher_event(fs_event);
        return -1;
    }
    for(int i = 0; i < 5; i++) {
        yev_loop_run_once(yev_loop);
    }
    create_file_in(root5, "first");
    for(int i = 0; i < 50 && pad_files < 1; i++) {
        yev_loop_run_once(yev_loop);
    }

    fionread_fails = 1;
    uint64_t end = fs_queued_events_end(fs_event);
    fionread_fails = 0;
    if(end <= fs_event->offset) {
        printf("%sERROR%s --> FIONREAD failed and the end (%lu) is not past the stream (%lu)\n",
            On_Red BWhite, Color_Off, (unsigned long)end, (unsigned long)fs_event->offset);
        result += -1;
    }

    pad_batch_ends = 0;
    pad_last_end = 0;
    for(int i = 0; i < 50 && pad_batch_ends == 0; i++) {
        usleep(2000);                   // nothing happens in the tree; the turn
        yev_loop_run_once(yev_loop);    // of the loop does not wait: time passes here
    }
    if(pad_batch_ends == 0 || pad_last_end < end || fs_event->offset < end) {
        printf("%sERROR%s --> a quiet watcher did not reach the end said past it: %d FS_BATCH_END, at %lu, the stream at %lu, the end %lu\n",
            On_Red BWhite, Color_Off, pad_batch_ends, (unsigned long)pad_last_end,
            (unsigned long)fs_event->offset, (unsigned long)end);
        result += -1;
    }

    create_file_in(root5, "second");
    for(int i = 0; i < 50 && pad_files < 2; i++) {
        yev_loop_run_once(yev_loop);
    }
    if(pad_files != 2 || fs_event->offset <= end) {
        printf("%sERROR%s --> the events after the end: %d files heard (expected 2), the stream at %lu (past %lu)\n",
            On_Red BWhite, Color_Off, pad_files, (unsigned long)fs_event->offset, (unsigned long)end);
        result += -1;
    }

    fs_stop_watcher_event(fs_event);
    for(int i = 0; i < 10; i++) {
        yev_loop_run_once(yev_loop);
    }
    result += test_json(NULL);

    rmrdir(root5);
    return result;
}

/***************************************************************************
 *  The end said when FIONREAD fails holds every event queued
 ***************************************************************************/
PRIVATE int do_test_padded_end_not_short(void)
{
    int result = 0;
    char root7[PATH_MAX];
    build_path(root7, sizeof(root7), getenv("HOME"), "tests_yuneta", "fs_watcher_pad_not_short", NULL);
    rmrdir(root7);
    mkrdir(root7, 02770);
    pad_files = 0;
    pad_last_event_end = 0;

    set_expected_results(
        "fs_watcher padded end: not short",
        json_pack("[{s:s}]",
            "msg", "ioctl(FIONREAD) FAILED: the events queued by now are not counted"
        ),
        NULL, NULL, 1
    );
    fs_event_t *fs_event = fs_create_watcher_event(
        yev_loop, root7, FS_FLAG_BATCH_END, fs_callback_pad, 0, NULL, NULL
    );
    if(!fs_event || fs_start_watcher_event(fs_event) < 0) {
        printf("%sERROR%s --> the watcher could not be started\n", On_Red BWhite, Color_Off);
        return -1;
    }
    for(int i = 0; i < 5; i++) {
        yev_loop_run_once(yev_loop);
    }

    /*
     *  1000 files: far more than a read (32 events of the largest size)
     */
    char name[32];
    for(int i = 0; i < 1000; i++) {
        snprintf(name, sizeof(name), "f%04d", i);
        create_file_in(root7, name);
    }
    fionread_fails = 1;
    uint64_t end = fs_queued_events_end(fs_event);
    fionread_fails = 0;

    for(int i = 0; i < 500 && pad_files < 1000; i++) {
        yev_loop_run_once(yev_loop);
    }
    if(pad_files != 1000 || pad_last_event_end > end) {
        printf("%sERROR%s --> the end said with FIONREAD failed (%lu) is short: %d files heard, the last ends at %lu\n",
            On_Red BWhite, Color_Off, (unsigned long)end, pad_files, (unsigned long)pad_last_event_end);
        result += -1;
    }

    pad_batch_ends = 0;
    pad_last_end = 0;
    for(int i = 0; i < 50 && pad_last_end < end; i++) {
        usleep(2000);
        yev_loop_run_once(yev_loop);
    }
    if(fs_event->offset < end) {
        printf("%sERROR%s --> a quiet watcher did not reach the end said past it: the stream at %lu, the end %lu\n",
            On_Red BWhite, Color_Off, (unsigned long)fs_event->offset, (unsigned long)end);
        result += -1;
    }

    fs_stop_watcher_event(fs_event);
    for(int i = 0; i < 10; i++) {
        yev_loop_run_once(yev_loop);
    }
    result += test_json(NULL);
    rmrdir(root7);
    return result;
}

/***************************************************************************
 *  A FIONREAD that keeps failing ends the watcher, its owner told
 ***************************************************************************/
PRIVATE int do_test_fionread_broken(void)
{
    int result = 0;
    char root8[PATH_MAX];
    build_path(root8, sizeof(root8), getenv("HOME"), "tests_yuneta", "fs_watcher_fionread_broken", NULL);
    rmrdir(root8);
    mkrdir(root8, 02770);
    pad_gone = 0;

    set_expected_results(
        "fs_watcher FIONREAD broken: the watcher is gone, its owner told",
        json_pack("[{s:s},{s:s},{s:s}]",
            "msg", "ioctl(FIONREAD) FAILED: the events queued by now are not counted",
            "msg", "ioctl(FIONREAD) FAILED: the events queued by now are not counted",
            "msg", "The events queued by the kernel cannot be counted: an end said past the stream cannot be closed, the watcher is gone"
        ),
        NULL, NULL, 1
    );
    fs_event_t *fs_event = fs_create_watcher_event(
        yev_loop, root8, FS_FLAG_BATCH_END, fs_callback_pad, 0, NULL, NULL
    );
    if(!fs_event || fs_start_watcher_event(fs_event) < 0) {
        printf("%sERROR%s --> the watcher could not be started\n", On_Red BWhite, Color_Off);
        return -1;
    }
    for(int i = 0; i < 5; i++) {
        yev_loop_run_once(yev_loop);
    }

    fionread_fails = 1000;
    fs_queued_events_end(fs_event);
    for(int i = 0; i < 50 && pad_gone == 0; i++) {
        usleep(2000);
        yev_loop_run_once(yev_loop);
    }
    fionread_fails = 0;
    if(pad_gone != 1) {
        printf("%sERROR%s --> FIONREAD broken: the owner was told the watcher is gone %d times, expected 1\n",
            On_Red BWhite, Color_Off, pad_gone);
        result += -1;
        fs_stop_watcher_event(fs_event);
    }
    for(int i = 0; i < 10; i++) {
        yev_loop_run_once(yev_loop);
    }
    result += test_json(NULL);
    rmrdir(root8);
    return result;
}

/***************************************************************************
 *  A subdirectory that could not be watched is watched later
 ***************************************************************************/
PRIVATE int unw_created_unwatched = 0;
PRIVATE int unw_created_watched = 0;
PRIVATE int unw_files_in_a = 0;
PRIVATE int unw_sub_created_watched = 0;    // "a/sub", made while "a" was not watched
PRIVATE int unw_files_in_sub = 0;

PRIVATE int fs_callback_unwatched(fs_event_t *fs_event)
{
    if(fs_event->fs_type == FS_SUBDIR_CREATED_TYPE &&
            strcmp((const char *)fs_event->filename, "a") == 0) {
        if(fs_event->subdir_wd < 0) {
            unw_created_unwatched++;
        } else {
            unw_created_watched++;
        }
    }
    if(fs_event->fs_type == FS_SUBDIR_CREATED_TYPE &&
            strcmp((const char *)fs_event->filename, "sub") == 0 && fs_event->subdir_wd >= 0) {
        unw_sub_created_watched++;
    }
    if(fs_event->fs_type == FS_FILE_CREATED_TYPE) {
        const char *dir = (const char *)fs_event->directory;
        size_t n = strlen(dir);
        if(n >= 2 && strcmp(dir + n - 2, "/a") == 0) {
            unw_files_in_a++;
        }
        if(n >= 4 && strcmp(dir + n - 4, "/sub") == 0) {
            unw_files_in_sub++;
        }
    }
    return 0;
}

PRIVATE int do_test_unwatched_retry(void)
{
    int result = 0;
    char root9[PATH_MAX], dir_a[PATH_MAX], dir_b[PATH_MAX], dir_sub[PATH_MAX];
    build_path(root9, sizeof(root9), getenv("HOME"), "tests_yuneta", "fs_watcher_unwatched", NULL);
    build_path(dir_a, sizeof(dir_a), root9, "a", NULL);
    build_path(dir_b, sizeof(dir_b), root9, "b", NULL);
    build_path(dir_sub, sizeof(dir_sub), dir_a, "sub", NULL);
    rmrdir(root9);
    mkrdir(root9, 02770);
    unw_created_unwatched = unw_created_watched = unw_files_in_a = 0;
    unw_sub_created_watched = unw_files_in_sub = 0;

    set_expected_results(
        "fs_watcher: a directory that could not be watched is watched later",
        json_pack("[{s:s},{s:s}]",
            "msg", "Cannot watch a directory, out of inotify watches or memory: tried again at each batch (and the next ones that fail, counted)",
            "msg", "Directories watched again: every one that could not be is watched now"
        ),
        NULL, NULL, 1
    );
    fs_event_t *fs_event = fs_create_watcher_event(
        yev_loop, root9, FS_FLAG_RECURSIVE_PATHS, fs_callback_unwatched, 0, NULL, NULL
    );
    if(!fs_event || fs_start_watcher_event(fs_event) < 0) {
        printf("%sERROR%s --> the watcher could not be started\n", On_Red BWhite, Color_Off);
        return -1;
    }

    /*
     *  Out of watches: "a" is created, not watched, and a file in it is
     *  not heard
     */
    watch_enospc_path = dir_a;
    mkdir(dir_a, 02770);
    for(int i = 0; i < 50 && unw_created_unwatched == 0; i++) {
        yev_loop_run_once(yev_loop);
    }
    create_file_in(dir_a, "made_while_unwatched");
    mkdir(dir_sub, 02770);      // nothing of it is heard: "a" is not watched

    /*
     *  Watches again: the next batch ("b") watches "a", hands it as created
     *  with its watch, and a file in it is heard
     */
    watch_enospc_path = NULL;
    mkdir(dir_b, 02770);
    for(int i = 0; i < 50 && unw_created_watched == 0; i++) {
        yev_loop_run_once(yev_loop);
    }
    create_file_in(dir_a, "made_once_watched");
    create_file_in(dir_sub, "made_in_sub_once_watched");
    for(int i = 0; i < 50 && (unw_files_in_a == 0 || unw_files_in_sub == 0); i++) {
        yev_loop_run_once(yev_loop);
    }
    /*
     *  And "a/sub", made while "a" was not watched, is watched with it and
     *  handed as created: a file in it is heard. Up to 7.25.22 only "a"
     *  was watched again, and nothing in "a/sub" was ever heard
     */
    if(unw_created_unwatched != 1 || unw_created_watched != 1 || unw_files_in_a != 1 ||
            unw_sub_created_watched != 1 || unw_files_in_sub != 1 ||
            json_object_size(fs_event->jn_unwatched) != 0) {
        printf("%sERROR%s --> unwatched retry: created unwatched %d (1), then watched %d (1), files heard in it %d (1), its sub created %d (1), files heard in sub %d (1), left unwatched %d (0)\n",
            On_Red BWhite, Color_Off, unw_created_unwatched, unw_created_watched, unw_files_in_a,
            unw_sub_created_watched, unw_files_in_sub,
            (int)json_object_size(fs_event->jn_unwatched));
        result += -1;
    }

    fs_stop_watcher_event(fs_event);
    for(int i = 0; i < 10; i++) {
        yev_loop_run_once(yev_loop);
    }
    result += test_json(NULL);
    rmrdir(root9);
    return result;
}

/***************************************************************************
 *  A subtree made while its top was not watched: watched within the
 *  batch's bound
 ***************************************************************************/
#define SUBTREE_DIRS        200
#define RETRIES_PER_BATCH   64      // UNWATCHED_RETRIES_PER_BATCH of fs_watcher.c

PRIVATE int stb_a_unwatched = 0;
PRIVATE int stb_a_watched = 0;
PRIVATE json_t *stb_handed = NULL;  // "sNNN" -> times handed as created with its watch
PRIVATE int stb_in_batch = 0;       // handed in the batch being walked
PRIVATE int stb_max_in_batch = 0;
PRIVATE int stb_orphans = 0;        // handed before their parent was watched

PRIVATE int fs_callback_subtree(fs_event_t *fs_event)
{
    const char *name = (const char *)fs_event->filename;
    switch(fs_event->fs_type) {
        case FS_SUBDIR_CREATED_TYPE:
            if(strcmp(name, "a") == 0) {
                if(fs_event->subdir_wd < 0) {
                    stb_a_unwatched++;
                } else {
                    stb_a_watched++;
                }
            } else if(name[0] == 's' && fs_event->subdir_wd >= 0) {
                json_int_t n = json_integer_value(json_object_get(stb_handed, name));
                json_object_set_new(stb_handed, name, json_integer(n + 1));
                stb_in_batch++;
                if(fs_event->event_wd < 0) {
                    stb_orphans++;
                }
            }
            break;
        case FS_BATCH_END_TYPE:
            if(stb_in_batch > stb_max_in_batch) {
                stb_max_in_batch = stb_in_batch;
            }
            stb_in_batch = 0;
            break;
        default:
            break;
    }
    return 0;
}

PRIVATE int do_test_unwatched_subtree_bound(void)
{
    int result = 0;
    char root10[PATH_MAX], dir_a[PATH_MAX], dir_b[PATH_MAX];
    build_path(root10, sizeof(root10), getenv("HOME"), "tests_yuneta", "fs_watcher_subtree", NULL);
    build_path(dir_a, sizeof(dir_a), root10, "a", NULL);
    build_path(dir_b, sizeof(dir_b), root10, "b", NULL);
    rmrdir(root10);
    mkrdir(root10, 02770);
    stb_a_unwatched = stb_a_watched = stb_in_batch = stb_max_in_batch = stb_orphans = 0;
    stb_handed = json_object();

    set_expected_results(
        "fs_watcher: a subtree made while its top was not watched, watched within the batch's bound",
        json_pack("[{s:s},{s:s}]",
            "msg", "Cannot watch a directory, out of inotify watches or memory: tried again at each batch (and the next ones that fail, counted)",
            "msg", "Directories watched again: every one that could not be is watched now"
        ),
        NULL, NULL, 1
    );
    fs_event_t *fs_event = fs_create_watcher_event(
        yev_loop, root10, FS_FLAG_RECURSIVE_PATHS|FS_FLAG_BATCH_END, fs_callback_subtree, 0, NULL, NULL
    );
    if(!fs_event || fs_start_watcher_event(fs_event) < 0) {
        printf("%sERROR%s --> the watcher could not be started\n", On_Red BWhite, Color_Off);
        JSON_DECREF(stb_handed)
        return -1;
    }

    /*
     *  Out of watches: "a" is not watched, and its subtree is made unheard
     */
    watch_enospc_path = dir_a;
    mkdir(dir_a, 02770);
    for(int i = 0; i < 50 && stb_a_unwatched == 0; i++) {
        yev_loop_run_once(yev_loop);
    }
    for(int i = 0; i < SUBTREE_DIRS; i++) {
        char name[32], path[PATH_MAX];
        snprintf(name, sizeof(name), "s%03d", i);
        build_path(path, sizeof(path), dir_a, name, NULL);
        mkdir(path, 02770);
    }
    char deep[PATH_MAX];    // two levels more under the first: parent first, at each level
    build_path(deep, sizeof(deep), dir_a, "s000", "sx1", NULL);
    mkdir(deep, 02770);
    build_path(deep, sizeof(deep), dir_a, "s000", "sx1", "sx2", NULL);
    mkdir(deep, 02770);

    /*
     *  One watch more, for "a" only: the batch of "b" watches it, and the
     *  first of its subdirectories that fails ends the tries
     */
    watch_enospc_path = NULL;
    watch_enospc_under = dir_a;
    add_watch_calls = 0;
    mkdir(dir_b, 02770);
    for(int i = 0; i < 50 && stb_a_watched == 0; i++) {
        yev_loop_run_once(yev_loop);
    }
    int calls_out_of_watches = add_watch_calls;     // "b", "a", the first under "a"
    int handed_out_of_watches = (int)json_object_size(stb_handed);

    /*
     *  Watches again: each batch watches its share of the subtree
     */
    watch_enospc_under = NULL;
    for(int i = 0; i < 50 && json_object_size(stb_handed) < SUBTREE_DIRS + 2; i++) {
        char name[32];
        snprintf(name, sizeof(name), "tick%d", i);
        create_file_in(root10, name);
        yev_loop_run_once(yev_loop);
    }
    int twice = 0;
    const char *k; json_t *v;
    json_object_foreach(stb_handed, k, v) {
        if(json_integer_value(v) != 1) {
            twice++;
        }
    }

    if(stb_a_unwatched != 1 || stb_a_watched != 1 ||
            calls_out_of_watches != 3 || handed_out_of_watches != 0 ||
            json_object_size(stb_handed) != SUBTREE_DIRS + 2 || twice != 0 || stb_orphans != 0 ||
            stb_max_in_batch > RETRIES_PER_BATCH ||
            json_object_size(fs_event->jn_unwatched) != 0) {
        printf("%sERROR%s --> unwatched subtree: \"a\" unwatched %d (1), watched %d (1); "
            "out of watches: add_watch calls %d (3), handed %d (0); then handed %d (%d), "
            "more than once %d (0), before their parent %d (0), most in a batch %d (<= %d), "
            "left unwatched %d (0)\n",
            On_Red BWhite, Color_Off, stb_a_unwatched, stb_a_watched,
            calls_out_of_watches, handed_out_of_watches,
            (int)json_object_size(stb_handed), SUBTREE_DIRS + 2, twice, stb_orphans,
            stb_max_in_batch, RETRIES_PER_BATCH,
            (int)json_object_size(fs_event->jn_unwatched));
        result += -1;
    }

    fs_stop_watcher_event(fs_event);
    for(int i = 0; i < 10; i++) {
        yev_loop_run_once(yev_loop);
    }
    result += test_json(NULL);
    JSON_DECREF(stb_handed)
    rmrdir(root10);
    return result;
}

/***************************************************************************
 *  A hidden directory there before the watch is watched, as one made after
 *  it (IN_CREATE) and the ones the pass meets are
 ***************************************************************************/
PRIVATE int hidden_files = 0;

PRIVATE int fs_callback_hidden(fs_event_t *fs_event)
{
    if(fs_event->fs_type == FS_FILE_CREATED_TYPE) {
        const char *dir = (const char *)fs_event->directory;
        size_t n = strlen(dir);
        if(n >= 3 && strcmp(dir + n - 3, "/.h") == 0) {
            hidden_files++;
        }
    }
    return 0;
}

PRIVATE int do_test_hidden_at_start(void)
{
    int result = 0;
    char root5[PATH_MAX], dir_h[PATH_MAX];
    build_path(root5, sizeof(root5), getenv("HOME"), "tests_yuneta", "fs_watcher_hidden", NULL);
    build_path(dir_h, sizeof(dir_h), root5, ".h", NULL);
    rmrdir(root5);
    mkrdir(root5, 02770);
    mkdir(dir_h, 02770);
    hidden_files = 0;

    set_expected_results("fs_watcher: a hidden directory there before the watch", NULL, NULL, NULL, 1);
    fs_event_t *fs_event = fs_create_watcher_event(
        yev_loop, root5, FS_FLAG_RECURSIVE_PATHS, fs_callback_hidden, 0, NULL, NULL
    );
    if(!fs_event || fs_start_watcher_event(fs_event) < 0) {
        printf("%sERROR%s --> the watcher could not be started\n", On_Red BWhite, Color_Off);
        return -1;
    }
    create_file_in(dir_h, "in_hidden");
    for(int i = 0; i < 50 && hidden_files == 0; i++) {
        yev_loop_run_once(yev_loop);
    }
    /*
     *  Up to 7.25.22 the first walk left hidden directories out, while
     *  IN_CREATE and the pass took them: this file was never heard
     */
    if(hidden_files != 1) {
        printf("%sERROR%s --> a file in a hidden directory there before the watch: heard %d times, expected 1\n",
            On_Red BWhite, Color_Off, hidden_files);
        result += -1;
    }
    fs_stop_watcher_event(fs_event);
    for(int i = 0; i < 10; i++) {
        yev_loop_run_once(yev_loop);
    }
    result += test_json(NULL);
    rmrdir(root5);
    return result;
}

/***************************************************************************
 *  A directory renamed during an overflow: the pass watches it again at
 *  its new path (the same wd), and its old path names nothing any more
 ***************************************************************************/
PRIVATE int do_test_renamed_in_overflow(void)
{
    int result = 0;
    char root4[PATH_MAX], dir_m[PATH_MAX], dir_m2[PATH_MAX];
    build_path(root4, sizeof(root4), getenv("HOME"), "tests_yuneta", "fs_watcher_renamed", NULL);
    build_path(dir_m, sizeof(dir_m), root4, "m", NULL);
    build_path(dir_m2, sizeof(dir_m2), root4, "m2", NULL);
    rmrdir(root4);
    mkrdir(root4, 02770);
    mkdir(dir_m, 02770);
    root_overflows = 0;
    root_files = 0;

    set_expected_results("fs_watcher renamed in overflow: watch", NULL, NULL, NULL, 1);
    fs_event_t *fs_event = fs_create_watcher_event(
        yev_loop, root4, FS_FLAG_RECURSIVE_PATHS, fs_callback_root, 0, NULL, NULL
    );
    if(!fs_event || fs_start_watcher_event(fs_event) < 0) {
        printf("%sERROR%s --> the watcher could not be started\n", On_Red BWhite, Color_Off);
        return -1;
    }
    for(int i = 0; i < 5; i++) {
        yev_loop_run_once(yev_loop);
    }
    result += test_json(NULL);
    json_t *jn_wd = json_object_get(fs_event->jn_paths_wd, dir_m);
    int wd_m = jn_wd? (int)json_integer_value(jn_wd) : -1;

    set_expected_results_unordered(
        "fs_watcher renamed in overflow: the old path is forgotten",
        json_pack("[{s:s},{s:s}]",
            "msg", "inotify IN_Q_OVERFLOW: events lost, rescanning the watched tree",
            "msg", "watched tree rescanned after lost inotify events"
        ),
        NULL, NULL, 1
    );
    char churn[PATH_MAX];
    build_path(churn, sizeof(churn), root4, "c", NULL);
    for(int i = 0; i < max_queued_events()/2 + 1024; i++) {
        if(mkdir(churn, 0700) < 0 || rmdir(churn) < 0) {
            printf("%sERROR%s --> cannot churn %s: %s\n", On_Red BWhite, Color_Off, churn, strerror(errno));
            result += -1;
            break;
        }
    }
    if(rename(dir_m, dir_m2) < 0) {
        printf("%sERROR%s --> cannot rename %s: %s\n", On_Red BWhite, Color_Off, dir_m, strerror(errno));
        result += -1;
    }
    uint64_t t_pass = start_msectimer(MAX_WAIT_MS);
    while((root_overflows == 0 || fs_event->rescan_dirs) && !test_msectimer(t_pass)) {
        yev_loop_run_once(yev_loop);
    }
    for(int i = 0; i < 10; i++) {
        yev_loop_run_once(yev_loop);
    }
    json_t *jn_old = json_object_get(fs_event->jn_paths_wd, dir_m);
    json_t *jn_new = json_object_get(fs_event->jn_paths_wd, dir_m2);
    if(root_overflows != 1 || wd_m < 0 || jn_old ||
            !jn_new || (int)json_integer_value(jn_new) != wd_m) {
        printf("%sERROR%s --> renamed in overflow: overflows %d (1), wd of m %d (>= 0), "
            "old path still indexed %s (no), new path indexed to %d (%d)\n",
            On_Red BWhite, Color_Off, root_overflows, wd_m, jn_old? "yes" : "no",
            jn_new? (int)json_integer_value(jn_new) : -1, wd_m);
        result += -1;
    }
    result += test_json(NULL);

    set_expected_results("fs_watcher renamed in overflow: stop", NULL, NULL, NULL, 1);
    fs_stop_watcher_event(fs_event);
    for(int i = 0; i < 10; i++) {
        yev_loop_run_once(yev_loop);
    }
    result += test_json(NULL);
    rmrdir(root4);
    return result;
}

/***************************************************************************
 *  The root deleted and created again during an overflow
 ***************************************************************************/
PRIVATE int do_test_root_reborn(BOOL recursive)
{
    int result = 0;
    const char *label = recursive? "fs_watcher root reborn, recursive" : "fs_watcher root reborn";
    char root3[PATH_MAX];
    build_path(root3, sizeof(root3), getenv("HOME"), "tests_yuneta", "fs_watcher_overflow_root", NULL);
    rmrdir(root3);
    mkrdir(root3, 02770);
    root_overflows = 0;
    root_files = 0;

    char title[128];
    snprintf(title, sizeof(title), "%s: watch", label);
    set_expected_results(title, NULL, NULL, NULL, 1);
    fs_event_t *fs_event = fs_create_watcher_event(
        yev_loop,
        root3,
        recursive? FS_FLAG_RECURSIVE_PATHS : 0,
        fs_callback_root,
        0,
        NULL,
        NULL
    );
    if(!fs_event) {
        return -1;
    }
    if(fs_start_watcher_event(fs_event) < 0) {
        printf("%sERROR%s --> the watcher could not be started\n", On_Red BWhite, Color_Off);
        fs_stop_watcher_event(fs_event);
        return -1;
    }
    for(int i = 0; i < 5; i++) {
        yev_loop_run_once(yev_loop);
    }
    result += test_json(NULL);

    /*
     *  With the loop stopped: the queue filled by one directory created and
     *  removed over and over, then the root removed and made again (its
     *  IN_DELETE_SELF and IN_IGNORED dropped with the rest)
     */
    snprintf(title, sizeof(title), "%s: the new root is watched", label);
    set_expected_results_unordered(
        title,
        json_pack("[{s:s},{s:s}]",
            "msg", "inotify IN_Q_OVERFLOW: events lost, rescanning the watched tree",
            "msg", "watched tree rescanned after lost inotify events"
        ),
        NULL, NULL, 1
    );
    char churn[PATH_MAX];
    build_path(churn, sizeof(churn), root3, "c", NULL);
    for(int i = 0; i < max_queued_events()/2 + 1024; i++) {
        if(mkdir(churn, 0700) < 0 || rmdir(churn) < 0) {
            printf("%sERROR%s --> cannot churn %s: %s\n", On_Red BWhite, Color_Off, churn, strerror(errno));
            result += -1;
            break;
        }
    }
    if(rmdir(root3) < 0 || mkdir(root3, 02770) < 0) {
        printf("%sERROR%s --> delete and create again %s: %s\n",
            On_Red BWhite, Color_Off, root3, strerror(errno));
        result += -1;
    }
    uint64_t t_pass = start_msectimer(MAX_WAIT_MS);
    while((root_overflows == 0 || fs_event->rescan_dirs) && !test_msectimer(t_pass)) {
        yev_loop_run_once(yev_loop);
    }
    if(fs_event->rescan_dirs) {
        printf("%sERROR%s --> the pass after the overflow did not end\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    for(int i = 0; i < 10; i++) {
        yev_loop_run_once(yev_loop);
    }
    if(root_overflows != 1) {
        printf("%sERROR%s --> the overflow told %d times, expected 1: the test did not test\n",
            On_Red BWhite, Color_Off, root_overflows);
        result += -1;
    }

    char path[PATH_MAX];
    build_path(path, sizeof(path), root3, "file.txt", NULL);
    int fd = open(path, O_CREAT|O_WRONLY, 0600);
    if(fd >= 0) {
        close(fd);
    }
    for(int i = 0; i < 50 && root_files == 0; i++) {
        yev_loop_run_once(yev_loop);
    }
    if(root_files != 1) {
        printf("%sERROR%s --> a file in the root deleted and created again in the overflow: heard %d times, expected 1\n",
            On_Red BWhite, Color_Off, root_files);
        result += -1;
    }
    /*
     *  The wd of the old root is gone, and its IN_IGNORED with it: once
     *  the stream is past the point where it would have come, its entry
     *  goes. Up to 7.25.21 it stayed for good.
     */
    if(json_object_size(fs_event->jn_tracked_paths) != 1) {
        printf("%sERROR%s --> the table of watches holds %d entries, expected 1 (the new root)\n",
            On_Red BWhite, Color_Off, (int)json_object_size(fs_event->jn_tracked_paths));
        result += -1;
    }
    result += test_json(NULL);

    snprintf(title, sizeof(title), "%s: stop", label);
    set_expected_results(title, NULL, NULL, NULL, 1);
    fs_stop_watcher_event(fs_event);
    for(int i = 0; i < 10; i++) {
        yev_loop_run_once(yev_loop);
    }
    result += test_json(NULL);

    rmrdir(root3);
    return result;
}

/***************************************************************************
 *  FS_FLAG_DIR_FDS
 ***************************************************************************/
PRIVATE int dirfd_subdir_wd = -1;
PRIVATE int dirfd_created = 0;
PRIVATE int dirfd_deleted = 0;

PRIVATE int fs_callback_dirfd(fs_event_t *fs_event)
{
    if(fs_event->fs_type == FS_SUBDIR_CREATED_TYPE) {
        dirfd_created++;
        dirfd_subdir_wd = fs_event->subdir_wd;
    } else if(fs_event->fs_type == FS_SUBDIR_DELETED_TYPE) {
        dirfd_deleted++;
    }
    return 0;
}

PRIVATE int do_test_dir_fds(void)
{
    int result = 0;
    char root4[PATH_MAX], sub[PATH_MAX];
    build_path(root4, sizeof(root4), getenv("HOME"), "tests_yuneta", "fs_watcher_dir_fds", NULL);
    build_path(sub, sizeof(sub), root4, "k", NULL);
    rmrdir(root4);
    mkrdir(root4, 02770);

    int fds_before = count_open_fds();

    set_expected_results("fs_watcher dir fds", NULL, NULL, NULL, 1);
    fs_event_t *fs_event = fs_create_watcher_event(
        yev_loop, root4, FS_FLAG_RECURSIVE_PATHS|FS_FLAG_DIR_FDS, fs_callback_dirfd, 0, NULL, NULL
    );
    if(!fs_event || fs_start_watcher_event(fs_event) < 0) {
        printf("%sERROR%s --> dir fds: the watcher could not be started\n", On_Red BWhite, Color_Off);
        return -1;
    }
    for(int i = 0; i < 5; i++) {
        yev_loop_run_once(yev_loop);
    }

    errno = 0;
    int root_wd = -1;
    const char *s_wd; json_t *jn_path;
    json_object_foreach(fs_event->jn_tracked_paths, s_wd, jn_path) {
        root_wd = atoi(s_wd);
    }
    if(fs_watcher_dir_fd(fs_event, root_wd) != -1 || errno != ENOTSUP) {
        printf("%sERROR%s --> dir fds: the root must have no descriptor (ENOTSUP)\n", On_Red BWhite, Color_Off);
        result += -1;
    }

    mkdir(sub, 0700);
    for(int i = 0; i < 20 && dirfd_created == 0; i++) {
        yev_loop_run_once(yev_loop);
    }
    int old_wd = dirfd_subdir_wd;
    int old_fd = fs_watcher_dir_fd(fs_event, old_wd);
    struct stat st_old, st_sub;
    if(old_wd < 0 || old_fd < 0 || fstat(old_fd, &st_old) < 0 || stat(sub, &st_sub) < 0 ||
            st_old.st_ino != st_sub.st_ino) {
        printf("%sERROR%s --> dir fds: the subdirectory has no descriptor of its own inode (wd %d, fd %d)\n",
            On_Red BWhite, Color_Off, old_wd, old_fd);
        result += -1;
    }

    /*
     *  Removed and made again before anything is read
     */
    rmdir(sub);
    mkdir(sub, 0700);
    int held = old_fd >= 0? openat(old_fd, "x", O_CREAT|O_WRONLY|O_CLOEXEC, 0600) : -1;
    if(held >= 0) {
        close(held);
        printf("%sERROR%s --> dir fds: a file was made through the descriptor of a directory gone\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    dirfd_created = 0;
    for(int i = 0; i < 30 && dirfd_created == 0; i++) {
        yev_loop_run_once(yev_loop);
    }
    for(int i = 0; i < 10; i++) {
        yev_loop_run_once(yev_loop);
    }
    errno = 0;
    if(fs_watcher_dir_fd(fs_event, old_wd) != -1 || errno != ENOENT) {
        printf("%sERROR%s --> dir fds: the watch of the directory gone must answer ENOENT\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    int new_fd = fs_watcher_dir_fd(fs_event, dirfd_subdir_wd);
    struct stat st_new;
    if(dirfd_deleted != 1 || dirfd_subdir_wd == old_wd || new_fd < 0 ||
            fstat(new_fd, &st_new) < 0 || stat(sub, &st_sub) < 0 || st_new.st_ino != st_sub.st_ino) {
        printf("%sERROR%s --> dir fds: the directory made again is not watched with a descriptor of its own (deleted %d, wd %d -> %d)\n",
            On_Red BWhite, Color_Off, dirfd_deleted, old_wd, dirfd_subdir_wd);
        result += -1;
    }
    if(json_object_size(fs_event->jn_tracked_paths) != 2 ||
            json_object_size(fs_event->jn_tracked_fds) != 1) {
        printf("%sERROR%s --> dir fds: the table holds %d watches and %d descriptors, expected 2 and 1\n",
            On_Red BWhite, Color_Off, (int)json_object_size(fs_event->jn_tracked_paths),
            (int)json_object_size(fs_event->jn_tracked_fds));
        result += -1;
    }
    result += test_json(NULL);

    set_expected_results("fs_watcher dir fds: stop", NULL, NULL, NULL, 1);
    fs_stop_watcher_event(fs_event);
    for(int i = 0; i < 10; i++) {
        yev_loop_run_once(yev_loop);
    }
    result += test_json(NULL);

    int fds_after = count_open_fds();
    if(fds_before < 0 || fds_after != fds_before) {
        printf("%sERROR%s --> dir fds: %d descriptors open after the stop, %d before the watcher\n",
            On_Red BWhite, Color_Off, fds_after, fds_before);
        result += -1;
    }
    rmrdir(root4);
    return result;
}

/***************************************************************************
 *  The limit of open files of the test, set and checked: a setrlimit() that
 *  fails is said with its cause, and fails the test. Up to 7.33.0 none was
 *  checked, and a refusal (EPERM with a hard limit above fs.nr_open) showed
 *  as the failure of the checks that followed.
 ***************************************************************************/
PRIVATE int set_open_files_limit(const char *what, const struct rlimit *rl)
{
    if(setrlimit(RLIMIT_NOFILE, rl) < 0) {
        printf("%sERROR%s --> %s: setrlimit(RLIMIT_NOFILE, soft %llu, hard %llu) failed: %s\n",
            On_Red BWhite, Color_Off, what,
            (unsigned long long)rl->rlim_cur, (unsigned long long)rl->rlim_max, strerror(errno));
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  FS_FLAG_DIR_FDS and the open-files limit
 ***************************************************************************/
PRIVATE int fs_callback_count(fs_event_t *fs_event)
{
    if(fs_event->fs_type == FS_SUBDIR_CREATED_TYPE) {
        dirfd_created++;
    }
    return 0;
}

PRIVATE int do_test_dir_fds_limit(void)
{
    int result = 0;
    char root5[PATH_MAX];
    build_path(root5, sizeof(root5), getenv("HOME"), "tests_yuneta", "fs_watcher_dir_fds_limit", NULL);
    rmrdir(root5);
    mkrdir(root5, 02770);

    struct rlimit rl_saved;
    if(getrlimit(RLIMIT_NOFILE, &rl_saved) < 0) {
        printf("%sERROR%s --> dir fds limit: getrlimit(RLIMIT_NOFILE) failed: %s\n",
            On_Red BWhite, Color_Off, strerror(errno));
        rmrdir(root5);
        return -1;
    }
    int base = count_open_fds();
    if(base < 0 || base + 72 > 128 || rl_saved.rlim_max < 128) {
        printf("     SKIPPED: dir fds limit, %d descriptors open, hard limit %lu\n",
            base, (unsigned long)rl_saved.rlim_max);
        rmrdir(root5);
        return 0;
    }

    set_expected_results("fs_watcher dir fds limit",
        json_pack("[{s:s},{s:s},{s:s}]",
            "msg", "Directories watched through descriptors: half of the open-files limit",
            "msg", "Cannot open a directory to watch it through its descriptor: watched by its path (and the next ones that fail, counted)",
            "msg", "Directories watched through their descriptor again"
        ),
        NULL, NULL, 1
    );
    fs_event_t *fs_event = fs_create_watcher_event(
        yev_loop, root5, FS_FLAG_RECURSIVE_PATHS|FS_FLAG_DIR_FDS, fs_callback_count, 0, NULL, NULL
    );
    if(!fs_event || fs_start_watcher_event(fs_event) < 0) {
        printf("%sERROR%s --> dir fds limit: the watcher could not be started\n", On_Red BWhite, Color_Off);
        return -1;
    }

    /*
     *  A soft limit of 128: 64 directories reach half of it
     */
    struct rlimit rl = rl_saved;
    rl.rlim_cur = 128;
    result += set_open_files_limit("dir fds limit", &rl);
    char sub[PATH_MAX];
    char name[32];
    dirfd_created = 0;
    for(int i = 0; i < 64; i++) {
        snprintf(name, sizeof(name), "k%02d", i);
        build_path(sub, sizeof(sub), root5, name, NULL);
        mkdir(sub, 0700);
    }
    for(int i = 0; i < 100 && dirfd_created < 64; i++) {
        yev_loop_run_once(yev_loop);
    }
    if(!fs_event->dir_fds_warned) {
        printf("%sERROR%s --> dir fds limit: half of the limit not said (%d dirs, %d fds)\n",
            On_Red BWhite, Color_Off, dirfd_created, (int)json_object_size(fs_event->jn_tracked_fds));
        result += -1;
    }

    /*
     *  Out of descriptors: three directories, one error, three by path
     */
    rl.rlim_cur = (rlim_t)(count_open_fds() - 1);  // its own count held one more
    result += set_open_files_limit("dir fds limit", &rl);
    dirfd_created = 0;
    for(int i = 0; i < 3; i++) {
        snprintf(name, sizeof(name), "e%02d", i);
        build_path(sub, sizeof(sub), root5, name, NULL);
        mkdir(sub, 0700);
    }
    for(int i = 0; i < 50 && dirfd_created < 3; i++) {
        yev_loop_run_once(yev_loop);
    }
    if(fs_event->dir_fds_by_path != 3) {
        printf("%sERROR%s --> dir fds limit: %ld directories by path, expected 3\n",
            On_Red BWhite, Color_Off, (long)fs_event->dir_fds_by_path);
        result += -1;
    }

    /*
     *  Room again: one opens, and the count is said
     */
    result += set_open_files_limit("dir fds limit", &rl_saved);
    dirfd_created = 0;
    build_path(sub, sizeof(sub), root5, "again", NULL);
    mkdir(sub, 0700);
    for(int i = 0; i < 50 && dirfd_created < 1; i++) {
        yev_loop_run_once(yev_loop);
    }
    if(fs_event->dir_fds_by_path != 0) {
        printf("%sERROR%s --> dir fds limit: the count was not said when a descriptor opened again\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    result += test_json(NULL);

    set_expected_results("fs_watcher dir fds limit: stop", NULL, NULL, NULL, 1);
    fs_stop_watcher_event(fs_event);
    for(int i = 0; i < 10; i++) {
        yev_loop_run_once(yev_loop);
    }
    result += test_json(NULL);
    result += set_open_files_limit("dir fds limit", &rl_saved);
    rmrdir(root5);
    return result;
}

/***************************************************************************
 *  The half of the limit counts the descriptors of every watcher
 ***************************************************************************/
PRIVATE int do_test_dir_fds_limit_process(void)
{
    int result = 0;
    char root6[PATH_MAX];
    build_path(root6, sizeof(root6), getenv("HOME"), "tests_yuneta", "fs_watcher_dir_fds_process", NULL);
    rmrdir(root6);
    mkrdir(root6, 02770);

    struct rlimit rl_saved;
    if(getrlimit(RLIMIT_NOFILE, &rl_saved) < 0) {
        printf("%sERROR%s --> dir fds of the process: getrlimit(RLIMIT_NOFILE) failed: %s\n",
            On_Red BWhite, Color_Off, strerror(errno));
        rmrdir(root6);
        return -1;
    }
    int base = count_open_fds();
    if(base < 0 || base + 2 + 80 > 128 || rl_saved.rlim_max < 128) {
        printf("     SKIPPED: dir fds of the process, %d descriptors open, hard limit %lu\n",
            base, (unsigned long)rl_saved.rlim_max);
        rmrdir(root6);
        return 0;
    }

    set_expected_results("fs_watcher dir fds of the process",
        json_pack("[{s:s}]",
            "msg", "Directories watched through descriptors: half of the open-files limit"
        ),
        NULL, NULL, 1
    );

    struct rlimit rl = rl_saved;
    rl.rlim_cur = 128;
    result += set_open_files_limit("dir fds of the process", &rl);

    fs_event_t *fs_events[2] = {0};
    char sub[PATH_MAX];
    char name[32];
    for(int w = 0; w < 2; w++) {
        char wroot[PATH_MAX];
        snprintf(name, sizeof(name), "w%d", w);
        build_path(wroot, sizeof(wroot), root6, name, NULL);
        mkrdir(wroot, 02770);
        fs_events[w] = fs_create_watcher_event(
            yev_loop, wroot, FS_FLAG_RECURSIVE_PATHS|FS_FLAG_DIR_FDS, fs_callback_count, 0, NULL, NULL
        );
        if(!fs_events[w] || fs_start_watcher_event(fs_events[w]) < 0) {
            printf("%sERROR%s --> dir fds of the process: the watcher could not be started\n",
                On_Red BWhite, Color_Off);
            set_open_files_limit("dir fds of the process", &rl_saved);
            return -1;
        }
        dirfd_created = 0;
        for(int i = 0; i < 40; i++) {
            snprintf(name, sizeof(name), "k%02d", i);
            build_path(sub, sizeof(sub), wroot, name, NULL);
            mkdir(sub, 0700);
        }
        for(int i = 0; i < 100 && dirfd_created < 40; i++) {
            yev_loop_run_once(yev_loop);
        }
    }
    if(fs_events[0]->dir_fds_warned || !fs_events[1]->dir_fds_warned) {
        printf("%sERROR%s --> dir fds of the process: the half not said by the second watcher (%d, %d)\n",
            On_Red BWhite, Color_Off, fs_events[0]->dir_fds_warned, fs_events[1]->dir_fds_warned);
        result += -1;
    }
    result += test_json(NULL);

    set_expected_results("fs_watcher dir fds of the process: stop", NULL, NULL, NULL, 1);
    for(int w = 0; w < 2; w++) {
        fs_stop_watcher_event(fs_events[w]);
    }
    for(int i = 0; i < 10; i++) {
        yev_loop_run_once(yev_loop);
    }
    result += test_json(NULL);
    result += set_open_files_limit("dir fds of the process", &rl_saved);
    rmrdir(root6);
    return result;
}

/***************************************************************************
 *  The watcher's own time per directory in the pass just made: from the
 *  first directory told to the last, less the owner's time. (The time the
 *  test waits after the pass, to be sure it ended, is not the watcher's.)
 ***************************************************************************/
PRIVATE uint64_t own_us_per_dir(void)
{
    if(rescan_dirs < 2 || rescan_last_t <= rescan_first_t) {
        return 0;
    }
    uint64_t span = rescan_last_t - rescan_first_t;
    return span > owner_us? (span - owner_us) / (uint64_t)(rescan_dirs - 1) : 0;
}

/***************************************************************************
 *  The same pass over a SMALL tree (SMALL_DIRS directories), its overflow
 *  made by one directory created and removed again and again: the
 *  watcher's own time per directory there, to hold the big pass against.
 *  0 when it could not be measured (said).
 ***************************************************************************/
PRIVATE uint64_t small_pass_own_us(void)
{
    char big_root[PATH_MAX];
    snprintf(big_root, sizeof(big_root), "%s", root);
    build_path(root, sizeof(root), getenv("HOME"), "tests_yuneta", "fs_watcher_overflow_small", NULL);
    rmrdir(root);
    mkrdir(root, 02770);
    for(int i = 1; i <= SMALL_DIRS; i++) {
        char name[32], path[PATH_MAX];
        snprintf(name, sizeof(name), "s%06d", i);
        build_path(path, sizeof(path), root, name, NULL);
        mkdir(path, 02770);
    }

    uint64_t own = 0;
    fs_event_t *fs_event = fs_create_watcher_event(
        yev_loop, root, FS_FLAG_RECURSIVE_PATHS, fs_callback, 0, NULL, NULL
    );
    if(!fs_event || fs_start_watcher_event(fs_event) < 0) {
        printf("%sERROR%s --> the small tree could not be watched\n", On_Red BWhite, Color_Off);
        if(fs_event) {
            fs_stop_watcher_event(fs_event);
        }
        snprintf(root, sizeof(root), "%s", big_root);
        return 0;
    }
    for(int i = 0; i < 5; i++) {
        yev_loop_run_once(yev_loop);
    }
    overflows = 0;
    rescan_dirs = 0;
    owner_us = 0;
    char churn[PATH_MAX];
    build_path(churn, sizeof(churn), root, "churn", NULL);
    int events = max_queued_events() + EXTRA_DIRS;
    for(int i = 0; i < events / 2 + 1; i++) {   // an IN_CREATE and an IN_DELETE each
        mkdir(churn, 02770);
        rmdir(churn);
    }
    uint64_t t0 = time_in_milliseconds_monotonic();
    int quiet = 0;
    int last = -1;
    while(quiet < 50 && time_in_milliseconds_monotonic() - t0 < 60*1000) {
        yev_loop_run_once(yev_loop);
        if(rescan_dirs == last && !fs_event->rescan_dirs) {
            quiet++;
        } else {
            quiet = 0;
        }
        last = rescan_dirs;
    }
    if(overflows < 1 || rescan_dirs < SMALL_DIRS) {
        printf("%sERROR%s --> the small tree: %d overflow(s), %d rescanned of %d: not measured\n",
            On_Red BWhite, Color_Off, overflows, rescan_dirs, SMALL_DIRS + 1);
    } else {
        own = own_us_per_dir();
    }
    fs_stop_watcher_event(fs_event);
    for(int i = 0; i < 10; i++) {
        yev_loop_run_once(yev_loop);
    }
    rmrdir(root);
    snprintf(root, sizeof(root), "%s", big_root);
    JSON_DECREF(told)
    told = json_object();
    overflows = 0;
    rescan_dirs = 0;
    owner_us = 0;
    return own;
}

/***************************************************************************
 *  do_test
 ***************************************************************************/
PRIVATE int do_test(void)
{
    int result = 0;
    build_path(root, sizeof(root), getenv("HOME"), "tests_yuneta", "fs_watcher_overflow", NULL);
    rmrdir(root);
    mkrdir(root, 02770);

    n_dirs = max_queued_events() + EXTRA_DIRS;
    told = json_object();

    set_expected_results_unordered(
        "fs_watcher overflow: the same pass on a small tree, to measure against",
        json_pack("[{s:s},{s:s}]",
            "msg", "inotify IN_Q_OVERFLOW: events lost, rescanning the watched tree",
            "msg", "watched tree rescanned after lost inotify events"
        ),
        NULL, NULL, 1
    );
    uint64_t small_us = small_pass_own_us();
    result += test_json(NULL);

    set_expected_results("fs_watcher overflow: watch", NULL, NULL, NULL, 1);
    fs_event_t *fs_event = fs_create_watcher_event(
        yev_loop,
        root,
        FS_FLAG_RECURSIVE_PATHS,
        fs_callback,
        0,
        NULL,
        NULL
    );
    if(!fs_event) {
        return -1;
    }
    if(fs_start_watcher_event(fs_event) < 0) {
        printf("%sERROR%s --> the watcher could not be started\n", On_Red BWhite, Color_Off);
        fs_stop_watcher_event(fs_event);
        return -1;
    }
    for(int i = 0; i < 5; i++) {
        yev_loop_run_once(yev_loop);
    }
    char reborn[PATH_MAX];
    build_path(reborn, sizeof(reborn), root, REBORN_DIR, NULL);
    if(mkdir(reborn, 02770) < 0) {
        printf("%sERROR%s --> mkdir %s: %s\n", On_Red BWhite, Color_Off, reborn, strerror(errno));
        result += -1;
    }
    for(int i = 0; i < 5; i++) {
        yev_loop_run_once(yev_loop);    // its IN_CREATE: watched
    }
    if(json_integer_value(json_object_get(told, REBORN_DIR)) != 1) {
        printf("%sERROR%s --> %s not heard before the flood\n", On_Red BWhite, Color_Off, REBORN_DIR);
        result += -1;
    }
    result += test_json(NULL);

    /*
     *  The flood, with the loop stopped: one IN_CREATE per directory, more
     *  than the queue holds
     */
    set_expected_results_unordered(
        "fs_watcher overflow: the pass tells every directory, the loop stays awake",
        json_pack("[{s:s},{s:s}]",
            "msg", "inotify IN_Q_OVERFLOW: events lost, rescanning the watched tree",
            "msg", "watched tree rescanned after lost inotify events"
        ),
        NULL, NULL, 1
    );
    for(int i = 1; i <= n_dirs; i++) {
        char name[32], path[PATH_MAX];
        snprintf(name, sizeof(name), "d%06d", i);
        build_path(path, sizeof(path), root, name, NULL);
        if(mkdir(path, 02770) < 0) {
            printf("%sERROR%s --> mkdir %s: %s\n", On_Red BWhite, Color_Off, path, strerror(errno));
            result += -1;
            break;
        }
    }
    if(rmdir(reborn) < 0 || mkdir(reborn, 02770) < 0) {
        printf("%sERROR%s --> delete and create again %s: %s\n",
            On_Red BWhite, Color_Off, reborn, strerror(errno));
        result += -1;
    }

    yev_event_h yev_probe = yev_create_timer_event(yev_loop, probe_callback, 0);
    probe_last = time_in_milliseconds_monotonic();  // a loop deaf from the start counts
    yev_start_timer_event(yev_probe, PROBE_MS, TRUE);

    uint64_t t0 = time_in_milliseconds_monotonic();
    int quiet = 0;
    int last = -1;
    while(quiet < 50) {  // by time: a slice per turn
        if(time_in_milliseconds_monotonic() - t0 >= 5*60*1000) {
            printf("%sERROR%s --> the pass did not end in 5 minutes (~30 s here)\n", On_Red BWhite, Color_Off);
            result += -1;
            break;
        }
        yev_loop_run_once(yev_loop);
        int n = tells + rescan_dirs;   // count_told() walks every name: O(N) a turn, it was billed to the watcher
        if(n == last && !fs_event->rescan_dirs) {
            quiet++;
        } else {
            quiet = 0;
        }
        last = n;
    }
    uint64_t t1 = time_in_milliseconds_monotonic();
    yev_stop_event(yev_probe);
    for(int i = 0; i < 5; i++) {
        yev_loop_run_once(yev_loop);
    }
    yev_destroy_event(yev_probe);

    int n_told = count_told();
    uint64_t big_us = own_us_per_dir();
    printf("     %d directories: %d told, %d overflow(s), %d rescanned, %lu ms (%lu in the owner), %lu us per directory in the watcher (%lu on a tree of %d), the loop deaf at most %lu ms\n",
        n_dirs, n_told, overflows, rescan_dirs, (unsigned long)(t1 - t0),
        (unsigned long)(owner_us/1000), (unsigned long)big_us,
        (unsigned long)small_us, SMALL_DIRS,
        (unsigned long)probe_max_gap);
    if(overflows < 1) {
        printf("%sERROR%s --> no overflow: the test did not test\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    if(n_told != n_dirs + 1) {
        printf("%sERROR%s --> %d of %d directories told to the owner\n",
            On_Red BWhite, Color_Off, n_told, n_dirs + 1);
        result += -1;
    }
    if(small_us == 0 || big_us > small_us * MAX_OWN_GROWTH + MAX_OWN_SLACK_US) {
        /*
         *  7.25.10 indexed the watched paths once per SLICE: the cost per
         *  directory grew with the tree (here 437 us at 69632 against 31 at
         *  4096; 20 against 14 with the index once per pass). Held against
         *  the same watcher on a small tree of the same machine, not against
         *  a number of microseconds: a slower machine (artgins' Xeon D-1521)
         *  failed a fixed 200 us with the code right (224 -- most of it the
         *  test's own count of the names told, O(N) a turn, now a counter).
         *  Six times, not two: the cost per directory is constant, its
         *  tables are not. On artgins (6 MiB of L3, schedutil, a loaded
         *  server) the 4096 directories stay in the cache and the 69632 do
         *  not, and the owner's usleep() hands the CPU away between two of
         *  them: 31-43 us against 60-124, the same in the watcher's own
         *  figure (ms_watcher of its INFO), so not the loop. Twice failed
         *  one run in three there; the index per slice was 14 times
         */
        printf("%sERROR%s --> the watcher's cost per directory grows with the tree: %lu us on %d directories, %lu on %d (at most %d times + %d us)\n",
            On_Red BWhite, Color_Off, (unsigned long)small_us, SMALL_DIRS,
            (unsigned long)big_us, n_dirs, MAX_OWN_GROWTH, MAX_OWN_SLACK_US);
        result += -1;
    }
    if(probe_max_gap > MAX_DEAF_MS) {
        printf("%sERROR%s --> the loop was deaf for %lu ms (at most %d)\n",
            On_Red BWhite, Color_Off, (unsigned long)probe_max_gap, MAX_DEAF_MS);
        result += -1;
    }
    result += test_json(NULL);

    /*
     *  The last directory was born while its IN_CREATE was being dropped:
     *  after the pass it is watched, and a file created in it is heard.
     *  So is one in the directory deleted and created again.
     */
    set_expected_results("fs_watcher overflow: a directory born in the overflow is watched", NULL, NULL, NULL, 1);
    char path[PATH_MAX], name[32];
    snprintf(name, sizeof(name), "d%06d", n_dirs);
    build_path(path, sizeof(path), root, name, "file.txt", NULL);
    files_created = 0;
    int fd = open(path, O_CREAT|O_WRONLY, 0600);
    if(fd >= 0) {
        close(fd);
    }
    for(int i = 0; i < 50 && files_created == 0; i++) {
        yev_loop_run_once(yev_loop);
    }
    if(files_created != 1) {
        printf("%sERROR%s --> a file in a directory born in the overflow: heard %d times, expected 1\n",
            On_Red BWhite, Color_Off, files_created);
        result += -1;
    }
    result += test_json(NULL);

    set_expected_results("fs_watcher overflow: a directory reborn in the overflow is watched", NULL, NULL, NULL, 1);
    build_path(path, sizeof(path), reborn, "file.txt", NULL);
    files_created = 0;
    fd = open(path, O_CREAT|O_WRONLY, 0600);
    if(fd >= 0) {
        close(fd);
    }
    for(int i = 0; i < 50 && files_created == 0; i++) {
        yev_loop_run_once(yev_loop);
    }
    if(files_created != 1) {
        printf("%sERROR%s --> a file in a directory deleted and created again in the overflow: heard %d times, expected 1\n",
            On_Red BWhite, Color_Off, files_created);
        result += -1;
    }
    result += test_json(NULL);

    set_expected_results("fs_watcher overflow: stop", NULL, NULL, NULL, 1);
    fs_stop_watcher_event(fs_event);
    for(int i = 0; i < 10; i++) {
        yev_loop_run_once(yev_loop);
    }
    result += test_json(NULL);

    JSON_DECREF(told)
    rmrdir(root);
    return result;
}

/***************************************************************************
 *              Main
 ***************************************************************************/
int main(int argc, char *argv[])
{
    gbmem_setup(
        0,                          // mem_max_block, the default
        (size_t)512*1024*1024       // mem_max_system_memory: ~70000 watched paths
    );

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

    int result = 0;

    /*
     *  The test lowers its soft limit of open files, and with a hard limit
     *  above fs.nr_open Linux refuses that (EPERM): a shell of the console
     *  of an agent started with LimitNOFILE=infinity has such a limit. It
     *  comes down to fs.nr_open first, as a yuno does at its start.
     */
    if(cap_open_files_limit_to_nr_open(0, NULL, NULL) < 0) {
        result += -1;   // Error already logged
    }

    yev_loop_create(0, 2024, 10, NULL, &yev_loop);

    result += do_test_stop_on_overflow();
    result += do_test_queued_events_end();
    result += do_test_padded_end();
    result += do_test_padded_end_not_short();
    result += do_test_fionread_broken();
    result += do_test_unwatched_retry();
    result += do_test_unwatched_subtree_bound();
    result += do_test_renamed_in_overflow();
    result += do_test_hidden_at_start();
    result += do_test_root_unwatchable();
    result += do_test_dir_fds();
    result += do_test_dir_fds_limit();
    result += do_test_dir_fds_limit_process();
    result += do_test_root_reborn(FALSE);
    result += do_test_root_reborn(TRUE);
    result += do_test();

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
    }
    return test_exit_code(result);
}
