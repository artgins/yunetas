/***********************************************************************
 *          C_AGENT22.C
 *          Agent22 GClass.
 *
 *          Yuneta Agent22, a second remote entry point for controlcenter
 *
 *          Copyright (c) 2022 Niyamaka.
 *          Copyright (c) 2025-2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <time.h>
#include <string.h>
#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <grp.h>
#include <errno.h>
#include <unistd.h>
#include <limits.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>

#include <c_pty.h>
#include <c_tcp.h>
#include "c_agent22.h"
#include "build_package_job.h"
#include "check_projects_job.h"
#include "source_node_job.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define SDATA_GET_ID(hs)  kw_get_str(gobj, (hs), "id", "", KW_REQUIRED)
#define SDATA_GET_STR(hs, field)  kw_get_str(gobj, (hs), (field), "", KW_REQUIRED)
#define SDATA_GET_INT(hs, field)  kw_get_int(gobj, (hs), (field), 0, KW_REQUIRED)
#define SDATA_GET_BOOL(hs, field)  kw_get_bool(gobj, (hs), (field), 0, KW_REQUIRED)
#define SDATA_GET_ITER(hs, field)  kw_get_list(gobj, (hs), (field), 0, KW_REQUIRED)
#define SDATA_GET_JSON(hs, field)  kw_get_dict_value(gobj, (hs), (field), 0, KW_REQUIRED)

#define SDATA_SET_STR(hs, key, value) json_object_set_new((hs), (key), json_string(value))
#define SDATA_SET_INT(hs, key, value) json_object_set_new((hs), (key), json_integer(value))
#define SDATA_SET_BOOL(hs, key, value) json_object_set_new((hs), (key), value?json_true():json_false())
#define SDATA_SET_JSON(hs, key, value) json_object_set((hs), (key), value)
#define SDATA_SET_JSON_NEW(hs, key, value) json_object_set_new((hs), (key), value)

/*
 *  The main agent, as the packages install it, and the tree that tells a
 *  node that builds from source (the test of the packages' preinst)
 */
#define AGENT_DIR           "/yuneta/agent"
#define AGENT_UPGRADE_DIR   "/yuneta/agent/upgrade"
#define AGENT_BACKUP_DIR    "/yuneta/agent/backups"
/*
 *  install-package: agent22 writes the url and the sha256 in PACKAGE_DIR
 *  (yuneta's); PACKAGE_PROGRAM (root's, in the package) checks them, copies
 *  them to PACKAGE_STATE_DIR (root's) and installs from there, and writes
 *  its `result` there. An agent22 of 7.31.29 or before wrote the script and
 *  root wrote the result in PACKAGE_DIR: PACKAGE_LEGACY_SCRIPT and its result.
 */
#define PACKAGE_DIR         "/yuneta/agent/install-package"
#define PACKAGE_PROGRAM     "/usr/libexec/yuneta/install-package"
#define PACKAGE_STATE_DIR   "/var/lib/yuneta/install-package"
#define PACKAGE_LEGACY_SCRIPT "install-package.sh"
#define PACKAGE_UNIT_PREFIX "yuneta-install-package-"
#define MAIN_AGENT          "yuneta_agent"
#define MAIN_AGENT_UNIT     "yuneta_agent.service"
#define MAIN_AGENT_PID_FILE "/yuneta/realms/agent/yuneta_agent.pid"   // written by its worker, in or out of the unit
#define YUNETAS_SOURCE_DIR  "/yuneta/development/yunetas"
/*
 *  list-built-packages / read-built-package: the packages that `yunetas
 *  package` made on this node, in packages/<deb|rpm>/dist of the sources,
 *  named after the target of this node (yuneta-agent-...-<ID>-<VERSION_ID>
 *  .deb or .rpm, from its os-release), each with its <name>.sha256 beside
 *  it. A read gives BUILT_PACKAGE_MAX_READ bytes at most: their base64 (a
 *  third more) is one answer that the control center relays, and the
 *  control center drops a client that has 32 MB of answers waiting
 *  (client_max_tx_bytes).
 */
#define BUILT_PACKAGE_PREFIX    "yuneta-agent-"
#define BUILT_PACKAGE_MAX_READ  8388608     // 8 MiB
#define BUILT_PACKAGE_BUSY_LOG_MS   (60*1000)   // one WARNING of the busy reads per this window
/*
 *  list-directory / read-file-chunk (permission read-files): the file
 *  browser of the console, over every directory and file that the user of
 *  the agents can read. A listing gives LIST_DIRECTORY_MAX_ENTRIES entries
 *  at most, and a read FILE_CHUNK_MAX_READ bytes at most, for the reason of
 *  BUILT_PACKAGE_MAX_READ. Both are refused busy while the link holds
 *  FILE_CHUNK_MAX_READ bytes or more of answers not sent (a listing can be
 *  some MB, and a reader that does not wait for the answers piles them up).
 */
#define LIST_DIRECTORY_MAX_ENTRIES  10000
#define FILE_CHUNK_MAX_READ         8388608     // 8 MiB
#define TEXT_OF(x)              TEXT_OF_(x)
#define TEXT_OF_(x)             #x
/*
 *  The store of packages of this node (upload-package, list-stored-packages,
 *  install-stored-package), yuneta's: a deploy center uploads a package
 *  there chunk by chunk, `yunetas package` copies there the one it makes,
 *  and install-stored-package has the root program install one of them.
 *  Each package has its <name>.sha256 beside it, the line of sha256sum. An
 *  upload is written in STORE_UPLOAD_FILE and takes its name once its
 *  sha256 is checked. Then the store keeps that package and the one of the
 *  version installed, and removes the others: there is no downgrade.
 *  A chunk has UPLOAD_PACKAGE_MAX_CHUNK bytes at most, for the reason of
 *  BUILT_PACKAGE_MAX_READ.
 */
#define STORE_DIR                   "/yuneta/agent/packages"
#define STORE_UPLOAD_FILE           ".upload"
#define STORE_PACKAGE_MAX_SIZE      1073741824  // 1 GiB, the bound of the root program
#define STORE_FREE_MARGIN           67108864    // 64 MiB left free by an upload
#define UPLOAD_PACKAGE_MAX_CHUNK    8388608     // 8 MiB
/*
 *  build-package: agent22 writes the job (build_package_job.sh, that this
 *  binary carries), its request and its first status in BUILD_PACKAGE_DIR
 *  (yuneta's), runs the job as a daemon (launch_daemon(): a session of its
 *  own) and writes its `pid` there. The job holds `lock` while it runs,
 *  rewrites `status` at each step and writes its output in `job.log`.
 */
#define BUILD_PACKAGE_DIR           "/yuneta/agent/build-package"
#define BUILD_PACKAGE_JOB           "/yuneta/agent/build-package/job.sh"
#define BUILD_PACKAGE_STATUS_MAX    16384   // bytes of `status` read
#define BUILD_PACKAGE_LOG_READ      65536   // bytes of the end of `job.log` read
#define BUILD_PACKAGE_LOG_MAX       16384   // bytes of the log that a status gives
/*
 *  check-projects: the same with its own job (check_projects_job.py), that
 *  asks each registered project what it has against its remote. Its
 *  `status` is a json that the job writes whole after each project.
 */
#define CHECK_PROJECTS_DIR          "/yuneta/agent/check-projects"
#define CHECK_PROJECTS_JOB          "/yuneta/agent/check-projects/job.py"
/*
 *  build-projects and test-sdk: the same with one job for both
 *  (source_node_job.py: its first argument says which one), its `request` a
 *  json too. The contract of these commands is DESIGN-build-projects.md.
 *  build-projects keeps a copy of the yunos of each project in
 *  BUILT_YUNOS_DIR (<project>/manifest.json, and the files in
 *  <project>/<job_id>/), what list-built-yunos and read-built-yuno give.
 *  test-sdk keeps the output of the test <n> of failed_tests in
 *  TEST_SDK_FAILED_DIR (<n>.log).
 */
#define BUILD_PROJECTS_DIR          "/yuneta/agent/build-projects"
#define BUILD_PROJECTS_JOB          "/yuneta/agent/build-projects/job.py"
#define BUILT_YUNOS_DIR             "/yuneta/agent/build-projects/yunos"
#define TEST_SDK_DIR                "/yuneta/agent/test-sdk"
#define TEST_SDK_JOB                "/yuneta/agent/test-sdk/job.py"
#define TEST_SDK_FAILED_DIR         "/yuneta/agent/test-sdk/failed"
#define JOB_MAX_JOBS                256     // the most `jobs` that a command takes


/***************************************************************************
 *              Structures
 ***************************************************************************/

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE int is_yuneta_agent22(pid_t pid);
PRIVATE void remove_pid_file(void);
PRIVATE hgobj console_route_gate(hgobj gobj, json_t *jn_route);
PRIVATE void console_release_pauses_of(hgobj gobj, hgobj transport);
PRIVATE void send_tty_close_to_requester(hgobj gobj, const char *name, json_t *kw, hgobj src);

GOBJ_DECLARE_EVENT(EV_CLOSE_CONSOLE);
PRIVATE int add_console_in_input_gate(hgobj gobj, const char *name, hgobj src);
PRIVATE int add_console_route(
    hgobj gobj,
    const char *name,
    json_t *jn_console,
    hgobj src,
    json_t *kw
);
PRIVATE int delete_console(hgobj gobj, const char *name);
PRIVATE BOOL node_builds_from_source(void);
PRIVATE json_t *binary_role_info(hgobj gobj, const char *path);
PRIVATE int restart_main_agent(hgobj gobj);
PRIVATE int queue_main_agent_restart(hgobj gobj);
PRIVATE long main_agent_unit_pid(hgobj gobj);
PRIVATE BOOL main_agent_runs(void);
PRIVATE int copy_running_main_agent(hgobj gobj, char *path, size_t path_size);
PRIVATE const char *package_file_name(const char *url, char *bf, size_t bfsize);
PRIVATE BOOL package_host_allowed(hgobj gobj, const char *url, char *host, size_t host_size);
PRIVATE int write_small_file(hgobj gobj, const char *dir, const char *name, const char *text, int mode);
PRIVATE int read_small_file(hgobj gobj, const char *dir, const char *name, char *bf, size_t bfsize);
PRIVATE json_t *command_output_lines(const char *command, json_int_t timeout_ms);
PRIVATE json_t *refuse_command(hgobj gobj, const char *reason, json_t *jn_comment, json_t *kw);
PRIVATE json_t *refuse_development_machine(hgobj gobj, json_t *kw);
PRIVATE void say_read_busy(hgobj gobj, const char *cmd, json_int_t tx_bytes);
PRIVATE json_t *refuse_path(hgobj gobj, const char *path, int err, json_t *kw);
PRIVATE json_t *fs_name_to_json(const char *name, BOOL *replaced);
PRIVATE const char *fs_type_name(mode_t mode);
PRIVATE const char *fs_id_name(json_t *ids, BOOL is_group, unsigned long id);
PRIVATE json_t *directory_entry(const char *dir, const char *name, json_t *ids);
PRIVATE int compare_names(const void *a, const void *b);
PRIVATE BOOL tag_names_a_release(const char *tag);
PRIVATE json_t *read_build_package_status(hgobj gobj);
PRIVATE int job_lock_held(hgobj gobj, const char *dir);
PRIVATE BOOL job_alive(hgobj gobj, const char *dir, const char *job);
PRIVATE BOOL build_package_runs(hgobj gobj);
PRIVATE json_t *failed_projects_to_json(const char *text);
PRIVATE json_t *read_job_status(hgobj gobj, const char *dir, const char *job);
PRIVATE json_t *read_check_projects_status(hgobj gobj);
PRIVATE const char *job_that_runs(hgobj gobj, const char *except);
PRIVATE BOOL test_sdk_builds(hgobj gobj);
PRIVATE json_t *refuse_busy(hgobj gobj, const char *job, json_t *kw);
PRIVATE json_t *stop_source_node_job(hgobj gobj, const char *name, const char *dir, const char *job, json_t *kw, hgobj src);
PRIVATE json_t *refuse_not_source_node(hgobj gobj, const char *permission, json_t *kw, hgobj src);
PRIVATE int jobs_of_job(hgobj gobj, int asked, int divisor);
PRIVATE pid_t start_source_node_job(
    hgobj gobj,
    const char *name,
    const char *dir,
    const char *job,
    json_t *jn_request, // owned
    json_t *jn_status,  // owned
    char *job_id,
    size_t job_id_size
);
PRIVATE json_t *registered_projects(hgobj gobj);
PRIVATE BOOL is_plain_name(const char *name);
PRIVATE json_t *read_built_manifest(hgobj gobj, const char *project);
PRIVATE json_t *read_chunk64(hgobj gobj, int fd, const char *path, json_int_t offset, size_t n);
PRIVATE json_t *read_job_log(hgobj gobj, const char *dir, const char *name, int lines);
PRIVATE json_t *log_line_to_json(const char *line, size_t len);
PRIVATE int built_packages_target(char *bf, size_t bfsize);
PRIVATE int built_package_check(
    hgobj gobj,
    const char *name,
    const char *target,
    char *path,
    size_t path_size,
    char sha256[65],
    struct stat *st,
    const char **why
);
PRIVATE int read_sha256_file(hgobj gobj, const char *dir, const char *name, char sha256[65]);
PRIVATE BOOL sha256_from_text(const char *text, char sha256[65]);
PRIVATE int write_package_install_data(hgobj gobj, const char *key, const char *value, const char *sha256);
PRIVATE json_t *start_package_install(char *unit, size_t unit_size);
PRIVATE const char *stored_package_format(const char *name);
PRIVATE const char *first_output_line(const char *command, char *bf, size_t bfsize);
PRIVATE const char *package_file_version(hgobj gobj, const char *format, const char *path, char *bf, size_t bfsize);
PRIVATE const char *installed_package_version(const char *format, char *bf, size_t bfsize);
PRIVATE void prune_package_store(hgobj gobj, const char *keep, json_t *jn_removed);
PRIVATE void forget_upload(hgobj gobj, BOOL remove_file);
PRIVATE void insert_newest_first(json_t *jn_list, json_t *jn_times, json_t *jn_item, const struct stat *st);

/***************************************************************************
 *              Resources
 ***************************************************************************/


/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
PRIVATE int atexit_registered = 0; /* Register atexit just 1 time. */
PRIVATE const char *pidfile = "/yuneta/realms/agent/yuneta_agent22.pid";

PRIVATE json_t *cmd_help(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_list_consoles(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_open_console(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_close_console(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_upgrade_agent(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_restart_agent(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_set_leaf(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE const char *refuse_leaf_seeds(json_t *jn_users, json_t *jn_roles);
PRIVATE json_t *cmd_install_package(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_install_package_status(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_list_stored_packages(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_upload_package(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_install_stored_package(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_list_built_packages(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_read_built_package(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_build_package(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_build_package_status(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_check_projects(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_check_projects_status(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_build_projects(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_build_projects_status(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_build_projects_stop(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_list_built_yunos(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_read_built_yuno(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_test_sdk(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_test_sdk_status(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_test_sdk_stop(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_list_directory(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_read_file_chunk(hgobj gobj, const char *cmd, json_t *kw, hgobj src);

PRIVATE sdata_desc_t pm_help[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "cmd",          0,              0,          "command about you want help"),
SDATAPM (DTP_INTEGER,   "level",        0,              0,          "command search level in childs"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_open_console[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "name",         0,              "",         "Name of console"),
SDATAPM (DTP_STRING,    "process",      0,              "bash",     "Process to execute"),
SDATAPM (DTP_STRING,    "cwd",          0,              0,          "Current work directory"),
SDATAPM (DTP_INTEGER,   "cx",           0,              "80",       "Columns"),
SDATAPM (DTP_INTEGER,   "cy",           0,              "24",       "Rows"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_close_console[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "name",         0,              "",         "Name of console"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_write_tty[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
    SDATAPM (DTP_STRING,    "name",         0,              0,          "Name of console"),
    SDATAPM (DTP_STRING,    "content64",    SDF_SECRET,     0,          "Content64 data to write to tty: keystrokes, a typed password among them"),
    SDATA_END()
};
PRIVATE sdata_desc_t pm_upgrade_agent[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "content64",    0,              0,          "The new yuneta_agent binary in base64. Use content64=$$(/yuneta/agent/yuneta_agent)"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_set_leaf[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_BOOLEAN,   "command_authz",0,              0,          "true: close the node (the gate of the commands of the main agent on); false: open it. Required"),
SDATAPM (DTP_LIST,      "users",        0,              0,          "Users to link in Authz.initial_load of the main agent: [{\"id\": \"...\", \"roles\": [\"roles^<role>^users\"]}]. The roles of a user given are added to the ones of the user of the same id, whose other links stay (7.34.41+)"),
SDATAPM (DTP_LIST,      "roles",        0,              0,          "Roles to seed in Authz.initial_load of the main agent, a role scoped for command-yuno for example. A role given replaces the one of the same id"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_install_package[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "url",          0,              0,          "https url of the .deb or .rpm of yuneta-agent (the asset of a GitHub release)"),
SDATAPM (DTP_STRING,    "sha256",       0,              0,          "sha256 of the package, 64 hex digits: it is installed only if the download has it"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_install_package_status[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_INTEGER,   "lines",        0,              "40",       "Lines of the journal of the installs to show"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_upload_package[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "file",         0,              0,          "Name of the package in the store: yuneta-agent-<...>.deb or .rpm, of [A-Za-z0-9._+~-], no path"),
SDATAPM (DTP_INTEGER,   "size",         0,              0,          "Bytes of the whole package, 1 GiB at most"),
SDATAPM (DTP_STRING,    "sha256",       0,              0,          "sha256 of the whole package, 64 hex digits: it is stored only if the bytes have it"),
SDATAPM (DTP_INTEGER,   "offset",       0,              "0",        "Where the chunk goes: 0 starts the upload, then the bytes received so far"),
SDATAPM (DTP_STRING,    "content64",    0,              0,          "The chunk in base64, " TEXT_OF(UPLOAD_PACKAGE_MAX_CHUNK) " bytes (8 MiB) at most"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_install_stored_package[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "file",         0,              0,          "Name of a package that list-stored-packages gives (a name, no path)"),
SDATAPM (DTP_STRING,    "sha256",       0,              0,          "sha256 of the package, 64 hex digits: it is installed only if the copy that root takes has it"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_read_built_package[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "file",         0,              0,          "Name of a package that list-built-packages gives (a name, no path)"),
SDATAPM (DTP_INTEGER,   "offset",       0,              "0",        "First byte to read"),
SDATAPM (DTP_INTEGER,   "length",       0,              TEXT_OF(BUILT_PACKAGE_MAX_READ), "Bytes to read, " TEXT_OF(BUILT_PACKAGE_MAX_READ) " (8 MiB) at most"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_build_package[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "tag",          0,              0,          "Tag to build, for example 7.32.12: the version of this agent22 or a newer one. The job checks it out (a detached HEAD), whatever main is at"),
SDATAPM (DTP_INTEGER,   "jobs",         0,              "0",        "Jobs of make, 1 to 256, never more than build_jobs of this agent22 (or the cores, when build_jobs is 0): more are cut to it. 0: build_jobs, or the default of yunetas"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_build_package_status[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_INTEGER,   "lines",        0,              "40",       "Lines of the end of the log of the job to show, 1 to 1000 (16 KB at most)"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_build_projects[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "projects",     0,              "",         "Names of registered projects, with commas and no blanks: myapp,otherapp. Empty: all of them"),
SDATAPM (DTP_BOOLEAN,   "pull",         0,              "1",        "1: bring each project up to date with its remote first (yunetas pull). 0: build what is on the disk"),
SDATAPM (DTP_INTEGER,   "jobs",         0,              "0",        "Jobs of make, 1 to 256, never more than build_jobs of this agent22 (or the cores, when build_jobs is 0): more are cut to it. 0: that most"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_build_projects_status[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_INTEGER,   "lines",        0,              "40",       "Lines of the end of the log of the job to show, 1 to 1000 (16 KB at most)"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_list_built_yunos[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "project",      0,              "",         "Name of a project. Empty: every project that has a copy"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_read_built_yuno[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "project",      0,              0,          "Name of the project, as list-built-yunos gives it"),
SDATAPM (DTP_STRING,    "role",         0,              0,          "Role of the yuno, as list-built-yunos gives it (a name, no path)"),
SDATAPM (DTP_INTEGER,   "offset",       0,              "0",        "First byte to read"),
SDATAPM (DTP_INTEGER,   "length",       0,              TEXT_OF(BUILT_PACKAGE_MAX_READ), "Bytes to read, " TEXT_OF(BUILT_PACKAGE_MAX_READ) " (8 MiB) at most"),
SDATAPM (DTP_STRING,    "sha256",       0,              "",         "sha256 of the yuno in list-built-yunos: a copy that has another one is refused (changed). Give it in each chunk"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_test_sdk[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_INTEGER,   "jobs",         0,              "0",        "Jobs of make and of ctest, 1 to 256, never more than build_jobs of this agent22 (or the cores, when build_jobs is 0): more are cut to it. 0: build_jobs, or half of the cores"),
SDATAPM (DTP_BOOLEAN,   "serial",       0,              "0",        "1: run one test after another (jobs is then of make only)"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_test_sdk_status[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_INTEGER,   "lines",        0,              "40",       "Lines of the end of the log to show, 1 to 1000 (16 KB at most)"),
SDATAPM (DTP_STRING,    "test",         0,              "",         "Name of a test of failed_tests: log is then the end of the output of that test. Empty: the log of the job"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_list_directory[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "path",         0,              0,          "Absolute path of the directory to list"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_read_file_chunk[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "path",         0,              0,          "Absolute path of the file to read, a regular file"),
SDATAPM (DTP_INTEGER,   "offset",       0,              "0",        "First byte to read"),
SDATAPM (DTP_INTEGER,   "length",       0,              TEXT_OF(FILE_CHUNK_MAX_READ), "Bytes to read, " TEXT_OF(FILE_CHUNK_MAX_READ) " (8 MiB) at most"),
SDATA_END()
};

PRIVATE const char *a_help[] = {"h", "?", 0};
PRIVATE const char *a_write_tty[] = {"EV_WRITE_TTY", 0};

PRIVATE sdata_desc_t command_table[] = {
/*-CMD2--type-----------name----------------flag----------------alias---------------items-----------json_fn---------description---------- */
SDATACM2 (DTP_SCHEMA,   "help",             0,                  a_help,             pm_help,        cmd_help,       "Command's help"),

SDATACM2 (DTP_SCHEMA,   "",                 0,                  0,                  0,              0,              "\nConsoles\n--------"),
// HACK DANGER backdoor, use Yuneta only in private networks, or public but encrypted and assured connections.
SDATACM2 (DTP_SCHEMA,    "list-consoles",   0,                  0,                  0,              cmd_list_consoles, "List consoles"),
SDATACM2 (DTP_SCHEMA,    "open-console",    0,                  0,                  pm_open_console,cmd_open_console, "Open console"),
SDATACM2 (DTP_SCHEMA,    "close-console",   0,                  0,                  pm_close_console,cmd_close_console,"Close console"),
SDATACM2 (DTP_SCHEMA,   "write-tty",        0,                  a_write_tty,        pm_write_tty,   0,              "Write data to tty (permission open-console)"),

SDATACM2 (DTP_SCHEMA,   "",                 0,                  0,                  0,              0,              "\nUpgrading this node\n-------------------"),
SDATACM2 (DTP_SCHEMA,    "upgrade-agent",   0,                  0,                  pm_upgrade_agent,cmd_upgrade_agent,"Replace the binary of the main agent (yuneta_agent) and restart it in its systemd unit. Only on a node that builds from source: on a package node the agent comes in the package"),
SDATACM2 (DTP_SCHEMA,    "restart-agent",   0,                  0,                  0,              cmd_restart_agent,"Restart the main agent in its systemd unit (yuneta_agent.service) with the binary on disk (/yuneta/agent/yuneta_agent), or start it when it does not run. Nothing is uploaded: for a node whose main agent on disk is already the one it must run. Refused while a build-package job runs, when the binary on disk is not a main agent, and when the main agent runs outside its unit. It answers before the main agent is back"),
SDATACM2 (DTP_SCHEMA,    "set-leaf",        0,                  0,                  pm_set_leaf,    cmd_set_leaf,   "Close or open the node for a deploy center: set the gate of the commands of the main agent (yuno.enable_command_authz of /yuneta/agent/yuneta_agent.json) and link users and roles in its Authz.initial_load, in one write (a temporary file renamed over the json, a copy of the old one kept), then restart the main agent as restart-agent does (its yunos go on). A json that is not plain json, or that writes authz.initial_load in another case, is refused. Permission set-leaf"),
SDATACM2 (DTP_SCHEMA,    "install-package", 0,                  0,                  pm_install_package,cmd_install_package,"Download a yuneta-agent package (.deb or .rpm) from an https url, check its sha256 and its name and install it, as root in a transient systemd unit started by " PACKAGE_PROGRAM " (in the package): its postinst restarts the main agent and then this one. Only on a node that runs from a package. The answer comes at once: install-package-status says how it went"),
SDATACM2 (DTP_SCHEMA,    "install-package-status",0,            0,                  pm_install_package_status,cmd_install_package_status,"How the last install-package or install-stored-package went: its result, its units, the end of its journal, and the version of yuneta-agent installed"),

SDATACM2 (DTP_SCHEMA,   "",                 0,                  0,                  0,              0,              "\nPackages stored on this node\n----------------------------"),
SDATACM2 (DTP_SCHEMA,    "list-stored-packages",0,              0,                  0,              cmd_list_stored_packages,"The packages of the store of this node (" STORE_DIR "), newest first: each with its size, its mtime, its sha256 (of its .sha256), its version, and whether it is the version installed. Permission upload-packages"),
SDATACM2 (DTP_SCHEMA,    "upload-package",  0,                  0,                  pm_upload_package,cmd_upload_package,"Upload a yuneta-agent package into the store of this node, chunk by chunk, one request at a time. Offset 0 starts it, and each chunk goes where the last one ended: a chunk elsewhere is refused (bad-offset, with the offset expected). With the last chunk the sha256 is checked and the package takes its name. Then the store keeps it and the package of the version installed, and removes the others. A package already stored with that sha256 is not uploaded again (already_stored). A restart of agent22 loses an upload: start again at offset 0. Permission upload-packages"),
SDATACM2 (DTP_SCHEMA,    "install-stored-package",0,            0,                  pm_install_stored_package,cmd_install_stored_package,"Install a package of the store, as install-package does with a download: root (" PACKAGE_PROGRAM ") copies it from the store as the user of the agents, checks the sha256 given and that it is yuneta-agent, and installs it in a transient systemd unit. Only on a node that runs from a package. The answer comes at once: install-package-status says how it went. Permission install-package"),

SDATACM2 (DTP_SCHEMA,   "",                 0,                  0,                  0,              0,              "\nPackages built on this node\n---------------------------"),
SDATACM2 (DTP_SCHEMA,    "build-package",   0,                  0,                  pm_build_package,cmd_build_package,"Build the package of this node at a tag, in a process of its own (a restart of the agents does not stop it): git fetch and a checkout of the tag (a detached HEAD), the yunetas CLI upgraded from PyPI (pipx upgrade yunetas; a failure is a WARNING), the external libraries when they changed, yunetas package, the registered projects. The tag is the version of this agent22 or a newer one: an older one is refused (older-tag). Only on a node that builds from source and is not a development machine. The answer comes at once: build-package-status says how it goes, and list-built-packages gives the package"),
SDATACM2 (DTP_SCHEMA,    "build-package-status",0,              0,                  pm_build_package_status,cmd_build_package_status,"How the last build-package goes: its state (idle, running, done, failed), its step, its reason when it failed, its package when done, the registered projects that did not build (projects_failed: the job is done, with its package), the yunetas CLI after the upgrade (cli_version) and the one of the tag (tag_cli_version), and the end of its log"),
SDATACM2 (DTP_SCHEMA,    "list-built-packages",0,               0,                  0,              cmd_list_built_packages,"The packages that `yunetas package` made on this node, newest first: each with its size, its mtime and its sha256 (of its .sha256). Only those of the target of this node, in packages/<deb|rpm>/dist of the sources. Only on a node that builds from source"),
SDATACM2 (DTP_SCHEMA,    "read-built-package",0,                0,                  pm_read_built_package,cmd_read_built_package,"A chunk of a package that list-built-packages gives, in base64 (content64), with the size, the mtime and the sha256 of the file. Read it chunk by chunk, one request at a time (a read while the link holds the answer of another is refused: busy), and check its sha256 at the end"),

SDATACM2 (DTP_SCHEMA,   "",                 0,                  0,                  0,              0,              "\nProjects registered on this node\n--------------------------------"),
SDATACM2 (DTP_SCHEMA,    "check-projects",  0,                  0,                  0,              cmd_check_projects,"Ask each registered project of this node (yunetas register-project) what it has against its remote, in a process of its own: a git fetch, then its branch, its commit, the commit of its upstream, the commits ahead and behind and whether its work tree has changes. No file of the project, no branch and no index changes. Not on a development machine. The answer comes at once: check-projects-status gives the projects. Permission build-packages"),
SDATACM2 (DTP_SCHEMA,    "check-projects-status",0,             0,                  0,              cmd_check_projects_status,"How the last check-projects goes: its state (idle, running, done, failed), its reason when it failed, and the projects checked so far, each with name, path, branch, commit, remote_commit, ahead, behind, dirty, error and error_detail. Permission build-packages"),
SDATACM2 (DTP_SCHEMA,    "build-projects",  0,                  0,                  pm_build_projects,cmd_build_projects,"Bring the registered projects up to date (yunetas pull), build them (yunetas build) and keep a copy of the yunos of each one, in a process of its own: a project that fails does not stop the next ones, and keeps its last copy. It installs and restarts no yuno. For example: build-projects projects=myapp,otherapp. Only on a node that builds from source and is not a development machine. The answer comes at once: build-projects-status says how it goes, and list-built-yunos gives the yunos. Permission build-packages"),
SDATACM2 (DTP_SCHEMA,    "build-projects-status",0,             0,                  pm_build_projects_status,cmd_build_projects_status,"How the last build-projects goes: its state (idle, running, done, failed), the SDK that the projects build with, each project with its state, its step, its commits before and after the pull, how many yunos it gave and why it failed, and the end of the log. Permission build-packages"),
SDATACM2 (DTP_SCHEMA,    "build-projects-stop",0,               0,                  0,              cmd_build_projects_stop,"Stop the build-projects job that runs, with all that it launched. The project that was running is failed (stopped) and keeps its last copy, and the ones after it are not built. The answer comes at once: build-projects-status says when it ended. Refused (not-running) when no job of build-projects runs. Permission build-packages"),
SDATACM2 (DTP_SCHEMA,    "list-built-yunos",0,                  0,                  pm_list_built_yunos,cmd_list_built_yunos,"The yunos that build-projects kept: for each project its commit, the SDK, the machine and the target of the build, and each yuno with its role, its size, its sha256 and its --print-role. Permission read-built-packages"),
SDATACM2 (DTP_SCHEMA,    "read-built-yuno", 0,                  0,                  pm_read_built_yuno,cmd_read_built_yuno,"A chunk of a yuno that list-built-yunos gives, in base64 (content64). Read it chunk by chunk, one request at a time (a read while the link holds the answer of another is refused: busy), with the sha256 of the list in each one, and compute the sha256 of the whole file at the end. For example: read-built-yuno project=myapp role=db_history offset=0. Permission read-built-packages"),

SDATACM2 (DTP_SCHEMA,   "",                 0,                  0,                  0,              0,              "\nTests of the SDK of this node\n----------------------------"),
SDATACM2 (DTP_SCHEMA,    "test-sdk",        0,                  0,                  pm_test_sdk,    cmd_test_sdk,   "Run the test suite of the SDK of this node (yunetas test), in a process of its own that gives way to the yunos. The tree of the SDK must have no changes and be at the commit of the two agents on disk: the job fails (dirty-tree, other-sdk) before it builds anything when it is not. Only on a node that builds from source and is not a development machine. The answer comes at once: test-sdk-status says how it goes. Permission build-packages"),
SDATACM2 (DTP_SCHEMA,    "test-sdk-status", 0,                  0,                  pm_test_sdk_status,cmd_test_sdk_status,"How the last test-sdk goes: its state (idle, running, done, failed), its step, the counts of the tests, the ones that failed (failed_tests) and the end of the log, or of the output of one of them (test=<name>). A job with tests that failed is done. Permission build-packages"),
SDATACM2 (DTP_SCHEMA,    "test-sdk-stop",   0,                  0,                  0,              cmd_test_sdk_stop,"Stop the test-sdk job that runs, with all that it launched. The counts that it had stay in test-sdk-status, and the two agents on disk stay whole. The answer comes at once: test-sdk-status says when it ended (state failed, reason stopped). Refused (not-running) when no job of test-sdk runs. Permission build-packages"),

SDATACM2 (DTP_SCHEMA,   "",                 0,                  0,                  0,              0,              "\nFiles of the node\n-----------------"),
SDATACM2 (DTP_SCHEMA,    "list-directory",  0,                  0,                  pm_list_directory,cmd_list_directory,"The entries of one directory of the node, not of its subdirectories, sorted by name: name, type, size, mtime, mode, owner and group, and the target of a link. Any directory that the user of the agents can read, " TEXT_OF(LIST_DIRECTORY_MAX_ENTRIES) " entries at most (truncated says that there were more). Refused busy while the link holds the answer of another request. Permission read-files"),
SDATACM2 (DTP_SCHEMA,    "read-file-chunk", 0,                  0,                  pm_read_file_chunk,cmd_read_file_chunk,"A chunk of a regular file of the node, in base64 (content64), with the size and the mtime of the file: any file that the user of the agents can read. Read it chunk by chunk, one request at a time (a read while the link holds the answer of another is refused: busy). A size or an mtime that changes between two chunks is a file that changed: start over. Permission read-files"),

SDATA_END()
};

/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type------------name----------------flag----------------default---------description---------- */
SDATA (DTP_STRING,      "__username__",     SDF_RD,             "",             "Username 'yuneta', permission for all"),
SDATA (DTP_INTEGER,     "max_consoles",     SDF_WR,             "30",           "Maximum consoles opened"),
SDATA (DTP_INTEGER,     "console_pause_tx_queue",SDF_WR,        "256",          "Flow control of a console: when the link to the control center has this many messages or more waiting to be sent, the console stops reading its terminal (its process waits) until the link has sent them all, or drops its connection. 0: no flow control"),
SDATA (DTP_INTEGER,     "console_max_tx_queue",SDF_WR,          "8192",         "Most messages the link may have waiting to be sent when a console writes, whatever paused it: over it the console is closed, with a warning. A message carries up to 1 KB of console output. 0: no bound"),
SDATA (DTP_INTEGER,     "console_pause_tx_bytes",SDF_WR,        "1048576",      "Flow control of a console, in bytes: when the link has this many bytes or more waiting to be sent (its transport's cur_tx_bytes), the console pauses as with console_pause_tx_queue. A message of a console is about 2 KB, so 256 of them (console_pause_tx_queue) come first. 0: none"),
SDATA (DTP_INTEGER,     "console_max_tx_bytes",SDF_WR,          "33554432",     "Most bytes the link may have waiting to be sent when a console writes, whatever paused it: over it the console is closed as with console_max_tx_queue. 0: no bound"),
SDATA (DTP_BOOLEAN,     "development_machine",SDF_RD,           "0",            "This node is a development machine: it gives no packages to a deploy center. list-built-packages, read-built-package, build-package, check-projects, build-projects, list-built-yunos, read-built-yuno and test-sdk refuse, with their status commands, and upgrade-agent keeps no copy of the old main agent. Set it in the json file of agent22"),
SDATA (DTP_INTEGER,     "build_jobs",       SDF_RD,             "0",            "Jobs of make of build-package, build-projects and test-sdk when the command gives none, and the most that it may give: fit them to the memory of the node. 0: the default of yunetas, and the cores at most (test-sdk: half of the cores)"),
SDATA (DTP_INTEGER,     "build_net_timeout",SDF_RD,             "7200",         "Seconds that each network step of a build-package job may last (git fetch, git submodule update, extrae.sh): over it the step is stopped and the job fails, step-failed. The same for the git fetch of each project of a check-projects job, which goes on with the next one (fetch-timeout), and for the pull of each project of a build-projects job (pull-timeout). Fit it to the network of the node. 0: no limit"),
SDATA (DTP_LIST,        "install_package_hosts",SDF_RD,         "[]",           "Hosts that install-package downloads from, [\"github.com\"] for example: the host of the url must be one of them, whatever its port, or the command is refused (host-not-allowed). A redirect of that host is followed. Set it in the json file of agent22. []: any host"),
SDATA (DTP_INTEGER,     "timeout_print_role",SDF_RD,            "10000",        "Milliseconds a binary of upgrade-agent (the one uploaded, and the one that runs) has to answer its --print-role: over it the binary is killed and taken for no agent. The agent waits for it and does nothing else meanwhile. 0: no limit"),
SDATA (DTP_INTEGER,     "timeout_shell_command",SDF_RD,         "20000",        "Milliseconds that systemctl, journalctl, dpkg-query or rpm have to end when a command only reads with them (install-package-status, the unit of the main agent), and the systemctl that restarts the main agent: over it the program is killed and its output is taken for empty, or the restart for failed. The agent waits for it and does nothing else meanwhile. 0: no limit"),
SDATA (DTP_POINTER,     "user_data",        0,                  0,              "User data"),
SDATA (DTP_POINTER,     "user_data2",       0,                  0,              "More user data"),
SDATA (DTP_POINTER,     "subscriber",       0,                  0,              "Subscriber of output-events. Not a child gobj"),
SDATA_END()
};

/*---------------------------------------------*
 *      GClass trace levels
 *---------------------------------------------*/
enum {
    TRACE_MESSAGES = 0x0001,
};
PRIVATE const trace_level_t s_user_trace_level[16] = {
{"messages",        "Trace messages"},
{0, 0},
};

/*---------------------------------------------*
 *      GClass authz levels
 *---------------------------------------------*/

PRIVATE sdata_desc_t authz_table[] = {
/*-AUTHZ-- type---------name----------------flag----alias---items---description--*/
SDATAAUTHZ (DTP_SCHEMA, "open-console",     0,      0,      0,      "Permission to open a console, and to type in one (write-tty)"),
SDATAAUTHZ (DTP_SCHEMA, "close-console",    0,      0,      0,      "Permission to close console"),
SDATAAUTHZ (DTP_SCHEMA, "list-consoles",    0,      0,      0,      "Permission to list consoles"),
SDATAAUTHZ (DTP_SCHEMA, "install-package",  0,      0,      0,      "Permission to install a yuneta-agent package, from a url (install-package) or from the store of the node (install-stored-package), and to see how it went. Equivalent to root: the package is the one of the url, or of the name in the store, and of the sha256 given, and its scripts run as root"),
SDATAAUTHZ (DTP_SCHEMA, "upload-packages",  0,      0,      0,      "Permission to upload yuneta-agent packages into the store of this node and to list it (upload-package, list-stored-packages). It writes packages in the store and removes the old ones, and nothing else: installing one is install-package"),
SDATAAUTHZ (DTP_SCHEMA, "upgrade-agent",    0,      0,      0,      "Permission to replace the binary of the main agent and restart it. Equivalent to root where yuneta has sudo (the default of the package): the main agent runs the binary given, as yuneta"),
SDATAAUTHZ (DTP_SCHEMA, "restart-agent",    0,      0,      0,      "Permission to restart the main agent in its systemd unit, with the binary that is on disk (restart-agent)"),
SDATAAUTHZ (DTP_SCHEMA, "set-leaf",         0,      0,      0,      "Permission to close or open the node (set-leaf): the gate of the commands of the main agent and the users and roles of its Authz.initial_load. Equivalent to root over the main agent: it says who commands it"),
SDATAAUTHZ (DTP_SCHEMA, "read-built-packages",0,    0,      0,      "Permission to list the packages that `yunetas package` made on this node and to read them (list-built-packages, read-built-package), and the yunos of the registered projects that build-projects kept (list-built-yunos, read-built-yuno). It reads those files and nothing else"),
SDATAAUTHZ (DTP_SCHEMA, "read-files",       0,      0,      0,      "Permission to list the directories of the node and to read its files (list-directory, read-file-chunk): every one that the user of the agents can read, the private key of the agent, the TLS keys and the ssh keys of that user among them. It reads, and writes nothing"),
SDATAAUTHZ (DTP_SCHEMA, "build-packages",   0,      0,      0,      "Permission to build the package of this node at a tag (build-package) and to see how it goes (build-package-status), and to see what its registered projects have against their remotes (check-projects, check-projects-status). It chooses the version that the node runs after its next restart, as upgrade-agent does: the job runs as the owner of the agents, checks out the tag (the version of agent22 or a newer one, never older), builds the external libraries (the web server of /yuneta/bin among them), the SDK and the registered projects, and replaces the agents on disk (it does not restart them). Also to bring the registered projects up to date and to build them (build-projects, build-projects-status): it runs what their remotes have, as the owner of the agents. And to run the tests of the SDK of the node (test-sdk, test-sdk-status)"),
SDATA_END()
};

/*---------------------------------------------*
 *              Private data
 *---------------------------------------------*/
typedef struct _PRIVATE_DATA {
    BOOL enabled_yunos_running;

    hgobj gobj_tranger;
    json_t *tranger;

    json_t *list_consoles; // Dictionary of console names
    json_t *console_transports; // the transports (C_TCP) agent22 takes EV_TX_READY of: {"<pointer>": true}

    uint64_t t_read_busy_log;       // msectimer: the window of the last WARNING of a busy read-built-package
    json_int_t read_busy_refused;   // the busy read-built-package refused since that WARNING

    /*
     *  The upload in progress of upload-package: one at a time, in memory
     *  only (a restart of agent22 loses it)
     */
    BOOL upload_active;
    char upload_file[NAME_MAX];
    json_int_t upload_size;
    char upload_sha256[SHA256_HEX_LEN + 1];
    json_int_t upload_received;
    sha256_ctx_t upload_ctx;

    hgobj resource;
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

    /*----------------------------------------*
     *  Check node_owner
     *----------------------------------------*/
    const char *node_owner = gobj_yuno_node_owner();
    if(empty_string(node_owner)) {
        node_owner = "none";
        gobj_write_str_attr(gobj_yuno(), "node_owner", node_owner);

        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "yuneta_agent22: node_owner EMPTY, setting none",
            NULL
        );
        print_error(0, "yuneta_agent22: node_owner EMPTY, setting none");
    }

    /*----------------------------------------*
     *      Check user yuneta
     *----------------------------------------*/
    gobj_write_str_attr(
        gobj,
        "__username__",
        gobj_read_str_attr(gobj_yuno(), "__username__")
    );

    /*---------------------------------------*
     *      Check if already running
     *---------------------------------------*/
    {
        int pid = 0;

        FILE *file = fopen(pidfile, "r");
        if(file) {
            int x = fscanf(file, "%d", &pid);
            fclose(file);

            if(x != 1 || pid <= 0) {
                // pid 0 would be read as this very process (/proc/self)
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_OPERATIONAL,
                    "msg",          "%s", "pid file without a pid, removed",
                    "pid_file",     "%s", pidfile,
                    NULL
                );
                unlink(pidfile);
            } else if(pid != getpid()) {
                int ret = is_yuneta_agent22(pid);
                if(ret == 0) {
                    gobj_log_warning(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_INFO,
                        "msg",          "%s", "yuneta_agent22 already running, exiting",
                        "pid_in_file",  "%d", pid,
                        NULL
                    );
                    exit(0);
                } else if(ret == 1) {
                    unlink(pidfile);
                } else if(ret == 2) {
                    gobj_log_warning(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_OPERATIONAL,
                        "msg",          "%s", "pid file left by an agent that did not end in order: its pid is not an agent now (killed and not yet reaped, or taken by another program), removed",
                        "pid_in_file",  "%d", pid,
                        NULL
                    );
                    unlink(pidfile);
                } else {
                    gobj_log_error(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_SYSTEM,
                        "msg",          "%s", "cannot check pid",
                        "pid_in_file",  "%d", pid,
                        "errno",        "%d", errno,
                        "serrno",       "%s", strerror(errno),
                        NULL
                    );
                    unlink(pidfile);
                }
            }
        }
        file = open_file_to_write(pidfile, 0644);
        if(file) {
            fprintf(file, "%d\n", getpid());
            fclose(file);
        } else {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot write the pid file",
                "path",         "%s", pidfile,
                "errno",        "%d", errno,
                "serrno",       "%s", strerror(errno),
                NULL
            );
        }

        if (!atexit_registered) {
            atexit(remove_pid_file);
            atexit_registered = 1;
        }
    }

    /*-----------------------------*
     *      Consoles
     *-----------------------------*/
    priv->list_consoles = json_object();
    priv->console_transports = json_object();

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

    /*
     *  Do copy of heavy used parameters, for quick access.
     *  HACK The writable attributes must be repeated in mt_writing method.
     */
}

/***************************************************************************
 *      Framework Method writing
 ***************************************************************************/
PRIVATE void mt_writing(hgobj gobj, const char *path)
{
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    JSON_DECREF(priv->list_consoles);
    JSON_DECREF(priv->console_transports);

    remove_pid_file();
}

/***************************************************************************
 *      Framework Method start
 ***************************************************************************/
PRIVATE int mt_start(hgobj gobj)
{
    /*----------------------------------------*
     *  Start controlcenter if it has owner
     *----------------------------------------*/
    const char *node_owner = gobj_yuno_node_owner();
    if(strcasecmp(node_owner, "none")!=0) {
        hgobj gobj_controlcenter = gobj_find_service("controlcenter", TRUE);
        /*
         *  The card the control center sees says the os of this node
         *  (list-agents, list-nodes). Up to 7.34.38 it also said where the
         *  runtime of the node comes from (runtime_from) and whether it is
         *  a development machine: the kind of a node is the mark of the
         *  deploy center (root, leaf, dev). agent22 still refuses by itself
         *  what does not fit the disk of its node, whoever asks.
         */
        json_t *jn_extra_info = json_deep_copy(gobj_read_json_attr(gobj_controlcenter, "extra_info"));
        if(!json_is_object(jn_extra_info)) {
            JSON_DECREF(jn_extra_info)
            jn_extra_info = json_object();
        }
        json_object_set_new(jn_extra_info, "os", get_os_info());
        gobj_write_new_json_attr(gobj_controlcenter, "extra_info", jn_extra_info);
        gobj_start_tree(gobj_controlcenter);
    }

    return 0;
}

/***************************************************************************
 *      Framework Method stop
 ***************************************************************************/
PRIVATE int mt_stop(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*
     *  Close the live consoles (volatil C_PTY services): left running
     *  they reach gobj_end still started ("Destroying a RUNNING gobj").
     *  HACK copy the key: delete_console KW_EXTRACTs it from
     *  list_consoles and the original string dies mid-call.
     */
    const char *name; json_t *jn_console; void *n;
    json_object_foreach_safe(priv->list_consoles, n, name, jn_console) {
        char *name_ = gbmem_strdup(name);   // any length: a gobj name can exceed NAME_MAX - 1
        delete_console(gobj, name_);
        GBMEM_FREE(name_);
    }

    return 0;
}

/***************************************************************************
 *      Framework Method
 ***************************************************************************/
PRIVATE int mt_trace_on(hgobj gobj, const char *level, json_t *kw)
{
    treedb_set_trace(TRUE);

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *      Framework Method
 ***************************************************************************/
PRIVATE int mt_trace_off(hgobj gobj, const char *level, json_t *kw)
{
    treedb_set_trace(FALSE);

    KW_DECREF(kw);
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
PRIVATE json_t *cmd_list_consoles(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*----------------------------------------*
     *  Check AUTHZS
     *----------------------------------------*/
    const char *permission = "list-consoles";
    if(!gobj_user_has_authz(gobj, permission, kw_incref(kw), src)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: No permission to '%s' in service '%s'",
                gobj_yuno_role_plus_name(), permission, gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }

    /*----------------------------------------*
     *  List consoles
     *----------------------------------------*/
    int result = 0;
    json_t *jn_data = json_object();

    const char *name; json_t *jn_console;
    json_object_foreach(priv->list_consoles, name, jn_console) {
        json_t *jn_dup_console = json_deep_copy(jn_console);
        json_object_set_new(jn_data, name, jn_dup_console);

        json_t *jn_routes = kw_get_dict(gobj, jn_dup_console, "routes", 0, KW_REQUIRED);
        json_t *jn_gobjs = kw_get_dict(gobj, jn_dup_console, "gobjs", json_object(), KW_CREATE);

        const char *route_name; json_t *jn_route;
        json_object_foreach(jn_routes, route_name, jn_route) {
            const char *route_service = kw_get_str(gobj, jn_route, "route_service", "", KW_REQUIRED);
            const char *route_child = kw_get_str(gobj, jn_route,  "route_child", "", KW_REQUIRED);
            hgobj gobj_route_service = gobj_find_service(route_service, TRUE);
            if(gobj_route_service) {
                hgobj gobj_input_gate = gobj_child_by_name(gobj_route_service, route_child);
                if(!gobj_input_gate) {
                    gobj_log_error(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_INTERNAL,
                        "msg",          "%s", "no route child found",
                        "service",      "%s", route_service,
                        "child",        "%s", route_child,
                        NULL
                    );
                    json_object_set_new(jn_gobjs, route_name, json_string("ERROR route_child not found"));
                    result = -1;
                    continue;
                }
                json_t *jn_consoles = gobj_kw_get_user_data(gobj_input_gate, "consoles", 0, 0);
                json_object_set_new(jn_gobjs, route_name, json_deep_copy(jn_consoles));
            } else {
                json_object_set_new(jn_gobjs, route_name, json_string("ERROR route_service not found"));
                result = -1;
            }
        }
    }

    /*
     *  Inform
     */
    return msg_iev_build_response(
        gobj,
        result,
        json_sprintf("%s: ==> List consoles of agent22: '%s'",
            gobj_yuno_role_plus_name(), node_uuid()),
        0,
        jn_data, // owned
        kw  // owned
    );
}

/***************************************************************************
 *  The dict named `key` in `dict`. A console (or a route) is named by the
 *  user: the name is a KEY, as it is written (json_object_set), never a
 *  path -- read as one, a name holding the delimiter was not found, or
 *  found a field of another console.
 ***************************************************************************/
PRIVATE json_t *named_dict(hgobj gobj, json_t *dict, const char *key, BOOL required)
{
    json_t *jn = json_object_get(dict, key);
    if(json_is_object(jn)) {
        return jn;
    }
    if(required) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "named dict not found",
            "key",          "%s", key,
            NULL
        );
    }
    return NULL;
}

/***************************************************************************
 *  Take the dict named `key` out of `dict`: yours, NULL if not there.
 ***************************************************************************/
PRIVATE json_t *named_dict_take(json_t *dict, const char *key)
{
    json_t *jn = json_object_get(dict, key);
    if(!json_is_object(jn)) {
        return NULL;
    }
    json_incref(jn);
    json_object_del(dict, key);
    return jn;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_open_console(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*----------------------------------------*
     *  Check AUTHZS
     *----------------------------------------*/
    const char *permission = "open-console";
    if(!gobj_user_has_authz(gobj, permission, kw_incref(kw), src)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: No permission to '%s' in service '%s'",
                gobj_yuno_role_plus_name(), permission, gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }

    /*----------------------------------------*
     *  Open console
     *----------------------------------------*/
    const char *name = kw_get_str(gobj, kw, "name", "", 0);
    const char *process = kw_get_str(gobj, kw, "process", "bash", 0);
    const char *cwd = kw_get_str(gobj, kw, "cwd", "/home/yuneta", 0);
    int cx = kw_get_int(gobj, kw, "cx", 80, KW_WILD_NUMBER);
    int cy = kw_get_int(gobj, kw, "cy", 24, KW_WILD_NUMBER);

    if(empty_string(name)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What console name?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    if(empty_string(process)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What process?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  Get a iter of matched resources
     */
    hgobj gobj_console = 0;

    if(!kw_has_key(priv->list_consoles, name)) {
        /*
         *  New console
         */
        if(kw_size(priv->list_consoles) >= gobj_read_integer_attr(gobj, "max_consoles")) {
            return msg_iev_build_response(
                gobj,
                -1,
                json_sprintf(
                    "%s: Too much opened consoles: %d",
                    gobj_yuno_role_plus_name(),
                    (int)kw_size(priv->list_consoles)
                ),
                0,
                0,
                kw  // owned
            );
        }

        /*
         *  Create pseudoterminal
         */
        json_t *kw_pty = json_pack("{s:s, s:s, s:i, s:i}",
            "process", process,
            "cwd", cwd,
            "cols", cx,
            "rows", cy
        );
        gobj_console = gobj_create_service(name, C_PTY, kw_pty, gobj);
        if(!gobj_console) {
            return msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("%s: Cannot open console: '%s'", gobj_yuno_role_plus_name(), name),
                0,
                0,
                kw  // owned
            );
        }
        gobj_set_volatil(gobj_console, TRUE);

        /*
         *  Save console
         */
        json_t *jn_console = json_pack("{s:s, s:{}}",
            "process", process,
            "routes"
        );

        add_console_route(gobj, name, jn_console, src, kw);

        json_object_set(priv->list_consoles, name, jn_console); // save in local list

        json_decref(jn_console);

        gobj_start(gobj_console);

    } else {
        /*
         *  Console already exists
         */
        json_t *jn_console = named_dict(gobj, priv->list_consoles, name, TRUE);
        gobj_console = gobj_find_service(name, FALSE);
        if(!gobj_console) {
            return msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("%s: Console gobj not found: '%s'",
                    gobj_yuno_role_plus_name(), name),
                0,
                0,
                kw  // owned
            );
        }
        int ret = add_console_route(gobj, name, jn_console, src, kw);
        if(ret < 0 && ret != -2) {
            // -2 is not an error: same channel re-opening its console
            // (browser refresh), the route metadata was refreshed.
            return msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("%s: Error opening console: '%s'",
                    gobj_yuno_role_plus_name(), name),
                0,
                0,
                kw  // owned
            );
        }

        /*
         *  Re-attach: the live PTY published EV_TTY_OPEN at start only,
         *  replay it to the requester so its console leaves "Connecting…".
         */
        char route_name[NAME_MAX];
        snprintf(route_name, sizeof(route_name), "%s.%s",
            gobj_name(gobj_nearest_top_service(src)),
            gobj_name(src)
        );
        json_t *jn_routes = kw_get_dict(gobj, jn_console, "routes", 0, KW_REQUIRED);
        json_t *jn_route = named_dict(gobj, jn_routes, route_name, TRUE);
        if(jn_route) {
            // Same shape as C_PTY's EV_TTY_OPEN publish (minus fd/slave_name)
            json_t *jn_data = json_pack("{s:s, s:s, s:s, s:s, s:i, s:i}",
                "name", name,
                "process", kw_get_str(gobj, jn_console, "process", "", KW_REQUIRED),
                "uuid", node_uuid(),
                "cwd", gobj_read_str_attr(gobj_console, "cwd"),
                "rows", (int)gobj_read_integer_attr(gobj_console, "rows"),
                "cols", (int)gobj_read_integer_attr(gobj_console, "cols")
            );
            gobj_send_event(
                src,
                EV_TTY_OPEN,
                msg_iev_build_response(gobj,
                    0,  // result
                    0,  // comment
                    0,  // schema
                    jn_data,  // owned
                    json_incref(jn_route)  // owned
                ),
                gobj
            );
        }
    }

    /*
     *  Inform
     */
    return msg_iev_build_response(
        gobj,
        0,
        0,
        0,
        json_sprintf("%s: Console opened: '%s'", gobj_yuno_role_plus_name(), name),  // owned
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_close_console(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*----------------------------------------*
     *  Check AUTHZS
     *----------------------------------------*/
    const char *permission = "close-console";
    if(!gobj_user_has_authz(gobj, permission, kw_incref(kw), src)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: No permission to '%s' in service '%s'",
                gobj_yuno_role_plus_name(), permission, gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }


    /*----------------------------------------*
     *  Close console
     *----------------------------------------*/
    const char *name = kw_get_str(gobj, kw, "name", "", 0);

    if(empty_string(name)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What console name?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    json_t *jn_console = named_dict(gobj, priv->list_consoles, name, FALSE);
    if(!jn_console) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Console not found: '%s'", gobj_yuno_role_plus_name(), name),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  Delete console or route
     */
    int ret = 0;
    hgobj gobj_console = gobj_find_service(name, TRUE);
    if(gobj_console) {
        ret = gobj_stop(gobj_console); // volatil, auto-destroy
    } else {
        ret = -1;
    }

    /*
     *  Inform
     */
    return msg_iev_build_response(
        gobj,
        ret,
        json_sprintf("%s: Console closed: '%s'", gobj_yuno_role_plus_name(), name),
        0,
        0, // owned
        kw  // owned
    );
}

/***************************************************************************
 *  Replace the binary of the main agent and restart it: the twin of the
 *  rule that each agent maintains the other. The binary is written as
 *  `/yuneta/agent/upgrade/yuneta_agent` (a yuno refuses to run under a
 *  name that is not its role, so it keeps its name, and the directory is
 *  on the same filesystem as the agent's, for the rename), must say it is
 *  a yuneta_agent (--print-role). The binary that RUNS is kept as
 *  `backups/yuneta_agent`, ONE copy, which keeps the name of its role (a
 *  yuno runs only under it), and its version is the one the answer gives:
 *  it is copied from /proc/<MainPID>/exe of the unit (to
 *  `upgrade/running/yuneta_agent`, the name of its role, for --print-role).
 *  A build that ran before has replaced the file on disk already, so the
 *  file is not the binary that runs. With no unit, or /proc not readable,
 *  the file on disk is kept (a hard link), and the answer says so. The
 *  copy is replaced each time, except by an upgrade to the release that
 *  runs: then it holds the release before, and is left as it is. A
 *  development machine keeps no copy. The new binary takes its name
 *  with one rename(). Then the agent is
 *  restarted in its systemd unit (`sudo -n systemctl restart --no-block`),
 *  so this answers before the main agent is back.
 *
 *  Only on a node that builds from source: on a package node what runs
 *  is what its package installed, and the agent comes in the package.
 *  An agent that runs outside its unit is not restarted: the answer says
 *  so, and the binary on disk is the new one.
 ***************************************************************************/
PRIVATE json_t *cmd_upgrade_agent(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    /*----------------------------------------*
     *  Check AUTHZS
     *----------------------------------------*/
    const char *permission = "upgrade-agent";
    if(!gobj_user_has_authz(gobj, permission, kw_incref(kw), src)) {
        return refuse_command(gobj, "no-permission",
            json_sprintf("%s: No permission to '%s' in service '%s'",
                gobj_yuno_role_plus_name(), permission, gobj_name(gobj)),
            kw  // owned
        );
    }

    if(!node_builds_from_source()) {
        return refuse_command(gobj, "package-node",
            json_sprintf(
                "%s: this node runs from a package (no sources in %s): "
                "its agent comes in the package",
                gobj_yuno_role_plus_name(), YUNETAS_SOURCE_DIR
            ),
            kw  // owned
        );
    }

    if(build_package_runs(gobj)) {
        return refuse_command(gobj, "busy",
            json_sprintf(
                "%s: a build-package job runs, and it replaces the agents on disk: "
                "ask again when it ends (build-package-status)",
                gobj_yuno_role_plus_name()
            ),
            kw  // owned
        );
    }
    if(test_sdk_builds(gobj)) {
        return refuse_busy(gobj, "test-sdk", kw);
    }

    const char *content64 = kw_get_str(gobj, kw, "content64", "", 0);
    if(empty_string(content64)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: No data in content64", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    char agent_path[PATH_MAX];
    char new_path[PATH_MAX];
    if(!build_path(agent_path, sizeof(agent_path), AGENT_DIR, MAIN_AGENT, NULL) ||
            !build_path(new_path, sizeof(new_path), AGENT_UPGRADE_DIR, MAIN_AGENT, NULL)) {
        // Error already logged
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: cannot build the paths of the agent", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    if(!is_directory(AGENT_UPGRADE_DIR) && mkrdir(AGENT_UPGRADE_DIR, yuneta_xpermission()) < 0) {
        // Error already logged
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: cannot create '%s'", gobj_yuno_role_plus_name(), AGENT_UPGRADE_DIR),
            0,
            0,
            kw  // owned
        );
    }

    gbuffer_t *gbuf_content = gbuffer_base64_to_binary_from_peer(gobj, content64, strlen(content64));
    if(!gbuf_content) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Bad data in content64", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  The new binary takes the mode of the one it replaces
     */
    mode_t mode = 0775;
    struct stat st;
    if(stat(agent_path, &st) == 0) {
        mode = st.st_mode & 07777;
    }
    if(gbuf2file(gobj, gbuf_content, new_path, (int)mode, TRUE) < 0 ||
            chmod(new_path, mode) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot write the new binary of the main agent",
            "path",         "%s", new_path,
            "errno",        "%d", errno,
            "strerror",     "%s", strerror(errno),
            NULL
        );
        unlink(new_path);
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: cannot write '%s'", gobj_yuno_role_plus_name(), new_path),
            0,
            0,
            kw  // owned
        );
    }

    /*----------------------------------------*
     *  Is it a yuneta_agent?
     *----------------------------------------*/
    json_t *new_info = binary_role_info(gobj, new_path);
    const char *new_role = new_info? kw_get_str(gobj, new_info, "role", "", 0) : "";
    if(strcmp(new_role, MAIN_AGENT) != 0) {
        json_t *comment = json_sprintf(
            "%s: not a %s binary (it says role '%s')",
            gobj_yuno_role_plus_name(), MAIN_AGENT, new_role
        );
        JSON_DECREF(new_info)
        unlink(new_path);
        return msg_iev_build_response(
            gobj,
            -1,
            comment,
            0,
            0,
            kw  // owned
        );
    }

    char new_version[NAME_MAX];
    snprintf(new_version, sizeof(new_version), "%s", kw_get_str(gobj, new_info, "version", "", 0));
    JSON_DECREF(new_info)

    /*----------------------------------------*
     *  The binary that runs: its version
     *----------------------------------------*/
    char running_path[PATH_MAX] = "";
    BOOL from_running = (copy_running_main_agent(gobj, running_path, sizeof(running_path)) == 0)?
        TRUE : FALSE;
    if(!from_running) {
        running_path[0] = 0;
    }
    char old_version[NAME_MAX] = "";
    json_t *old_info = binary_role_info(gobj, from_running? running_path : agent_path);
    if(old_info) {
        snprintf(old_version, sizeof(old_version), "%s", kw_get_str(gobj, old_info, "version", "", 0));
        JSON_DECREF(old_info)
    }

    /*----------------------------------------*
     *  Keep the one that runs, then replace it
     *----------------------------------------*/
    BOOL development = gobj_read_bool_attr(gobj, "development_machine");
    char backup_path[PATH_MAX] = "";
    BOOL backup_was_there = FALSE;
    if(development) {
        if(from_running) {
            unlink(running_path);
        }
    } else {
        char staged_path[PATH_MAX];
        if(!build_path(backup_path, sizeof(backup_path), AGENT_BACKUP_DIR, MAIN_AGENT, NULL) ||
                !build_path(staged_path, sizeof(staged_path), AGENT_UPGRADE_DIR, "kept-" MAIN_AGENT, NULL)) {
            // Error already logged
            unlink(new_path);
            if(from_running) {
                unlink(running_path);
            }
            return msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("%s: cannot build the path of the backup", gobj_yuno_role_plus_name()),
                0,
                0,
                kw  // owned
            );
        }
        if(!is_directory(AGENT_BACKUP_DIR) && mkrdir(AGENT_BACKUP_DIR, yuneta_xpermission()) < 0) {
            // Error already logged
            unlink(new_path);
            if(from_running) {
                unlink(running_path);
            }
            return msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("%s: cannot create '%s'", gobj_yuno_role_plus_name(), AGENT_BACKUP_DIR),
                0,
                0,
                kw  // owned
            );
        }

        backup_was_there = (access(backup_path, F_OK) == 0 && strcmp(old_version, new_version) == 0)?
            TRUE : FALSE;
        if(backup_was_there) {
            if(from_running) {
                unlink(running_path);
            }
        } else {
            const char *kept = from_running? running_path : agent_path;
            int ret;
            if(from_running) {
                ret = rename(running_path, backup_path);
            } else {
                /*
                 *  Linked beside, then renamed over the old copy: the old
                 *  copy is never gone before the new one is in place
                 */
                unlink(staged_path);
                ret = link(agent_path, staged_path);
                if(ret == 0) {
                    ret = rename(staged_path, backup_path);
                    if(ret < 0) {
                        int err = errno;
                        unlink(staged_path);
                        errno = err;
                    }
                }
            }
            if(ret < 0 && !(errno == ENOENT && !from_running)) {   // no file on disk: nothing to keep
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_SYSTEM,
                    "msg",          "%s", "Cannot keep the binary of the main agent: not replaced",
                    "path",         "%s", kept,
                    "backup",       "%s", backup_path,
                    "errno",        "%d", errno,
                    "strerror",     "%s", strerror(errno),
                    NULL
                );
                unlink(new_path);
                if(from_running) {
                    unlink(running_path);
                }
                return msg_iev_build_response(
                    gobj,
                    -1,
                    json_sprintf("%s: cannot keep '%s' as '%s': not replaced",
                        gobj_yuno_role_plus_name(), kept, backup_path),
                    0,
                    0,
                    kw  // owned
                );
            }
        }
    }

    if(rename(new_path, agent_path) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "rename() FAILED: the main agent binary not replaced",
            "path",         "%s", new_path,
            "destination",  "%s", agent_path,
            "errno",        "%d", errno,
            "strerror",     "%s", strerror(errno),
            NULL
        );
        unlink(new_path);
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: cannot rename '%s' to '%s'",
                gobj_yuno_role_plus_name(), new_path, agent_path),
            0,
            0,
            kw  // owned
        );
    }

    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_OPERATIONAL,
        "msg",          "%s", "Main agent binary replaced",
        "old_version",  "%s", old_version,
        "old_from",     "%s", from_running? "running" : "disk",
        "new_version",  "%s", new_version,
        "backup",       "%s", backup_path,
        "backup_was_there", "%d", backup_was_there,
        "development_machine", "%d", development,
        NULL
    );

    /*----------------------------------------*
     *  Restart it in its unit
     *----------------------------------------*/
    int restarted = restart_main_agent(gobj);
    const char *restart;
    switch(restarted) {
        case 0:
            restart = "restart of " MAIN_AGENT_UNIT " queued";
            break;
        case 1:
            restart = "it runs outside its systemd unit: NOT restarted, restart it by hand";
            break;
        default:
            restart = "the restart of " MAIN_AGENT_UNIT " FAILED: the binary on disk is the new one";
            break;
    }

    const char *old_shown = empty_string(old_version)? "?" : old_version;
    json_t *jn_comment;
    if(development) {
        jn_comment = json_sprintf("%s: %s %s -> %s, no copy of the old one kept (a development machine); %s",
            gobj_yuno_role_plus_name(), MAIN_AGENT, old_shown, new_version, restart
        );
    } else if(backup_was_there) {
        jn_comment = json_sprintf("%s: %s %s -> %s, %s left as it was (the release before %s); %s",
            gobj_yuno_role_plus_name(), MAIN_AGENT, old_shown, new_version,
            backup_path, new_version, restart
        );
    } else {
        jn_comment = json_sprintf("%s: %s %s -> %s, the %s kept as %s; %s",
            gobj_yuno_role_plus_name(), MAIN_AGENT, old_shown, new_version,
            from_running? "one that runs" : "one on disk (NOT the one that runs: see the log)",
            backup_path, restart
        );
    }

    json_t *jn_data = json_pack("{s:s, s:s, s:s, s:s, s:b, s:s}",
        "old_version", old_version,
        "old_from", from_running? "running" : "disk",
        "new_version", new_version,
        "backup", backup_path,
        "backup_was_there", backup_was_there,
        "restart", restart
    );
    return msg_iev_build_response(
        gobj,
        (restarted < 0)? -1 : 0,
        jn_comment,
        0,
        jn_data, // owned
        kw  // owned
    );
}

/***************************************************************************
 *  Restart the main agent in its systemd unit, with the binary on disk, or
 *  start it when it does not run: upgrade-agent without the upload, the
 *  mirror of restart-agent22 of the main agent. For a node whose binary on
 *  disk is already the one it must run, and only needs it to start: a json
 *  of the main agent that changed, a group given to yuneta (a process keeps
 *  the groups it started with), or a main agent that runs an older binary
 *  than the one on disk.
 *
 *  Refused (data.reason) without the permission (no-permission), while a
 *  build-package job holds its lock (busy: it replaces the agents on disk;
 *  build-lock-error when the lock cannot be read), when the binary on disk
 *  does not say it is a main agent (not-agent), and when the main agent
 *  runs outside its unit (outside-unit: a start of the unit would meet it
 *  and fail). `sudo -n systemctl restart --no-block`: the answer comes
 *  before the main agent is back, and a failure of it is restart-failed.
 ***************************************************************************/
PRIVATE json_t *cmd_restart_agent(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    /*----------------------------------------*
     *  Check AUTHZS
     *----------------------------------------*/
    const char *permission = "restart-agent";
    if(!gobj_user_has_authz(gobj, permission, kw_incref(kw), src)) {
        return refuse_command(gobj, "no-permission",
            json_sprintf("%s: No permission to '%s' in service '%s'",
                gobj_yuno_role_plus_name(), permission, gobj_name(gobj)),
            kw  // owned
        );
    }

    int held = job_lock_held(gobj, BUILD_PACKAGE_DIR);
    if(held > 0) {
        return refuse_command(gobj, "busy",
            json_sprintf(
                "%s: a build-package job runs, and it replaces the agents on disk: "
                "ask again when it ends (build-package-status)",
                gobj_yuno_role_plus_name()
            ),
            kw  // owned
        );
    }
    if(held < 0) {
        return refuse_command(gobj, "build-lock-error",
            json_sprintf("%s: cannot read the lock of build-package (%s/lock): see the log",
                gobj_yuno_role_plus_name(), BUILD_PACKAGE_DIR),
            kw  // owned
        );
    }
    if(test_sdk_builds(gobj)) {
        return refuse_busy(gobj, "test-sdk", kw);
    }

    /*----------------------------------------*
     *  The binary on disk, the one that starts
     *----------------------------------------*/
    char agent_path[PATH_MAX];
    if(!build_path(agent_path, sizeof(agent_path), AGENT_DIR, MAIN_AGENT, NULL)) {
        // Error already logged
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: cannot build the path of the agent", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    json_t *jn_disk = binary_role_info(gobj, agent_path);
    const char *disk_role = jn_disk? kw_get_str(gobj, jn_disk, "role", "", 0) : "";
    if(strcmp(disk_role, MAIN_AGENT) != 0) {
        json_t *jn_comment = json_sprintf(
            "%s: %s is not a main agent (it says role '%s'): not restarted",
            gobj_yuno_role_plus_name(), agent_path, disk_role
        );
        JSON_DECREF(jn_disk)
        return refuse_command(gobj, "not-agent", jn_comment, kw);
    }
    char version[NAME_MAX];
    snprintf(version, sizeof(version), "%s", kw_get_str(gobj, jn_disk, "version", "", 0));
    JSON_DECREF(jn_disk)

    /*----------------------------------------*
     *  The one that runs, in its unit or not
     *----------------------------------------*/
    long unit_pid = main_agent_unit_pid(gobj);
    if(unit_pid <= 0 && main_agent_runs()) {
        return refuse_command(gobj, "outside-unit",
            json_sprintf(
                "%s: the main agent runs outside its systemd unit (%s): not restarted, "
                "stop it and start the unit by hand",
                gobj_yuno_role_plus_name(), MAIN_AGENT_UNIT),
            kw  // owned
        );
    }

    /*----------------------------------------*
     *  Restart it
     *----------------------------------------*/
    if(queue_main_agent_restart(gobj) < 0) {
        return refuse_command(gobj, "restart-failed",
            json_sprintf("%s: the restart of %s FAILED: see the log",
                gobj_yuno_role_plus_name(), MAIN_AGENT_UNIT),
            kw  // owned
        );
    }

    BOOL was_running = (unit_pid > 0)? TRUE : FALSE;
    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_OPERATIONAL,
        "msg",          "%s", was_running? "main agent: restart queued" : "main agent: start queued",
        "unit",         "%s", MAIN_AGENT_UNIT,
        "version",      "%s", version,
        NULL
    );

    json_t *jn_comment;
    if(was_running) {
        jn_comment = json_sprintf("%s: restart of %s queued: it starts %s %s",
            gobj_yuno_role_plus_name(), MAIN_AGENT_UNIT, MAIN_AGENT, version
        );
    } else {
        jn_comment = json_sprintf("%s: the main agent did not run: start of %s queued (%s %s)",
            gobj_yuno_role_plus_name(), MAIN_AGENT_UNIT, MAIN_AGENT, version
        );
    }
    return msg_iev_build_response(
        gobj,
        0,
        jn_comment,
        0,
        json_pack("{s:s, s:s, s:b}",
            "unit", MAIN_AGENT_UNIT,
            "version", version,
            "was_running", was_running
        ),
        kw  // owned
    );
}




/***************************************************************************
 *  What set-leaf can seed, and nothing more: a user is linked only to the
 *  roles of a leaf (agent-deploy, agent-deploy-configs, agent-operate,
 *  agent-read, agent-test; not agent-console, which is a shell of the node) or
 *  to a role given in the same call, and a role given has an id that starts
 *  with "leaf-" (no seeded role does: a role given named "root" would link
 *  its users to the root of the store, which a seed never rewrites) and
 *  only grants command-yuno of the agent, scoped, with no parent. So
 *  set-leaf closes a node and links its operators, and cannot make anybody
 *  root. A user given has only an id and roles (7.34.41+), so set-leaf
 *  writes no credentials and no other key of a user, a new one or one that
 *  the json has. NULL when the seeds can go, else why not.
 ***************************************************************************/
PRIVATE const char *refuse_leaf_seeds(json_t *jn_users, json_t *jn_roles)
{
    static const char *leaf_roles[] = {
        "agent-deploy", "agent-deploy-configs", "agent-operate", "agent-read", "agent-test", NULL
    };
    if(!json_absent(jn_roles)) {
        if(!json_is_array(jn_roles)) {
            return "roles is not a list";
        }
        size_t i; json_t *role;
        json_array_foreach(jn_roles, i, role) {
            const char *id = json_string_value(json_object_get(role, "id"));
            const char *service = json_string_value(json_object_get(role, "service"));
            const char *permission = json_string_value(json_object_get(role, "permission"));
            const char *parent = json_string_value(json_object_get(role, "parent_role_id"));
            json_t *parameters = json_object_get(role, "parameters");
            if(empty_string(id) || strncmp(id, "leaf-", 5)!=0 || strlen(id) == 5 ||
                    !service || strcmp(service, "agent")!=0 ||
                    !permission || strcmp(permission, "command-yuno")!=0 ||
                    json_object_get(role, "permissions") ||
                    !empty_string(parent) ||
                    !json_is_object(parameters) || json_object_size(parameters)==0) {
                return "a role given must have an id that starts with leaf- and can only grant "
                    "command-yuno of the service agent, with parameters (its scope) and no parent";
            }
        }
    }
    if(!json_absent(jn_users)) {
        if(!json_is_array(jn_users)) {
            return "users is not a list";
        }
        size_t i; json_t *user;
        json_array_foreach(jn_users, i, user) {
            json_t *jn_refs = json_object_get(user, "roles");
            if(!json_is_array(jn_refs)) {
                return "a user given has no list of roles";
            }
            const char *ukey; json_t *uvalue;
            json_object_foreach(user, ukey, uvalue) {
                if(strcmp(ukey, "id")!=0 && strcmp(ukey, "roles")!=0) {
                    return "a user given can only have an id and roles";
                }
            }
            size_t j; json_t *jn_ref;
            json_array_foreach(jn_refs, j, jn_ref) {
                const char *ref = json_string_value(jn_ref);
                char role_id[NAME_MAX];
                if(!ref || strncmp(ref, "roles^", 6)!=0 ||
                        strlen(ref) < 6 + sizeof("^users") ||
                        strcmp(ref + strlen(ref) - 6, "^users")!=0 ||
                        strlen(ref) - 12 >= sizeof(role_id)) {
                    return "a role of a user given is not written roles^<role>^users";
                }
                snprintf(role_id, sizeof(role_id), "%.*s", (int)(strlen(ref) - 12), ref + 6);
                BOOL allowed = FALSE;
                for(int k=0; leaf_roles[k]; k++) {
                    if(strcmp(role_id, leaf_roles[k])==0) {
                        allowed = TRUE;
                    }
                }
                size_t r; json_t *role;
                json_array_foreach(jn_roles, r, role) {
                    const char *id = json_string_value(json_object_get(role, "id"));
                    if(id && strcmp(role_id, id)==0) {
                        allowed = TRUE;
                    }
                }
                if(!allowed) {
                    return "a user given can only be linked to agent-deploy, agent-deploy-configs, "
                        "agent-operate, agent-read, agent-test or a role given in the same call";
                }
            }
        }
    }
    return NULL;
}

/***************************************************************************
 *  Merge the roles `given` into the list `list` of Authz.initial_load, by
 *  id: a role given replaces the one of the same id, a new one is appended.
 *  The roles given are the leaf- roles of the deploy center (see
 *  refuse_leaf_seeds()), so a new scope of one replaces the old one.
 *  -1 when a role given is not a dict with a string id (nothing merged).
 ***************************************************************************/
PRIVATE int merge_roles_by_id(json_t *list, json_t *given)
{
    size_t i; json_t *seed;
    json_array_foreach(given, i, seed) {
        if(!json_is_object(seed) || !json_is_string(json_object_get(seed, "id"))) {
            return -1;
        }
    }
    json_array_foreach(given, i, seed) {
        const char *id = json_string_value(json_object_get(seed, "id"));
        BOOL replaced = FALSE;
        size_t j; json_t *old;
        json_array_foreach(list, j, old) {
            const char *old_id = json_string_value(json_object_get(old, "id"));
            if(old_id && strcmp(old_id, id)==0) {
                json_array_set(list, j, seed);
                replaced = TRUE;
                break;
            }
        }
        if(!replaced) {
            json_array_append(list, seed);
        }
    }
    return 0;
}

/***************************************************************************
 *  The entry of the user `id` in the list `list` of Authz.initial_load,
 *  or NULL.
 ***************************************************************************/
PRIVATE json_t *find_user_seed(json_t *list, const char *id)
{
    size_t j; json_t *old;
    json_array_foreach(list, j, old) {
        const char *old_id = json_string_value(json_object_get(old, "id"));
        if(old_id && strcmp(old_id, id)==0) {
            return old;
        }
    }
    return NULL;
}

/***************************************************************************
 *  Merge the users `given` into the list `list` of Authz.initial_load, by
 *  id (7.34.41+). A user that the list has already keeps its entry: the
 *  roles given are added to its roles, each one once, and its other keys
 *  stay (a user given has only an id and roles, see refuse_leaf_seeds()).
 *  So set-leaf never takes away a link that the json declares, the root of
 *  an administrator or the roles of agent22 of a deployer, which nobody
 *  could give back through it (it links only the roles of a leaf). Up to
 *  7.34.40 the user given replaced the whole entry. A new user is appended
 *  as it is given.
 *  -1 when a user given is not a dict with a string id and a list of
 *  roles, or the entry of the same id has roles that are not a list or a
 *  string (nothing merged).
 ***************************************************************************/
PRIVATE int merge_users_by_id(json_t *list, json_t *given)
{
    size_t i; json_t *user;
    json_array_foreach(given, i, user) {
        if(!json_is_object(user) || !json_is_string(json_object_get(user, "id")) ||
                !json_is_array(json_object_get(user, "roles"))) {
            return -1;
        }
        json_t *old = find_user_seed(list, json_string_value(json_object_get(user, "id")));
        if(old) {
            json_t *old_roles = json_object_get(old, "roles");
            if(!json_absent(old_roles) && !json_is_array(old_roles) && !json_is_string(old_roles)) {
                return -1;
            }
        }
    }
    json_array_foreach(given, i, user) {
        json_t *old = find_user_seed(list, json_string_value(json_object_get(user, "id")));
        if(!old) {
            if(json_array_append_new(list, json_deep_copy(user))<0) {
                return -1;
            }
            continue;
        }
        json_t *old_roles = json_object_get(old, "roles");
        json_t *roles = json_array();
        if(json_is_array(old_roles)) {
            json_array_extend(roles, old_roles);
        } else if(json_is_string(old_roles)) {
            json_array_append(roles, old_roles);
        }
        size_t j; json_t *ref;
        json_array_foreach(json_object_get(user, "roles"), j, ref) {
            BOOL present = FALSE;
            size_t k; json_t *have;
            json_array_foreach(roles, k, have) {
                if(json_equal(have, ref)) {
                    present = TRUE;
                    break;
                }
            }
            if(!present) {
                json_array_append(roles, ref);
            }
        }
        json_object_set_new(old, "roles", roles);
    }
    return 0;
}

/***************************************************************************
 *  Close or open the node for a deploy center: the gate of the commands of
 *  the main agent (`"yuno": {"enable_command_authz": ...}` of its json file)
 *  and the users and roles of its `Authz.initial_load`, in one write: a
 *  temporary file renamed over the json, with a copy of the old one kept.
 *  The links and the gate go in the same write, so whoever closes the node
 *  is linked when the gate takes effect. Then the main agent restarts as
 *  restart-agent does (its yunos go on). The json is read as plain json: one
 *  with comments (the `#^^` of the loader) is refused, because a rewrite
 *  would lose them. So is one that writes `authz.initial_load` in another
 *  case: that key replaces the seeds of the agent instead of adding to them,
 *  and a closed node would lose the roles of a leaf.
 ***************************************************************************/
PRIVATE json_t *cmd_set_leaf(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    /*----------------------------------------*
     *  Check AUTHZS
     *----------------------------------------*/
    const char *permission = "set-leaf";
    if(!gobj_user_has_authz(gobj, permission, kw_incref(kw), src)) {
        return refuse_command(gobj, "no-permission",
            json_sprintf("%s: No permission to '%s' in service '%s'",
                gobj_yuno_role_plus_name(), permission, gobj_name(gobj)),
            kw  // owned
        );
    }

    /*----------------------------------------*
     *  Parameters
     *----------------------------------------*/
    json_t *jn_authz = json_object_get(kw, "command_authz");
    if(!json_is_boolean(jn_authz)) {
        return refuse_command(gobj, "bad-parameter",
            json_sprintf("%s: command_authz=true|false is required", gobj_yuno_role_plus_name()),
            kw  // owned
        );
    }
    BOOL command_authz = json_is_true(jn_authz);
    json_t *jn_users = json_object_get(kw, "users");
    json_t *jn_roles = json_object_get(kw, "roles");
    const char *why = refuse_leaf_seeds(jn_users, jn_roles);
    if(why) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_AUTH,
            "msg",          "%s", "set-leaf: users or roles out of what a leaf takes, refused",
            "why",          "%s", why,
            "username",     "%s", kw_get_str(gobj, kw, "__username__", "", 0),
            NULL
        );
        return refuse_command(gobj, "bad-seeds",
            json_sprintf("%s: %s: nothing changed", gobj_yuno_role_plus_name(), why),
            kw  // owned
        );
    }

    /*----------------------------------------*
     *  The main agent can be restarted
     *----------------------------------------*/
    int held = job_lock_held(gobj, BUILD_PACKAGE_DIR);
    if(held != 0) {
        return refuse_command(gobj, held > 0? "busy" : "build-lock-error",
            json_sprintf(held > 0?
                "%s: a build-package job runs, and it replaces the agents on disk: ask again when it ends" :
                "%s: cannot read the lock of build-package: see the log",
                gobj_yuno_role_plus_name()),
            kw  // owned
        );
    }
    if(test_sdk_builds(gobj)) {
        return refuse_busy(gobj, "test-sdk", kw);
    }
    if(main_agent_unit_pid(gobj) <= 0 && main_agent_runs()) {
        return refuse_command(gobj, "outside-unit",
            json_sprintf(
                "%s: the main agent runs outside its systemd unit (%s): nothing changed, "
                "stop it and start the unit by hand",
                gobj_yuno_role_plus_name(), MAIN_AGENT_UNIT),
            kw  // owned
        );
    }

    /*----------------------------------------*
     *  The json file of the main agent
     *----------------------------------------*/
    char path[PATH_MAX];
    char tmp_path[PATH_MAX];
    char backup_path[PATH_MAX];
    if(!build_path(path, sizeof(path), AGENT_DIR, MAIN_AGENT ".json", NULL) ||
            !build_path(tmp_path, sizeof(tmp_path), AGENT_DIR, "." MAIN_AGENT ".json.set-leaf", NULL) ||
            !build_path(backup_path, sizeof(backup_path), AGENT_DIR, MAIN_AGENT ".json.pre-set-leaf", NULL)) {
        return refuse_command(gobj, "bad-path",
            json_sprintf("%s: cannot build the path of the json of the main agent", gobj_yuno_role_plus_name()),
            kw  // owned
        );  // Error already logged
    }
    struct stat st;
    if(stat(path, &st) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "set-leaf: the json of the main agent cannot be read",
            "path",         "%s", path,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return refuse_command(gobj, "no-json",
            json_sprintf("%s: cannot read %s: %s", gobj_yuno_role_plus_name(), path, strerror(errno)),
            kw  // owned
        );
    }
    json_error_t error;
    json_t *root = json_load_file(path, 0, &error);
    if(!json_is_object(root)) {
        json_t *comment = json_sprintf(
            "%s: %s is not plain json (line %d: %s): nothing changed. "
            "A config with comments (#^^) must lose them by hand first",
            gobj_yuno_role_plus_name(), path, error.line, error.text
        );
        JSON_DECREF(root)
        return refuse_command(gobj, "bad-json", comment, kw);
    }

    json_t *jn_global = json_object_get(root, "global");
    if(!jn_global) {
        jn_global = json_object();
        json_object_set_new(root, "global", jn_global);
    }
    const char *key; json_t *value;
    json_object_foreach(jn_global, key, value) {
        if(strcasecmp(key, "Authz.initial_load")==0 && strcmp(key, "Authz.initial_load")!=0) {
            json_t *comment = json_sprintf(
                "%s: %s writes '%s': it replaces the seeds of the main agent, the roles of a "
                "leaf among them. Write it Authz.initial_load first: nothing changed",
                gobj_yuno_role_plus_name(), path, key
            );
            JSON_DECREF(root)
            return refuse_command(gobj, "initial-load-case", comment, kw);
        }
    }
    json_t *jn_initial_load = json_object_get(jn_global, "Authz.initial_load"); // a key: it holds dots
    if(!jn_initial_load) {
        jn_initial_load = json_object();
        json_object_set_new(jn_global, "Authz.initial_load", jn_initial_load);
    }
    const char *sections[] = {"users", "roles"};
    json_t *givens[] = {jn_users, jn_roles};
    for(int k=0; k<2; k++) {
        if(json_absent(givens[k])) {
            continue;
        }
        json_t *list = json_object_get(jn_initial_load, sections[k]);
        if(!list) {
            list = json_array();
            json_object_set_new(jn_initial_load, sections[k], list);
        }
        if(!json_is_array(list) || !json_is_array(givens[k]) ||
                (k==0? merge_users_by_id(list, givens[k]) : merge_roles_by_id(list, givens[k]))<0) {
            json_t *comment = json_sprintf(
                "%s: the %s given, or the ones of %s, are not a list of dicts with an id: nothing changed",
                gobj_yuno_role_plus_name(), sections[k], path
            );
            JSON_DECREF(root)
            return refuse_command(gobj, "bad-seeds", comment, kw);
        }
    }
    json_t *jn_yuno = json_object_get(root, "yuno");
    if(!jn_yuno) {
        jn_yuno = json_object();
        json_object_set_new(root, "yuno", jn_yuno);
    }
    json_object_set_new(jn_yuno, "enable_command_authz", json_boolean(command_authz));

    /*----------------------------------------*
     *  One write: the copy, the temporary
     *  file, and its rename over the json
     *----------------------------------------*/
    /*
     *  The copy is a hard link to the old file (it keeps the old bytes when
     *  the new file is renamed over the name), and the temporary file is
     *  created new (O_EXCL|O_NOFOLLOW): neither follows a link left there
     */
    int ret = 0;
    if((unlink(backup_path) < 0 && errno != ENOENT) || link(path, backup_path) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "set-leaf: cannot keep the copy of the old json",
            "path",         "%s", backup_path,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        ret = -1;
    }
    int fd = -1;
    if(ret == 0) {
        if(unlink(tmp_path) < 0 && errno != ENOENT) {
            ret = -1;
        } else {
            fd = open(tmp_path, O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC, st.st_mode & 0777);
        }
        if(fd < 0 || fchmod(fd, st.st_mode & 0777) < 0 ||
                json_dumpfd(root, fd, JSON_INDENT(4)) < 0 || fsync(fd) < 0 ||
                rename(tmp_path, path) < 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "set-leaf: cannot put the new json in place",
                "path",         "%s", path,
                "serrno",       "%s", strerror(errno),
                NULL
            );
            ret = -1;
        }
        if(fd >= 0) {
            close(fd);
        }
    }
    JSON_DECREF(root)
    if(ret < 0) {
        unlink(tmp_path);
        return refuse_command(gobj, "write-failed",
            json_sprintf("%s: cannot write %s (see the log): nothing changed", gobj_yuno_role_plus_name(), path),
            kw  // owned
        );
    }

    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_OPERATIONAL,
        "msg",          "%s", command_authz? "set-leaf: node closed (gate on)" : "set-leaf: node opened (gate off)",
        "path",         "%s", path,
        "backup",       "%s", backup_path,
        "username",     "%s", kw_get_str(gobj, kw, "__username__", "", 0),
        NULL
    );

    /*----------------------------------------*
     *  The main agent takes it at its start
     *----------------------------------------*/
    int restarted = queue_main_agent_restart(gobj);    // Error already logged
    return msg_iev_build_response(
        gobj,
        restarted < 0? -1 : 0,
        json_sprintf(restarted < 0?
            "%s: %s written, but the restart of the main agent failed (see the log)" :
            "%s: %s written: restart of the main agent queued",
            gobj_yuno_role_plus_name(), path
        ),
        0,
        json_pack("{s:b, s:s, s:s}",
            "command_authz", command_authz,
            "file", path,
            "backup", backup_path
        ),
        kw  // owned
    );
}

/***************************************************************************
 *  Install a yuneta-agent package from an https url: the way a package
 *  node changes its agent (on such a node what runs is what the package
 *  installed). It runs as root in a transient systemd unit
 *  (`yuneta-install-package-<time>`), out of this agent's cgroup: the
 *  postinst restarts the main agent and then this one, and the install
 *  goes on. So this answers at once, and install-package-status says how
 *  it went.
 *
 *  agent22 writes only data: the url and the sha256, in PACKAGE_DIR. The
 *  root part is PACKAGE_PROGRAM, root's, in the package (`sudo -n
 *  PACKAGE_PROGRAM start`): it checks the data again, refuses a link,
 *  copies the data to PACKAGE_STATE_DIR (root's) and starts the unit, which
 *  downloads there, checks the sha256 and that the package is yuneta-agent,
 *  and installs it. The host of the url must be one of
 *  install_package_hosts, when that list has any: a second barrier for the
 *  day that whoever gives the url and the sha256 is not who it was.
 *  Nothing of the operator's goes through a command line
 *  (systemd expands '%' and '$' there). Refused on a node that builds from
 *  source (the preinst refuses it too), on a package with no
 *  PACKAGE_PROGRAM (7.31.29 or before), and by the program while another
 *  install runs, or when the node lacks curl or the installer.
 ***************************************************************************/
PRIVATE json_t *cmd_install_package(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *permission = "install-package";
    if(!gobj_user_has_authz(gobj, permission, kw_incref(kw), src)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: No permission to '%s' in service '%s'",
                gobj_yuno_role_plus_name(), permission, gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }

    if(node_builds_from_source()) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf(
                "%s: this node builds from source (%s): it does not take a package, "
                "its agent is upgraded with upgrade-agent",
                gobj_yuno_role_plus_name(), YUNETAS_SOURCE_DIR
            ),
            0,
            0,
            kw  // owned
        );
    }

    /*----------------------------------------*
     *  The url and the sha256
     *----------------------------------------*/
    const char *url = kw_get_str(gobj, kw, "url", "", 0);
    const char *sha256 = kw_get_str(gobj, kw, "sha256", "", 0);
    char name[NAME_MAX];
    if(!package_file_name(url, name, sizeof(name))) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf(
                "%s: url must be https://, with no blank, quote, backslash, []{} nor control or "
                "non-ASCII character, its last part the name of a .deb or a .rpm "
                "([A-Za-z0-9._+~-]): '%s'",
                gobj_yuno_role_plus_name(), url
            ),
            0,
            0,
            kw  // owned
        );
    }

    char host[NAME_MAX];
    if(!package_host_allowed(gobj, url, host, sizeof(host))) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_OPERATIONAL,
            "msg",          "%s", "install-package refused: its host is not in install_package_hosts",
            "host",         "%s", host,
            NULL
        );
        return refuse_command(gobj, "host-not-allowed",
            json_sprintf(
                "%s: this node takes no package from the host '%s': it is not in "
                "install_package_hosts of agent22",
                gobj_yuno_role_plus_name(), host
            ),
            kw  // owned
        );
    }

    char sha_lower[65];
    BOOL sha_ok = (strlen(sha256) == 64)? TRUE : FALSE;
    for(int i = 0; sha_ok && i < 64; i++) {
        char c = sha256[i];
        if(c >= 'A' && c <= 'F') {
            c = (char)(c - 'A' + 'a');
        }
        if(!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
            sha_ok = FALSE;
        }
        sha_lower[i] = c;
    }
    sha_lower[64] = 0;
    if(!sha_ok) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: sha256 must be 64 hex digits", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    /*----------------------------------------*
     *  The root part comes in the package
     *----------------------------------------*/
    if(access(PACKAGE_PROGRAM, X_OK) != 0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "install-package refused: the package of this node has no " PACKAGE_PROGRAM,
            "errno",        "%d", errno,
            "strerror",     "%s", strerror(errno),
            NULL
        );
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf(
                "%s: the package of this node has no %s: nothing done. "
                "Upgrade the package by hand once (install.sh, or apt-get/dnf install as root)",
                gobj_yuno_role_plus_name(), PACKAGE_PROGRAM
            ),
            0,
            0,
            kw  // owned
        );
    }

    /*----------------------------------------*
     *  The data the program reads
     *----------------------------------------*/
    if(write_package_install_data(gobj, "url", url, sha_lower) < 0) {
        // Error already logged
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: cannot write the data of the install in '%s'",
                gobj_yuno_role_plus_name(), PACKAGE_DIR),
            0,
            0,
            kw  // owned
        );
    }

    /*----------------------------------------*
     *  Start it: "started <unit> <file>"
     *----------------------------------------*/
    char unit[NAME_MAX];
    json_t *output = start_package_install(unit, sizeof(unit));
    if(empty_string(unit)) {
        size_t n = json_array_size(output);
        const char *last = n > 0? json_string_value(json_array_get(output, n - 1)) : NULL;
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "install-package not started: package not installed",
            "output",       "%s", last? last : "",
            NULL
        );
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: install-package not started: %s",
                gobj_yuno_role_plus_name(), last? last : "the program said nothing"),
            0,
            output, // owned
            kw  // owned
        );
    }
    JSON_DECREF(output)

    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_OPERATIONAL,
        "msg",          "%s", "yuneta-agent package install started",
        "unit",         "%s", unit,
        "url",          "%s", url,
        "sha256",       "%s", sha_lower,
        NULL
    );

    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf(
            "%s: installing %s in the unit %s. Its postinst restarts the main agent "
            "and then this one: ask install-package-status when this agent is back",
            gobj_yuno_role_plus_name(), name, unit
        ),
        0,
        json_pack("{s:s, s:s, s:s}", "unit", unit, "name", name, "sha256", sha_lower),
        kw  // owned
    );
}

/***************************************************************************
 *  How the last install-package went: what the program wrote in `result`
 *  ("done <rc>", "download-failed <rc>", "sha256-mismatch",
 *  "not-yuneta-agent <file>", "refused <why>", "" while it runs or when
 *  none ran), its units, the end of its journal (they read it from the
 *  journal: this agent was restarted by the install it started), and the
 *  version of yuneta-agent installed. The result of an install started by
 *  an agent22 of 7.31.29 or before is in PACKAGE_DIR: it is read when
 *  PACKAGE_STATE_DIR has none.
 ***************************************************************************/
PRIVATE json_t *cmd_install_package_status(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *permission = "install-package";
    if(!gobj_user_has_authz(gobj, permission, kw_incref(kw), src)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: No permission to '%s' in service '%s'",
                gobj_yuno_role_plus_name(), permission, gobj_name(gobj)),
            0,
            0,
            kw  // owned
        );
    }

    int lines = (int)kw_get_int(gobj, kw, "lines", 40, 0);
    if(lines <= 0 || lines > 1000) {
        lines = 40;
    }

    char result[256] = "";
    if(read_small_file(gobj, PACKAGE_STATE_DIR, "result", result, sizeof(result)) < 0) {
        read_small_file(gobj, PACKAGE_DIR, "result", result, sizeof(result));
    }

    char journal_cmd[256];
    if(access(PACKAGE_PROGRAM, X_OK) == 0) {
        snprintf(journal_cmd, sizeof(journal_cmd),
            "/usr/bin/sudo -n " PACKAGE_PROGRAM " journal %d 2>&1",
            lines
        );
    } else {
        snprintf(journal_cmd, sizeof(journal_cmd),
            "sudo -n journalctl -u '" PACKAGE_UNIT_PREFIX "*' -n %d --no-pager -o short-iso 2>&1",
            lines
        );
    }

    json_int_t timeout_ms = gobj_read_integer_attr(gobj, "timeout_shell_command");
    json_t *installed = command_output_lines(
        "dpkg-query -W -f='${Version}\\n' yuneta-agent 2>/dev/null || rpm -q yuneta-agent 2>/dev/null",
        timeout_ms
    );

    json_t *jn_data = json_pack("{s:s, s:o, s:o, s:o}",
        "result", result,
        "installed", json_string(json_string_value(json_array_get(installed, 0))?
            json_string_value(json_array_get(installed, 0)) : ""),
        "units", command_output_lines(
            "systemctl list-units '" PACKAGE_UNIT_PREFIX "*' --all --no-legend --plain 2>/dev/null",
            timeout_ms
        ),
        "journal", command_output_lines(journal_cmd, timeout_ms)
    );
    JSON_DECREF(installed)

    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: install-package: %s",
            gobj_yuno_role_plus_name(), empty_string(result)? "no result (running, or none ran)" : result),
        0,
        jn_data, // owned
        kw  // owned
    );
}

/***************************************************************************
 *  The packages of the store of this node, newest first: each with its
 *  size, its mtime, its sha256 (of its <name>.sha256), its version (as
 *  dpkg-deb or rpm reads it) and whether that is the version of
 *  yuneta-agent installed. Regular files named yuneta-agent-<...>.deb or
 *  .rpm, with a .sha256 that names them; the other files are not listed
 *  (the comment counts them). An upload in progress is said in the comment.
 ***************************************************************************/
PRIVATE json_t *cmd_list_stored_packages(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *permission = "upload-packages";
    if(!gobj_user_has_authz(gobj, permission, kw_incref(kw), src)) {
        return refuse_command(gobj, "no-permission",
            json_sprintf("%s: No permission to '%s' in service '%s'",
                gobj_yuno_role_plus_name(), permission, gobj_name(gobj)),
            kw  // owned
        );
    }

    json_t *jn_packages = json_array();
    json_t *jn_times = json_array();
    int others = 0;
    DIR *d = opendir(STORE_DIR);
    if(!d) {
        if(errno != ENOENT) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "opendir() FAILED",
                "path",         "%s", STORE_DIR,
                "errno",        "%d", errno,
                "strerror",     "%s", strerror(errno),
                NULL
            );
        }
    } else {
        char installed_deb[NAME_MAX] = "";
        char installed_rpm[NAME_MAX] = "";
        BOOL deb_read = FALSE;
        BOOL rpm_read = FALSE;
        struct dirent *de;
        while((de = readdir(d))) {
            const char *name = de->d_name;
            const char *format = stored_package_format(name);
            if(!format) {
                continue;   // not a package: a .sha256, an upload in progress
            }
            char path[PATH_MAX];
            struct stat st;
            char sha256[SHA256_HEX_LEN + 1];
            if(!build_path(path, sizeof(path), STORE_DIR, name, NULL) ||
                    lstat(path, &st) < 0 || !S_ISREG(st.st_mode) ||
                    read_sha256_file(gobj, STORE_DIR, name, sha256) < 0) {
                others++;
                continue;
            }
            char version[NAME_MAX];
            package_file_version(gobj, format, path, version, sizeof(version));
            const char *installed;
            if(strcmp(format, "deb") == 0) {
                if(!deb_read) {
                    installed_package_version("deb", installed_deb, sizeof(installed_deb));
                    deb_read = TRUE;
                }
                installed = installed_deb;
            } else {
                if(!rpm_read) {
                    installed_package_version("rpm", installed_rpm, sizeof(installed_rpm));
                    rpm_read = TRUE;
                }
                installed = installed_rpm;
            }
            json_t *jn_package = json_pack("{s:s, s:I, s:I, s:s, s:s, s:b}",
                "file", name,
                "size", (json_int_t)st.st_size,
                "mtime", (json_int_t)st.st_mtime,
                "sha256", sha256,
                "version", version,
                "installed", (!empty_string(version) && strcmp(version, installed) == 0)? 1 : 0
            );
            insert_newest_first(jn_packages, jn_times, jn_package, &st);
        }
        closedir(d);
    }
    JSON_DECREF(jn_times)

    json_t *jn_comment;
    if(priv->upload_active) {
        jn_comment = json_sprintf(
            "%s: %d package(s) in the store%s; uploading %s, %" JSON_INTEGER_FORMAT
            " of %" JSON_INTEGER_FORMAT " bytes",
            gobj_yuno_role_plus_name(),
            (int)json_array_size(jn_packages),
            others? ", other yuneta-agent files not listed (a link, or no .sha256 that names them)" : "",
            priv->upload_file,
            priv->upload_received,
            priv->upload_size
        );
    } else {
        jn_comment = json_sprintf("%s: %d package(s) in the store%s",
            gobj_yuno_role_plus_name(),
            (int)json_array_size(jn_packages),
            others? ", other yuneta-agent files not listed (a link, or no .sha256 that names them)" : ""
        );
    }
    return msg_iev_build_response(
        gobj,
        0,
        jn_comment,
        0,
        jn_packages, // owned
        kw  // owned
    );
}

/***************************************************************************
 *  A chunk of a package uploaded into the store. Offset 0 starts the
 *  upload: the file, its size and its sha256 are kept in memory, the
 *  bytes go to STORE_UPLOAD_FILE, and the sha256 is computed as they come.
 *  Each chunk must go where the last one ended, with the same file, size
 *  and sha256: a chunk elsewhere is refused bad-offset, with the offset
 *  expected, so an uploader that lost an answer goes on from there. With
 *  the last byte the sha256 is checked, the upload takes its name, its
 *  <name>.sha256 is written beside it, and the store keeps it and the
 *  package of the version installed (prune_package_store()). At offset 0,
 *  a package already stored with that size and sha256 is not uploaded
 *  again: the answer says already_stored. A restart of agent22 loses the
 *  upload (no-upload): start again at offset 0. Refusals carry their
 *  reason in `data.reason`.
 ***************************************************************************/
PRIVATE json_t *cmd_upload_package(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *permission = "upload-packages";
    if(!gobj_user_has_authz(gobj, permission, kw_incref(kw), src)) {
        return refuse_command(gobj, "no-permission",
            json_sprintf("%s: No permission to '%s' in service '%s'",
                gobj_yuno_role_plus_name(), permission, gobj_name(gobj)),
            kw  // owned
        );
    }

    /*----------------------------------------*
     *  The parameters
     *----------------------------------------*/
    const char *file = kw_get_str(gobj, kw, "file", "", 0);
    json_int_t size = kw_get_int(gobj, kw, "size", 0, 0);
    const char *sha256_text = kw_get_str(gobj, kw, "sha256", "", 0);
    json_int_t offset = kw_get_int(gobj, kw, "offset", 0, 0);
    const char *content64 = kw_get_str(gobj, kw, "content64", "", 0);

    if(!stored_package_format(file)) {
        return refuse_command(gobj, "bad-file",
            json_sprintf(
                "%s: file must be the name of a package, yuneta-agent-<...>.deb or .rpm, "
                "of [A-Za-z0-9._+~-], no path: '%s'",
                gobj_yuno_role_plus_name(), file
            ),
            kw  // owned
        );
    }
    if(size <= 0 || size > STORE_PACKAGE_MAX_SIZE) {
        return refuse_command(gobj, "bad-size",
            json_sprintf("%s: size must be 1 to %d bytes", gobj_yuno_role_plus_name(),
                STORE_PACKAGE_MAX_SIZE),
            kw  // owned
        );
    }
    char sha256[SHA256_HEX_LEN + 1];
    if(!sha256_from_text(sha256_text, sha256)) {
        return refuse_command(gobj, "bad-sha256",
            json_sprintf("%s: sha256 must be 64 hex digits", gobj_yuno_role_plus_name()),
            kw  // owned
        );
    }
    size_t len64 = strlen(content64);
    if(len64 == 0 || len64 > ((size_t)UPLOAD_PACKAGE_MAX_CHUNK + 2) / 3 * 4) {
        return refuse_command(gobj, "bad-chunk",
            json_sprintf("%s: content64 must hold 1 to %d bytes", gobj_yuno_role_plus_name(),
                UPLOAD_PACKAGE_MAX_CHUNK),
            kw  // owned
        );
    }

    char upload_path[PATH_MAX];
    char final_path[PATH_MAX];
    if(!build_path(upload_path, sizeof(upload_path), STORE_DIR, STORE_UPLOAD_FILE, NULL) ||
            !build_path(final_path, sizeof(final_path), STORE_DIR, file, NULL)) {
        return refuse_command(gobj, "bad-file",
            json_sprintf("%s: the path of '%s' in the store is too long",
                gobj_yuno_role_plus_name(), file),
            kw  // owned
        );  // Error already logged
    }

    /*----------------------------------------*
     *  Offset 0 starts the upload
     *----------------------------------------*/
    if(offset == 0) {
        struct stat st;
        char stored_sha256[SHA256_HEX_LEN + 1];
        if(lstat(final_path, &st) == 0 && S_ISREG(st.st_mode) &&
                (json_int_t)st.st_size == size &&
                read_sha256_file(gobj, STORE_DIR, file, stored_sha256) == 0 &&
                strcmp(stored_sha256, sha256) == 0) {
            if(priv->upload_active && strcmp(priv->upload_file, file) == 0) {
                forget_upload(gobj, TRUE);
            }
            json_t *jn_removed = json_array();
            prune_package_store(gobj, file, jn_removed);
            return msg_iev_build_response(
                gobj,
                0,
                json_sprintf("%s: %s is already in the store with that sha256: nothing to upload",
                    gobj_yuno_role_plus_name(), file),
                0,
                json_pack("{s:s, s:I, s:I, s:b, s:b, s:s, s:o}",
                    "file", file,
                    "size", size,
                    "received", size,
                    "complete", 1,
                    "already_stored", 1,
                    "sha256", sha256,
                    "removed", jn_removed
                ),
                kw  // owned
            );
        }

        if(!is_directory(STORE_DIR) && mkrdir(STORE_DIR, yuneta_xpermission()) < 0) {
            return refuse_command(gobj, "write-failed",
                json_sprintf("%s: cannot create '%s'", gobj_yuno_role_plus_name(), STORE_DIR),
                kw  // owned
            );  // Error already logged
        }
        struct statvfs vfs;
        if(statvfs(STORE_DIR, &vfs) < 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "statvfs() FAILED",
                "path",         "%s", STORE_DIR,
                "errno",        "%d", errno,
                "strerror",     "%s", strerror(errno),
                NULL
            );
            return refuse_command(gobj, "write-failed",
                json_sprintf("%s: cannot tell the free space of '%s'",
                    gobj_yuno_role_plus_name(), STORE_DIR),
                kw  // owned
            );
        }
        unsigned long long free_bytes = (unsigned long long)vfs.f_bavail * vfs.f_frsize;
        if(free_bytes < (unsigned long long)size + STORE_FREE_MARGIN) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_OPERATIONAL,
                "msg",          "%s", "upload-package refused: no space in the store",
                "file",         "%s", file,
                "size",         "%" JSON_INTEGER_FORMAT, size,
                "free",         "%llu", free_bytes,
                NULL
            );
            return refuse_command(gobj, "no-space",
                json_sprintf(
                    "%s: '%s' has %llu bytes free: %" JSON_INTEGER_FORMAT
                    " are needed, and %d more left free",
                    gobj_yuno_role_plus_name(), STORE_DIR, free_bytes, size, STORE_FREE_MARGIN
                ),
                kw  // owned
            );
        }
        if(priv->upload_active) {
            gobj_log_info(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_OPERATIONAL,
                "msg",          "%s", "package upload replaced by a new one",
                "file",         "%s", priv->upload_file,
                "received",     "%" JSON_INTEGER_FORMAT, priv->upload_received,
                "new_file",     "%s", file,
                NULL
            );
        }
        forget_upload(gobj, FALSE);
        priv->upload_active = TRUE;
        snprintf(priv->upload_file, sizeof(priv->upload_file), "%s", file);
        priv->upload_size = size;
        memcpy(priv->upload_sha256, sha256, sizeof(priv->upload_sha256));
        priv->upload_received = 0;
        sha256_init(&priv->upload_ctx);
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_OPERATIONAL,
            "msg",          "%s", "package upload started",
            "file",         "%s", file,
            "size",         "%" JSON_INTEGER_FORMAT, size,
            "sha256",       "%s", sha256,
            NULL
        );

    } else if(!priv->upload_active) {
        return refuse_command(gobj, "no-upload",
            json_sprintf(
                "%s: no upload in progress (it ended, or agent22 restarted): "
                "start again at offset 0",
                gobj_yuno_role_plus_name()
            ),
            kw  // owned
        );

    } else if(strcmp(priv->upload_file, file) != 0 || priv->upload_size != size ||
            strcmp(priv->upload_sha256, sha256) != 0) {
        return refuse_command(gobj, "other-upload",
            json_sprintf(
                "%s: the upload in progress is another one (%s): start this one at offset 0",
                gobj_yuno_role_plus_name(), priv->upload_file
            ),
            kw  // owned
        );
    }

    if(offset != priv->upload_received) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: the chunk of %s must go at offset %" JSON_INTEGER_FORMAT,
                gobj_yuno_role_plus_name(), file, priv->upload_received),
            0,
            json_pack("{s:s, s:I}",
                "reason", "bad-offset",
                "expected_offset", priv->upload_received
            ),
            kw  // owned
        );
    }

    /*----------------------------------------*
     *  The chunk
     *----------------------------------------*/
    gbuffer_t *gbuf = gbuffer_base64_to_binary_from_peer(gobj, content64, len64);
    if(!gbuf) {
        return refuse_command(gobj, "bad-chunk",
            json_sprintf("%s: content64 is not base64", gobj_yuno_role_plus_name()),
            kw  // owned
        );  // Warning already logged
    }
    size_t n = gbuffer_leftbytes(gbuf);
    if(n == 0 || (json_int_t)n > size - priv->upload_received) {
        GBUFFER_DECREF(gbuf)
        return refuse_command(gobj, "bad-chunk",
            json_sprintf(
                "%s: the chunk has %lu bytes, and %" JSON_INTEGER_FORMAT " are left to upload",
                gobj_yuno_role_plus_name(), (unsigned long)n, size - priv->upload_received
            ),
            kw  // owned
        );
    }
    const char *bytes = gbuffer_cur_rd_pointer(gbuf);

    int flags = O_WRONLY|O_NOFOLLOW|O_CLOEXEC;
    if(offset == 0) {
        flags |= O_CREAT|O_TRUNC;
    }
    int fd = open(upload_path, flags, 0644);
    struct stat st;
    BOOL written = FALSE;
    if(fd >= 0 && fstat(fd, &st) == 0 && st.st_size == (off_t)offset) {
        size_t done = 0;
        while(done < n) {
            ssize_t w = pwrite(fd, bytes + done, n - done, (off_t)offset + (off_t)done);
            if(w < 0 && errno == EINTR) {
                continue;
            }
            if(w <= 0) {
                break;
            }
            done += (size_t)w;
        }
        written = (done == n)? TRUE : FALSE;
    }
    if(!written) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "package upload FAILED: cannot write the chunk, upload dropped",
            "path",         "%s", upload_path,
            "file",         "%s", file,
            "offset",       "%" JSON_INTEGER_FORMAT, offset,
            "errno",        "%d", errno,
            "strerror",     "%s", strerror(errno),
            NULL
        );
        if(fd >= 0) {
            close(fd);
        }
        GBUFFER_DECREF(gbuf)
        forget_upload(gobj, TRUE);
        return refuse_command(gobj, "write-failed",
            json_sprintf("%s: cannot write the chunk of %s in '%s': the upload is dropped, "
                "start again at offset 0",
                gobj_yuno_role_plus_name(), file, upload_path),
            kw  // owned
        );
    }
    close(fd);
    sha256_update(&priv->upload_ctx, bytes, n);
    priv->upload_received += (json_int_t)n;
    GBUFFER_DECREF(gbuf)

    if(priv->upload_received < size) {
        return msg_iev_build_response(
            gobj,
            0,
            json_sprintf("%s: %s, %" JSON_INTEGER_FORMAT " of %" JSON_INTEGER_FORMAT " bytes",
                gobj_yuno_role_plus_name(), file, priv->upload_received, size),
            0,
            json_pack("{s:s, s:I, s:I, s:b}",
                "file", file,
                "size", size,
                "received", priv->upload_received,
                "complete", 0
            ),
            kw  // owned
        );
    }

    /*----------------------------------------*
     *  The last chunk: the sha256, the name
     *----------------------------------------*/
    char got_sha256[SHA256_HEX_LEN + 1];
    if(sha256_final_hex(&priv->upload_ctx, got_sha256, sizeof(got_sha256)) < 0 ||
            strcmp(got_sha256, sha256) != 0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_OPERATIONAL,
            "msg",          "%s", "package upload dropped: its bytes have another sha256",
            "file",         "%s", file,
            "sha256",       "%s", sha256,
            NULL
        );
        forget_upload(gobj, TRUE);
        return refuse_command(gobj, "sha256-mismatch",
            json_sprintf("%s: the bytes of %s have another sha256: not stored, "
                "start again at offset 0",
                gobj_yuno_role_plus_name(), file),
            kw  // owned
        );
    }

    char sha_name[NAME_MAX];
    snprintf(sha_name, sizeof(sha_name), "%s.sha256", file);   // fits: stored_package_format()
    char sha_line[SHA256_HEX_LEN + 2 + NAME_MAX + 2];
    snprintf(sha_line, sizeof(sha_line), "%s  %s\n", sha256, file);
    if(rename(upload_path, final_path) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "package upload FAILED: rename() of the upload",
            "path",         "%s", final_path,
            "errno",        "%d", errno,
            "strerror",     "%s", strerror(errno),
            NULL
        );
        forget_upload(gobj, TRUE);
        return refuse_command(gobj, "write-failed",
            json_sprintf("%s: cannot give %s its name in the store", gobj_yuno_role_plus_name(), file),
            kw  // owned
        );
    }
    if(write_small_file(gobj, STORE_DIR, sha_name, sha_line, 0644) < 0) {
        unlink(final_path);  // a package with no .sha256 is not listed, nor installed
        forget_upload(gobj, FALSE);
        return refuse_command(gobj, "write-failed",
            json_sprintf("%s: cannot write the .sha256 of %s", gobj_yuno_role_plus_name(), file),
            kw  // owned
        );  // Error already logged
    }
    forget_upload(gobj, FALSE);

    json_t *jn_removed = json_array();
    prune_package_store(gobj, file, jn_removed);

    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_OPERATIONAL,
        "msg",          "%s", "package stored",
        "file",         "%s", file,
        "size",         "%" JSON_INTEGER_FORMAT, size,
        "sha256",       "%s", sha256,
        "removed",      "%d", (int)json_array_size(jn_removed),
        NULL
    );

    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: %s stored, %" JSON_INTEGER_FORMAT " bytes, sha256 checked",
            gobj_yuno_role_plus_name(), file, size),
        0,
        json_pack("{s:s, s:I, s:I, s:b, s:b, s:s, s:o}",
            "file", file,
            "size", size,
            "received", size,
            "complete", 1,
            "already_stored", 0,
            "sha256", sha256,
            "removed", jn_removed
        ),
        kw  // owned
    );
}

/***************************************************************************
 *  Install a package of the store: the way install-package installs a
 *  download, with the name of the package in the store instead of a url.
 *  agent22 writes only data, `file` and `sha256`, in PACKAGE_DIR; the root
 *  program copies the package from the store as the user of the agents,
 *  checks the sha256 given and that it is yuneta-agent, and installs it in
 *  a transient unit. The package must be listed by list-stored-packages,
 *  with that sha256 in its .sha256. Refused on a node that builds from
 *  source (the preinst refuses it too), as install-package is.
 ***************************************************************************/
PRIVATE json_t *cmd_install_stored_package(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *permission = "install-package";
    if(!gobj_user_has_authz(gobj, permission, kw_incref(kw), src)) {
        return refuse_command(gobj, "no-permission",
            json_sprintf("%s: No permission to '%s' in service '%s'",
                gobj_yuno_role_plus_name(), permission, gobj_name(gobj)),
            kw  // owned
        );
    }

    if(node_builds_from_source()) {
        return refuse_command(gobj, "source-node",
            json_sprintf(
                "%s: this node builds from source (%s): it does not take a package, "
                "its agent is upgraded with upgrade-agent",
                gobj_yuno_role_plus_name(), YUNETAS_SOURCE_DIR
            ),
            kw  // owned
        );
    }

    const char *file = kw_get_str(gobj, kw, "file", "", 0);
    const char *sha256_text = kw_get_str(gobj, kw, "sha256", "", 0);
    if(!stored_package_format(file)) {
        return refuse_command(gobj, "bad-file",
            json_sprintf(
                "%s: file must be the name of a package of the store, yuneta-agent-<...>.deb "
                "or .rpm, no path: '%s'",
                gobj_yuno_role_plus_name(), file
            ),
            kw  // owned
        );
    }
    char sha256[SHA256_HEX_LEN + 1];
    if(!sha256_from_text(sha256_text, sha256)) {
        return refuse_command(gobj, "bad-sha256",
            json_sprintf("%s: sha256 must be 64 hex digits", gobj_yuno_role_plus_name()),
            kw  // owned
        );
    }

    char path[PATH_MAX];
    struct stat st;
    char stored_sha256[SHA256_HEX_LEN + 1];
    if(!build_path(path, sizeof(path), STORE_DIR, file, NULL) ||
            lstat(path, &st) < 0 || !S_ISREG(st.st_mode) ||
            read_sha256_file(gobj, STORE_DIR, file, stored_sha256) < 0) {
        return refuse_command(gobj, "not-stored",
            json_sprintf("%s: %s is not a package of the store: see list-stored-packages",
                gobj_yuno_role_plus_name(), file),
            kw  // owned
        );
    }
    if(strcmp(stored_sha256, sha256) != 0) {
        return refuse_command(gobj, "sha256-mismatch",
            json_sprintf("%s: the store has %s with the sha256 %s, not the one given",
                gobj_yuno_role_plus_name(), file, stored_sha256),
            kw  // owned
        );
    }

    if(access(PACKAGE_PROGRAM, X_OK) != 0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "install-stored-package refused: the package of this node has no " PACKAGE_PROGRAM,
            "errno",        "%d", errno,
            "strerror",     "%s", strerror(errno),
            NULL
        );
        return refuse_command(gobj, "no-program",
            json_sprintf(
                "%s: the package of this node has no %s: nothing done. "
                "Upgrade the package by hand once (install.sh, or apt-get/dnf install as root)",
                gobj_yuno_role_plus_name(), PACKAGE_PROGRAM
            ),
            kw  // owned
        );
    }

    if(write_package_install_data(gobj, "file", file, sha256) < 0) {
        return refuse_command(gobj, "write-failed",
            json_sprintf("%s: cannot write the data of the install in '%s'",
                gobj_yuno_role_plus_name(), PACKAGE_DIR),
            kw  // owned
        );  // Error already logged
    }

    char unit[NAME_MAX];
    json_t *output = start_package_install(unit, sizeof(unit));
    if(empty_string(unit)) {
        size_t n = json_array_size(output);
        const char *last = n > 0? json_string_value(json_array_get(output, n - 1)) : NULL;
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "install-stored-package not started: package not installed",
            "output",       "%s", last? last : "",
            NULL
        );
        json_t *jn_comment = json_sprintf("%s: install-stored-package not started: %s",
            gobj_yuno_role_plus_name(), last? last : "the program said nothing");
        json_t *jn_data = json_pack("{s:s, s:o}", "reason", "not-started", "output", output);
        return msg_iev_build_response(
            gobj,
            -1,
            jn_comment,
            0,
            jn_data, // owned
            kw  // owned
        );
    }
    JSON_DECREF(output)

    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_OPERATIONAL,
        "msg",          "%s", "yuneta-agent package install started, from the store",
        "unit",         "%s", unit,
        "file",         "%s", file,
        "sha256",       "%s", sha256,
        NULL
    );

    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf(
            "%s: installing %s of the store in the unit %s. Its postinst restarts the main "
            "agent and then this one: ask install-package-status when this agent is back",
            gobj_yuno_role_plus_name(), file, unit
        ),
        0,
        json_pack("{s:s, s:s, s:s}", "unit", unit, "file", file, "sha256", sha256),
        kw  // owned
    );
}

/***************************************************************************
 *  The packages that `yunetas package` made on this node, so that a deploy
 *  center can take them through the control center (read-built-package):
 *  in packages/<deb|rpm>/dist of the sources, named after the target of
 *  this node, regular files (not links), each with its <name>.sha256
 *  beside it, the line of sha256sum that names it. Newest first. The other
 *  yuneta-agent files there (one that the builder made by hand, one of
 *  another target, one with no .sha256) are not listed: the comment counts
 *  them. Only on a node that builds from source.
 ***************************************************************************/
PRIVATE json_t *cmd_list_built_packages(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *permission = "read-built-packages";
    if(!gobj_user_has_authz(gobj, permission, kw_incref(kw), src)) {
        return refuse_command(gobj, "no-permission",
            json_sprintf("%s: No permission to '%s' in service '%s'",
                gobj_yuno_role_plus_name(), permission, gobj_name(gobj)),
            kw  // owned
        );
    }

    if(gobj_read_bool_attr(gobj, "development_machine")) {
        return refuse_development_machine(gobj, kw);
    }

    if(!node_builds_from_source()) {
        return refuse_command(gobj, "package-node",
            json_sprintf(
                "%s: this node runs from a package (no sources in %s): it makes no packages",
                gobj_yuno_role_plus_name(), YUNETAS_SOURCE_DIR
            ),
            kw  // owned
        );
    }

    char target[NAME_MAX];
    if(built_packages_target(target, sizeof(target)) < 0) {
        return refuse_command(gobj, "no-target",
            json_sprintf(
                "%s: the os-release of this node gives no ID and VERSION_ID: "
                "no target to name a package after",
                gobj_yuno_role_plus_name()
            ),
            kw  // owned
        );
    }

    json_t *jn_packages = json_array();
    json_t *jn_times = json_array();
    int others = 0;
    const char *formats[] = {"deb", "rpm", NULL};
    for(int i = 0; formats[i]; i++) {
        char dir[PATH_MAX];
        if(!build_path(dir, sizeof(dir), YUNETAS_SOURCE_DIR, "packages", formats[i], "dist", NULL)) {
            continue;   // Error already logged
        }
        DIR *d = opendir(dir);
        if(!d) {
            if(errno != ENOENT) {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_SYSTEM,
                    "msg",          "%s", "opendir() FAILED",
                    "path",         "%s", dir,
                    "errno",        "%d", errno,
                    "strerror",     "%s", strerror(errno),
                    NULL
                );
            }
            continue;   // no dist/: no package made here
        }
        struct dirent *de;
        while((de = readdir(d))) {
            const char *name = de->d_name;
            size_t len = strlen(name);
            if(strncmp(name, BUILT_PACKAGE_PREFIX, strlen(BUILT_PACKAGE_PREFIX)) != 0 ||
                    len < 4 || name[len-4] != '.' || strcmp(name + len - 3, formats[i]) != 0) {
                continue;   // not a package (a .sha256 among them)
            }
            char path[PATH_MAX];
            char sha256[65];
            struct stat st;
            const char *why = "";
            if(built_package_check(gobj, name, target, path, sizeof(path), sha256, &st, &why) < 0) {
                others++;
                continue;
            }
            json_t *jn_package = json_pack("{s:s, s:I, s:I, s:s}",
                "file", name,
                "size", (json_int_t)st.st_size,
                "mtime", (json_int_t)st.st_mtime,
                "sha256", sha256
            );
            insert_newest_first(jn_packages, jn_times, jn_package, &st);
        }
        closedir(d);
    }
    JSON_DECREF(jn_times)

    size_t n = json_array_size(jn_packages);
    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: %d package(s) of %s made by `yunetas package`%s",
            gobj_yuno_role_plus_name(),
            (int)n,
            target,
            others? ", other yuneta-agent files not listed (not named by `yunetas package` "
                "for this target, a link, or no .sha256 that names them)" : ""
        ),
        0,
        jn_packages, // owned
        kw  // owned
    );
}

/***************************************************************************
 *  A chunk of a package that list-built-packages gives: `length` bytes
 *  (BUILT_PACKAGE_MAX_READ at most) from `offset`, in base64, with the
 *  size, the mtime and the sha256 (of its .sha256) of the file. The
 *  reader asks chunk by chunk, one request at a time: the control center
 *  drops a client that has 32 MB of answers waiting. A size or an mtime
 *  that changes between two chunks is a file made again: start over. The
 *  sha256 of the whole file says the rest.
 *  One request at a time is held here too: while the link the request
 *  came by holds BUILT_PACKAGE_MAX_READ bytes or more to send (the
 *  cur_tx_bytes of its transport: an answer not taken yet), a read is
 *  refused `busy` before anything is read, with one WARNING a window
 *  (say_read_busy()). Up to 7.32.13 every read was answered: the control
 *  center relays each request at once, so a reader that asked faster than
 *  the link took the answers (the WAN of a board) made agent22 hold some
 *  12 MB per answer, with no bound.
 ***************************************************************************/
PRIVATE json_t *cmd_read_built_package(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *permission = "read-built-packages";
    if(!gobj_user_has_authz(gobj, permission, kw_incref(kw), src)) {
        return refuse_command(gobj, "no-permission",
            json_sprintf("%s: No permission to '%s' in service '%s'",
                gobj_yuno_role_plus_name(), permission, gobj_name(gobj)),
            kw  // owned
        );
    }

    if(gobj_read_bool_attr(gobj, "development_machine")) {
        return refuse_development_machine(gobj, kw);
    }

    if(!node_builds_from_source()) {
        return refuse_command(gobj, "package-node",
            json_sprintf(
                "%s: this node runs from a package (no sources in %s): it makes no packages",
                gobj_yuno_role_plus_name(), YUNETAS_SOURCE_DIR
            ),
            kw  // owned
        );
    }

    char target[NAME_MAX];
    if(built_packages_target(target, sizeof(target)) < 0) {
        return refuse_command(gobj, "no-target",
            json_sprintf(
                "%s: the os-release of this node gives no ID and VERSION_ID: "
                "no target to name a package after",
                gobj_yuno_role_plus_name()
            ),
            kw  // owned
        );
    }

    const char *file = kw_get_str(gobj, kw, "file", "", 0);
    json_int_t offset = kw_get_int(gobj, kw, "offset", 0, 0);
    json_int_t length = kw_get_int(gobj, kw, "length", BUILT_PACKAGE_MAX_READ, 0);
    if(length <= 0 || length > BUILT_PACKAGE_MAX_READ || offset < 0) {
        return refuse_command(gobj, "bad-parameter",
            json_sprintf("%s: length must be 1 to %d, and offset 0 or more",
                gobj_yuno_role_plus_name(), BUILT_PACKAGE_MAX_READ),
            kw  // owned
        );
    }

    json_int_t tx_bytes = (src && gobj_has_bottom_attr(src, "cur_tx_bytes"))?
        gobj_read_integer_attr(src, "cur_tx_bytes") : 0;
    if(tx_bytes >= BUILT_PACKAGE_MAX_READ) {
        say_read_busy(gobj, cmd, tx_bytes);
        return refuse_command(gobj, "busy",
            json_sprintf(
                "%s: busy, the link still holds %ld bytes of an answer to send: "
                "ask for one chunk at a time, the next one after its answer",
                gobj_yuno_role_plus_name(), (long)tx_bytes
            ),
            kw  // owned
        );
    }

    char path[PATH_MAX];
    char sha256[65];
    struct stat st;
    const char *why = "";
    if(built_package_check(gobj, file, target, path, sizeof(path), sha256, &st, &why) < 0) {
        return refuse_command(gobj, "not-a-package",
            json_sprintf("%s: '%s' is no package that list-built-packages gives: %s",
                gobj_yuno_role_plus_name(), file, why),
            kw  // owned
        );
    }

    int fd = open(path, O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC);
    if(fd < 0 || fstat(fd, &st) < 0 || !S_ISREG(st.st_mode)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot open a built package as a regular file",
            "path",         "%s", path,
            "errno",        "%d", errno,
            "strerror",     "%s", strerror(errno),
            NULL
        );
        if(fd >= 0) {
            close(fd);
        }
        return refuse_command(gobj, "read-failed",
            json_sprintf("%s: cannot open '%s' as a regular file", gobj_yuno_role_plus_name(), path),
            kw  // owned
        );
    }
    if(offset > (json_int_t)st.st_size) {
        close(fd);
        return refuse_command(gobj, "bad-parameter",
            json_sprintf("%s: offset %ld is past the end of '%s' (%ld bytes)",
                gobj_yuno_role_plus_name(), (long)offset, file, (long)st.st_size),
            kw  // owned
        );
    }

    size_t n = (size_t)length;
    if((json_int_t)n > (json_int_t)st.st_size - offset) {
        n = (size_t)((json_int_t)st.st_size - offset);
    }
    json_t *jn_content64 = NULL;
    if(n == 0) {
        jn_content64 = json_string("");
    } else {
        gbuffer_t *gbuf = gbuffer_create(n, n);
        if(!gbuf) {
            close(fd);
            return refuse_command(gobj, "read-failed",  // Error already logged
                json_sprintf("%s: no memory for %lu bytes", gobj_yuno_role_plus_name(), (unsigned long)n),
                kw  // owned
            );
        }
        char *p = gbuffer_cur_wr_pointer(gbuf);
        size_t got = 0;
        while(got < n) {
            ssize_t r = pread(fd, p + got, n - got, (off_t)(offset + (json_int_t)got));
            if(r < 0 && errno == EINTR) {
                continue;
            }
            if(r <= 0) {
                break;
            }
            got += (size_t)r;
        }
        if(got != n) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "pread() FAILED or the file got shorter",
                "path",         "%s", path,
                "offset",       "%ld", (long)offset,
                "length",       "%lu", (unsigned long)n,
                "got",          "%lu", (unsigned long)got,
                "errno",        "%d", errno,
                "strerror",     "%s", strerror(errno),
                NULL
            );
            gbuffer_decref(gbuf);
            close(fd);
            return refuse_command(gobj, "read-failed",
                json_sprintf("%s: cannot read %lu bytes of '%s' from %ld",
                    gobj_yuno_role_plus_name(), (unsigned long)n, file, (long)offset),
                kw  // owned
            );
        }
        gbuffer_set_wr(gbuf, n);
        gbuffer_t *gbuf64 = gbuffer_encode_base64(gbuf);  // gbuf decref'd
        if(!gbuf64) {
            close(fd);
            return refuse_command(gobj, "read-failed",  // Error already logged
                json_sprintf("%s: cannot encode %lu bytes in base64",
                    gobj_yuno_role_plus_name(), (unsigned long)n),
                kw  // owned
            );
        }
        jn_content64 = json_stringn_nocheck(gbuffer_cur_rd_pointer(gbuf64), gbuffer_leftbytes(gbuf64));
        gbuffer_decref(gbuf64);
    }
    close(fd);

    BOOL eof = (offset + (json_int_t)n == (json_int_t)st.st_size)? TRUE : FALSE;
    json_t *jn_data = json_pack("{s:s, s:I, s:I, s:I, s:I, s:s, s:b, s:o}",
        "file", file,
        "offset", offset,
        "length", (json_int_t)n,
        "size", (json_int_t)st.st_size,
        "mtime", (json_int_t)st.st_mtime,
        "sha256", sha256,
        "eof", eof,
        "content64", jn_content64
    );
    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: %s, %lu bytes from %ld of %ld%s",
            gobj_yuno_role_plus_name(), file, (unsigned long)n, (long)offset,
            (long)st.st_size, eof? ", the end" : ""
        ),
        0,
        jn_data, // owned
        kw  // owned
    );
}


/***************************************************************************
 *  The entries of ONE directory of the node, for the file browser of the
 *  console: any directory that the user of the agents can read, its
 *  subdirectories not walked (the dir-* commands of the main agent walk
 *  the whole tree, and only under /yuneta). `path` is absolute; the
 *  directory listed is its realpath(), given back as `path`.
 *
 *  Each entry gives its name, type (directory, file, link, fifo, socket,
 *  char-device, block-device), size, mtime, mode (octal, "0644"), uid,
 *  gid, owner and group, and a link its target and target_type ("broken"
 *  when it points to nothing). An entry that cannot be stat'ed (it went,
 *  or the directory can be read but not searched) is type "unknown" with
 *  its error. A name that is not UTF-8 is given with its bytes over 0x7f as
 *  '?' and name_not_utf8: it cannot be addressed by that name.
 *
 *  LIST_DIRECTORY_MAX_ENTRIES entries at most, the first that readdir()
 *  gives, sorted: `total` counts them all and `truncated` says that there
 *  were more. The stat of each entry runs in this process, which has no
 *  threads: a directory on a filesystem that hangs (a dead network mount)
 *  holds the agent22 until it answers, as a dir-* holds the main agent.
 *
 *  An answer can be some MB (10000 entries with their links), so a listing
 *  has the busy rule of read-file-chunk (7.34.5): refused while the link
 *  holds FILE_CHUNK_MAX_READ bytes or more of answers not sent.
 ***************************************************************************/
PRIVATE json_t *cmd_list_directory(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *permission = "read-files";
    if(!gobj_user_has_authz(gobj, permission, kw_incref(kw), src)) {
        return refuse_command(gobj, "no-permission",
            json_sprintf("%s: No permission to '%s' in service '%s'",
                gobj_yuno_role_plus_name(), permission, gobj_name(gobj)),
            kw  // owned
        );
    }

    const char *path = kw_get_str(gobj, kw, "path", "", 0);
    if(path[0] != '/') {
        return refuse_command(gobj, "bad-parameter",
            json_sprintf("%s: path must be an absolute path, not '%s'",
                gobj_yuno_role_plus_name(), path),
            kw  // owned
        );
    }

    json_int_t tx_bytes = (src && gobj_has_bottom_attr(src, "cur_tx_bytes"))?
        gobj_read_integer_attr(src, "cur_tx_bytes") : 0;
    if(tx_bytes >= FILE_CHUNK_MAX_READ) {
        say_read_busy(gobj, cmd, tx_bytes);
        return refuse_command(gobj, "busy",
            json_sprintf(
                "%s: busy, the link still holds %ld bytes of an answer to send: "
                "ask again after that answer",
                gobj_yuno_role_plus_name(), (long)tx_bytes
            ),
            kw  // owned
        );
    }

    char real[PATH_MAX];
    if(!realpath(path, real)) {
        return refuse_path(gobj, path, errno, kw);
    }
    DIR *d = opendir(real);
    if(!d) {
        return refuse_path(gobj, real, errno, kw);
    }

    char **names = NULL;
    size_t capacity = 0;
    size_t count = 0;
    size_t total = 0;
    BOOL no_memory = FALSE;
    int read_errno = 0;
    while(TRUE) {
        errno = 0;
        struct dirent *de = readdir(d);
        if(!de) {
            read_errno = errno;
            break;
        }
        if(strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) {
            continue;
        }
        total++;
        if(count >= LIST_DIRECTORY_MAX_ENTRIES || no_memory) {
            continue;
        }
        if(count == capacity) {
            size_t new_capacity = capacity? capacity*2 : 256;
            char **p = gbmem_realloc(names, new_capacity * sizeof(char *));
            if(!p) {
                no_memory = TRUE;   // Error already logged
                continue;
            }
            names = p;
            capacity = new_capacity;
        }
        names[count] = gbmem_strdup(de->d_name);
        if(!names[count]) {
            no_memory = TRUE;       // Error already logged
            continue;
        }
        count++;
    }
    closedir(d);

    if(no_memory || read_errno) {
        for(size_t i = 0; i < count; i++) {
            gbmem_free(names[i]);
        }
        gbmem_free(names);
        if(read_errno) {
            return refuse_path(gobj, real, read_errno, kw);
        }
        return refuse_command(gobj, "failed",
            json_sprintf("%s: no memory to list '%s'", gobj_yuno_role_plus_name(), real),
            kw  // owned
        );
    }

    if(count > 1) {
        qsort(names, count, sizeof(char *), compare_names);
    }
    json_t *jn_entries = json_array();
    json_t *ids = json_object();    // the names of the uids and gids, looked up once
    for(size_t i = 0; i < count; i++) {
        json_array_append_new(jn_entries, directory_entry(real, names[i], ids));
        gbmem_free(names[i]);
    }
    gbmem_free(names);
    JSON_DECREF(ids)

    BOOL truncated = (total > count)? TRUE : FALSE;
    json_t *jn_data = json_pack("{s:o, s:o, s:I, s:b}",
        "path", fs_name_to_json(real, NULL),
        "entries", jn_entries,
        "total", (json_int_t)total,
        "truncated", truncated
    );
    return msg_iev_build_response(
        gobj,
        0,
        truncated?
            json_sprintf("%s: %lu entries, the %lu first read are given, sorted",
                gobj_yuno_role_plus_name(), (unsigned long)total, (unsigned long)count) :
            json_sprintf("%s: %lu entries", gobj_yuno_role_plus_name(), (unsigned long)total),
        0,
        jn_data,    // owned
        kw          // owned
    );
}

/***************************************************************************
 *  A chunk of a regular file of the node, for the file browser of the
 *  console: `length` bytes (FILE_CHUNK_MAX_READ at most) from `offset`, in
 *  base64, with the size and the mtime of the file. Any file that the user
 *  of the agents can read; `path` is absolute and a link is followed.
 *
 *  Only a regular file is opened for reading. The path is opened with
 *  O_PATH first, which opens nothing: its fstat() says what it is, and a
 *  directory, a fifo, a socket or a device is refused there. A device can
 *  do something when it is opened (/dev/watchdog arms the watchdog), and a
 *  read of a fifo never ends in a process with no threads. The regular
 *  file is then opened again for reading through /proc/self/fd, so the
 *  file read is the one checked, whatever the path names by then.
 *
 *  The reader asks chunk by chunk, one request at a time, with the busy
 *  rule of read-built-package. A size or an mtime that changes between two
 *  chunks is a file that changed: start over. A file that gets shorter
 *  while it is read is refused `changed`. A file of /proc or /sys says its
 *  size is 0 or 4096 whatever it holds, and is read as that size.
 ***************************************************************************/
PRIVATE json_t *cmd_read_file_chunk(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *permission = "read-files";
    if(!gobj_user_has_authz(gobj, permission, kw_incref(kw), src)) {
        return refuse_command(gobj, "no-permission",
            json_sprintf("%s: No permission to '%s' in service '%s'",
                gobj_yuno_role_plus_name(), permission, gobj_name(gobj)),
            kw  // owned
        );
    }

    const char *path = kw_get_str(gobj, kw, "path", "", 0);
    json_int_t offset = kw_get_int(gobj, kw, "offset", 0, 0);
    json_int_t length = kw_get_int(gobj, kw, "length", FILE_CHUNK_MAX_READ, 0);
    if(path[0] != '/') {
        return refuse_command(gobj, "bad-parameter",
            json_sprintf("%s: path must be an absolute path, not '%s'",
                gobj_yuno_role_plus_name(), path),
            kw  // owned
        );
    }
    if(length <= 0 || length > FILE_CHUNK_MAX_READ || offset < 0) {
        return refuse_command(gobj, "bad-parameter",
            json_sprintf("%s: length must be 1 to %d, and offset 0 or more",
                gobj_yuno_role_plus_name(), FILE_CHUNK_MAX_READ),
            kw  // owned
        );
    }

    json_int_t tx_bytes = (src && gobj_has_bottom_attr(src, "cur_tx_bytes"))?
        gobj_read_integer_attr(src, "cur_tx_bytes") : 0;
    if(tx_bytes >= FILE_CHUNK_MAX_READ) {
        say_read_busy(gobj, cmd, tx_bytes);
        return refuse_command(gobj, "busy",
            json_sprintf(
                "%s: busy, the link still holds %ld bytes of an answer to send: "
                "ask for one chunk at a time, the next one after its answer",
                gobj_yuno_role_plus_name(), (long)tx_bytes
            ),
            kw  // owned
        );
    }

    int pfd = open(path, O_PATH|O_CLOEXEC);
    if(pfd < 0) {
        return refuse_path(gobj, path, errno, kw);
    }
    struct stat st;
    if(fstat(pfd, &st) < 0) {
        int err = errno;
        close(pfd);
        return refuse_path(gobj, path, err, kw);
    }
    if(!S_ISREG(st.st_mode)) {
        close(pfd);
        return refuse_command(gobj, "not-a-regular-file",
            json_sprintf("%s: '%s' is a %s: only a regular file is read",
                gobj_yuno_role_plus_name(), path, fs_type_name(st.st_mode)),
            kw  // owned
        );
    }
    char fd_name[32];
    snprintf(fd_name, sizeof(fd_name), "%d", pfd);
    char proc_path[PATH_MAX];
    if(!build_path(proc_path, sizeof(proc_path), "/proc/self/fd", fd_name, NULL)) {
        close(pfd);
        return refuse_command(gobj, "failed",   // Error already logged
            json_sprintf("%s: cannot name the file opened", gobj_yuno_role_plus_name()),
            kw  // owned
        );
    }
    int fd = open(proc_path, O_RDONLY|O_NONBLOCK|O_NOCTTY|O_CLOEXEC);
    int open_errno = errno;
    close(pfd);
    if(fd < 0) {
        return refuse_path(gobj, path, open_errno, kw);
    }
    if(fstat(fd, &st) < 0) {
        int err = errno;
        close(fd);
        return refuse_path(gobj, path, err, kw);
    }
    if(offset > (json_int_t)st.st_size) {
        close(fd);
        return refuse_command(gobj, "bad-parameter",
            json_sprintf("%s: offset %ld is past the end of '%s' (%ld bytes)",
                gobj_yuno_role_plus_name(), (long)offset, path, (long)st.st_size),
            kw  // owned
        );
    }

    size_t n = (size_t)length;
    if((json_int_t)n > (json_int_t)st.st_size - offset) {
        n = (size_t)((json_int_t)st.st_size - offset);
    }
    json_t *jn_content64 = NULL;
    if(n == 0) {
        jn_content64 = json_string("");
    } else {
        gbuffer_t *gbuf = gbuffer_create(n, n);
        if(!gbuf) {
            close(fd);
            return refuse_command(gobj, "failed",  // Error already logged
                json_sprintf("%s: no memory for %lu bytes", gobj_yuno_role_plus_name(), (unsigned long)n),
                kw  // owned
            );
        }
        char *p = gbuffer_cur_wr_pointer(gbuf);
        size_t got = 0;
        int read_errno = 0;
        while(got < n) {
            ssize_t r = pread(fd, p + got, n - got, (off_t)(offset + (json_int_t)got));
            if(r < 0 && errno == EINTR) {
                continue;
            }
            if(r < 0) {
                read_errno = errno;
                break;
            }
            if(r == 0) {
                break;
            }
            got += (size_t)r;
        }
        if(got != n) {
            gbuffer_decref(gbuf);
            close(fd);
            if(read_errno) {
                return refuse_path(gobj, path, read_errno, kw);
            }
            return refuse_command(gobj, "changed",
                json_sprintf("%s: '%s' got shorter while it was read: start over",
                    gobj_yuno_role_plus_name(), path),
                kw  // owned
            );
        }
        gbuffer_set_wr(gbuf, n);
        gbuffer_t *gbuf64 = gbuffer_encode_base64(gbuf);  // gbuf decref'd
        if(!gbuf64) {
            close(fd);
            return refuse_command(gobj, "failed",  // Error already logged
                json_sprintf("%s: cannot encode %lu bytes in base64",
                    gobj_yuno_role_plus_name(), (unsigned long)n),
                kw  // owned
            );
        }
        jn_content64 = json_stringn_nocheck(gbuffer_cur_rd_pointer(gbuf64), gbuffer_leftbytes(gbuf64));
        gbuffer_decref(gbuf64);
    }
    close(fd);

    BOOL eof = (offset + (json_int_t)n == (json_int_t)st.st_size)? TRUE : FALSE;
    json_t *jn_data = json_pack("{s:s, s:I, s:I, s:I, s:I, s:b, s:o}",
        "path", path,
        "offset", offset,
        "length", (json_int_t)n,
        "size", (json_int_t)st.st_size,
        "mtime", (json_int_t)st.st_mtime,
        "eof", eof,
        "content64", jn_content64
    );
    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: %lu bytes from %ld of %ld%s",
            gobj_yuno_role_plus_name(), (unsigned long)n, (long)offset,
            (long)st.st_size, eof? ", the end" : ""
        ),
        0,
        jn_data, // owned
        kw  // owned
    );
}

/***************************************************************************
 *  Build the package of this node at a tag, for a deploy center that
 *  takes it later with read-built-package. The job is a script that this
 *  binary carries (build_package_job.sh): agent22 writes it, its request
 *  (job_id, tag, jobs) and its first status in BUILD_PACKAGE_DIR, runs it
 *  as a daemon of the owner of the agents (launch_daemon(): two forks, a
 *  session of its own) and writes its pid there. A restart of the agents
 *  does not stop it: the units of the agents stop their agent only
 *  (KillMode=process), as the yunos that the agent runs live on. No sudo.
 *  Its steps: the tree must be clean; git fetch --tags and a checkout of
 *  the tag with its submodules (a detached HEAD, whatever main is at);
 *  .config must be the release one; the external libraries when they
 *  changed; yunetas package; yunetas build of each registered project (one
 *  that does not build does not end the job: projects_failed).
 *  The build replaces the agents on disk and does not restart them.
 *  `jobs` is never more than build_jobs (or the cores, when it is 0): the
 *  memory of the node bounds it, and up to 7.32.13 a command could ask 256.
 *  Each network step of the job (git fetch, git submodule update,
 *  extrae.sh) lasts build_net_timeout seconds at most (its request carries
 *  it): up to 7.32.13 a step that hung with the network down kept the job
 *  running, and build-package and upgrade-agent busy, with no end.
 *
 *  Nothing of the operator's goes through a command line: the tag (digits
 *  and dots) goes in the request, and the job checks it again. Refused,
 *  with a reason in the data, on a development machine, on a node of
 *  packages, and while a job runs. So this answers at once:
 *  build-package-status says how it goes.
 *  A tag is the version the node runs after its next restart (the agents,
 *  and the web server of /yuneta/bin, that the external libraries of the
 *  tag install), so a tag older than this agent22 (YUNETA_VERSION) is
 *  refused, `older-tag`: build-package takes a node up or keeps it, never
 *  back. Up to 7.32.13 any tag of the repository was built, an older one
 *  too, and the node went back to its agents and its web server.
 ***************************************************************************/
PRIVATE json_t *cmd_build_package(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *permission = "build-packages";
    if(!gobj_user_has_authz(gobj, permission, kw_incref(kw), src)) {
        return refuse_command(gobj, "no-permission",
            json_sprintf("%s: No permission to '%s' in service '%s'",
                gobj_yuno_role_plus_name(), permission, gobj_name(gobj)),
            kw  // owned
        );
    }

    if(gobj_read_bool_attr(gobj, "development_machine")) {
        return refuse_development_machine(gobj, kw);
    }

    if(!node_builds_from_source()) {
        return refuse_command(gobj, "package-node",
            json_sprintf(
                "%s: this node runs from a package (no sources in %s): it makes no packages",
                gobj_yuno_role_plus_name(), YUNETAS_SOURCE_DIR
            ),
            kw  // owned
        );
    }

    const char *tag = kw_get_str(gobj, kw, "tag", "", 0);
    if(!tag_names_a_release(tag)) {
        return refuse_command(gobj, "bad-tag",
            json_sprintf(
                "%s: '%.64s' is no release tag: digits and dots, as 7.32.10",
                gobj_yuno_role_plus_name(), tag
            ),
            kw  // owned
        );
    }
    if(version_cmp(tag, YUNETA_VERSION) < 0) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf(
                "%s: tag %s is older than this agent22 (%s): build-package takes the node "
                "to the version of agent22 or a newer one, never back",
                gobj_yuno_role_plus_name(), tag, YUNETA_VERSION
            ),
            0,
            json_pack("{s:s, s:s, s:s}",
                "reason", "older-tag",
                "tag", tag,
                "running_version", YUNETA_VERSION
            ),
            kw  // owned
        );
    }

    json_int_t jobs = kw_get_int(gobj, kw, "jobs", 0, 0);
    json_int_t build_jobs = gobj_read_integer_attr(gobj, "build_jobs");
    if(jobs == 0) {
        jobs = build_jobs;
    }
    if(jobs < 0 || jobs > 256) {
        return refuse_command(gobj, "bad-parameter",
            json_sprintf(
                "%s: jobs must be 0 to 256 (0: build_jobs of this agent22, %d)",
                gobj_yuno_role_plus_name(), (int)build_jobs
            ),
            kw  // owned
        );
    }
    json_int_t max_jobs = (build_jobs > 0)? build_jobs : (json_int_t)sysconf(_SC_NPROCESSORS_ONLN);
    json_int_t jobs_asked = jobs;
    if(max_jobs > 0 && jobs > max_jobs) {
        jobs = max_jobs;
    }

    const char *busy_job = job_that_runs(gobj, "check-projects");
    if(busy_job) {
        return refuse_busy(gobj, busy_job, kw);
    }

    if(!is_directory(BUILD_PACKAGE_DIR) && mkrdir(BUILD_PACKAGE_DIR, yuneta_xpermission()) < 0) {
        // Error already logged
        return refuse_command(gobj, "launch-failed",
            json_sprintf("%s: cannot create '%s'", gobj_yuno_role_plus_name(), BUILD_PACKAGE_DIR),
            kw  // owned
        );
    }

    time_t now = time(NULL);
    struct tm tm;
    gmtime_r(&now, &tm);
    char job_id[32];
    char started_at[32];
    strftime(job_id, sizeof(job_id), "%Y%m%dT%H%M%SZ", &tm);
    strftime(started_at, sizeof(started_at), "%Y-%m-%dT%H:%M:%SZ", &tm);

    char request[256];
    snprintf(request, sizeof(request), "job_id=%s\ntag=%s\njobs=%d\nnet_timeout=%d\n",
        job_id, tag, (int)jobs, (int)gobj_read_integer_attr(gobj, "build_net_timeout"));
    char status[512];
    snprintf(status, sizeof(status),
        "job_id=%s\ntag=%s\njobs=%d\nstate=running\nstep=0\nstep_name=start\nreason=\n"
        "exit_code=\nstarted_at=%s\nended_at=\npackage=\n",
        job_id, tag, (int)jobs, started_at
    );
    char log_head[256];
    snprintf(log_head, sizeof(log_head),
        "build-package job %s asked at %s: tag %s, jobs %d\n",
        job_id, started_at, tag, (int)jobs
    );
    char pid_path[PATH_MAX];
    if(!build_path(pid_path, sizeof(pid_path), BUILD_PACKAGE_DIR, "pid", NULL)) {
        // Error already logged
        return refuse_command(gobj, "launch-failed",
            json_sprintf("%s: cannot build the path of the pid of the job", gobj_yuno_role_plus_name()),
            kw  // owned
        );
    }
    if(unlink(pid_path) < 0 && errno != ENOENT) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot remove the pid of the last build-package job",
            "path",         "%s", pid_path,
            "errno",        "%d", errno,
            "strerror",     "%s", strerror(errno),
            NULL
        );
        return refuse_command(gobj, "launch-failed",
            json_sprintf("%s: cannot remove '%s'", gobj_yuno_role_plus_name(), pid_path),
            kw  // owned
        );
    }
    if(write_small_file(gobj, BUILD_PACKAGE_DIR, "job.sh", build_package_job_sh, 0700) < 0 ||
            write_small_file(gobj, BUILD_PACKAGE_DIR, "request", request, 0600) < 0 ||
            write_small_file(gobj, BUILD_PACKAGE_DIR, "job.log", log_head, 0640) < 0 ||
            write_small_file(gobj, BUILD_PACKAGE_DIR, "status", status, 0644) < 0) {
        // Error already logged
        return refuse_command(gobj, "launch-failed",
            json_sprintf("%s: cannot write the job in '%s'", gobj_yuno_role_plus_name(), BUILD_PACKAGE_DIR),
            kw  // owned
        );
    }

    pid_t pid = launch_daemon(TRUE, "/bin/bash", BUILD_PACKAGE_JOB, NULL);
    if(pid <= 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "launch_daemon() FAILED: the build-package job did not start",
            "job",          "%s", BUILD_PACKAGE_JOB,
            "errno",        "%d", errno,
            "strerror",     "%s", strerror(errno),
            NULL
        );
        snprintf(status, sizeof(status),
            "job_id=%s\ntag=%s\njobs=%d\nstate=failed\nstep=0\nstep_name=start\n"
            "reason=launch-failed\nexit_code=1\nstarted_at=%s\nended_at=%s\npackage=\n",
            job_id, tag, (int)jobs, started_at, started_at
        );
        write_small_file(gobj, BUILD_PACKAGE_DIR, "status", status, 0644);  // a failure is logged
        return refuse_command(gobj, "launch-failed",
            json_sprintf("%s: cannot start the job %s (/bin/bash)",
                gobj_yuno_role_plus_name(), BUILD_PACKAGE_JOB),
            kw  // owned
        );
    }
    char pid_text[32];
    snprintf(pid_text, sizeof(pid_text), "%d\n", (int)pid);
    write_small_file(gobj, BUILD_PACKAGE_DIR, "pid", pid_text, 0644);  // a failure is logged

    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_OPERATIONAL,
        "msg",          "%s", "build-package: the job started",
        "job_id",       "%s", job_id,
        "tag",          "%s", tag,
        "jobs",         "%d", (int)jobs,
        "pid",          "%d", (int)pid,
        NULL
    );

    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf(
            "%s: build-package %s started: job %s, pid %d%s. build-package-status "
            "says how it goes, and list-built-packages gives the package when it is done",
            gobj_yuno_role_plus_name(), tag, job_id, (int)pid,
            (jobs < jobs_asked)? ", with fewer jobs than asked: the most of this node" : ""
        ),
        0,
        json_pack("{s:s, s:i, s:s, s:i, s:s}",
            "job_id", job_id,
            "pid", (int)pid,
            "tag", tag,
            "jobs", (int)jobs,
            "state", "running"
        ),
        kw  // owned
    );
}

/***************************************************************************
 *  How the last build-package goes, from the `status` that its job
 *  rewrites at each step: state (idle when none ran, running, done,
 *  failed), job_id, pid, tag, jobs, step and step_name, reason (when it
 *  failed), exit_code, started_at and ended_at, projects_failed (the
 *  registered projects that did not build, of a job that ended done: up to
 *  7.37.1 the first one ended the job, failed), error_line (the first error
 *  in the log of the step, reason step-failed), failed_part (of step 5:
 *  compile or package, empty when the CLI does not tell), and the end of its log
 *  (`lines` lines, BUILD_PACKAGE_LOG_MAX bytes at most). A job that says
 *  running, holds no lock and whose pid runs no job died (a reboot, a
 *  kill -9): it is failed, reason job-lost. When done: file, size, mtime and sha256 of its package, as
 *  list-built-packages gives them.
 ***************************************************************************/
PRIVATE json_t *cmd_build_package_status(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *permission = "build-packages";
    if(!gobj_user_has_authz(gobj, permission, kw_incref(kw), src)) {
        return refuse_command(gobj, "no-permission",
            json_sprintf("%s: No permission to '%s' in service '%s'",
                gobj_yuno_role_plus_name(), permission, gobj_name(gobj)),
            kw  // owned
        );
    }

    if(gobj_read_bool_attr(gobj, "development_machine")) {
        return refuse_development_machine(gobj, kw);
    }

    if(!node_builds_from_source()) {
        return refuse_command(gobj, "package-node",
            json_sprintf(
                "%s: this node runs from a package (no sources in %s): it makes no packages",
                gobj_yuno_role_plus_name(), YUNETAS_SOURCE_DIR
            ),
            kw  // owned
        );
    }

    int lines = (int)kw_get_int(gobj, kw, "lines", 40, 0);
    if(lines < 1 || lines > 1000) {
        return refuse_command(gobj, "bad-parameter",
            json_sprintf("%s: lines must be 1 to 1000", gobj_yuno_role_plus_name()),
            kw  // owned
        );
    }

    json_t *jn_data = read_build_package_status(gobj);
    const char *state = kw_get_str(gobj, jn_data, "state", "idle", 0);
    if(strcmp(state, "idle") == 0) {
        return msg_iev_build_response(
            gobj,
            0,
            json_sprintf("%s: no build-package job ran on this node", gobj_yuno_role_plus_name()),
            0,
            jn_data, // owned
            kw  // owned
        );
    }

    const char *package = kw_get_str(gobj, jn_data, "package", "", 0);
    if(!empty_string(package)) {
        char target[NAME_MAX];
        char path[PATH_MAX];
        char sha256[65];
        struct stat st;
        const char *why = "the os-release of this node gives no ID and VERSION_ID";
        if(built_packages_target(target, sizeof(target)) == 0 &&
                built_package_check(gobj, package, target, path, sizeof(path), sha256, &st, &why) == 0) {
            json_object_set_new(jn_data, "file", json_string(package));
            json_object_set_new(jn_data, "size", json_integer((json_int_t)st.st_size));
            json_object_set_new(jn_data, "mtime", json_integer((json_int_t)st.st_mtime));
            json_object_set_new(jn_data, "sha256", json_string(sha256));
        } else {
            json_object_set_new(jn_data, "package_not_listed", json_string(why));
        }
    }
    json_object_set_new(jn_data, "log", read_job_log(gobj, BUILD_PACKAGE_DIR, "job.log", lines));

    json_t *jn_comment;
    if(strcmp(state, "running") == 0) {
        jn_comment = json_sprintf("%s: build-package job %s (tag %s): running, step %d %s",
            gobj_yuno_role_plus_name(),
            kw_get_str(gobj, jn_data, "job_id", "", 0),
            kw_get_str(gobj, jn_data, "tag", "", 0),
            (int)kw_get_int(gobj, jn_data, "step", 0, 0),
            kw_get_str(gobj, jn_data, "step_name", "", 0)
        );
    } else if(strcmp(state, "done") == 0) {
        int failed = (int)json_array_size(json_object_get(jn_data, "projects_failed"));
        jn_comment = json_sprintf("%s: build-package job %s (tag %s): done, %s%s",
            gobj_yuno_role_plus_name(),
            kw_get_str(gobj, jn_data, "job_id", "", 0),
            kw_get_str(gobj, jn_data, "tag", "", 0),
            package,
            failed? ", and some registered projects did not build (projects_failed)" : ""
        );
    } else {
        const char *failed_part = kw_get_str(gobj, jn_data, "failed_part", "", 0);
        const char *error_line = kw_get_str(gobj, jn_data, "error_line", "", 0);
        jn_comment = json_sprintf("%s: build-package job %s (tag %s): %s (%s) at step %d %s%s%s%s%s",
            gobj_yuno_role_plus_name(),
            kw_get_str(gobj, jn_data, "job_id", "", 0),
            kw_get_str(gobj, jn_data, "tag", "", 0),
            state,
            kw_get_str(gobj, jn_data, "reason", "", 0),
            (int)kw_get_int(gobj, jn_data, "step", 0, 0),
            kw_get_str(gobj, jn_data, "step_name", "", 0),
            empty_string(failed_part)? "" : ", part ",
            failed_part,
            empty_string(error_line)? "" : ": ",
            error_line
        );
    }

    return msg_iev_build_response(
        gobj,
        0,
        jn_comment,
        0,
        jn_data, // owned
        kw  // owned
    );
}


/***************************************************************************
 *  What each registered project of this node has against its remote, for a
 *  deploy center that is going to ask for a build-package: that job builds
 *  the projects as they are on the disk. A git fetch can wait for the
 *  network, so it runs in a job of its own (check_projects_job.py, that this
 *  binary carries), as build-package does, and this answers at once:
 *  check-projects-status gives the projects. It changes no file of a
 *  project. It runs on a node of packages too: a node of packages can build
 *  its projects against its sparse SDK.
 ***************************************************************************/
PRIVATE json_t *cmd_check_projects(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *permission = "build-packages";
    if(!gobj_user_has_authz(gobj, permission, kw_incref(kw), src)) {
        return refuse_command(gobj, "no-permission",
            json_sprintf("%s: No permission to '%s' in service '%s'",
                gobj_yuno_role_plus_name(), permission, gobj_name(gobj)),
            kw  // owned
        );
    }

    if(gobj_read_bool_attr(gobj, "development_machine")) {
        return refuse_development_machine(gobj, kw);
    }

    const char *busy_job = job_that_runs(gobj, "build-package");
    if(busy_job) {
        return refuse_busy(gobj, busy_job, kw);
    }

    if(!is_directory(CHECK_PROJECTS_DIR) && mkrdir(CHECK_PROJECTS_DIR, yuneta_xpermission()) < 0) {
        // Error already logged
        return refuse_command(gobj, "launch-failed",
            json_sprintf("%s: cannot create '%s'", gobj_yuno_role_plus_name(), CHECK_PROJECTS_DIR),
            kw  // owned
        );
    }

    time_t now = time(NULL);
    struct tm tm;
    gmtime_r(&now, &tm);
    char job_id[32];
    char started_at[32];
    strftime(job_id, sizeof(job_id), "%Y%m%dT%H%M%SZ", &tm);
    strftime(started_at, sizeof(started_at), "%Y-%m-%dT%H:%M:%SZ", &tm);

    /*
     *  The pid of the last job goes before the status of this one: a status
     *  that says running with the pid 0 is a job that did not start
     */
    char status[256];
    snprintf(status, sizeof(status),
        "{\"job_id\": \"%s\", \"state\": \"running\", \"reason\": \"\", \"detail\": \"\", "
        "\"started_at\": \"%s\", \"ended_at\": \"\", \"projects\": []}\n",
        job_id, started_at
    );
    if(write_small_file(gobj, CHECK_PROJECTS_DIR, "pid", "0\n", 0644) < 0 ||
            write_small_file(gobj, CHECK_PROJECTS_DIR, "job.py", check_projects_job_py, 0600) < 0 ||
            write_small_file(gobj, CHECK_PROJECTS_DIR, "status", status, 0644) < 0) {
        // Error already logged
        return refuse_command(gobj, "launch-failed",
            json_sprintf("%s: cannot write the job in '%s'",
                gobj_yuno_role_plus_name(), CHECK_PROJECTS_DIR),
            kw  // owned
        );
    }

    char net_timeout[32];
    snprintf(net_timeout, sizeof(net_timeout), "%d",
        (int)gobj_read_integer_attr(gobj, "build_net_timeout"));
    pid_t pid = launch_daemon(
        TRUE, "/usr/bin/python3", "-I", CHECK_PROJECTS_JOB, job_id, net_timeout, NULL
    );
    if(pid <= 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "launch_daemon() FAILED: the check-projects job did not start",
            "job",          "%s", CHECK_PROJECTS_JOB,
            "errno",        "%d", errno,
            "strerror",     "%s", strerror(errno),
            NULL
        );
        // The status that is left, running with no job, is read as job-lost
        return refuse_command(gobj, "launch-failed",
            json_sprintf("%s: cannot start the job %s (/usr/bin/python3)",
                gobj_yuno_role_plus_name(), CHECK_PROJECTS_JOB),
            kw  // owned
        );
    }
    char pid_text[32];
    snprintf(pid_text, sizeof(pid_text), "%d\n", (int)pid);
    write_small_file(gobj, CHECK_PROJECTS_DIR, "pid", pid_text, 0644);  // a failure is logged

    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf(
            "%s: check-projects started: job %s, pid %d. check-projects-status gives the projects",
            gobj_yuno_role_plus_name(), job_id, (int)pid
        ),
        0,
        json_pack("{s:s, s:i, s:s}",
            "job_id", job_id,
            "pid", (int)pid,
            "state", "running"
        ),
        kw  // owned
    );
}

/***************************************************************************
 *  How the last check-projects goes, from the `status` that its job writes
 *  after each project: state (idle when none ran, running, done, failed),
 *  reason and detail (when it failed), job_id, pid, started_at, ended_at,
 *  and the projects checked so far, in the order of the registry. A project
 *  that cannot be checked does not fail the job: its `error` says why.
 ***************************************************************************/
PRIVATE json_t *cmd_check_projects_status(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *permission = "build-packages";
    if(!gobj_user_has_authz(gobj, permission, kw_incref(kw), src)) {
        return refuse_command(gobj, "no-permission",
            json_sprintf("%s: No permission to '%s' in service '%s'",
                gobj_yuno_role_plus_name(), permission, gobj_name(gobj)),
            kw  // owned
        );
    }

    if(gobj_read_bool_attr(gobj, "development_machine")) {
        return refuse_development_machine(gobj, kw);
    }

    json_t *jn_data = read_check_projects_status(gobj);
    const char *state = kw_get_str(gobj, jn_data, "state", "", 0);
    const char *reason = kw_get_str(gobj, jn_data, "reason", "", 0);
    json_t *jn_comment;
    if(strcmp(state, "idle") == 0) {
        jn_comment = json_sprintf("%s: no check-projects job ran on this node",
            gobj_yuno_role_plus_name());
    } else {
        jn_comment = json_sprintf("%s: check-projects job %s: %s%s%s, %d projects checked",
            gobj_yuno_role_plus_name(),
            kw_get_str(gobj, jn_data, "job_id", "", 0),
            state,
            empty_string(reason)? "" : " ",
            reason,
            (int)json_array_size(json_object_get(jn_data, "projects"))
        );
    }

    return msg_iev_build_response(
        gobj,
        0,
        jn_comment,
        0,
        jn_data, // owned
        kw  // owned
    );
}

/***************************************************************************
 *  Bring the registered projects of this node up to date, build them, and
 *  keep a copy of the yunos of each one, for a deploy center that takes
 *  them later (read-built-yuno): no package has them. The contract is
 *  DESIGN-build-projects.md. A pull waits for the network and a build lasts
 *  minutes, so it runs in a job of its own, as build-package does, and this
 *  answers at once. The names are checked here: with one that is not
 *  registered nothing starts. It touches no agent and no yuno of the node.
 ***************************************************************************/
PRIVATE json_t *cmd_build_projects(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    json_t *jn_refused = refuse_not_source_node(gobj, "build-packages", kw, src);
    if(jn_refused) {
        return jn_refused;  // kw consumed
    }

    int asked_jobs = (int)kw_get_int(gobj, kw, "jobs", 0, 0);
    if(asked_jobs < 0 || asked_jobs > JOB_MAX_JOBS) {
        return refuse_command(gobj, "bad-parameter",
            json_sprintf("%s: jobs must be 0 to %d", gobj_yuno_role_plus_name(), JOB_MAX_JOBS),
            kw  // owned
        );
    }
    BOOL pull = kw_get_bool(gobj, kw, "pull", TRUE, 0);

    json_t *jn_registered = registered_projects(gobj);
    if(!jn_registered) {
        // Error already logged
        return refuse_command(gobj, "bad-registry",
            json_sprintf("%s: cannot read the registry of projects of this node (~/.yuneta/projects.json)",
                gobj_yuno_role_plus_name()),
            kw  // owned
        );
    }
    if(json_array_size(jn_registered) == 0) {
        JSON_DECREF(jn_registered)
        return refuse_command(gobj, "no-projects",
            json_sprintf("%s: no project is registered on this node (yunetas register-project)",
                gobj_yuno_role_plus_name()),
            kw  // owned
        );
    }

    /*
     *  The projects of the job, in the order of the registry
     */
    int names_size = 0;
    const char **names = split2(kw_get_str(gobj, kw, "projects", "", 0), ",", &names_size);
    json_t *jn_unknown = json_array();
    for(int i = 0; i < names_size; i++) {
        if(!json_str_in_list(gobj, jn_registered, names[i], FALSE)) {
            json_array_append_new(jn_unknown, json_string(names[i]));
        }
    }
    json_t *jn_projects = json_array();
    int idx;
    json_t *jn_name;
    json_array_foreach(jn_registered, idx, jn_name) {
        BOOL asked = names_size == 0? TRUE : FALSE;
        for(int i = 0; i < names_size; i++) {
            if(strcmp(names[i], json_string_value(jn_name)) == 0) {
                asked = TRUE;
                break;
            }
        }
        if(asked) {
            json_array_append(jn_projects, jn_name);
        }
    }
    split_free2(names);
    if(json_array_size(jn_unknown) > 0) {
        JSON_DECREF(jn_projects)
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: some projects are not registered on this node: nothing started",
                gobj_yuno_role_plus_name()),
            0,
            json_pack("{s:s, s:o, s:o}",
                "reason", "unknown-project",
                "unknown", jn_unknown,
                "registered", jn_registered
            ),
            kw  // owned
        );
    }
    JSON_DECREF(jn_unknown)
    JSON_DECREF(jn_registered)

    const char *busy_job = job_that_runs(gobj, "");
    if(busy_job) {
        JSON_DECREF(jn_projects)
        return refuse_busy(gobj, busy_job, kw);
    }

    int jobs = jobs_of_job(gobj, asked_jobs, 1);
    char job_id[32];
    pid_t pid = start_source_node_job(
        gobj,
        "build-projects",
        BUILD_PROJECTS_DIR,
        BUILD_PROJECTS_JOB,
        json_pack("{s:O, s:b, s:i, s:I}",
            "projects", jn_projects,
            "pull", pull,
            "jobs", jobs,
            "net_timeout", gobj_read_integer_attr(gobj, "build_net_timeout")
        ),
        json_pack("{s:b, s:i, s:s, s:s, s:[]}",
            "pull", pull,
            "jobs", jobs,
            "sdk_version", "",
            "sdk_commit", "",
            "projects"
        ),
        job_id,
        sizeof(job_id)
    );
    if(pid <= 0) {
        // Error already logged
        JSON_DECREF(jn_projects)
        return refuse_command(gobj, "launch-failed",
            json_sprintf("%s: cannot start the job of build-projects: see the log", gobj_yuno_role_plus_name()),
            kw  // owned
        );
    }

    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf(
            "%s: build-projects started: job %s, pid %d, %d project(s). build-projects-status "
            "says how it goes, and list-built-yunos gives the yunos",
            gobj_yuno_role_plus_name(), job_id, (int)pid, (int)json_array_size(jn_projects)
        ),
        0,
        json_pack("{s:s, s:i, s:s, s:o, s:b, s:i}",
            "job_id", job_id,
            "pid", (int)pid,
            "state", "running",
            "projects", jn_projects,
            "pull", pull,
            "jobs", jobs
        ),
        kw  // owned
    );
}

/***************************************************************************
 *  How the last build-projects goes, from the `status` that its job writes
 *  at each step, and the end of its log. A job is done also when a project
 *  failed: each project has its state and its reason.
 ***************************************************************************/
PRIVATE json_t *cmd_build_projects_status(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    json_t *jn_refused = refuse_not_source_node(gobj, "build-packages", kw, src);
    if(jn_refused) {
        return jn_refused;  // kw consumed
    }

    int lines = (int)kw_get_int(gobj, kw, "lines", 40, 0);
    if(lines < 1 || lines > 1000) {
        return refuse_command(gobj, "bad-parameter",
            json_sprintf("%s: lines must be 1 to 1000", gobj_yuno_role_plus_name()),
            kw  // owned
        );
    }

    json_t *jn_data = read_job_status(gobj, BUILD_PROJECTS_DIR, BUILD_PROJECTS_JOB);
    if(!jn_data) {
        return msg_iev_build_response(
            gobj,
            0,
            json_sprintf("%s: no build-projects job ran on this node", gobj_yuno_role_plus_name()),
            0,
            json_pack("{s:s, s:[], s:[]}", "state", "idle", "projects", "log"),
            kw  // owned
        );
    }

    int done = 0;
    int failed = 0;
    int idx;
    json_t *jn_project;
    json_t *jn_projects = json_object_get(jn_data, "projects");
    json_array_foreach(jn_projects, idx, jn_project) {
        const char *state = kw_get_str(gobj, jn_project, "state", "", 0);
        if(strcmp(state, "done") == 0) {
            done++;
        } else if(strcmp(state, "failed") == 0) {
            failed++;
        }
    }
    const char *reason = kw_get_str(gobj, jn_data, "reason", "", 0);
    json_t *jn_comment = json_sprintf(
        "%s: build-projects job %s: %s%s%s, %d project(s): %d done, %d failed",
        gobj_yuno_role_plus_name(),
        kw_get_str(gobj, jn_data, "job_id", "", 0),
        kw_get_str(gobj, jn_data, "state", "", 0),
        empty_string(reason)? "" : " ",
        reason,
        (int)json_array_size(jn_projects),
        done,
        failed
    );
    json_object_set_new(jn_data, "log", read_job_log(gobj, BUILD_PROJECTS_DIR, "job.log", lines));

    return msg_iev_build_response(
        gobj,
        0,
        jn_comment,
        0,
        jn_data, // owned
        kw  // owned
    );
}

/***************************************************************************
 *  Stop the build-projects job that runs
 ***************************************************************************/
PRIVATE json_t *cmd_build_projects_stop(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    return stop_source_node_job(gobj, "build-projects", BUILD_PROJECTS_DIR, BUILD_PROJECTS_JOB, kw, src);
}

/***************************************************************************
 *  The yunos that build-projects kept: the manifest.json of the copy of
 *  each project, by name of project, as its job wrote it. A project with no
 *  copy is no error: the list is empty. Nothing runs and no sha256 is
 *  computed here: the job did both.
 ***************************************************************************/
PRIVATE json_t *cmd_list_built_yunos(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    json_t *jn_refused = refuse_not_source_node(gobj, "read-built-packages", kw, src);
    if(jn_refused) {
        return jn_refused;  // kw consumed
    }

    const char *project = kw_get_str(gobj, kw, "project", "", 0);
    json_t *jn_manifests = json_array();
    if(!empty_string(project)) {
        json_t *jn_manifest = read_built_manifest(gobj, project);
        if(jn_manifest) {
            json_array_append_new(jn_manifests, jn_manifest);
        }
    } else {
        DIR *d = opendir(BUILT_YUNOS_DIR);
        if(!d && errno != ENOENT) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "opendir() FAILED",
                "path",         "%s", BUILT_YUNOS_DIR,
                "errno",        "%d", errno,
                "strerror",     "%s", strerror(errno),
                NULL
            );
        }
        struct dirent *de;
        while(d && (de = readdir(d))) {
            if(!is_plain_name(de->d_name)) {
                continue;   // "." and ".."
            }
            json_t *jn_manifest = read_built_manifest(gobj, de->d_name);
            if(!jn_manifest) {
                continue;   // no copy yet, or error already logged
            }
            size_t at = 0;
            while(at < json_array_size(jn_manifests) && strcmp(
                kw_get_str(gobj, json_array_get(jn_manifests, at), "project", "", 0), de->d_name) < 0
            ) {
                at++;
            }
            json_array_insert_new(jn_manifests, at, jn_manifest);
        }
        if(d) {
            closedir(d);
        }
    }

    int yunos = 0;
    int idx;
    json_t *jn_manifest;
    json_array_foreach(jn_manifests, idx, jn_manifest) {
        yunos += (int)json_array_size(json_object_get(jn_manifest, "yunos"));
    }
    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: %d yuno(s) of %d project(s), built by build-projects",
            gobj_yuno_role_plus_name(), yunos, (int)json_array_size(jn_manifests)),
        0,
        jn_manifests, // owned
        kw  // owned
    );
}

/***************************************************************************
 *  A chunk of a yuno that list-built-yunos gives, in base64, as
 *  read-built-package does with a package (its bounds and its busy rule).
 *  The project and the role are names of the manifest and never a path. The
 *  sha256 is the one of the manifest: with it in the request, a copy that
 *  a new build replaced between two chunks is refused (changed), so a file
 *  never mixes two copies.
 ***************************************************************************/
PRIVATE json_t *cmd_read_built_yuno(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    json_t *jn_refused = refuse_not_source_node(gobj, "read-built-packages", kw, src);
    if(jn_refused) {
        return jn_refused;  // kw consumed
    }

    const char *project = kw_get_str(gobj, kw, "project", "", 0);
    const char *role = kw_get_str(gobj, kw, "role", "", 0);
    json_int_t offset = kw_get_int(gobj, kw, "offset", 0, 0);
    json_int_t length = kw_get_int(gobj, kw, "length", BUILT_PACKAGE_MAX_READ, 0);
    const char *asked = kw_get_str(gobj, kw, "sha256", "", 0);
    if(length <= 0 || length > BUILT_PACKAGE_MAX_READ || offset < 0) {
        return refuse_command(gobj, "bad-parameter",
            json_sprintf("%s: length must be 1 to %d, and offset 0 or more",
                gobj_yuno_role_plus_name(), BUILT_PACKAGE_MAX_READ),
            kw  // owned
        );
    }
    char asked_sha256[65] = {0};
    if(!empty_string(asked) && !sha256_from_text(asked, asked_sha256)) {
        return refuse_command(gobj, "bad-parameter",
            json_sprintf("%s: sha256 must be 64 hex digits", gobj_yuno_role_plus_name()),
            kw  // owned
        );
    }

    json_int_t tx_bytes = (src && gobj_has_bottom_attr(src, "cur_tx_bytes"))?
        gobj_read_integer_attr(src, "cur_tx_bytes") : 0;
    if(tx_bytes >= BUILT_PACKAGE_MAX_READ) {
        say_read_busy(gobj, cmd, tx_bytes);
        return refuse_command(gobj, "busy",
            json_sprintf(
                "%s: busy, the link still holds %ld bytes of an answer to send: "
                "ask for one chunk at a time, the next one after its answer",
                gobj_yuno_role_plus_name(), (long)tx_bytes
            ),
            kw  // owned
        );
    }

    json_t *jn_manifest = read_built_manifest(gobj, project);
    json_t *jn_yuno = NULL;
    int idx;
    json_t *jn_item;
    json_array_foreach(json_object_get(jn_manifest, "yunos"), idx, jn_item) {
        if(is_plain_name(role) && strcmp(kw_get_str(gobj, jn_item, "role", "", 0), role) == 0) {
            jn_yuno = jn_item;
            break;
        }
    }
    if(!jn_yuno) {
        JSON_DECREF(jn_manifest)
        return refuse_command(gobj, "not-a-yuno",
            json_sprintf("%s: list-built-yunos gives no yuno '%.64s' of a project '%.64s'",
                gobj_yuno_role_plus_name(), role, project),
            kw  // owned
        );
    }

    char job_id[32];
    snprintf(job_id, sizeof(job_id), "%s", kw_get_str(gobj, jn_manifest, "job_id", "", 0));
    char sha256[65];
    snprintf(sha256, sizeof(sha256), "%s", kw_get_str(gobj, jn_yuno, "sha256", "", 0));
    json_int_t size = kw_get_int(gobj, jn_yuno, "size", 0, 0);
    json_int_t mtime = kw_get_int(gobj, jn_yuno, "mtime", 0, 0);
    JSON_DECREF(jn_manifest)    // jn_yuno goes with it

    if(!empty_string(asked_sha256) && strcmp(asked_sha256, sha256) != 0) {
        return refuse_command(gobj, "changed",
            json_sprintf("%s: the copy of '%s' of '%s' has another sha256: list again, and start at 0",
                gobj_yuno_role_plus_name(), role, project),
            kw  // owned
        );
    }
    if(offset > size) {
        return refuse_command(gobj, "bad-parameter",
            json_sprintf("%s: offset %ld is past the end of '%s' (%ld bytes)",
                gobj_yuno_role_plus_name(), (long)offset, role, (long)size),
            kw  // owned
        );
    }

    char path[PATH_MAX];
    if(!build_path(path, sizeof(path), BUILT_YUNOS_DIR, project, job_id, role, NULL)) {
        // Error already logged
        return refuse_command(gobj, "read-failed",
            json_sprintf("%s: cannot build the path of '%s'", gobj_yuno_role_plus_name(), role),
            kw  // owned
        );
    }
    struct stat st = {0};
    int fd = open(path, O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC);
    if(fd < 0 || fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) || (json_int_t)st.st_size != size) {
        int err = errno;
        if(fd >= 0) {
            close(fd);
        }
        /*
         *  The job can put a new copy between the read of the manifest and
         *  this open
         */
        json_t *jn_now = read_built_manifest(gobj, project);
        BOOL replaced = (jn_now && strcmp(kw_get_str(gobj, jn_now, "job_id", "", 0), job_id) != 0)?
            TRUE : FALSE;
        JSON_DECREF(jn_now)
        if(replaced) {
            return refuse_command(gobj, "changed",
                json_sprintf("%s: a new build replaced the copy of '%s': list again, and start at 0",
                    gobj_yuno_role_plus_name(), project),
                kw  // owned
            );
        }
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "The copy of a built yuno is not the regular file of its manifest",
            "path",         "%s", path,
            "size",         "%ld", (long)st.st_size,
            "manifest_size", "%ld", (long)size,
            "errno",        "%d", err,
            "strerror",     "%s", strerror(err),
            NULL
        );
        return refuse_command(gobj, "read-failed",
            json_sprintf("%s: the copy of '%s' of '%s' is not the file of its manifest",
                gobj_yuno_role_plus_name(), role, project),
            kw  // owned
        );
    }

    size_t n = (size_t)length;
    if((json_int_t)n > size - offset) {
        n = (size_t)(size - offset);
    }
    json_t *jn_content64 = read_chunk64(gobj, fd, path, offset, n);
    close(fd);
    if(!jn_content64) {
        // Error already logged
        return refuse_command(gobj, "read-failed",
            json_sprintf("%s: cannot read %lu bytes of '%s' from %ld",
                gobj_yuno_role_plus_name(), (unsigned long)n, role, (long)offset),
            kw  // owned
        );
    }

    BOOL eof = (offset + (json_int_t)n == size)? TRUE : FALSE;
    json_t *jn_data = json_pack("{s:s, s:s, s:I, s:I, s:I, s:I, s:s, s:b, s:o}",
        "project", project,
        "role", role,
        "offset", offset,
        "length", (json_int_t)n,
        "size", size,
        "mtime", mtime,
        "sha256", sha256,
        "eof", eof,
        "content64", jn_content64
    );
    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: %s of %s, %lu bytes from %ld of %ld%s",
            gobj_yuno_role_plus_name(), role, project, (unsigned long)n, (long)offset,
            (long)size, eof? ", the end" : ""
        ),
        0,
        jn_data, // owned
        kw  // owned
    );
}

/***************************************************************************
 *  Run the test suite of the SDK of this node (`yunetas test`) in a job of
 *  its own. That command installs the SDK of the tree before the tests, the
 *  agents on disk too, so the job checks first that it is the one that the
 *  node has (dirty-tree, other-sdk). By default it takes half of the cores:
 *  the yunos of the node work meanwhile.
 ***************************************************************************/
PRIVATE json_t *cmd_test_sdk(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    json_t *jn_refused = refuse_not_source_node(gobj, "build-packages", kw, src);
    if(jn_refused) {
        return jn_refused;  // kw consumed
    }

    int asked_jobs = (int)kw_get_int(gobj, kw, "jobs", 0, 0);
    if(asked_jobs < 0 || asked_jobs > JOB_MAX_JOBS) {
        return refuse_command(gobj, "bad-parameter",
            json_sprintf("%s: jobs must be 0 to %d", gobj_yuno_role_plus_name(), JOB_MAX_JOBS),
            kw  // owned
        );
    }
    BOOL serial = kw_get_bool(gobj, kw, "serial", FALSE, 0);

    const char *busy_job = job_that_runs(gobj, "");
    if(busy_job) {
        return refuse_busy(gobj, busy_job, kw);
    }

    int jobs = jobs_of_job(gobj, asked_jobs, 2);
    char job_id[32];
    pid_t pid = start_source_node_job(
        gobj,
        "test-sdk",
        TEST_SDK_DIR,
        TEST_SDK_JOB,
        json_pack("{s:i, s:b}",
            "jobs", jobs,
            "serial", serial
        ),
        json_pack("{s:i, s:b, s:s, s:s, s:s, s:s, s:i, s:i, s:i, s:i, s:[]}",
            "jobs", jobs,
            "serial", serial,
            "sdk_version", "",
            "sdk_commit", "",
            "step", "",
            "build", "",
            "total", 0,
            "passed", 0,
            "failed", 0,
            "skipped", 0,
            "failed_tests"
        ),
        job_id,
        sizeof(job_id)
    );
    if(pid <= 0) {
        // Error already logged
        return refuse_command(gobj, "launch-failed",
            json_sprintf("%s: cannot start the job of test-sdk: see the log", gobj_yuno_role_plus_name()),
            kw  // owned
        );
    }

    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf(
            "%s: test-sdk started: job %s, pid %d, jobs %d. test-sdk-status says how it goes",
            gobj_yuno_role_plus_name(), job_id, (int)pid, jobs
        ),
        0,
        json_pack("{s:s, s:i, s:s, s:i, s:b}",
            "job_id", job_id,
            "pid", (int)pid,
            "state", "running",
            "jobs", jobs,
            "serial", serial
        ),
        kw  // owned
    );
}

/***************************************************************************
 *  How the last test-sdk goes, from the `status` that its job writes after
 *  each test, and the end of its log, or of the output of one test of
 *  failed_tests. A job whose tests failed is done, not failed.
 ***************************************************************************/
PRIVATE json_t *cmd_test_sdk_status(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    json_t *jn_refused = refuse_not_source_node(gobj, "build-packages", kw, src);
    if(jn_refused) {
        return jn_refused;  // kw consumed
    }

    int lines = (int)kw_get_int(gobj, kw, "lines", 40, 0);
    if(lines < 1 || lines > 1000) {
        return refuse_command(gobj, "bad-parameter",
            json_sprintf("%s: lines must be 1 to 1000", gobj_yuno_role_plus_name()),
            kw  // owned
        );
    }

    const char *test = kw_get_str(gobj, kw, "test", "", 0);
    json_t *jn_data = read_job_status(gobj, TEST_SDK_DIR, TEST_SDK_JOB);
    if(!empty_string(test)) {
        int found = -1;
        int idx;
        json_t *jn_test;
        json_array_foreach(json_object_get(jn_data, "failed_tests"), idx, jn_test) {
            if(strcmp(kw_get_str(gobj, jn_test, "name", "", 0), test) == 0) {
                found = idx;
                break;
            }
        }
        if(found < 0) {
            JSON_DECREF(jn_data)
            return refuse_command(gobj, "unknown-test",
                json_sprintf("%s: '%.128s' is no test of failed_tests of the last test-sdk",
                    gobj_yuno_role_plus_name(), test),
                kw  // owned
            );
        }
        char name[NAME_MAX];
        snprintf(name, sizeof(name), "%d.log", found);
        json_object_set_new(jn_data, "log", read_job_log(gobj, TEST_SDK_FAILED_DIR, name, lines));
    }
    if(!jn_data) {
        return msg_iev_build_response(
            gobj,
            0,
            json_sprintf("%s: no test-sdk job ran on this node", gobj_yuno_role_plus_name()),
            0,
            json_pack("{s:s, s:[], s:[]}", "state", "idle", "failed_tests", "log"),
            kw  // owned
        );
    }
    if(empty_string(test)) {
        json_object_set_new(jn_data, "log", read_job_log(gobj, TEST_SDK_DIR, "job.log", lines));
    }

    const char *reason = kw_get_str(gobj, jn_data, "reason", "", 0);
    const char *step = kw_get_str(gobj, jn_data, "step", "", 0);
    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf(
            "%s: test-sdk job %s: %s%s%s%s%s, %d passed, %d failed, %d skipped of %d",
            gobj_yuno_role_plus_name(),
            kw_get_str(gobj, jn_data, "job_id", "", 0),
            kw_get_str(gobj, jn_data, "state", "", 0),
            empty_string(reason)? "" : " ",
            reason,
            empty_string(step)? "" : ", step ",
            step,
            (int)kw_get_int(gobj, jn_data, "passed", 0, 0),
            (int)kw_get_int(gobj, jn_data, "failed", 0, 0),
            (int)kw_get_int(gobj, jn_data, "skipped", 0, 0),
            (int)kw_get_int(gobj, jn_data, "total", 0, 0)
        ),
        0,
        jn_data, // owned
        kw  // owned
    );
}

/***************************************************************************
 *  Stop the test-sdk job that runs
 ***************************************************************************/
PRIVATE json_t *cmd_test_sdk_stop(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    return stop_source_node_job(gobj, "test-sdk", TEST_SDK_DIR, TEST_SDK_JOB, kw, src);
}




            /***************************
             *      Local Methods
             ***************************/




/*****************************************************************
 *
 *****************************************************************/
PRIVATE int is_yuneta_agent22(pid_t pid)
{
    /*
     *  0 an agent22 runs with the pid, 1 nothing does, 2 something that is
     *  not an agent22 does: a zombie (its cmdline is empty) or another
     *  program; -1 cannot tell (errno). EPERM is an agent22 of another user
     *  as much as a stranger: its cmdline is readable, so it is read.
     */
    if(kill(pid, 0) < 0 && errno != EPERM) {
        return (errno == ESRCH)? 1 : -1;
    }
    char cmdline[1024];
    if(read_process_cmdline(cmdline, sizeof(cmdline), pid) < 0) {
        return (errno == ENOENT || errno == ESRCH)? 1 : -1;
    }
    if(strstr(cmdline, "yuneta_agent22 ")) {
        return 0;
    }
    return 2;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void remove_pid_file(void)
{
    unlink(pidfile);
}

/***************************************************************************
 *  A node that builds from source: the test of the packages' preinst
 ***************************************************************************/
PRIVATE BOOL node_builds_from_source(void)
{
    char kernel_dir[PATH_MAX];
    char git_path[PATH_MAX];
    if(!build_path(kernel_dir, sizeof(kernel_dir), YUNETAS_SOURCE_DIR, "kernel", NULL) ||
            !build_path(git_path, sizeof(git_path), YUNETAS_SOURCE_DIR, ".git", NULL)) {
        return FALSE;   // Error already logged
    }
    return is_directory(kernel_dir) && access(git_path, F_OK) == 0;
}

/***************************************************************************
 *  What a binary says of itself (`<path> --print-role`): a dict with its
 *  role and version, yours, or NULL (logged). `path` is one of the fixed
 *  paths of the agent, so it needs no quoting for the shell.
 ***************************************************************************/
PRIVATE json_t *binary_role_info(hgobj gobj, const char *path)
{
    char command[PATH_MAX + 32];
    if(snprintf(command, sizeof(command), "%s --print-role", path) >= (int)sizeof(command)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Path of the binary too long",
            "path",         "%s", path,
            NULL
        );
        return NULL;
    }

    gbuffer_t *gbuf = run_command_timeout(
        command,
        (int)gobj_read_integer_attr(gobj, "timeout_print_role")
    );
    if(!gbuf) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "The binary did not run",
            "command",      "%s", command,
            NULL
        );
        return NULL;
    }
    char *output = gbuffer_cur_rd_pointer(gbuf);
    char *p = output? strchr(output, '{') : NULL;
    if(!p) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "The binary does not say its role",
            "command",      "%s", command,
            "output",       "%s", output? output : "",
            NULL
        );
        gbuffer_decref(gbuf);
        return NULL;
    }
    json_t *jn_info = legalstring2json(p, TRUE);
    gbuffer_decref(gbuf);
    return jn_info;
}

/***************************************************************************
 *  Restart the main agent in its systemd unit, without waiting for it:
 *  0 queued, 1 it runs outside its unit (or there is no systemd), so it
 *  is not restarted, -1 the restart failed (logged).
 ***************************************************************************/
PRIVATE int restart_main_agent(hgobj gobj)
{
    long main_pid = main_agent_unit_pid(gobj);
    if(main_pid <= 0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_OPERATIONAL,
            "msg",          "%s", "The main agent runs outside its systemd unit: not restarted",
            "unit",         "%s", MAIN_AGENT_UNIT,
            NULL
        );
        return 1;
    }

    return queue_main_agent_restart(gobj);
}

/***************************************************************************
 *  Restart the unit of the main agent (a restart starts a unit that does
 *  not run), without waiting for it: 0 queued, -1 failed (logged)
 ***************************************************************************/
PRIVATE int queue_main_agent_restart(hgobj gobj)
{
    char *const argv[] = {
        "sudo", "-n", "systemctl", "restart", "--no-block", MAIN_AGENT_UNIT, NULL
    };
    int status = run_process2_timeout(
        "/usr/bin/sudo",
        argv,
        (int)gobj_read_integer_attr(gobj, "timeout_shell_command")
    );
    if(status < 0 || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "sudo -n systemctl restart FAILED",
            "unit",         "%s", MAIN_AGENT_UNIT,
            "status",       "%d", status,
            NULL
        );
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  The MainPID of the unit of the main agent (its watcher): 0 when the
 *  unit does not run it, or there is no systemctl
 ***************************************************************************/
PRIVATE long main_agent_unit_pid(hgobj gobj)
{
    gbuffer_t *gbuf = run_command_timeout(
        "systemctl show -p MainPID --value " MAIN_AGENT_UNIT " 2>/dev/null",
        (int)gobj_read_integer_attr(gobj, "timeout_shell_command")
    );
    if(!gbuf) {
        return 0;   // Error already logged
    }
    char *output = gbuffer_cur_rd_pointer(gbuf);
    long main_pid = output? strtol(output, NULL, 10) : 0;
    gbuffer_decref(gbuf);
    return main_pid;
}

/***************************************************************************
 *  Whether a main agent runs, in its unit or not: the pid that its worker
 *  wrote at its start, and that pid's cmdline
 ***************************************************************************/
PRIVATE BOOL main_agent_runs(void)
{
    FILE *file = fopen(MAIN_AGENT_PID_FILE, "r");
    if(!file) {
        return FALSE;
    }
    int pid = 0;
    int x = fscanf(file, "%d", &pid);
    fclose(file);
    if(x != 1 || pid <= 0) {
        return FALSE;
    }
    if(kill(pid, 0) < 0 && errno != EPERM) {
        return FALSE;
    }
    char cmdline[1024];
    if(read_process_cmdline(cmdline, sizeof(cmdline), pid) < 0) {
        return FALSE;
    }
    return strstr(cmdline, MAIN_AGENT " ")? TRUE : FALSE;
}

/***************************************************************************
 *  Copy the binary that the main agent runs (/proc/<MainPID>/exe of its
 *  unit, the watcher: it runs the image the worker runs) to
 *  `upgrade/running/yuneta_agent`, the name of its role. 0 with its path
 *  in `path`, or -1: no unit (a WARNING), or it cannot be copied (logged).
 *  The file on disk may be another binary already: a build replaces it
 *  while the agent runs.
 ***************************************************************************/
PRIVATE int copy_running_main_agent(hgobj gobj, char *path, size_t path_size)
{
    long main_pid = main_agent_unit_pid(gobj);
    if(main_pid <= 0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_OPERATIONAL,
            "msg",          "%s", "The main agent runs outside its systemd unit: the file on disk is kept, not the binary that runs",
            "unit",         "%s", MAIN_AGENT_UNIT,
            NULL
        );
        return -1;
    }

    char exe[64];
    snprintf(exe, sizeof(exe), "/proc/%ld/exe", main_pid);
    char running_dir[PATH_MAX];
    if(!build_path(running_dir, sizeof(running_dir), AGENT_UPGRADE_DIR, "running", NULL) ||
            !build_path(path, path_size, running_dir, MAIN_AGENT, NULL)) {
        return -1;  // Error already logged
    }
    if(!is_directory(running_dir) && mkrdir(running_dir, yuneta_xpermission()) < 0) {
        return -1;  // Error already logged
    }
    if(copyfile(exe, path, 0775, TRUE) < 0) {
        return -1;  // Error already logged
    }
    if(chmod(path, 0775) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "chmod() FAILED",
            "path",         "%s", path,
            "errno",        "%d", errno,
            "strerror",     "%s", strerror(errno),
            NULL
        );
        unlink(path);
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  The name of the package of `url`, in bf: its last part. NULL if the url
 *  is not https://, holds a blank, a quote, a backslash, a control or a
 *  non-ASCII character, or one of `[]{}` (curl reads them as a glob, one
 *  transfer per match; PACKAGE_PROGRAM refuses the same), or its
 *  last part is not the name of a .deb or a .rpm made of [A-Za-z0-9._+~-]
 *  (the script names the downloaded file so).
 ***************************************************************************/
PRIVATE const char *package_file_name(const char *url, char *bf, size_t bfsize)
{
    const char *https = "https://";
    if(empty_string(url) || strncmp(url, https, strlen(https)) != 0 || strlen(url) > 2048) {
        return NULL;
    }
    for(const char *c = url; *c; c++) {
        if((unsigned char)*c <= ' ' || (unsigned char)*c >= 0x7f ||
                *c == '\'' || *c == '"' || *c == '`' || *c == '\\' ||
                *c == '[' || *c == ']' || *c == '{' || *c == '}') {
            return NULL;
        }
    }
    const char *name = strrchr(url, '/');
    if(!name || !*(name + 1)) {
        return NULL;
    }
    name++;
    size_t len = strlen(name);
    if(len < 5 || len >= bfsize || name[0] == '.') {
        return NULL;
    }
    for(const char *c = name; *c; c++) {
        BOOL ok = (*c >= '0' && *c <= '9') || (*c >= 'a' && *c <= 'z') ||
            (*c >= 'A' && *c <= 'Z') || *c == '.' || *c == '_' || *c == '+' ||
            *c == '~' || *c == '-';
        if(!ok) {
            return NULL;
        }
    }
    if(strcmp(name + len - 4, ".deb") != 0 && strcmp(name + len - 4, ".rpm") != 0) {
        return NULL;
    }
    memcpy(bf, name, len + 1);
    return bf;
}

/***************************************************************************
 *  Whether install_package_hosts takes the host of `url` (one that
 *  package_file_name() took): one of its names, in any case, or any host
 *  when the list is empty. The host goes to `host`, empty when the url has
 *  none (or it does not fit): refused then by a list with names. It is the
 *  one that curl connects to: what follows the last '@' of the authority,
 *  with no port, so https://github.com@example.com/ is example.com.
 ***************************************************************************/
PRIVATE BOOL package_host_allowed(hgobj gobj, const char *url, char *host, size_t host_size)
{
    host[0] = 0;
    const char *authority = url + strlen("https://");
    size_t len = strcspn(authority, "/?#");
    const char *at = memrchr(authority, '@', len);
    if(at) {
        len -= (size_t)(at + 1 - authority);
        authority = at + 1;
    }
    const char *colon = memchr(authority, ':', len);
    if(colon) {
        len = (size_t)(colon - authority);
    }
    if(len > 0 && len < host_size) {
        memcpy(host, authority, len);
        host[len] = 0;
    }

    json_t *jn_hosts = gobj_read_json_attr(gobj, "install_package_hosts");
    if(json_array_size(jn_hosts) == 0) {
        return TRUE;
    }
    int idx; json_t *jn_host;
    json_array_foreach(jn_hosts, idx, jn_host) {
        const char *allowed = json_string_value(jn_host);
        if(!empty_string(allowed) && strcasecmp(allowed, host) == 0) {
            return TRUE;
        }
    }
    return FALSE;
}

/***************************************************************************
 *  Write `text` as the file `name` in `dir`, with `mode`: 0, or -1 logged
 ***************************************************************************/
PRIVATE int write_small_file(hgobj gobj, const char *dir, const char *name, const char *text, int mode)
{
    char path[PATH_MAX];
    if(!build_path(path, sizeof(path), dir, name, NULL)) {
        return -1;  // Error already logged
    }
    size_t len = strlen(text);
    gbuffer_t *gbuf = gbuffer_create(len + 1, len + 1);
    if(!gbuf) {
        return -1;  // Error already logged
    }
    gbuffer_append(gbuf, (void *)text, len);
    if(gbuf2file(gobj, gbuf, path, mode, TRUE) < 0) {
        return -1;  // Error already logged
    }
    if(chmod(path, (mode_t)mode) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "chmod() FAILED",
            "path",         "%s", path,
            "errno",        "%d", errno,
            "strerror",     "%s", strerror(errno),
            NULL
        );
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  The first line of the file `name` in `dir`, in bf (without its end of
 *  line): its length, or -1 (bf empty). A file that is not there is no
 *  error: no install wrote it yet. Any other failure is logged.
 ***************************************************************************/
PRIVATE int read_small_file(hgobj gobj, const char *dir, const char *name, char *bf, size_t bfsize)
{
    bf[0] = 0;
    char path[PATH_MAX];
    if(!build_path(path, sizeof(path), dir, name, NULL)) {
        return -1;  // Error already logged
    }
    FILE *file = fopen(path, "r");
    if(!file) {
        if(errno != ENOENT) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "fopen() FAILED",
                "path",         "%s", path,
                "errno",        "%d", errno,
                "strerror",     "%s", strerror(errno),
                NULL
            );
        }
        return -1;
    }
    if(!fgets(bf, (int)bfsize, file)) {
        bf[0] = 0;
    }
    fclose(file);
    size_t len = strlen(bf);
    while(len > 0 && (bf[len-1] == '\n' || bf[len-1] == '\r')) {
        bf[--len] = 0;
    }
    return (int)len;
}

/***************************************************************************
 *  The lines of what `command` writes (run by sh -c), as a list of strings:
 *  yours, never NULL (empty when it wrote nothing, did not run, or was
 *  killed at `timeout_ms`, logged; 0: no limit).
 *
 *  The exit keeps the shell as the parent of the command: the shell is a
 *  process of the agent, that the kill ends. A program of root (sudo)
 *  cannot be killed by the agent: it ends by itself, and nobody waits.
 ***************************************************************************/
PRIVATE json_t *command_output_lines(const char *command, json_int_t timeout_ms)
{
    json_t *jn_lines = json_array();
    char line[PATH_MAX + 256];
    if(snprintf(line, sizeof(line), "%s; exit $?", command) >= (int)sizeof(line)) {
        gobj_log_error(0, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Command too long, not run",
            "command",      "%.256s", command,
            NULL
        );
        return jn_lines;
    }
    gbuffer_t *gbuf = run_command_timeout(line, (int)timeout_ms);
    if(!gbuf) {
        return jn_lines;    // Error already logged
    }
    char *output = gbuffer_cur_rd_pointer(gbuf);
    char *save = NULL;
    for(char *line = output? strtok_r(output, "\n", &save) : NULL; line; line = strtok_r(NULL, "\n", &save)) {
        json_t *jn_line = json_string(line);
        if(jn_line) {
            json_array_append_new(jn_lines, jn_line);
        }
    }
    gbuffer_decref(gbuf);
    return jn_lines;
}

/***************************************************************************
 *  The answer of a refused command, with a reason that a program can read
 *  in its data ({"reason": ...}): the comment is for a person, and its
 *  text can change
 ***************************************************************************/
PRIVATE json_t *refuse_command(hgobj gobj, const char *reason, json_t *jn_comment, json_t *kw)
{
    return msg_iev_build_response(
        gobj,
        -1,
        jn_comment,
        0,
        json_pack("{s:s}", "reason", reason),
        kw  // owned
    );
}

/***************************************************************************
 *  A development machine gives no packages to a deploy center
 ***************************************************************************/
PRIVATE json_t *refuse_development_machine(hgobj gobj, json_t *kw)
{
    return refuse_command(gobj, "development-machine",
        json_sprintf(
            "%s: this node is a development machine (development_machine of agent22): "
            "it gives no packages",
            gobj_yuno_role_plus_name()
        ),
        kw  // owned
    );
}

/***************************************************************************
 *  A read refused busy (read-built-package, read-file-chunk,
 *  list-directory): one WARNING a window of BUILT_PACKAGE_BUSY_LOG_MS,
 *  naming the command that ends the quiet window, with the busy refusals of
 *  the three counted since the last one, not one per request
 ***************************************************************************/
PRIVATE void say_read_busy(hgobj gobj, const char *cmd, json_int_t tx_bytes)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->read_busy_refused++;
    if(priv->t_read_busy_log && !test_msectimer(priv->t_read_busy_log)) {
        return;     // counted: said with the next WARNING
    }
    char msg[256];
    snprintf(msg, sizeof(msg),
        "%s refused (busy): the link holds an answer not taken yet, send one request at a time", cmd);
    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PROTOCOL,
        "msg",          "%s", msg,
        "tx_bytes",     "%ld", (long)tx_bytes,
        "refused",      "%ld", (long)priv->read_busy_refused,
        NULL
    );
    priv->read_busy_refused = 0;
    priv->t_read_busy_log = start_msectimer(BUILT_PACKAGE_BUSY_LOG_MS);
}

/***************************************************************************
 *  A path of list-directory or read-file-chunk that cannot be used, with
 *  the reason a program reads: not-found, no-access, not-a-directory, or
 *  failed. A failure that is not one of the first three (an I/O error) is
 *  a WARNING too: the operator asked for a path, the cause is the node's.
 ***************************************************************************/
PRIVATE json_t *refuse_path(hgobj gobj, const char *path, int err, json_t *kw)
{
    const char *reason = "failed";
    if(err == ENOENT) {
        reason = "not-found";
    } else if(err == EACCES || err == EPERM) {
        reason = "no-access";
    } else if(err == ENOTDIR) {
        reason = "not-a-directory";
    } else if(err == ELOOP || err == ENAMETOOLONG) {
        reason = "bad-parameter";
    }
    if(strcmp(reason, "failed") == 0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "A path of the file browser cannot be read",
            "path",         "%s", path,
            "errno",        "%d", err,
            "strerror",     "%s", strerror(err),
            NULL
        );
    }
    return refuse_command(gobj, reason,
        json_sprintf("%s: '%s': %s", gobj_yuno_role_plus_name(), path, strerror(err)),
        kw  // owned
    );
}

/***************************************************************************
 *  A name of the filesystem as a json string. A name is bytes and a json
 *  string is UTF-8: a name that is not UTF-8 is given with each byte over
 *  0x7f as '?', and `replaced` says so.
 ***************************************************************************/
PRIVATE json_t *fs_name_to_json(const char *name, BOOL *replaced)
{
    json_t *jn = json_string(name);
    if(jn) {
        return jn;
    }
    char bf[PATH_MAX];
    snprintf(bf, sizeof(bf), "%s", name);
    for(char *p = bf; *p; p++) {
        if((unsigned char)*p > 0x7f) {
            *p = '?';
        }
    }
    if(replaced) {
        *replaced = TRUE;
    }
    return json_string(bf);
}

/***************************************************************************
 *  The type of an entry, as list-directory names it
 ***************************************************************************/
PRIVATE const char *fs_type_name(mode_t mode)
{
    if(S_ISDIR(mode)) {
        return "directory";
    }
    if(S_ISREG(mode)) {
        return "file";
    }
    if(S_ISLNK(mode)) {
        return "link";
    }
    if(S_ISFIFO(mode)) {
        return "fifo";
    }
    if(S_ISSOCK(mode)) {
        return "socket";
    }
    if(S_ISCHR(mode)) {
        return "char-device";
    }
    if(S_ISBLK(mode)) {
        return "block-device";
    }
    return "unknown";
}

/***************************************************************************
 *  The name of a uid or a gid, "" when there is none, looked up once per
 *  listing: `ids` keeps them ("u<uid>", "g<gid>")
 ***************************************************************************/
PRIVATE const char *fs_id_name(json_t *ids, BOOL is_group, unsigned long id)
{
    char key[32];
    snprintf(key, sizeof(key), "%c%lu", is_group? 'g' : 'u', id);
    json_t *jn = json_object_get(ids, key);
    if(!jn) {
        const char *name = NULL;
        if(is_group) {
            struct group *gr = yuneta_getgrgid((gid_t)id);
            name = gr? gr->gr_name : NULL;
        } else {
            struct passwd *pw = yuneta_getpwuid((uid_t)id);
            name = pw? pw->pw_name : NULL;
        }
        jn = fs_name_to_json(name? name : "", NULL);
        if(!jn) {
            return "";
        }
        json_object_set_new(ids, key, jn);
    }
    return json_string_value(jn);
}

/***************************************************************************
 *  One entry of list-directory: what lstat() says of `dir`/`name`, and of a
 *  link, its target and what that is
 ***************************************************************************/
PRIVATE json_t *directory_entry(const char *dir, const char *name, json_t *ids)
{
    json_t *jn_entry = json_object();
    BOOL replaced = FALSE;
    json_object_set_new(jn_entry, "name", fs_name_to_json(name, &replaced));
    if(replaced) {
        json_object_set_new(jn_entry, "name_not_utf8", json_true());
    }

    char path[PATH_MAX];
    if(!build_path(path, sizeof(path), dir, name, NULL)) {
        json_object_set_new(jn_entry, "type", json_string("unknown"));  // Error already logged
        json_object_set_new(jn_entry, "error", json_string(strerror(ENAMETOOLONG)));
        return jn_entry;
    }
    struct stat st;
    if(lstat(path, &st) < 0) {
        json_object_set_new(jn_entry, "type", json_string("unknown"));
        json_object_set_new(jn_entry, "error", json_string(strerror(errno)));
        return jn_entry;
    }
    char mode[16];
    snprintf(mode, sizeof(mode), "%04o", (unsigned int)(st.st_mode & 07777));
    json_object_set_new(jn_entry, "type", json_string(fs_type_name(st.st_mode)));
    json_object_set_new(jn_entry, "size", json_integer((json_int_t)st.st_size));
    json_object_set_new(jn_entry, "mtime", json_integer((json_int_t)st.st_mtime));
    json_object_set_new(jn_entry, "mode", json_string(mode));
    json_object_set_new(jn_entry, "uid", json_integer((json_int_t)st.st_uid));
    json_object_set_new(jn_entry, "gid", json_integer((json_int_t)st.st_gid));
    json_object_set_new(jn_entry, "owner", json_string(fs_id_name(ids, FALSE, (unsigned long)st.st_uid)));
    json_object_set_new(jn_entry, "group", json_string(fs_id_name(ids, TRUE, (unsigned long)st.st_gid)));

    if(S_ISLNK(st.st_mode)) {
        char target[PATH_MAX];
        ssize_t len = readlink(path, target, sizeof(target) - 1);
        if(len >= 0) {
            target[len] = 0;
            json_object_set_new(jn_entry, "target", fs_name_to_json(target, NULL));
        }
        struct stat target_st;
        json_object_set_new(jn_entry, "target_type", json_string(
            stat(path, &target_st) == 0? fs_type_name(target_st.st_mode) : "broken"
        ));
    }
    return jn_entry;
}

/***************************************************************************
 *  qsort() of the names of list-directory
 ***************************************************************************/
PRIVATE int compare_names(const void *a, const void *b)
{
    return strcmp(*(char * const *)a, *(char * const *)b);
}

/***************************************************************************
 *  Insert `jn_item` (owned) in a list of files, newest first. `jn_times`
 *  goes with the list and keeps the mtimes in nanoseconds: the "mtime" of
 *  an item has only the seconds, and two files can be of the same second.
 ***************************************************************************/
PRIVATE void insert_newest_first(
    json_t *jn_list,
    json_t *jn_times,
    json_t *jn_item,    // owned
    const struct stat *st
)
{
    json_int_t t = (json_int_t)st->st_mtim.tv_sec * 1000000000 + st->st_mtim.tv_nsec;
    size_t idx = 0;
    while(idx < json_array_size(jn_times) &&
            json_integer_value(json_array_get(jn_times, idx)) >= t) {
        idx++;
    }
    json_array_insert_new(jn_times, idx, json_integer(t));
    json_array_insert_new(jn_list, idx, jn_item);
}

/***************************************************************************
 *  A release tag: digits and dots, starting and ending with a digit, no
 *  "..", 32 bytes at most (7.32.10)
 ***************************************************************************/
PRIVATE BOOL tag_names_a_release(const char *tag)
{
    size_t len = strlen(tag);
    if(len == 0 || len > 32 || tag[0] == '.' || tag[len-1] == '.' || strstr(tag, "..")) {
        return FALSE;
    }
    for(size_t i = 0; i < len; i++) {
        if(!((tag[i] >= '0' && tag[i] <= '9') || tag[i] == '.')) {
            return FALSE;
        }
    }
    return TRUE;
}

/***************************************************************************
 *  The status of the last build-package job, from the `status` its job
 *  rewrites at each step (key=value lines), and the pid that agent22
 *  wrote when it started it: {"state": "idle"} when none ran. A job that
 *  says running, holds no lock and whose pid runs no job died: its state
 *  is "failed", reason "job-lost".
 ***************************************************************************/
PRIVATE json_t *read_build_package_status(hgobj gobj)
{
    static const char *text_keys[] = {
        "job_id", "tag", "state", "step_name", "reason", "started_at", "ended_at", "package",
        "cli_version", "tag_cli_version", "failed_part", "error_line", NULL
    };
    static const char *number_keys[] = {"jobs", "step", "exit_code", NULL};

    json_t *jn_status = json_object();
    char path[PATH_MAX];
    if(!build_path(path, sizeof(path), BUILD_PACKAGE_DIR, "status", NULL)) {
        json_object_set_new(jn_status, "state", json_string("idle"));
        return jn_status;   // Error already logged
    }
    int fd = open(path, O_RDONLY|O_NOFOLLOW|O_CLOEXEC);
    if(fd < 0) {
        if(errno != ENOENT) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot open the status of build-package",
                "path",         "%s", path,
                "errno",        "%d", errno,
                "strerror",     "%s", strerror(errno),
                NULL
            );
        }
        json_object_set_new(jn_status, "state", json_string("idle"));
        return jn_status;
    }
    char bf[BUILD_PACKAGE_STATUS_MAX];
    ssize_t n = read(fd, bf, sizeof(bf) - 1);
    if(n < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot read the status of build-package",
            "path",         "%s", path,
            "errno",        "%d", errno,
            "strerror",     "%s", strerror(errno),
            NULL
        );
        n = 0;
    }
    close(fd);
    bf[n] = 0;

    char *save = NULL;
    for(char *line = strtok_r(bf, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        char *eq = strchr(line, '=');
        if(!eq) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "A line of the status of build-package is not key=value: ignored",
                "line",         "%.64s", line,
                NULL
            );
            continue;
        }
        *eq = 0;
        const char *key = line;
        const char *value = eq + 1;
        BOOL printable = TRUE;
        for(const char *c = value; *c; c++) {
            if(*c < 0x20 || *c > 0x7e) {
                printable = FALSE;
                break;
            }
        }
        if(!printable) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "A value of the status of build-package is not printable ascii: ignored",
                "key",          "%.32s", key,
                NULL
            );
            continue;
        }
        BOOL known = FALSE;
        for(int i = 0; text_keys[i]; i++) {
            if(strcmp(key, text_keys[i]) == 0) {
                json_object_set_new(jn_status, key, json_string(value));
                known = TRUE;
                break;
            }
        }
        if(strcmp(key, "projects_failed") == 0) {
            json_object_set_new(jn_status, key, failed_projects_to_json(value));
            known = TRUE;
        }
        for(int i = 0; !known && number_keys[i]; i++) {
            if(strcmp(key, number_keys[i]) == 0) {
                char *end = NULL;
                long long number = strtoll(value, &end, 10);
                json_object_set_new(jn_status, key,
                    (*value && end && *end == 0)? json_integer(number) : json_null()
                );
                known = TRUE;
            }
        }
        if(!known) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "An unknown key in the status of build-package: ignored",
                "key",          "%.32s", key,
                NULL
            );
        }
    }

    char pid_text[32];
    if(read_small_file(gobj, BUILD_PACKAGE_DIR, "pid", pid_text, sizeof(pid_text)) > 0) {
        json_object_set_new(jn_status, "pid", json_integer(atoi(pid_text)));
    }

    const char *state = kw_get_str(gobj, jn_status, "state", "", 0);
    if(empty_string(state)) {
        json_object_set_new(jn_status, "state", json_string("failed"));
        json_object_set_new(jn_status, "reason", json_string("job-lost"));
    } else if(strcmp(state, "running") == 0) {
        if(job_lock_held(gobj, BUILD_PACKAGE_DIR) == 0 &&
                !job_alive(gobj, BUILD_PACKAGE_DIR, BUILD_PACKAGE_JOB)) {
            json_object_set_new(jn_status, "state", json_string("failed"));
            json_object_set_new(jn_status, "reason", json_string("job-lost"));
        }
    }
    return jn_status;
}

/***************************************************************************
 *  Whether the job of `dir` (build-package, check-projects) holds its lock
 *  (it holds it while it runs): 1 held, 0 free (or no lock file), -1 cannot
 *  tell (logged). The lock is taken here for an instant only: a job that
 *  starts meanwhile waits for it (30 s).
 ***************************************************************************/
PRIVATE int job_lock_held(hgobj gobj, const char *dir)
{
    char path[PATH_MAX];
    if(!build_path(path, sizeof(path), dir, "lock", NULL)) {
        return -1;  // Error already logged
    }
    int fd = open(path, O_RDONLY|O_NOFOLLOW|O_CLOEXEC);
    if(fd < 0) {
        if(errno == ENOENT) {
            return 0;
        }
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot open the lock of a job",
            "path",         "%s", path,
            "errno",        "%d", errno,
            "strerror",     "%s", strerror(errno),
            NULL
        );
        return -1;
    }
    int held = 0;
    if(flock(fd, LOCK_EX|LOCK_NB) < 0) {
        if(errno == EWOULDBLOCK) {
            held = 1;
        } else {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "flock() FAILED on the lock of a job",
                "path",         "%s", path,
                "errno",        "%d", errno,
                "strerror",     "%s", strerror(errno),
                NULL
            );
            held = -1;
        }
    }
    close(fd);  // a lock taken here goes with it
    return held;
}

/***************************************************************************
 *  Whether the pid that agent22 wrote when it started the job runs the
 *  job: a job that has not taken its lock yet (the instant after its
 *  start). After a reboot the pid can be another process: its cmdline
 *  tells.
 ***************************************************************************/
PRIVATE BOOL job_alive(hgobj gobj, const char *dir, const char *job)
{
    char pid_text[32];
    if(read_small_file(gobj, dir, "pid", pid_text, sizeof(pid_text)) <= 0) {
        return FALSE;   // no job started, or it never got its pid
    }
    pid_t pid = (pid_t)atoi(pid_text);
    if(pid <= 0) {
        return FALSE;
    }
    if(kill(pid, 0) < 0 && errno != EPERM) {
        return FALSE;
    }
    char cmdline[1024];
    if(read_process_cmdline(cmdline, sizeof(cmdline), pid) < 0) {
        return FALSE;
    }
    return strstr(cmdline, job)? TRUE : FALSE;
}

/***************************************************************************
 *  The projects_failed of the status of build-package, `<name>:<reason>`
 *  with a blank between two, as [{"name", "reason"}]
 ***************************************************************************/
PRIVATE json_t *failed_projects_to_json(const char *text)
{
    json_t *jn_projects = json_array();
    const char *p = text;
    while(*p) {
        size_t len = strcspn(p, " ");
        const char *colon = memchr(p, ':', len);
        if(colon) {
            json_array_append_new(jn_projects, json_pack("{s:s%, s:s%}",
                "name", p, (size_t)(colon - p),
                "reason", colon + 1, len - (size_t)(colon + 1 - p)
            ));
        }
        p += len;
        while(*p == ' ') {
            p++;
        }
    }
    return jn_projects;
}

/***************************************************************************
 *  The status of the last job of `dir` whose `status` is a json that the
 *  job writes whole at each step (check-projects, build-projects,
 *  test-sdk), with the pid that agent22 wrote when it started it. NULL when
 *  none ran. A job that says running, holds no lock and whose pid runs no
 *  job died: failed, reason job-lost.
 ***************************************************************************/
PRIVATE json_t *read_job_status(hgobj gobj, const char *dir, const char *job)
{
    json_t *jn_status = load_json_from_file(gobj, dir, "status", 0);
    if(!jn_status) {
        return NULL;    // No job ran, or error already logged
    }

    if(strcmp(kw_get_str(gobj, jn_status, "state", "", 0), "running") == 0 &&
            job_lock_held(gobj, dir) == 0 && !job_alive(gobj, dir, job)) {
        /*
         *  A job that ended between the read of its status and the look at
         *  its lock wrote its last status before: read it again
         */
        json_t *jn_last = load_json_from_file(gobj, dir, "status", 0);
        if(jn_last) {
            JSON_DECREF(jn_status)
            jn_status = jn_last;
        }
        if(strcmp(kw_get_str(gobj, jn_status, "state", "", 0), "running") == 0) {
            json_object_set_new(jn_status, "state", json_string("failed"));
            json_object_set_new(jn_status, "reason", json_string("job-lost"));
        }
    }

    char pid_text[32];
    if(read_small_file(gobj, dir, "pid", pid_text, sizeof(pid_text)) > 0) {
        json_object_set_new(jn_status, "pid", json_integer(atoi(pid_text)));
    }
    return jn_status;
}

/***************************************************************************
 *  The status of the last check-projects job, {"state": "idle"} when none
 *  ran
 ***************************************************************************/
PRIVATE json_t *read_check_projects_status(hgobj gobj)
{
    json_t *jn_status = read_job_status(gobj, CHECK_PROJECTS_DIR, CHECK_PROJECTS_JOB);
    if(!jn_status) {
        return json_pack("{s:s, s:[]}", "state", "idle", "projects");
    }
    return jn_status;
}

/***************************************************************************
 *  The command whose job runs now, or NULL. Not `except`: build-package and
 *  check-projects can run at once, as they always could. The jobs of
 *  build-projects and test-sdk run alone.
 ***************************************************************************/
PRIVATE const char *job_that_runs(hgobj gobj, const char *except)
{
    static const struct {
        const char *name;
        const char *dir;
        const char *job;
    } jobs[] = {
        {"build-projects",  BUILD_PROJECTS_DIR, BUILD_PROJECTS_JOB},
        {"test-sdk",        TEST_SDK_DIR,       TEST_SDK_JOB},
        {"check-projects",  CHECK_PROJECTS_DIR, CHECK_PROJECTS_JOB},
        {0}
    };

    if(strcmp(except, "build-package") != 0 && build_package_runs(gobj)) {
        return "build-package";
    }
    for(int i = 0; jobs[i].name; i++) {
        if(strcmp(except, jobs[i].name) == 0) {
            continue;
        }
        json_t *jn_status = read_job_status(gobj, jobs[i].dir, jobs[i].job);
        BOOL runs = (jn_status &&
            strcmp(kw_get_str(gobj, jn_status, "state", "", 0), "running") == 0)? TRUE : FALSE;
        JSON_DECREF(jn_status)
        if(runs) {
            return jobs[i].name;
        }
    }
    return NULL;
}

/***************************************************************************
 *  Whether a test-sdk job is before its tests: its `make install` can write
 *  the agents on disk
 ***************************************************************************/
PRIVATE BOOL test_sdk_builds(hgobj gobj)
{
    json_t *jn_status = read_job_status(gobj, TEST_SDK_DIR, TEST_SDK_JOB);
    BOOL builds = (jn_status &&
        strcmp(kw_get_str(gobj, jn_status, "state", "", 0), "running") == 0 &&
        strcmp(kw_get_str(gobj, jn_status, "step", "", 0), "test") != 0)? TRUE : FALSE;
    JSON_DECREF(jn_status)
    return builds;
}

/***************************************************************************
 *  Whether a build-package job runs (it replaces the agents on disk)
 ***************************************************************************/
PRIVATE BOOL build_package_runs(hgobj gobj)
{
    json_t *jn_status = read_build_package_status(gobj);
    BOOL runs = strcmp(kw_get_str(gobj, jn_status, "state", "", 0), "running") == 0? TRUE : FALSE;
    JSON_DECREF(jn_status)
    return runs;
}

/***************************************************************************
 *  The refusal of a command while a job runs: data.job is the command that
 *  started it
 ***************************************************************************/
PRIVATE json_t *refuse_busy(hgobj gobj, const char *job, json_t *kw)
{
    return msg_iev_build_response(
        gobj,
        -1,
        json_sprintf("%s: a %s job runs: %s-status says how it goes",
            gobj_yuno_role_plus_name(), job, job),
        0,
        json_pack("{s:s, s:s}", "reason", "busy", "job", job),
        kw  // owned
    );
}

/***************************************************************************
 *  What the commands of build-projects and test-sdk check first: the
 *  permission, and that the node builds from source and is no development
 *  machine. The refusal (kw consumed), or NULL (kw untouched).
 ***************************************************************************/
PRIVATE json_t *refuse_not_source_node(hgobj gobj, const char *permission, json_t *kw, hgobj src)
{
    if(!gobj_user_has_authz(gobj, permission, kw_incref(kw), src)) {
        return refuse_command(gobj, "no-permission",
            json_sprintf("%s: No permission to '%s' in service '%s'",
                gobj_yuno_role_plus_name(), permission, gobj_name(gobj)),
            kw  // owned
        );
    }
    if(gobj_read_bool_attr(gobj, "development_machine")) {
        return refuse_command(gobj, "development-machine",
            json_sprintf(
                "%s: this node is a development machine (development_machine of agent22): "
                "it does no work for a deploy center",
                gobj_yuno_role_plus_name()
            ),
            kw  // owned
        );
    }
    if(!node_builds_from_source()) {
        return refuse_command(gobj, "package-node",
            json_sprintf("%s: this node runs from a package (no sources in %s)",
                gobj_yuno_role_plus_name(), YUNETAS_SOURCE_DIR),
            kw  // owned
        );
    }
    return NULL;
}

/***************************************************************************
 *  The jobs of make of a job: the ones asked, and never more than
 *  build_jobs, or than the cores when build_jobs is 0. With none asked,
 *  build_jobs, or the cores over `divisor`.
 ***************************************************************************/
PRIVATE int jobs_of_job(hgobj gobj, int asked, int divisor)
{
    int build_jobs = (int)gobj_read_integer_attr(gobj, "build_jobs");
    int cores = (int)sysconf(_SC_NPROCESSORS_ONLN);
    if(cores < 1) {
        cores = 1;
    }
    int max_jobs = build_jobs > 0? build_jobs : cores;
    if(asked > 0) {
        return asked < max_jobs? asked : max_jobs;
    }
    int jobs = build_jobs > 0? build_jobs : cores / divisor;
    return jobs > 0? jobs : 1;
}

/***************************************************************************
 *  Start source_node_job.py as the job `name` (build-projects, test-sdk):
 *  its files in `dir`, then the daemon. `jn_status` has the fields of its
 *  own of the first status: the ones of every job are added here. The pid,
 *  and the id of the job in `job_id`, or -1 (logged).
 ***************************************************************************/
PRIVATE pid_t start_source_node_job(
    hgobj gobj,
    const char *name,
    const char *dir,
    const char *job,
    json_t *jn_request, // owned
    json_t *jn_status,  // owned
    char *job_id,
    size_t job_id_size
)
{
    if(!is_directory(dir) && mkrdir(dir, yuneta_xpermission()) < 0) {
        // Error already logged
        JSON_DECREF(jn_request)
        JSON_DECREF(jn_status)
        return -1;
    }

    time_t now = time(NULL);
    struct tm tm;
    gmtime_r(&now, &tm);
    char started_at[32];
    strftime(job_id, job_id_size, "%Y%m%dT%H%M%SZ", &tm);
    strftime(started_at, sizeof(started_at), "%Y-%m-%dT%H:%M:%SZ", &tm);

    json_object_set_new(jn_status, "job_id", json_string(job_id));
    json_object_set_new(jn_status, "state", json_string("running"));
    json_object_set_new(jn_status, "reason", json_string(""));
    json_object_set_new(jn_status, "detail", json_string(""));
    json_object_set_new(jn_status, "started_at", json_string(started_at));
    json_object_set_new(jn_status, "ended_at", json_string(""));

    char *request = json2uglystr(jn_request);
    char *status = json2uglystr(jn_status);
    char log_head[NAME_MAX];
    snprintf(log_head, sizeof(log_head), "%s job %s asked at %s\n", name, job_id, started_at);

    /*
     *  The pid of the last job goes first: a status that says running with
     *  the pid 0 is a job that did not start
     */
    int ret = 0;
    if(!request || !status ||
            write_small_file(gobj, dir, "pid", "0\n", 0644) < 0 ||
            write_small_file(gobj, dir, "job.py", source_node_job_py, 0600) < 0 ||
            write_small_file(gobj, dir, "request", request, 0600) < 0 ||
            write_small_file(gobj, dir, "job.log", log_head, 0640) < 0 ||
            write_small_file(gobj, dir, "status", status, 0644) < 0) {
        ret = -1;   // Error already logged
    }
    GBMEM_FREE(request);
    GBMEM_FREE(status);
    JSON_DECREF(jn_request)
    JSON_DECREF(jn_status)
    if(ret < 0) {
        return -1;
    }

    pid_t pid = launch_daemon(TRUE, "/usr/bin/python3", "-I", job, name, NULL);
    if(pid <= 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "launch_daemon() FAILED: the job did not start",
            "job",          "%s", job,
            "errno",        "%d", errno,
            "strerror",     "%s", strerror(errno),
            NULL
        );
        return -1;  // The status that is left, running with no job, is read as job-lost
    }
    char pid_text[32];
    snprintf(pid_text, sizeof(pid_text), "%d\n", (int)pid);
    write_small_file(gobj, dir, "pid", pid_text, 0644);  // a failure is logged

    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_OPERATIONAL,
        "msg",          "%s", "A job of this node started",
        "job",          "%s", name,
        "job_id",       "%s", job_id,
        "pid",          "%d", (int)pid,
        NULL
    );
    return pid;
}

/***************************************************************************
 *  Ask the job `name` (build-projects, test-sdk) to stop: a SIGTERM to its
 *  process, that ends what it launched and writes its last status (failed,
 *  stopped). The signal goes only to a process that runs that job, and only
 *  when it holds its lock: before, the job is not ready to take it, and the
 *  signal would leave it with no last status. It answers at once.
 ***************************************************************************/
PRIVATE json_t *stop_source_node_job(
    hgobj gobj,
    const char *name,
    const char *dir,
    const char *job,
    json_t *kw,         // owned
    hgobj src
)
{
    json_t *jn_refused = refuse_not_source_node(gobj, "build-packages", kw, src);
    if(jn_refused) {
        return jn_refused;  // kw consumed
    }

    char pid_text[32];
    if(!job_alive(gobj, dir, job) ||
            read_small_file(gobj, dir, "pid", pid_text, sizeof(pid_text)) <= 0) {
        return refuse_command(gobj, "not-running",
            json_sprintf("%s: no %s job runs", gobj_yuno_role_plus_name(), name),
            kw  // owned
        );
    }
    if(job_lock_held(gobj, dir) == 0) {
        return refuse_command(gobj, "starting",
            json_sprintf("%s: the %s job is starting: send %s-stop again",
                gobj_yuno_role_plus_name(), name, name),
            kw  // owned
        );
    }

    pid_t pid = (pid_t)atoi(pid_text);
    if(kill(pid, SIGTERM) < 0) {
        if(errno == ESRCH) {
            return refuse_command(gobj, "not-running",
                json_sprintf("%s: the %s job ended now", gobj_yuno_role_plus_name(), name),
                kw  // owned
            );
        }
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "kill() FAILED: the job is not stopped",
            "job",          "%s", name,
            "pid",          "%d", (int)pid,
            "errno",        "%d", errno,
            "strerror",     "%s", strerror(errno),
            NULL
        );
        return refuse_command(gobj, "stop-failed",
            json_sprintf("%s: cannot stop the %s job: see the log", gobj_yuno_role_plus_name(), name),
            kw  // owned
        );
    }

    json_t *jn_status = read_job_status(gobj, dir, job);
    json_t *jn_data = json_pack("{s:s, s:i, s:s}",
        "job_id", kw_get_str(gobj, jn_status, "job_id", "", 0),
        "pid", (int)pid,
        "state", "running"
    );
    JSON_DECREF(jn_status)
    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_OPERATIONAL,
        "msg",          "%s", "A job of this node was asked to stop",
        "job",          "%s", name,
        "job_id",       "%s", kw_get_str(gobj, jn_data, "job_id", "", 0),
        "pid",          "%d", (int)pid,
        NULL
    );
    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: the %s job %s is asked to stop: %s-status says when it ended",
            gobj_yuno_role_plus_name(), name, kw_get_str(gobj, jn_data, "job_id", "", 0), name),
        0,
        jn_data, // owned
        kw  // owned
    );
}

/***************************************************************************
 *  The names of the projects registered on this node, in the order of the
 *  registry of the yunetas CLI (~/.yuneta/projects.json of the user of the
 *  agents): empty when there is no registry, NULL when it cannot be read
 *  (logged)
 ***************************************************************************/
PRIVATE json_t *registered_projects(hgobj gobj)
{
    struct passwd *pw = yuneta_getpwuid(getuid());
    if(!pw || empty_string(pw->pw_dir)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "The user of the agents has no home directory",
            "uid",          "%d", (int)getuid(),
            NULL
        );
        return NULL;
    }
    char dir[PATH_MAX];
    char path[PATH_MAX];
    if(!build_path(dir, sizeof(dir), pw->pw_dir, ".yuneta", NULL) ||
            !build_path(path, sizeof(path), dir, "projects.json", NULL)) {
        return NULL;    // Error already logged
    }
    if(access(path, F_OK) < 0 && errno == ENOENT) {
        return json_array();
    }

    json_t *jn_registry = load_json_from_file(gobj, dir, "projects.json", 0);
    json_t *jn_list = json_object_get(jn_registry, "projects");
    json_t *jn_names = json_is_array(jn_list)? json_array() : NULL;
    int idx;
    json_t *jn_project;
    json_array_foreach(jn_list, idx, jn_project) {
        json_t *jn_name = json_object_get(jn_project, "name");
        if(!json_is_string(jn_name) || !json_is_string(json_object_get(jn_project, "path"))) {
            JSON_DECREF(jn_names)
            break;
        }
        json_array_append(jn_names, jn_name);
    }
    if(!jn_names) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "The registry of projects is not {\"projects\": [{\"name\", \"path\"}]}",
            "path",         "%s", path,
            NULL
        );
    }
    JSON_DECREF(jn_registry)
    return jn_names;
}

/***************************************************************************
 *  Whether a name can be one piece of a path of the copies of
 *  build-projects: letters, digits and ._+-, the first one a letter or a
 *  digit (SAFE_NAME of the job)
 ***************************************************************************/
PRIVATE BOOL is_plain_name(const char *name)
{
    size_t len = strlen(name);
    if(len == 0 || len > NAME_MAX) {
        return FALSE;
    }
    for(size_t i = 0; i < len; i++) {
        char c = name[i];
        BOOL alnum = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
        if(!alnum && (i == 0 || !strchr("._+-", c))) {
            return FALSE;
        }
    }
    return TRUE;
}

/***************************************************************************
 *  The manifest.json of the copy of a project, that the job of
 *  build-projects wrote: yours. NULL when the project has no copy, or when
 *  it is not a manifest (logged).
 ***************************************************************************/
PRIVATE json_t *read_built_manifest(hgobj gobj, const char *project)
{
    if(!is_plain_name(project)) {
        return NULL;    // no project of the copies: a name of the operator
    }
    char dir[PATH_MAX];
    if(!build_path(dir, sizeof(dir), BUILT_YUNOS_DIR, project, NULL)) {
        return NULL;    // Error already logged
    }
    json_t *jn_manifest = load_json_from_file(gobj, dir, "manifest.json", 0);
    if(!jn_manifest) {
        return NULL;    // No copy, or error already logged
    }
    if(!json_is_array(json_object_get(jn_manifest, "yunos")) ||
            !is_plain_name(kw_get_str(gobj, jn_manifest, "job_id", "", 0))) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "The manifest of the built yunos has no yunos or no job_id",
            "path",         "%s", dir,
            NULL
        );
        JSON_DECREF(jn_manifest)
        return NULL;
    }
    return jn_manifest;
}

/***************************************************************************
 *  `n` bytes of a file from `offset`, in base64, or NULL (logged)
 ***************************************************************************/
PRIVATE json_t *read_chunk64(hgobj gobj, int fd, const char *path, json_int_t offset, size_t n)
{
    if(n == 0) {
        return json_string("");
    }
    gbuffer_t *gbuf = gbuffer_create(n, n);
    if(!gbuf) {
        return NULL;    // Error already logged
    }
    char *p = gbuffer_cur_wr_pointer(gbuf);
    size_t got = 0;
    while(got < n) {
        ssize_t r = pread(fd, p + got, n - got, (off_t)(offset + (json_int_t)got));
        if(r < 0 && errno == EINTR) {
            continue;
        }
        if(r <= 0) {
            break;
        }
        got += (size_t)r;
    }
    if(got != n) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "pread() FAILED or the file got shorter",
            "path",         "%s", path,
            "offset",       "%ld", (long)offset,
            "length",       "%lu", (unsigned long)n,
            "got",          "%lu", (unsigned long)got,
            "errno",        "%d", errno,
            "strerror",     "%s", strerror(errno),
            NULL
        );
        gbuffer_decref(gbuf);
        return NULL;
    }
    gbuffer_set_wr(gbuf, n);
    gbuffer_t *gbuf64 = gbuffer_encode_base64(gbuf);  // gbuf decref'd
    if(!gbuf64) {
        return NULL;    // Error already logged
    }
    json_t *jn_content64 = json_stringn_nocheck(gbuffer_cur_rd_pointer(gbuf64), gbuffer_leftbytes(gbuf64));
    gbuffer_decref(gbuf64);
    return jn_content64;
}

/***************************************************************************
 *  The end of a log of a job, the file `name` of `dir`: its last `lines`
 *  lines, BUILD_PACKAGE_LOG_MAX bytes at most, read from the last
 *  BUILD_PACKAGE_LOG_READ bytes of the file. A list of strings.
 ***************************************************************************/
PRIVATE json_t *read_job_log(hgobj gobj, const char *dir, const char *name, int lines)
{
    json_t *jn_lines = json_array();
    char path[PATH_MAX];
    if(!build_path(path, sizeof(path), dir, name, NULL)) {
        return jn_lines;    // Error already logged
    }
    int fd = open(path, O_RDONLY|O_NOFOLLOW|O_CLOEXEC);
    if(fd < 0) {
        if(errno != ENOENT) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot open the log of a job",
                "path",         "%s", path,
                "errno",        "%d", errno,
                "strerror",     "%s", strerror(errno),
                NULL
            );
        }
        return jn_lines;
    }
    struct stat st;
    if(fstat(fd, &st) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "fstat() FAILED on the log of a job",
            "path",         "%s", path,
            "errno",        "%d", errno,
            "strerror",     "%s", strerror(errno),
            NULL
        );
        close(fd);
        return jn_lines;
    }
    off_t offset = st.st_size > BUILD_PACKAGE_LOG_READ? st.st_size - BUILD_PACKAGE_LOG_READ : 0;
    size_t size = (size_t)(st.st_size - offset);
    char *bf = gbmem_malloc(size + 1);
    if(!bf) {
        close(fd);
        return jn_lines;    // Error already logged
    }
    ssize_t n = pread(fd, bf, size, offset);
    close(fd);
    if(n < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "pread() FAILED on the log of a job",
            "path",         "%s", path,
            "errno",        "%d", errno,
            "strerror",     "%s", strerror(errno),
            NULL
        );
        GBMEM_FREE(bf);
        return jn_lines;
    }
    bf[n] = 0;

    /*
     *  From the end: the last `lines` lines that fit in
     *  BUILD_PACKAGE_LOG_MAX. A line cut by the start of the read is not
     *  given.
     */
    size_t end = (size_t)n;
    if(end > 0 && bf[end-1] == '\n') {
        end--;
    }
    size_t bytes = 0;
    while(end > 0 && (int)json_array_size(jn_lines) < lines) {
        size_t start = end;
        while(start > 0 && bf[start-1] != '\n') {
            start--;
        }
        if(start == 0 && offset > 0) {
            break;
        }
        const char *line = bf + start;
        size_t len = end - start;
        const char *cr = memrchr(line, '\r', len);  // a line redrawn by \r: its last drawing
        if(cr) {
            len -= (size_t)(cr + 1 - line);
            line = cr + 1;
        }
        if(bytes + len > BUILD_PACKAGE_LOG_MAX) {
            break;
        }
        bytes += len;
        json_array_insert_new(jn_lines, 0, log_line_to_json(line, len));
        if(start == 0) {
            break;
        }
        end = start - 1;
    }
    GBMEM_FREE(bf);
    return jn_lines;
}

/***************************************************************************
 *  A line of a log as a json string: as it is when it is UTF-8, else with
 *  '?' for each byte that is not printable ascii
 ***************************************************************************/
PRIVATE json_t *log_line_to_json(const char *line, size_t len)
{
    json_t *jn_line = json_stringn(line, len);
    if(jn_line) {
        return jn_line;
    }
    char *ascii = gbmem_malloc(len + 1);
    if(!ascii) {
        return json_string("");     // Error already logged
    }
    for(size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)line[i];
        ascii[i] = (c >= 0x20 && c <= 0x7e) || c == '\t'? (char)c : '?';
    }
    ascii[len] = 0;
    jn_line = json_string(ascii);
    GBMEM_FREE(ascii);
    return jn_line? jn_line : json_string("");
}

/***************************************************************************
 *  The target of this node, the one `yunetas package` names a package
 *  after: <ID>-<VERSION_ID> of its os-release, in bf. 0, or -1 when the
 *  os-release does not give both (bf empty).
 ***************************************************************************/
PRIVATE int built_packages_target(char *bf, size_t bfsize)
{
    bf[0] = 0;
    json_t *jn_os = get_os_info();
    const char *id = json_string_value(json_object_get(jn_os, "id"));
    const char *version_id = json_string_value(json_object_get(jn_os, "version_id"));
    int ret = -1;
    if(!empty_string(id) && !empty_string(version_id)) {
        int len = snprintf(bf, bfsize, "%s-%s", id, version_id);
        if(len > 0 && len < (int)bfsize) {
            ret = 0;
        } else {
            bf[0] = 0;
        }
    }
    JSON_DECREF(jn_os)
    return ret;
}

/***************************************************************************
 *  0 when `name` is a package that `yunetas package` made for `target` on
 *  this node: a name of [A-Za-z0-9._+~-], yuneta-agent-<...>-<target>.deb
 *  in packages/deb/dist of the sources (or .rpm in packages/rpm/dist), a
 *  regular file (not a link) with its <name>.sha256 beside it, whose line
 *  is the one of sha256sum: 64 hex digits, two blanks (or a blank and a
 *  '*') and the name. Its path in `path`, its sha256 in lower case in
 *  `sha256`, its lstat() in `st`. -1 when it is not, why in `why`. A name
 *  comes from the operator and a file of dist/ is the node's: a refusal is
 *  no error. A system failure other than a missing file is logged.
 ***************************************************************************/
PRIVATE int built_package_check(
    hgobj gobj,
    const char *name,
    const char *target,
    char *path,
    size_t path_size,
    char sha256[65],
    struct stat *st,
    const char **why
)
{
    path[0] = 0;
    sha256[0] = 0;

    /*
     *  The name
     */
    size_t len = strlen(name);
    size_t prefix_len = strlen(BUILT_PACKAGE_PREFIX);
    size_t target_len = strlen(target);
    const char *format = NULL;
    if(len >= 4 && strcmp(name + len - 4, ".deb") == 0) {
        format = "deb";
    } else if(len >= 4 && strcmp(name + len - 4, ".rpm") == 0) {
        format = "rpm";
    }
    BOOL name_ok = (format && len < NAME_MAX - 7 &&  // room for ".sha256"
        strncmp(name, BUILT_PACKAGE_PREFIX, prefix_len) == 0 &&
        len > prefix_len + 1 + target_len + 4 &&
        name[len - 4 - target_len - 1] == '-' &&
        strncmp(name + len - 4 - target_len, target, target_len) == 0)? TRUE : FALSE;
    for(const char *c = name; name_ok && *c; c++) {
        BOOL ok = (*c >= '0' && *c <= '9') || (*c >= 'a' && *c <= 'z') ||
            (*c >= 'A' && *c <= 'Z') || *c == '.' || *c == '_' || *c == '+' ||
            *c == '~' || *c == '-';
        if(!ok) {
            name_ok = FALSE;
        }
    }
    if(!name_ok) {
        *why = "not the name of a package that `yunetas package` makes for this node "
            "(yuneta-agent-<version>-...-<ID>-<VERSION_ID>.deb or .rpm, no path)";
        return -1;
    }

    /*
     *  The file: regular, not a link
     */
    char dir[PATH_MAX];
    if(!build_path(dir, sizeof(dir), YUNETAS_SOURCE_DIR, "packages", format, "dist", NULL) ||
            !build_path(path, path_size, dir, name, NULL)) {
        *why = "its path is too long";
        return -1;  // Error already logged
    }
    if(lstat(path, st) < 0) {
        if(errno != ENOENT) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "lstat() FAILED",
                "path",         "%s", path,
                "errno",        "%d", errno,
                "strerror",     "%s", strerror(errno),
                NULL
            );
        }
        *why = "it is not in packages/<deb|rpm>/dist of the sources";
        return -1;
    }
    if(!S_ISREG(st->st_mode)) {
        *why = "it is not a regular file (a link?)";
        return -1;
    }

    /*
     *  Its .sha256: the line of sha256sum that names it
     */
    switch(read_sha256_file(gobj, dir, name, sha256)) {
        case 0:
            break;
        case -1:
            *why = "no <name>.sha256 beside it (made by hand, not by `yunetas package`?)";
            return -1;
        case -3:
            *why = "the path of its .sha256 is too long";
            return -1;  // Error already logged
        default:
            *why = "its .sha256 is not the line of sha256sum that names it";
            return -1;
    }

    return 0;
}

/***************************************************************************
 *  The sha256 of the package `name` of `dir`, from its <name>.sha256: the
 *  line of sha256sum that names it, 64 hex digits, two blanks (or a blank
 *  and a '*') and the name. In lower case in `sha256`. 0 when it is there;
 *  -1 when there is no such regular file (a link is none); -2 when its line
 *  is not that one; -3 when its path is too long (logged). A system failure
 *  other than a missing file is logged. `name` has room for ".sha256" in
 *  NAME_MAX (the callers check it).
 ***************************************************************************/
PRIVATE int read_sha256_file(hgobj gobj, const char *dir, const char *name, char sha256[65])
{
    sha256[0] = 0;
    size_t len = strlen(name);
    char sha_name[NAME_MAX];
    snprintf(sha_name, sizeof(sha_name), "%s.sha256", name);
    char sha_path[PATH_MAX];
    if(!build_path(sha_path, sizeof(sha_path), dir, sha_name, NULL)) {
        return -3;  // Error already logged
    }
    int fd = open(sha_path, O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC);
    if(fd < 0) {
        if(errno != ENOENT && errno != ELOOP) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "open() FAILED",
                "path",         "%s", sha_path,
                "errno",        "%d", errno,
                "strerror",     "%s", strerror(errno),
                NULL
            );
        }
        return -1;
    }
    struct stat sha_st;
    char line[64 + 2 + NAME_MAX + 2];
    ssize_t r = -1;
    if(fstat(fd, &sha_st) == 0 && S_ISREG(sha_st.st_mode)) {
        r = read(fd, line, sizeof(line) - 1);
    }
    close(fd);
    if(r < 0) {
        r = 0;
    }
    line[r] = 0;
    while(r > 0 && (line[r-1] == '\n' || line[r-1] == '\r')) {
        line[--r] = 0;
    }
    BOOL sha_ok = ((size_t)r == 64 + 2 + len &&
        line[64] == ' ' && (line[65] == ' ' || line[65] == '*') &&
        strcmp(line + 66, name) == 0)? TRUE : FALSE;
    for(int i = 0; sha_ok && i < 64; i++) {
        char c = line[i];
        if(c >= 'A' && c <= 'F') {
            c = (char)(c - 'A' + 'a');
        }
        if(!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
            sha_ok = FALSE;
        }
        sha256[i] = c;
    }
    sha256[64] = 0;
    if(!sha_ok) {
        sha256[0] = 0;
        return -2;
    }
    return 0;
}

/***************************************************************************
 *  `text` as 64 lower-case hex digits in `sha256`. FALSE when it is not 64
 *  hex digits: a value of the operator, so no error.
 ***************************************************************************/
PRIVATE BOOL sha256_from_text(const char *text, char sha256[65])
{
    sha256[0] = 0;
    if(strlen(text) != SHA256_HEX_LEN) {
        return FALSE;
    }
    for(int i = 0; i < SHA256_HEX_LEN; i++) {
        char c = text[i];
        if(c >= 'A' && c <= 'F') {
            c = (char)(c - 'A' + 'a');
        }
        if(!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
            sha256[0] = 0;
            return FALSE;
        }
        sha256[i] = c;
    }
    sha256[SHA256_HEX_LEN] = 0;
    return TRUE;
}

/***************************************************************************
 *  The data that the root program reads, in PACKAGE_DIR: `key` ("url" for
 *  install-package, "file" for install-stored-package) with `value`, and
 *  the sha256. The other key goes, with what an agent22 of 7.31.29 or
 *  before left: the program refuses both keys at once. 0, or -1 logged.
 ***************************************************************************/
PRIVATE int write_package_install_data(hgobj gobj, const char *key, const char *value, const char *sha256)
{
    if(!is_directory(PACKAGE_DIR) && mkrdir(PACKAGE_DIR, yuneta_xpermission()) < 0) {
        return -1;  // Error already logged
    }
    const char *old[] = {PACKAGE_LEGACY_SCRIPT, "result", "name", "url", "file", NULL};
    for(int i = 0; old[i]; i++) {
        char old_path[PATH_MAX];
        if(build_path(old_path, sizeof(old_path), PACKAGE_DIR, old[i], NULL)) {
            unlink(old_path);   // none there is the usual case
        }
    }
    if(write_small_file(gobj, PACKAGE_DIR, key, value, 0644) < 0 ||
            write_small_file(gobj, PACKAGE_DIR, "sha256", sha256, 0644) < 0) {
        return -1;  // Error already logged
    }
    return 0;
}

/***************************************************************************
 *  `sudo -n PACKAGE_PROGRAM start`: the program checks what agent22 wrote
 *  in PACKAGE_DIR and starts the unit that installs it. The name of the
 *  unit in `unit`, from its line "started <unit> <file>"; "" when it did not
 *  start. Return its output, a line an item: yours.
 ***************************************************************************/
PRIVATE json_t *start_package_install(char *unit, size_t unit_size)
{
    unit[0] = 0;
    json_t *output = command_output_lines(
        "/usr/bin/sudo -n " PACKAGE_PROGRAM " start 2>&1",
        0   // no limit: only its end says if the unit started
    );
    size_t idx;
    json_t *jn_line;
    json_array_foreach(output, idx, jn_line) {
        const char *line = json_string_value(jn_line);
        if(line && strncmp(line, "started ", 8) == 0) {
            const char *p = line + 8;
            size_t len = strcspn(p, " ");
            if(len > 0 && len < unit_size) {
                memcpy(unit, p, len);
                unit[len] = 0;
            }
        }
    }
    return output;
}

/***************************************************************************
 *  The format ("deb" or "rpm") of the name of a package of the store:
 *  yuneta-agent-<...>.deb or .rpm, of [A-Za-z0-9._+~-], no path, with room
 *  for its ".sha256" in NAME_MAX. NULL when it is not one: a name comes
 *  from the operator, so no error.
 ***************************************************************************/
PRIVATE const char *stored_package_format(const char *name)
{
    size_t len = strlen(name);
    size_t prefix_len = strlen(BUILT_PACKAGE_PREFIX);
    if(len <= prefix_len + 4 || len >= NAME_MAX - 7 ||
            strncmp(name, BUILT_PACKAGE_PREFIX, prefix_len) != 0) {
        return NULL;
    }
    for(const char *c = name; *c; c++) {
        BOOL ok = (*c >= '0' && *c <= '9') || (*c >= 'a' && *c <= 'z') ||
            (*c >= 'A' && *c <= 'Z') || *c == '.' || *c == '_' || *c == '+' ||
            *c == '~' || *c == '-';
        if(!ok) {
            return NULL;
        }
    }
    if(strcmp(name + len - 4, ".deb") == 0) {
        return "deb";
    }
    if(strcmp(name + len - 4, ".rpm") == 0) {
        return "rpm";
    }
    return NULL;
}

/***************************************************************************
 *  The first line that `command` prints, in `bf`; "" when it prints none
 *  (a tool that is not there, a package not installed).
 ***************************************************************************/
PRIVATE const char *first_output_line(const char *command, char *bf, size_t bfsize)
{
    bf[0] = 0;
    json_t *lines = command_output_lines(command, 0);  // no limit: a version not known loses its package
    const char *first = json_string_value(json_array_get(lines, 0));
    if(first) {
        snprintf(bf, bfsize, "%s", first);
    }
    JSON_DECREF(lines)
    return bf;
}

/***************************************************************************
 *  The version-release of the package file `path` ("7.34.18-1", or
 *  "7.34.18-1.el9" for a .rpm), as dpkg-deb or rpm reads it, in `bf`; ""
 *  when the tool is not there or cannot read it. `path` is a file of the
 *  store, of a name of stored_package_format(): no quote in it.
 ***************************************************************************/
PRIVATE const char *package_file_version(hgobj gobj, const char *format, const char *path, char *bf, size_t bfsize)
{
    bf[0] = 0;
    char command[PATH_MAX + 128];
    int n;
    if(strcmp(format, "deb") == 0) {
        n = snprintf(command, sizeof(command), "dpkg-deb -f '%s' Version 2>/dev/null", path);
    } else {
        n = snprintf(command, sizeof(command),
            "rpm -qp --qf '%%{VERSION}-%%{RELEASE}\\n' '%s' 2>/dev/null", path);
    }
    if(n < 0 || (size_t)n >= sizeof(command)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "the command that reads the version of a package does not fit",
            "path",         "%s", path,
            NULL
        );
        return bf;
    }
    return first_output_line(command, bf, bfsize);
}

/***************************************************************************
 *  The version-release of yuneta-agent installed, as dpkg or rpm (the tool
 *  of `format`) says it, in `bf`; "" when it is not installed or the tool
 *  is not there. dpkg must say "install ok installed": a package removed
 *  with its configurations kept still has a version.
 ***************************************************************************/
PRIVATE const char *installed_package_version(const char *format, char *bf, size_t bfsize)
{
    bf[0] = 0;
    if(strcmp(format, "deb") == 0) {
        char line[NAME_MAX];
        first_output_line(
            "dpkg-query -W -f='${Status}|${Version}\\n' yuneta-agent 2>/dev/null",
            line, sizeof(line)
        );
        const char *installed = "install ok installed|";
        if(strncmp(line, installed, strlen(installed)) == 0) {
            snprintf(bf, bfsize, "%s", line + strlen(installed));
        }
        return bf;
    }
    return first_output_line(
        "rpm -q --quiet yuneta-agent 2>/dev/null && "
        "rpm -q --qf '%{VERSION}-%{RELEASE}\\n' yuneta-agent 2>/dev/null",
        bf, bfsize
    );
}

/***************************************************************************
 *  The store keeps the package `keep` (the one just stored) and the one of
 *  the version installed, and removes every other package with its
 *  .sha256: there is no downgrade, so an older package is not installed
 *  again. A link or another file named like a package is left alone. The
 *  names removed are appended to `jn_removed`. A removal that fails is
 *  logged, and the others go on.
 ***************************************************************************/
PRIVATE void prune_package_store(hgobj gobj, const char *keep, json_t *jn_removed)
{
    DIR *d = opendir(STORE_DIR);
    if(!d) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "opendir() FAILED",
            "path",         "%s", STORE_DIR,
            "errno",        "%d", errno,
            "strerror",     "%s", strerror(errno),
            NULL
        );
        return;
    }
    json_t *jn_names = json_array();
    struct dirent *de;
    while((de = readdir(d))) {
        if(stored_package_format(de->d_name) && strcmp(de->d_name, keep) != 0) {
            json_array_append_new(jn_names, json_string(de->d_name));
        }
    }
    closedir(d);

    char installed_deb[NAME_MAX] = "";
    char installed_rpm[NAME_MAX] = "";
    BOOL deb_read = FALSE;
    BOOL rpm_read = FALSE;
    size_t idx;
    json_t *jn_name;
    json_array_foreach(jn_names, idx, jn_name) {
        const char *name = json_string_value(jn_name);
        const char *format = stored_package_format(name);
        char path[PATH_MAX];
        struct stat st;
        if(!build_path(path, sizeof(path), STORE_DIR, name, NULL) ||
                lstat(path, &st) < 0 || !S_ISREG(st.st_mode)) {
            continue;   // a link, or gone: not ours to remove
        }
        const char *installed;
        if(strcmp(format, "deb") == 0) {
            if(!deb_read) {
                installed_package_version("deb", installed_deb, sizeof(installed_deb));
                deb_read = TRUE;
            }
            installed = installed_deb;
        } else {
            if(!rpm_read) {
                installed_package_version("rpm", installed_rpm, sizeof(installed_rpm));
                rpm_read = TRUE;
            }
            installed = installed_rpm;
        }
        char version[NAME_MAX];
        package_file_version(gobj, format, path, version, sizeof(version));
        if(!empty_string(installed) && strcmp(version, installed) == 0) {
            continue;   // the package of the version installed
        }
        if(unlink(path) < 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "cannot remove an old package of the store",
                "path",         "%s", path,
                "errno",        "%d", errno,
                "strerror",     "%s", strerror(errno),
                NULL
            );
            continue;
        }
        char sha_path[PATH_MAX];
        char sha_name[NAME_MAX];
        snprintf(sha_name, sizeof(sha_name), "%s.sha256", name);   // fits: stored_package_format()
        if(build_path(sha_path, sizeof(sha_path), STORE_DIR, sha_name, NULL) &&
                unlink(sha_path) < 0 && errno != ENOENT) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "cannot remove the .sha256 of an old package of the store",
                "path",         "%s", sha_path,
                "errno",        "%d", errno,
                "strerror",     "%s", strerror(errno),
                NULL
            );
        }
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_OPERATIONAL,
            "msg",          "%s", "old package removed from the store",
            "file",         "%s", name,
            "version",      "%s", version,
            NULL
        );
        json_array_append_new(jn_removed, json_string(name));
    }
    JSON_DECREF(jn_names)
}

/***************************************************************************
 *  No upload in progress any more; its file goes too when `remove_file`.
 ***************************************************************************/
PRIVATE void forget_upload(hgobj gobj, BOOL remove_file)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->upload_active = FALSE;
    priv->upload_file[0] = 0;
    priv->upload_size = 0;
    priv->upload_sha256[0] = 0;
    priv->upload_received = 0;
    if(remove_file) {
        char upload_path[PATH_MAX];
        if(build_path(upload_path, sizeof(upload_path), STORE_DIR, STORE_UPLOAD_FILE, NULL) &&
                unlink(upload_path) < 0 && errno != ENOENT) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "cannot remove the upload of the store",
                "path",         "%s", upload_path,
                "errno",        "%d", errno,
                "strerror",     "%s", strerror(errno),
                NULL
            );
        }
    }
}

/***************************************************************************
 *  What a route of a console keeps of the `__md_iev__` of the request
 *  that opened it: what routes its events back, the stack of the hops
 *  (`ievent_gate_stack`) and the `__msg_type__`, and nothing else. Every
 *  event of the console carries it, copied: up to 7.30.26 the whole
 *  `__md_iev__` was kept, and a request padded with 1 MB made each chunk
 *  of 1 KB a message of 1 MB. Return yours.
 ***************************************************************************/
PRIVATE json_t *console_route_md(json_t *kw)
{
    json_t *md_iev = json_object_get(kw, "__md_iev__");
    json_t *md_route = json_object();
    json_t *jn_stack = json_object_get(md_iev, "ievent_gate_stack");
    if(jn_stack) {
        json_object_set_new(md_route, "ievent_gate_stack", json_deep_copy(jn_stack));
    }
    json_t *jn_msg_type = json_object_get(md_iev, "__msg_type__");
    if(json_is_string(jn_msg_type)) {
        json_object_set(md_route, "__msg_type__", jn_msg_type);
    }
    return md_route;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int add_console_route(
    hgobj gobj,
    const char *name,
    json_t *jn_console_,
    hgobj src,
    json_t *kw
)
{
    json_t *jn_routes = kw_get_dict(gobj, jn_console_, "routes", 0, KW_REQUIRED);

    const char *route_service = gobj_name(gobj_nearest_top_service(src));
    const char *route_child = gobj_name(src);

    char route_name[NAME_MAX];
    snprintf(route_name, sizeof(route_name), "%s.%s", route_service, route_child);

    if(kw_has_key(jn_routes, route_name)) {
        /*
         *  Re-open through the same channel (e.g. a browser refresh behind
         *  the controlcenter): the stored __md_iev__ belongs to the previous
         *  requester, refresh it so replies route to the new one.
         */
        json_t *jn_route = json_object_get(jn_routes, route_name);
        json_object_set_new(jn_route, "__md_iev__", console_route_md(kw));
        return -2;
    }

    /*
     *  add in local list
     */
    json_t *jn_route = json_pack("{s:s, s:s, s:o}",
        "route_service", route_service,
        "route_child", route_child,
        "__md_iev__", console_route_md(kw)
    );
    if(!jn_route) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "cannot create route",
            "route_service","%s", route_service,
            "route_child",  "%s", route_child,
            "kw",           "%j", kw,
            NULL
        );
        return -1;
    }


    json_object_set_new(jn_routes, route_name, jn_route);

    /*
     *  add in input gate
     */
    return add_console_in_input_gate(gobj, name, src);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int add_console_in_input_gate(hgobj gobj, const char *name, hgobj src)
{
    /*  The console name is the user's: a KEY of "consoles", as the close
     *  removes it, not a segment of a path.  */
    json_t *consoles = gobj_kw_get_user_data( // save in input gate
        src,
        "consoles",
        json_object(), // owned
        KW_CREATE
    );
    if(!json_is_object(consoles) || json_object_set_new(consoles, name, json_true()) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "cannot save the console in the input gate",
            "console",      "%s", name,
            NULL
        );
        return -1;
    }

    return 0;
}

/***************************************************************************
 *  The gate of a route of a console: the link to the control center
 *  (C_IEVENT_CLI), the only route of agent22's consoles. NULL when gone.
 ***************************************************************************/
PRIVATE hgobj console_route_gate(hgobj gobj, json_t *jn_route)
{
    const char *route_service = kw_get_str(gobj, jn_route, "route_service", "", KW_REQUIRED);
    const char *route_child = kw_get_str(gobj, jn_route,  "route_child", "", KW_REQUIRED);
    hgobj gobj_route_service = gobj_find_service(route_service, TRUE);
    if(!gobj_route_service) {
        return NULL;    // Error already logged
    }
    hgobj gobj_input_gate = gobj_child_by_name(gobj_route_service, route_child);
    if(!gobj_input_gate) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "no route child found",
            "service",      "%s", route_service,
            "child",        "%s", route_child,
            NULL
        );
    }
    return gobj_input_gate;
}

/***************************************************************************
 *  The transport (C_TCP) under the gate of a route: the queue the flow
 *  control of a console looks at. NULL: no flow control for that route.
 ***************************************************************************/
PRIVATE hgobj console_route_transport(hgobj gate)
{
    hgobj transport = gobj_last_bottom_gobj(gate);
    if(!transport || !gobj_typeof_gclass(transport, C_TCP)) {
        return NULL;
    }
    return transport;
}

/***************************************************************************
 *  The routes over `transport` hold no pause now (it sent all it had, or
 *  dropped its connection and what it had with it), and their consoles
 *  read their terminal again.
 ***************************************************************************/
PRIVATE void console_release_pauses_of(hgobj gobj, hgobj transport)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *name; json_t *jn_console;
    json_object_foreach(priv->list_consoles, name, jn_console) {
        BOOL paused = FALSE;
        json_t *jn_routes = kw_get_dict(gobj, jn_console, "routes", 0, KW_REQUIRED);
        const char *route_name; json_t *jn_route;
        json_object_foreach(jn_routes, route_name, jn_route) {
            if(!json_object_get(jn_route, "pause")) {
                continue;
            }
            hgobj gate = console_route_gate(gobj, jn_route);
            if(!gate || console_route_transport(gate) == transport) {
                json_object_del(jn_route, "pause");
            } else {
                paused = TRUE;
            }
        }
        hgobj gobj_console = gobj_find_service(name, FALSE);
        if(gobj_console && gobj_typeof_gclass(gobj_console, C_PTY) &&
                gobj_read_bool_attr(gobj_console, "rx_paused") != paused) {
            gobj_write_bool_attr(gobj_console, "rx_paused", paused);
        }
    }
}

/***************************************************************************
 *  Tell the requester of a write-tty (kw not owned) that the console
 *  `name` is closed for it: src is the gate the write-tty came through, and
 *  the answer echoes its __md_iev__ back.
 ***************************************************************************/
PRIVATE void send_tty_close_to_requester(hgobj gobj, const char *name, json_t *kw, hgobj src)
{
    gobj_send_event(
        src,
        EV_TTY_CLOSE,
        msg_iev_build_response(gobj,
            0,  // result
            0,  // comment
            0,  // schema
            json_pack("{s:s}", "name", name?name:""),   // owned
            kw_incref(kw)  // owned, echoes __md_iev__ back
        ),
        gobj
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int delete_console(hgobj gobj, const char *name)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*
     *  delete in local list
     */
    json_t *jn_console = named_dict_take(priv->list_consoles, name);

    hgobj gobj_console = gobj_find_service(name, FALSE);

    if(!jn_console) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "no console conf found",
            "name",         "%s", name,
            NULL
        );
        if(gobj_console) {
            gobj_stop(gobj_console); // volatil, auto-destroy
        }
        return -1;
    }

    /*
     *  delete routes in input gates
     */
    json_t *jn_routes = kw_get_dict(gobj, jn_console, "routes", 0, KW_REQUIRED);

    const char *route; json_t *jn_route; void *n;
    json_object_foreach_safe(jn_routes, n, route, jn_route) {
        const char *route_service = kw_get_str(gobj, jn_route, "route_service", "", KW_REQUIRED);
        const char *route_child = kw_get_str(gobj, jn_route,  "route_child", "", KW_REQUIRED);
        hgobj gobj_route_service = gobj_find_service(route_service, TRUE);
        if(gobj_route_service) {
            hgobj gobj_input_gate = gobj_child_by_name(gobj_route_service, route_child);
            if(!gobj_input_gate) {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_INTERNAL,
                    "msg",          "%s", "no route child found",
                    "service",      "%s", route_service,
                    "child",        "%s", route_child,
                    NULL
                );
                continue;
            }
            json_t *consoles = gobj_kw_get_user_data(gobj_input_gate, "consoles", 0, 0);
            if(consoles) {
                json_object_del(consoles, name);
            }

        }
    }

    if(gobj_console) {
        gobj_stop(gobj_console); // volatil, auto-destroy
    }
    json_decref(jn_console);

    return 0;
}

/***************************************************************************
 *  From input gate
 ***************************************************************************/
PRIVATE int delete_consoles_on_disconnection(hgobj gobj, json_t *kw, hgobj src_)
{
    hgobj gobj_channel = (hgobj)(size_t)kw_get_int(gobj, kw, "__temp__`channel_gobj", 0, KW_REQUIRED);
    json_t *consoles = gobj_kw_get_user_data(gobj_channel, "consoles", 0, 0);
    if(!consoles) {
        return 0;
    }

    /*
     *  Copy the key: `name` IS the key of `consoles`, and delete_console()
     *  deletes it from there (the route of this very channel) while it
     *  goes on reading it -- with two or more routes, freed memory. As the
     *  stop of the agent does it.
     */
    const char *name; json_t *jn_; void *n;
    json_object_foreach_safe(consoles, n, name, jn_) {
        char *name_ = gbmem_strdup(name);   // any length: a gobj name can exceed NAME_MAX - 1
        delete_console(gobj, name_);
        GBMEM_FREE(name_);
    }

    return 0;
}




            /***************************
             *      Actions
             ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_on_open(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_on_close(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    delete_consoles_on_disconnection(gobj, kw, src);

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_tty_open(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_console = named_dict(gobj, priv->list_consoles, gobj_name(src), TRUE);
    if(jn_console) {
        /*
         *  Walk a copy: a send can close the channel of the route on the
         *  spot, and its ac_on_close takes the route, or the console, away.
         */
        json_t *jn_routes = json_copy(kw_get_dict(gobj, jn_console, "routes", 0, KW_REQUIRED));

        const char *route_name; json_t *jn_route;
        json_object_foreach(jn_routes, route_name, jn_route) {
            const char *route_service = kw_get_str(gobj, jn_route, "route_service", "", KW_REQUIRED);
            const char *route_child = kw_get_str(gobj, jn_route,  "route_child", "", KW_REQUIRED);
            hgobj gobj_route_service = gobj_find_service(route_service, TRUE);
            if(!gobj_route_service) {
                continue;
            }
            hgobj gobj_input_gate = gobj_child_by_name(gobj_route_service, route_child);
            if(!gobj_input_gate) {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_INTERNAL,
                    "msg",          "%s", "no route child found",
                    "service",      "%s", route_service,
                    "child",        "%s", route_child,
                    NULL
                );
                continue;
            }

            gobj_send_event(
                gobj_input_gate,
                EV_TTY_OPEN,
                msg_iev_build_response(gobj,
                    0,  // result
                    0,  // comment
                    0,  // schema
                    json_incref(kw), // owned
                    json_incref(jn_route)  // owned
                ),
                gobj
            );
        }
        JSON_DECREF(jn_routes)
    }

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_tty_close(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(gobj_is_shutdowning()) {
        KW_DECREF(kw);
        return 0;
    }

    json_t *jn_console = named_dict_take(priv->list_consoles, gobj_name(src));
    if(jn_console) {
        json_t *jn_routes = kw_get_dict(gobj, jn_console, "routes", 0, KW_REQUIRED);

        const char *route_name; json_t *jn_route; void *n;
        json_object_foreach_safe(jn_routes, n, route_name, jn_route) {
            const char *route_service = kw_get_str(gobj, jn_route, "route_service", "", KW_REQUIRED);
            const char *route_child = kw_get_str(gobj, jn_route,  "route_child", "", KW_REQUIRED);
            hgobj gobj_route_service = gobj_find_service(route_service, TRUE);
            if(!gobj_route_service) {
                continue;
            }
            hgobj gobj_input_gate = gobj_child_by_name(gobj_route_service, route_child);
            if(!gobj_input_gate) {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_INTERNAL,
                    "msg",          "%s", "no route child found",
                    "service",      "%s", route_service,
                    "child",        "%s", route_child,
                    NULL
                );
                continue;
            }

            json_t *consoles = gobj_kw_get_user_data(gobj_input_gate, "consoles", 0, 0);

            if(consoles) {
                json_object_del(consoles, gobj_name(src));
            }

            gobj_send_event(
                gobj_input_gate,
                EV_TTY_CLOSE,
                msg_iev_build_response(gobj,
                    0,  // result
                    0,  // comment
                    0,  // schema
                    json_incref(kw), // owned
                    json_incref(jn_route)  // owned
                ),
                gobj
            );
        }

        json_decref(jn_console);
    }

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  The output of a console, with flow control, as the agent's: when the
 *  link has `console_pause_tx_queue` messages or more waiting in its
 *  transport, or `console_pause_tx_bytes` bytes or more, the console stops
 *  reading its terminal (C_PTY's rx_paused:
 *  its process waits) until the transport has sent them all (its
 *  EV_TX_READY), or dropped its connection (EV_DISCONNECTED). The link is
 *  the only route of agent22's consoles and the one that opened them, so it
 *  freezes nobody else: a console waits for it as long as the control
 *  center is away, with no deadline. And a hard bound whatever paused it,
 *  `console_max_tx_queue` (and `console_max_tx_bytes`): over it the
 *  console is closed, ONE WARNING
 *  (posted: this runs inside the publication of the PTY). Up to 7.30.26
 *  there was neither: a control center that did not read its link grew
 *  agent22 until it aborted.
 ***************************************************************************/
PRIVATE int ac_tty_data(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *name = gobj_name(src);
    json_t *jn_console = named_dict(gobj, priv->list_consoles, name, TRUE);
    if(!jn_console) {
        KW_DECREF(kw);  // Error already logged
        return 0;
    }

    json_int_t max_tx_queue = gobj_read_integer_attr(gobj, "console_max_tx_queue");
    json_int_t pause_tx_queue = gobj_read_integer_attr(gobj, "console_pause_tx_queue");
    json_int_t max_tx_bytes = gobj_read_integer_attr(gobj, "console_max_tx_bytes");
    json_int_t pause_tx_bytes = gobj_read_integer_attr(gobj, "console_pause_tx_bytes");
    BOOL close_it = FALSE;
    /*
     *  Walk a copy: a send can close the channel of the route on the spot,
     *  and its ac_on_close takes the route, or the whole console, away.
     */
    json_incref(jn_console);
    json_t *jn_routes = json_copy(kw_get_dict(gobj, jn_console, "routes", 0, KW_REQUIRED));

    const char *route_name; json_t *jn_route;
    json_object_foreach(jn_routes, route_name, jn_route) {
        if(named_dict(gobj, priv->list_consoles, name, FALSE) != jn_console) {
            break;      // closed by the send to the route that opened it
        }
        hgobj gobj_input_gate = console_route_gate(gobj, jn_route);
        if(!gobj_input_gate) {
            continue;   // Error already logged, or its service is gone
        }
        if((max_tx_queue > 0 || pause_tx_queue > 0 || max_tx_bytes > 0 || pause_tx_bytes > 0) &&
                gobj_has_bottom_attr(gobj_input_gate, "cur_tx_queue")) {
            json_int_t tx_queue = gobj_read_integer_attr(gobj_input_gate, "cur_tx_queue");
            json_int_t tx_bytes = gobj_has_bottom_attr(gobj_input_gate, "cur_tx_bytes")?
                gobj_read_integer_attr(gobj_input_gate, "cur_tx_bytes") : 0;
            BOOL to_pause = (pause_tx_queue > 0 && tx_queue >= pause_tx_queue) ||
                (pause_tx_bytes > 0 && tx_bytes >= pause_tx_bytes);
            BOOL over = (max_tx_queue > 0 && tx_queue >= max_tx_queue) ||
                (max_tx_bytes > 0 && tx_bytes >= max_tx_bytes);
            if(to_pause && !json_object_get(jn_route, "pause")) {
                hgobj transport = console_route_transport(gobj_input_gate);
                if(transport) {
                    char key[32];
                    snprintf(key, sizeof(key), "%p", transport);
                    if(!json_object_get(priv->console_transports, key)) {
                        gobj_subscribe_event(transport, EV_TX_READY, NULL, gobj);
                        gobj_subscribe_event(transport, EV_DISCONNECTED, NULL, gobj);
                        json_object_set_new(priv->console_transports, key, json_true());
                    }
                    json_object_set_new(jn_route, "pause", json_true());
                    if(!gobj_read_bool_attr(src, "rx_paused")) {
                        gobj_write_bool_attr(src, "rx_paused", TRUE);
                    }
                }
            }
            if(over) {
                if(!json_object_get(jn_console, "closing")) {
                    gobj_log_warning(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_PROTOCOL,
                        "msg",          "%s", "console output not taken by its session, console closed for it",
                        "console",      "%s", name,
                        "route",        "%s", route_name,
                        "opener",       "%s", "yes, the console is closed",
                        "tx_queue",     "%ld", (long)tx_queue,
                        "console_max_tx_queue", "%ld", (long)max_tx_queue,
                        "tx_bytes",     "%ld", (long)tx_bytes,
                        "console_max_tx_bytes", "%ld", (long)max_tx_bytes,
                        NULL
                    );
                    json_object_set_new(jn_console, "closing", json_true());
                    close_it = TRUE;
                }
                continue;
            }
        }

        gobj_send_event(
            gobj_input_gate,
            EV_TTY_DATA,
            msg_iev_build_response(gobj,
                0,  // result
                0,  // comment
                0,  // schema
                json_incref(kw), // owned
                json_incref(jn_route)  // owned
            ),
            gobj
        );
    }

    if(close_it) {
        gobj_post_event(gobj, EV_CLOSE_CONSOLE, json_pack("{s:s}", "name", name), gobj);
    }
    JSON_DECREF(jn_routes)
    JSON_DECREF(jn_console)

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  A transport agent22 waits on (ac_tty_data()) sent all it had, or
 *  dropped its connection (its queue is gone with it): the consoles it
 *  paused read again. While the link is down their output goes to it as
 *  it did before.
 ***************************************************************************/
PRIVATE int ac_console_tx_ready(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    console_release_pauses_of(gobj, src);

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  A console over the hard bound (ac_tty_data()): closed, telling the link
 *  (the PTY's EV_TTY_CLOSE, ac_tty_close()). Posted, never done inside the
 *  publication of the PTY. Nothing to do when the console is gone already,
 *  or is another console of that name.
 ***************************************************************************/
PRIVATE int ac_close_console(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *name = kw_get_str(gobj, kw, "name", "", KW_REQUIRED);
    json_t *jn_console = named_dict(gobj, priv->list_consoles, name, FALSE);
    if(jn_console && json_object_get(jn_console, "closing")) {
        hgobj gobj_console = gobj_find_service(name, FALSE);
        if(gobj_console) {
            gobj_stop(gobj_console); // volatil, auto-destroy: its EV_TTY_CLOSE tells the link
        } else {
            char *name_ = gbmem_strdup(name);
            delete_console(gobj, name_);
            GBMEM_FREE(name_);
        }
    }

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_write_tty(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    const char *name= kw_get_str(gobj, kw, "name", 0, 0);

    /*----------------------------------------*
     *  Check AUTHZS
     *----------------------------------------*/
    /*
     *  Who may open a console may type in one, and nobody else. Up to
     *  7.32.4 write-tty asked no permission: a user with a role of this
     *  service that grants only install-package could type in a console
     *  that an operator with root had open. A key refused closes the
     *  console of the requester (EV_TTY_CLOSE), and the console goes on
     *  for its other routes.
     */
    const char *permission = "open-console";
    if(!gobj_user_has_authz(gobj, permission, kw_incref(kw), src)) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_AUTH,
            "msg",          "%s", "write-tty refused: no permission to open-console",
            "username",     "%s", kw_get_str(gobj, kw, "__username__", "", 0),
            "name",         "%s", name,
            NULL
        );
        send_tty_close_to_requester(gobj, name, kw, src);
        KW_DECREF(kw);
        return -1;
    }

    const char *content64 = kw_get_str(gobj, kw, "content64", 0, 0);
    if(empty_string(content64)) {
        /*
         *  Malformed write-tty frame, the peer's doing: a WARNING, and drop
         *  THIS message, not the shared controlcenter_cli link, as the agent
         *  does (up to 7.30.26 an ERROR, and EV_DROP of the link).
         */
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", "content64 required",
            "name",         "%s", name,
            NULL
        );
        KW_DECREF(kw);
        return -1;
    }

    hgobj gobj_console = gobj_find_service(name, FALSE);
    if(!gobj_console || !gobj_typeof_gclass(gobj_console, C_PTY)) {
        /*
         *  A write-tty for a console that isn't here, usually a key typed
         *  right after the console closed, or a service that is no console:
         *  as the agent does, a WARNING and EV_TTY_CLOSE to the requester,
         *  never EV_DROP of the shared controlcenter_cli link, which took
         *  down the whole control channel for one stray key (7.30.26).
         *  src is the gate this write-tty came through.
         */
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", gobj_console? "not a console" : "console not found",
            "name",         "%s", name,
            NULL
        );
        send_tty_close_to_requester(gobj, name, kw, src);
        KW_DECREF(kw);
        return gobj_console? -1 : 0;
    }

    gbuffer_t *gbuf = gbuffer_base64_to_binary_from_peer(gobj, content64, strlen(content64));
    if(!gbuf) {
        /*  Undecodable base64: a WARNING already logged (the sender's
         *  bytes); drop THIS message, not the shared controlcenter_cli link,
         *  as the agent does. */
        KW_DECREF(kw);
        return 0;
    }

    json_t *kw_tty = json_pack("{s:I}",
        "gbuffer", (json_int_t)(uintptr_t)gbuf
    );
    gobj_send_event(gobj_console, EV_WRITE_TTY, kw_tty, gobj);

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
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
    .mt_create      = mt_create,
    .mt_destroy     = mt_destroy,
    .mt_start       = mt_start,
    .mt_stop        = mt_stop,
    .mt_writing     = mt_writing,
    .mt_trace_on    = mt_trace_on,
    .mt_trace_off   = mt_trace_off,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_AGENT22);

/*------------------------*
 *      Events
 *------------------------*/
GOBJ_DEFINE_EVENT(EV_CLOSE_CONSOLE);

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
        {EV_ON_OPEN,         ac_on_open,     0},
        {EV_ON_CLOSE,        ac_on_close,    0},
        {EV_TTY_DATA,        ac_tty_data,    0},
        {EV_TTY_OPEN,        ac_tty_open,    0},
        {EV_TTY_CLOSE,       ac_tty_close,   0},
        {EV_WRITE_TTY,       ac_write_tty,   0},
        {EV_TX_READY,        ac_console_tx_ready, 0},
        {EV_DISCONNECTED,    ac_console_tx_ready, 0},
        {EV_CLOSE_CONSOLE,   ac_close_console, 0},
        {EV_TIMEOUT,         ac_timeout,     0},
        {EV_STOPPED,         0,              0},
        {0,0,0}
    };

    states_t states[] = {
        {ST_IDLE,            st_idle},
        {0, 0}
    };

    /*------------------------*
     *      Events
     *------------------------*/
    event_type_t event_types[] = {
        {EV_PLAY_YUNO_ACK,       EVF_PUBLIC_EVENT|EVF_OUTPUT_EVENT|EVF_NO_WARN_SUBS},
        {EV_PAUSE_YUNO_ACK,      EVF_PUBLIC_EVENT|EVF_OUTPUT_EVENT|EVF_NO_WARN_SUBS},
        {EV_MT_STATS_ANSWER,     EVF_PUBLIC_EVENT|EVF_OUTPUT_EVENT},
        {EV_MT_COMMAND_ANSWER,   EVF_PUBLIC_EVENT|EVF_OUTPUT_EVENT},

        {EV_ON_OPEN,             0},
        {EV_ON_CLOSE,            0},
        {EV_TTY_DATA,            0},
        {EV_TTY_OPEN,            0},
        {EV_TTY_CLOSE,           0},
        {EV_WRITE_TTY,           0},
        {EV_TX_READY,            0},
        {EV_DISCONNECTED,        0},
        {EV_CLOSE_CONSOLE,       0},
        {EV_TIMEOUT,             0},
        {EV_STOPPED,             0},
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
        0,                  // LMT
        attrs_table,
        sizeof(PRIVATE_DATA),
        authz_table,
        command_table,
        s_user_trace_level,
        0                   // GClass flags
    );
    if(!__gclass__) {
        return -1;
    }

    return 0;
}

/***************************************************************************
 *              Public access
 ***************************************************************************/
PUBLIC int register_c_agent22(void)
{
    return create_gclass(C_AGENT22);
}
