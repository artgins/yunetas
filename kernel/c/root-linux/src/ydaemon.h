/****************************************************************************
 *          ydaemon.h
 *
 *  The design of the watcher (a first fork that stays and watches, a
 *  second one that runs the yuno and is relaunched when it fails) follows
 *  the one of daemon.c of NXWEB (https://github.com/yarosla/nxweb, by
 *  Yaroslav Stavnichiy). No code of it is here.
 *
 *          Copyright (c) 2013 Niyamaka.
 *          Copyright (c) 2024-2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#pragma once

#include <signal.h>
#include <gobj.h>

#ifdef __cplusplus
extern "C"{
#endif

/*********************************************************************
 *      Prototypes
 *********************************************************************/
#ifdef __linux__
PUBLIC int get_watcher_pid(void);
/*
 *  0, or -1 if a process could not be signalled, or nothing of the name is
 *  mine and it may run as another user (theirs, or hidden by /proc
 *  hidepid=1). Said on stdout and in syslog.
 */
PUBLIC int daemon_shutdown(const char *process_name);

/*
 *  With --start: the file where the pid of the WATCHER (the process that
 *  stays, and relaunches the yuno) is written, before the process that was
 *  started returns -- what a systemd unit of Type=forking reads as PIDFile=.
 *  `path` must live until daemon_run() (an argv string does).
 */
PUBLIC void daemon_set_pid_file(const char *path);

/*
 *  With --start: the file where the WATCHER writes how the yuno ended, each
 *  time that it ends: by itself, by a signal or because somebody stopped
 *  it, its exit code, whether it is launched again, and its last ERRORs.
 *  The entry point gives it `environment.end_file` of the configuration.
 *  `path` is copied. NULL or empty: no file. Return -1 if it does not fit
 *  in PATH_MAX (said on stdout and in syslog): no file then.
 */
PUBLIC int daemon_set_end_file(const char *path);

/*
 *  Somebody asked the yuno to stop (a signal, the command `shutdown`): the
 *  end file will say "stopped". C_YUNO calls it. A yuno that decides its
 *  own end does not: "exited". Not run by the watcher, it does nothing.
 */
PUBLIC void daemon_mark_stop_asked(void);
PUBLIC int daemon_run(
    void (*process)(
        const char *process_name,
        const char *work_dir,
        const char *domain_dir,
        void (*cleaning_fn)(void)
    ),
    const char *process_name,
    const char *work_dir,
    const char *domain_dir,
    void (*cleaning_fn)(void)
);

PUBLIC int search_process(
    const char *process_name,
    void (*cb)(void *self, const char *name, pid_t pid),
    void *self
);
PUBLIC int get_relaunch_times(void);

/*
 *  The event loop of the yuno turns now: C_YUNO says it at each of its ticks.
 *  When it is not said again in `limit_ms`, the watcher says that the loop is
 *  blocked (one ERROR), and with `restart` it ends the yuno with SIGABRT (a
 *  core dump) and launches it again. limit_ms 0: the watcher does not look
 *  (the yuno is stopping, or it does not want it). Not run by the watcher, it
 *  does nothing.
 */
PUBLIC void daemon_mark_loop(uint32_t limit_ms, BOOL restart);

/*
 *  The signals a yuno reads from its signalfd (C_YUNO): SIGPIPE, SIGTERM,
 *  SIGALRM, SIGQUIT, SIGINT, SIGUSR1 and SIGUSR2. A yuno keeps them blocked
 *  from its start (yuneta_entry_point()) and every child of the watcher
 *  from its fork, so one that comes before the signalfd waits for it.
 */
PUBLIC void get_yuno_signal_set(sigset_t *set);
PUBLIC int daemon_set_debug_mode(BOOL set);
PUBLIC BOOL daemon_get_debug_mode(void);

#endif  /* __linux__ */

#ifdef __cplusplus
}
#endif
