/****************************************************************************
 *          memory_directory.c
 *
 *          The directories of a memory file system where a read of git has a
 *          repository in clear
 *
 *          The name of each one is <role>^<realm>^<name>^<6 characters>: who
 *          made it, and mkdtemp(3) chooses the end. So another user of the node
 *          cannot take the name first, and a yuno finds what it left itself.
 *
 *          Copyright (c) 2027, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <stdio.h>
#include <limits.h>
#include <string.h>
#include <errno.h>
#include <stdlib.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <linux/magic.h>

#include "memory_directory.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define RANDOM_END      "XXXXXX"    // of mkdtemp(3)

/***************************************************************************
 *  What the names of the directories of this yuno start with
 ***************************************************************************/
PRIVATE int name_start(hgobj gobj, char *bf, size_t bfsize)
{
    int n = snprintf(bf, bfsize, "%s^%s^%s^",
        gobj_yuno_role(), gobj_yuno_realm_id(), gobj_yuno_name()
    );
    if(n < 0 || n >= (int)bfsize) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "The name of the memory directory of a read does not fit",
            NULL
        );
        return -1;
    }
    for(char *c = bf; *c; c++) {
        if(*c == '/') {
            *c = '_';
        }
    }
    return 0;
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC int make_memory_directory(hgobj gobj, const char *memory_path, char *path, size_t path_size)
{
    path[0] = 0;

    struct statfs fs;
    if(statfs(memory_path, &fs) < 0 || (fs.f_type != TMPFS_MAGIC && fs.f_type != RAMFS_MAGIC)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "memory_path is not a memory file system: no repository is downloaded to a disk",
            "memory_path",  "%s", memory_path,
            NULL
        );
        return -1;
    }

    char name[NAME_MAX + 1 - sizeof(RANDOM_END)];
    char name_random[NAME_MAX + 1];
    if(name_start(gobj, name, sizeof(name)) < 0) {
        return -1;  // Error already logged
    }
    snprintf(name_random, sizeof(name_random), "%s" RANDOM_END, name);
    if(!build_path(path, path_size, memory_path, name_random, NULL)) {
        path[0] = 0;
        return -1;  // Error already logged
    }
    if(!mkdtemp(path)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot make the memory directory of a read",
            "memory_path",  "%s", memory_path,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        path[0] = 0;
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC int remove_memory_directory(hgobj gobj, const char *path)
{
    if(empty_string(path)) {
        return 0;
    }
    return rmrdir(path);    // Error already logged
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC void remove_left_memory_directories(hgobj gobj, const char *memory_path)
{
    char start[NAME_MAX + 1 - sizeof(RANDOM_END)];
    if(name_start(gobj, start, sizeof(start)) < 0) {
        return;     // Error already logged
    }
    size_t start_len = strlen(start);

    DIR *dir = opendir(memory_path);
    if(!dir) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot look for what a read left in memory_path",
            "memory_path",  "%s", memory_path,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return;
    }
    struct dirent *entry;
    while((entry = readdir(dir))) {
        char path[PATH_MAX];
        struct stat st;
        if(strncmp(entry->d_name, start, start_len)!=0 ||
                strlen(entry->d_name) != start_len + strlen(RANDOM_END)) {
            continue;
        }
        if(!build_path(path, sizeof(path), memory_path, entry->d_name, NULL)) {
            continue;   // Error already logged
        }
        if(lstat(path, &st) < 0 || !S_ISDIR(st.st_mode) || st.st_uid != geteuid()) {
            continue;   // of another user, who can write any name here
        }
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_STARTUP,
            "msg",          "%s", "A read that did not end left its directory in memory: removed",
            "path",         "%s", path,
            NULL
        );
        remove_memory_directory(gobj, path);
    }
    closedir(dir);
}
