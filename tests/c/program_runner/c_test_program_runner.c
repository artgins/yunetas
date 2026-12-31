/****************************************************************************
 *          C_TEST_PROGRAM_RUNNER.C
 *
 *          The driver of the test of program_runner. The program is a sh
 *          script (gen.sh) in a tool (gen.tar.gz): a csv header and a line
 *          every 0.1 s, a json summary on stderr at its end or at a
 *          SIGTERM; with mode=ignore it ignores the SIGTERM.
 *
 *          0. The tool: refused with other bytes, installed with its own.
 *             The parameters: set as text and as json, refused when not
 *             declared, of another type, a text that is an option or has
 *             '..', or a negative number (or -0.0) that starts an argument.
 *             Play, with an argument that an empty parameter leaves
 *             starting with '-': the run does not start, and says why.
 *          1. A run that ends by itself: unpacked, run, its last csv line
 *             as a dict, its summary, its files.
 *          2. A run until a pause (duration -1), stopped with SIGTERM: its
 *             summary says so.
 *          3. A program that ignores the SIGTERM: killed after stop_grace,
 *             exit 137, a WARNING. Only keep_runs runs are left.
 *          4. The archive of the tool changed on disk: a play fails and tar
 *             does not run. The tool removed: a play fails too, with the
 *             cause in the stats and an ERROR.
 *          5. A run of a previous life still alive (a planted run.json and
 *             a sleep in a group of its own): killed at the next start,
 *             with a WARNING.
 *
 *          With the argument `encrypted` the store of the tools has keys
 *          (`keys_file`): the archive is encrypted in the disk, and tar
 *          unpacks it all the same.
 *
 *          The steps are watched with a timer on the stats of the runner:
 *          a test driver, not a yuno.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <dirent.h>
#include <signal.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include "c_program_runner.h"
#include "c_test_program_runner.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define POLL_MS         100
#define STEP_TIMEOUT_MS 20000
#define OUTPUT_MAX_SIZE 5000

PRIVATE const char gen_sh[] =
    "#!/bin/sh\n"
    "count=0; duration=0; mode=normal\n"
    "for a in \"$@\"; do\n"
    "    case \"$a\" in\n"
    "        count=*) count=${a#count=} ;;\n"
    "        duration=*) duration=${a#duration=} ;;\n"
    "        mode=*) mode=${a#mode=} ;;\n"
    "    esac\n"
    "done\n"
    "n=0\n"
    "summary() {\n"
    "    printf '{\\n    \"sent\": %d,\\n    \"result\": \"%s\"\\n}\\n' \"$n\" \"$1\" >&2\n"
    "}\n"
    "if [ \"$mode\" = ignore ]; then\n"
    "    trap '' TERM\n"
    "else\n"
    "    trap 'summary stopped; exit 0' TERM\n"
    "fi\n"
    "echo 'time,sent,rate'\n"
    "if [ \"$mode\" = bytes ]; then\n"
    "    printf '1,caf\\351,1.5\\n'\n"
    "    s=$(printf '\\303\\251')\n"
    "    for i in 1 2 3 4 5 6 7 8 9 10 11 12; do s=$s$s; done\n"
    "    printf '%sx' \"$s\" >&2\n"
    "    exit 0\n"
    "fi\n"
    "if [ \"$mode\" = leaves ]; then\n"
    "    echo '1,1,1.5'\n"
    "    sleep 60 &\n"
    "    exit 0\n"
    "fi\n"
    "while [ \"$duration\" -lt 0 ] || [ \"$n\" -lt \"$count\" ]; do\n"
    "    n=$((n+1))\n"
    "    echo \"$(date +%s),$n,1.5\"\n"
    "    sleep 0.1\n"
    "done\n"
    "summary done\n";

extern char **environ;

/***************************************************************************
 *              Prototypes
 ***************************************************************************/

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type------------name----------------flag------------default-----description---------- */
SDATA_END()
};

/*---------------------------------------------*
 *              Private data
 *---------------------------------------------*/
typedef struct _PRIVATE_DATA {
    hgobj timer;
    hgobj runner;
    int step;
    int ticks;
    uint64_t step_timeout;
    char base[PATH_MAX];
    char sha256[SHA256_HEX_LEN + 1];
    json_t *jn_content64;       // the tool, in base64
    json_t *jn_bad64;           // other bytes, in base64
    uint64_t end_timeout;
    pid_t orphan;               // the sleep of a run of a previous life
    json_t *jn_stats;           // the stats of the runner, read at each tick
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
    priv->orphan = -1;
}

/***************************************************************************
 *      Framework Method start
 ***************************************************************************/
PRIVATE int mt_start(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_start(priv->timer);
    return 0;
}

/***************************************************************************
 *      Framework Method stop
 ***************************************************************************/
PRIVATE int mt_stop(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_stop(priv->timer);
    if(priv->runner && gobj_is_running(priv->runner)) {
        gobj_stop(priv->runner);
    }
    if(priv->orphan > 0) {
        kill(priv->orphan, SIGKILL);
        waitpid(priv->orphan, NULL, 0);
        priv->orphan = -1;
    }
    return 0;
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    JSON_DECREF(priv->jn_content64)
    JSON_DECREF(priv->jn_bad64)
    JSON_DECREF(priv->jn_stats)
}




                    /***************************
                     *      Local Methods
                     ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void fail(const char *what, const char *detail)
{
    gobj_log_error(0, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INTERNAL,
        "msg",          "%s", what,
        "detail",       "%s", detail? detail : "",
        NULL
    );
}

/***************************************************************************
 *  A file in base64, as a new json string; its sha256 in `sha` if given
 ***************************************************************************/
PRIVATE json_t *file_base64(const char *path, char *sha, size_t sha_size)
{
    int fd = open(path, O_RDONLY|O_CLOEXEC);
    if(fd < 0) {
        fail("Cannot open a file of the test", path);
        return NULL;
    }
    char bf[64*1024];
    ssize_t n = read(fd, bf, sizeof(bf));
    close(fd);
    if(n <= 0) {
        fail("Cannot read a file of the test", path);
        return NULL;
    }
    if(sha) {
        sha256_hex(bf, (size_t)n, sha, sha_size);
    }
    gbuffer_t *gbuf = gbuffer_binary_to_base64(bf, (size_t)n);
    json_t *jn = json_string(gbuffer_cur_rd_pointer(gbuf));
    GBUFFER_DECREF(gbuf)
    return jn;
}

/***************************************************************************
 *  A command to the runner: its result, the response in *resp (yours)
 ***************************************************************************/
PRIVATE int command(hgobj gobj, const char *line, json_t *kw, json_t **resp)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn = gobj_command(priv->runner, line, kw, gobj);
    int result = (int)kw_get_int(gobj, jn, "result", -1, 0);
    if(resp) {
        *resp = jn;
    } else {
        JSON_DECREF(jn)
    }
    return result;
}

/***************************************************************************
 *  The state of the tool `gen` in `tools`
 ***************************************************************************/
PRIVATE BOOL tool_state_is(hgobj gobj, const char *state)
{
    json_t *resp = NULL;
    command(gobj, "tools", 0, &resp);
    json_t *jn_data = json_object_get(resp, "data");
    const char *got = json_string_value(json_object_get(json_array_get(jn_data, 0), "state"));
    BOOL ok = (got && strcmp(got, state)==0);
    if(!ok) {
        fail("The state of the tool is not the expected one", state);
    }
    JSON_DECREF(resp)
    return ok;
}

/***************************************************************************
 *  The stats of the runner, read once at each tick: the run_*() read them
 ***************************************************************************/
PRIVATE void read_stats(hgobj gobj, const char *stats)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    JSON_DECREF(priv->jn_stats)
    priv->jn_stats = gobj_stats(priv->runner, stats, json_object(), gobj);
}

/***************************************************************************
 *  The run, as the last stats read give it (not yours)
 ***************************************************************************/
PRIVATE json_t *run_of(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    return json_object_get(json_object_get(priv->jn_stats, "data"), "run");
}

PRIVATE const char *run_state(hgobj gobj)
{
    const char *s = json_string_value(json_object_get(run_of(gobj), "state"));
    return s? s : "";
}

PRIVATE json_int_t run_int(hgobj gobj, const char *path)
{
    return kw_get_int(gobj, run_of(gobj), path, -1, 0);
}

PRIVATE const char *run_str(hgobj gobj, const char *path)
{
    return kw_get_str(gobj, run_of(gobj), path, "", 0);
}

/***************************************************************************
 *  How many run directories
 ***************************************************************************/
PRIVATE int count_runs(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char dir[PATH_MAX];
    const char *run_dir = run_str(gobj, "run_dir");
    snprintf(dir, sizeof(dir), "%s", run_dir);
    char *slash = strrchr(dir, '/');
    if(!slash) {
        return -1;
    }
    *slash = 0;
    DIR *d = opendir(dir);
    if(!d) {
        return -1;
    }
    int n = 0;
    struct dirent *ent;
    while((ent = readdir(d)) != NULL) {
        if(ent->d_name[0] != '.') {
            n++;
        }
    }
    closedir(d);
    (void)priv;
    return n;
}

/***************************************************************************
 *  Step 0: the tool and the runner
 ***************************************************************************/
PRIVATE int prepare(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *home = getenv("HOME");
    build_path(priv->base, sizeof(priv->base), home, "tests_yuneta", test_store, NULL);
    rmrdir(priv->base);

    char src[PATH_MAX];
    char path[PATH_MAX];
    char cmd[4*PATH_MAX];
    build_path(src, sizeof(src), priv->base, "src", NULL);
    mkrdir(src, 02770);
    build_path(path, sizeof(path), src, "gen.sh", NULL);
    int fd = open(path, O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC, 0755);
    if(fd < 0 || write(fd, gen_sh, sizeof(gen_sh)-1) != (ssize_t)(sizeof(gen_sh)-1)) {
        fail("Cannot write gen.sh", path);
        if(fd >= 0) {
            close(fd);
        }
        return -1;
    }
    close(fd);

    snprintf(cmd, sizeof(cmd), "tar -czf '%s/gen.tar.gz' -C '%s' gen.sh", priv->base, src);
    if(system(cmd) != 0) {
        fail("Cannot make the tool", cmd);
        return -1;
    }
    snprintf(cmd, sizeof(cmd), "echo other bytes | gzip > '%s/bad.gz'", priv->base);
    if(system(cmd) != 0) {
        fail("Cannot make the other bytes", cmd);
        return -1;
    }
    build_path(path, sizeof(path), priv->base, "gen.tar.gz", NULL);
    priv->jn_content64 = file_base64(path, priv->sha256, sizeof(priv->sha256));
    build_path(path, sizeof(path), priv->base, "bad.gz", NULL);
    priv->jn_bad64 = file_base64(path, NULL, 0);
    if(!priv->jn_content64 || !priv->jn_bad64) {
        return -1;  // Error already logged
    }

    json_t *kw = json_pack("{s:s, s:[s,s,s,s,s,s], s:{s:i, s:i, s:s, s:f, s:s, s:i}, s:{s:s}, s:s, s:s, s:i, s:i, s:i}",
        "program", "/bin/sh",
        "args", "{tool:gen}/gen.sh", "count={count}", "duration={duration}", "mode={mode}",
            "{offset}", "{prefix}{shift}",
        "params", "count", 3, "duration", 1, "mode", "normal", "offset", 0.0, "prefix", "", "shift", 0,
        "tools", "gen", priv->sha256,
        "stdout_format", "csv",
        "stderr_format", "json",
        "stop_grace", 1,
        "keep_runs", 2,
        "output_max_size", OUTPUT_MAX_SIZE
    );
    if(test_with_keys) {
        build_path(path, sizeof(path), priv->base, "tools.keys", NULL);
        json_t *info = tranger2_keys_file_create(gobj, path);
        if(!info) {
            fail("Cannot make the keys of the tools", path);
        }
        JSON_DECREF(info)
        json_object_set_new(kw, "keys_file", json_string(path));
    }
    priv->runner = gobj_create_service("program_runner", C_PROGRAM_RUNNER, kw, gobj);
    if(!priv->runner) {
        return -1;  // Error already logged
    }
    gobj_start(priv->runner);

    /*
     *  The tool: missing, refused with other bytes, installed
     */
    tool_state_is(gobj, "missing");
    json_t *resp = NULL;
    if(command(gobj, "install-tool", json_pack("{s:s, s:O}",
            "tool", "gen", "content64", priv->jn_bad64), &resp) != -1 ||
            strcmp(kw_get_str(gobj, resp, "data`reason", "", 0), "sha256-mismatch") != 0) {
        fail("Other bytes were not refused by their sha256", NULL);
    }
    JSON_DECREF(resp)
    if(command(gobj, "install-tool", json_pack("{s:s, s:s, s:O}",
            "tool", "gen", "tool_version", "1.0", "content64", priv->jn_content64), NULL) != 0) {
        fail("The tool was not installed", NULL);
    }
    tool_state_is(gobj, "installed");
    json_t *tranger = gobj_read_pointer_attr(gobj_find_service("tranger_program_runner", TRUE), "tranger");
    if(treedb_find_blob(tranger, priv->sha256, "application/gzip", NULL, 0) !=
            (test_with_keys? TREEDB_BLOB_ENCRYPTED: TREEDB_BLOB_PLAIN)) {
        fail("The archive of the tool is not in the disk as the keys say", NULL);
    }

    /*
     *  The treedb refuses the archive (it cannot read the one that it has):
     *  the tool stays installed
     */
    if(geteuid() != 0) {
        char archive[PATH_MAX];
        treedb_find_blob(tranger, priv->sha256, "application/gzip", archive, sizeof(archive));
        chmod(archive, 0);
        if(command(gobj, "install-tool", json_pack("{s:s, s:s, s:O}",
                "tool", "gen", "tool_version", "2.0", "content64", priv->jn_content64), &resp) != -1 ||
                strcmp(kw_get_str(gobj, resp, "data`reason", "", 0), "refused") != 0) {
            fail("An archive that the treedb refuses was installed", NULL);
        }
        JSON_DECREF(resp)
        chmod(archive, 0660);
        tool_state_is(gobj, "installed");
    }

    /*
     *  The parameters: as text, as json, refused
     */
    if(command(gobj, "set-params count=4", 0, NULL) != 0) {
        fail("set-params count=4 was refused", NULL);
    }
    /*  As the agent sends it: command-yuno forwards its whole kw, its
     *  filter of the yuno included (7.34.34)  */
    if(command(gobj, "set-params count=4", json_pack("{s:s, s:s, s:s, s:b, s:b}",
            "id", "gen1", "service", "program_runner", "realm_id", "stress.example.com",
            "yuno_disabled", 0, "yuno_running", 1), NULL) != 0) {
        fail("set-params with the keys of the agent was refused", NULL);
    }
    /*  As the controlcenter relays it: command-agent leaves its own keys in
     *  the kw it sends to the agent (7.34.35)  */
    if(command(gobj, "set-params count=4", json_pack("{s:s, s:s, s:s, s:s, s:s, s:b, s:b}",
            "agent_id", "0a1b2c3d-node", "cmd2agent",
            "command-yuno id=gen1 service=program_runner command=set-params count=4",
            "agent_service", "", "id", "gen1", "service", "program_runner",
            "yuno_disabled", 0, "yuno_running", 1), NULL) != 0) {
        fail("set-params with the keys of the controlcenter was refused", NULL);
    }
    if(command(gobj, "set-params bogus=1", 0, NULL) != -1) {
        fail("set-params of a parameter not declared was taken", NULL);
    }
    if(command(gobj, "set-params count=four", 0, NULL) != -1) {
        fail("set-params of a text for an integer was taken", NULL);
    }
    if(command(gobj, "set-params mode=--require=/tmp/x.js", 0, NULL) != -1) {
        fail("set-params of a text that is an option was taken", NULL);
    }
    if(command(gobj, "set-params mode=../../bin/sh", 0, NULL) != -1) {
        fail("set-params of a text with '..' was taken", NULL);
    }
    if(command(gobj, "set-params offset=-3", 0, NULL) != -1) {
        fail("set-params of a negative number that starts an argument was taken", NULL);
    }
    if(command(gobj, "set-params", json_pack("{s:f}", "offset", -0.0), NULL) != -1) {
        fail("set-params of a -0.0 that starts an argument was taken", NULL);
    }
    /*  {prefix}{shift}: shift does not start the template, but with an empty
     *  prefix it starts the argument -- taken here, refused by the run  */
    if(command(gobj, "set-params shift=-2", 0, NULL) != 0) {
        fail("set-params of a number inside an argument was refused", NULL);
    }
    resp = NULL;
    command(gobj, "params", 0, &resp);
    if(kw_get_int(gobj, resp, "data`params`count", 0, 0) != 4 ||
            kw_get_int(gobj, resp, "data`config`count", 0, 0) != 3) {
        fail("The parameters are not the ones set", NULL);
    }
    JSON_DECREF(resp)

    gobj_play(priv->runner);
    return 0;
}

/***************************************************************************
 *  One byte of the archive of the tool changes on disk, and the tool is not
 *  unpacked any more
 ***************************************************************************/
PRIVATE void change_archive(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char path[PATH_MAX];
    char c = 0;
    json_t *tranger = gobj_read_pointer_attr(gobj_find_service("tranger_program_runner", TRUE), "tranger");
    treedb_find_blob(tranger, priv->sha256, "application/gzip", path, sizeof(path));
    int fd = open(path, O_RDWR|O_CLOEXEC);
    if(fd < 0 || pread(fd, &c, 1, 60) != 1 || (c ^= 1, pwrite(fd, &c, 1, 60)) != 1) {
        fail("Cannot change a byte of the archive", path);
    }
    if(fd >= 0) {
        close(fd);
    }

    /*  <base>/runs/<run> and <base>/tools/<sha256>  */
    char base[PATH_MAX];
    snprintf(base, sizeof(base), "%s", run_str(gobj, "run_dir"));
    for(int i = 0; i < 2 && strrchr(base, '/'); i++) {
        *strrchr(base, '/') = 0;
    }
    build_path(path, sizeof(path), base, "tools", priv->sha256, NULL);
    if(!is_directory(path)) {
        fail("The directory of the tool is not there", path);
    }
    rmrdir(path);
}

/***************************************************************************
 *  A run of a previous life: a sleep in a group of its own, and a
 *  run.json that names it, newer than any run
 ***************************************************************************/
PRIVATE int plant_orphan(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    posix_spawnattr_setpgroup(&attr, 0);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP);
    char *argv[] = {"/bin/sleep", "60", NULL};
    int err = posix_spawn(&priv->orphan, "/bin/sleep", NULL, &attr, argv, environ);
    posix_spawnattr_destroy(&attr);
    if(err != 0) {
        fail("Cannot spawn the orphan", strerror(err));
        return -1;
    }

    char stat_path[PATH_MAX];
    snprintf(stat_path, sizeof(stat_path), "/proc/%d/stat", (int)priv->orphan);
    char bf[1024] = {0};
    int fd = open(stat_path, O_RDONLY|O_CLOEXEC);
    ssize_t n = fd >= 0? read(fd, bf, sizeof(bf)-1) : -1;
    if(fd >= 0) {
        close(fd);
    }
    char *p = n > 0? strrchr(bf, ')') : NULL;
    unsigned long long start_time = 0;
    int field = 2;
    char *save = NULL;
    for(char *tok = p? strtok_r(p + 1, " ", &save) : NULL; tok; tok = strtok_r(NULL, " ", &save)) {
        field++;
        if(field == 22) {
            start_time = strtoull(tok, NULL, 10);
            break;
        }
    }

    char run_dir[PATH_MAX];
    snprintf(run_dir, sizeof(run_dir), "%s", run_str(gobj, "run_dir"));
    char *slash = strrchr(run_dir, '/');
    if(!slash || !start_time) {
        fail("Cannot plant the run of a previous life", run_dir);
        return -1;
    }
    snprintf(slash + 1, sizeof(run_dir) - (size_t)(slash + 1 - run_dir), "%s", "99991231T235959Z");
    mkrdir(run_dir, 02770);
    save_json_to_file(gobj, run_dir, "run.json", 02770, 0660, 0, TRUE, FALSE,
        json_pack("{s:s, s:i, s:I}",
            "state", "running",
            "pid", (int)priv->orphan,
            "start_time", (json_int_t)start_time
        )
    );
    return 0;
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  Each tick: is the step done?
 ***************************************************************************/
PRIVATE void next_step(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->step++;
    priv->step_timeout = start_msectimer(STEP_TIMEOUT_MS);
}

PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->runner) {
        read_stats(gobj, "");
    }

    switch(priv->step) {
        case 0:
            if(prepare(gobj) < 0) {
                set_yuno_must_die();
                JSON_DECREF(kw)
                return 0;
            }
            next_step(gobj);
            break;

        case 1:
            /*
             *  An argument that the parameters start with '-': the run
             *  does not start
             */
            if(strcmp(run_state(gobj), "failed")==0) {
                if(!strstr(run_str(gobj, "reason"), "starts with '-'")) {
                    fail("The run with an argument that starts with '-' does not say why",
                        run_str(gobj, "reason"));
                }
                command(gobj, "set-params shift=0", 0, NULL);
                gobj_pause(priv->runner);
                gobj_play(priv->runner);
                next_step(gobj);
            }
            break;

        case 2:
            /*
             *  A run that ends by itself
             */
            if(strcmp(run_state(gobj), "ended")==0) {
                if(run_int(gobj, "exit_code") != 0 ||
                        run_int(gobj, "last`sent") != 4 ||
                        run_int(gobj, "summary`sent") != 4 ||
                        strcmp(run_str(gobj, "summary`result"), "done") != 0 ||
                        strcmp(run_str(gobj, "stopped_by"), "its own end") != 0) {
                    fail("The run that ended by itself is not the expected one", NULL);
                    gobj_trace_json(gobj, run_of(gobj), "run");
                }
                if(!file_exists(run_str(gobj, "run_dir"), "stdout.txt") ||
                        !file_exists(run_str(gobj, "run_dir"), "run.json")) {
                    fail("The files of the run are not there", run_str(gobj, "run_dir"));
                }
                tool_state_is(gobj, "installed");

                /*
                 *  A reset of the stats resets no parameter and no run
                 *  (up to 7.34.35 it zeroed the parameters of the next run)
                 */
                read_stats(gobj, "__reset__");
                json_t *resp = NULL;
                command(gobj, "params", 0, &resp);
                if(kw_get_int(gobj, resp, "data`params`count", 0, 0) != 4 ||
                        kw_get_int(gobj, resp, "data`params`duration", 0, 0) != 1 ||
                        run_int(gobj, "summary`sent") != 4 ||
                        run_int(gobj, "params`count") != 4) {
                    fail("A reset of the stats changed the parameters or the run", NULL);
                    gobj_trace_json(gobj, resp, "params");
                }
                JSON_DECREF(resp)

                json_t *jn = gobj_command(priv->runner, "set-params", json_pack("{s:i}", "duration", -1), gobj);
                if(kw_get_int(gobj, jn, "result", -1, 0) != 0) {
                    fail("set-params duration=-1 (json) was refused", NULL);
                }
                JSON_DECREF(jn)
                gobj_pause(priv->runner);
                gobj_play(priv->runner);
                next_step(gobj);
            }
            break;

        case 3:
            /*
             *  A run until a pause
             */
            if(strcmp(run_state(gobj), "running")==0 && run_int(gobj, "last`sent") >= 2) {
                gobj_pause(priv->runner);
                next_step(gobj);
            }
            break;

        case 4:
            if(strcmp(run_state(gobj), "ended")==0) {
                if(strcmp(run_str(gobj, "stopped_by"), "pause") != 0 ||
                        strcmp(run_str(gobj, "summary`result"), "stopped") != 0 ||
                        run_int(gobj, "exit_code") != 0) {
                    fail("The run stopped by a pause is not the expected one", NULL);
                    gobj_trace_json(gobj, run_of(gobj), "run");
                }
                command(gobj, "set-params mode=bytes", 0, NULL);
                gobj_play(priv->runner);
                next_step(gobj);
            }
            break;

        case 5:
            /*
             *  A program that writes what is not UTF-8 (caf\351), and an end
             *  of stderr that begins in the middle of a character: a '?',
             *  and the tail from the next character. Its stderr is over
             *  output_max_size: the file has that size and no more
             */
            if(strcmp(run_state(gobj), "ended")==0) {
                const char *tail = run_str(gobj, "summary`tail");
                if(strcmp(run_str(gobj, "last`sent"), "caf?") != 0) {
                    fail("A line of stdout with a byte that is not UTF-8 is lost", run_str(gobj, "last`sent"));
                }
                if(strlen(tail) != 4095 || strncmp(tail, "\303\251", 2) != 0 || tail[4094] != 'x') {
                    fail("The end of stderr is lost when its cut falls inside a character", NULL);
                }
                char path[PATH_MAX];
                build_path(path, sizeof(path), run_str(gobj, "run_dir"), "stderr.txt", NULL);
                if(file_size(path) != OUTPUT_MAX_SIZE) {
                    fail("stderr.txt has not the size of output_max_size", path);
                }
                const char *cut = json_string_value(
                    json_array_get(json_object_get(run_of(gobj), "output_cut"), 0)
                );
                if(!cut || strcmp(cut, "stderr.txt") != 0) {
                    fail("The run does not say that its stderr.txt is cut", NULL);
                }
                gobj_pause(priv->runner);
                command(gobj, "set-params mode=leaves", 0, NULL);
                gobj_write_integer_attr(priv->runner, "stop_grace", 15);
                gobj_play(priv->runner);
                priv->ticks = 0;
                next_step(gobj);
            }
            break;

        case 6:
            /*
             *  A program that ended by itself, and left a child that holds
             *  its pipes: a pause in that time signals nobody, and does not
             *  make the end wait stop_grace
             */
            if(strcmp(run_state(gobj), "running")==0 && run_int(gobj, "last`sent") == 1) {
                priv->ticks++;
                if(priv->ticks > 2) {   // the program ended, its run did not
                    gobj_pause(priv->runner);
                    priv->end_timeout = start_msectimer(8000);
                    next_step(gobj);
                }
            }
            break;

        case 7:
            if(strcmp(run_state(gobj), "ended")==0) {
                if(test_msectimer(priv->end_timeout)) {
                    fail("A pause after the end of the program made the run wait stop_grace", NULL);
                }
                if(strcmp(run_str(gobj, "stopped_by"), "its own end") != 0) {
                    fail("The run that ended before the pause does not say its own end",
                        run_str(gobj, "stopped_by"));
                }
                gobj_write_integer_attr(priv->runner, "stop_grace", 1);
                command(gobj, "set-params mode=ignore", 0, NULL);
                gobj_play(priv->runner);
                next_step(gobj);
            }
            break;

        case 8:
            /*
             *  A program that ignores the SIGTERM
             */
            if(strcmp(run_state(gobj), "running")==0 && run_int(gobj, "last`sent") >= 1) {
                gobj_pause(priv->runner);
                next_step(gobj);
            }
            break;

        case 9:
            if(strcmp(run_state(gobj), "ended")==0) {
                if(run_int(gobj, "exit_code") != 128 + SIGKILL) {
                    fail("The program that ignores the SIGTERM was not killed", NULL);
                    gobj_trace_json(gobj, run_of(gobj), "run");
                }
                if(count_runs(gobj) != 2) {
                    fail("keep_runs (2) did not purge the runs", NULL);
                }
                if(plant_orphan(gobj) < 0) {
                    set_yuno_must_die();
                    JSON_DECREF(kw)
                    return 0;
                }
                change_archive(gobj);
                gobj_play(priv->runner);
                next_step(gobj);
            }
            break;

        case 10:
            /*
             *  A play with other bytes in the archive of the tool
             */
            if(strcmp(run_state(gobj), "failed")==0) {
                if(!strstr(run_str(gobj, "reason"), "cannot read the archive of a tool")) {
                    fail("The run with a changed archive does not say why", run_str(gobj, "reason"));
                }
                gobj_pause(priv->runner);
                if(command(gobj, "remove-tool tool=gen", 0, NULL) != 0) {
                    fail("remove-tool was refused", NULL);
                }
                tool_state_is(gobj, "missing");
                gobj_play(priv->runner);
                next_step(gobj);
            }
            break;

        case 11:
            /*
             *  A play with the tool missing
             */
            if(strcmp(run_state(gobj), "failed")==0) {
                if(!strstr(run_str(gobj, "reason"), "missing")) {
                    fail("The run that cannot start does not say why", run_str(gobj, "reason"));
                }
                gobj_pause(priv->runner);

                /*
                 *  The run of a previous life, killed at the next start
                 */
                gobj_stop(priv->runner);
                gobj_start(priv->runner);
                next_step(gobj);
            }
            break;

        case 12:
            {
                int status = 0;
                pid_t pid = waitpid(priv->orphan, &status, WNOHANG);
                if(pid == priv->orphan) {
                    priv->orphan = -1;
                    if(!WIFSIGNALED(status) || WTERMSIG(status) != SIGKILL) {
                        fail("The run of a previous life did not die by a SIGKILL", NULL);
                    }
                    gobj_stop(priv->runner);
                    set_yuno_must_die();
                    JSON_DECREF(kw)
                    return 0;
                }
            }
            break;
    }

    if(priv->step > 0 && test_msectimer(priv->step_timeout)) {
        char step[32];
        snprintf(step, sizeof(step), "%d", priv->step);
        fail("A step of the test did not end in time", step);
        gobj_trace_json(gobj, run_of(gobj), "run");
        set_yuno_must_die();
        JSON_DECREF(kw)
        return 0;
    }

    set_timeout(priv->timer, POLL_MS);
    JSON_DECREF(kw)
    return 0;
}

/***************************************************************************
 *      Framework Method play
 ***************************************************************************/
PRIVATE int mt_play(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    set_timeout(priv->timer, POLL_MS);
    return 0;
}

/***************************************************************************
 *      Framework Method pause
 ***************************************************************************/
PRIVATE int mt_pause(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    clear_timeout(priv->timer);
    if(priv->runner && gobj_is_playing(priv->runner)) {
        gobj_pause(priv->runner);
    }
    return 0;
}

/***************************************************************************
 *                          FSM
 ***************************************************************************/
/*---------------------------------------------*
 *          Global methods table
 *---------------------------------------------*/
PRIVATE const GMETHODS gmt = {
    .mt_create = mt_create,
    .mt_destroy = mt_destroy,
    .mt_start = mt_start,
    .mt_stop = mt_stop,
    .mt_play = mt_play,
    .mt_pause = mt_pause,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_TEST_PROGRAM_RUNNER);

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
        {EV_TIMEOUT,                ac_timeout,             0},
        {0,0,0}
    };

    states_t states[] = {
        {ST_IDLE,           st_idle},
        {0, 0}
    };

    /*------------------------*
     *      Events
     *------------------------*/
    event_type_t event_types[] = {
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
        0, // authz_table
        0, // command_table
        0, // s_user_trace_level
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
PUBLIC int register_c_test_program_runner(void)
{
    return create_gclass(C_TEST_PROGRAM_RUNNER);
}
