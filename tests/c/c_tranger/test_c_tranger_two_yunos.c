/****************************************************************************
 *          test_c_tranger_two_yunos.c
 *
 *  A store with its master in one yuno and its follower in another one: two
 *  processes, each with its loop, as in a node. What the follower keeps open
 *  has a ceiling (half of its limit of open files), and the feed goes on
 *  while the follower closes files to stay under it.
 *
 *  timeranger2/test_fd_cache_limit has the same with the library alone, the
 *  master and the follower in one process.
 *
 *  The master writes KEYS keys, says that they are there, and goes on with a
 *  record more of FEED_KEYS of them each ROUND_MSEC, until it is stopped. The
 *  follower has a limit of SOFT_LIMIT files, not enough for two descriptors
 *  of each key. It opens after the second of the last write: what was written
 *  in the second of its open is given to its feed, and each key of the feed
 *  has three descriptors with no ceiling (DECISIONS.md).
 *
 *      1. A live list of every key gives the records of before and then the
 *         ones that the master writes. The records of each key come as 1, 2,
 *         3..., with no gap and none twice.
 *      2. After FIRST_ROUNDS rounds the follower loads every key two times.
 *         At no record it has more than the ceiling open (and the three
 *         descriptors of each key of the feed, which are not of the cache),
 *         and nothing says "TOO MANY OPEN FILES".
 *      3. The feed gives LAST_ROUNDS rounds more.
 *      4. The two yunos end in order, with no error in their logs and no
 *         memory left.
 *
 *          Copyright (c) 2027, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <signal.h>
#include <limits.h>
#include <unistd.h>
#include <dirent.h>
#include <poll.h>
#include <sys/wait.h>
#include <sys/resource.h>

#include <yunetas.h>
#include <testing.h>

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define APP_NAME        "test_c_tranger_two_yunos"
#define APP_DOC         "A store with its master and its follower in two yunos"
#define APP_VERSION     "1.0.0"
#define APP_SUPPORT     "<support@artgins.com>"
#define APP_DATETIME    __DATE__ " " __TIME__

#define MEM_MAX_BLOCK           0       // use default
#define MEM_MAX_SYSTEM_MEMORY   0       // use default

#define DATABASE        "tr_c_tranger_two_yunos"
#define TOPIC_NAME      "topic_two_yunos"
#define KEYS            400
#define FEED_KEYS       10
#define BEFORE          2       // records of each key written before the follower is there
#define FIRST_ROUNDS    3
#define LAST_ROUNDS     3
#define ROUND_MSEC      100
#define OLD_MSEC        1100        // the keys are of a second before the one of the follower
#define DAY1            946684800   // 2000-01-01
#define SOFT_LIMIT      512
#define CEILING         (SOFT_LIMIT/2 + SOFT_LIMIT/16)  // half of the limit, and an eighth of that between two counts

/***************************************************************************
 *              Data
 ***************************************************************************/
PRIVATE int result = 0;
PRIVATE BOOL is_master = FALSE;     // which of the two yunos this process is
PRIVATE int ready_fd = -1;          // the master: where it says that the keys are there
PRIVATE char path_root[PATH_MAX];

GOBJ_DEFINE_GCLASS(C_STORE_WRITER);
GOBJ_DEFINE_GCLASS(C_STORE_FOLLOWER);
GOBJ_DEFINE_EVENT(EV_LOAD_EVERY_KEY);
GOBJ_DEFINE_EVENT(EV_THE_FEED_GOES_ON);

/***************************************************************************
 *              Configuration
 ***************************************************************************/
PRIVATE char fixed_config[]= "\
{                                                                   \n\
    'yuno': {                                                       \n\
        'yuno_role': '"APP_NAME"',                                  \n\
        'tags': ['test', 'yunetas']                                 \n\
    }                                                               \n\
}                                                                   \n\
";

#define VARIABLE_CONFIG(gclass) "\
{                                                                   \n\
    'environment': {                                                \n\
        'work_dir': '/tmp',                                         \n\
        'domain_dir': '"APP_NAME"',                                 \n\
        'console_log_handlers': {                                   \n\
        },                                                          \n\
        'daemon_log_handlers': {                                    \n\
        }                                                           \n\
    },                                                              \n\
    'yuno': {                                                       \n\
        'autoplay': true,                                           \n\
        'required_services': [],                                    \n\
        'public_services': [],                                      \n\
        'service_descriptor': {                                     \n\
        },                                                          \n\
        'trace_levels': {                                           \n\
        }                                                           \n\
    },                                                              \n\
    'services': [                                                   \n\
        {                                                           \n\
            'name': 'test',                                         \n\
            'gclass': '" gclass "',                                 \n\
            'default_service': true,                                \n\
            'autostart': true,                                      \n\
            'autoplay': true                                        \n\
        }                                                           \n\
    ]                                                               \n\
}                                                                   \n\
"
PRIVATE char master_config[] = VARIABLE_CONFIG("C_STORE_WRITER");
PRIVATE char follower_config[] = VARIABLE_CONFIG("C_STORE_FOLLOWER");

/***************************************************************************
 *              Helpers of the two
 ***************************************************************************/
PRIVATE void failed(const char *what, int got, int expected)
{
    printf("%sERROR --> %s%s: %d, expected %d\n", On_Red BWhite, what, Color_Off, got, expected);
    result += -1;
}

PRIVATE hgobj create_tranger(hgobj gobj)
{
    return gobj_create_service(
        "tranger",
        C_TRANGER,
        json_pack("{s:s, s:s, s:b, s:s}",
            "path", path_root,
            "database", DATABASE,
            "master", is_master,
            "filename_mask", "%Y-%m-%d"
        ),
        gobj
    );
}

PRIVATE sdata_desc_t no_attrs[] = {
SDATA_END()
};




                    /***************************
                     *      The master
                     ***************************/




typedef struct {
    hgobj gobj_tranger;
    hgobj timer;
    json_t *tranger;
    int records;        // written in each of the keys of the feed
} WRITER_DATA;

PRIVATE int append_one(json_t *tranger, int k, int seq)
{
    char key[32];
    snprintf(key, sizeof(key), "key%04d", k);
    md2_record_ex_t md = {0};
    return tranger2_append_record(tranger, TOPIC_NAME, (uint64_t)(DAY1 + seq), 0, &md,
        json_pack("{s:s, s:I, s:i}", "id", key, "tm", (json_int_t)(DAY1 + seq), "seq", seq)
    );
}

PRIVATE void writer_mt_create(hgobj gobj)
{
    WRITER_DATA *priv = gobj_priv_data(gobj);

    priv->gobj_tranger = create_tranger(gobj);
    priv->timer = gobj_create_pure_child("rounds", C_TIMER0, 0, gobj);
}

PRIVATE int writer_mt_start(hgobj gobj)
{
    WRITER_DATA *priv = gobj_priv_data(gobj);

    gobj_start(priv->gobj_tranger);
    gobj_start(priv->timer);
    return 0;
}

PRIVATE int writer_mt_stop(hgobj gobj)
{
    WRITER_DATA *priv = gobj_priv_data(gobj);

    clear_timeout0(priv->timer);
    gobj_stop(priv->timer);
    gobj_stop(priv->gobj_tranger);
    return 0;
}

PRIVATE int writer_mt_play(hgobj gobj)
{
    WRITER_DATA *priv = gobj_priv_data(gobj);

    priv->tranger = gobj_read_pointer_attr(priv->gobj_tranger, "tranger");
    if(!tranger2_create_topic(
            priv->tranger, TOPIC_NAME, "id", "tm",
            json_pack("{s:s}", "filename_mask", "%Y-%m-%d"),
            sf_string_key,
            json_pack("{s:s, s:I, s:i}", "id", "", "tm", (json_int_t)0, "seq", 0),
            0)) {
        failed("the topic is created", 0, 1);
    }
    for(int k = 0; k < KEYS; k++) {
        for(int seq = 1; seq <= BEFORE; seq++) {
            if(append_one(priv->tranger, k, seq) < 0) {
                failed("a record is written", 0, 1);
            }
        }
    }
    priv->records = BEFORE;
    set_timeout0(priv->timer, OLD_MSEC);
    return 0;
}

PRIVATE int writer_mt_pause(hgobj gobj)
{
    WRITER_DATA *priv = gobj_priv_data(gobj);

    clear_timeout0(priv->timer);
    return 0;
}

PRIVATE int ac_tell_the_follower(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    WRITER_DATA *priv = gobj_priv_data(gobj);

    if(write(ready_fd, "r", 1) != 1) {
        failed("the follower is told", 0, 1);
    }
    set_timeout_periodic0(priv->timer, ROUND_MSEC);
    KW_DECREF(kw)
    return 0;
}

PRIVATE int ac_write_a_round(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    WRITER_DATA *priv = gobj_priv_data(gobj);

    priv->records++;
    for(int k = 0; k < FEED_KEYS; k++) {
        if(append_one(priv->tranger, k, priv->records) < 0) {
            failed("a record of a round is written", 0, 1);
        }
    }
    KW_DECREF(kw)
    return 0;
}

PRIVATE const GMETHODS writer_gmt = {
    .mt_create = writer_mt_create,
    .mt_start = writer_mt_start,
    .mt_stop = writer_mt_stop,
    .mt_play = writer_mt_play,
    .mt_pause = writer_mt_pause,
};

PRIVATE int register_c_store_writer(void)
{
    ev_action_t st_idle[] = {
        {EV_TIMEOUT,            ac_tell_the_follower,   0},
        {EV_TIMEOUT_PERIODIC,   ac_write_a_round,       0},
        {EV_STOPPED,            0,                      0},
        {0, 0, 0}
    };
    states_t states[] = {
        {ST_IDLE,   st_idle},
        {0, 0}
    };
    event_type_t event_types[] = {
        {EV_TIMEOUT,            0},
        {EV_TIMEOUT_PERIODIC,   0},
        {EV_STOPPED,            0},
        {0, 0}
    };
    return gclass_create(
        C_STORE_WRITER, event_types, states, &writer_gmt,
        0, no_attrs, sizeof(WRITER_DATA), 0, 0, 0, 0
    )? 0 : -1;
}




                    /***************************
                     *      The follower
                     ***************************/




typedef struct {
    hgobj gobj_tranger;
    json_t *tranger;
    json_t *live_list;
    int base;                   // descriptors open before the first list
    int live[KEYS];             // the last record of each key that the live list gave
    int loaded[KEYS];           // the same of the list that loads every key
    int out_of_order;
    int most_held;              // the most descriptors that a list had open while it loaded
    int rounds;                 // records of the last key of the feed after the load
} FOLLOWER_DATA;

PRIVATE int count_open_fds(void)
{
    DIR *d = opendir("/proc/self/fd");
    if(!d) {
        return -1;
    }
    int n = 0;
    struct dirent *e;
    while((e = readdir(d))) {
        if(e->d_name[0] != '.') {
            n++;
        }
    }
    closedir(d);
    return n - 1;   // not the one of this listing
}

/*
 *  The records of a key come as 1, 2, 3...
 */
PRIVATE void note_record(FOLLOWER_DATA *priv, int *last, const char *key, json_t *record)
{
    int held = count_open_fds() - priv->base;
    if(held > priv->most_held) {
        priv->most_held = held;
    }

    int k = (strncmp(key, "key", 3) == 0)? atoi(key + 3) : -1;
    if(k < 0 || k >= KEYS || kw_get_int(0, record, "seq", 0, KW_REQUIRED) != last[k] + 1) {
        priv->out_of_order++;
        return;
    }
    last[k]++;
}

PRIVATE int live_record_callback(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list,
    json_int_t rowid,
    md2_record_ex_t *md_record,
    json_t *record
)
{
    hgobj gobj = gobj_find_service("test", TRUE);
    FOLLOWER_DATA *priv = gobj_priv_data(gobj);

    note_record(priv, priv->live, key, record);
    if(!(md_record->system_flag & sf_loading_from_disk) && atoi(key + 3) == FEED_KEYS - 1) {
        priv->rounds++;
        if(priv->rounds == FIRST_ROUNDS) {
            gobj_post_event(gobj, EV_LOAD_EVERY_KEY, json_object(), gobj);
        } else if(priv->rounds == FIRST_ROUNDS + LAST_ROUNDS) {
            gobj_post_event(gobj, EV_THE_FEED_GOES_ON, json_object(), gobj);
        }
    }
    JSON_DECREF(record)
    return 0;
}

PRIVATE int load_record_callback(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list,
    json_int_t rowid,
    md2_record_ex_t *md_record,
    json_t *record
)
{
    FOLLOWER_DATA *priv = gobj_priv_data(gobj_find_service("test", TRUE));

    note_record(priv, priv->loaded, key, record);
    JSON_DECREF(record)
    return 0;
}

PRIVATE void check_open_files(FOLLOWER_DATA *priv, const char *when)
{
    /*  The inotify of the feed, and three of each of its keys: md2, content and directory  */
    int most = CEILING + 1 + 3*FEED_KEYS;
    printf("      %s: %d descriptors at most, of %d\n", when, priv->most_held, most);
    if(priv->most_held > most) {
        failed(when, priv->most_held, most);
    }
    if(priv->most_held < SOFT_LIMIT/4) {
        failed("the lists fill the cache of descriptors", priv->most_held, SOFT_LIMIT/4);
    }
}

/*
 *  Every key, with no realtime: what is in the store now
 */
PRIVATE void load_every_key(FOLLOWER_DATA *priv, const char *when)
{
    memset(priv->loaded, 0, sizeof(priv->loaded));
    json_t *list = tranger2_open_list(
        priv->tranger, TOPIC_NAME,
        json_pack("{s:I, s:I}",
            "to_rowid", (json_int_t)-1,
            "load_record_callback", (json_int_t)(uintptr_t)load_record_callback
        ),
        json_object(), "", FALSE, ""
    );
    if(!list || json_object_get(list, "load_failed")) {
        failed("the list of every key loads", 0, 1);
    }
    if(list) {
        tranger2_close_list(priv->tranger, list);
    }
    for(int k = 0; k < KEYS; k++) {
        /*  The live list can be a record behind what the disk has, never ahead  */
        int expected = (k < FEED_KEYS)? priv->live[k] : BEFORE;
        if(priv->loaded[k] < expected || (k >= FEED_KEYS && priv->loaded[k] != expected)) {
            failed("the records of a key in a load", priv->loaded[k], expected);
        }
    }
    check_open_files(priv, when);
}

PRIVATE void follower_mt_create(hgobj gobj)
{
    FOLLOWER_DATA *priv = gobj_priv_data(gobj);

    priv->gobj_tranger = create_tranger(gobj);
}

PRIVATE int follower_mt_start(hgobj gobj)
{
    FOLLOWER_DATA *priv = gobj_priv_data(gobj);

    gobj_start(priv->gobj_tranger);
    return 0;
}

PRIVATE int follower_mt_stop(hgobj gobj)
{
    FOLLOWER_DATA *priv = gobj_priv_data(gobj);

    gobj_stop(priv->gobj_tranger);
    return 0;
}

PRIVATE int follower_mt_play(hgobj gobj)
{
    FOLLOWER_DATA *priv = gobj_priv_data(gobj);

    priv->tranger = gobj_read_pointer_attr(priv->gobj_tranger, "tranger");
    if(gobj_read_bool_attr(priv->gobj_tranger, "master")) {
        failed("the second yuno of the store is its master", 1, 0);
    }
    int limit = (int)gobj_read_integer_attr(gobj_yuno(), "limit_open_files_done");
    if(limit != SOFT_LIMIT) {
        failed("the limit of open files of the yuno", limit, SOFT_LIMIT);
    }

    priv->base = count_open_fds();
    priv->live_list = tranger2_open_list(
        priv->tranger, TOPIC_NAME,
        json_pack("{s:I}", "load_record_callback", (json_int_t)(uintptr_t)live_record_callback),
        json_object(), "two-yunos", TRUE, "test"
    );
    if(!priv->live_list) {
        failed("the live list opens", 0, 1);
        set_yuno_must_die();
        return 0;
    }
    for(int k = FEED_KEYS; k < KEYS; k++) {
        if(priv->live[k] != BEFORE) {
            failed("the records of a key in the live list", priv->live[k], BEFORE);
        }
    }
    check_open_files(priv, "the live list loaded");
    return 0;
}

PRIVATE int follower_mt_pause(hgobj gobj)
{
    FOLLOWER_DATA *priv = gobj_priv_data(gobj);

    if(priv->live_list) {
        tranger2_close_list(priv->tranger, priv->live_list);
        priv->live_list = NULL;
    }
    return 0;
}

PRIVATE int ac_load_every_key(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    FOLLOWER_DATA *priv = gobj_priv_data(gobj);

    load_every_key(priv, "every key loaded");
    load_every_key(priv, "every key loaded again");
    KW_DECREF(kw)
    return 0;
}

PRIVATE int ac_the_feed_goes_on(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    FOLLOWER_DATA *priv = gobj_priv_data(gobj);

    check_open_files(priv, "the feed goes on");
    if(priv->out_of_order) {
        failed("records out of order, lost or twice", priv->out_of_order, 0);
    }
    for(int k = 0; k < FEED_KEYS; k++) {
        if(priv->live[k] < BEFORE + FIRST_ROUNDS + LAST_ROUNDS) {
            failed("the records of a key of the feed", priv->live[k], BEFORE + FIRST_ROUNDS + LAST_ROUNDS);
        }
    }
    set_yuno_must_die();
    KW_DECREF(kw)
    return 0;
}

PRIVATE const GMETHODS follower_gmt = {
    .mt_create = follower_mt_create,
    .mt_start = follower_mt_start,
    .mt_stop = follower_mt_stop,
    .mt_play = follower_mt_play,
    .mt_pause = follower_mt_pause,
};

PRIVATE int register_c_store_follower(void)
{
    ev_action_t st_idle[] = {
        {EV_LOAD_EVERY_KEY,     ac_load_every_key,      0},
        {EV_THE_FEED_GOES_ON,   ac_the_feed_goes_on,    0},
        {0, 0, 0}
    };
    states_t states[] = {
        {ST_IDLE,   st_idle},
        {0, 0}
    };
    event_type_t event_types[] = {
        {EV_LOAD_EVERY_KEY,     0},
        {EV_THE_FEED_GOES_ON,   0},
        {0, 0}
    };
    return gclass_create(
        C_STORE_FOLLOWER, event_types, states, &follower_gmt,
        0, no_attrs, sizeof(FOLLOWER_DATA), 0, 0, 0, 0
    )? 0 : -1;
}




                    /***************************
                     *      The yunos
                     ***************************/




PRIVATE int register_yuno_and_more(void)
{
    int ret = is_master? register_c_store_writer() : register_c_store_follower();

    const char *of_the_master[] = {
        "Starting yuno", "Creating __timeranger2__.json", "Creating topic", "Playing yuno",
        "Exit to die", "Pausing yuno", "Yuno stopped, gobj end", NULL
    };
    const char *of_the_follower[] = {
        "Starting yuno", "Playing yuno",
        "Exit to die", "Pausing yuno", "Yuno stopped, gobj end", NULL
    };
    const char **msgs = is_master? of_the_master : of_the_follower;
    json_t *expected = json_array();
    for(int i = 0; msgs[i]; i++) {
        json_array_append_new(expected, json_pack("{s:s}", "msg", msgs[i]));
    }
    set_expected_results(
        is_master? APP_NAME " (the master)" : APP_NAME " (the follower)", expected, NULL, NULL, 1
    );
    return ret;
}

PRIVATE void cleaning(void)
{
    result += test_json(NULL);
}

PRIVATE int run_yuno(int argc, char *argv[])
{
    glog_init();
    gobj_log_add_handler("stdout", "stdout", LOG_OPT_UP_WARNING, 0);
    gobj_log_register_handler("testing", 0, capture_log_write, 0);
    gobj_log_add_handler("test_capture", "testing", LOG_OPT_UP_INFO, 0);

    set_auto_kill_time(30);     // the process that waits for what does not come fails

    char *config = is_master? master_config : follower_config;
    helper_quote2doublequote(fixed_config);
    helper_quote2doublequote(config);
    yuneta_setup(NULL, NULL, NULL, NULL, NULL, MEM_MAX_BLOCK, MEM_MAX_SYSTEM_MEMORY);
    result += yuneta_entry_point(
        argc, argv,
        APP_NAME, APP_VERSION, APP_SUPPORT, APP_DOC, APP_DATETIME,
        fixed_config,
        config,
        register_yuno_and_more,
        cleaning
    );
    if(get_cur_system_memory() != 0) {
        printf("%sERROR --> %s%s\n", On_Red BWhite, "system memory not free", Color_Off);
        result += -1;
    }
    return test_exit_code(result);
}

/***************************************************************************
 *                      Main
 ***************************************************************************/
int main(int argc, char *argv[])
{
    char path_database[PATH_MAX];
    if(!build_path(path_root, sizeof(path_root), getenv("HOME"), "tests_yuneta", NULL) ||
            !build_path(path_database, sizeof(path_database), path_root, DATABASE, NULL)) {
        return -1;
    }
    mkrdir(path_root, 02770);
    rmrdir(path_database);

    int ready[2];
    if(pipe(ready) < 0) {
        perror("pipe");
        return -1;
    }
    fflush(stdout);
    pid_t master = fork();
    if(master < 0) {
        perror("fork");
        return -1;
    }
    if(master == 0) {
        close(ready[0]);
        ready_fd = ready[1];
        is_master = TRUE;
        return run_yuno(argc, argv);
    }
    close(ready[1]);

    struct pollfd pfd = {.fd = ready[0], .events = POLLIN};
    char byte = 0;
    if(poll(&pfd, 1, 20*1000) != 1 || read(ready[0], &byte, 1) != 1) {
        printf("%sERROR --> %s%s\n", On_Red BWhite, "the master did not write its keys", Color_Off);
        kill(master, SIGKILL);
        waitpid(master, NULL, 0);
        return -1;
    }
    close(ready[0]);

    struct rlimit rl = {.rlim_cur = SOFT_LIMIT, .rlim_max = SOFT_LIMIT};
    if(setrlimit(RLIMIT_NOFILE, &rl) < 0) {
        perror("setrlimit");
        result += -1;
    }
    result += run_yuno(argc, argv);

    int status = 0;
    kill(master, SIGINT);
    waitpid(master, &status, 0);
    if(!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        printf("%sERROR --> %s%s (status 0x%x)\n", On_Red BWhite, "the master did not end well", Color_Off, status);
        result += -1;
    }

    printf("%s: %s\n", APP_NAME, result? "FAILED" : "passed");
    return test_exit_code(result);
}
