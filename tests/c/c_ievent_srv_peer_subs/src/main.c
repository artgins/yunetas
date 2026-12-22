/****************************************************************************
 *          MAIN.C
 *
 *          Main of test_c_ievent_srv_peer_subs
 *          Tests what a remote peer may put in a subscription, and what it
 *          may hold, through C_IEVENT_SRV
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <yunetas.h>
#include "c_test_peer_subs.h"

/***************************************************************************
 *                      Names
 ***************************************************************************/
#define APP_NAME        "test_c_ievent_srv_peer_subs"
#define APP_DOC         "Test what a remote peer may put in a subscription"

#define APP_VERSION     "1.0.0"
#define APP_SUPPORT     "<support@artgins.com>"
#define APP_DATETIME    __DATE__ " " __TIME__

#define USE_OWN_SYSTEM_MEMORY   FALSE
#define MEM_MIN_BLOCK           0
#define MEM_MAX_BLOCK           0
#define MEM_SUPERBLOCK          0
#define MEM_MAX_SYSTEM_MEMORY   0

/***************************************************************************
 *                      Default config
 ***************************************************************************/
PRIVATE char fixed_config[]= "\
{                                                                   \n\
    'yuno': {                                                       \n\
        'yuno_role': '"APP_NAME"',                                  \n\
        'tags': ['test', 'yunetas']                                 \n\
    }                                                               \n\
}                                                                   \n\
";
PRIVATE char variable_config[]= "\
{                                                                   \n\
    'environment': {                                                \n\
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
    'global': {                                                     \n\
    },                                                              \n\
    'services': [                                                   \n\
        {                                                           \n\
            'name': 'tester',                                       \n\
            'gclass': 'C_TEST_PEER_SUBS',                           \n\
            'default_service': true,                                \n\
            'autostart': true,                                      \n\
            'autoplay': false                                       \n\
        },                                                          \n\
        {                                                           \n\
            'name': 'publisher',                                    \n\
            'gclass': 'C_TEST_PEER_PUB',                            \n\
            'autostart': true,                                      \n\
            'autoplay': false                                       \n\
        },                                                          \n\
        {                                                           \n\
            'name': '__input_side__',                               \n\
            'gclass': 'C_IOGATE',                                   \n\
            'autostart': true,                                      \n\
            'autoplay': false,                                      \n\
            'children': [                                           \n\
                {                                                   \n\
                    'name': 'server_port',                          \n\
                    'gclass': 'C_TCP_S',                            \n\
                    'kw': {                                         \n\
                        'url': 'ws://127.0.0.1:7795',               \n\
                        'child_tree_filter': {                      \n\
                            'kw': {                                 \n\
                                '__gclass_name__': 'C_CHANNEL',     \n\
                                '__disabled__': false,              \n\
                                'connected': false                  \n\
                            }                                       \n\
                        }                                           \n\
                    }                                               \n\
                }                                                   \n\
            ],                                                      \n\
            '[^^children^^]': {                                     \n\
                '__range__': [1,3],                                 \n\
                '__vars__': {                                       \n\
                },                                                  \n\
                '__content__': {                                    \n\
                    'name': 'input-(^^__range__^^)',                \n\
                    'gclass': 'C_CHANNEL',                          \n\
                    'children': [                                   \n\
                        {                                           \n\
                            'name': 'input-(^^__range__^^)',        \n\
                            'gclass': 'C_IEVENT_SRV',               \n\
                            'kw': {                                 \n\
                                'max_subscriptions': 4,             \n\
                                'max_subscription_size': 512        \n\
                            },                                      \n\
                            'children': [                           \n\
                                {                                   \n\
                                    'name': 'input-(^^__range__^^)', \n\
                                    'gclass': 'C_WEBSOCKET',        \n\
                                    'kw': {                         \n\
                                        'iamServer': true           \n\
                                    },                              \n\
                                    'children': [                   \n\
                                        {                           \n\
                                    'name': 'input-(^^__range__^^)', \n\
                                            'gclass': 'C_TCP'       \n\
                                        }                           \n\
                                    ]                               \n\
                                }                                   \n\
                            ]                                       \n\
                        }                                           \n\
                    ]                                               \n\
                }                                                   \n\
            }                                                       \n\
        },                                                          \n\
        {                                                           \n\
            'name': 'cli_alice',                                     \n\
            'gclass': 'C_IEVENT_CLI',                               \n\
            'autostart': false,                                     \n\
            'autoplay': false,                                      \n\
            'kw': {                                                 \n\
                'jwt': 'alice',                                      \n\
                'remote_yuno_name': '',                             \n\
                'remote_yuno_role': '"APP_NAME"',                   \n\
                'remote_yuno_service': 'publisher'                  \n\
            },                                                      \n\
            'children': [                                           \n\
                {                                                   \n\
                    'name': 'cli_alice_gate',                        \n\
                    'gclass': 'C_IOGATE',                           \n\
                    'as_service': true,                             \n\
                    'children': [                                   \n\
                        {                                           \n\
                            'name': 'cli_alice',                     \n\
                            'gclass': 'C_CHANNEL',                  \n\
                            'children': [                           \n\
                                {                                   \n\
                                    'name': 'cli_alice',             \n\
                                    'gclass': 'C_WEBSOCKET',        \n\
                                    'children': [                   \n\
                                        {                           \n\
                                            'name': 'cli_alice',     \n\
                                            'gclass': 'C_TCP',      \n\
                                            'kw': {                 \n\
                                    'url': 'ws://127.0.0.1:7795'    \n\
                                            }                       \n\
                                        }                           \n\
                                    ]                               \n\
                                }                                   \n\
                            ]                                       \n\
                        }                                           \n\
                    ]                                               \n\
                }                                                   \n\
            ]                                                       \n\
        },                                                          \n\
        {                                                           \n\
            'name': 'cli_bob',                                     \n\
            'gclass': 'C_IEVENT_CLI',                               \n\
            'autostart': false,                                     \n\
            'autoplay': false,                                      \n\
            'kw': {                                                 \n\
                'jwt': 'bob',                                      \n\
                'remote_yuno_name': '',                             \n\
                'remote_yuno_role': '"APP_NAME"',                   \n\
                'remote_yuno_service': 'publisher'                  \n\
            },                                                      \n\
            'children': [                                           \n\
                {                                                   \n\
                    'name': 'cli_bob_gate',                        \n\
                    'gclass': 'C_IOGATE',                           \n\
                    'as_service': true,                             \n\
                    'children': [                                   \n\
                        {                                           \n\
                            'name': 'cli_bob',                     \n\
                            'gclass': 'C_CHANNEL',                  \n\
                            'children': [                           \n\
                                {                                   \n\
                                    'name': 'cli_bob',             \n\
                                    'gclass': 'C_WEBSOCKET',        \n\
                                    'children': [                   \n\
                                        {                           \n\
                                            'name': 'cli_bob',     \n\
                                            'gclass': 'C_TCP',      \n\
                                            'kw': {                 \n\
                                    'url': 'ws://127.0.0.1:7795'    \n\
                                            }                       \n\
                                        }                           \n\
                                    ]                               \n\
                                }                                   \n\
                            ]                                       \n\
                        }                                           \n\
                    ]                                               \n\
                }                                                   \n\
            ]                                                       \n\
        }                                                           \n\
    ]                                                               \n\
}                                                                   \n\
";

time_measure_t time_measure;

/***************************************************************************
 *  Authentication without a C_AUTHZ: the user is the `jwt` of the identity
 *  card, and it may reach the `publisher`. What C_AUTHZ leaves on the gate
 *  is repeated: `__username__` on the C_IEVENT_SRV (src).
 ***************************************************************************/
static json_t *test_authentication_parser(hgobj gobj_service, json_t *kw, hgobj src)
{
    const char *username = kw_get_str(gobj_service, kw, "jwt", "", 0);
    gobj_write_str_attr(src, "__username__", username);

    json_t *jn_resp = json_pack("{s:i, s:s, s:s, s:{s:[]}}",
        "result", 0,
        "comment", "test authentication",
        "username", username,
        "services_roles",
            "publisher"
    );
    KW_DECREF(kw)
    return jn_resp;
}

/***************************************************************************
 *  Only `bob` holds `read`: `alice` is refused EV_TEST_SECRET
 ***************************************************************************/
static BOOL test_authz_checker(hgobj gobj, const char *authz, json_t *kw, hgobj src)
{
    const char *username = kw_get_str(gobj, kw, "__username__", "", 0);
    BOOL allow = (strcmp(username, "bob")==0)? TRUE: FALSE;

    KW_DECREF(kw)
    return allow;
}

/***************************************************************************
 *  Counts the log lines of an unsubscription that matches nothing, and
 *  keeps the longest: a peer repeats it, and chooses its size.
 ***************************************************************************/
int no_match_lines = 0;
size_t no_match_longest = 0;

/*
 *  The refusal of a subscription the user may not have: the peer's, so a
 *  WARNING (up to 7.30.15 an ERROR)
 */
int no_permission_priority = -1;

/*
 *  The same, for the other logs a peer can repeat: the first four ONE line
 *  each, capped, and no stack (a stack is written as more lines of the same
 *  log); the last two none at all
 */
typedef struct {
    const char *mark;
    int lines;
    size_t longest;
} peer_log_count_t;
peer_log_count_t peer_log_counts[] = {
    {"dst_service not authorized for this channel", 0, 0},
    {"Frame without its routing", 0, 0},
    {"SUBSCRIBING repeated", 0, 0},
    {"Request without the command", 0, 0},
    {"REPEATED, will be deleted", 0, 0},
    {"__md_iev__ NOT FOUND", 0, 0},
    {0, 0, 0}
};

static int no_match_write(void *v, int priority, const char *bf, size_t len)
{
    const char *mark = "UNSUBSCRIBING event matches no subscription";
    if(memmem(bf, len, mark, strlen(mark))) {
        no_match_lines++;
        if(len > no_match_longest) {
            no_match_longest = len;
        }
    }
    const char *no_permission = "No permission to subscribe event";
    if(memmem(bf, len, no_permission, strlen(no_permission))) {
        no_permission_priority = priority;
    }
    for(int i=0; peer_log_counts[i].mark; i++) {
        peer_log_count_t *c = &peer_log_counts[i];
        if(memmem(bf, len, c->mark, strlen(c->mark))) {
            c->lines++;
            if(len > c->longest) {
                c->longest = len;
            }
        }
    }
    return 0;
}

/***************************************************************************
 *  HACK This function is executed on yunetas environment (mem, log, paths)
 *  BEFORE creating the yuno
 ***************************************************************************/
int result = 0;

static int register_yuno_and_more(void)
{
    int result = 0;

    /*--------------------*
     *  Register gclass
     *--------------------*/
    result += register_c_test_peer_subs();

    /*------------------------------*
     *  Start test
     *------------------------------*/
    set_expected_results(
        APP_NAME,
        /*  Strict FIFO of the warnings and errors (the capture handler of
         *  main() takes nothing below a warning), each ONCE although the
         *  peer repeats what causes it. A wrong result is an error, which is
         *  not in this list.  */
        json_pack("[{s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}]",
            "msg", "SUBSCRIBING keys a peer may not set, ignored",
            "msg", "Json of a peer with 'gbuffer' keys, a binary field name: dropped",
            "msg", "SUBSCRIBING refused, its routing is bigger than max_subscription_size",
            "msg", "SUBSCRIBING refused, the peer holds max_subscriptions",
            "msg", "SUBSCRIBING refused, bigger than max_subscription_size",
            "msg", "UNSUBSCRIBING event matches no subscription of this channel",
            "msg", "No permission to subscribe event",
            "msg", "event ignored, dst_service not authorized for this channel",
            "msg", "Request without the command or stats it asks, refused",
            "msg", "SUBSCRIBING repeated, the one held is kept",
            "msg", "event ignored, dst_service not authorized for this channel",
            "msg", "Event of the gate's own tree not taken in this state, not sent to the peer",
            "msg", "Frame without its routing (__md_iev__ ievent stack), channel closed"
        ),
        NULL,   // expected
        NULL,   // ignore_keys
        1       // verbose
    );

    MT_START_TIME(time_measure)

    return result;
}

/***************************************************************************
 *  HACK This function is executed on yunetas environment
 *  AFTER the yuno has stopped
 ***************************************************************************/
static void cleaning(void)
{
    MT_INCREMENT_COUNT(time_measure, 1)
    MT_PRINT_TIME(time_measure, APP_NAME)

    result += test_json(NULL);

    /*
     *  Five withdrawals of nothing, with a 2 KB key each: one line, capped
     */
    if(no_match_lines != 1 || no_match_longest > 1500) {
        printf("%sERROR --> %s: lines %d, longest %lu%s\n",
            On_Red BWhite,
            "a withdrawal of nothing is logged per frame, or uncapped",
            no_match_lines,
            (unsigned long)no_match_longest,
            Color_Off
        );
        result += -1;
    }
    if(no_permission_priority != LOG_WARNING) {
        printf("%sERROR --> %s: priority %d (expected %d)%s\n",
            On_Red BWhite,
            "the refusal of a subscription is not a WARNING",
            no_permission_priority,
            LOG_WARNING,
            Color_Off
        );
        result += -1;
    }
    for(int i=0; peer_log_counts[i].mark; i++) {
        peer_log_count_t *c = &peer_log_counts[i];
        int expected = (i == 0)? 2: (i < 4)? 1: 0;   // the first: alice's channel and bob's
        if(c->lines != expected || c->longest > 1500) {
            printf("%sERROR --> %s: '%s' lines %d (expected %d), longest %lu%s\n",
                On_Red BWhite,
                "a log a peer repeats is written per frame, or uncapped",
                c->mark,
                c->lines,
                expected,
                (unsigned long)c->longest,
                Color_Off
            );
            result += -1;
        }
    }
    if(test_peer_subs_failed) {
        result += -1;
    }
}

/***************************************************************************
 *                      Main
 ***************************************************************************/
int main(int argc, char *argv[])
{
    /*------------------------------*
     *  Captura salida logger
     *------------------------------*/
    glog_init();

    gobj_log_add_handler("stdout", "stdout", LOG_OPT_ALL, 0);

    gobj_log_register_handler(
        "testing",
        0,
        capture_log_write,
        0
    );
    gobj_log_add_handler("test_capture", "testing", LOG_OPT_UP_WARNING, 0);

    gobj_log_register_handler(
        "no_match",
        0,
        no_match_write,
        0
    );
    gobj_log_add_handler("no_match", "no_match", LOG_OPT_ALL, 0);

    /*------------------------------------------------*
     *      To check memory loss
     *------------------------------------------------*/
    unsigned long memory_check_list[] = {0, 0};
    set_memory_check_list(memory_check_list);

    set_auto_kill_time(20);    // a crash-free hang must not hang the suite

    /*------------------------------------------------*
     *          Start yuneta
     *------------------------------------------------*/
    helper_quote2doublequote(fixed_config);
    helper_quote2doublequote(variable_config);
    yuneta_setup(
        NULL,       // persistent_attrs
        NULL,       // command_parser
        NULL,       // stats_parser
        test_authz_checker,
        test_authentication_parser,
        MEM_MAX_BLOCK,
        MEM_MAX_SYSTEM_MEMORY,
        USE_OWN_SYSTEM_MEMORY,
        MEM_MIN_BLOCK,
        MEM_SUPERBLOCK
    );

    result += yuneta_entry_point(
        argc, argv,
        APP_NAME, APP_VERSION, APP_SUPPORT, APP_DOC, APP_DATETIME,
        fixed_config,
        variable_config,
        register_yuno_and_more,
        cleaning
    );

    if(get_cur_system_memory()!=0) {
        printf("%sERROR --> %s%s\n", On_Red BWhite, "system memory not free", Color_Off);
        print_track_mem();
        result += -1;
    }

    if(result<0) {
        printf("<-- %sTEST FAILED%s: %s\n", On_Red BWhite, Color_Off, APP_NAME);
    }
    return test_exit_code(result);
}
