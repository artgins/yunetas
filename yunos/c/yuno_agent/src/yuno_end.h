/****************************************************************************
 *          yuno_end.h
 *
 *          How a yuno ended, for check-yunos. The watcher of the yuno writes
 *          it (daemon_set_end_file()) in <bin_path>/<role>^<name>.end.json,
 *          beside the configuration files the yuno is launched with: the
 *          first of them says the path (`environment.end_file`).
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#pragma once

#include <yunetas.h>

#ifdef __cplusplus
extern "C"{
#endif

/***************************************************************
 *              Prototypes
 ***************************************************************/
/*
 *  The path of the end file of a yuno in `bf`. Returns `bf`, or NULL
 *  (logged).
 */
PUBLIC char *build_yuno_end_path(
    hgobj gobj,
    char *bf,
    size_t bfsize,
    const char *bin_path,
    const char *role_plus_name
);

/*
 *  Remove the end file: it is about to be launched, and the end of the last
 *  launch says nothing of this one. No file is no error. Returns 0, or -1
 *  (logged).
 */
PUBLIC int forget_yuno_end(
    hgobj gobj,
    const char *bin_path,
    const char *role_plus_name
);

/*
 *  Write the end file of a yuno whose launch failed: it ended before it had
 *  a watcher to say it (a configuration it refuses, a binary that does not
 *  run). `exit_code` is -1 when it was not run at all, when a signal ended
 *  it, and when it was killed because its start did not end in its time
 *  (timeout_run_yuno). Returns 0, or -1 (logged).
 */
PUBLIC int note_yuno_not_launched(
    hgobj gobj,
    const char *bin_path,
    const char *role_plus_name,
    int exit_code
);

/*
 *  The end of the last process of a yuno, as check-yunos answers it. A new
 *  dict, always with every field; they are empty when nobody wrote its end:
 *  it has not ended since its last launch, or its SDK is older than this.
 *      end             "", "stopped", "killed", "exited" or "not launched"
 *      end_at          epoch, 0
 *      end_exit_code   0
 *      end_signal      0
 *      end_relaunch    its watcher launches it again
 *      end_relaunches  how many times its watcher had launched it again
 *      end_last_error  the message of the last of end_errors
 *      end_errors      its last ERRORs, the oldest first
 */
PUBLIC json_t *read_yuno_end(
    hgobj gobj,
    const char *bin_path,
    const char *role_plus_name
);

#ifdef __cplusplus
}
#endif
