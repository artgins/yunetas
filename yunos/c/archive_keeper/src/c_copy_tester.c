/***********************************************************************
 *          c_copy_tester.c
 *          Copy_tester GClass.
 *
 *          Test that the copies of a keeper can be restored, one at a time
 *
 *          The work is of tr2restore, the program that a person restores a
 *          copy with, in another process: a restore, and the read of a whole
 *          store, stop the loop that does them. `tr2restore --test` restores
 *          the copy in `tests_directory`, compares its bytes with the ones of
 *          the copy, reads every record of the store, and removes it. It says
 *          the result in its stdout, a json, and goes behind the others for
 *          the processor and for the disk.
 *
 *          A child of C_COPY_KEEPER, that knows which copy must be tested:
 *
 *          - EV_TEST_COPY: {"source", "copy_id", "path"}. The ones that come
 *            while a test is on wait for their turn.
 *          - EV_COPY_TESTED, published for each one: {"source", "copy_id",
 *            "path", "result", "error"}. result: "good", "encrypted", "bad"
 *            or "not_done", as tr2restore says them. A program that did not
 *            say one (it was killed, it is not there) is "not_done". So is
 *            the one of a copy that was removed in the middle: what failed
 *            there says nothing of it.
 *
 *          A test that takes more than `timeout` is killed, and it is
 *          "not_done": the others wait for it.
 *
 *          At play, the same program removes what a test that was cut left.
 *          A pause or a stop kills the test that is on, and forgets the ones
 *          that wait, with no answer.
 *
 *          Copyright (c) 2026-2027, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <stdio.h>
#include <limits.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/syscall.h>

#include "c_copy_tester.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define KILL_MS         1000        // a killed program can be waiting for the disk
#define KILL_LOOK_MS    10
#define UNKILLED_S      3600        // the log says again that a killed program does not end
#define SAID_SIZE       (64*1024)   // of the result
#define LOG_TAIL_SIZE   1024        // of its log, for the log of this yuno

extern char **environ;

/***************************************************************************
 *              Structures
 ***************************************************************************/

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE void kill_and_wait(hgobj gobj);
PRIVATE void kill_program(hgobj gobj);
PRIVATE void close_program(hgobj gobj);
PRIVATE void post_test_next(hgobj gobj);

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
PRIVATE json_t *cmd_help(hgobj gobj, const char *cmd, json_t *kw, hgobj src);

PRIVATE sdata_desc_t pm_help[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "cmd",          0,              0,          "command about you want help."),
SDATAPM (DTP_INTEGER,   "level",        0,              0,          "command search level in childs"),
SDATA_END()
};

PRIVATE const char *a_help[] = {"h", "?", 0};

PRIVATE sdata_desc_t command_table[] = {
/*-CMD---type-----------name----------------alias---------------items-----------json_fn---------description---------- */
SDATACM (DTP_SCHEMA,    "help",             a_help,             pm_help,        cmd_help,       "Command's help"),
SDATA_END()
};

/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type--------name----------------flag----------------default-----description---------- */
SDATA (DTP_STRING,  "tests_directory",  SDF_RD,             "",         "Absolute directory where the copies are restored. It exists"),
SDATA (DTP_STRING,  "tr2restore_path",  SDF_RD,             "/yuneta/bin/tr2restore", "The program that restores a copy"),
SDATA (DTP_INTEGER, "min_free_percent", SDF_RD,             "10",       "Percent of the disk that must be free with a copy restored"),
SDATA (DTP_INTEGER, "timeout",          SDF_RD,             "86400",    "Seconds that a test can take: then its program is killed. 0: no limit"),
SDATA (DTP_POINTER, "subscriber",       0,                  0,          "Subscriber of output-events"),
SDATA (DTP_POINTER, "user_data",        0,                  0,          "user data"),
SDATA (DTP_POINTER, "user_data2",       0,                  0,          "more user data"),
SDATA_END()
};

/*---------------------------------------------*
 *      GClass trace levels
 *---------------------------------------------*/
enum {
    TRACE_TESTS     = 0x0001,
};
PRIVATE const trace_level_t s_user_trace_level[16] = {
{"tests",           "Trace the tests of the copies: the program and what it says"},
{0, 0},
};

/*---------------------------------------------*
 *      GClass authz levels
 *---------------------------------------------*/
PRIVATE sdata_desc_t authz_table[] = {
/*-AUTHZ-type-----------name----------------flag----alias---items---------------description-----*/
SDATA_END()
};

/*---------------------------------------------*
 *              Private data
 *---------------------------------------------*/
typedef struct _PRIVATE_DATA {
    json_t *jn_waiting;         // the kw of each EV_TEST_COPY that waits
    json_t *jn_testing;         // the one that is on. A null: the removal of what was left, at play
    BOOL next_posted;
    pid_t pid;                  // -1: no program is on
    int pidfd;
    int said;                   // the stdout of the program, a file of the memory
    int logs;                   // its stderr, another one
    yev_event_h yev_program;
    hgobj timer;                // the time of a test
    BOOL timed_out;
} PRIVATE_DATA;





                    /******************************
                     *      Framework Methods
                     ******************************/




/***************************************************************************
 *      Framework Method create
 ***************************************************************************/
PRIVATE void mt_create(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->pid = -1;
    priv->pidfd = -1;
    priv->said = -1;
    priv->logs = -1;
    priv->jn_waiting = json_array();
    priv->timer = gobj_create_pure_child(gobj_name(gobj), C_TIMER, 0, gobj);

    /*
     *  CHILD subscription model
     */
    hgobj subscriber = (hgobj)gobj_read_pointer_attr(gobj, "subscriber");
    if(!subscriber) {
        subscriber = gobj_parent(gobj);
    }
    gobj_subscribe_event(gobj, NULL, NULL, subscriber);
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    kill_program(gobj);
    close_program(gobj);
    EXEC_AND_RESET(yev_destroy_event, priv->yev_program)
    if(priv->pidfd >= 0) {
        close(priv->pidfd);
        priv->pidfd = -1;
    }
    JSON_DECREF(priv->jn_waiting)
    JSON_DECREF(priv->jn_testing)
}

/***************************************************************************
 *      Framework Method start
 ***************************************************************************/
PRIVATE int mt_start(hgobj gobj)
{
    return 0;
}

/***************************************************************************
 *      Framework Method stop
 ***************************************************************************/
PRIVATE int mt_stop(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    clear_timeout(priv->timer);
    kill_program(gobj);
    return 0;
}

/***************************************************************************
 *      Framework Method play
 ***************************************************************************/
PRIVATE int mt_play(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_array_insert_new(priv->jn_waiting, 0, json_null());    // first, what a test that was cut left
    post_test_next(gobj);
    return 0;
}

/***************************************************************************
 *      Framework Method pause
 ***************************************************************************/
PRIVATE int mt_pause(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    clear_timeout(priv->timer);
    kill_program(gobj);
    return 0;
}




                    /***************************
                     *      Commands
                     ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_help(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    KW_INCREF(kw)
    json_t *jn_resp = gobj_build_cmds_doc(gobj, kw);
    return msg_iev_build_response(
        gobj,
        0,
        jn_resp,
        0,
        0,
        kw  // owned
    );
}




                    /***************************
                     *      Local Methods
                     ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE const char *text_of(json_t *jn, const char *field)
{
    const char *text = json_string_value(json_object_get(jn, field));
    return text? text: "";
}

/***************************************************************************
 *  Was a copy removed? Its source stays, with no copies in it: a disk that is
 *  not mounted any more, or that does not answer, is not a copy removed
 ***************************************************************************/
PRIVATE BOOL was_removed(const char *path)
{
    char source[PATH_MAX];
    snprintf(source, sizeof(source), "%s", path);
    char *slash = strrchr(source, '/');
    if(!slash) {
        return FALSE;
    }
    *slash = 0;
    struct stat st;
    return (lstat(path, &st) < 0 && errno == ENOENT && is_directory(source))? TRUE: FALSE;
}

/***************************************************************************
 *  What the program said: the tail of a file of the memory
 ***************************************************************************/
PRIVATE size_t read_tail(int fd, char *bf, size_t bfsize)
{
    bf[0] = 0;
    if(fd < 0) {
        return 0;
    }
    off_t size = lseek(fd, 0, SEEK_END);
    off_t from = size > (off_t)bfsize - 1? size - ((off_t)bfsize - 1): 0;
    ssize_t got = pread(fd, bf, bfsize - 1, from);
    if(got < 0) {
        got = 0;
    }
    bf[got] = 0;
    return (size_t)got;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void close_program(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->said >= 0) {
        close(priv->said);
        priv->said = -1;
    }
    if(priv->logs >= 0) {
        close(priv->logs);
        priv->logs = -1;
    }
}

/***************************************************************************
 *  The exit of the program, told by its pidfd: an event of the machine
 ***************************************************************************/
PRIVATE int yev_program_callback(yev_event_h yev_event)
{
    hgobj gobj = yev_get_gobj(yev_event);
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    BOOL exited = (yev_get_state(yev_event) == YEV_ST_IDLE)? TRUE: FALSE;
    yev_destroy_event(yev_event);
    priv->yev_program = 0;
    if(priv->pidfd >= 0) {
        close(priv->pidfd);
        priv->pidfd = -1;
    }
    if(priv->pid <= 0) {
        if(gobj_is_playing(gobj)) {
            post_test_next(gobj);   // paused and played again while the event of the killed one was stopping
        }
        return 0;   // stopped by this gobj (kill_program)
    }
    if(!exited) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_YEV_LOOP,
            "msg",          "%s", "The poll of the program of a test of a copy ended before the program: it is killed",
            "pid",          "%d", (int)priv->pid,
            NULL
        );
        kill_and_wait(gobj);
        gobj_send_event(gobj, EV_TEST_EXITED, json_pack("{s:i, s:i}", "exit_code", -1, "signal", SIGKILL), gobj);
        return 0;
    }

    int status = 0;
    pid_t pid = waitpid(priv->pid, &status, 0);
    priv->pid = -1;
    int exit_code = -1;
    int signal_number = 0;
    if(pid > 0 && WIFEXITED(status)) {
        exit_code = WEXITSTATUS(status);
    } else if(pid > 0 && WIFSIGNALED(status)) {
        signal_number = WTERMSIG(status);
    }

    gobj_send_event(gobj, EV_TEST_EXITED,
        json_pack("{s:i, s:i}", "exit_code", exit_code, "signal", signal_number), gobj);
    return 0;
}

/***************************************************************************
 *  Nobody tells the end of this program any more: it is waited for here
 ***************************************************************************/
PRIVATE void kill_and_wait(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    kill(priv->pid, SIGKILL);
    uint64_t t_end = start_msectimer(KILL_MS);
    pid_t pid;
    while((pid = waitpid(priv->pid, NULL, WNOHANG)) == 0 && !test_msectimer(t_end)) {
        usleep(KILL_LOOK_MS*1000);
    }
    if(pid == 0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "The program of a test of a copy is killed and does not end yet, it waits for the disk: it ends alone",
            "pid",          "%d", (int)priv->pid,
            NULL
        );
    }
    priv->pid = -1;
}

/***************************************************************************
 *  A pause or a stop: the test that is on ends here, with no result, and the
 *  ones that wait are forgotten
 ***************************************************************************/
PRIVATE void kill_program(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_array_clear(priv->jn_waiting);
    JSON_DECREF(priv->jn_testing)
    if(priv->pid > 0) {
        kill_and_wait(gobj);
    }
    close_program(gobj);
    if(priv->yev_program) {
        yev_stop_event(priv->yev_program);
        if(yev_event_is_stopped(priv->yev_program)) {
            EXEC_AND_RESET(yev_destroy_event, priv->yev_program)
            if(priv->pidfd >= 0) {
                close(priv->pidfd);
                priv->pidfd = -1;
            }
        }
        // else its callback comes, cancelled: it destroys it and closes the pidfd
    }
    if(gobj_current_state(gobj) != ST_IDLE) {
        gobj_change_state(gobj, ST_IDLE);
    }
}

/***************************************************************************
 *  Run tr2restore for a copy, or with `path` "" to remove what was left.
 *  Return 0, or -1 (logged)
 ***************************************************************************/
PRIVATE int start_program(hgobj gobj, const char *path)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *program = gobj_read_str_attr(gobj, "tr2restore_path");
    char test[PATH_MAX + 16];
    char free_percent[64];
    snprintf(test, sizeof(test), "--test=%s", gobj_read_str_attr(gobj, "tests_directory"));
    snprintf(free_percent, sizeof(free_percent), "--free-percent=%d",
        (int)gobj_read_integer_attr(gobj, "min_free_percent"));
    const char *argv[] = {program, test, free_percent, path[0]? path: NULL, NULL};

    priv->said = memfd_create("copy-test-said", MFD_CLOEXEC);
    priv->logs = memfd_create("copy-test-logs", MFD_CLOEXEC);
    if(priv->said < 0 || priv->logs < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot make the files of the memory for what a test of a copy says",
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        close_program(gobj);
        return -1;
    }

    posix_spawn_file_actions_t actions;
    posix_spawnattr_t attr;
    posix_spawn_file_actions_init(&actions);    // it cannot fail, as the ones of `attr`
    int err = posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0);
    err = err? err: posix_spawn_file_actions_adddup2(&actions, priv->said, 1);
    err = err? err: posix_spawn_file_actions_adddup2(&actions, priv->logs, 2);
    err = err? err: posix_spawn_file_actions_addclosefrom_np(&actions, 3);
    posix_spawnattr_init(&attr);
    sigset_t no_signals, all_signals;
    sigemptyset(&no_signals);
    sigfillset(&all_signals);
    posix_spawnattr_setsigmask(&attr, &no_signals);
    posix_spawnattr_setsigdefault(&attr, &all_signals);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSIGMASK|POSIX_SPAWN_SETSIGDEF);

    pid_t pid = -1;
    mode_t own_umask = umask((mode_t)umask_of_children());
    err = err? err: posix_spawn(&pid, program, &actions, &attr, (char *const *)argv, environ);
    umask(own_umask);
    posix_spawn_file_actions_destroy(&actions);
    posix_spawnattr_destroy(&attr);
    if(err != 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot run the program that tests a copy",
            "tr2restore_path", "%s", program,
            "errno",        "%d", err,
            "serrno",       "%s", strerror(err),
            NULL
        );
        close_program(gobj);
        return -1;
    }
    priv->pid = pid;
    if(gobj_trace_level(gobj) & TRACE_TESTS) {
        gobj_trace_msg(gobj, "test of a copy, pid %d: %s %s %s %s", (int)pid, program, test, free_percent, path);
    }

    priv->pidfd = (int)syscall(SYS_pidfd_open, pid, 0);
    if(priv->pidfd < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "pidfd_open() of the test of a copy FAILED: it is killed",
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
    } else {
        priv->yev_program = yev_create_poll_event(
            yuno_event_loop(),
            yev_program_callback,
            gobj,
            priv->pidfd,
            POLLIN
        );
        if(priv->yev_program && yev_start_event(priv->yev_program) == 0) {
            json_int_t timeout = gobj_read_integer_attr(gobj, "timeout");
            priv->timed_out = FALSE;
            if(timeout > 0) {
                set_timeout(priv->timer, timeout*1000);
            }
            return 0;
        }
        // Error already logged
        EXEC_AND_RESET(yev_destroy_event, priv->yev_program)
        close(priv->pidfd);
        priv->pidfd = -1;
    }
    kill(priv->pid, SIGKILL);
    waitpid(priv->pid, NULL, 0);    // it began now, it waits for no disk
    priv->pid = -1;
    close_program(gobj);
    return -1;
}

/***************************************************************************
 *  The test that is on is over
 ***************************************************************************/
PRIVATE void end_test(hgobj gobj, const char *result, const char *error)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_tested = priv->jn_testing;
    priv->jn_testing = NULL;
    if(gobj_current_state(gobj) != ST_IDLE) {
        gobj_change_state(gobj, ST_IDLE);
    }
    if(!json_is_object(jn_tested)) {
        JSON_DECREF(jn_tested)
        return;     // what was left is removed, or it is said in the log
    }
    json_object_set_new(jn_tested, "result", json_string(result));
    json_object_set_new(jn_tested, "error", json_string(error));
    gobj_publish_event(gobj, EV_COPY_TESTED, jn_tested);
}

/***************************************************************************
 *  The next one begins in a turn of its own: a program that cannot run has its
 *  result at once, and who asked for the test is still in its own work
 ***************************************************************************/
PRIVATE void post_test_next(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->next_posted) {
        priv->next_posted = gobj_post_event(gobj, EV_TEST_NEXT, 0, gobj) < 0? FALSE: TRUE;  // Error already logged
    }
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  A copy to test
 ***************************************************************************/
PRIVATE int ac_test_copy(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_array_append_new(priv->jn_waiting, json_pack("{s:s, s:s, s:s}",
        "source", kw_get_str(gobj, kw, "source", "", KW_REQUIRED),
        "copy_id", kw_get_str(gobj, kw, "copy_id", "", KW_REQUIRED),
        "path", kw_get_str(gobj, kw, "path", "", KW_REQUIRED)
    ));
    post_test_next(gobj);

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  The next one that waits, if none is on
 ***************************************************************************/
PRIVATE int ac_test_next(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->next_posted = FALSE;
    if(gobj_is_playing(gobj) && !priv->jn_testing && !priv->yev_program && json_array_size(priv->jn_waiting) > 0) {
        priv->jn_testing = json_incref(json_array_get(priv->jn_waiting, 0));
        json_array_remove(priv->jn_waiting, 0);
        if(start_program(gobj, text_of(priv->jn_testing, "path")) < 0) {
            end_test(gobj, "not_done", "the program that tests it cannot run, see the log of the keeper");
            post_test_next(gobj);
        } else {
            gobj_change_state(gobj, ST_TESTING);
        }
    }

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  The program ended, and its result is in what it said
 ***************************************************************************/
PRIVATE int ac_test_exited(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    int exit_code = (int)kw_get_int(gobj, kw, "exit_code", -1, KW_REQUIRED);
    int signal_number = (int)kw_get_int(gobj, kw, "signal", 0, KW_REQUIRED);
    clear_timeout(priv->timer);
    char logs[LOG_TAIL_SIZE];
    char error[PATH_MAX + 512] = "";
    char result[32] = "not_done";
    char *said = gbmem_malloc(SAID_SIZE);
    size_t len = said? read_tail(priv->said, said, SAID_SIZE): 0;
    json_t *jn_said = len > 0? json_loadb(said, len, 0, NULL): NULL;
    read_tail(priv->logs, logs, sizeof(logs));
    close_program(gobj);

    const char *said_result = text_of(jn_said, "result");
    if(signal_number == 0 && (
            strcmp(said_result, "good") == 0 || strcmp(said_result, "encrypted") == 0 ||
            strcmp(said_result, "bad") == 0 || strcmp(said_result, "not_done") == 0)) {
        snprintf(result, sizeof(result), "%s", said_result);
        snprintf(error, sizeof(error), "%s", text_of(jn_said, "error"));
    } else if(priv->timed_out) {
        snprintf(error, sizeof(error), "it did not end in %ld seconds, and it was killed",
            (long)gobj_read_integer_attr(gobj, "timeout"));
    } else if(signal_number > 0) {
        snprintf(error, sizeof(error), "the program that tests it was killed, signal %d", signal_number);
    } else {
        snprintf(error, sizeof(error), "the program that tests it ended with the code %d and no result", exit_code);
    }
    if(gobj_trace_level(gobj) & TRACE_TESTS) {
        gobj_trace_json(gobj, jn_said, "test of a copy, its result (exit code %d, signal %d)", exit_code, signal_number);
    }
    BOOL good = (strcmp(result, "good") == 0 || strcmp(result, "encrypted") == 0)? TRUE: FALSE;
    if(!good && json_is_object(priv->jn_testing) && was_removed(text_of(priv->jn_testing, "path"))) {
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "A copy is not there at the end of its test: the result does not count",
            "source",       "%s", text_of(priv->jn_testing, "source"),
            "copy_id",      "%s", text_of(priv->jn_testing, "copy_id"),
            "result",       "%s", result,
            "error",        "%s", error,
            NULL
        );
        snprintf(result, sizeof(result), "%s", "not_done");
        snprintf(error, sizeof(error), "%s", "the copy was removed while it was tested");
    } else if(good) {
        if(json_is_object(priv->jn_testing)) {
            gobj_log_info(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INFO,
                "msg",          "%s", "Copy restored in a test, and it is good",
                "source",       "%s", text_of(priv->jn_testing, "source"),
                "copy_id",      "%s", text_of(priv->jn_testing, "copy_id"),
                "result",       "%s", result,
                "files",        "%ld", (long)json_integer_value(json_object_get(jn_said, "files")),
                "bytes",        "%ld", (long)json_integer_value(json_object_get(jn_said, "bytes")),
                "records",      "%ld", (long)json_integer_value(json_object_get(jn_said, "records")),
                "seconds",      "%ld", (long)json_integer_value(json_object_get(jn_said, "seconds")),
                NULL
            );
        }
    } else {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", !json_is_object(priv->jn_testing)? "What a test of a copy left cannot be removed":
                                    strcmp(result, "bad") == 0? "A copy was restored in a test, and it is NOT good":
                                    "A copy could not be tested",
            "source",       "%s", text_of(priv->jn_testing, "source"),
            "copy_id",      "%s", text_of(priv->jn_testing, "copy_id"),
            "error",        "%s", error,
            "said",         "%s", logs,
            NULL
        );
    }
    JSON_DECREF(jn_said)
    GBMEM_FREE(said)

    end_test(gobj, result, error);
    post_test_next(gobj);

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  A test takes too long: a disk that does not answer. Its result is given
 *  when the program ends, and one that waits for the disk can take its time
 *  to end
 ***************************************************************************/
PRIVATE int ac_test_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_SYSTEM,
        "msg",          "%s", priv->timed_out?
            "The program of a test of a copy was killed and does not end, it waits for the disk: no other copy is tested":
            "A test of a copy takes too long: it is killed",
        "source",       "%s", text_of(priv->jn_testing, "source"),
        "copy_id",      "%s", text_of(priv->jn_testing, "copy_id"),
        "timeout",      "%ld", (long)gobj_read_integer_attr(gobj, "timeout"),
        "pid",          "%d", (int)priv->pid,
        NULL
    );
    priv->timed_out = TRUE;
    if(priv->pid > 0) {     // to kill(-1) is to kill every program of this user
        kill(priv->pid, SIGKILL);
        set_timeout(priv->timer, UNKILLED_S*1000);
    }

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *                          FSM
 ***************************************************************************/
/*---------------------------------------------*
 *          Global methods table
 *---------------------------------------------*/
PRIVATE const GMETHODS gmt = {
    .mt_create  = mt_create,
    .mt_destroy = mt_destroy,
    .mt_start   = mt_start,
    .mt_stop    = mt_stop,
    .mt_play    = mt_play,
    .mt_pause   = mt_pause,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_COPY_TESTER);

/*------------------------*
 *      States
 *------------------------*/
GOBJ_DEFINE_STATE(ST_TESTING);

/*------------------------*
 *      Events
 *------------------------*/
GOBJ_DEFINE_EVENT(EV_TEST_COPY);
GOBJ_DEFINE_EVENT(EV_TEST_NEXT);
GOBJ_DEFINE_EVENT(EV_COPY_TESTED);
GOBJ_DEFINE_EVENT(EV_TEST_EXITED);

/***************************************************************************
 *          Create the GClass
 ***************************************************************************/
PRIVATE int create_gclass(gclass_name_t gclass_name)
{
    static hgclass __gclass__ = 0;
    if(__gclass__) {
        gobj_log_error(0, 0,
            "function", "%s", __FUNCTION__,
            "msgset",   "%s", MSGSET_INTERNAL,
            "msg",      "%s", "GClass ALREADY created",
            "gclass",   "%s", gclass_name,
            NULL
        );
        return -1;
    }

    /*------------------------*
     *      States
     *------------------------*/
    ev_action_t st_idle[] = {
        {EV_TEST_COPY,              ac_test_copy,           0},
        {EV_TEST_NEXT,              ac_test_next,           0},
        {0,0,0}
    };
    ev_action_t st_testing[] = {
        {EV_TEST_COPY,              ac_test_copy,           0},
        {EV_TEST_NEXT,              ac_test_next,           0},     // a second copy came: it waits
        {EV_TEST_EXITED,            ac_test_exited,         0},
        {EV_TIMEOUT,                ac_test_timeout,        0},
        {0,0,0}
    };

    states_t states[] = {
        {ST_IDLE,       st_idle},
        {ST_TESTING,    st_testing},
        {0, 0}
    };

    /*------------------------*
     *      Events
     *------------------------*/
    event_type_t event_types[] = {
        {EV_TEST_COPY,              0},
        {EV_TEST_NEXT,              0},
        {EV_COPY_TESTED,            EVF_OUTPUT_EVENT},
        {EV_TEST_EXITED,            0},
        {EV_TIMEOUT,                0},
        {NULL, 0}
    };

    /*----------------------------------------*
     *          Register GClass
     *----------------------------------------*/
    __gclass__ = gclass_create(
        gclass_name,
        event_types,
        states,
        &gmt,
        0, // local methods
        attrs_table,
        sizeof(PRIVATE_DATA),
        authz_table,
        command_table,
        s_user_trace_level,
        0 // gcflags
    );
    if(!__gclass__) {
        return -1;
    }

    return 0;
}

/***************************************************************************
 *              Public access
 ***************************************************************************/
PUBLIC int register_c_copy_tester(void)
{
    return create_gclass(C_COPY_TESTER);
}
