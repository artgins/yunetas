/****************************************************************************
 *              RUN_EXECUTABLE.H
 *              Run a executable
 *
 *              Copyright (c) 2015 Niyamaka.
 *              Copyright (c) 2025-2026, ArtGins.
 *              All Rights Reserved.
 ****************************************************************************/
#pragma once

/*
 *  Dependencies
 */
#include <gobj.h>

#ifdef __cplusplus
extern "C"{
#endif

PUBLIC gbuffer_t *run_command(const char *command); // posix_spawn() of sh -c, synchronous

PUBLIC gbuffer_t *run_command_timeout( // run_command() that kills a command not ended in timeout_ms
    const char *command,
    int timeout_ms      // <= 0: no limit
);

PUBLIC int run_process2(  // use posix_spawn(), synchronous
    const char *path, char *const argv[]
);

PUBLIC int run_process2_timeout( // run_process2() that kills a program not ended in timeout_ms
    const char *path,
    char *const argv[],
    int timeout_ms      // <= 0: no limit
);

PUBLIC int pty_sync_spawn( // user forkpty() execlp(), synchronous
    const char *command
);

#ifdef __cplusplus
}
#endif
