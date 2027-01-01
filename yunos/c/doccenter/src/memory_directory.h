/****************************************************************************
 *          memory_directory.h
 *
 *          The directories of a memory file system where a read of git has a
 *          repository in clear
 *
 *          Copyright (c) 2027, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#pragma once

#include <yunetas.h>

#ifdef __cplusplus
extern "C"{
#endif

#define DEFAULT_MEMORY_PATH     "/dev/shm"

//  Make a directory for one read, mode 0700, with a name that nobody can know
//  before. Refused (-1, logged) when `memory_path` is not in memory.
PUBLIC int make_memory_directory(
    hgobj gobj,
    const char *memory_path,
    char *path,     // out
    size_t path_size
);

//  Remove the one of a read. An empty path is none: 0.
PUBLIC int remove_memory_directory(
    hgobj gobj,
    const char *path
);

//  Remove the ones that this yuno left there when it died in a read. Only when
//  no read is running.
PUBLIC void remove_left_memory_directories(
    hgobj gobj,
    const char *memory_path
);

#ifdef __cplusplus
}
#endif
