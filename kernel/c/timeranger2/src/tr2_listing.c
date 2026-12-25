/****************************************************************************
 *          tr2_listing.c
 *
 *          The list of a plain directory, that goes to another machine as a
 *          copy of a store does (tr2_ship.h). See DESIGN-store-copy.md §7.6.
 *
 *          The files are not copied, nor linked: only the list is made here,
 *          with the size and the mtime of each one. The sender looks at them
 *          again when it reads each file.
 *
 *          The job:
 *
 *              CLEAN   what is left of a job that did not end
 *              WALK    the tree: each entry, a line of the list
 *              SYNC    the list and its manifest go to the disk
 *              RETIRE  its name, and the list of before goes
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <limits.h>
#include <sys/stat.h>

#include <yuneta_version.h>
#include <gobj.h>
#include <helpers.h>

#include "timeranger2.h"
#include "tr2_copy.h"
#include "tr2_sync.h"
#include "tr2_ship.h"

/***************************************************************
 *              Structures
 ***************************************************************/
typedef enum {
    LISTING_CLEAN = 0,
    LISTING_WALK,
    LISTING_SYNC,
    LISTING_NAME,
    LISTING_CLEAN_OLD,
    LISTING_DONE,
    LISTING_FAILED
} listing_state_t;

struct tr2_listing_s {
    hgobj gobj;
    yev_loop_h yev_loop;
    tr2_ship_wake_t wake;
    void *user_data;

    char directory[PATH_MAX];   // as it was given
    char base[PATH_MAX];
    char name[NAME_MAX + 1];
    char *after;                // gbmem
    json_t *jn_exclude;

    listing_state_t state;
    tree_walk_t walk;           // of the tree, or of what is removed
    char work[PATH_MAX];        // <base>/.new-<t>, "": not made
    char copy_id[32];
    FILE *list;
    json_int_t files;
    json_int_t bytes;
    json_int_t links;           // symbolic links, not sent
    json_int_t others;          // neither a file nor a directory, or a name that is not UTF-8: not sent

    tr2_sync_t *sync;
    BOOL sync_over;
    int sync_result;

    char why[TR2_SHIP_WHY_SIZE];
};

/***************************************************************
 *              Prototypes
 ***************************************************************/




                    /***************************
                     *      Tools
                     ***************************/




/***************************************************************************
 *  Not logged: who made the job says it, with its source
 ***************************************************************************/
PRIVATE tr2_ship_t listing_failed(tr2_listing_t *listing, const char *msg, const char *path, int err)
{
    snprintf(listing->why, sizeof(listing->why), "%s: '%s'%s%s", msg, path, err? ": ": "", err? strerror(err): "");
    listing->state = LISTING_FAILED;
    return TR2_SHIP_FAILED;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE BOOL is_excluded(const tr2_listing_t *listing, const char *rel)
{
    const char *slash = strrchr(rel, '/');
    const char *name = slash? slash + 1: rel;
    size_t idx; json_t *jn_pattern;
    json_array_foreach(listing->jn_exclude, idx, jn_pattern) {
        const char *pattern = json_string_value(jn_pattern);
        if(pattern && fnmatch(pattern, name, 0) == 0) {
            return TRUE;
        }
    }
    return FALSE;
}

/***************************************************************************
 *  A name with other bytes cannot go in a json
 ***************************************************************************/
PRIVATE BOOL is_utf8(const char *text)
{
    json_t *jn_text = json_string(text);
    BOOL yes = jn_text? TRUE: FALSE;
    JSON_DECREF(jn_text)
    return yes;
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC tr2_listing_t *tr2_open_listing(hgobj gobj, const tr2_listing_cfg_t *cfg)
{
    tr2_listing_t *listing = GBMEM_MALLOC(sizeof(tr2_listing_t));
    const char *cause = "no memory";
    int err = 0;
    if(listing) {
        listing->gobj = gobj;
        listing->yev_loop = cfg->yev_loop;
        listing->wake = cfg->wake;
        listing->user_data = cfg->user_data;
        listing->jn_exclude = json_incref(cfg->jn_exclude);
        listing->after = gbmem_strdup(cfg->after? cfg->after: "");
        snprintf(listing->name, sizeof(listing->name), "%s", cfg->name);
        if(!listing->after) {
            cause = "no memory";
        } else if(snprintf(listing->directory, sizeof(listing->directory), "%s", cfg->directory) >=
                    (int)sizeof(listing->directory) ||
                snprintf(listing->base, sizeof(listing->base), "%s", cfg->base) >= (int)sizeof(listing->base)) {
            cause = "a path is too long";
        } else if(!is_directory(listing->base) && mkrdir(listing->base, 02770) < 0) {
            cause = "the directory of its lists cannot be made";
            err = errno;
        } else {
            return listing;
        }
    }
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_TRANGER,
        "msg",          "%s", "Cannot make the list of a directory",
        "directory",    "%s", cfg->directory,
        "lists",        "%s", cfg->base,
        "cause",        "%s", cause,
        "errno",        "%d", err,
        "serrno",       "%s", err? strerror(err): "",
        NULL
    );
    tr2_close_listing(listing);
    return NULL;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC void tr2_close_listing(tr2_listing_t *listing)
{
    if(!listing) {
        return;
    }
    tr2_walk_close(&listing->walk);
    if(listing->list) {
        fclose(listing->list);
    }
    tr2_sync_free(listing->sync);
    JSON_DECREF(listing->jn_exclude)
    GBMEM_FREE(listing->after)
    GBMEM_FREE(listing)
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC const char *tr2_listing_why(tr2_listing_t *listing)
{
    return listing->why;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *tr2_listing_report(tr2_listing_t *listing)
{
    return json_pack("{s:s, s:I, s:I, s:I, s:I}",
        "copy_id", listing->copy_id,
        "files", listing->files,
        "bytes", listing->bytes,
        "links", listing->links,
        "others", listing->others
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE tr2_ship_t begin_walk(tr2_listing_t *listing)
{
    char path[PATH_MAX];
    char work_name[NAME_MAX + 1];

    /*
     *  The ids go up, also with a clock set back. Not after one that is far in
     *  the future: that clock was wrong, and the keeper refuses its time
     */
    json_int_t new_id = (json_int_t)time_in_seconds();
    json_t *jn_newest = tr2_newest_copy(listing->base);
    const char *newest = json_string_value(json_object_get(jn_newest, "copy_id"));
    if(newest && atoll(newest) >= new_id && atoll(newest) <= new_id + TR2_CLOCKS_APART_S) {
        new_id = atoll(newest) + 1;
    }
    JSON_DECREF(jn_newest)
    snprintf(listing->copy_id, sizeof(listing->copy_id), "%lld", (long long)new_id);

    snprintf(work_name, sizeof(work_name), NEW_PREFIX "%s", listing->copy_id);
    if(tr2_join_path(listing->work, sizeof(listing->work), listing->base, work_name) < 0 ||
            mkdir(listing->work, 02770) < 0 ||
            tr2_join_path(path, sizeof(path), listing->work, COPY_LIST) < 0 ||
            !(listing->list = open_file_to_write(path, 0660))) {
        return listing_failed(listing, "its list cannot be written", listing->work, errno);
    }

    /*
     *  The path of the configuration can be a link to another disk
     */
    listing->walk.rel[0] = 0;
    if(!realpath(listing->directory, listing->walk.root) || tr2_walk_enter(&listing->walk) < 0) {
        return listing_failed(listing, "the directory cannot be opened", listing->directory, errno);
    }
    listing->state = LISTING_WALK;
    return TR2_SHIP_BUSY;
}

/***************************************************************************
 *  Callback of tr2_sync_start()
 ***************************************************************************/
PRIVATE void listing_synced(json_t *tranger, uint64_t gen, int result, void *user_data)
{
    tr2_listing_t *listing = user_data;
    listing->sync_over = TRUE;
    listing->sync_result = result;
    if(listing->wake) {
        listing->wake(listing->user_data);
    }
}

/***************************************************************************
 *  A list with no content after a power cut would be a directory with no files
 ***************************************************************************/
PRIVATE int start_sync(tr2_listing_t *listing, const char *list_path, const char *manifest_path)
{
    const char *paths[] = {list_path, manifest_path, NULL};
    if(!listing->yev_loop) {
        for(int i = 0; paths[i]; i++) {
            int fd = open(paths[i], O_RDONLY|O_CLOEXEC);
            int ret = (fd < 0 || fsync(fd) < 0)? -1: 0;
            if(fd >= 0) {
                close(fd);
            }
            if(ret < 0) {
                return -1;
            }
        }
        listing->sync_over = TRUE;
        return 0;
    }
    listing->sync = tr2_sync_new(listing->gobj, NULL, listing->yev_loop);
    if(!listing->sync) {
        return -1;  // Error already logged
    }
    for(int i = 0; paths[i]; i++) {
        tr2_sync_touch(listing->sync, paths[i]);
    }
    int ret = tr2_sync_start(listing->sync, 0, listing_synced, listing);
    if(ret == 0) {
        listing->sync_over = TRUE;
    }
    return ret < 0? -1: 0;  // Error already logged
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE tr2_ship_t end_walk(tr2_listing_t *listing)
{
    char list_path[PATH_MAX];
    char manifest_path[PATH_MAX];
    int ret = fclose(listing->list);
    listing->list = NULL;
    if(ret != 0 || tr2_join_path(list_path, sizeof(list_path), listing->work, COPY_LIST) < 0 ||
            tr2_join_path(manifest_path, sizeof(manifest_path), listing->work, COPY_MANIFEST) < 0) {
        return listing_failed(listing, "its list cannot be written", listing->work, errno);
    }
    json_t *jn_manifest = json_pack("{s:s, s:s, s:s, s:I, s:s, s:b, s:s, s:s, s:I, s:I, s:s}",
        "kind", "directory",
        "database", listing->name,
        "copy_id", listing->copy_id,
        "t", (json_int_t)atoll(listing->copy_id),
        "directory", listing->directory,
        "encrypted", 0,
        "min_read_version", "",
        "sdk", YUNETA_VERSION,
        "files", listing->files,
        "bytes", listing->bytes,
        "after", listing->after
    );
    ret = jn_manifest? tr2_write_json_file(manifest_path, jn_manifest, 0660, FALSE): -1;
    JSON_DECREF(jn_manifest)
    if(ret < 0) {
        return listing_failed(listing, "its manifest cannot be written", manifest_path, errno);
    }
    listing->state = LISTING_SYNC;
    if(start_sync(listing, list_path, manifest_path) < 0) {
        return listing_failed(listing, "its list cannot be written to the disk", listing->work, EIO);
    }
    return TR2_SHIP_BUSY;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE tr2_ship_t walk_unit(tr2_listing_t *listing)
{
    char name[PATH_MAX + 1];
    struct stat st;
    walk_result_t result = tr2_walk_next(&listing->walk);
    const char *rel = listing->walk.rel;
    if(result == WALK_ERROR) {
        return listing_failed(listing, "a directory cannot be read", rel, errno);
    }
    if(result == WALK_LEFT || (result == WALK_ENTRY && is_excluded(listing, rel))) {
        return TR2_SHIP_BUSY;
    }
    if(result == WALK_END) {
        return end_walk(listing);
    }
    if(tr2_walk_stat(&listing->walk, &st) < 0) {
        if(errno == ENOENT) {
            return TR2_SHIP_BUSY;   // removed meanwhile
        }
        return listing_failed(listing, "a file cannot be read", rel, errno);
    }
    if(S_ISLNK(st.st_mode)) {
        listing->links++;
        return TR2_SHIP_BUSY;
    }
    BOOL is_dir = S_ISDIR(st.st_mode)? TRUE: FALSE;
    if((!is_dir && !S_ISREG(st.st_mode)) || !is_utf8(rel)) {
        listing->others++;
        return TR2_SHIP_BUSY;
    }
    snprintf(name, sizeof(name), "%s%s", rel, is_dir? "/": "");
    if(tr2_path_is_deep(name)) {
        return listing_failed(listing, "too many directories, one in another", rel, 0);
    }
    if(is_dir && tr2_walk_enter(&listing->walk) < 0) {
        if(errno == ENOENT || errno == ENOTDIR || errno == ELOOP) {
            return TR2_SHIP_BUSY;   // removed meanwhile, or another thing now
        }
        return listing_failed(listing, "a directory cannot be opened", rel, errno);
    }
    json_int_t size = is_dir? 0: (json_int_t)st.st_size;
    if(tr2_write_list_line(listing->list, name, size, tr2_mtime_of(&st)) < 0) {
        return listing_failed(listing, "its list cannot be written", rel, errno);
    }
    if(!is_dir) {
        listing->files++;
        listing->bytes += size;
    }
    return TR2_SHIP_BUSY;
}

/***************************************************************************
 *  The new list has its name, and the ones of before go
 ***************************************************************************/
PRIVATE tr2_ship_t name_listing(tr2_listing_t *listing)
{
    char path[PATH_MAX];
    if(tr2_join_path(path, sizeof(path), listing->base, listing->copy_id) < 0 || rename(listing->work, path) < 0) {
        return listing_failed(listing, "its list cannot be named", listing->work, errno);
    }
    listing->work[0] = 0;
    json_t *jn_names = tr2_list_copy_names(listing->base);
    size_t idx; json_t *jn_name;
    json_array_foreach(jn_names, idx, jn_name) {
        const char *name = json_string_value(jn_name);
        if(strcmp(name, listing->copy_id) != 0 && tr2_is_copy(listing->base, name)) {
            tr2_retire_copy(listing->gobj, listing->base, name);    // Error already logged
        }
    }
    JSON_DECREF(jn_names)
    listing->state = LISTING_CLEAN_OLD;
    return TR2_SHIP_BUSY;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE tr2_ship_t listing_unit(tr2_listing_t *listing)
{
    static const char *prefixes[] = {NEW_PREFIX, OLD_PREFIX, NULL};
    switch(listing->state) {
        case LISTING_CLEAN:
        case LISTING_CLEAN_OLD:
            if(tr2_remove_unit(listing->gobj, &listing->walk, listing->base, prefixes) > 0) {
                return TR2_SHIP_BUSY;
            }
            // Error already logged: the next list tries it again
            if(listing->state == LISTING_CLEAN) {
                return begin_walk(listing);
            }
            listing->state = LISTING_DONE;
            return TR2_SHIP_DONE;
        case LISTING_WALK:
            return walk_unit(listing);
        case LISTING_SYNC:
            if(!listing->sync_over) {
                return TR2_SHIP_IDLE;
            }
            if(listing->sync_result < 0) {
                return listing_failed(listing, "its list cannot be written to the disk", listing->work, EIO);
            }
            listing->state = LISTING_NAME;
            return TR2_SHIP_BUSY;
        case LISTING_NAME:
            return name_listing(listing);
        case LISTING_DONE:
            return TR2_SHIP_DONE;
        case LISTING_FAILED:
            break;
    }
    return TR2_SHIP_FAILED;
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC tr2_ship_t tr2_listing_step(tr2_listing_t *listing, int max_ms)
{
    uint64_t t_slice = start_msectimer((uint64_t)max_ms);
    while(1) {
        tr2_ship_t ret = listing_unit(listing);
        if(ret != TR2_SHIP_BUSY || test_msectimer(t_slice)) {
            return ret;
        }
    }
}
