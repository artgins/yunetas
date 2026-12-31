/****************************************************************************
 *          test_stores_keys_file.c
 *
 *          `keys_file` in the classes that open a store of their own:
 *          C_AUTHZ, C_TASK_MANAGER, C_EMAILSENDER, C_MQTT_BROKER,
 *          C_WEBSTATS and C_PROGRAM_RUNNER.
 *
 *          Each class is a case: a yuno with that service alone, run again
 *          and again (a process for each run) over one work directory. A
 *          text, SECRET, is written in its store by its own road: a role of
 *          initial_load, the parameters of a task, the subject of an email,
 *          a group of clients, a day of statistics, the description of a
 *          tool.
 *
 *            1. With its keys, first start: the class works and SECRET is
 *               read. After it, every store of the class has the marker of
 *               an encrypted store (the broker has three: __system__, its
 *               treedb and its queues), and SECRET is in no file.
 *            2. With the keys rotated: SECRET is read, and a second record
 *               is written with the new version.
 *            3. With the OLD copy of the file of keys, which lacks the
 *               second version. C_AUTHZ and C_TASK_MANAGER do not open their
 *               store, and the broker does not play: what they read is not
 *               what is there. The others go on, with the WARNING of the
 *               store.
 *               C_AUTHZ, C_TASK_MANAGER and the broker, once more with
 *               nothing in the store that says the second version (the
 *               marker was not written, or it is of an older SDK): only
 *               the load of the records finds it, and the class does not
 *               use the store either.
 *            4. With no `keys_file`, on_critical_error 0 (C_AUTHZ,
 *               C_TASK_MANAGER, C_EMAILSENDER): the yuno is up and the store
 *               is not used. C_AUTHZ has no treedb: local access only.
 *               C_TASK_MANAGER takes no task. C_EMAILSENDER takes no email,
 *               says that it is degraded, and an account set with a command
 *               sends nothing and breaks nothing.
 *               The broker exits: its C_TREEDB does.
 *            5. With no `keys_file` and the default on_critical_error: the
 *               yuno exits with code 0 at start up.
 *            6. With all its keys again: the two texts are read. The runs
 *               without keys damaged nothing.
 *            7. C_AUTHZ, C_TASK_MANAGER and the broker, with keys that only
 *               read ("encrypt": false): the store has no marker any more,
 *               and it has the encrypted records of before. With the old
 *               copy of those keys, and with none, the class does not use
 *               it. Up to 9d95a1dab it did, with what it could read.
 *
 *          Each class is a test of ctest: its name is the argument. With
 *          no argument, all of them.
 *
 *          In each run the ERRORs of the log are the ones listed, no more.
 *          Up to 7.45.0 the six classes had no `keys_file`: the text was
 *          in clear in their files.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <yunetas.h>
#include <c_mqtt_broker.h>
#include <c_emailsender.h>
#include <c_smtp_session.h>
#include <c_log_reader.h>
#include <c_webstats.h>
#include <c_program_runner.h>
#include "c_test_task_worker.h"
#include "test_work_dir.h"

/***************************************************************
 *              Constants
 ***************************************************************/
#define APP             "test_stores_keys_file"
#define APP_VERSION     "1.0.0"
#define APP_SUPPORT     "<support@artgins.com>"
#define APP_DOC         "keys_file in the classes with a store of their own"
#define APP_DATETIME    ""

#define MEM_MAX_BLOCK           0
#define MEM_MAX_SYSTEM_MEMORY   0

#define SECRET          "plain-text-0451"
#define SECRET_2        "plain-text-0452"
#define DAY             "2026-01-02"
#define DAY_2           "2026-01-03"

/*  An empty .tar.gz  */
#define TOOL_CONTENT64  "H4sIAAAAAAAC/+3BAQ0AAADCoPdPbQ43oAAAAAAAAAAAAIA3A5reHScAKAAA"
#define TOOL_BYTES      "\xc2\xa0\xf7\x4f\x6d\x0e\x37\xa0"      // a part of it
#define TOOL_SHA256     "272adeccafe73e7009d51f2ec2be9871db5e0eb14239f483ea429be26c3c6402"

/*  How a run of a child process ended  */
#define EXIT_OK         0
#define EXIT_FAILED     1
#define EXIT_AT_START   77      // the yuno exited with code 0 before its checks

/*  What a run does  */
typedef enum {
    RUN_CREATE_KEYS,    // the driver alone: makes the file of keys
    RUN_ROTATE_KEYS,    // the driver alone: a new version in it
    RUN_WRITE,          // the class writes SECRET, and reads it
    RUN_WRITE_2,        // the class reads SECRET, and writes SECRET_2
    RUN_READ,           // the class reads SECRET
    RUN_LAST,           // the class reads SECRET and SECRET_2
    RUN_CLOSED          // the class is up without its store
} run_t;

#define NO_KEYS_MASTER  "The store is encrypted and this yuno has no keys_file: its encrypted records are not read and its appends are refused"
#define AUTHZ_CLOSED    "The authz db cannot be opened, authz only to local access"
#define TASKS_CLOSED    "The store of the tasks is encrypted, and its keys do not read all of it (keys_file): the manager takes no task"
#define TASKS_LEFT_OUT  "Some tasks cannot be read from their store: they are left out"
#define BROKER_CLOSED   "The database of the broker is encrypted, and its keys do not read all of it (keys_file): the broker does not play"
#define NOT_CREATED     "Cannot create node, its id has records on disk that could not be loaded"
#define NO_ACCOUNT      "SMTP account not complete: emails are queued, NOT sent. Set it with the set-email-user command"
#define EMAIL_NO_QUEUE  "Email NOT queued: the queues are not open"
#define NOT_DECRYPTED   "Cannot read the record, it is encrypted and it cannot be decrypted"
#define NO_MESSAGE      "jn_msg NULL"
#define NOT_WHOLE_LIST  "Cannot load the whole history of a key of the list: the records read before the failure were handed, the list goes on with the next key"
#define NOT_WHOLE_TOPIC "treedb topic loaded WITHOUT the whole history of keys that cannot be read: their node is in memory only if its newest record was read, and a create of those ids is refused"

#define MAX_ERRORS      8

/***************************************************************
 *              Structures
 ***************************************************************/
typedef struct {
    const char *service;        // its name is the name of the case too
    const char *config;         // the services of the yuno: @WORK@, @KEYS@, @CRITICAL@
    int stores;                 // the stores it opens
    int (*write)(hgobj gobj, const char *text, int nth);
    json_t *(*read)(hgobj gobj, int nth);   // yours: what has the text `nth`, or the two
    void (*check_closed)(hgobj gobj);       // NULL: it has no life without its store
    BOOL old_keys_close;        // a file of keys that lacks a version closes the store
    BOOL exits_by_default;      // with no keys, and its default on_critical_error
    BOOL exits_always;          // with no keys, whatever its on_critical_error: the one of its stores is fixed
    BOOL reads_a_treedb;        // before it looks at the keys: the ERRORs of its records come first
    const char *errors[MAX_ERRORS];         // the ERRORs of a run that works
    const char *errors_closed[MAX_ERRORS];  // the ones of a run with no keys
    const char *errors_old[MAX_ERRORS];     // the ones of a run with the old keys
    const char *errors_unsaid[MAX_ERRORS];  // the ones with the old keys, when the store does not say its versions
    const char *errors_plain[MAX_ERRORS];   // the ones with no keys of a store that writes plain again
    BOOL no_errors_at_the_end;  // the last run logs none (the run with no keys left an account)
} case_t;

GOBJ_DEFINE_GCLASS(C_TEST_STORES_KEYS);

typedef struct {
    hgobj timer;
} PRIVATE_DATA;

/***************************************************************
 *              Prototypes
 ***************************************************************/
PRIVATE int write_role(hgobj gobj, const char *text, int nth);
PRIVATE json_t *read_roles(hgobj gobj, int nth);
PRIVATE void check_no_authz(hgobj gobj);
PRIVATE int write_task(hgobj gobj, const char *text, int nth);
PRIVATE json_t *read_tasks(hgobj gobj, int nth);
PRIVATE void check_no_tasks(hgobj gobj);
PRIVATE int write_email(hgobj gobj, const char *text, int nth);
PRIVATE json_t *read_emails(hgobj gobj, int nth);
PRIVATE void check_no_emails(hgobj gobj);
PRIVATE int write_group(hgobj gobj, const char *text, int nth);
PRIVATE json_t *read_groups(hgobj gobj, int nth);
PRIVATE void check_no_broker(hgobj gobj);
PRIVATE int write_day(hgobj gobj, const char *text, int nth);
PRIVATE json_t *read_days(hgobj gobj, int nth);
PRIVATE int write_tool(hgobj gobj, const char *text, int nth);
PRIVATE json_t *read_tools(hgobj gobj, int nth);

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE const case_t cases[] = {
    {
        .service = "authz",
        .config = "{'name': 'authz', 'gclass': 'C_AUTHZ', 'autostart': true, 'autoplay': true, 'kw': {"
            "'tranger_path': '@WORK@/authz_store', 'master': true, 'keys_file': '@KEYS@', @CRITICAL@"
            "'initial_load': {"
                "'roles': [{'id': 'root', 'description': '" SECRET "', 'realm_id': '*', 'service': '*', 'permission': '*'}],"
                "'users': [{'id': 'yuneta', 'roles': ['roles^root^users']}]"
            "}"
        "}},",
        .stores = 1,
        .write = write_role,
        .read = read_roles,
        .check_closed = check_no_authz,
        .old_keys_close = TRUE,
        .exits_by_default = TRUE,
        .errors_closed = {NO_KEYS_MASTER, AUTHZ_CLOSED},
        .errors_old = {AUTHZ_CLOSED},
        .errors_unsaid = {AUTHZ_CLOSED},
        .errors_plain = {AUTHZ_CLOSED}
    },
    {
        .service = "tasks",
        .config = "{'name': 'tasks', 'gclass': 'C_TASK_MANAGER', 'as_service': true, 'autostart': true, 'autoplay': true, 'kw': {"
            "'tranger_path': '@WORK@/tasks_store', 'keys_file': '@KEYS@', @CRITICAL@"
            "'kinds': {'ask': {'gobj_jobs': 'checked', 'build_jobs': 'build_jobs', 'worker_gclass': 'C_TEST_TASK_WORKER'}}"
        "}},",
        .stores = 1,
        .write = write_task,
        .read = read_tasks,
        .check_closed = check_no_tasks,
        .old_keys_close = TRUE,
        .exits_by_default = TRUE,
        .errors_closed = {NO_KEYS_MASTER, TASKS_CLOSED},
        .errors_old = {TASKS_CLOSED},
        .errors_unsaid = {TASKS_LEFT_OUT, TASKS_CLOSED},
        .errors_plain = {TASKS_CLOSED}
    },
    {
        .service = "emailsender",
        .config = "{'name': 'emailsender', 'gclass': 'C_EMAILSENDER', 'autostart': true, 'autoplay': true, 'kw': {"
            "'username': '', 'password': '', 'url': '', 'from': '', @CRITICAL@"
            "'tranger_path': '@WORK@/emails_store', 'tranger_database': 'emailsender',"
            "'topic_emails_queue': 'emails_queue', 'topic_emails_failed': 'emails_failed', 'tkey': 'tm',"
            "'keys_file': '@KEYS@'"
        "}},",
        .stores = 1,
        .write = write_email,
        .read = read_emails,
        .check_closed = check_no_emails,
        .errors = {NO_ACCOUNT},
        .errors_old = {NO_ACCOUNT, NOT_DECRYPTED, NO_MESSAGE},     // of the second email
        .errors_closed = {NO_KEYS_MASTER, EMAIL_NO_QUEUE},
        .no_errors_at_the_end = TRUE
    },
    {
        .service = "mqtt_broker",
        .config = "{'name': 'mqtt_broker', 'gclass': 'C_MQTT_BROKER', 'autostart': true, 'autoplay': true, 'kw': {"
            "@CRITICAL@'keys_file': '@KEYS@'"
        "}},"
        "{'name': 'authz', 'gclass': 'C_AUTHZ', 'autostart': true, 'autoplay': true,"
            " 'kw': {'tranger_path': '@WORK@/no_authz_store'}},"
        "{'name': '__top_side__', 'gclass': 'C_IOGATE', 'autostart': false, 'autoplay': false},",
        .stores = 3,
        .write = write_group,
        .read = read_groups,
        .check_closed = check_no_broker,
        .old_keys_close = TRUE,
        .exits_by_default = TRUE,
        .exits_always = TRUE,
        .reads_a_treedb = TRUE,
        .errors_old = {BROKER_CLOSED},
        .errors_unsaid = {BROKER_CLOSED},
        .errors_plain = {NOT_CREATED, BROKER_CLOSED}      // of the treedb of the system
    },
    {
        .service = "webstats",
        .config = "{'name': 'webstats', 'gclass': 'C_WEBSTATS', 'autostart': true, 'autoplay': true, 'kw': {"
            "'access_log_paths': ['@WORK@/access.log'], 'error_log_paths': ['@WORK@/error.log'],"
            "'fail2ban_log_path': '', 'whois_enabled': false, 'send_email': false, 'keep_days': 0,"
            "'tranger_path': '@WORK@/webstats_store', 'keys_file': '@KEYS@'"
        "}},",
        .stores = 1,
        .write = write_day,
        .read = read_days,
        .exits_by_default = TRUE
    },
    {
        .service = "program_runner",
        .config = "{'name': 'program_runner', 'gclass': 'C_PROGRAM_RUNNER', 'autostart': true, 'autoplay': false, 'kw': {"
            "'program': '/bin/true', 'tools': {'gen': '" TOOL_SHA256 "', 'gen_2': '" TOOL_SHA256 "'}, 'keys_file': '@KEYS@'"
        "}},",
        .stores = 1,
        .write = write_tool,
        .read = read_tools,
        .exits_by_default = TRUE,
        .errors_old = {NOT_DECRYPTED, NOT_WHOLE_LIST, NOT_WHOLE_TOPIC}      // of the second tool
    },
    {0}
};

PRIVATE char fixed_config[]= "\
{                                                                   \n\
    'yuno': {                                                       \n\
        'yuno_role': '" APP "',                                     \n\
        'tags': ['test', 'yunetas']                                 \n\
    }                                                               \n\
}                                                                   \n\
";
PRIVATE const char variable_config[]= "\
{                                                                   \n\
    'environment': {                                                \n\
        'work_dir': '@WORK@',                                       \n\
        'domain_dir': 'realm',                                      \n\
        'console_log_handlers': {},                                 \n\
        'daemon_log_handlers': {}                                   \n\
    },                                                              \n\
    'yuno': {                                                       \n\
        'autoplay': true,                                           \n\
        'required_services': [],                                    \n\
        'public_services': [],                                      \n\
        'service_descriptor': {},                                   \n\
        'realm_owner': 'test',                                      \n\
        'realm_id':    'test',                                      \n\
        'trace_levels': {}                                          \n\
    },                                                              \n\
    'services': [                                                   \n\
        @SERVICE@                                                   \n\
        {                                                           \n\
            'name': 'checked',                                      \n\
            'gclass': 'C_TEST_STORES_KEYS',                         \n\
            'default_service': true,                                \n\
            'autostart': true,                                      \n\
            'autoplay': true                                        \n\
        },                                                          \n\
        {                                                           \n\
            'name': '__input_side__',                               \n\
            'gclass': 'C_IOGATE',                                   \n\
            'autostart': false,                                     \n\
            'autoplay': false                                       \n\
        }                                                           \n\
    ]                                                               \n\
}                                                                   \n\
";

PRIVATE int s_result = 0;               // of this process
PRIVATE BOOL s_checked = FALSE;         // the checks of the run were made
PRIVATE int s_exiting_zero = 0;         // lines of an exit with code 0
PRIVATE const case_t *s_case = NULL;    // of this run
PRIVATE run_t s_run = RUN_READ;
PRIVATE const char *s_keys_file = NULL;
PRIVATE BOOL s_plain_again = FALSE;     // the store writes plain again
PRIVATE BOOL s_unsaid = FALSE;          // nothing in the store says the versions of its keys
PRIVATE int s_errors = 0;
PRIVATE char s_error_msgs[16][256];
PRIVATE int s_unread = 0;               // ERRORs of the records that are not read (reads_a_treedb, s_unsaid)

/***************************************************************
 *              Helpers of both processes
 ***************************************************************/
PRIVATE void check(BOOL ok, const char *what)
{
    printf("%s   %s\n", ok? "ok  ": "FAIL", what);
    if(!ok) {
        s_result = -1;
    }
}

/*
 *  Each `from` of s_config replaced by `to`. Static buffers: the config is
 *  made before the yuno sets its allocator
 */
PRIVATE char s_config[16*1024];

PRIVATE void replace_in_config(const char *from, const char *to)
{
    static char bf[sizeof(s_config)];
    char *at;
    while((at = strstr(s_config, from)) != NULL) {
        int len = snprintf(bf, sizeof(bf), "%.*s%s%s",
            (int)(at - s_config), s_config, to, at + strlen(from)
        );
        if(len < 0 || len >= (int)sizeof(bf)) {
            printf("FAIL   the config does not fit in its buffer\n");
            exit(EXIT_FAILED);
        }
        memcpy(s_config, bf, (size_t)len + 1);
    }
}

/***************************************************************
 *              Helpers of the process of a run
 ***************************************************************/
/*
 *  The msg of each ERROR (and up), and the exits with code 0
 */
PRIVATE int note_errors(void *h, int priority, const char *bf, size_t len)
{
    if(memmem(bf, len, "\"exiting\": \"0\"", strlen("\"exiting\": \"0\""))) {
        s_exiting_zero++;
    }
    if(priority > LOG_ERR) {
        return 0;
    }
    const char *mark = "\"msg\": \"";
    const char *msg = memmem(bf, len, mark, strlen(mark));
    if(!msg) {
        return 0;
    }
    msg += strlen(mark);
    const char *end = memchr(msg, '"', len - (size_t)(msg - bf));
    if(end && s_errors < (int)ARRAY_SIZE(s_error_msgs)) {
        char *noted = s_error_msgs[s_errors];
        snprintf(noted, sizeof(s_error_msgs[0]), "%.*s", (int)(end - msg), msg);
        if(s_case && (s_case->reads_a_treedb || s_unsaid) && s_run == RUN_CLOSED && (strcmp(noted, NOT_DECRYPTED) == 0 ||
                strcmp(noted, NOT_WHOLE_LIST) == 0 || strcmp(noted, NOT_WHOLE_TOPIC) == 0)) {
            s_unread++;
        } else {
            s_errors++;
        }
    }
    return 0;
}

PRIVATE void check_errors(void)
{
    static const char *none[MAX_ERRORS] = {0};
    const char *const *expected = none;

    if(s_case && s_run == RUN_CLOSED && empty_string(s_keys_file)) {
        expected = s_plain_again? s_case->errors_plain : s_case->errors_closed;
    } else if(s_case && strstr(s_keys_file, "_old.keys")) {
        expected = s_unsaid? s_case->errors_unsaid : s_case->errors_old;
    } else if(s_case && !(s_run == RUN_LAST && s_case->no_errors_at_the_end)) {
        expected = s_case->errors;
    }

    if(s_case && (s_case->reads_a_treedb || s_unsaid) && s_run == RUN_CLOSED) {
        check(s_unread > 0, "the records that are not read are said");
    }

    int n = 0;
    while(n < MAX_ERRORS && expected[n]) {
        n++;
    }
    BOOL ok = (n == s_errors);
    for(int i = 0; ok && i < n; i++) {
        ok = strcmp(expected[i], s_error_msgs[i]) == 0;
    }
    check(ok, "the ERRORs of the log are the expected ones");
    if(!ok) {
        for(int i = 0; i < s_errors; i++) {
            printf("         got: %s\n", s_error_msgs[i]);
        }
    }
}

/*
 *  An exit before the checks: the process that waits says if it was the
 *  expected end
 */
PRIVATE void at_exit_before_the_checks(void)
{
    if(!s_checked) {
        fflush(stdout);
        _exit(s_exiting_zero > 0? EXIT_AT_START : EXIT_FAILED);
    }
}

PRIVATE hgobj service_of(const char *name)
{
    return gobj_find_service(name, FALSE);
}

/*
 *  The answer of a command, its data owned; NULL when its result is not 0
 */
PRIVATE json_t *answer_of(hgobj gobj, const char *service, const char *command, json_t *kw)
{
    json_t *resp = gobj_command(service_of(service), command, kw, gobj);
    json_t *data = NULL;
    if(kw_get_int(gobj, resp, "result", -99, 0) == 0) {
        data = json_incref(json_object_get(resp, "data"));
    } else {
        printf("         %s: %s\n", command, kw_get_str(gobj, resp, "comment", "", 0));
    }
    JSON_DECREF(resp)
    return data;
}

PRIVATE json_t *tranger_of(hgobj gobj, const char *service)
{
    hgobj gobj_tranger = service_of(service);
    return gobj_tranger? gobj_read_pointer_attr(gobj_tranger, "tranger") : NULL;
}

PRIVATE BOOL has_text(json_t *jn, const char *text)
{
    char *s = jn? json2uglystr(jn) : NULL;
    BOOL found = s && strstr(s, text);
    GBMEM_FREE(s)
    return found;
}

/***************************************************************
 *              C_AUTHZ
 ***************************************************************/
PRIVATE int write_role(hgobj gobj, const char *text, int nth)
{
    if(nth == 1) {
        return 0;       // written by the initial_load
    }
    json_t *node = gobj_create_node(
        service_of("treedb_authzs"),
        "roles",
        json_pack("{s:s, s:s, s:s, s:s, s:s}",
            "id", "second", "description", text, "realm_id", "*", "service", "*", "permission", "read"
        ),
        0,
        gobj
    );
    int ret = node? 0 : -1;
    JSON_DECREF(node)
    return ret;
}

PRIVATE json_t *read_roles(hgobj gobj, int nth)
{
    return gobj_list_nodes(service_of("treedb_authzs"), "roles", 0, 0, gobj);
}

PRIVATE void check_no_authz(hgobj gobj)
{
    check(service_of("treedb_authzs") == NULL, "there is no treedb of the users");
    check(service_of("tranger_authz") == NULL, "nor its store");
}

/***************************************************************
 *              C_TASK_MANAGER
 ***************************************************************/
/*
 *  A task that waits for an answer: its record stays
 */
PRIVATE json_t *build_jobs(hgobj gobj, const char *lmethod, json_t *kw, hgobj src)
{
    KW_DECREF(kw)
    return json_pack("[{s:{s:s, s:[s,s]}, s:s}]",
        "question",
            "text", "go on?",
            "options", "yes", "no",
        "result", "answer_result"
    );
}

PRIVATE int write_task(hgobj gobj, const char *text, int nth)
{
    json_t *record = answer_of(gobj, "tasks", "create-task",
        json_pack("{s:s, s:{s:s}}", "task_kind", "ask", "task_params", "text", text)
    );
    int ret = record? 0 : -1;
    JSON_DECREF(record)
    return ret;
}

PRIVATE json_t *read_tasks(hgobj gobj, int nth)
{
    return answer_of(gobj, "tasks", "list-tasks", 0);
}

PRIVATE void check_no_tasks(hgobj gobj)
{
    check(!gobj_read_bool_attr(service_of("tasks"), "tasks_ready"), "the manager takes no task");
    check(write_task(gobj, SECRET_2, 2) < 0, "create-task is refused");
}

/***************************************************************
 *              C_EMAILSENDER
 ***************************************************************/
PRIVATE int write_email(hgobj gobj, const char *text, int nth)
{
    return gobj_send_event(service_of("emailsender"), EV_SEND_EMAIL,
        json_pack("{s:s, s:s, s:s}", "to", "reader@example.com", "subject", text, "body", text),
        gobj
    );
}

PRIVATE json_t *read_emails(hgobj gobj, int nth)
{
    return answer_of(gobj, "emailsender", "list-queues", 0);
}

PRIVATE void check_no_emails(hgobj gobj)
{
    check(strcmp(gobj_read_str_attr(gobj_yuno(), "health_why"), "queues_not_open") == 0,
        "the yuno is degraded: queues_not_open");
    check(write_email(gobj, SECRET_2, 2) < 0, "an email is refused");

    json_t *resp = gobj_command(service_of("emailsender"), "set-email-user",
        json_pack("{s:s, s:s, s:s, s:s}",
            "username", "u", "password", "p", "url", "tcp://127.0.0.1:1", "from", "u@example.com"
        ),
        gobj
    );
    check(strstr(kw_get_str(gobj, resp, "comment", "", 0), "the queues of the emails are not open") != NULL,
        "an account that is complete: its answer says that no email is sent");
    JSON_DECREF(resp)
    check(strcmp(gobj_read_str_attr(gobj_yuno(), "health_why"), "queues_not_open") == 0,
        "and the yuno is still degraded");
}

/***************************************************************
 *              C_MQTT_BROKER
 ***************************************************************/
PRIVATE int write_group(hgobj gobj, const char *text, int nth)
{
    json_t *node = gobj_create_node(
        service_of("treedb_mqtt_broker"),
        "client_groups",
        json_pack("{s:s, s:s, s:s}",
            "id", nth == 1? "first" : "second", "description", text, "language", "en"
        ),
        0,
        gobj
    );
    int ret = node? 0 : -1;
    JSON_DECREF(node)
    return ret;
}

PRIVATE json_t *read_groups(hgobj gobj, int nth)
{
    return gobj_list_nodes(service_of("treedb_mqtt_broker"), "client_groups", 0, 0, gobj);
}

PRIVATE void check_no_broker(hgobj gobj)
{
    check(!gobj_is_playing(service_of("mqtt_broker")), "the broker does not play");
    check(service_of("treedb_mqtt_broker") == NULL, "there is no treedb of its clients");
    json_t *resp = gobj_command(service_of("mqtt_broker"), "list-sessions", 0, gobj);
    check(kw_get_int(gobj, resp, "result", 0, 0) == -1 &&
        strstr(kw_get_str(gobj, resp, "comment", "", 0), "its database is not open") != NULL,
        "and its commands say why");
    JSON_DECREF(resp)
}

/***************************************************************
 *              C_WEBSTATS
 ***************************************************************/
PRIVATE int write_day(hgobj gobj, const char *text, int nth)
{
    json_t *tranger = tranger_of(gobj, "tranger_webstats");
    md2_record_ex_t md = {0};
    return tranger? tranger2_append_record(tranger, "daily_stats", 0, 0, &md,
        json_pack("{s:s, s:s, s:{s:i}, s:{s:i}}",
            "date", nth == 1? DAY : DAY_2, "note", text, "totals", "requests", 1, "errors", "total", 0
        )
    ) : -1;
}

PRIVATE json_t *read_days(hgobj gobj, int nth)
{
    return answer_of(gobj, "webstats", nth == 1?
        "get-report report_date=" DAY : "get-report report_date=" DAY_2, 0
    );
}

/***************************************************************
 *              C_PROGRAM_RUNNER
 ***************************************************************/
PRIVATE int write_tool(hgobj gobj, const char *text, int nth)
{
    json_t *resp = gobj_command(service_of("program_runner"), "install-tool",
        json_pack("{s:s, s:s, s:s}",
            "tool", nth == 1? "gen" : "gen_2", "description", text, "content64", TOOL_CONTENT64
        ),
        gobj
    );
    int ret = (int)kw_get_int(gobj, resp, "result", -99, 0);
    JSON_DECREF(resp)
    return ret;
}

PRIVATE json_t *read_tools(hgobj gobj, int nth)
{
    json_t *tranger = tranger_of(gobj, "tranger_program_runner");
    return tranger? json_incref(treedb_get_node(tranger, "treedb_program_runner", "tools", nth == 1? "gen" : "gen_2")) : NULL;
}

/***************************************************************
 *              The driver
 ***************************************************************/
PRIVATE void run_checks(hgobj gobj)
{
    if(s_run == RUN_CREATE_KEYS || s_run == RUN_ROTATE_KEYS) {
        json_t *info = s_run == RUN_CREATE_KEYS?
            tranger2_keys_file_create(gobj, s_keys_file) :
            tranger2_keys_file_rotate(gobj, s_keys_file);
        check(info != NULL, s_run == RUN_CREATE_KEYS? "a file of keys" : "a new version of the keys");
        JSON_DECREF(info)
        return;
    }

    if(s_run == RUN_CLOSED) {
        s_case->check_closed(gobj);
        return;
    }

    if(s_run == RUN_WRITE) {
        check(s_case->write(gobj, SECRET, 1) == 0, "the text is written");
    }
    json_t *data = s_case->read(gobj, 1);
    check(has_text(data, SECRET), "the text is read");
    JSON_DECREF(data)
    if(s_run == RUN_LAST) {
        data = s_case->read(gobj, 2);
        check(has_text(data, SECRET_2), "the second text is read, the one of the new version of the keys");
        JSON_DECREF(data)
    }
    if(s_run == RUN_WRITE_2) {
        check(s_case->write(gobj, SECRET_2, 2) == 0, "a second text is written, with the new version of the keys");
    }
}

PRIVATE void mt_create(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    priv->timer = gobj_create_pure_child(gobj_name(gobj), C_TIMER, 0, gobj);
}

PRIVATE int mt_start(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    gobj_start(priv->timer);
    return 0;
}

PRIVATE int mt_stop(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    gobj_stop(priv->timer);
    return 0;
}

PRIVATE int mt_play(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    set_timeout(priv->timer, 50);       // every service plays by then
    return 0;
}

PRIVATE int mt_pause(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    clear_timeout(priv->timer);
    return 0;
}

PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    run_checks(gobj);
    check_errors();
    s_checked = TRUE;
    set_yuno_must_die();
    KW_DECREF(kw)
    return 0;
}

PRIVATE const sdata_desc_t attrs_table[] = {
SDATA_END()
};

PRIVATE const GMETHODS gmt = {
    .mt_create = mt_create,
    .mt_start  = mt_start,
    .mt_stop   = mt_stop,
    .mt_play   = mt_play,
    .mt_pause  = mt_pause,
};

PRIVATE LMETHOD lmt[] = {
    {"build_jobs", build_jobs, 0},
    {0, 0, 0}
};

PRIVATE int register_yuno_and_more(void)
{
    int result = 0;

    ev_action_t st_idle[] = {
        {EV_TIMEOUT, ac_timeout, 0},
        {0, 0, 0}
    };
    states_t states[] = {
        {ST_IDLE, st_idle},
        {0, 0}
    };
    event_type_t event_types[] = {
        {EV_TIMEOUT,    0},
        {0, 0}
    };
    hgclass gc = gclass_create(
        C_TEST_STORES_KEYS,
        event_types,
        states,
        &gmt,
        lmt,
        attrs_table,
        sizeof(PRIVATE_DATA),
        0,                          // authz_table
        0,                          // command_table
        0,                          // trace_level
        0                           // gclass_flag
    );
    result += gc? 0 : -1;
    result += register_c_test_task_worker();
    result += register_c_mqtt_broker();
    result += register_c_smtp_session();
    result += register_c_emailsender();
    result += register_c_log_reader();
    result += register_c_webstats();
    result += register_c_program_runner();
    return result;
}

/*
 *  Every permission: the subject is the stores, not who asks
 */
PRIVATE BOOL allow_all(hgobj gobj, const char *authz, json_t *kw, hgobj src)
{
    KW_DECREF(kw)
    return TRUE;
}

/***************************************************************
 *  The yuno of a run, in its own process: never returns
 ***************************************************************/
PRIVATE void run_yuno(
    int argc, char *argv[],
    const case_t *a_case,       // NULL: the driver alone
    run_t run,
    const char *work_dir,
    const char *keys_file,      // "" with no keys
    const char *critical        // text of the config
)
{
    s_case = a_case;
    s_run = run;
    s_keys_file = keys_file;
    s_result = 0;

    snprintf(s_config, sizeof(s_config), "%s", variable_config);
    replace_in_config("@SERVICE@", a_case? a_case->config : "");
    replace_in_config("@CRITICAL@", critical);
    replace_in_config("@KEYS@", keys_file);
    replace_in_config("@WORK@", work_dir);

    glog_init();
    gobj_log_add_handler("stdout", "stdout", LOG_OPT_UP_WARNING, 0);
    gobj_log_register_handler("note_errors", 0, note_errors, 0);
    gobj_log_add_handler("note_errors", "note_errors", LOG_OPT_ALL, 0);

    unsigned long memory_check_list[] = {0, 0};
    set_memory_check_list(memory_check_list);
    set_auto_kill_time(20);     // a hang must not hang the suite

    helper_quote2doublequote(fixed_config);
    helper_quote2doublequote(s_config);

    atexit(at_exit_before_the_checks);

    yuneta_setup(
        NULL,                   // persistent_attrs
        NULL,                   // command_parser
        NULL,                   // stats_parser
        allow_all,
        NULL,                   // authentication_parser
        MEM_MAX_BLOCK,
        MEM_MAX_SYSTEM_MEMORY
    );

    int ret = yuneta_entry_point(
        argc, argv,
        APP, APP_VERSION, APP_SUPPORT, APP_DOC, APP_DATETIME,
        fixed_config,
        s_config,
        register_yuno_and_more,
        NULL                    // cleaning
    );
    check(ret == 0, "the yuno ends well");
    if(get_cur_system_memory() != 0) {
        check(FALSE, "no memory is left");
        print_track_mem();
    }
    fflush(stdout);
    _exit(s_checked && s_result == 0? EXIT_OK : EXIT_FAILED);
}

/***************************************************************
 *  A run, and how it must end
 ***************************************************************/
PRIVATE void run_case(
    int argc, char *argv[],
    const char *what,
    const case_t *a_case,
    run_t run,
    const char *work_dir,
    const char *keys_file,
    const char *critical,
    int expected
)
{
    printf("\n--> %s: %s\n", a_case? a_case->service : "keys", what);
    fflush(stdout);

    pid_t pid = fork();
    if(pid == 0) {
        run_yuno(argc, argv, a_case, run, work_dir, keys_file, critical);
    }
    int status = 0;
    if(pid < 0 || waitpid(pid, &status, 0) != pid) {
        printf("FAIL   no process for the run: %s\n", strerror(errno));
        s_result = -1;
        return;
    }
    int code = WIFEXITED(status)? WEXITSTATUS(status) : -1;
    if(expected == EXIT_AT_START) {
        check(code == EXIT_AT_START, "the yuno exits with code 0 at start up");
    } else {
        check(code == expected, "the run ends as expected");
    }
    if(code == -1) {
        printf("         killed by the signal %d\n", WTERMSIG(status));
    }
}

/***************************************************************
 *  The files that a class left
 ***************************************************************/
PRIVATE int s_stores = 0;
PRIVATE int s_encrypted = 0;
PRIVATE int s_with_text = 0;

PRIVATE int look_at_file(const char *path, const struct stat *st, int type, struct FTW *ftw)
{
    if(type != FTW_F) {
        return 0;
    }
    const char *name = path + ftw->base;
    if(strcmp(name, "__timeranger2__.json") == 0) {
        s_stores++;
    } else if(strcmp(name, "__timeranger2__.encrypted") == 0) {
        s_encrypted++;
    }

    static char bf[1024*1024];
    FILE *f = fopen(path, "r");
    size_t size = f? fread(bf, 1, sizeof(bf), f) : 0;
    if(!f || size != (size_t)st->st_size) {
        printf("FAIL   cannot read the whole of %s\n", path);
        s_result = -1;
    }
    /*  SECRET and SECRET_2 share this part  */
    if(size && memmem(bf, size, "plain-text-04", strlen("plain-text-04"))) {
        printf("         in clear: %s\n", path);
        s_with_text++;
    }
    if(size && memmem(bf, size, TOOL_BYTES, sizeof(TOOL_BYTES) - 1)) {
        printf("         the archive of the tool, in clear: %s\n", path);
        s_with_text++;
    }
    if(f) {
        fclose(f);
    }
    return 0;
}

PRIVATE void check_files(const case_t *a_case, const char *work_dir)
{
    s_stores = s_encrypted = s_with_text = 0;
    if(nftw(work_dir, look_at_file, 16, FTW_PHYS) < 0) {
        check(FALSE, "the files of the class are walked");
    }
    check(s_stores == a_case->stores, "the class opened its stores");
    check(s_encrypted == a_case->stores, "every one of them is marked as encrypted");
    check(s_with_text == 0, "the text is in no file, nor the archive of a tool");
}

/*
 *  What says in a store the versions of its keys
 */
PRIVATE int s_markers = 0;

PRIVATE int remove_marker(const char *path, const struct stat *st, int type, struct FTW *ftw)
{
    const char *name = path + ftw->base;
    if(type == FTW_F && (strcmp(name, "__timeranger2__.encrypted") == 0 ||
            strcmp(name, "__timeranger2__.known_keys") == 0)) {
        if(unlink(path) == 0) {
            s_markers++;
        }
    }
    return 0;
}

/*
 *  With `more`, a text of json that goes at the end of its dict
 */
PRIVATE int copy_file_of_keys(const char *from, const char *to, const char *more)
{
    char bf[4096];
    FILE *in = fopen(from, "r");
    size_t size = in? fread(bf, 1, sizeof(bf) - 100, in) : 0;
    if(in) {
        fclose(in);
    }
    while(size > 0 && more && bf[size - 1] != '}') {
        size--;
    }
    if(size > 0 && more) {
        size += (size_t)snprintf(bf + size - 1, 100, "%s}", more) - 1;
    }
    int fd = open(to, O_WRONLY|O_CREAT|O_EXCL, 0600);
    ssize_t written = fd >= 0? write(fd, bf, size) : -1;
    if(fd >= 0) {
        close(fd);
    }
    return size > 0 && written == (ssize_t)size? 0 : -1;
}

/***************************************************************
 *  A class, from its first start with keys to the last one
 ***************************************************************/
PRIVATE void test_class(int argc, char *argv[], const case_t *a_case)
{
    char work_dir[PATH_MAX];
    char keys_file[PATH_MAX];
    char old_keys_file[PATH_MAX];
    char file[NAME_MAX];

    build_path(work_dir, sizeof(work_dir), test_work_dir(), a_case->service, NULL);
    snprintf(file, sizeof(file), "%s.keys", a_case->service);
    build_path(keys_file, sizeof(keys_file), test_work_dir(), file, NULL);
    snprintf(file, sizeof(file), "%s_old.keys", a_case->service);
    build_path(old_keys_file, sizeof(old_keys_file), test_work_dir(), file, NULL);
    mkdir(work_dir, 0700);
    if(strcmp(a_case->service, "authz") == 0) {
        /*  With a path given, C_AUTHZ takes a directory that is there  */
        char store[PATH_MAX];
        build_path(store, sizeof(store), work_dir, "authz_store", NULL);
        mkdir(store, 0700);
    }

    const char *no_exit = "'on_critical_error': 0,";

    run_case(argc, argv, "its file of keys", NULL, RUN_CREATE_KEYS, work_dir, keys_file, "", EXIT_OK);
    run_case(argc, argv, "1. with its keys, first start", a_case, RUN_WRITE, work_dir, keys_file, "", EXIT_OK);
    check_files(a_case, work_dir);

    check(copy_file_of_keys(keys_file, old_keys_file, NULL) == 0, "a copy of the file of keys");
    run_case(argc, argv, "a rotation", NULL, RUN_ROTATE_KEYS, work_dir, keys_file, "", EXIT_OK);
    run_case(argc, argv, "2. with the keys rotated", a_case, RUN_WRITE_2, work_dir, keys_file, "", EXIT_OK);
    check_files(a_case, work_dir);

    if(a_case->old_keys_close) {
        run_case(argc, argv, "3. with the old copy of the keys", a_case, RUN_CLOSED, work_dir, old_keys_file, no_exit, EXIT_OK);
        run_case(argc, argv, "3. the same, default on_critical_error", a_case, RUN_CLOSED, work_dir, old_keys_file, "", EXIT_AT_START);
        s_markers = 0;
        nftw(work_dir, remove_marker, 16, FTW_PHYS);
        check(s_markers >= a_case->stores, "nothing in the stores says the versions of their keys");
        s_unsaid = TRUE;
        run_case(argc, argv, "3. the same, and the store does not say its versions", a_case, RUN_CLOSED, work_dir, old_keys_file, no_exit, EXIT_OK);
        s_unsaid = FALSE;
    } else {
        run_case(argc, argv, "3. with the old copy of the keys", a_case, RUN_READ, work_dir, old_keys_file, "", EXIT_OK);
    }

    if(a_case->check_closed && !a_case->exits_always) {
        run_case(argc, argv, "4. with no keys", a_case, RUN_CLOSED, work_dir, "", no_exit, EXIT_OK);
    }
    if(a_case->exits_by_default) {
        run_case(argc, argv, "5. with no keys, default on_critical_error", a_case, RUN_CLOSED, work_dir, "", "", EXIT_AT_START);
    }

    run_case(argc, argv, "6. with its keys again", a_case, RUN_LAST, work_dir, keys_file, "", EXIT_OK);
    check_files(a_case, work_dir);

    if(a_case->old_keys_close) {
        const char *plain = ", \"encrypt\": false";
        char plain_file[PATH_MAX];
        char plain_old_file[PATH_MAX];
        snprintf(file, sizeof(file), "%s_plain.keys", a_case->service);
        build_path(plain_file, sizeof(plain_file), test_work_dir(), file, NULL);
        snprintf(file, sizeof(file), "%s_plain_old.keys", a_case->service);
        build_path(plain_old_file, sizeof(plain_old_file), test_work_dir(), file, NULL);
        check(copy_file_of_keys(keys_file, plain_file, plain) == 0 &&
            copy_file_of_keys(old_keys_file, plain_old_file, plain) == 0, "the same keys, that only read");
        s_plain_again = TRUE;
        run_case(argc, argv, "7. the store writes plain again", a_case, RUN_LAST, work_dir, plain_file, "", EXIT_OK);
        run_case(argc, argv, "7. with the old copy of the keys", a_case, RUN_CLOSED, work_dir, plain_old_file, no_exit, EXIT_OK);
        run_case(argc, argv, "7. with no keys", a_case, RUN_CLOSED, work_dir, "", no_exit, EXIT_OK);
        run_case(argc, argv, "7. the same, default on_critical_error", a_case, RUN_CLOSED, work_dir, "", "", EXIT_AT_START);
        s_plain_again = FALSE;
    }
}

/***************************************************************************
 *              Main
 ***************************************************************************/
int main(int argc, char *argv[])
{
    if(!test_work_dir_create(APP)) {
        return EXIT_FAILED;     // Error already said
    }

    /*  The argument is of the test, not of its yunos  */
    const char *only = argc > 1? argv[1] : NULL;
    argc = 1;
    int tested = 0;
    for(int i = 0; cases[i].service; i++) {
        if(!only || strcmp(only, cases[i].service) == 0) {
            test_class(argc, argv, &cases[i]);
            tested++;
        }
    }
    check(tested > 0, "there is a class to test");

    if(s_result == 0) {
        test_work_dir_remove();
    } else {
        printf("\nThe files of the test stay in %s\n", test_work_dir());
    }
    printf("\n%s: %s\n", APP, s_result == 0? "PASS" : "FAIL");
    return s_result == 0? EXIT_OK : EXIT_FAILED;
}
