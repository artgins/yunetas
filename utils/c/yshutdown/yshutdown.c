/****************************************************************************
 *          YSHUTDOWN.C
 *
 *          Shutdown all Yuneta processes, including the agent
 *
 *          Each yuno is killed by the pid of its pid file (SIGKILL), after
 *          a SIGQUIT to its watcher: since 7.34.22 a watcher relaunches a
 *          child ended by SIGKILL, the signal of the OOM killer, and none
 *          after a SIGQUIT.
 *
 *          A pid file can be older than the last boot, and its pid be now
 *          of another program: a pid of a program of the system gets no
 *          signal (is_program_of_system()).
 *
 *          Copyright (c) 2016 Niyamaka.
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <stdio.h>
#include <argp-standalone.h>
#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>
#include <yunetas.h>

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define NAME        "yshutdown"
#define DOC         "Shutdown all Yuneta processes, including the agent"

#define APP_VERSION     YUNETA_VERSION
#define APP_DATETIME    __DATE__ " " __TIME__
#define APP_SUPPORT     "<support at artgins.com>"

/***************************************************************************
 *              Structures
 ***************************************************************************/
/*
 *  Used by main to communicate with parse_opt.
 */
#define MIN_ARGS 0
#define MAX_ARGS 0
struct arguments
{
    char *args[MAX_ARGS+1];     /* positional args */
    int no_kill_agent;
    int no_kill_system;
    int kill_only_agent;
    int verbose;
};

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
static error_t parse_opt (int key, char *arg, struct argp_state *state);

/***************************************************************************
 *      Data
 ***************************************************************************/
struct arguments arguments;

const char *argp_program_version = NAME " " APP_VERSION;
const char *argp_program_bug_address = APP_SUPPORT;

/* Program documentation. */
static char doc[] = DOC;

/* A description of the arguments we accept. */
static char args_doc[] = "";

/*
 *  The options we understand.
 *  See https://www.gnu.org/software/libc/manual/html_node/Argp-Option-Vectors.html
 */
static struct argp_option options[] = {
/*-name-------------key-----arg---------flags---doc-----------------group */
{"verbose",         'l',    0,          0,      "Verbose mode.", 0},
{"no-kill-agent",   'n',    0,          0,      "Don't kill Yuneta agent.", 0},
{"no-kill-system",  's',    0,          0,      "Don't kill system's yunos (logcenter).", 0},
{"kill-only-agent", 'a',    0,          0,      "Kill only the agent.", 0},
{0}
};

/* Our argp parser. */
static struct argp argp = {
    options,
    parse_opt,
    args_doc,
    doc,
    0,0,0
};

int no_kill_system;

/***************************************************************************
 *  Parse a single option
 ***************************************************************************/
static error_t parse_opt (int key, char *arg, struct argp_state *state)
{
    /*
     *  Get the input argument from argp_parse,
     *  which we know is a pointer to our arguments structure.
     */
    struct arguments *arguments = state->input;

    switch (key) {
    case 'n':
        arguments->no_kill_agent = 1;
        break;

    case 's':
        arguments->no_kill_system = 1;
        no_kill_system = 1;
        break;

    case 'a':
        arguments->kill_only_agent = 1;
        break;

    case 'l':
        arguments->verbose = 1;
        break;

    case ARGP_KEY_ARG:
        if (state->arg_num >= MAX_ARGS) {
            /* Too many arguments. */
            argp_usage (state);
        }
        arguments->args[state->arg_num] = arg;
        break;

    case ARGP_KEY_END:
        if (state->arg_num < MIN_ARGS) {
            /* Not enough arguments. */
            argp_usage (state);
        }
        break;

    default:
        return ARGP_ERR_UNKNOWN;
    }
    return 0;
}

/***************************************************************************
 *  The name (comm) and the parent of a process, from /proc/<pid>/stat.
 *  0 read, -1 gone or not readable.
 ***************************************************************************/
static int read_comm_and_parent(int pid, char *comm, size_t comm_size, int *ppid)
{
    char path[PATH_MAX];
    char bf[1024];
    snprintf(path, sizeof(path), "/proc/%d/stat", pid);
    FILE *file = fopen(path, "r");
    if(!file) {
        return -1;
    }
    size_t n = fread(bf, 1, sizeof(bf) - 1, file);
    fclose(file);
    bf[n] = 0;
    char *start = strchr(bf, '(');
    char *end = strrchr(bf, ')');
    if(!start || !end || end < start) {
        return -1;
    }
    char state;
    if(sscanf(end + 1, " %c %d", &state, ppid) != 2) {
        return -1;
    }
    *end = 0;
    snprintf(comm, comm_size, "%s", start + 1);
    return 0;
}

/***************************************************************************
 *  Is `program` (a resolved path) never a yuno: a program of the system, or
 *  one of /yuneta/bin (the tools, the web server)? FALSE for any other
 *  place: a yuno left alive is worse. /usr/local is such a place: the
 *  administrator can keep there what a link of /yuneta points to.
 ***************************************************************************/
static BOOL is_path_of_system(const char *program)
{
    static const char *dirs[] = {"/usr", "/bin", "/sbin", "/lib", "/snap", 0};
    char yuneta[PATH_MAX];

    if(!realpath("/yuneta", yuneta)) {
        snprintf(yuneta, sizeof(yuneta), "%s", "/yuneta");
    }
    size_t len = strlen(yuneta);
    if(strncmp(program, yuneta, len) == 0 && program[len] == '/') {
        return strncmp(program + len, "/bin/", strlen("/bin/")) == 0;
    }
    if(strncmp(program, "/usr/local/", strlen("/usr/local/")) == 0) {
        return FALSE;
    }
    for(int i=0; dirs[i]; i++) {
        len = strlen(dirs[i]);
        if(strncmp(program, dirs[i], len) == 0 && program[len] == '/') {
            return TRUE;
        }
    }
    return FALSE;
}

/***************************************************************************
 *  Is `pid` a process of a program that is never a yuno? Its path goes in
 *  `program`. FALSE when it cannot be known (gone, or of another user).
 ***************************************************************************/
static BOOL is_program_of_system(int pid, char *program, size_t program_size)
{
    char path[PATH_MAX];

    snprintf(path, sizeof(path), "/proc/%d/exe", pid);
    ssize_t n = readlink(path, program, program_size - 1);
    if(n <= 0) {
        return FALSE; // the kill that follows says it
    }
    program[n] = 0;
    return is_path_of_system(program);
}

/***************************************************************************
 *  A SIGQUIT to the watcher of `pid`: its parent, when it is the same
 *  program (the watcher forks its child, it does not exec it). A yuno with
 *  no watcher (run in the foreground) has another parent, left alone.
 ***************************************************************************/
static void stop_watcher_of(int pid, int verbose)
{
    char comm[NAME_MAX];
    char parent_comm[NAME_MAX];
    int ppid = 0;
    int parent_ppid = 0;
    if(read_comm_and_parent(pid, comm, sizeof(comm), &ppid) < 0 || ppid <= 1) {
        return; // gone, or no watcher: the kill that follows says it
    }
    if(read_comm_and_parent(ppid, parent_comm, sizeof(parent_comm), &parent_ppid) < 0) {
        return; // the parent is gone: nobody to relaunch it
    }
    if(strcmp(comm, parent_comm) != 0) {
        return; // not a watcher
    }
    int ret = kill(ppid, SIGQUIT);
    int err = (ret < 0)? errno : 0;
    if(verbose) {
        printf("Stop ret %d, watcher pid %d of pid %d, errno %d\n", ret, ppid, pid, err);
    }
    if(ret < 0 && err != ESRCH) {
        printf("Watcher pid %d of pid %d, cannot stop it: it can relaunch the yuno. Error '%s'\n",
            ppid, pid, strerror(err)
        );
    }
}

/***************************************************************************
 *
 ***************************************************************************/
static int kill_yuno(const char *directory, const char *pidfile, int verbose)
{
    int pid = 0;
    FILE *file = fopen(pidfile, "r");
    if(!file) {
        return -1;
    }
    int x = fscanf(file, "%d", &pid);
    if(x) {} // avoid warning
    fclose(file);

    if(pid <= 1) {
        printf("Pid file '%s' holds no pid of a process (%d): not killed\n", pidfile, pid);
        return -1;
    }
    char program[PATH_MAX];
    if(is_program_of_system(pid, program, sizeof(program))) {
        printf("Pid %d of '%s' is not a yuno but '%s': not killed\n", pid, pidfile, program);
        if(unlink(pidfile) < 0) {
            printf("Cannot remove the stale '%s'. Error '%s'\n", pidfile, strerror(errno));
            return -1;
        }
        return 0;
    }
    stop_watcher_of(pid, verbose);
    int ret = kill(pid, SIGKILL);
    if(verbose) {
        printf("Kill ret %d, pid %d, errno %d, file '%s'\n", ret, pid, ret<0?errno:0, pidfile);
    }
    if(ret == 0 || errno == ESRCH) {
        unlink(pidfile);
    } else {
        printf("Pid %d, cannot kill ('%s'). Error '%s'\n", pid, pidfile, strerror(errno));
        return -1;
    }
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
static BOOL find_yuno_pid_cb(
    hgobj gojb,
    void *user_data,
    wd_found_type type,     // type found
    char *fullpath,         // directory+filename found
    const char *directory,  // directory of found filename
    char *name,             // dname[255]
    int level,              // level of tree where file found
    wd_option opt               // index of file inside of directory, relative to 0
)
{
    int verbose = (int)(size_t)user_data;
    if(no_kill_system) {
        if (strstr(fullpath, "logcenter")!=0
        ) {
            return TRUE;
        }
    }

    kill_yuno(directory, fullpath, verbose);
    return TRUE; // to continue
}

static int shutdown_yuneta(void)
{
    int no_kill_agent = arguments.no_kill_agent;
    int verbose = arguments.verbose;

    if(arguments.kill_only_agent) {
        kill_yuno("/yuneta/agent", "/yuneta/realms/agent/yuneta_agent.pid", verbose);
        usleep(100);
        int x = system("killall -9 yuneta_agent > /dev/null 2>&1"); // Sometimes the agent is not killed, be sure!
        if(x) {} // avoid warning
        return 0;
    }

    walk_dir_tree(
        0,
        "/yuneta/realms",
        "yuno.pid",
        WD_RECURSIVE|WD_MATCH_REGULAR_FILE,
        find_yuno_pid_cb,
        (void *)(uintptr_t)verbose
    );

    if(!no_kill_agent) {
        kill_yuno("/yuneta/agent", "/yuneta/realms/agent/yuneta_agent.pid", verbose);
        sleep(1);
        int x = system("killall -9 yuneta_agent > /dev/null 2>&1"); // Sometimes the agent is not killed, be sure!
        if(x) {} // avoid warning
    }
    return 0;
}

/***************************************************************************
 *                      Main
 ***************************************************************************/
int main(int argc, char *argv[])
{
    /*
     *  Default values
     */
    arguments.no_kill_agent = 0;
    arguments.verbose = 0;

    /*
     *  Parse arguments
     */
    argp_parse (&argp, argc, argv, 0, 0, &arguments);

    /*
     *  Do your work
     */
    return shutdown_yuneta();
}
