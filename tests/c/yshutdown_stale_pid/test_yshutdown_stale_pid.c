/****************************************************************************
 *          test_yshutdown_stale_pid.c
 *
 *          kill_yuno() of yshutdown, on pid files of a scratch directory.
 *
 *          A yuno that died with the machine leaves its yuno.pid, and the
 *          pid can be now of another program. Invariant under test: a pid
 *          of a program of the system gets no signal, nor its parent, and
 *          its pid file goes away. Up to 7.34.57 it got the SIGKILL, and a
 *          parent of the same name (a shell of a shell) the SIGQUIT.
 *
 *          And what does not change: a yuno and its watcher (here two forks
 *          of this test, a program that is not of the system) are stopped,
 *          the file of a pid that is gone is removed, and a file with no pid
 *          is left. A program of /usr/local is not one of the system: a
 *          link of /yuneta/repos can point there.
 *
 *          The real yshutdown is never run: it stops the yunos of the
 *          machine. Its source is included, with its main() renamed.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
int yshutdown_main(int argc, char *argv[]);
#define main yshutdown_main
#include "../../../utils/c/yshutdown/yshutdown.c"
#undef main

#include <stdlib.h>
#include <time.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/wait.h>

/***************************************************************************
 *              Data
 ***************************************************************************/
static int failures = 0;
static char scratch[] = "/tmp/test_yshutdown_XXXXXX";
static char pidfile[PATH_MAX];

/***************************************************************************
 *
 ***************************************************************************/
static void check(const char *what, BOOL ok)
{
    printf("%s: %s\n", ok? "ok" : "FAIL", what);
    fflush(stdout);
    if(!ok) {
        failures++;
    }
}

static void wait_ms(int ms)
{
    struct timespec ts = {ms/1000, (ms%1000)*1000000L};
    nanosleep(&ts, NULL);
}

static void write_pid(int pid)
{
    FILE *file = fopen(pidfile, "w");
    if(!file) {
        printf("FAIL: cannot write %s: %s\n", pidfile, strerror(errno));
        exit(-1);
    }
    fprintf(file, "%d\n", pid);
    fclose(file);
}

/***************************************************************************
 *  The pid written by another process in `pidfile`, 0 when none comes
 ***************************************************************************/
static int read_pid(void)
{
    for(int i=0; i<500; i++) {
        int pid = 0;
        FILE *file = fopen(pidfile, "r");
        if(file) {
            int n = fscanf(file, "%d", &pid);
            fclose(file);
            if(n == 1 && pid > 1) {
                return pid;
            }
        }
        wait_ms(10);
    }
    return 0;
}

/***************************************************************************
 *  The signal that ended `pid`, a child of this process or (subreaper) a
 *  child of a child that ended. 0 when it is alive.
 ***************************************************************************/
static int ended_by(int pid, int ms)
{
    for(int i=0; i<=ms/10; i++) {
        int status = 0;
        if(waitpid(pid, &status, WNOHANG) == pid) {
            return WIFSIGNALED(status)? WTERMSIG(status) : -1;
        }
        wait_ms(10);
    }
    return 0;
}

/***************************************************************************
 *  A shell and its subshell: two processes of the same name, as a watcher
 *  and its yuno, but of a program of the system.
 ***************************************************************************/
static void test_program_of_the_system(void)
{
    unlink(pidfile);
    int shell = fork();
    if(shell == 0) {
        setpgid(0, 0);
        execl("/bin/sh", "sh", "-c",
            "(while :; do sleep 1; done) & echo $! > \"$0\"; wait", pidfile, (char *)NULL
        );
        _exit(127);
    }
    int subshell = read_pid();
    check("the subshell runs", subshell > 1);
    if(subshell > 1) {
        check("a stale pid is no error", kill_yuno(scratch, pidfile, 1) == 0);
        check("the parent of a stale pid gets no signal", ended_by(shell, 200) == 0);
        check("the process of a stale pid gets no signal", ended_by(subshell, 200) == 0);
        check("the stale pid file is removed", access(pidfile, F_OK) != 0);
    }
    kill(-shell, SIGKILL);
    ended_by(shell, 1000);
}

/***************************************************************************
 *  A yuno and its watcher: a fork of this test, that forks its child
 ***************************************************************************/
static void test_yuno(void)
{
    unlink(pidfile);
    int watcher = fork();
    if(watcher == 0) {
        int yuno = fork();
        if(yuno > 0) {
            write_pid(yuno);
        }
        for(;;) {
            pause();
        }
    }
    int yuno = read_pid();
    check("the yuno runs", yuno > 1);
    if(yuno > 1) {
        check("a yuno is killed", kill_yuno(scratch, pidfile, 1) == 0);
        check("its watcher gets a SIGQUIT", ended_by(watcher, 2000) == SIGQUIT);
        check("the yuno gets a SIGKILL", ended_by(yuno, 2000) == SIGKILL);
        check("its pid file is removed", access(pidfile, F_OK) != 0);
    } else {
        kill(watcher, SIGKILL);
        ended_by(watcher, 1000);
    }
}

/***************************************************************************
 *
 ***************************************************************************/
static void test_no_process(void)
{
    int pid = fork();
    if(pid == 0) {
        _exit(0);
    }
    waitpid(pid, NULL, 0);
    write_pid(pid);
    check("a pid that is gone is no error", kill_yuno(scratch, pidfile, 1) == 0);
    check("the file of a pid that is gone is removed", access(pidfile, F_OK) != 0);

    write_pid(0);
    check("a file with no pid is an error", kill_yuno(scratch, pidfile, 1) == -1);
    check("a file with no pid is left", access(pidfile, F_OK) == 0);
}

/***************************************************************************
 *  Which paths are never a yuno
 ***************************************************************************/
static void test_paths(void)
{
    check("/usr/bin is of the system", is_path_of_system("/usr/bin/bash"));
    check("/snap is of the system", is_path_of_system("/snap/firefox/1/firefox"));
    check("/yuneta/bin is no yuno", is_path_of_system("/yuneta/bin/nginx/sbin/nginx"));
    check("/yuneta/repos is a yuno", !is_path_of_system("/yuneta/repos/x/logcenter/7.34.57/logcenter"));
    check("/usr/local can be a yuno", !is_path_of_system("/usr/local/repos/x/logcenter/7.34.57/logcenter"));
    check("/usrlocal is another place", !is_path_of_system("/usrlocal/logcenter"));
}

/***************************************************************************
 *                      Main
 ***************************************************************************/
int main(int argc, char *argv[])
{
    struct rlimit no_core = {0, 0};
    setrlimit(RLIMIT_CORE, &no_core);           // the SIGQUIT of the watcher
    prctl(PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0);  // to see how the child of a child ends

    if(!mkdtemp(scratch)) {
        printf("FAIL: cannot make %s: %s\n", scratch, strerror(errno));
        return -1;
    }
    if(!build_path(pidfile, sizeof(pidfile), scratch, "yuno.pid", NULL)) {
        return -1; // Error already logged
    }

    test_program_of_the_system();
    test_yuno();
    test_no_process();
    test_paths();

    unlink(pidfile);
    rmdir(scratch);
    printf("%s\n", failures? "FAILED" : "PASSED");
    return failures? -1 : 0;
}
