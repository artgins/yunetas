/****************************************************************************
 *          ydaemon.c
 *
 *  Parent → daemon_catch_signals() → ignores signals → pure waitpid().
 *  Child → daemon_restore_signals() → yuno's signals blocked → its signalfd() → clean shutdown → _exit().
 *
 *          Copyright (c) 2014-2018 Niyamaka.
 *          Copyright (c) 2024-2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#ifdef __linux__
#include <fcntl.h>
#include <glob.h>
#include <stdio.h>
#include <stdlib.h>
#include <dirent.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <pwd.h>
#include <signal.h>
#include <time.h>
#include <rotatory.h>
#include "entry_point.h"
#include "ydaemon.h"

/******************************************************
 *      Constants
 ******************************************************/
/*
 *  The wait before a relaunch: the first is short, so a yuno that crashed
 *  once is back at once; each further end within RELAUNCH_STABLE_MS of its
 *  start doubles it, up to RELAUNCH_WAIT_MAX_S; a child that lived longer
 *  sets it back to the first. The cap is a minute and not more: the agent
 *  is the only way into a sealed node, and once the cause is gone it must
 *  be back soon without anybody restarting its unit.
 */
#define RELAUNCH_WAIT_FIRST_S   2
#define RELAUNCH_WAIT_MAX_S     60
#define RELAUNCH_STABLE_MS      (60*1000)

/*
 *  The look at the loop of the yuno (look_at_the_loop()): how often with
 *  nothing to measure, how often until its first tick, and how long an old
 *  mark is let be before it is believed (never longer than its own limit)
 */
#define LOOP_IDLE_LOOK_MS       (60*1000)
#define LOOP_START_LOOK_MS      (5*1000)
#define LOOP_STARTING           UINT32_MAX  // the limit of a child that has not told its own yet
#define LOOP_CONFIRM_MS         (5*1000)

/*
 *  What is kept for the end file (daemon_set_end_file()): the last ERRORs
 *  of the yuno, each with its message and, when it fits, its whole record
 */
#define END_ERRORS              3
#define END_RECORD_SIZE         (4*1024)
#define END_VALUE_SIZE          256         // a longer text of a record is cut in the file

/******************************************************
 *      Structures
 ******************************************************/
/*
 *  What the yuno tells its watcher, in memory that the two share
 */
typedef struct {
    volatile uint64_t t_turn;       // the last tick of its loop, monotonic ms; 0: do not look
    volatile uint32_t limit_ms;     // older than this it is blocked
    volatile uint32_t restart;      // end it then
} loop_mark_t;

/*
 *  What the two note of the end of the yuno while it lives, in memory that
 *  they share: the one that dies can write nothing
 */
typedef struct {
    volatile uint32_t stop_asked;   // somebody asked the yuno to stop: its end is no fault
    volatile uint32_t noted;        // ERRORs since its start; the last one is in errors[(noted-1) % END_ERRORS]
    struct {
        char msg[256];              // gobj_log_last_message()
        char record[END_RECORD_SIZE];   // the json of the log; empty when it does not fit
    } errors[END_ERRORS];
} end_notes_t;

/******************************************************
 *      Data
 ******************************************************/
PRIVATE volatile int relaunch_times = 0;
PRIVATE int relaunch_wait = 0;          // seconds before the last relaunch, 0 none yet
PRIVATE BOOL child_lived_long = FALSE;  // the last child lived RELAUNCH_STABLE_MS or more
PRIVATE volatile int debug = 0;
PRIVATE volatile int exit_code;
PRIVATE volatile int signal_code;
PRIVATE pid_t child_ended = 0;          // the last child that ended, and its status
PRIVATE int child_status = 0;
PRIVATE volatile int watcher_pid = 0;
PRIVATE volatile sig_atomic_t stop_requested = 0;   // the watcher got SIGQUIT: no relaunch
PRIVATE volatile sig_atomic_t child_pid = 0;        // the child waited for: a SIGQUIT is passed to it
PRIVATE const char *pid_file = NULL;
PRIVATE loop_mark_t *loop_mark = NULL;              // NULL: not run by daemon_run()
PRIVATE char end_file[PATH_MAX];                    // empty: the end of the yuno is not written
PRIVATE end_notes_t *end_notes = NULL;              // NULL: no end_file
PRIVATE BOOL end_errors_off = FALSE;                // an ERROR that says nothing of the end of this child
PRIVATE BOOL relaunch_written = FALSE;              // the end file says that the yuno is launched again

PRIVATE BOOL stop_pid_stat(pid_t pid, char *state, pid_t *ppid);

/*
 *  The signals the watcher sets for itself, and what its starter gave it
 *  for them and for its mask: every child is given that back
 */
PRIVATE const int watcher_signals[] = {
    SIGPIPE, SIGTERM, SIGALRM, SIGINT, SIGUSR1, SIGUSR2, SIGHUP, SIGQUIT
};
#define WATCHER_SIGNALS ((int)(sizeof(watcher_signals)/sizeof(watcher_signals[0])))
PRIVATE struct sigaction given_actions[WATCHER_SIGNALS];
PRIVATE sigset_t given_mask;

/*
 *  The signals a yuno reads from its signalfd (get_yuno_signal_set()).
 *  They are blocked across the fork of a child, and the child keeps them
 *  blocked until its signalfd reads them: one that comes before is
 *  pending, not lost and not fatal.
 */
PRIVATE sigset_t yuno_set;

/***************************************************************************
 *  Parent → daemon_catch_signals() → ignores signals → pure waitpid().
 *  Child → daemon_restore_signals() → as its starter left them, with the
 *  yuno's signals blocked → the yuno installs its signalfd() → clean
 *  shutdown → _exit().
 *
 *  SIGQUIT, the stop, is not ignored by the watcher: it is noted, and the
 *  child that ends after it is not relaunched, whatever its end (SA_RESTART:
 *  the wait goes on). Up to 7.25.22 it was ignored, and an agent that
 *  crashed in its orderly stop was relaunched 2 s later. It is the only
 *  way to say "not again": a child ended by a signal, SIGKILL included, is
 *  relaunched, so whoever kills a yuno with SIGKILL on purpose sends its
 *  watcher a SIGQUIT first. It is unblocked
 *  too: a yuno starts with its signals blocked (entry_point.c), and one
 *  that the agent launched up to 7.29.3 inherited the agent's mask.
 *
 *  And it is passed on to the child the watcher waits for (child_pid, set
 *  with SIGQUIT blocked): whoever sent it may not know that child, made
 *  after it listed the processes (--stop). Up to 7.29.3 the stop reached
 *  only the watcher, and that child ran on until --stop's SIGKILL.
 *
 *  SIGHUP is ignored, as SIGTERM: the stop is SIGQUIT and nothing else.
 *  The watcher has no terminal (setsid()), so a SIGHUP can only be a stray
 *  one (a `kill -HUP` by name, a script that reloads by signal), and up to
 *  7.29.3 it ended the watcher and left its child running unsupervised.
 *
 *  Set once, in the process that daemon_run() starts in, before its first
 *  fork: the watcher has them from its first instruction. Up to 7.29.3
 *  they were set after each fork of a child, so a SIGQUIT that came right
 *  after the first one ended the watcher (its default) and left the child
 *  an orphan.
 ***************************************************************************/
PRIVATE void on_watcher_sigquit(int sig)
{
    stop_requested = 1;
    pid_t pid = (pid_t)child_pid;
    if(pid > 0) {
        int saved_errno = errno;
        kill(pid, SIGQUIT);     // a failure has nobody to tell: the wait sees its end
        errno = saved_errno;
    }
}

PRIVATE void daemon_catch_signals(void)
{
    if(sigprocmask(SIG_SETMASK, NULL, &given_mask) < 0) {
        print_error(0, "sigprocmask() FAILED, errno %d %s", errno, strerror(errno));
        sigemptyset(&given_mask);
    }

    get_yuno_signal_set(&yuno_set);

    struct sigaction sa_ignore;
    memset(&sa_ignore, 0, sizeof(sa_ignore));
    sa_ignore.sa_handler = SIG_IGN;
    sigemptyset(&sa_ignore.sa_mask);

    struct sigaction sa_quit;
    memset(&sa_quit, 0, sizeof(sa_quit));
    sa_quit.sa_handler = on_watcher_sigquit;
    sa_quit.sa_flags = SA_RESTART;
    sigemptyset(&sa_quit.sa_mask);

    for(int i = 0; i < WATCHER_SIGNALS; i++) {
        int sig = watcher_signals[i];
        if(sigaction(sig, (sig == SIGQUIT)? &sa_quit : &sa_ignore, &given_actions[i]) < 0) {
            print_error(0, "sigaction(%d) FAILED, errno %d %s", sig, errno, strerror(errno));
            memset(&given_actions[i], 0, sizeof(given_actions[i]));
            given_actions[i].sa_handler = SIG_DFL;
        }
    }

    sigset_t quit_set;
    sigemptyset(&quit_set);
    sigaddset(&quit_set, SIGQUIT);
    if(sigprocmask(SIG_UNBLOCK, &quit_set, NULL) < 0) {
        print_error(0, "sigprocmask(SIG_UNBLOCK) FAILED, errno %d %s", errno, strerror(errno));
    }
}

/***************************************************************************
 *  The child gets back what the watcher's starter gave for the signals the
 *  watcher sets, and its mask, plus the yuno's signals blocked: a
 *  relaunched child starts as the first one, whoever started the watcher.
 *  It comes out of the fork with the yuno's signals blocked (relauncher()),
 *  and they stay so until the yuno's signalfd reads them, so one that
 *  comes before, even before this, waits for it: the dispositions are
 *  restored while they are blocked, and a pending signal survives that
 *  (one the starter gave as SIG_IGN is discarded, as it would be anyway).
 *
 *  Up to 7.29.3 a relaunched child inherited the watcher's dispositions:
 *  SIGTERM, SIGINT, SIGALRM, SIGUSR1, SIGUSR2 and SIGPIPE ignored and
 *  SIGQUIT caught by the watcher's handler. Once the yuno blocked them for
 *  its signalfd they reached it all the same (the kernel queues a blocked
 *  signal even if it is ignored), but one that came before was thrown
 *  away, a SIGQUIT by the inherited handler; and the programs the yuno ran
 *  inherited the ignores (an ignored signal stays ignored across exec).
 *  And the child's mask was its starter's: an empty one (a systemd unit,
 *  a start by hand) let a SIGQUIT that came before the signalfd end the
 *  yuno with a core dump instead of stopping it, the first child too.
 ***************************************************************************/
PRIVATE void daemon_restore_signals(void)
{
    for(int i = 0; i < WATCHER_SIGNALS; i++) {
        if(sigaction(watcher_signals[i], &given_actions[i], NULL) < 0) {
            gobj_log_error(0, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "sigaction() FAILED",
                "signal",       "%d", watcher_signals[i],
                "errno",        "%d", errno,
                "serror",       "%s", strerror(errno),
                NULL
            );
        }
    }
    sigset_t child_mask = given_mask;
    for(int sig = 1; sig < NSIG; sig++) {
        if(sigismember(&yuno_set, sig) == 1) {
            sigaddset(&child_mask, sig);
        }
    }
    if(sigprocmask(SIG_SETMASK, &child_mask, NULL) < 0) {
        gobj_log_error(0, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "sigprocmask() FAILED",
            "errno",        "%d", errno,
            "serror",       "%s", strerror(errno),
            NULL
        );
    }
}

/***************************************************************************
 *  The pid of the watcher in `pid_file`, whole or not at all (written aside
 *  and renamed): systemd reads it as soon as the process it started exits
 ***************************************************************************/
PRIVATE void write_pid_file(pid_t pid)
{
    char tmp[PATH_MAX];
    if(snprintf(tmp, sizeof(tmp), "%s.tmp", pid_file) >= (int)sizeof(tmp)) {
        print_error(0, "pid file path too long: %s", pid_file);
        return;
    }
    int fd = open(tmp, O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC, 0644);
    if(fd < 0) {
        print_error(0, "Cannot create the pid file %s, errno %d %s", tmp, errno, strerror(errno));
        return;
    }
    char bf[32];
    int len = snprintf(bf, sizeof(bf), "%d\n", (int)pid);
    if(write(fd, bf, (size_t)len) != len) {
        print_error(0, "Cannot write the pid file %s, errno %d %s", tmp, errno, strerror(errno));
        close(fd);
        unlink(tmp);
        return;
    }
    close(fd);
    if(rename(tmp, pid_file) < 0) {
        print_error(0, "Cannot rename the pid file to %s, errno %d %s", pid_file, errno, strerror(errno));
        unlink(tmp);
    }
}

/***************************************************************************
 *  First fork
 ***************************************************************************/
PRIVATE void continue_as_daemon(const char *work_dir, const char *process_name)
{
    pid_t pid, sid;

    /*
     *  From fork(2) - Linux man page
     *
     *  On success, the PID of the child process is returned in the parent,
     *  and 0 is returned in the child.
     *  On failure, -1 is returned **in the parent**, no child process is created,
     *  and errno is set appropriately.
     */

    /*
     *  The first fork: the child goes on, as the watcher, with a new pid but
     *  still in the session and process group of whoever started it
     */
    pid = fork();

    switch(pid) {
        case -1:
            print_error(PEF_EXIT, "fork1 FAILED, errno %d %s", errno, strerror(errno));
            break;
        case 0:
            break;                  // child falls through
        default:
            /* The parent is done: the child (the watcher) stays */
            if(pid_file) {
                write_pid_file(pid);    // the child is the watcher
            }
            _exit(EXIT_SUCCESS);   // parent terminates
    }

    watcher_pid = getpid();

    /*
     *  The watcher leaves the terminal: setsid() makes a session of its own,
     *  with no controlling terminal, and a process group whose leader it is
     */
    sid = setsid(); // become leader of new session
    if (sid < 0) {
        print_error(PEF_EXIT, "setsid() FAILED, errno %d %s", errno, strerror(errno));
    }
}

/***************************************************************************
 *  Is the loop of the yuno blocked? A process that lives is not a yuno that
 *  works: its loop is one thread, and a call that never returns leaves its
 *  connections open and nobody behind them. Its C_YUNO leaves a mark at each
 *  tick (daemon_mark_loop()), and here is where an old one is seen. Said once
 *  for each block; the end of it is said by the yuno, at its next tick.
 *
 *  An old mark is believed at the second look: a machine that was frozen
 *  stops the two processes, and the watcher can wake up first. And not of a
 *  process that a signal or a debugger holds.
 *
 *  Return the milliseconds until the next look.
 ***************************************************************************/
PRIVATE int look_at_the_loop(pid_t pid, const char *process_name)
{
    static uint64_t t_suspect = 0;      // the old mark of the last look
    static uint64_t t_said = 0;         // the old mark already said

    uint64_t t_turn = loop_mark->t_turn;
    uint32_t limit_ms = loop_mark->limit_ms;
    if(t_turn == 0 && limit_ms == LOOP_STARTING) {
        return LOOP_START_LOOK_MS;
    }
    if(t_turn == 0 || limit_ms == 0) {
        t_suspect = 0;
        return LOOP_IDLE_LOOK_MS;
    }
    int look_ms = (int)MIN(limit_ms, LOOP_IDLE_LOOK_MS);
    if(t_turn == t_said) {
        t_suspect = 0;
        return look_ms;
    }

    uint64_t now = time_in_milliseconds_monotonic();
    uint64_t blocked_ms = now > t_turn? now - t_turn : 0;
    if(blocked_ms <= limit_ms) {
        t_suspect = 0;
        return (int)MIN(limit_ms - blocked_ms + 1, LOOP_IDLE_LOOK_MS);
    }

    char state = 0;
    pid_t ppid;
    if(stop_pid_stat(pid, &state, &ppid) && (state == 'T' || state == 't')) {
        t_suspect = 0;
        return look_ms;
    }
    if(t_suspect != t_turn) {
        t_suspect = t_turn;
        return (int)MIN(limit_ms, LOOP_CONFIRM_MS);
    }

    t_said = t_turn;
    BOOL restart = loop_mark->restart? TRUE : FALSE;
    char state_text[2] = {state? state : '?', 0};   // the log has no "%c"
    gobj_log_error(0, 0,
        "gobj",             "%s", __FILE__,
        "function",         "%s", __FUNCTION__,
        "msgset",           "%s", MSGSET_SYSTEM,
        "msg",              "%s", "The event loop of the yuno is blocked",
        "process",          "%s", process_name,
        "blocked_pid",      "%d", (int)pid,
        "state",            "%s", state_text,
        "blocked_ms",       "%ld", (long)blocked_ms,
        "limit_ms",         "%ld", (long)limit_ms,
        "then",             "%s", restart?
            "ended with SIGABRT, a core dump, and launched again" :
            "left as it is (restart_loop_blocked false)",
        NULL
    );
    rotatory_flush(0);  // a child of a later fork is not born with it to write
    if(restart && kill(pid, SIGABRT) < 0) {
        print_error(0, "kill(%d, SIGABRT) FAILED, errno %d %s", (int)pid, errno, strerror(errno));
    }
    return look_ms;
}

/***************************************************************************
 *  Wait for the end of the child, and meanwhile look at its loop. The timer
 *  is no polling: a time without a sign of life is the thing looked for. It
 *  returns with the child ended, or when it cannot be waited for this way:
 *  the caller waits for it anyway.
 ***************************************************************************/
PRIVATE void watch_the_child(pid_t pid, const char *process_name)
{
    if(!loop_mark) {
        return;     // Error already printed
    }
    int pidfd = (int)syscall(SYS_pidfd_open, pid, 0);   // CLOEXEC by itself
    if(pidfd < 0) {
        print_error(0, "pidfd_open() FAILED, errno %d %s: the loop of %s is not watched",
            errno, strerror(errno), process_name
        );
        return;
    }
    while(TRUE) {
        struct pollfd pfd = {.fd = pidfd, .events = POLLIN};
        int ret = poll(&pfd, 1, look_at_the_loop(pid, process_name));
        if(ret > 0) {
            break;
        }
        if(ret < 0 && errno != EINTR) {
            print_error(0, "poll() FAILED, errno %d %s: the loop of %s is not watched",
                errno, strerror(errno), process_name
            );
            break;
        }
    }
    close(pidfd);
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC void daemon_mark_loop(uint32_t limit_ms, BOOL restart)
{
    if(!loop_mark) {
        return;
    }
    loop_mark->limit_ms = limit_ms;
    loop_mark->restart = restart? 1 : 0;
    loop_mark->t_turn = limit_ms > 0? time_in_milliseconds_monotonic() : 0;
}

/***************************************************************************
 *  See ydaemon.h
 ***************************************************************************/
PUBLIC void daemon_mark_stop_asked(void)
{
    if(end_notes) {
        end_notes->stop_asked = 1;
    }
}

/***************************************************************************
 *  Log handler: keep the last ERRORs for the end file, of the yuno and of
 *  its watcher (a blocked loop is said by the watcher). It allocates
 *  nothing: it is called when there is no memory too.
 ***************************************************************************/
PRIVATE int keep_error(void *h, int priority, const char *bf, size_t len)
{
    end_notes_t *notes = h;

    if(end_errors_off) {
        return 0;
    }
    uint32_t n = notes->noted;
    char *msg = notes->errors[n % END_ERRORS].msg;
    char *record = notes->errors[n % END_ERRORS].record;
    snprintf(msg, sizeof(notes->errors[0].msg), "%s", gobj_log_last_message());
    record[0] = 0;
    if(len < sizeof(notes->errors[0].record)) {
        memcpy(record, bf, len);
        record[len] = 0;
    }
    notes->noted = n + 1;
    return 0;
}

/***************************************************************************
 *  Once, in the watcher: the memory that it shares with its children, and
 *  the log handler that all of them are born with
 ***************************************************************************/
PRIVATE void start_end_notes(const char *process_name)
{
    if(empty_string(end_file)) {
        return;
    }
    end_notes = mmap(NULL, sizeof(*end_notes), PROT_READ|PROT_WRITE, MAP_SHARED|MAP_ANONYMOUS, -1, 0);
    if(end_notes == MAP_FAILED) {
        end_notes = NULL;
        print_error(0, "mmap() FAILED, errno %d %s: the end of %s is not written",
            errno, strerror(errno), process_name
        );
        return;
    }
    if(gobj_log_register_handler("last_errors", NULL, keep_error, NULL) < 0 ||
            gobj_log_add_handler("last_errors", "last_errors", LOG_OPT_UP_ERROR, end_notes) < 0) {
        print_error(0, "No log handler: the end file of %s will have no errors", process_name);
    }
}

/***************************************************************************
 *  One ERROR for the end file: what the yuno logged, without what every
 *  record has of its process, its secrets masked, and THEN its long texts
 *  cut (check-yunos shows it to users that cannot read the logs). New json,
 *  or NULL when there is nothing to say.
 ***************************************************************************/
PRIVATE json_t *end_error(const char *msg, const char *record)
{
    static const char *of_the_process[] = {
        "node_uuid", "process", "hostname", "pid",
        "max_system_memory", "cur_system_memory", "gobj_full_name", "gobj_short_name", NULL
    };

    json_t *jn_logged = json_loads(record, 0, NULL);
    if(!json_is_object(jn_logged)) {
        JSON_DECREF(jn_logged)
        jn_logged = empty_string(msg)? NULL : json_pack("{s:s}", "msg", msg);
    }
    json_t *jn_record = json_mask_secrets(jn_logged);
    JSON_DECREF(jn_logged)
    for(int i = 0; of_the_process[i]; i++) {
        json_object_del(jn_record, of_the_process[i]);
    }
    const char *key; json_t *jn_value; void *n;
    json_object_foreach_safe(jn_record, n, key, jn_value) {
        const char *text = json_string_value(jn_value);
        if(text && strlen(text) > END_VALUE_SIZE) {
            json_object_set_new(jn_record, key,
                json_stringn(text, (size_t)utf8_prefix_len(text, END_VALUE_SIZE))
            );
        }
    }
    return jn_record;
}

/***************************************************************************
 *  How the child ended, in the end file: whole or not at all (written aside
 *  and renamed). `end` is one of
 *      "stopped"   somebody asked for it, to the watcher or to the yuno
 *      "killed"    a signal ended it: a crash, or the OOM killer
 *      "exited"    it ended by itself, with its exit code
 *  The errors go only with the last two: the ones of a yuno that somebody
 *  stopped say nothing of its end.
 ***************************************************************************/
PRIVATE void write_end_file(pid_t pid, int status)
{
    if(!end_notes) {
        return;
    }

    int signal = WIFSIGNALED(status)? WTERMSIG(status) : 0;
    int code = WIFEXITED(status)? (int)(int8_t)(WEXITSTATUS(status)) : 0;
    const char *end = "exited";
    if(stop_requested) {
        end = "stopped";
    } else if(signal) {
        end = "killed";
    } else if(end_notes->stop_asked) {
        end = "stopped";
    }
    relaunch_written = !stop_requested && (signal || code);

    json_t *jn_errors = json_array();
    if(strcmp(end, "stopped") != 0) {
        uint32_t noted = end_notes->noted;
        for(uint32_t n = noted > END_ERRORS? noted - END_ERRORS : 0; n < noted; n++) {
            /*
             *  A child that crashed can have left anything in them
             */
            char *msg = end_notes->errors[n % END_ERRORS].msg;
            char *record = end_notes->errors[n % END_ERRORS].record;
            msg[sizeof(end_notes->errors[0].msg) - 1] = 0;
            record[sizeof(end_notes->errors[0].record) - 1] = 0;
            json_t *jn_error = end_error(msg, record);
            if(jn_error) {
                json_array_append_new(jn_errors, jn_error);
            }
        }
    }
    json_t *jn_end = json_pack("{s:s, s:I, s:i, s:i, s:i, s:b, s:i, s:o}",
        "end", end,
        "end_at", (json_int_t)time(NULL),
        "pid", (int)pid,
        "exit_code", code,
        "signal", signal,
        "relaunch", relaunch_written,
        "relaunch_times", relaunch_times,
        "errors", jn_errors
    );
    if(!jn_end) {
        print_error(0, "json_pack() FAILED: the end of pid %d is not written", (int)pid);
        return;
    }

    char tmp[PATH_MAX + 8];
    snprintf(tmp, sizeof(tmp), "%s.tmp", end_file);
    int fd = open(tmp, O_WRONLY|O_CREAT|O_TRUNC|O_NOFOLLOW|O_CLOEXEC, 0640);
    if(fd < 0) {
        print_error(0, "Cannot create the end file %s, errno %d %s", tmp, errno, strerror(errno));
        JSON_DECREF(jn_end)
        return;
    }
    int ret = json_dumpfd(jn_end, fd, JSON_INDENT(4));
    JSON_DECREF(jn_end)
    if(close(fd) < 0 || ret < 0) {
        print_error(0, "Cannot write the end file %s, errno %d %s", tmp, errno, strerror(errno));
        unlink(tmp);
        return;
    }
    if(rename(tmp, end_file) < 0) {
        print_error(0, "Cannot rename the end file to %s, errno %d %s", end_file, errno, strerror(errno));
        unlink(tmp);
    }
}

/***************************************************************************
 *  Second fork
 ***************************************************************************/
PRIVATE int relauncher(
    void (*process) (
        const char *process_name,
        const char *work_dir,
        const char *domain_dir,
        void (*cleaning_fn)(void)
    ),
    const char *process_name,
    const char *work_dir,
    const char *domain_dir,
    void (*cleaning_fn)(void)
) {
    if(debug) {
        print_error(0, "Relaunches %d times, process %s, pid %d",
            relaunch_times,
            process_name,
            getpid()
        );
    }

    /*
     *  The second fork: the child runs the yuno, the parent (the watcher)
     *  waits for it and says whether to relaunch it. The child is not the
     *  leader of the session the watcher made, so it can never get a
     *  controlling terminal back. A stop that came before the first one
     *  launches nothing: nobody would stop that child.
     *
     *  The yuno's signals are blocked across the fork: one that comes for
     *  the child before it restores its signals is pending, and not taken
     *  by the watcher's dispositions it is born with; and a SIGQUIT for the
     *  watcher in that time waits too: before the look at the stop it
     *  launches nothing, after it it reaches the handler once child_pid is
     *  set, and the handler passes it to the child.
     */
    sigset_t watcher_mask;
    BOOL blocked = TRUE;
    if(sigprocmask(SIG_BLOCK, &yuno_set, &watcher_mask) < 0) {
        print_error(0, "sigprocmask(SIG_BLOCK) FAILED, errno %d %s", errno, strerror(errno));
        blocked = FALSE;
    }
    sigset_t pending;
    sigemptyset(&pending);
    if(blocked && sigpending(&pending) < 0) {
        print_error(0, "sigpending() FAILED, errno %d %s", errno, strerror(errno));
        sigemptyset(&pending);
    }
    if(stop_requested || sigismember(&pending, SIGQUIT)) {
        if(blocked && sigprocmask(SIG_SETMASK, &watcher_mask, NULL) < 0) {
            print_error(0, "sigprocmask(SIG_SETMASK) FAILED, errno %d %s", errno, strerror(errno));
        }
        return 1;   // a pending SIGQUIT reaches the handler as the mask is restored
    }
    uint64_t stable_timer = start_msectimer(RELAUNCH_STABLE_MS);
    if(loop_mark) {
        loop_mark->t_turn = 0;  // the one of the last child
        loop_mark->limit_ms = LOOP_STARTING;
    }
    if(end_notes) {
        end_notes->stop_asked = 0;
        end_notes->noted = 0;
    }
    pid_t pid = fork();
    if(debug) {
        print_error(0, "fork return pid %d, process %s, pid %d",
            pid,
            process_name,
            getpid()
        );
    }

    if (pid < 0) {
        print_error(PEF_EXIT, "fork2 FAILED, errno %d %s", errno, strerror(errno));
        return 1;
    } else if (pid > 0) {
        /*------------------------*
         *  we are the parent
         *------------------------*/
        child_pid = pid;    // with SIGQUIT blocked: from here a stop is passed to the child
        if(blocked && sigprocmask(SIG_SETMASK, &watcher_mask, NULL) < 0) {
            print_error(0, "sigprocmask(SIG_SETMASK) FAILED, errno %d %s", errno, strerror(errno));
        }
        if(!blocked && stop_requested) {
            /*
             *  Not blocked (sigprocmask() failed, said): a stop that came
             *  before child_pid was set reached only the handler
             */
            if(kill(pid, SIGQUIT) < 0) {
                print_error(0, "kill(%d, SIGQUIT) FAILED, errno %d %s", (int)pid, errno, strerror(errno));
            }
        }

        /*
         *  Its end is waited for without reaping it, so child_pid never names
         *  a pid that may be another process by now: until the waitpid() the
         *  child is a zombie, and a stop passed to it does nothing
         */
        watch_the_child(pid, process_name);
        siginfo_t info;
        while(waitid(P_PID, (id_t)pid, &info, WEXITED|WNOWAIT) < 0) {
            if(errno != EINTR) {
                print_error(PEF_EXIT,
                    "waitid() failed, errno %d %s", errno, strerror(errno)
                );
                break;
            }
        }
        child_pid = 0;
        int status = 0;
        if(waitpid(pid, &status, 0) == -1) {
            print_error(PEF_EXIT,
                "waitpid() failed, errno %d %s", errno, strerror(errno)
            );
        }
        child_lived_long = test_msectimer(stable_timer);
        exit_code = 0;
        signal_code = 0;
        if(debug) {
            print_error(0, "waitpid() return status %d", status);
        }
        child_ended = pid;
        child_status = status;
        write_end_file(pid, status);

        if(stop_requested) {
            return 1;   // stopped: whatever its end, not relaunched
        }

        if(WIFSIGNALED(status)) {
            /*
             *  Every signal is relaunched, SIGKILL too: it is what the OOM
             *  killer sends. Who kills a yuno on purpose stops its watcher
             *  first (SIGQUIT). Up to 7.34.21 a SIGKILL was taken for a kill
             *  on purpose, and a yuno that the OOM killer ended stayed down.
             */
            signal_code = (int)(int8_t)(WTERMSIG(status));
            if(debug) {
                print_error(0, "Process child signalized with signal %d, process %s, pid %d",
                    signal_code,
                    process_name,
                    getpid()
                );
            }
            return -1; // relaunch

        } else if(WIFEXITED(status)) {
            exit_code = (int)(int8_t)(WEXITSTATUS(status));
            if(debug) {
                print_error(0, "Process child exiting with code %d, process %s, pid %d",
                    exit_code,
                    process_name,
                    getpid()
                );
            }
            if(exit_code) {
                // relaunch the child
                return -1;
            }
            return 1;

        } else {
            print_error(0, "Case not implemented, process %s, pid %d, status %d",
                process_name,
                getpid(),
                status
            );
        }
        return -1; // relaunch

    } else {
        /*------------------------*
         *  we are the child
         *  (return 0)
         *------------------------*/
        daemon_restore_signals();

        /* umask 0: the yuno gives every file it makes its mode explicitly */
        clear_umask();

        /* Into the work dir of the yuno */
        if(!empty_string(work_dir)) {
            if(chdir(work_dir) < 0) {
                gobj_log_error(0, 0,
                    "gobj",             "%s", __FILE__,
                    "function",         "%s", __FUNCTION__,
                    "msgset",           "%s", MSGSET_SYSTEM,
                    "msg",              "%s", "chdir() FAILED",
                    "work_dir",         "%s", work_dir,
                    "errno",            "%d", errno,
                    "serror",           "%s", strerror(errno),
                    NULL
                );
            }
        }

        gobj_trace_msg(0, "\n"); // Blank line
        char temp[120];
        snprintf(temp, sizeof(temp), "\n=====> Starting yuno '%s', times: %d, pid: %d\n",
            process_name,
            relaunch_times,
            (int)getpid());
        gobj_trace_msg(0, "%s", temp);

        if(relaunch_times > 0) {
            end_errors_off = TRUE;  // it says the end of the child before
            gobj_log_error(0,0,
                "gobj",             "%s", __FILE__,
                "function",         "%s", __FUNCTION__,
                "msgset",           "%s", MSGSET_SYSTEM,
                "msg",              "%s", "Daemon relaunched",
                "process",          "%s", process_name,
                "pid",              "%d", (int)getpid(),
                "relaunch_times",   "%d", relaunch_times,
                "relaunch_wait",    "%d", relaunch_wait,
                "signal_code",      "%d", signal_code,
                "exit_code",        "%d", exit_code,
                NULL
            );
            end_errors_off = FALSE;
        } else {
            gobj_log_debug(0,0,
                "gobj",             "%s", __FILE__,
                "function",         "%s", __FUNCTION__,
                "msgset",           "%s", MSGSET_INFO,
                "msg",              "%s", "Daemon started",
                "process",          "%s", process_name,
                "pid",              "%d", (int)getpid(),
                "relaunch_times",   "%d", relaunch_times,
                NULL
            );
        }

        process(process_name, work_dir, domain_dir, cleaning_fn);
        if(debug) {
            gobj_log_debug(0,0,
                "gobj",             "%s", __FILE__,
                "function",         "%s", __FUNCTION__,
                "msgset",           "%s", MSGSET_INFO,
                "msg",              "%s", "*process* returned",
                "process",          "%s", process_name,
                "pid",              "%d", (int)getpid(),
                "relaunch_times",   "%d", relaunch_times,
                NULL
            );
        }
        return 0;
    }
}

/***************************************************************************
 *  The wait before a relaunch, cut short by a SIGQUIT whenever it comes.
 *  SIGQUIT is blocked BEFORE the stop is looked at, and the wait takes it
 *  from the pending set (sigtimedwait), so one that arrives after the look
 *  ends the wait at once. The wait was a sleep(): a SIGQUIT that came
 *  after the child ended and before the sleep() found nobody to wake, and
 *  the whole wait ran -- 2 s up to 7.29.3; once the wait could grow to a
 *  minute, past systemd's TimeoutStopSec, or --stop's own wait, and into a
 *  SIGKILL. One left pending when the wait ends is delivered to the
 *  handler as the mask is restored.
 ***************************************************************************/
PRIVATE void wait_to_relaunch(int seconds)
{
    sigset_t quit_set;
    sigset_t old_set;
    sigemptyset(&quit_set);
    sigaddset(&quit_set, SIGQUIT);
    if(sigprocmask(SIG_BLOCK, &quit_set, &old_set) < 0) {
        int err = errno;
        print_error(0, "sigprocmask(SIG_BLOCK) FAILED, errno %d %s", err, strerror(err));
        if(!stop_requested) {
            sleep((unsigned)seconds);
        }
        return;
    }

    uint64_t wait_timer = start_msectimer((uint64_t)seconds * 1000);
    while(!stop_requested && !test_msectimer(wait_timer)) {
        uint64_t now = time_in_milliseconds_monotonic();
        uint64_t left_ms = (wait_timer > now)? wait_timer - now : 0;
        struct timespec ts = {
            .tv_sec = (time_t)(left_ms / 1000),
            .tv_nsec = (long)((left_ms % 1000) * 1000000)
        };
        int sig = sigtimedwait(&quit_set, NULL, &ts);
        if(sig == SIGQUIT) {
            stop_requested = 1;
        } else if(sig < 0 && errno != EAGAIN && errno != EINTR) {
            int err = errno;
            print_error(0, "sigtimedwait() FAILED, errno %d %s", err, strerror(err));
            break;
        }
    }

    if(sigprocmask(SIG_SETMASK, &old_set, NULL) < 0) {
        int err = errno;
        print_error(0, "sigprocmask(SIG_SETMASK) FAILED, errno %d %s", err, strerror(err));
    }
}

/***************************************************************************
 *
 ***************************************************************************/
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
)
{
    int ret;

    loop_mark = mmap(NULL, sizeof(*loop_mark), PROT_READ|PROT_WRITE, MAP_SHARED|MAP_ANONYMOUS, -1, 0);
    if(loop_mark == MAP_FAILED) {
        loop_mark = NULL;
        print_error(0, "mmap() FAILED, errno %d %s: the loop of %s is not watched",
            errno, strerror(errno), process_name
        );
    }

    daemon_catch_signals();
    continue_as_daemon(work_dir, process_name);
    start_end_notes(process_name);
    while((ret=relauncher(process, process_name, work_dir, domain_dir, cleaning_fn))<0) {
        // relauncher() < 0: the yuno ended in a way that asks for it again
        relaunch_times++;
        if(relaunch_wait == 0 || child_lived_long) {
            relaunch_wait = RELAUNCH_WAIT_FIRST_S;
        } else if(relaunch_wait < RELAUNCH_WAIT_MAX_S) {
            relaunch_wait *= 2;
            if(relaunch_wait > RELAUNCH_WAIT_MAX_S) {
                relaunch_wait = RELAUNCH_WAIT_MAX_S;
            }
            print_error(0,
                "%s ended again within %d s of its start (signal %d, exit code %d): "
                "relaunched in %d s, pid %d",
                process_name,
                RELAUNCH_STABLE_MS/1000,
                signal_code,
                exit_code,
                relaunch_wait,
                getpid()
            );
        }
        wait_to_relaunch(relaunch_wait);
        if(stop_requested) {
            ret = 1;    // stopped while waiting to relaunch
            break;
        }
    }
    if(ret==1) { // the watcher returns 1
        if(relaunch_written) {
            relaunch_times--;   // a stop came before that relaunch
            write_end_file(child_ended, child_status);
        }
        if(debug) {
            print_error(0, "Watcher exiting, process %s, pid %d",
                process_name,
                getpid()
            );
        }
        // parent doesn't return
        _exit(0);
    }
    if(debug) {
        print_error(0, "relauncher returning, process %s, pid %d",
            process_name,
            getpid()
        );
    }
    return 0;
}

/***************************************************************************
 *  Stop the daemon: every process of its name started as it (argv[0]: the
 *  watcher and its child, not a script of the same name) is asked to end
 *  (SIGQUIT), the watchers first: a watcher notes it and
 *  does not relaunch its child, whatever its end; the child shuts down in
 *  order and exits, and its watcher with it. They are given STOP_WAIT_MS to
 *  be gone. Then every process of the name still there is killed --
 *  collected again, so a child relaunched meanwhile is not left an orphan.
 *  A process of another user is not taken, unless the stop runs as root.
 *  Each signal is checked and said when it fails. Return 0 when every
 *  process of the name is gone or killed, -1
 *  if one could not be signalled, or could not be told the daemon or not
 *  (its cmdline unreadable), or the list could not grow (no memory).
 *
 *  comm and argv[0] are whatever a process's starter chose: anybody can
 *  make processes that look like the daemon. So the list has no fixed
 *  size: a fixed 64 (0db20a63d) let 64 look-alikes, listed first, push the
 *  real daemon out of it, and it was left up.
 *
 *  Up to 7.25.21 each was killed 1 s after its SIGQUIT, one after the
 *  other. Up to 7.25.22 kill() was not checked (EPERM waited 10 s, said
 *  "killed" and exited 0), and an agent that crashed in its stop was
 *  relaunched by its watcher and left alive.
 ***************************************************************************/
#define STOP_WAIT_MS    (10*1000)

typedef struct {
    pid_t *pids;    // gbmem, grown as needed
    int n;
    int size;
    BOOL failed;    // a process not taken, that may be the daemon (said)
    int others;     // look-alikes of another user, not taken
    pid_t other_pid;    // the first of them
    uid_t other_uid;
    int unreadable;     // processes whose name cannot be read (/proc with hidepid=1)
    pid_t unreadable_pid;   // the first of them
} stop_pids_t;

PRIVATE int linux_search_process(
    const char *process_name,
    void (*cb)(void *self, const char *name, pid_t pid),
    void *self,
    int *unreadable,
    pid_t *unreadable_pid
);

/*
 *  The program a process was started as: the base name of its argv[0]
 *  (/proc/<pid>/cmdline, readable whoever owns the process). A script's
 *  argv[0] is its interpreter (/bin/sh), while its comm is the script's
 *  name; the daemon's is its own, and stays so when its binary is renamed
 *  or replaced on disk (the watcher and its child fork, they do not exec).
 *  0 when read (an empty cmdline, a zombie's, gives an empty name), -1
 *  when the process is gone (ENOENT, ESRCH), -2 when it cannot be read
 *  for another reason (errno set).
 */
PRIVATE int stop_argv0_of(pid_t pid, char *bf, size_t bfsize)
{
    char path[PATH_MAX];
    char cmdline[PATH_MAX];
    snprintf(path, sizeof(path), "/proc/%d/cmdline", (int)pid);
    int fd = open(path, O_RDONLY|O_CLOEXEC);
    if(fd < 0) {
        return (errno == ENOENT || errno == ESRCH)? -1 : -2;
    }
    ssize_t n = read(fd, cmdline, sizeof(cmdline) - 1);
    int err = errno;
    close(fd);
    if(n < 0) {
        errno = err;
        return (err == ENOENT || err == ESRCH)? -1 : -2;
    }
    cmdline[n] = 0;     // argv[0] ends at the first NUL
    const char *base = strrchr(cmdline, '/');
    base = base? base + 1 : cmdline;
    snprintf(bf, bfsize, "%s", base);
    return 0;
}

/*
 *  The fields of /proc/<pid>/stat after the command: its state and its
 *  parent. FALSE when it is gone.
 */
PRIVATE BOOL stop_pid_stat(pid_t pid, char *state, pid_t *ppid)
{
    char path[PATH_MAX];
    char bf[512];
    snprintf(path, sizeof(path), "/proc/%d/stat", (int)pid);
    int fd = open(path, O_RDONLY|O_CLOEXEC);
    if(fd < 0) {
        return FALSE;
    }
    ssize_t n = read(fd, bf, sizeof(bf) - 1);
    close(fd);
    if(n <= 0) {
        return FALSE;
    }
    bf[n] = 0;
    const char *p = strrchr(bf, ')');
    int pp = 0;
    if(!p || sscanf(p + 1, " %c %d", state, &pp) != 2) {
        return FALSE;
    }
    *ppid = (pid_t)pp;
    return TRUE;
}

/*
 *  Gone: it does not exist, or it is a zombie (dead, its parent has not
 *  reaped it yet)
 */
PRIVATE BOOL stop_pid_is_gone(pid_t pid)
{
    if(kill(pid, 0) < 0 && errno == ESRCH) {
        return TRUE;
    }
    char state;
    pid_t ppid;
    if(!stop_pid_stat(pid, &state, &ppid)) {
        return TRUE;
    }
    return (state == 'Z')? TRUE : FALSE;
}

PRIVATE void collect_proc(void *self, const char *name, pid_t pid)
{
    stop_pids_t *stop = self;
    if(pid == getpid() || pid <= 0) {
        return; // I am the killer
    }
    /*
     *  Only a process started as the name: the SysV script
     *  /etc/init.d/yuneta_agent (root's) has the comm of the daemon and is
     *  not it. Up to 7.25.22 every process of the comm was signalled, and
     *  the script that ran the --stop was one of them (EPERM). The comm is
     *  cut at 15 bytes, so is the comparison of a name that long.
     *  Not /proc/<pid>/exe (as in a8e6dd30d): another user's cannot be read,
     *  so its agent was left alone and --stop said 0; and a daemon whose
     *  binary was renamed (*.bak-pre-<version>) was taken for another one.
     */
    size_t namelen = strcspn(name, "\n");
    char argv0[PATH_MAX];
    int r = stop_argv0_of(pid, argv0, sizeof(argv0));
    if(r == -1) {
        return; // gone meanwhile
    }
    if(r < 0) {
        print_error(0, "--stop: cannot read the cmdline of %.*s pid %d (errno %d %s): not known if it is the daemon",
            (int)namelen, name, (int)pid, errno, strerror(errno)
        );
        stop->failed = TRUE;
        return;
    }
    if(!argv0[0]) {
        if(stop_pid_is_gone(pid)) {
            return; // a zombie: dead already
        }
        // alive with no cmdline (in the middle of an exec): taken, as by its comm
    } else {
        BOOL same;
        if(namelen < 15) {
            same = (strlen(argv0) == namelen && strncmp(argv0, name, namelen) == 0);
        } else {
            same = (strncmp(argv0, name, 15) == 0);
        }
        if(!same) {
            return; // another program with the same comm (a script)
        }
    }
    /*
     *  Only a process of my own user, unless I am root: comm and argv[0]
     *  are whatever a starter chose, and another user's look-alike cannot
     *  be signalled (EPERM). In 7.30.18 it made --stop exit 1.
     */
    uid_t euid = geteuid();
    if(euid != 0) {
        char proc_path[PATH_MAX];
        struct stat st;
        snprintf(proc_path, sizeof(proc_path), "/proc/%d", (int)pid);
        if(stat(proc_path, &st) < 0) {
            if(errno == ENOENT || errno == ESRCH) {
                return; // gone meanwhile
            }
            print_error(0, "--stop: cannot stat %.*s pid %d (errno %d %s): not known if it is the daemon",
                (int)namelen, name, (int)pid, errno, strerror(errno)
            );
            stop->failed = TRUE;
            return;
        }
        if(st.st_uid != euid) {
            if(stop->others++ == 0) {
                stop->other_pid = pid;
                stop->other_uid = st.st_uid;
            }
            return; // another user's: said by daemon_shutdown() when it is all there is
        }
    }
    if(stop->n >= stop->size) {
        int size = stop->size? stop->size * 2 : 16;
        pid_t *pids = gbmem_realloc(stop->pids, (size_t)size * sizeof(pid_t));
        if(!pids) {
            print_error(0, "--stop: no memory for the list of processes, %.*s pid %d left alone",
                (int)namelen, name, (int)pid
            );
            stop->failed = TRUE;
            return;
        }
        stop->pids = pids;
        stop->size = size;
    }
    stop->pids[stop->n++] = pid;
}

/*
 *  A watcher: its parent is not a process of the name (a child's parent is
 *  its watcher)
 */
PRIVATE BOOL stop_pid_is_watcher(stop_pids_t *stop, pid_t pid)
{
    char state;
    pid_t ppid;
    if(!stop_pid_stat(pid, &state, &ppid)) {
        return FALSE;
    }
    for(int i = 0; i < stop->n; i++) {
        if(stop->pids[i] == ppid) {
            return FALSE;
        }
    }
    return TRUE;
}

PRIVATE int stop_signal(const char *process_name, pid_t pid, int sig)
{
    if(kill(pid, sig) < 0) {
        if(errno == ESRCH) {
            return 0;   // gone meanwhile
        }
        int err = errno;
        if(stop_pid_is_gone(pid)) {
            return 0;   // a zombie of another user: refused, and dead already
        }
        print_error(0, "--stop: cannot signal %s pid %d (%s): errno %d %s",
            process_name, (int)pid, sig == SIGKILL? "SIGKILL" : "SIGQUIT",
            err, strerror(err)
        );
        return -1;
    }
    return 0;
}

PUBLIC int daemon_shutdown(const char *process_name)
{
    int ret = 0;
    stop_pids_t stop = {0};
    linux_search_process(process_name, collect_proc, &stop, &stop.unreadable, &stop.unreadable_pid);
    if(stop.failed) {
        ret = -1;   // Error already printed
    }
    if(stop.n == 0 && stop.others > 0) {
        /*
         *  Nothing of mine to stop, and the name runs as another user: in
         *  7.30.19 --stop said nothing and exited 0, and the --start after it
         *  launched a second daemon beside that user's one
         */
        print_error(0, "--stop: %s not stopped: %d process(es) of the name run as another user (pid %d, uid %d), not mine to stop: run --stop as that user or as root",
            process_name, stop.others, (int)stop.other_pid, (int)stop.other_uid
        );
        ret = -1;
    } else if(stop.n == 0 && stop.unreadable > 0) {
        /*
         *  Nothing of mine to stop, and the name of other users' processes
         *  cannot be read (/proc mounted with hidepid=1): in 7.30.20 --stop
         *  said nothing and exited 0, whether the daemon ran or not
         */
        print_error(0, "--stop: %s: not known if it runs: the name of %d process(es) of other users cannot be read (pid %d: /proc mounted with hidepid?): run --stop as root",
            process_name, stop.unreadable, (int)stop.unreadable_pid
        );
        ret = -1;
    }

    /*
     *  The watchers first (they then do not relaunch), then their children
     *  (soft exit, let them delete the pid file). One that cannot be
     *  signalled is not waited for.
     */
    size_t sz = (size_t)(stop.n + 1);
    BOOL *watcher = gbmem_malloc(sz * sizeof(BOOL));
    pid_t *refused = gbmem_malloc(sz * sizeof(pid_t));
    if(!watcher || !refused) {
        print_error(0, "--stop: no memory: %s not stopped", process_name);
        GBMEM_FREE(watcher);
        GBMEM_FREE(refused);
        GBMEM_FREE(stop.pids);
        return -1;
    }
    for(int i = 0; i < stop.n; i++) {
        watcher[i] = stop_pid_is_watcher(&stop, stop.pids[i]);
        refused[i] = 0;
    }
    for(int pass = 0; pass < 2; pass++) {
        for(int i = 0; i < stop.n; i++) {
            if(!stop.pids[i] || watcher[i] != (pass == 0)) {
                continue;
            }
            if(stop_signal(process_name, stop.pids[i], SIGQUIT) < 0) {
                ret = -1;
                refused[i] = stop.pids[i];
                stop.pids[i] = 0;
            }
        }
    }

    uint64_t wait_until = start_msectimer(STOP_WAIT_MS);
    while(TRUE) {
        int alive = 0;
        for(int i = 0; i < stop.n; i++) {
            if(stop.pids[i] && stop_pid_is_gone(stop.pids[i])) {
                stop.pids[i] = 0;
            }
            if(stop.pids[i]) {
                alive++;
            }
        }
        if(!alive || test_msectimer(wait_until)) {
            break;
        }
        usleep(100*1000);
    }

    /*
     *  What is left of the name now, collected again: a child relaunched
     *  while the stop ran is not in the first list
     */
    stop_pids_t left = {0};
    search_process(process_name, collect_proc, &left);
    if(left.failed) {
        ret = -1;   // Error already printed
    }
    for(int i = 0; i < left.n; i++) {
        if(stop_pid_is_gone(left.pids[i])) {
            continue;
        }
        BOOL first = FALSE;
        BOOL was_refused = FALSE;
        for(int j = 0; j < stop.n; j++) {
            if(stop.pids[j] == left.pids[i]) {
                first = TRUE;
            }
            if(refused[j] == left.pids[i]) {
                was_refused = TRUE;
            }
        }
        if(was_refused) {
            continue;   // said already
        }
        if(stop_signal(process_name, left.pids[i], SIGKILL) < 0) {
            ret = -1;
            continue;
        }
        print_error(0, "--stop: %s pid %d %s: killed (SIGKILL)",
            process_name, (int)left.pids[i],
            first? "still alive after the wait" : "started while the stop ran"
        );
    }
    GBMEM_FREE(watcher);
    GBMEM_FREE(refused);
    GBMEM_FREE(stop.pids);
    GBMEM_FREE(left.pids);
    return ret;
}

/***************************************************************************
 *  Search process by his name and exec
 *  Return number of processes found.
 ***************************************************************************/
PRIVATE int linux_search_process(
    const char *process_name,
    void (*cb)(void *self, const char *name, pid_t pid),
    void *self,
    int *unreadable,        // out, may be NULL: comm files that cannot be read
    pid_t *unreadable_pid   // out: the pid of the first of them
)
{
    int found = 0;
    pid_t pid;
    glob_t pglob;
    char *procname, *readbuf;
    int buflen = (int)strlen(process_name) + 2;
    unsigned i;

    /* Get a list of all comm files. man 5 proc */
    if (glob("/proc/*/comm", 0, NULL, &pglob) != 0) {
        return 0;
    }

    /* The comm files include trailing newlines, so... */
    procname = gbmem_malloc(buflen);
    if(!procname) {
        // Error already logged
        globfree(&pglob);
        return 0;
    }
    strcpy(procname, process_name);
    procname[buflen - 2] = '\n';
    procname[buflen - 1] = 0;

    /* readbuff will hold the contents of the comm files. */
    readbuf = gbmem_malloc(buflen);
    if(!readbuf) {
        // Error already logged
        gbmem_free(procname);
        globfree(&pglob);
        return 0;
    }

    for (i = 0; i < pglob.gl_pathc; ++i) {
        FILE *comm;
        char *ret;

        /* Read the contents of the file. */
        if ((comm = fopen(pglob.gl_pathv[i], "r")) == NULL) {
            continue;
        }
        ret = fgets(readbuf, buflen, comm);
        fclose(comm);
        if (ret == NULL) {
            continue;
        }

        /*
         *  If comm matches our process name, extract the process ID from the
         *  path, convert it to a pid_t, and call callback function.
        */
        int n = strlen(procname);
        if(n > 15) {
            n = 15;
        }
        if (strncmp(readbuf, procname, n) == 0) {
            pid = (pid_t)atoi(pglob.gl_pathv[i] + strlen("/proc/"));
            if(cb) {
                cb(self, procname, pid);
            }
            found ++;
        }
    }

    /* Clean up. */
    gbmem_free(procname);
    gbmem_free(readbuf);
    globfree(&pglob);

    if(unreadable) {
        /*
         *  With /proc mounted hidepid=1 the comm of another user's process
         *  cannot even be stat'ed (EPERM), so the glob above leaves it out:
         *  any of them may be of the name. With hidepid=2 the process is
         *  not listed at all: that cannot be known.
         */
        if(glob("/proc/[0-9]*", GLOB_ONLYDIR, NULL, &pglob) == 0) {
            for(i = 0; i < pglob.gl_pathc; ++i) {
                char comm_path[PATH_MAX];
                if(!build_path(comm_path, sizeof(comm_path), pglob.gl_pathv[i], "comm", NULL)) {
                    continue;   // Error already logged
                }
                if(access(comm_path, R_OK) < 0 && (errno == EACCES || errno == EPERM)) {
                    if((*unreadable)++ == 0) {
                        *unreadable_pid = (pid_t)atoi(pglob.gl_pathv[i] + strlen("/proc/"));
                    }
                }
            }
            globfree(&pglob);
        }
    }

    return found;
}

/***************************************************************************
 *  Search process by his name and exec callback if not null.
 *  Return number of processes found.
 ***************************************************************************/
PUBLIC int search_process(
    const char *process_name,
    void (*cb)(void *self, const char *name, pid_t pid),
    void *self)
{
    return linux_search_process(process_name, cb, self, NULL, NULL);
}

/***************************************************************************
 *  See ydaemon.h. The set of C_YUNO's signalfd (c_yuno.c), of the
 *  watcher's children (relauncher()) and of a yuno from its start
 *  (yuneta_entry_point()): one set, so the three cannot differ.
 ***************************************************************************/
PUBLIC void get_yuno_signal_set(sigset_t *set)
{
    sigemptyset(set);
    sigaddset(set, SIGPIPE);
    sigaddset(set, SIGTERM);
    sigaddset(set, SIGALRM);
    sigaddset(set, SIGQUIT);
    sigaddset(set, SIGINT);
    sigaddset(set, SIGUSR1);
    sigaddset(set, SIGUSR2);
}

/***************************************************************************
 *  Return number relaunch_times
 ***************************************************************************/
PUBLIC int get_relaunch_times(void)
{
    return relaunch_times;
}

/***************************************************************************
 *  Set debug mode
 ***************************************************************************/
PUBLIC int daemon_set_debug_mode(BOOL set)
{
    debug = set?1:0;
    return 0;
}

/***************************************************************************
 *  Get debug mode
 ***************************************************************************/
PUBLIC BOOL daemon_get_debug_mode(void)
{
    return debug;
}

/***************************************************************************
 *  See ydaemon.h
 ***************************************************************************/
PUBLIC void daemon_set_pid_file(const char *path)
{
    pid_file = (path && *path)? path : NULL;
}

/***************************************************************************
 *  See ydaemon.h
 ***************************************************************************/
PUBLIC int daemon_set_end_file(const char *path)
{
    end_file[0] = 0;
    if(empty_string(path)) {
        return 0;
    }
    if(strlen(path) >= sizeof(end_file)) {
        print_error(0, "end file path too long: %s", path);
        return -1;
    }
    snprintf(end_file, sizeof(end_file), "%s", path);
    return 0;
}

/***************************************************************************
 *  Get debug mode
 ***************************************************************************/
PUBLIC int get_watcher_pid(void)
{
    return watcher_pid;
}

#endif /* __linux__ */
