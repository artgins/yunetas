/****************************************************************************
 *          tr2_sync.c
 *
 *          The files of a store to write to the disk. See tr2_sync.h.
 *
 *          Why not one syncfs(): it blocks the yuno, and it writes what
 *          every process of the machine has in that disk. With another
 *          process that wrote, it took 352 ms.
 *
 *          A path that is not there any more when its turn comes has
 *          nothing to write: whoever took it away touched its directory,
 *          and whoever renamed a directory said it (tr2_sync_renamed()).
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>
#include <limits.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <linux/magic.h>

#include <gobj.h>
#include <helpers.h>

#include "tr2_sync.h"

/***************************************************************
 *              Constants
 ***************************************************************/
#ifndef XFS_SUPER_MAGIC
#define XFS_SUPER_MAGIC 0x58465342      // not in the <linux/magic.h> of every distro
#endif

/***************************************************************
 *              Structures
 ***************************************************************/
typedef struct {
    tr2_sync_t *sync;
    yev_event_h yev_event;
    int fd;                 // -1: the slot is free
    size_t idx;             // of its path in `paths`
} sync_slot_t;

struct tr2_sync_s {
    hgobj gobj;
    json_t *tranger;        // not owned
    yev_loop_h yev_loop;
    json_t *touched;        // {path: true}, what the next run writes

    /*
     *  The run
     */
    json_t *paths;          // list of its paths, NULL: no run
    size_t next;            // the first path that no slot took
    int in_flight;          // slots with their fsync in the kernel
    int failed;             // paths that may not be on the disk
    BOOL canceled;          // the loop ends: no more fsync
    uint64_t gen;
    tranger2_sync_callback_t callback;
    void *user_data;
    sync_slot_t slots[TR2_SYNC_SLOTS];
};

/***************************************************************
 *              Prototypes
 ***************************************************************/
PRIVATE int yev_callback(yev_event_h yev_event);

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC tr2_sync_t *tr2_sync_new(hgobj gobj, json_t *tranger, yev_loop_h yev_loop)
{
    tr2_sync_t *sync = GBMEM_MALLOC(sizeof(tr2_sync_t));
    json_t *touched = json_object();
    if(!sync || !touched) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MEMORY,
            "msg",          "%s", "No memory to remember the files to sync",
            NULL
        );
        GBMEM_FREE(sync)
        JSON_DECREF(touched)
        return NULL;
    }
    sync->gobj = gobj;
    sync->tranger = tranger;
    sync->yev_loop = yev_loop;
    sync->touched = touched;
    for(int i = 0; i < TR2_SYNC_SLOTS; i++) {
        sync->slots[i].sync = sync;
        sync->slots[i].fd = -1;
    }
    return sync;
}

/***************************************************************************
 *  Forget the run on. An fsync that the kernel has goes on to its end, and
 *  the loop frees its event then: the file can be closed, the kernel holds
 *  it.
 ***************************************************************************/
PRIVATE void drop_run(tr2_sync_t *sync)
{
    for(int i = 0; i < TR2_SYNC_SLOTS; i++) {
        sync_slot_t *slot = &sync->slots[i];
        if(slot->yev_event) {
            if(yev_event_is_running(slot->yev_event)) {
                yev_stop_event(slot->yev_event);
            }
            yev_destroy_event(slot->yev_event);
            slot->yev_event = NULL;
        }
        if(slot->fd >= 0) {
            close(slot->fd);
            slot->fd = -1;
        }
    }
    JSON_DECREF(sync->paths)
    sync->in_flight = 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC void tr2_sync_free(tr2_sync_t *sync)
{
    if(!sync) {
        return;
    }
    drop_run(sync);
    JSON_DECREF(sync->touched)
    GBMEM_FREE(sync)
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC void tr2_sync_touch(tr2_sync_t *sync, const char *path)
{
    if(json_object_set_new(sync->touched, path, json_true()) < 0) {
        gobj_log_error(sync->gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_JSON,
            "msg",          "%s", "Cannot remember a file to sync: it is not synced until it is touched again",
            "path",         "%s", path,
            NULL
        );
    }
}

/***************************************************************************
 *  The path under `to`, or NULL when `path` is not under `from`
 ***************************************************************************/
PRIVATE const char *moved_path(
    char *bf,
    size_t bfsize,
    const char *path,
    const char *from,
    const char *to
)
{
    size_t len = strlen(from);
    if(strncmp(path, from, len) != 0 || (path[len] != '/' && path[len] != 0)) {
        return NULL;
    }
    return build_path(bf, bfsize, to, path + len, NULL);    // Error already logged
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC void tr2_sync_renamed(tr2_sync_t *sync, const char *from, const char *to)
{
    char moved[PATH_MAX];

    json_t *touched = json_object();
    const char *path; json_t *jn_value;
    json_object_foreach(sync->touched, path, jn_value) {
        const char *new_path = moved_path(moved, sizeof(moved), path, from, to);
        json_object_set(touched, new_path? new_path : path, jn_value);
    }
    JSON_DECREF(sync->touched)
    sync->touched = touched;

    size_t idx; json_t *jn_path;
    json_array_foreach(sync->paths, idx, jn_path) {
        const char *new_path = moved_path(
            moved, sizeof(moved), json_string_value(jn_path), from, to
        );
        if(new_path) {
            json_array_set_new(sync->paths, idx, json_string(new_path));
        }
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC void tr2_sync_all_done(tr2_sync_t *sync)
{
    drop_run(sync);
    json_object_clear(sync->touched);
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC BOOL tr2_sync_is_pending(tr2_sync_t *sync)
{
    return (sync->paths || json_object_size(sync->touched) > 0)? TRUE : FALSE;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC BOOL tr2_sync_is_running(tr2_sync_t *sync)
{
    return sync->paths? TRUE : FALSE;
}

/***************************************************************************
 *  A path of the run may not be on the disk: the next run tries it again.
 *  The first one of a run is logged; the end of the run says how many.
 ***************************************************************************/
PRIVATE void path_failed(tr2_sync_t *sync, size_t idx, const char *what, int err)
{
    const char *path = json_string_value(json_array_get(sync->paths, idx));
    tr2_sync_touch(sync, path);
    sync->failed++;
    if(sync->failed == 1 && !sync->canceled) {
        gobj_log_error(sync->gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot sync a file of the store to its disk",
            "cause",        "%s", what,
            "path",         "%s", path,
            "errno",        "%d", err,
            "serrno",       "%s", strerror(err),
            NULL
        );
    }
}

/***************************************************************************
 *  Give a free slot the next path of the run
 ***************************************************************************/
PRIVATE void next_path(tr2_sync_t *sync, sync_slot_t *slot)
{
    size_t size = json_array_size(sync->paths);
    while(sync->next < size) {
        size_t idx = sync->next++;
        if(sync->canceled) {
            path_failed(sync, idx, "canceled", ECANCELED);
            continue;
        }

        const char *path = json_string_value(json_array_get(sync->paths, idx));
        int fd = open(path, O_RDONLY|O_CLOEXEC);
        if(fd < 0) {
            if(errno != ENOENT) {
                path_failed(sync, idx, "open() FAILED", errno);
            }
            continue;   // not there: see the header of this file
        }
        struct stat st;
        if(fstat(fd, &st) < 0) {
            path_failed(sync, idx, "fstat() FAILED", errno);
            close(fd);
            continue;
        }

        if(!slot->yev_event) {
            slot->yev_event = yev_create_fsync_event(sync->yev_loop, yev_callback, sync->gobj, fd);
            if(!slot->yev_event) {
                path_failed(sync, idx, "no memory", ENOMEM);
                close(fd);
                continue;
            }
            yev_set_user_data(slot->yev_event, slot);
        }
        /*
         *  A directory needs the whole fsync(): what a fdatasync() leaves
         *  out is what an inode has besides its data, and in a file that is
         *  its times
         */
        yev_set_fd(slot->yev_event, fd);
        yev_set_flag(slot->yev_event, YEV_FLAG_DATASYNC, S_ISDIR(st.st_mode)? FALSE : TRUE);
        if(yev_start_event(slot->yev_event) < 0) {
            path_failed(sync, idx, "the fsync cannot be submitted", ENOMEM);
            close(fd);
            continue;
        }
        slot->fd = fd;
        slot->idx = idx;
        sync->in_flight++;
        return;
    }
}

/***************************************************************************
 *  The completion of a fsync
 ***************************************************************************/
PRIVATE int yev_callback(yev_event_h yev_event)
{
    sync_slot_t *slot = yev_get_user_data(yev_event);
    tr2_sync_t *sync = slot->sync;
    int result = yev_get_result(yev_event);

    close(slot->fd);
    slot->fd = -1;
    sync->in_flight--;
    if(result < 0) {
        if(result == -ECANCELED) {
            sync->canceled = TRUE;
        }
        path_failed(sync, slot->idx, "fsync() FAILED: what it had may be lost", -result);
    }

    next_path(sync, slot);
    if(sync->in_flight > 0) {
        return 0;
    }

    if(sync->failed > 0 && !sync->canceled) {
        gobj_log_error(sync->gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "The store is not whole in its disk: files not synced",
            "files",        "%d", (int)json_array_size(sync->paths),
            "not_synced",   "%d", sync->failed,
            NULL
        );
    }
    tranger2_sync_callback_t callback = sync->callback;
    json_t *tranger = sync->tranger;
    void *user_data = sync->user_data;
    int ret = (sync->failed > 0)? -1 : 0;
    /*
     *  A failed fsync() can take away what was appended while the run was
     *  on, and the next one of that file answers 0: the failure is of all
     *  that was written until now, not until the start of the run
     */
    uint64_t gen = (ret < 0)? tranger2_write_gen() : sync->gen;
    drop_run(sync);
    if(callback) {
        callback(tranger, gen, ret, user_data);     // it can free `sync`
    }
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int tr2_sync_start(
    tr2_sync_t *sync,
    uint64_t gen,
    tranger2_sync_callback_t callback,
    void *user_data
)
{
    if(json_object_size(sync->touched) == 0) {
        return 0;
    }
    sync->paths = json_array();
    const char *path; json_t *jn_value;
    json_object_foreach(sync->touched, path, jn_value) {
        json_array_append_new(sync->paths, json_string(path));
    }
    json_object_clear(sync->touched);

    sync->next = 0;
    sync->in_flight = 0;
    sync->failed = 0;
    sync->canceled = FALSE;
    sync->gen = gen;
    sync->callback = callback;
    sync->user_data = user_data;

    for(int i = 0; i < TR2_SYNC_SLOTS && sync->next < json_array_size(sync->paths); i++) {
        next_path(sync, &sync->slots[i]);
    }
    if(sync->in_flight == 0) {
        int ret = (sync->failed > 0)? -1 : 0;   // Error already logged
        drop_run(sync);
        return ret;
    }
    return 1;
}

/***************************************************************************
 *  A number of /proc/sys/vm
 ***************************************************************************/
PRIVATE long read_vm_number(const char *path, long by_default)
{
    long value = -1;
    FILE *file = fopen(path, "re");
    if(!file || fscanf(file, "%ld", &value) != 1 || value < 0) {
        gobj_log_warning(0, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot read a number of the kernel: its default is used",
            "path",         "%s", path,
            "default",      "%ld", by_default,
            NULL
        );
        value = by_default;
    }
    if(file) {
        fclose(file);
    }
    return value;
}

/***************************************************************************
 *  A write waits in memory until it is old (30 seconds), and the kernel looks
 *  for the old ones from time to time (5 seconds). Twice that, for a disk
 *  that is slow
 ***************************************************************************/
PUBLIC int tr2_sync_seconds_of_kernel(void)
{
    long old = read_vm_number("/proc/sys/vm/dirty_expire_centisecs", 3000);
    long look = read_vm_number("/proc/sys/vm/dirty_writeback_centisecs", 500);
    if(look == 0) {
        return -1;
    }
    return (int)MIN((old/100 + look/100 + 1) * 2, INT_MAX);
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC BOOL tr2_sync_keeps_order_of_names(const char *path)
{
    struct statfs st;
    if(statfs(path, &st) < 0) {
        gobj_log_warning(0, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot know the filesystem of a directory",
            "path",         "%s", path,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return FALSE;
    }
    return (st.f_type == EXT4_SUPER_MAGIC || st.f_type == XFS_SUPER_MAGIC)? TRUE: FALSE;
}
