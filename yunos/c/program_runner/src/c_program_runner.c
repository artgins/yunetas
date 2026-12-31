/***********************************************************************
 *          c_program_runner.c
 *          Program_runner GClass.
 *
 *          Runs an external program (one that is not a yuno: node, a
 *          binary, a script) and handles it as a yuno: the agent starts,
 *          stops and watches it with its usual commands, and its
 *          configuration and its tools arrive through the agent, with no
 *          shell on the node.
 *
 *          A RUN is one execution of the program:
 *
 *          - play starts a run: EV_START_RUN, posted to itself. A run that
 *            cannot start leaves the service playing, with the cause in the
 *            log (ERROR) and in `run-status` (state `failed`): the answer of
 *            play-yuno is the yuno's, and says nothing of the run.
 *          - The tools it uses are unpacked first, by `tar`, each one into
 *            a directory named by the sha256 of its archive.
 *          - The program is spawned with posix_spawn and NO shell: the line
 *            is a list of arguments made from the template `args` with the
 *            parameters put in, so no value can smuggle a command. The
 *            parameters go in the arguments only (program, cwd and env take
 *            only the tools), and set-params refuses a text that would be
 *            an option ('-'), an absolute path ('/'), a way out ('..') or
 *            that has a control char, and a negative number whose {param}
 *            starts an argument. And the run itself refuses an argument
 *            built by parameters that starts with '-': whoever can set a
 *            parameter cannot choose the binary nor hand it an option. It is
 *            the leader of a process group of its own, because it can have
 *            children of its own.
 *          - Its stdout and stderr go through two pipes that the event loop
 *            reads always (the program never blocks on a full pipe), into
 *            the files of the run. The yuno keeps the last line of stdout
 *            (a dict when `stdout_format` is csv) and the end of stderr (a
 *            json summary when `stderr_format` is json).
 *          - Its end is told by a pidfd polled by the event loop, as
 *            archive_sender does with rsync: nothing blocks waiting.
 *          - pause stops the run: SIGTERM to the leader (not to the group:
 *            a program with children hands the signal on itself), SIGKILL
 *            to the group after `stop_grace` seconds.
 *          - stop (kill-yuno) kills the group at once, and the summary of
 *            the run is lost: pause first to keep it.
 *          - A run that ends by itself leaves the run in state `ended`.
 *            The agent still sees the yuno playing (a yuno does not pause
 *            itself): the next run is a pause and a play.
 *          - A run of a previous life that is still alive (the yuno died
 *            with it) is killed at the next start, with a WARNING.
 *
 *          The tools are nodes of the topic `tools` of the yuno's own
 *          treedb, with the archive in a `file` column: the bytes are blobs
 *          of __assets__, named by their sha256, and only the gzip and xz
 *          archives are taken. The configuration names the sha256 of each
 *          tool (`tools`): install-tool refuses other bytes, and a run
 *          refuses a tool that does not match. So the configuration decides
 *          which bytes run.
 *
 *          The sizes: a tool arrives in base64 inside one message, and
 *          jansson reads that text into a buffer that doubles from 16
 *          bytes. A tool of files_max_size (128 MB) is 171 MB of base64 and
 *          a block of 256 MB, in this yuno and in every one it crosses (the
 *          agent, the control center): their max_block is 512 MB.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <stdio.h>
#include <stdlib.h>
#include <limits.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <time.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/wait.h>

#include "treedb_schema_program_runner.c"
#include "c_program_runner.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#ifndef SYS_pidfd_open
#define SYS_pidfd_open 434
#endif

#define TREEDB_NAME         "treedb_program_runner"
#define TOOLS_DATABASE      "tools"
#define TOOLS_TOPIC         "tools"
#define RUN_FILE            "run.json"
#define STDOUT_FILE         "stdout.txt"
#define STDERR_FILE         "stderr.txt"
#define TAIL_MAX            (64*1024)   // the end of stderr kept, and the longest line of stdout
#define READ_SIZE           (16*1024)   // one read of a pipe
#define LINGER_MS           5000        // after the leader ends, to wait for the end of its output

extern char **environ;

/***************************************************************************
 *              Structures
 ***************************************************************************/

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE int yev_child_callback(yev_event_h yev_event);
PRIVATE int yev_output_callback(yev_event_h yev_event);
PRIVATE void stop_child_watch(hgobj gobj);
PRIVATE void close_outputs(hgobj gobj);
PRIVATE void kill_run_group(hgobj gobj);
PRIVATE void end_run(hgobj gobj);
PRIVATE void fail_run(hgobj gobj, const char *reason);
PRIVATE void param_text(json_t *jn_value, gbuffer_t *gbuf);

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
PRIVATE json_t *cmd_help(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_authzs(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_run_status(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_runs(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_params(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_set_params(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_tools(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_install_tool(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_remove_tool(hgobj gobj, const char *cmd, json_t *kw, hgobj src);

PRIVATE sdata_desc_t pm_help[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "cmd",          0,              0,          "command about you want help."),
SDATAPM (DTP_INTEGER,   "level",        0,              0,          "command search level in childs"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_authzs[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "authz",        0,              0,          "permission to search"),
SDATAPM (DTP_STRING,    "service",      0,              0,          "Service where to search the permission. If empty print all service's permissions"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_install_tool[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "tool",         0,              0,          "Name of the tool, as the configuration declares it in `tools`"),
SDATAPM (DTP_STRING,    "tool_version", 0,              "",         "Version of the tool, for people"),
SDATAPM (DTP_STRING,    "description",  0,              "",         "Description of the tool"),
SDATAPM (DTP_STRING,    "original_name",0,              "",         "Name of the archive (its extension is checked against its bytes)"),
SDATAPM (DTP_STRING,    "content64",    0,              0,          "The archive (.tar.gz or .tar.xz) in base64"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_set_params[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATA_END()     // free keys (SDF_WILD_CMD): a table, even empty, makes the parser read the line
};
PRIVATE sdata_desc_t pm_remove_tool[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "tool",         0,              0,          "Name of the tool"),
SDATA_END()
};

PRIVATE const char *a_help[] = {"h", "?", 0};

PRIVATE sdata_desc_t command_table[] = {
/*-CMD---type-----------name----------------alias---------------items-----------json_fn---------description---------- */
SDATACM (DTP_SCHEMA,    "help",             a_help,             pm_help,        cmd_help,       "Command's help"),
SDATACM2 (DTP_SCHEMA,   "authzs",           0,                  0,              pm_authzs,      cmd_authzs,     "Authorization's help"),

SDATACM2 (DTP_SCHEMA,   "",                 0,                  0,              0,              0,              "\nRuns\n----"),
SDATACM2 (DTP_SCHEMA,   "run-status",       0,                  0,              0,              cmd_run_status, "The run: state, pid, start and end, exit code, last line of stdout, summary"),
SDATACM2 (DTP_SCHEMA,   "runs",             0,                  0,              0,              cmd_runs,       "The last runs kept on disk, newest first"),
SDATACM2 (DTP_SCHEMA,   "params",           0,                  0,              0,              cmd_params,     "The parameters of the next run, and those of the configuration"),
SDATACM2 (DTP_SCHEMA,   "set-params",       SDF_WILD_CMD,       0,              pm_set_params,  cmd_set_params, "Change parameters for the next run: <param>=<value> ... (not saved)"),

SDATACM2 (DTP_SCHEMA,   "",                 0,                  0,              0,              0,              "\nTools\n-----"),
SDATACM2 (DTP_SCHEMA,   "tools",            0,                  0,              0,              cmd_tools,      "Each tool of the configuration: installed, missing or mismatch"),
SDATACM2 (DTP_SCHEMA,   "install-tool",     0,                  0,              pm_install_tool,cmd_install_tool,"Install the archive of a tool, if its sha256 is the one of the configuration"),
SDATACM2 (DTP_SCHEMA,   "remove-tool",      0,                  0,              pm_remove_tool, cmd_remove_tool,"Remove a tool, its archive and its unpacked files"),
SDATA_END()
};

/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type--------name----------------flag----------------default---------description---------- */
SDATA (DTP_STRING,  "program",          SDF_RD,             "",             "Program to run: an absolute path, or a path in a tool ({tool:<name>}/...)"),
SDATA (DTP_LIST,    "args",             SDF_RD,             "[]",           "Arguments of the program: templates, where {<param>} is a parameter and {tool:<name>} the directory of a tool"),
SDATA (DTP_STRING,  "cwd",              SDF_RD,             "",             "Working directory of the program (a template). Empty: the directory of the run"),
SDATA (DTP_DICT,    "env",              SDF_RD,             "{}",           "Variables added to the environment of the program (their values are templates)"),
SDATA (DTP_DICT,    "params",           SDF_RD,             "{}",           "The parameters and their defaults: the type of each is the type of its value (string, integer, real, boolean)"),
SDATA (DTP_DICT,    "tools",            SDF_RD,             "{}",           "The tools: name -> sha256 of its archive (.tar.gz or .tar.xz)"),
SDATA (DTP_STRING,  "stdout_format",    SDF_RD,             "text",         "csv: the first line of stdout is a header, and the last line is given as a dict; text: the last line as it is"),
SDATA (DTP_STRING,  "stderr_format",    SDF_RD,             "text",         "json: the last json document of stderr is the summary of the run; text: the end of stderr as it is"),
SDATA (DTP_INTEGER, "stop_grace",       SDF_RD,             "60",           "Seconds from the SIGTERM of a pause to the SIGKILL of the group"),
SDATA (DTP_INTEGER, "keep_runs",        SDF_RD,             "10",           "Runs kept on disk"),
SDATA (DTP_INTEGER, "output_max_size",  SDF_RD,             "104857600",    "Largest stdout.txt and largest stderr.txt of a run, in bytes (100 MB). What comes after is not kept on disk. 0: no limit"),
SDATA (DTP_STRING,  "tar_path",         SDF_RD,             "/usr/bin/tar", "The tar that unpacks the tools"),
SDATA (DTP_INTEGER, "files_max_size",   SDF_RD,             "134217728",    "Largest archive of a tool, in bytes (128 MB). Keep its base64, rounded up to a power of two, below the max_block of every yuno it crosses"),
SDATA (DTP_STRING,  "keys_file",        SDF_RD,             "",             "Encryption at rest of the treedb of the tools: the keys_file of its C_TRANGER, the path of the file with the keys, never the keys. The archives of the tools are encrypted too; the unpacked tools and the output of the runs stay in clear. A store that is encrypted and has no keys exits the yuno with code 0. Empty: a plain store"),
SDATA (DTP_POINTER, "subscriber",       0,                  0,              "Subscriber of output-events"),
SDATA (DTP_POINTER, "user_data",        0,                  0,              "user data"),
SDATA (DTP_POINTER, "user_data2",       0,                  0,              "more user data"),
SDATA_END()
};

/*---------------------------------------------*
 *      GClass trace levels
 *---------------------------------------------*/
enum {
    TRACE_RUNS      = 0x0001,
    TRACE_OUTPUT    = 0x0002,
};
PRIVATE const trace_level_t s_user_trace_level[16] = {
{"runs",            "Trace the start, the signals and the end of each run and of each unpack"},
{"output",          "Trace each read of the output of the program"},
{0, 0},
};

/*---------------------------------------------*
 *      GClass authz levels
 *---------------------------------------------*/
PRIVATE sdata_desc_t authz_table[] = {
/*-AUTHZ-- type---------name----------------flag----alias---items---description--*/
SDATA_END()
};

/*---------------------------------------------*
 *              Private data
 *---------------------------------------------*/
typedef struct _PRIVATE_DATA {
    hgobj timer;
    hgobj gobj_tranger;         // C_TRANGER of the store of the tools
    json_t *tranger;            // its handle, NOT ours

    char base_dir[PATH_MAX];    // /yuneta/store/program_runner/<owner>/<realm_id>/<role>^<name>
    char run_dir[PATH_MAX];     // the directory of the current run

    json_t *params;             // the parameters of the next run (config + set-params)
    json_t *tool_dirs;          // tool -> its unpacked directory, of the current run
    json_t *to_unpack;          // the tools still to unpack: [{tool, sha256, archive}]
    char unpack_tmp[PATH_MAX];  // where the current unpack writes
    char unpack_dir[PATH_MAX];  // where it goes when it ends well
    char unpack_log[PATH_MAX];  // what tar says

    pid_t pid;                  // the child of now: a tar, or the program
    uint64_t start_time;        // of the program, from /proc/<pid>/stat
    int pidfd;
    yev_event_h yev_child;

    int out_fd;                 // read ends of the pipes
    int err_fd;
    yev_event_h yev_out;
    yev_event_h yev_err;
    int out_file;               // the files of the run
    int err_file;
    uint64_t out_size;          // bytes written in them
    uint64_t err_size;
    gbuffer_t *out_partial;     // stdout from its last newline
    gbuffer_t *err_tail;        // the end of stderr
    char *out_header;           // the csv header, first line of stdout

    BOOL child_exited;
    BOOL output_ended;
    BOOL stopping;              // a pause asked the end
    BOOL start_pending;         // a play came while the last run was ending
    int exit_code;
    time_t started_at;

    json_t *jn_run;             // the run: the stats and run-status give a copy of it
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

    priv->timer = gobj_create_pure_child(gobj_name(gobj), C_TIMER, 0, gobj);

    /*
     *  SERVICE subscription model
     */
    hgobj subscriber = (hgobj)gobj_read_pointer_attr(gobj, "subscriber");
    if(subscriber) {
        gobj_subscribe_event(gobj, NULL, NULL, subscriber);
    } else if(gobj_is_pure_child(gobj)) {
        subscriber = gobj_parent(gobj);
        gobj_subscribe_event(gobj, NULL, NULL, subscriber);
    }

    priv->pid = -1;
    priv->pidfd = -1;
    priv->out_fd = -1;
    priv->err_fd = -1;
    priv->out_file = -1;
    priv->err_file = -1;

    priv->params = json_deep_copy(gobj_read_json_attr(gobj, "params"));
    priv->tool_dirs = json_object();
    priv->to_unpack = json_array();

    priv->jn_run = json_pack("{s:s}", "state", "idle");
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    JSON_DECREF(priv->params)
    JSON_DECREF(priv->tool_dirs)
    JSON_DECREF(priv->to_unpack)
    JSON_DECREF(priv->jn_run)
    GBUFFER_DECREF(priv->out_partial)
    GBUFFER_DECREF(priv->err_tail)
    GBMEM_FREE(priv->out_header)
}

/***************************************************************************
 *  The start time of a process (field 22 of /proc/<pid>/stat), 0 if it is
 *  gone or cannot be read: with the pid it names THAT process, and not
 *  another one that took its number.
 ***************************************************************************/
PRIVATE uint64_t process_start_time(pid_t pid)
{
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "/proc/%d/stat", (int)pid);
    int fd = open(path, O_RDONLY|O_CLOEXEC);
    if(fd < 0) {
        return 0;   // the process is gone: not an error
    }
    char bf[1024];
    ssize_t n = read(fd, bf, sizeof(bf)-1);
    close(fd);
    if(n <= 0) {
        return 0;
    }
    bf[n] = 0;
    char *p = strrchr(bf, ')');     // the name can hold blanks and ')'
    if(!p) {
        return 0;
    }
    p++;
    /*  After ')' come field 3 (state) and on: starttime is field 22  */
    int field = 2;
    char *save = NULL;
    for(char *tok = strtok_r(p, " ", &save); tok; tok = strtok_r(NULL, " ", &save)) {
        field++;
        if(field == 22) {
            return strtoull(tok, NULL, 10);
        }
    }
    return 0;
}

/***************************************************************************
 *  The run of a previous life that is still alive: the yuno died with it
 *  running, and its group outlived the yuno. Killed, with a WARNING.
 ***************************************************************************/
PRIVATE void kill_run_of_previous_life(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(empty_string(priv->base_dir)) {
        return; // Error already logged: no store
    }
    char runs_dir[PATH_MAX];
    if(!build_path(runs_dir, sizeof(runs_dir), priv->base_dir, "runs", NULL)) {
        return; // Error already logged
    }
    DIR *d = opendir(runs_dir);
    if(!d) {
        return; // no runs yet: not an error
    }
    char last[NAME_MAX+1] = {0};
    struct dirent *ent;
    while((ent = readdir(d)) != NULL) {
        if(ent->d_name[0] == '.') {
            continue;
        }
        if(strcmp(ent->d_name, last) > 0) {
            snprintf(last, sizeof(last), "%s", ent->d_name);
        }
    }
    closedir(d);
    if(empty_string(last)) {
        return;
    }

    char dir[PATH_MAX];
    if(!build_path(dir, sizeof(dir), runs_dir, last, NULL)) {
        return; // Error already logged
    }
    json_t *jn_run = load_json_from_file(gobj, dir, RUN_FILE, 0);
    if(!jn_run) {
        return; // a run killed before it wrote its file
    }
    pid_t pid = (pid_t)kw_get_int(gobj, jn_run, "pid", 0, 0);
    uint64_t start_time = (uint64_t)kw_get_int(gobj, jn_run, "start_time", 0, 0);
    BOOL ended = kw_has_key(jn_run, "ended_at");
    if(!ended && pid > 1 && start_time && process_start_time(pid) == start_time) {
        kill(-pid, SIGKILL);
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_OPERATIONAL,
            "msg",          "%s", "a run of a previous life was still alive: its group killed",
            "pid",          "%d", (int)pid,
            "run_dir",      "%s", dir,
            NULL
        );
        json_object_set_new(jn_run, "ended_at", json_integer((json_int_t)time(NULL)));
        json_object_set_new(jn_run, "stopped_by", json_string("killed at the next start"));
        save_json_to_file(gobj, dir, RUN_FILE, 02770, 0660, 0, TRUE, FALSE, json_incref(jn_run));
    }
    JSON_DECREF(jn_run)
}

/***************************************************************************
 *  Open the treedb of the tools, in the store of the realm. With the
 *  treedb API on a C_TRANGER, not through C_TREEDB: its commands ask the
 *  C_AUTHZ of the yuno, and this yuno has no users of its own (its
 *  commands come through the agent, which checks who asks).
 ***************************************************************************/
PRIVATE int open_tools_treedb(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char path[PATH_MAX];
    if(!yuneta_realm_store_dir(
        path,
        sizeof(path),
        gobj_yuno_role(),
        gobj_yuno_realm_owner(),
        gobj_yuno_realm_id(),
        "",  // tenant
        gobj_yuno_role_plus_name(),
        TRUE
    )) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot build or create the store directory",
            NULL
        );
        return -1;
    }
    snprintf(priv->base_dir, sizeof(priv->base_dir), "%s", path);

    json_t *kw_tranger = json_pack("{s:s, s:s, s:b, s:s, s:i, s:i, s:s}",
        "path", path,
        "database", TOOLS_DATABASE,
        "master", 1,
        "filename_mask", "%Y",
        "xpermission", 02770,
        "rpermission", 0660,
        "keys_file", gobj_read_str_attr(gobj, "keys_file")
    );
    char name[NAME_MAX];
    snprintf(name, sizeof(name), "tranger_%s", gobj_name(gobj));
    priv->gobj_tranger = gobj_create_service(name, C_TRANGER, kw_tranger, gobj);
    if(!priv->gobj_tranger) {
        return -1;  // Error already logged
    }
    gobj_start(priv->gobj_tranger);
    priv->tranger = gobj_read_pointer_attr(priv->gobj_tranger, "tranger");
    if(!priv->tranger) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "C_TRANGER gave no tranger handle",
            NULL
        );
        return -1;
    }

    helper_quote2doublequote(treedb_schema_program_runner);
    json_t *jn_schema = legalstring2json(treedb_schema_program_runner, TRUE);
    if(!jn_schema) {
        priv->tranger = NULL;
        return -1;  // Error already logged
    }
    if(!treedb_open_db(priv->tranger, TREEDB_NAME, jn_schema, "persistent,impose")) {
        priv->tranger = NULL;
        return -1;  // Error already logged
    }
    treedb_set_files_limits(
        priv->tranger,
        TREEDB_NAME,
        gobj_read_integer_attr(gobj, "files_max_size"),
        json_pack("[s,s,s]", "application/gzip", "application/x-gzip", "application/x-xz")
    );
    return 0;
}

/***************************************************************************
 *  Close the treedb of the tools
 ***************************************************************************/
PRIVATE void close_tools_treedb(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->tranger) {
        treedb_close_db(priv->tranger, TREEDB_NAME);
        priv->tranger = NULL;
    }
    if(priv->gobj_tranger) {
        gobj_stop(priv->gobj_tranger);
        EXEC_AND_RESET(gobj_destroy, priv->gobj_tranger)
    }
}

/***************************************************************************
 *      Framework Method start
 *  The treedb of the tools opens at start, and not at play: the tools are
 *  installed with the yuno running and not playing, before a run.
 ***************************************************************************/
PRIVATE int mt_start(hgobj gobj)
{
    if(open_tools_treedb(gobj) < 0) {
        // Error already logged: the yuno lives, and says no tool is installed
    }
    kill_run_of_previous_life(gobj);
    return 0;
}

/***************************************************************************
 *      Framework Method stop
 ***************************************************************************/
PRIVATE int mt_stop(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    clear_timeout(priv->timer);

    priv->start_pending = FALSE;
    BOOL in_run = (gobj_in_this_state(gobj, ST_RUNNING) || gobj_in_this_state(gobj, ST_STOPPING));
    if(priv->pid > 0) {
        if(in_run) {
            json_object_set_new(priv->jn_run, "stopped_by", json_string("stop of the yuno"));
        }
        kill_run_group(gobj);
        if(!priv->child_exited) {
            waitpid(priv->pid, NULL, 0);    // after a SIGKILL: no wait worth the name
            priv->child_exited = TRUE;
            priv->exit_code = 128 + SIGKILL;
        }
    }
    stop_child_watch(gobj);
    close_outputs(gobj);
    if(in_run) {
        end_run(gobj);
    } else if(!empty_string(priv->unpack_tmp)) {
        rmrdir(priv->unpack_tmp);
        priv->unpack_tmp[0] = 0;
        priv->pid = -1;
    }
    gobj_change_state(gobj, ST_IDLE);

    close_tools_treedb(gobj);
    return 0;
}

/***************************************************************************
 *      Framework Method play
 *  A run starts in the machine, from an event: one that cannot start
 *  leaves the service playing, with the cause in the log and in the stats.
 ***************************************************************************/
PRIVATE int mt_play(hgobj gobj)
{
    gobj_post_event(gobj, EV_START_RUN, json_object(), gobj);
    return 0;
}

/***************************************************************************
 *      Framework Method pause
 ***************************************************************************/
PRIVATE int mt_pause(hgobj gobj)
{
    if(!gobj_in_this_state(gobj, ST_IDLE)) {
        gobj_send_event(gobj, EV_STOP_RUN, json_object(), gobj);
    }
    return 0;
}

/***************************************************************************
 *      Framework Method stats
 *  The stats give a copy of the run under `run`. The run is no counter: a
 *  __reset__ leaves it as it is (the stats parser resets the counters, and
 *  program_runner has none). Up to 7.34.35 the run was in gobj_jn_stats(),
 *  with the parameters and the tools by reference, and the __reset__ of the
 *  stats parser, which zeroes every number, boolean and array that it finds
 *  there at any depth, zeroed the parameters of the next run.
 ***************************************************************************/
PRIVATE json_t *mt_stats(hgobj gobj, const char *stats, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_data = build_stats(gobj, stats, kw_incref(kw), src);
    if(empty_string(stats) || strcmp(stats, "__reset__")==0 || strstr(stats, "run")) {
        json_object_set_new(jn_data, "run", json_deep_copy(priv->jn_run));
    }

    KW_DECREF(kw)
    return build_stats_response(
        gobj,
        0,          // result
        0,          // jn_comment
        0,          // jn_schema
        jn_data     // jn_data, owned
    );
}




                    /***************************
                     *      Commands
                     ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_help(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    KW_INCREF(kw);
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

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_authzs(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    /*
     *  The authzs doc is a LIST: it goes in `jn_data`, never in
     *  `jn_comment`, which must be a json string -- the client reads it
     *  with kw_get_str(). And a command handler must always come back
     *  through msg_iev_build_response(): it is what sets `__md_iev__`
     *  back, and an answer without it never reaches the requester.
     */
    KW_INCREF(kw)
    json_t *jn_resp = gobj_build_authzs_doc(gobj, cmd, kw);
    return msg_iev_build_response(
        gobj,
        0,
        0,
        0,
        jn_resp,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_run_status(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_data = json_deep_copy(priv->jn_run);
    json_object_set_new(jn_data, "fsm_state", json_string(gobj_current_state(gobj)));
    json_object_set(jn_data, "next_params", priv->params);
    return msg_iev_build_response(gobj, 0, 0, 0, jn_data, kw);
}

/***************************************************************************
 *  The names of the run directories, newest first
 ***************************************************************************/
PRIVATE int cmp_names_desc(const void *a, const void *b)
{
    return -strcmp(*(const char * const *)a, *(const char * const *)b);
}

PRIVATE json_t *list_runs(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_runs = json_array();
    char runs_dir[PATH_MAX];
    if(empty_string(priv->base_dir) ||
            !build_path(runs_dir, sizeof(runs_dir), priv->base_dir, "runs", NULL)) {
        return jn_runs; // Error already logged
    }
    DIR *d = opendir(runs_dir);
    if(!d) {
        return jn_runs; // no runs yet
    }
    json_t *jn_names = json_array();
    struct dirent *ent;
    while((ent = readdir(d)) != NULL) {
        if(ent->d_name[0] != '.') {
            json_array_append_new(jn_names, json_string(ent->d_name));
        }
    }
    closedir(d);

    size_t n = json_array_size(jn_names);
    const char **names = n? gbmem_malloc(n * sizeof(char *)) : NULL;
    for(size_t i = 0; i < n && names; i++) {
        names[i] = json_string_value(json_array_get(jn_names, i));
    }
    if(names) {
        qsort(names, n, sizeof(char *), cmp_names_desc);
        for(size_t i = 0; i < n; i++) {
            json_array_append_new(jn_runs, json_string(names[i]));
        }
        GBMEM_FREE(names)
    }
    JSON_DECREF(jn_names)
    return jn_runs;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_runs(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_data = json_array();
    json_t *jn_names = list_runs(gobj);
    size_t idx; json_t *jn_name;
    json_array_foreach(jn_names, idx, jn_name) {
        char dir[PATH_MAX];
        if(!build_path(dir, sizeof(dir), priv->base_dir, "runs", json_string_value(jn_name), NULL)) {
            continue;   // Error already logged
        }
        json_t *jn_run = load_json_from_file(gobj, dir, RUN_FILE, 0);
        if(!jn_run) {
            jn_run = json_object();
        }
        json_object_set_new(jn_run, "run", json_incref(jn_name));
        json_array_append_new(jn_data, jn_run);
    }
    JSON_DECREF(jn_names)
    return msg_iev_build_response(gobj, 0, 0, 0, jn_data, kw);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_params(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_data = json_pack("{s:O, s:O}",
        "params", priv->params,
        "config", gobj_read_json_attr(gobj, "params")
    );
    return msg_iev_build_response(gobj, 0, 0, 0, jn_data, kw);
}

/***************************************************************************
 *  The value of a parameter given as text (a line) or as json (a kw), in
 *  the type of its default. NULL when it does not read as that type.
 ***************************************************************************/
PRIVATE json_t *param_value_of(json_t *jn_default, json_t *jn_given)
{
    if(json_is_string(jn_default)) {
        if(json_is_string(jn_given)) {
            return json_incref(jn_given);
        }
        return NULL;
    }
    if(json_is_boolean(jn_default)) {
        if(json_is_boolean(jn_given)) {
            return json_incref(jn_given);
        }
        if(json_is_string(jn_given)) {
            const char *s = json_string_value(jn_given);
            if(strcasecmp(s, "true")==0 || strcmp(s, "1")==0) {
                return json_true();
            }
            if(strcasecmp(s, "false")==0 || strcmp(s, "0")==0) {
                return json_false();
            }
        }
        return NULL;
    }
    if(json_is_integer(jn_default)) {
        if(json_is_integer(jn_given)) {
            return json_incref(jn_given);
        }
        if(json_is_string(jn_given)) {
            const char *s = json_string_value(jn_given);
            char *end = NULL;
            errno = 0;
            long long v = strtoll(s, &end, 10);
            if(!empty_string(s) && end && *end == 0 && errno == 0) {
                return json_integer((json_int_t)v);
            }
        }
        return NULL;
    }
    if(json_is_real(jn_default)) {
        if(json_is_number(jn_given)) {
            return json_real(json_number_value(jn_given));
        }
        if(json_is_string(jn_given)) {
            const char *s = json_string_value(jn_given);
            char *end = NULL;
            errno = 0;
            double v = strtod(s, &end);
            if(!empty_string(s) && end && *end == 0 && errno == 0) {
                return json_real(v);
            }
        }
        return NULL;
    }
    return NULL;
}

/***************************************************************************
 *  A text given by set-params goes into an argument of the program: it
 *  must not be an option (a leading '-': node --require runs code), an
 *  absolute path or a way out of one ('..'), nor carry a control char.
 *  An url passes. NULL when it is good, else why not.
 ***************************************************************************/
PRIVATE const char *param_text_refused(const char *s)
{
    if(s[0] == '-') {
        return "starts with '-' (it would be an option of the program)";
    }
    if(s[0] == '/') {
        return "starts with '/' (an absolute path)";
    }
    if(strcmp(s, "..")==0 || strncmp(s, "../", 3)==0 || strstr(s, "/../") ||
            (strlen(s) >= 3 && strcmp(s + strlen(s) - 3, "/..")==0)) {
        return "has a '..' segment";
    }
    for(const unsigned char *c = (const unsigned char *)s; *c; c++) {
        if(*c < 0x20 || *c == 0x7F) {
            return "has a control character";
        }
    }
    return NULL;
}

/***************************************************************************
 *  Does `{<param>}` start an argument of the template? A negative number
 *  there is an argument that starts with '-': an option of the program.
 ***************************************************************************/
PRIVATE BOOL param_starts_an_argument(hgobj gobj, const char *param)
{
    char placeholder[NAME_MAX + 3];
    snprintf(placeholder, sizeof(placeholder), "{%s}", param);
    size_t len = strlen(placeholder);
    size_t idx; json_t *jn_arg;
    json_array_foreach(gobj_read_json_attr(gobj, "args"), idx, jn_arg) {
        const char *arg = json_string_value(jn_arg);
        if(arg && strncmp(arg, placeholder, len)==0) {
            return TRUE;
        }
    }
    return FALSE;
}

/***************************************************************************
 *  set-params <param>=<value> ...: all or nothing. The keys of those that
 *  relay the command are not parameters. command-yuno of the agent forwards
 *  its whole kw, the filter of the yuno included (id, service, realm_id, and
 *  yuno_disabled and yuno_running, which it adds itself to every one).
 *  command-agent of the controlcenter leaves its own keys in the kw it sends
 *  to the agent (agent_id, cmd2agent, agent_service). __*__ are the
 *  framework's. Up to 7.34.33 the yuno_* of the agent made every set-params
 *  through the agent fail, and a play after it ran with the configuration;
 *  up to 7.34.34 agent_id did the same through the controlcenter.
 ***************************************************************************/
PRIVATE BOOL is_key_of_a_relay(const char *key)
{
    return (strncmp(key, "__", 2)==0 ||
        strncmp(key, "yuno_", 5)==0 ||
        strcmp(key, "id")==0 ||
        strcmp(key, "service")==0 ||
        strcmp(key, "realm_id")==0 ||
        strcmp(key, "agent_id")==0 ||
        strcmp(key, "cmd2agent")==0 ||
        strcmp(key, "agent_service")==0)? TRUE : FALSE;
}

PRIVATE json_t *cmd_set_params(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_config = gobj_read_json_attr(gobj, "params");
    json_t *jn_new = json_deep_copy(priv->params);
    int changed = 0;
    const char *key; json_t *jn_given;
    json_object_foreach(kw, key, jn_given) {
        if(is_key_of_a_relay(key)) {
            continue;
        }
        json_t *jn_default = json_object_get(jn_config, key);
        if(!jn_default) {
            JSON_DECREF(jn_new)
            return msg_iev_build_response(gobj, -1,
                json_sprintf("%s: '%s' is no parameter of the configuration",
                    gobj_yuno_role_plus_name(), key),
                0, 0, kw
            );
        }
        json_t *jn_value = param_value_of(jn_default, jn_given);
        if(!jn_value) {
            JSON_DECREF(jn_new)
            return msg_iev_build_response(gobj, -1,
                json_sprintf("%s: parameter '%s' must be of the type of its default",
                    gobj_yuno_role_plus_name(), key),
                0, 0, kw
            );
        }
        const char *refused = json_is_string(jn_value)?
            param_text_refused(json_string_value(jn_value)) : NULL;
        if(!refused && json_is_number(jn_value) && param_starts_an_argument(gobj, key)) {
            gbuffer_t *gbuf = gbuffer_create(64, 64);
            if(gbuf) {
                param_text(jn_value, gbuf);
                if(gbuffer_leftbytes(gbuf) > 0 && *(char *)gbuffer_cur_rd_pointer(gbuf) == '-') {
                    refused = "is a negative number that starts an argument (it would be an option): "
                        "write it inside one, as --<option>={<param>}";
                }
                GBUFFER_DECREF(gbuf)
            }
        }
        if(refused) {
            JSON_DECREF(jn_value)
            JSON_DECREF(jn_new)
            return msg_iev_build_response(gobj, -1,
                json_sprintf("%s: parameter '%s' refused: its text %s",
                    gobj_yuno_role_plus_name(), key, refused),
                0, 0, kw
            );
        }
        json_object_set_new(jn_new, key, jn_value);
        changed++;
    }

    JSON_DECREF(priv->params)
    priv->params = jn_new;
    return msg_iev_build_response(gobj, 0,
        json_sprintf("%s: %d parameters set for the next run", gobj_yuno_role_plus_name(), changed),
        0, json_incref(priv->params), kw
    );
}

/***************************************************************************
 *  The asset id (the sha256 of the archive) that a tool node links
 ***************************************************************************/
PRIVATE BOOL archive_id_of_tool(json_t *jn_tool, char *id, int id_size)
{
    id[0] = 0;
    const char *ref = json_string_value(json_object_get(jn_tool, "archive"));
    if(empty_string(ref)) {
        return FALSE;
    }
    char topic[NAME_MAX];
    char hook[NAME_MAX];
    if(!decode_parent_ref(ref, topic, sizeof(topic), id, id_size, hook, sizeof(hook))) {
        return FALSE;
    }
    return !empty_string(id);
}

/***************************************************************************
 *  The directory where a tool is unpacked: tools/<sha256>
 ***************************************************************************/
PRIVATE char *tool_dir(hgobj gobj, const char *sha256, char *bf, size_t bfsize)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    return build_path(bf, bfsize, priv->base_dir, "tools", sha256, NULL);
}

/***************************************************************************
 *  The state of a tool of the configuration: installed, missing, mismatch.
 *  The blob of its archive in `archive`, when it is installed.
 ***************************************************************************/
PRIVATE const char *tool_state(
    hgobj gobj,
    const char *tool,
    const char *sha256,
    char *archive,
    size_t archive_size
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(archive) {
        archive[0] = 0;
    }
    if(!priv->tranger) {
        return "missing";
    }
    json_t *jn_tool = treedb_get_node(priv->tranger, TREEDB_NAME, TOOLS_TOPIC, tool);
    char id[NAME_MAX];
    if(!jn_tool || !archive_id_of_tool(jn_tool, id, sizeof(id))) {
        return "missing";
    }
    if(strcmp(id, sha256) != 0) {
        return "mismatch";
    }
    if(archive) {
        json_t *jn_asset = treedb_get_node(priv->tranger, TREEDB_NAME, TREEDB_ASSETS_TOPIC, id);
        const char *content_type = json_string_value(json_object_get(jn_asset, "content_type"));
        if(treedb_find_blob(
                priv->tranger, id, content_type? content_type : "", archive, archive_size) == TREEDB_BLOB_ERROR) {
            return "missing";   // Error already logged
        }
    }
    return "installed";
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_tools(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_data = json_array();
    const char *tool; json_t *jn_sha;
    json_object_foreach(gobj_read_json_attr(gobj, "tools"), tool, jn_sha) {
        const char *sha256 = json_string_value(jn_sha);
        json_t *jn_node = priv->tranger?
            treedb_get_node(priv->tranger, TREEDB_NAME, TOOLS_TOPIC, tool) : NULL;
        char id[NAME_MAX] = {0};
        if(jn_node) {
            archive_id_of_tool(jn_node, id, sizeof(id));
        }
        char dir[PATH_MAX];
        BOOL unpacked = (sha256 && tool_dir(gobj, sha256, dir, sizeof(dir)) && is_directory(dir));
        json_array_append_new(jn_data, json_pack("{s:s, s:s, s:s, s:s, s:s, s:b, s:s}",
            "tool", tool,
            "state", tool_state(gobj, tool, sha256? sha256 : "", NULL, 0),
            "sha256", sha256? sha256 : "",
            "installed_sha256", id,
            "tool_version", jn_node? kw_get_str(gobj, jn_node, "tool_version", "", 0) : "",
            "unpacked", unpacked,
            "dir", unpacked? dir : ""
        ));
    }
    return msg_iev_build_response(gobj, 0, 0, 0, jn_data, kw);
}

/***************************************************************************
 *  install-tool: the bytes are decoded ONCE, hashed against the sha256 of
 *  the configuration, and handed to the treedb by the gbuffer door: no
 *  other bytes are stored. Who may install is the agent's to check
 *  (command-yuno): this yuno has no users of its own.
 ***************************************************************************/
PRIVATE json_t *cmd_install_tool(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *tool = kw_get_str(gobj, kw, "tool", "", 0);
    const char *content64 = kw_get_str(gobj, kw, "content64", "", 0);
    const char *sha256 = json_string_value(json_object_get(gobj_read_json_attr(gobj, "tools"), tool));
    if(empty_string(tool) || empty_string(sha256)) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: the tool '%s' is not in the 'tools' of the configuration",
                gobj_yuno_role_plus_name(), tool),
            0, json_pack("{s:s}", "reason", "not-declared"), kw
        );
    }
    if(!priv->tranger) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: the treedb of the tools is not open", gobj_yuno_role_plus_name()),
            0, json_pack("{s:s}", "reason", "no-treedb"), kw
        );
    }
    size_t b64len = strlen(content64);
    json_int_t max_size = gobj_read_integer_attr(gobj, "files_max_size");
    if(b64len == 0 || (json_int_t)(b64len / 4 * 3) > max_size + 2) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: the archive is empty or over files_max_size (%ld bytes)",
                gobj_yuno_role_plus_name(), (long)max_size),
            0, json_pack("{s:s}", "reason", "bad-size"), kw
        );
    }
    gbuffer_t *gbuf = gbuffer_base64_to_binary_from_peer(gobj, content64, b64len);
    if(!gbuf) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: content64 is not base64", gobj_yuno_role_plus_name()),
            0, json_pack("{s:s}", "reason", "bad-base64"), kw
        );
    }
    size_t size = gbuffer_leftbytes(gbuf);
    char got[SHA256_HEX_LEN + 1];
    sha256_hex(gbuffer_cur_rd_pointer(gbuf), size, got, sizeof(got));
    if(strcmp(got, sha256) != 0) {
        GBUFFER_DECREF(gbuf)
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: the sha256 of these bytes is %s, the configuration declares %s for '%s'",
                gobj_yuno_role_plus_name(), got, sha256, tool),
            0, json_pack("{s:s, s:s, s:s}", "reason", "sha256-mismatch", "sha256", got, "declared", sha256), kw
        );
    }

    json_t *kw_node = json_pack("{s:s, s:s, s:s, s:s, s:I, s:{s:{s:i, s:I, s:s}}}",
        "id", tool,
        "tool_version", kw_get_str(gobj, kw, "tool_version", "", 0),
        "description", kw_get_str(gobj, kw, "description", "", 0),
        "installed_by", kw_get_str(gobj, kw, "__username__", "", 0),
        "gbuffer", (json_int_t)(uintptr_t)gbuf,     // the kw owns it now
        "__files__", "archive",
            "offset", 0,
            "size", (json_int_t)size,
            "original_name", kw_get_str(gobj, kw, "original_name", "", 0)
    );
    /*
     *  A new archive of a tool already installed replaces it: the node goes
     *  and comes back (its old asset is left to the gc)
     */
    json_t *jn_old = treedb_get_node(priv->tranger, TREEDB_NAME, TOOLS_TOPIC, tool);
    if(jn_old && treedb_delete_node(priv->tranger, jn_old, json_pack("{s:b}", "force", 1)) < 0) {
        KW_DECREF(kw_node)
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: the treedb did not take out the old '%s': %s",
                gobj_yuno_role_plus_name(), tool, gobj_log_last_message()),
            0, json_pack("{s:s}", "reason", "refused"), kw
        );
    }
    json_t *jn_node = treedb_create_node(priv->tranger, TREEDB_NAME, TOOLS_TOPIC, kw_node);
    if(!jn_node) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: the treedb refused the archive of '%s': %s",
                gobj_yuno_role_plus_name(), tool, gobj_log_last_message()),
            0, json_pack("{s:s}", "reason", "refused"), kw
        );
    }
    if(jn_old) {
        json_decref(treedb_gc_files(priv->tranger, TREEDB_NAME, FALSE));
    }

    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INFO,
        "msg",          "%s", "tool installed",
        "tool",         "%s", tool,
        "sha256",       "%s", got,
        "size",         "%ld", (long)size,
        NULL
    );
    return msg_iev_build_response(gobj, 0,
        json_sprintf("%s: tool '%s' installed (%ld bytes)", gobj_yuno_role_plus_name(), tool, (long)size),
        0, json_pack("{s:s, s:s, s:I}", "tool", tool, "sha256", got, "size", (json_int_t)size), kw
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_remove_tool(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!gobj_in_this_state(gobj, ST_IDLE)) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: a run is going on: pause it first", gobj_yuno_role_plus_name()),
            0, json_pack("{s:s}", "reason", "busy"), kw
        );
    }
    const char *tool = kw_get_str(gobj, kw, "tool", "", 0);
    json_t *jn_tool = priv->tranger?
        treedb_get_node(priv->tranger, TREEDB_NAME, TOOLS_TOPIC, tool) : NULL;
    if(empty_string(tool) || !jn_tool) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: no tool '%s' is installed", gobj_yuno_role_plus_name(), tool),
            0, json_pack("{s:s}", "reason", "not-found"), kw
        );
    }
    char id[NAME_MAX];
    BOOL has_archive = archive_id_of_tool(jn_tool, id, sizeof(id));

    if(treedb_delete_node(priv->tranger, jn_tool, json_pack("{s:b}", "force", 1)) < 0) {
        return msg_iev_build_response(gobj, -1,
            json_sprintf("%s: the treedb did not delete '%s': %s",
                gobj_yuno_role_plus_name(), tool, gobj_log_last_message()),
            0, json_pack("{s:s}", "reason", "refused"), kw
        );
    }
    char dir[PATH_MAX];
    if(has_archive && tool_dir(gobj, id, dir, sizeof(dir)) && is_directory(dir)) {
        rmrdir(dir);
    }
    json_decref(treedb_gc_files(priv->tranger, TREEDB_NAME, FALSE));

    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INFO,
        "msg",          "%s", "tool removed",
        "tool",         "%s", tool,
        NULL
    );
    return msg_iev_build_response(gobj, 0,
        json_sprintf("%s: tool '%s' removed", gobj_yuno_role_plus_name(), tool),
        0, 0, kw
    );
}




                    /***************************
                     *      Local Methods
                     ***************************/




/***************************************************************************
 *  A parameter as the text of an argument
 ***************************************************************************/
PRIVATE void param_text(json_t *jn_value, gbuffer_t *gbuf)
{
    char bf[64];
    if(json_is_string(jn_value)) {
        if(!empty_string(json_string_value(jn_value))) {
            gbuffer_append_string(gbuf, json_string_value(jn_value));
        }
    } else if(json_is_integer(jn_value)) {
        snprintf(bf, sizeof(bf), "%lld", (long long)json_integer_value(jn_value));
        gbuffer_append_string(gbuf, bf);
    } else if(json_is_real(jn_value)) {
        snprintf(bf, sizeof(bf), "%.17g", json_real_value(jn_value));
        gbuffer_append_string(gbuf, bf);
    } else if(json_is_boolean(jn_value)) {
        gbuffer_append_string(gbuf, json_is_true(jn_value)? "true" : "false");
    }
}

/***************************************************************************
 *  A template with {<param>} and {tool:<name>} put in ({{ is a '{'), as a
 *  new json string; NULL, with the cause in `reason`, when it names an
 *  unknown parameter or tool. The parameters go only in the arguments
 *  (`with_params`): in `program`, `cwd` and `env` only the tools, or a
 *  parameter would choose the binary that runs, or its NODE_OPTIONS.
 ***************************************************************************/
PRIVATE json_t *expand_template(
    hgobj gobj,
    const char *tmpl,
    BOOL with_params,
    char *reason,
    size_t reason_size
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gbuffer_t *gbuf = gbuffer_create(256, 64*1024);
    if(!gbuf) {
        snprintf(reason, reason_size, "no memory to expand a template");
        return NULL;    // Error already logged
    }
    const char *p = tmpl;
    while(*p) {
        if(p[0] == '{' && p[1] == '{') {
            gbuffer_append(gbuf, "{", 1);
            p += 2;
            continue;
        }
        if(p[0] != '{') {
            gbuffer_append(gbuf, (void *)p, 1);
            p++;
            continue;
        }
        const char *end = strchr(p, '}');
        if(!end) {
            snprintf(reason, reason_size, "template with a '{' and no '}': '%s'", tmpl);
            GBUFFER_DECREF(gbuf)
            return NULL;
        }
        char name[NAME_MAX];
        snprintf(name, sizeof(name), "%.*s", (int)(end - p - 1), p + 1);
        if(strncmp(name, "tool:", 5)==0) {
            const char *dir = json_string_value(json_object_get(priv->tool_dirs, name + 5));
            if(!dir) {
                snprintf(reason, reason_size, "template names the tool '%s', not in 'tools'", name + 5);
                GBUFFER_DECREF(gbuf)
                return NULL;
            }
            gbuffer_append_string(gbuf, dir);
        } else {
            if(!with_params) {
                snprintf(reason, reason_size,
                    "the parameter '%s' is in program, cwd or env: they take only {tool:<name>}", name);
                GBUFFER_DECREF(gbuf)
                return NULL;
            }
            json_t *jn_value = json_object_get(priv->params, name);
            if(!jn_value) {
                snprintf(reason, reason_size, "template names the parameter '%s', not in 'params'", name);
                GBUFFER_DECREF(gbuf)
                return NULL;
            }
            param_text(jn_value, gbuf);
        }
        p = end + 1;
    }
    json_t *jn = json_stringn(gbuffer_cur_rd_pointer(gbuf), gbuffer_leftbytes(gbuf));
    GBUFFER_DECREF(gbuf)
    if(!jn) {
        snprintf(reason, reason_size, "template gives no text: '%s'", tmpl);
    }
    return jn;
}

/***************************************************************************
 *  Spawn a child: no shell, stdin /dev/null, stdout and stderr to the
 *  given fds, the default signals, a process group of its own when asked.
 *  Return its pid, or -1 with errno.
 ***************************************************************************/
PRIVATE pid_t spawn_child(
    const char *path,
    char *const argv[],
    char *const envp[],
    const char *cwd,
    int fd_in,      // -1: /dev/null
    int fd_out,
    int fd_err,
    BOOL own_group
)
{
    posix_spawn_file_actions_t actions;
    posix_spawnattr_t attr;
    posix_spawn_file_actions_init(&actions);
    if(fd_in >= 0) {
        posix_spawn_file_actions_adddup2(&actions, fd_in, 0);
    } else {
        posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0);
    }
    posix_spawn_file_actions_adddup2(&actions, fd_out, 1);
    posix_spawn_file_actions_adddup2(&actions, fd_err, 2);
    posix_spawn_file_actions_addclosefrom_np(&actions, 3);
    if(!empty_string(cwd)) {
        posix_spawn_file_actions_addchdir_np(&actions, cwd);
    }
    posix_spawnattr_init(&attr);
    sigset_t no_signals, all_signals;
    sigemptyset(&no_signals);
    sigfillset(&all_signals);
    posix_spawnattr_setsigmask(&attr, &no_signals);
    posix_spawnattr_setsigdefault(&attr, &all_signals);
    short flags = POSIX_SPAWN_SETSIGMASK|POSIX_SPAWN_SETSIGDEF;
    if(own_group) {
        posix_spawnattr_setpgroup(&attr, 0);
        flags |= POSIX_SPAWN_SETPGROUP;
    }
    posix_spawnattr_setflags(&attr, flags);

    pid_t pid = -1;
    mode_t own_umask = umask((mode_t)umask_of_children());
    int err = posix_spawn(&pid, path, &actions, &attr, argv, envp);
    umask(own_umask);
    posix_spawn_file_actions_destroy(&actions);
    posix_spawnattr_destroy(&attr);
    if(err != 0) {
        errno = err;
        return -1;
    }
    return pid;
}

/***************************************************************************
 *  Watch the end of the child with a pidfd polled by the loop
 ***************************************************************************/
PRIVATE int watch_child(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->pidfd = (int)syscall(SYS_pidfd_open, priv->pid, 0);
    if(priv->pidfd < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "pidfd_open() of a child FAILED: it is killed",
            "pid",          "%d", (int)priv->pid,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return -1;
    }
    priv->yev_child = yev_create_poll_event(
        yuno_event_loop(),
        yev_child_callback,
        gobj,
        priv->pidfd,
        POLLIN
    );
    if(!priv->yev_child || yev_start_event(priv->yev_child) < 0) {
        return -1;  // Error already logged
    }
    return 0;
}

/***************************************************************************
 *  Destroy an event of the run, waiting or not: no callback comes after
 ***************************************************************************/
PRIVATE void end_event(yev_event_h yev_event)
{
    if(yev_event_is_running(yev_event)) {
        yev_stop_event(yev_event);
    }
    yev_destroy_event(yev_event);
}

/***************************************************************************
 *  Stop watching the child: its event destroyed, its pidfd closed
 ***************************************************************************/
PRIVATE void stop_child_watch(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    EXEC_AND_RESET(end_event, priv->yev_child)
    if(priv->pidfd >= 0) {
        close(priv->pidfd);
        priv->pidfd = -1;
    }
}

/***************************************************************************
 *  SIGKILL to the group of the run (the program and what it started)
 ***************************************************************************/
PRIVATE void kill_run_group(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->pid > 1 && gobj_in_this_state(gobj, ST_PREPARING)) {
        kill(priv->pid, SIGKILL);   // a tar, in no group of its own
        return;
    }
    if(priv->pid > 1) {
        if(kill(-priv->pid, SIGKILL) < 0 && errno != ESRCH) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "kill() of the group of the run FAILED",
                "pid",          "%d", (int)priv->pid,
                "errno",        "%d", errno,
                "serrno",       "%s", strerror(errno),
                NULL
            );
        }
    }
}

/***************************************************************************
 *  The end of the child, told by its pidfd: an event of the machine
 ***************************************************************************/
PRIVATE int yev_child_callback(yev_event_h yev_event)
{
    hgobj gobj = yev_get_gobj(yev_event);
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    BOOL exited = (yev_get_state(yev_event) == YEV_ST_IDLE)? TRUE : FALSE;
    stop_child_watch(gobj);
    if(!exited || priv->pid <= 0) {
        return 0;   // stopped by this yuno, the child already reaped
    }

    int status = 0;
    pid_t pid = waitpid(priv->pid, &status, 0);
    int exit_code;
    if(pid < 0) {
        exit_code = -1;
    } else if(WIFEXITED(status)) {
        exit_code = WEXITSTATUS(status);
    } else {
        exit_code = 128 + (WIFSIGNALED(status)? WTERMSIG(status) : 0);
    }
    gobj_send_event(gobj, EV_CHILD_EXITED, json_pack("{s:i}", "exit_code", exit_code), gobj);
    return 0;
}

/***************************************************************************
 *  The bytes of the UTF-8 character at `s`, 0 if it is not one
 ***************************************************************************/
PRIVATE size_t utf8_char_size(const unsigned char *s, size_t left)
{
    size_t n = 0;
    unsigned char min = 0x80;   // of the second byte
    unsigned char max = 0xBF;

    if(s[0] < 0x80) {
        return 1;
    } else if(s[0] >= 0xC2 && s[0] <= 0xDF) {
        n = 2;
    } else if(s[0] >= 0xE0 && s[0] <= 0xEF) {
        n = 3;
        if(s[0] == 0xE0) {
            min = 0xA0;     // overlong
        } else if(s[0] == 0xED) {
            max = 0x9F;     // surrogates
        }
    } else if(s[0] >= 0xF0 && s[0] <= 0xF4) {
        n = 4;
        if(s[0] == 0xF0) {
            min = 0x90;     // overlong
        } else if(s[0] == 0xF4) {
            max = 0x8F;     // above U+10FFFF
        }
    }
    if(n == 0 || n > left || s[1] < min || s[1] > max) {
        return 0;
    }
    for(size_t i = 2; i < n; i++) {
        if(s[i] < 0x80 || s[i] > 0xBF) {
            return 0;
        }
    }
    return n;
}

/***************************************************************************
 *  What the program wrote goes in a json: a byte that is not UTF-8 is a '?'
 ***************************************************************************/
PRIVATE void make_utf8(char *bf, size_t len)
{
    size_t i = 0;
    while(i < len) {
        size_t n = utf8_char_size((const unsigned char *)bf + i, len - i);
        if(n == 0) {
            bf[i] = '?';
            n = 1;
        }
        i += n;
    }
}

/***************************************************************************
 *  A complete line of stdout: the header (csv), or the last line
 ***************************************************************************/
PRIVATE void take_stdout_line(hgobj gobj, char *line, size_t len)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    make_utf8(line, len);
    if(len > 0 && line[len-1] == '\r') {
        len--;
    }
    BOOL csv = strcmp(gobj_read_str_attr(gobj, "stdout_format"), "csv")==0;
    if(csv && !priv->out_header) {
        priv->out_header = gbmem_strndup(line, len);
        return;
    }
    json_t *jn_last;
    if(csv) {
        jn_last = json_object();
        char *values = gbmem_strndup(line, len);
        char *header = gbmem_strdup(priv->out_header);
        char *rest_h = header;
        char *rest_v = values;
        char *h = rest_h? strsep(&rest_h, ",") : NULL;
        char *v = rest_v? strsep(&rest_v, ",") : NULL;
        while(h && v) {
            char *end = NULL;
            double d = strtod(v, &end);
            if(*v && end && *end == 0) {
                if(strchr(v, '.') || strchr(v, 'e') || strchr(v, 'E')) {
                    json_object_set_new(jn_last, h, json_real(d));
                } else {
                    json_object_set_new(jn_last, h, json_integer((json_int_t)strtoll(v, NULL, 10)));
                }
            } else {
                json_object_set_new(jn_last, h, json_string(v));
            }
            h = rest_h? strsep(&rest_h, ",") : NULL;
            v = rest_v? strsep(&rest_v, ",") : NULL;
        }
        GBMEM_FREE(values)
        GBMEM_FREE(header)
        drop_binary_keys(jn_last);
    } else {
        jn_last = json_pack("{s:s%}", "line", line, len);
    }
    if(jn_last) {
        json_object_set_new(priv->jn_run, "last", jn_last);
    }
}

/***************************************************************************
 *  A file of the run gets no more: closed
 ***************************************************************************/
PRIVATE void close_output_file(hgobj gobj, BOOL is_stdout)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    int *fd_file = is_stdout? &priv->out_file : &priv->err_file;
    if(*fd_file >= 0) {
        close(*fd_file);
        *fd_file = -1;
    }
}

/***************************************************************************
 *  What the program wrote: into the file of the run, and into the lines
 *  and the tail the yuno keeps
 ***************************************************************************/
PRIVATE void take_output(hgobj gobj, BOOL is_stdout, const char *data, size_t len)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    int fd_file = is_stdout? priv->out_file : priv->err_file;
    if(fd_file >= 0) {
        uint64_t *size = is_stdout? &priv->out_size : &priv->err_size;
        json_int_t max_size = gobj_read_integer_attr(gobj, "output_max_size");
        size_t to_write = len;
        if(max_size > 0 && *size + len > (uint64_t)max_size) {
            to_write = *size < (uint64_t)max_size? (size_t)((uint64_t)max_size - *size) : 0;
        }
        size_t done = 0;
        while(done < to_write) {
            ssize_t w = write(fd_file, data + done, to_write - done);
            if(w < 0) {
                if(errno == EINTR) {
                    continue;
                }
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_SYSTEM,
                    "msg",          "%s", "cannot write the output of the run: the rest is not kept on disk",
                    "run_dir",      "%s", priv->run_dir,
                    "errno",        "%d", errno,
                    "serrno",       "%s", strerror(errno),
                    NULL
                );
                close_output_file(gobj, is_stdout);
                break;
            }
            done += (size_t)w;
        }
        *size += done;
        if(done == to_write && to_write < len) {
            const char *name = is_stdout? STDOUT_FILE : STDERR_FILE;
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_OPERATIONAL,
                "msg",          "%s", "the output of the run is over output_max_size: the rest is not kept on disk",
                "file",         "%s", name,
                "run_dir",      "%s", priv->run_dir,
                "output_max_size", "%ld", (long)max_size,
                NULL
            );
            json_t *jn_cut = json_object_get(priv->jn_run, "output_cut");
            if(!jn_cut) {
                jn_cut = json_array();
                json_object_set_new(priv->jn_run, "output_cut", jn_cut);
            }
            json_array_append_new(jn_cut, json_string(name));
            close_output_file(gobj, is_stdout);
        }
    }

    if(!is_stdout) {
        gbuffer_append(priv->err_tail, (void *)data, len);
        if(gbuffer_leftbytes(priv->err_tail) > 2*TAIL_MAX) {
            size_t left = gbuffer_leftbytes(priv->err_tail);
            gbuffer_t *tail = gbuffer_create(4*TAIL_MAX, 4*TAIL_MAX);
            if(tail) {
                gbuffer_append(tail, gbuffer_cur_rd_pointer(priv->err_tail) + (left - TAIL_MAX), TAIL_MAX);
                GBUFFER_DECREF(priv->err_tail)
                priv->err_tail = tail;
            }
        }
        return;
    }

    while(len > 0) {
        const char *nl = memchr(data, '\n', len);
        size_t piece = nl? (size_t)(nl - data) : len;
        size_t room = TAIL_MAX - gbuffer_leftbytes(priv->out_partial);
        gbuffer_append(priv->out_partial, (void *)data, piece < room? piece : room);
        if(!nl) {
            break;
        }
        take_stdout_line(gobj,
            gbuffer_cur_rd_pointer(priv->out_partial), gbuffer_leftbytes(priv->out_partial)
        );
        gbuffer_clear(priv->out_partial);
        data = nl + 1;
        len -= piece + 1;
    }
}

/***************************************************************************
 *  A read of a pipe of the program
 ***************************************************************************/
PRIVATE int yev_output_callback(yev_event_h yev_event)
{
    hgobj gobj = yev_get_gobj(yev_event);
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    BOOL is_stdout = (yev_event == priv->yev_out)? TRUE : FALSE;
    gbuffer_t *gbuf = yev_get_gbuf(yev_event);

    if(yev_get_state(yev_event) == YEV_ST_IDLE) {
        size_t len = gbuf? gbuffer_leftbytes(gbuf) : 0;
        if(gobj_trace_level(gobj) & TRACE_OUTPUT) {
            gobj_trace_dump(gobj, gbuffer_cur_rd_pointer(gbuf), len, "%s of the program",
                is_stdout? "stdout" : "stderr");
        }
        if(len > 0) {
            take_output(gobj, is_stdout, gbuffer_cur_rd_pointer(gbuf), len);
        }
        gbuffer_clear(gbuf);
        if(yev_start_event(yev_event) == 0) {
            return 0;
        }
        // Error already logged: nobody reads this pipe, it ends here
    }

    /*
     *  The end of the pipe (all its writers closed it), or an error
     */
    yev_destroy_event(yev_event);
    if(is_stdout) {
        priv->yev_out = 0;
        close(priv->out_fd);
        priv->out_fd = -1;
    } else {
        priv->yev_err = 0;
        close(priv->err_fd);
        priv->err_fd = -1;
    }
    if(!priv->yev_out && !priv->yev_err) {
        gobj_send_event(gobj, EV_OUTPUT_ENDED, json_object(), gobj);
    }
    return 0;
}

/***************************************************************************
 *  Close the pipes and the files of the run (the reads destroyed: no
 *  callback of them comes after this)
 ***************************************************************************/
PRIVATE void close_outputs(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    EXEC_AND_RESET(end_event, priv->yev_out)
    EXEC_AND_RESET(end_event, priv->yev_err)
    if(priv->out_fd >= 0) {
        close(priv->out_fd);
        priv->out_fd = -1;
    }
    if(priv->err_fd >= 0) {
        close(priv->err_fd);
        priv->err_fd = -1;
    }
    close_output_file(gobj, TRUE);
    close_output_file(gobj, FALSE);
}

/***************************************************************************
 *  A read event of a pipe
 ***************************************************************************/
PRIVATE yev_event_h read_pipe(hgobj gobj, int fd)
{
    yev_event_h yev = yev_create_read_event(
        yuno_event_loop(),
        yev_output_callback,
        gobj,
        fd,
        gbuffer_create(READ_SIZE, READ_SIZE)
    );
    if(!yev || yev_start_event(yev) < 0) {
        EXEC_AND_RESET(yev_destroy_event, yev)
        return 0;   // Error already logged
    }
    return yev;
}

/***************************************************************************
 *  Write the file of the run (run.json) from jn_run
 ***************************************************************************/
PRIVATE void save_run(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(empty_string(priv->run_dir)) {
        return;
    }
    save_json_to_file(gobj, priv->run_dir, RUN_FILE, 02770, 0660, 0, TRUE, FALSE,
        json_deep_copy(priv->jn_run)
    );
}

/***************************************************************************
 *  Keep the last `keep_runs` runs on disk
 ***************************************************************************/
PRIVATE void purge_runs(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_int_t keep = gobj_read_integer_attr(gobj, "keep_runs");
    if(keep < 1) {
        keep = 1;
    }
    json_t *jn_names = list_runs(gobj);     // newest first
    size_t idx; json_t *jn_name;
    json_array_foreach(jn_names, idx, jn_name) {
        if((json_int_t)idx < keep) {
            continue;
        }
        char dir[PATH_MAX];
        if(build_path(dir, sizeof(dir), priv->base_dir, "runs", json_string_value(jn_name), NULL)) {
            rmrdir(dir);
        }
    }
    JSON_DECREF(jn_names)
}

/***************************************************************************
 *  The run failed before its program ran: said once, in the log and in
 *  the stats
 ***************************************************************************/
PRIVATE void fail_run(hgobj gobj, const char *reason)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_OPERATIONAL,
        "msg",          "%s", "the run cannot start",
        "reason",       "%s", reason,
        NULL
    );
    json_object_set_new(priv->jn_run, "state", json_string("failed"));
    json_object_set_new(priv->jn_run, "reason", json_string(reason));
    json_object_set_new(priv->jn_run, "ended_at", json_integer((json_int_t)time(NULL)));
    save_run(gobj);
    priv->pid = -1;
    gobj_change_state(gobj, ST_IDLE);
}

/***************************************************************************
 *  The summary of the run: the last json document of stderr, one that
 *  starts a line with '{'
 ***************************************************************************/
PRIVATE json_t *summary_of_stderr(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char *bf = gbuffer_cur_rd_pointer(priv->err_tail);
    size_t len = gbuffer_leftbytes(priv->err_tail);
    if(strcmp(gobj_read_str_attr(gobj, "stderr_format"), "json")==0) {
        for(size_t i = len; i > 0; i--) {
            if(bf[i-1] == '{' && (i == 1 || bf[i-2] == '\n')) {
                json_t *jn = anystring2json_from_peer(gobj, bf + i - 1, len - (i - 1), NULL);
                if(json_is_object(jn)) {
                    return jn;
                }
                JSON_DECREF(jn)
                break;  // Error already logged
            }
        }
    }
    size_t from = len > 4096? len - 4096 : 0;
    for(int i = 0; i < 3 && from > 0 && ((unsigned char)bf[from] & 0xC0) == 0x80; i++) {
        from++;     // not in the middle of a character
    }
    make_utf8(bf + from, len - from);
    return json_pack("{s:s%}", "tail", bf + from, len - from);
}

/***************************************************************************
 *  The end of a run: the group killed (what is left of it), the outputs
 *  closed, the run written, the state back to idle
 ***************************************************************************/
PRIVATE void end_run(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    clear_timeout(priv->timer);
    kill_run_group(gobj);       // what the program left behind
    stop_child_watch(gobj);
    close_outputs(gobj);
    if(gbuffer_leftbytes(priv->out_partial) > 0) {
        take_stdout_line(gobj,
            gbuffer_cur_rd_pointer(priv->out_partial), gbuffer_leftbytes(priv->out_partial)
        );
        gbuffer_clear(priv->out_partial);
    }

    time_t now = time(NULL);
    json_object_set_new(priv->jn_run, "state", json_string("ended"));
    json_object_set_new(priv->jn_run, "ended_at", json_integer((json_int_t)now));
    json_object_set_new(priv->jn_run, "exit_code", json_integer(priv->exit_code));
    if(!kw_has_key(priv->jn_run, "stopped_by")) {
        json_object_set_new(priv->jn_run, "stopped_by", json_string("its own end"));
    }
    json_object_set_new(priv->jn_run, "summary", summary_of_stderr(gobj));
    save_run(gobj);

    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INFO,
        "msg",          "%s", "run ended",
        "pid",          "%d", (int)priv->pid,
        "exit_code",    "%d", priv->exit_code,
        "stopped_by",   "%s", kw_get_str(gobj, priv->jn_run, "stopped_by", "", 0),
        "seconds",      "%ld", (long)(now - priv->started_at),
        "run_dir",      "%s", priv->run_dir,
        NULL
    );

    priv->pid = -1;
    priv->start_time = 0;
    priv->stopping = FALSE;
    purge_runs(gobj);
    gobj_change_state(gobj, ST_IDLE);

    if(priv->start_pending) {
        priv->start_pending = FALSE;
        if(gobj_is_playing(gobj)) {
            gobj_post_event(gobj, EV_START_RUN, json_object(), gobj);
        }
    }
}

/***************************************************************************
 *  The directory of a new run: runs/<UTC time>, made unique
 ***************************************************************************/
PRIVATE int make_run_dir(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    time_t now = time(NULL);
    struct tm tm;
    gmtime_r(&now, &tm);
    char stamp[64];
    strftime(stamp, sizeof(stamp), "%Y%m%dT%H%M%SZ", &tm);
    for(int i = 0; i < 100; i++) {
        char name[NAME_MAX];
        if(i == 0) {
            snprintf(name, sizeof(name), "%s", stamp);
        } else {
            snprintf(name, sizeof(name), "%s-%d", stamp, i);
        }
        if(!build_path(priv->run_dir, sizeof(priv->run_dir), priv->base_dir, "runs", name, NULL)) {
            return -1;  // Error already logged
        }
        if(!is_directory(priv->run_dir)) {
            return mkrdir(priv->run_dir, 02770);
        }
    }
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_SYSTEM,
        "msg",          "%s", "too many runs in the same second",
        NULL
    );
    return -1;
}

/***************************************************************************
 *  The environment of the program: the yuno's, with `env` on top
 ***************************************************************************/
PRIVATE char **build_envp(hgobj gobj, json_t *jn_env)
{
    size_t n = 0;
    for(char **e = environ; e && *e; e++) {
        n++;
    }
    n += json_object_size(jn_env);
    char **envp = gbmem_malloc((n + 1) * sizeof(char *));
    if(!envp) {
        return NULL;    // Error already logged
    }
    size_t k = 0;
    for(char **e = environ; e && *e; e++) {
        const char *eq = strchr(*e, '=');
        if(eq) {
            char key[NAME_MAX];
            snprintf(key, sizeof(key), "%.*s", (int)(eq - *e), *e);
            if(json_object_get(jn_env, key)) {
                continue;   // `env` gives it
            }
        }
        envp[k++] = gbmem_strdup(*e);
    }
    const char *key; json_t *jn_value;
    json_object_foreach(jn_env, key, jn_value) {
        size_t len = strlen(key) + strlen(json_string_value(jn_value)) + 2;
        envp[k] = gbmem_malloc(len);
        if(envp[k]) {
            snprintf(envp[k], len, "%s=%s", key, json_string_value(jn_value));
            k++;
        }
    }
    envp[k] = NULL;
    return envp;
}

PRIVATE void free_envp(char **envp)
{
    for(char **e = envp; e && *e; e++) {
        gbmem_free(*e);
    }
    gbmem_free(envp);
}

/***************************************************************************
 *  Launch the program of the run
 ***************************************************************************/
PRIVATE void launch_program(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char reason[PATH_MAX + 256];

    /*
     *  The line, the directory, the environment: from the templates
     */
    json_t *jn_program = expand_template(gobj, gobj_read_str_attr(gobj, "program"), FALSE,
        reason, sizeof(reason));
    if(!jn_program) {
        fail_run(gobj, reason);
        return;
    }
    const char *program = json_string_value(jn_program);
    if(program[0] != '/' || access(program, X_OK) != 0) {
        snprintf(reason, sizeof(reason), "program '%s' is not an executable absolute path", program);
        JSON_DECREF(jn_program)
        fail_run(gobj, reason);
        return;
    }
    json_t *jn_argv = json_array();
    json_array_append(jn_argv, jn_program);
    size_t idx; json_t *jn_arg;
    json_array_foreach(gobj_read_json_attr(gobj, "args"), idx, jn_arg) {
        const char *tmpl = json_string_value(jn_arg)? json_string_value(jn_arg) : "";
        json_t *jn = expand_template(gobj, tmpl, TRUE, reason, sizeof(reason));
        if(!jn) {
            JSON_DECREF(jn_program)
            JSON_DECREF(jn_argv)
            fail_run(gobj, reason);
            return;
        }
        /*
         *  An argument that does not start with a literal of the template
         *  starts with what the parameters gave: it must not be an option.
         *  Checked on the argument built, whatever made it ({a}{b} with an
         *  empty a, a -0 of a real): set-params refuses most of them first.
         */
        BOOL literal_start = (tmpl[0] != '{' || tmpl[1] == '{');
        if(!literal_start && json_string_value(jn)[0] == '-') {
            snprintf(reason, sizeof(reason),
                "argument %d ('%s') starts with '-' and comes from parameters: it would be an option",
                (int)idx + 1, tmpl);
            JSON_DECREF(jn)
            JSON_DECREF(jn_program)
            JSON_DECREF(jn_argv)
            fail_run(gobj, reason);
            return;
        }
        json_array_append_new(jn_argv, jn);
    }
    json_t *jn_env = json_object();
    const char *key; json_t *jn_value;
    json_object_foreach(gobj_read_json_attr(gobj, "env"), key, jn_value) {
        json_t *jn = expand_template(gobj, json_string_value(jn_value)? json_string_value(jn_value) : "",
            FALSE, reason, sizeof(reason));
        if(!jn) {
            JSON_DECREF(jn_program)
            JSON_DECREF(jn_argv)
            JSON_DECREF(jn_env)
            fail_run(gobj, reason);
            return;
        }
        json_object_set_new(jn_env, key, jn);
    }

    if(make_run_dir(gobj) < 0) {
        JSON_DECREF(jn_program)
        JSON_DECREF(jn_argv)
        JSON_DECREF(jn_env)
        fail_run(gobj, "cannot make the directory of the run");
        return;
    }
    json_t *jn_cwd = expand_template(gobj, gobj_read_str_attr(gobj, "cwd"), FALSE,
        reason, sizeof(reason));
    if(!jn_cwd) {
        JSON_DECREF(jn_program)
        JSON_DECREF(jn_argv)
        JSON_DECREF(jn_env)
        fail_run(gobj, reason);
        return;
    }
    const char *cwd = empty_string(json_string_value(jn_cwd))? priv->run_dir : json_string_value(jn_cwd);

    /*
     *  The files of the run and the pipes
     */
    char path[PATH_MAX];
    int pipe_out[2] = {-1, -1};
    int pipe_err[2] = {-1, -1};
    BOOL ok = TRUE;
    if(build_path(path, sizeof(path), priv->run_dir, STDOUT_FILE, NULL)) {
        priv->out_file = open(path, O_WRONLY|O_CREAT|O_APPEND|O_CLOEXEC, 0660);
    }
    if(build_path(path, sizeof(path), priv->run_dir, STDERR_FILE, NULL)) {
        priv->err_file = open(path, O_WRONLY|O_CREAT|O_APPEND|O_CLOEXEC, 0660);
    }
    if(priv->out_file < 0 || priv->err_file < 0 ||
            pipe2(pipe_out, O_CLOEXEC) < 0 || pipe2(pipe_err, O_CLOEXEC) < 0) {
        snprintf(reason, sizeof(reason), "cannot open the files or the pipes of the run: %s", strerror(errno));
        ok = FALSE;
    }

    /*
     *  The program
     */
    if(ok) {
        size_t n = json_array_size(jn_argv);
        char **argv = gbmem_malloc((n + 1) * sizeof(char *));
        char **envp = build_envp(gobj, jn_env);
        if(!argv || !envp) {
            snprintf(reason, sizeof(reason), "no memory for the line of the program");
            ok = FALSE;
        } else {
            for(size_t i = 0; i < n; i++) {
                argv[i] = (char *)json_string_value(json_array_get(jn_argv, i));
            }
            argv[n] = NULL;
            priv->pid = spawn_child(program, argv, envp, cwd, -1, pipe_out[1], pipe_err[1], TRUE);
            if(priv->pid < 0) {
                snprintf(reason, sizeof(reason), "cannot run '%s': %s", program, strerror(errno));
                ok = FALSE;
            }
        }
        GBMEM_FREE(argv)
        if(envp) {
            free_envp(envp);
        }
    }
    if(pipe_out[1] >= 0) {
        close(pipe_out[1]);
    }
    if(pipe_err[1] >= 0) {
        close(pipe_err[1]);
    }
    priv->out_fd = pipe_out[0];
    priv->err_fd = pipe_err[0];

    if(ok) {
        priv->start_time = process_start_time(priv->pid);
        priv->started_at = time(NULL);
        priv->child_exited = FALSE;
        priv->output_ended = FALSE;
        priv->stopping = FALSE;
        priv->exit_code = 0;
        priv->out_size = 0;
        priv->err_size = 0;
        GBUFFER_DECREF(priv->out_partial)
        GBUFFER_DECREF(priv->err_tail)
        GBMEM_FREE(priv->out_header)
        priv->out_partial = gbuffer_create(4096, TAIL_MAX + 1);
        priv->err_tail = gbuffer_create(4096, 4*TAIL_MAX);
        priv->yev_out = read_pipe(gobj, priv->out_fd);
        priv->yev_err = read_pipe(gobj, priv->err_fd);
        if(!priv->out_partial || !priv->err_tail || !priv->yev_out || !priv->yev_err ||
                watch_child(gobj) < 0) {
            snprintf(reason, sizeof(reason), "cannot watch the program");
            kill_run_group(gobj);
            waitpid(priv->pid, NULL, 0);
            ok = FALSE;
        }
    }
    if(!ok) {
        stop_child_watch(gobj);
        close_outputs(gobj);
        JSON_DECREF(jn_program)
        JSON_DECREF(jn_argv)
        JSON_DECREF(jn_env)
        JSON_DECREF(jn_cwd)
        fail_run(gobj, reason);
        return;
    }

    json_object_set_new(priv->jn_run, "state", json_string("running"));
    json_object_set_new(priv->jn_run, "pid", json_integer(priv->pid));
    json_object_set_new(priv->jn_run, "start_time", json_integer((json_int_t)priv->start_time));
    json_object_set_new(priv->jn_run, "started_at", json_integer((json_int_t)priv->started_at));
    json_object_set_new(priv->jn_run, "argv", json_incref(jn_argv));
    json_object_set_new(priv->jn_run, "cwd", json_string(cwd));
    json_object_set_new(priv->jn_run, "params", json_deep_copy(priv->params));
    json_object_set_new(priv->jn_run, "tools", json_deep_copy(gobj_read_json_attr(gobj, "tools")));
    json_object_set_new(priv->jn_run, "run_dir", json_string(priv->run_dir));
    save_run(gobj);

    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INFO,
        "msg",          "%s", "run started",
        "pid",          "%d", (int)priv->pid,
        "program",      "%s", program,
        "run_dir",      "%s", priv->run_dir,
        NULL
    );
    JSON_DECREF(jn_program)
    JSON_DECREF(jn_argv)
    JSON_DECREF(jn_env)
    JSON_DECREF(jn_cwd)
    gobj_change_state(gobj, ST_RUNNING);
}

/***************************************************************************
 *  The archive of a tool in clear, for tar, when the store has it encrypted:
 *  a file in memory with no name. On disk a crash would leave it there.
 *  Return its fd, -1 when the archive is not encrypted (tar reads it from
 *  its path), or -2 (logged)
 ***************************************************************************/
PRIVATE int open_encrypted_archive(hgobj gobj, const char *sha256)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_asset = treedb_get_node(priv->tranger, TREEDB_NAME, TREEDB_ASSETS_TOPIC, sha256);
    const char *content_type = json_string_value(json_object_get(jn_asset, "content_type"));
    if(!content_type) {
        content_type = "";
    }
    if(treedb_find_blob(priv->tranger, sha256, content_type, NULL, 0) != TREEDB_BLOB_ENCRYPTED) {
        return -1;
    }
    gbuffer_t *gbuf = treedb_read_blob(priv->tranger, sha256, content_type);
    if(!gbuf) {
        return -2;  // Error already logged
    }
    int fd = memfd_create("archive", MFD_CLOEXEC);
    const char *failed = fd < 0? "memfd_create": NULL;
    while(!failed && gbuffer_leftbytes(gbuf) > 0) {
        ssize_t n = write(fd, gbuffer_cur_rd_pointer(gbuf), gbuffer_leftbytes(gbuf));
        if(n <= 0) {
            failed = "write";
        } else {
            gbuffer_get(gbuf, (size_t)n);
        }
    }
    if(failed) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot put the archive of a tool in memory",
            "call",         "%s", failed,
            "sha256",       "%s", sha256,
            "size",         "%ld", (long)gbuffer_totalbytes(gbuf),
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        if(fd >= 0) {
            close(fd);
        }
        fd = -2;
    }
    GBUFFER_DECREF(gbuf)
    return fd;
}

/***************************************************************************
 *  Unpack the next tool, or launch the program when all are unpacked
 ***************************************************************************/
PRIVATE void unpack_next_tool(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(json_array_size(priv->to_unpack) == 0) {
        launch_program(gobj);
        return;
    }
    json_t *jn_next = json_array_get(priv->to_unpack, 0);
    const char *sha256 = kw_get_str(gobj, jn_next, "sha256", "", KW_REQUIRED);
    const char *archive = kw_get_str(gobj, jn_next, "archive", "", KW_REQUIRED);

    char tools_dir[PATH_MAX];
    char name[NAME_MAX];
    if(!build_path(tools_dir, sizeof(tools_dir), priv->base_dir, "tools", NULL) ||
            !build_path(priv->unpack_dir, sizeof(priv->unpack_dir), tools_dir, sha256, NULL)) {
        fail_run(gobj, "the path of a tool does not fit");
        return;
    }
    snprintf(name, sizeof(name), "%s.tmp", sha256);
    build_path(priv->unpack_tmp, sizeof(priv->unpack_tmp), tools_dir, name, NULL);
    snprintf(name, sizeof(name), "%s.log", sha256);
    build_path(priv->unpack_log, sizeof(priv->unpack_log), tools_dir, name, NULL);
    if(is_directory(priv->unpack_tmp)) {
        rmrdir(priv->unpack_tmp);
    }
    if(mkrdir(priv->unpack_tmp, 02770) < 0) {
        fail_run(gobj, "cannot make the directory to unpack a tool");
        return;
    }

    int fd_log = open(priv->unpack_log, O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC, 0660);
    if(fd_log < 0) {
        fail_run(gobj, "cannot open the log of tar");
        return;
    }
    int fd_archive = open_encrypted_archive(gobj, sha256);
    if(fd_archive == -2) {
        close(fd_log);
        fail_run(gobj, "cannot read the archive of a tool, it is encrypted: see the log");
        return;
    }
    const char *tar = gobj_read_str_attr(gobj, "tar_path");
    char *argv[] = {
        (char *)tar, "-xf", fd_archive >= 0? "/dev/stdin": (char *)archive,
        "-C", priv->unpack_tmp, "--no-same-owner", NULL
    };
    priv->pid = spawn_child(tar, argv, environ, NULL, fd_archive, fd_log, fd_log, FALSE);
    int spawn_errno = errno;
    close(fd_log);
    if(fd_archive >= 0) {
        close(fd_archive);  // tar has its own
    }
    if(priv->pid < 0) {
        char reason[PATH_MAX + 64];
        snprintf(reason, sizeof(reason), "cannot run '%s': %s", tar, strerror(spawn_errno));
        fail_run(gobj, reason);
        return;
    }
    if(watch_child(gobj) < 0) {
        kill(priv->pid, SIGKILL);
        waitpid(priv->pid, NULL, 0);
        stop_child_watch(gobj);
        fail_run(gobj, "cannot watch tar");
        return;
    }
    if(gobj_trace_level(gobj) & TRACE_RUNS) {
        gobj_log_debug(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "unpacking a tool",
            "tool",         "%s", kw_get_str(gobj, jn_next, "tool", "", 0),
            "archive",      "%s", archive,
            "dir",          "%s", priv->unpack_tmp,
            NULL
        );
    }
    json_object_set_new(priv->jn_run, "state", json_string("unpacking"));
    gobj_change_state(gobj, ST_PREPARING);
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  Start a run: the tools of the configuration, each installed with the
 *  sha256 it declares, are unpacked if they are not, then the program
 ***************************************************************************/
PRIVATE int ac_start_run(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!gobj_is_playing(gobj)) {
        KW_DECREF(kw);
        return 0;   // paused before the posted start was taken
    }

    priv->start_pending = FALSE;
    JSON_DECREF(priv->jn_run)
    priv->jn_run = json_pack("{s:s}", "state", "starting");
    priv->run_dir[0] = 0;
    priv->unpack_tmp[0] = 0;
    json_object_clear(priv->tool_dirs);
    json_array_clear(priv->to_unpack);

    const char *tool; json_t *jn_sha;
    json_object_foreach(gobj_read_json_attr(gobj, "tools"), tool, jn_sha) {
        const char *sha256 = json_string_value(jn_sha);
        char archive[PATH_MAX];
        const char *state = tool_state(gobj, tool, sha256? sha256 : "", archive, sizeof(archive));
        if(strcmp(state, "installed") != 0) {
            char reason[NAME_MAX + 128];
            snprintf(reason, sizeof(reason), "the tool '%s' is %s", tool, state);
            fail_run(gobj, reason);
            KW_DECREF(kw);
            return 0;
        }
        char dir[PATH_MAX];
        if(!tool_dir(gobj, sha256, dir, sizeof(dir))) {
            fail_run(gobj, "the path of a tool does not fit");
            KW_DECREF(kw);
            return 0;
        }
        json_object_set_new(priv->tool_dirs, tool, json_string(dir));
        if(!is_directory(dir)) {
            json_array_append_new(priv->to_unpack, json_pack("{s:s, s:s, s:s}",
                "tool", tool, "sha256", sha256, "archive", archive
            ));
        }
    }

    unpack_next_tool(gobj);

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  tar ended: the tool is in place, or the run fails with what tar said
 ***************************************************************************/
PRIVATE int ac_tar_exited(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    int exit_code = (int)kw_get_int(gobj, kw, "exit_code", -1, KW_REQUIRED);
    priv->pid = -1;
    if(exit_code != 0 || rename(priv->unpack_tmp, priv->unpack_dir) < 0) {
        char said[512] = {0};
        int fd = open(priv->unpack_log, O_RDONLY|O_CLOEXEC);
        if(fd >= 0) {
            ssize_t n = read(fd, said, sizeof(said)-1);
            said[n > 0? n : 0] = 0;
            close(fd);
        }
        char reason[1024];
        snprintf(reason, sizeof(reason), "tar ended with %d: %s", exit_code, said);
        rmrdir(priv->unpack_tmp);
        priv->unpack_tmp[0] = 0;
        fail_run(gobj, reason);
        KW_DECREF(kw);
        return 0;
    }
    unlink(priv->unpack_log);
    priv->unpack_tmp[0] = 0;
    json_array_remove(priv->to_unpack, 0);

    unpack_next_tool(gobj);

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  A pause while the tools are unpacked: tar killed, the run never starts
 ***************************************************************************/
PRIVATE int ac_cancel_unpack(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->pid > 0) {
        kill(priv->pid, SIGKILL);
        waitpid(priv->pid, NULL, 0);
        priv->pid = -1;
    }
    stop_child_watch(gobj);
    if(!empty_string(priv->unpack_tmp)) {
        rmrdir(priv->unpack_tmp);
        priv->unpack_tmp[0] = 0;
    }
    json_object_set_new(priv->jn_run, "state", json_string("idle"));
    json_object_set_new(priv->jn_run, "reason", json_string("paused while the tools were unpacked"));
    gobj_change_state(gobj, ST_IDLE);

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  The program ended: the run ends when its output ends too, or after
 *  LINGER_MS (something it started may still hold the pipes)
 ***************************************************************************/
PRIVATE int ac_program_exited(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->exit_code = (int)kw_get_int(gobj, kw, "exit_code", -1, KW_REQUIRED);
    priv->child_exited = TRUE;
    if(gobj_trace_level(gobj) & TRACE_RUNS) {
        gobj_log_debug(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "the program ended",
            "pid",          "%d", (int)priv->pid,
            "exit_code",    "%d", priv->exit_code,
            NULL
        );
    }
    if(priv->output_ended) {
        end_run(gobj);
    } else {
        set_timeout(priv->timer, LINGER_MS);
    }

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  The pipes of the program closed
 ***************************************************************************/
PRIVATE int ac_output_ended(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->output_ended = TRUE;
    if(priv->child_exited) {
        end_run(gobj);
    }

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  A pause: SIGTERM to the leader, SIGKILL to the group after stop_grace.
 *  If the program already ended by itself there is nobody to signal (its
 *  pid can be of another process now): the run ends with its linger
 ***************************************************************************/
PRIVATE int ac_stop_run(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->stopping = TRUE;
    json_object_set_new(priv->jn_run, "state", json_string("stopping"));
    if(priv->child_exited) {
        gobj_change_state(gobj, ST_STOPPING);
        KW_DECREF(kw);
        return 0;
    }

    json_object_set_new(priv->jn_run, "stopped_by", json_string("pause"));
    if(kill(priv->pid, SIGTERM) < 0 && errno != ESRCH) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "kill(SIGTERM) of the program FAILED",
            "pid",          "%d", (int)priv->pid,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
    }
    json_int_t grace = gobj_read_integer_attr(gobj, "stop_grace");
    set_timeout(priv->timer, (grace > 0? grace : 1) * 1000);
    gobj_change_state(gobj, ST_STOPPING);

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  A play while the last run is still ending (its drain): the next run
 *  starts when it ends
 ***************************************************************************/
PRIVATE int ac_start_when_ended(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->start_pending = TRUE;
    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INFO,
        "msg",          "%s", "play while the last run ends: the next run starts when it ends",
        "pid",          "%d", (int)priv->pid,
        NULL
    );

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  A pause while the last run is ending: the run that a play left pending
 *  does not start
 ***************************************************************************/
PRIVATE int ac_cancel_pending_start(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->start_pending = FALSE;

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  The timer of a run: the end of stop_grace (the program did not end:
 *  SIGKILL to the group), or the end of the linger (the program ended and
 *  something still holds its pipes: the run ends now)
 ***************************************************************************/
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->child_exited) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_OPERATIONAL,
            "msg",          "%s", "the program did not end in stop_grace: its group killed",
            "pid",          "%d", (int)priv->pid,
            "stop_grace",   "%d", (int)gobj_read_integer_attr(gobj, "stop_grace"),
            NULL
        );
        kill_run_group(gobj);
        set_timeout(priv->timer, LINGER_MS);    // its pidfd tells the end
    } else {
        end_run(gobj);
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
    .mt_stats   = mt_stats,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_PROGRAM_RUNNER);

/*------------------------*
 *      States
 *------------------------*/
GOBJ_DEFINE_STATE(ST_PREPARING);
GOBJ_DEFINE_STATE(ST_RUNNING);
GOBJ_DEFINE_STATE(ST_STOPPING);

/*------------------------*
 *      Events
 *------------------------*/
GOBJ_DEFINE_EVENT(EV_START_RUN);
GOBJ_DEFINE_EVENT(EV_STOP_RUN);
GOBJ_DEFINE_EVENT(EV_CHILD_EXITED);
GOBJ_DEFINE_EVENT(EV_OUTPUT_ENDED);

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
        {EV_START_RUN,              ac_start_run,           0},
        {0,0,0}
    };
    ev_action_t st_preparing[] = {
        {EV_CHILD_EXITED,           ac_tar_exited,          0},
        {EV_STOP_RUN,               ac_cancel_unpack,       0},
        {0,0,0}
    };
    ev_action_t st_running[] = {
        {EV_CHILD_EXITED,           ac_program_exited,      0},
        {EV_OUTPUT_ENDED,           ac_output_ended,        0},
        {EV_STOP_RUN,               ac_stop_run,            0},
        {EV_TIMEOUT,                ac_timeout,             0},
        {0,0,0}
    };
    ev_action_t st_stopping[] = {
        {EV_CHILD_EXITED,           ac_program_exited,      0},
        {EV_OUTPUT_ENDED,           ac_output_ended,        0},
        {EV_TIMEOUT,                ac_timeout,             0},
        {EV_START_RUN,              ac_start_when_ended,    0},
        {EV_STOP_RUN,               ac_cancel_pending_start,0},
        {0,0,0}
    };

    states_t states[] = {
        {ST_IDLE,           st_idle},
        {ST_PREPARING,      st_preparing},
        {ST_RUNNING,        st_running},
        {ST_STOPPING,       st_stopping},
        {0, 0}
    };

    /*------------------------*
     *      Events
     *------------------------*/
    event_type_t event_types[] = {
        {EV_START_RUN,              0},
        {EV_STOP_RUN,               0},
        {EV_CHILD_EXITED,           0},
        {EV_OUTPUT_ENDED,           0},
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
PUBLIC int register_c_program_runner(void)
{
    return create_gclass(C_PROGRAM_RUNNER);
}
