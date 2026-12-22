/****************************************************************************
 *          MAIN.C
 *
 *          Main of test_c_ievent_srv_cookie_origin
 *          Tests the Origin of the upgrade whose cookie C_IEVENT_SRV takes
 *          as the jwt of an identity card: a card of an Origin that is not
 *          allowed is refused, with ONE warning
 *
 *          Built twice: as it is (the list of a gate, and with none the
 *          gate's own host), and with TEST_YUNO_ALLOWED_ORIGINS (the list
 *          of the yuno, for its gates with none), on ports of its own
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <unistd.h>
#include <yunetas.h>
#include "c_test_cookie_origin.h"

/***************************************************************************
 *                      Names
 ***************************************************************************/
#ifdef TEST_YUNO_ALLOWED_ORIGINS
    #define APP_NAME    "test_c_ievent_srv_cookie_origin_yuno"
    #define YUNO_ALLOWED_ORIGINS "'https://yuno.example.com'"
#else
    #define APP_NAME    "test_c_ievent_srv_cookie_origin"
    #define YUNO_ALLOWED_ORIGINS ""
#endif
#define APP_DOC         "Test the Origin whose cookie C_IEVENT_SRV takes as the jwt of a card"

#define APP_VERSION     "1.0.0"
#define APP_SUPPORT     "<support@artgins.com>"
#define APP_DATETIME    __DATE__ " " __TIME__

#define USE_OWN_SYSTEM_MEMORY   FALSE
#define MEM_MIN_BLOCK           0
#define MEM_MAX_BLOCK           0
#define MEM_SUPERBLOCK          0
#define MEM_MAX_SYSTEM_MEMORY   0

#define REFUSED_MSG "Identity card refused: the Origin of the upgrade is not allowed to use the session cookie"

#ifndef TEST_PORT_DEFAULT
    #define TEST_PORT_DEFAULT   "7896"
#endif
#ifndef TEST_PORT_LIST
    #define TEST_PORT_LIST      "7899"
#endif
#ifndef TEST_PORT_TLS
    #define TEST_PORT_TLS       "7900"
#endif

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
        'allowed_origins': [" YUNO_ALLOWED_ORIGINS "],              \n\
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
            'gclass': 'C_TEST_COOKIE_ORIGIN',                       \n\
            'default_service': true,                                \n\
            'autostart': true,                                      \n\
            'autoplay': false                                       \n\
        },                                                          \n\
        {                                                           \n\
            'name': 'gate_default',                                 \n\
            'gclass': 'C_IOGATE',                                   \n\
            'autostart': false,                                     \n\
            'autoplay': false,                                      \n\
            'children': [                                           \n\
                {                                                   \n\
                    'name': 'server_port',                          \n\
                    'gclass': 'C_TCP_S',                            \n\
                    'kw': {                                         \n\
                        'url': 'ws://127.0.0.1:" TEST_PORT_DEFAULT "',\n\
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
                '__range__': [1,22],                                \n\
                '__vars__': {                                       \n\
                },                                                  \n\
                '__content__': {                                    \n\
                    'name': 'gate_default-(^^__range__^^)',         \n\
                    'gclass': 'C_CHANNEL',                          \n\
                    'children': [                                   \n\
                        {                                           \n\
                            'name': 'gate_default-(^^__range__^^)', \n\
                            'gclass': 'C_IEVENT_SRV',               \n\
                            'kw': {                                 \n\
                                'timeout_idgot': 500                \n\
                            },                                      \n\
                            'children': [                           \n\
                                {                                   \n\
                                    'name': 'gate_default-(^^__range__^^)',\n\
                                    'gclass': 'C_WEBSOCKET',        \n\
                                    'kw': {                         \n\
                                        'iamServer': true           \n\
                                    },                              \n\
                                    'children': [                   \n\
                                        {                           \n\
                                    'name': 'gate_default-(^^__range__^^)',\n\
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
            'name': 'gate_list',                                    \n\
            'gclass': 'C_IOGATE',                                   \n\
            'autostart': false,                                     \n\
            'autoplay': false,                                      \n\
            'children': [                                           \n\
                {                                                   \n\
                    'name': 'server_port',                          \n\
                    'gclass': 'C_TCP_S',                            \n\
                    'kw': {                                         \n\
                        'url': 'ws://127.0.0.1:" TEST_PORT_LIST "',\n\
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
                '__range__': [1,8],                                 \n\
                '__vars__': {                                       \n\
                },                                                  \n\
                '__content__': {                                    \n\
                    'name': 'gate_list-(^^__range__^^)',            \n\
                    'gclass': 'C_CHANNEL',                          \n\
                    'children': [                                   \n\
                        {                                           \n\
                            'name': 'gate_list-(^^__range__^^)',    \n\
                            'gclass': 'C_IEVENT_SRV',               \n\
                            'kw': {                                 \n\
                                'allowed_origins': ['https://app.example.com', 'null'],\n\
                                'timeout_idgot': 500                \n\
                            },                                      \n\
                            'children': [                           \n\
                                {                                   \n\
                                    'name': 'gate_list-(^^__range__^^)',\n\
                                    'gclass': 'C_WEBSOCKET',        \n\
                                    'kw': {                         \n\
                                        'iamServer': true           \n\
                                    },                              \n\
                                    'children': [                   \n\
                                        {                           \n\
                                    'name': 'gate_list-(^^__range__^^)',\n\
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
            'name': 'gate_tls',                                 \n\
            'gclass': 'C_IOGATE',                                   \n\
            'autostart': false,                                     \n\
            'autoplay': false,                                      \n\
            'children': [                                           \n\
                {                                                   \n\
                    'name': 'server_port',                          \n\
                    'gclass': 'C_TCP_S',                            \n\
                    'kw': {                                         \n\
                        'url': 'wss://127.0.0.1:" TEST_PORT_TLS "',\n\
                        'crypto': {                                 \n\
                            'library': '" TLS_LIBRARY_NAME "',      \n\
'ssl_certificate': '/yuneta/agent/certs/localhost.crt',             \n\
'ssl_certificate_key': '/yuneta/agent/certs/localhost.key'          \n\
                        },                                          \n\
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
                '__range__': [1,4],                                 \n\
                '__vars__': {                                       \n\
                },                                                  \n\
                '__content__': {                                    \n\
                    'name': 'gate_tls-(^^__range__^^)',         \n\
                    'gclass': 'C_CHANNEL',                          \n\
                    'children': [                                   \n\
                        {                                           \n\
                            'name': 'gate_tls-(^^__range__^^)', \n\
                            'gclass': 'C_IEVENT_SRV',               \n\
                            'kw': {                                 \n\
                                'timeout_idgot': 500                \n\
                            },                                      \n\
                            'children': [                           \n\
                                {                                   \n\
                                    'name': 'gate_tls-(^^__range__^^)',\n\
                                    'gclass': 'C_WEBSOCKET',        \n\
                                    'kw': {                         \n\
                                        'iamServer': true           \n\
                                    },                              \n\
                                    'children': [                   \n\
                                        {                           \n\
                                    'name': 'gate_tls-(^^__range__^^)',\n\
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
            'name': 'cli_default',                                  \n\
            'gclass': 'C_IOGATE',                                   \n\
            'autostart': false,                                     \n\
            'autoplay': false,                                      \n\
            'children': [                                           \n\
            ],                                                      \n\
            '[^^children^^]': {                                     \n\
                '__range__': [0,19],                                \n\
                '__vars__': {                                       \n\
                },                                                  \n\
                '__content__': {                                    \n\
                    'name': 'case-(^^__range__^^)',                 \n\
                    'gclass': 'C_CHANNEL',                          \n\
                    'children': [                                   \n\
                        {                                           \n\
                            'name': 'case-(^^__range__^^)',         \n\
                            'gclass': 'C_PROT_RAW',                 \n\
                            'children': [                           \n\
                                {                                   \n\
                                    'name': 'case-(^^__range__^^)', \n\
                                    'gclass': 'C_TCP',              \n\
                                    'kw': {                         \n\
                                        'url': 'tcp://127.0.0.1:" TEST_PORT_DEFAULT "',\n\
                                        'timeout_between_connections': 60000\n\
                                    }                               \n\
                                }                                   \n\
                            ]                                       \n\
                        }                                           \n\
                    ]                                               \n\
                }                                                   \n\
            }                                                       \n\
        },                                                          \n\
        {                                                           \n\
            'name': 'cli_list',                                     \n\
            'gclass': 'C_IOGATE',                                   \n\
            'autostart': false,                                     \n\
            'autoplay': false,                                      \n\
            'children': [                                           \n\
            ],                                                      \n\
            '[^^children^^]': {                                     \n\
                '__range__': [0,5],                                 \n\
                '__vars__': {                                       \n\
                },                                                  \n\
                '__content__': {                                    \n\
                    'name': 'case-(^^__range__^^)',                 \n\
                    'gclass': 'C_CHANNEL',                          \n\
                    'children': [                                   \n\
                        {                                           \n\
                            'name': 'case-(^^__range__^^)',         \n\
                            'gclass': 'C_PROT_RAW',                 \n\
                            'children': [                           \n\
                                {                                   \n\
                                    'name': 'case-(^^__range__^^)', \n\
                                    'gclass': 'C_TCP',              \n\
                                    'kw': {                         \n\
                                        'url': 'tcp://127.0.0.1:" TEST_PORT_LIST "',\n\
                                        'timeout_between_connections': 60000\n\
                                    }                               \n\
                                }                                   \n\
                            ]                                       \n\
                        }                                           \n\
                    ]                                               \n\
                }                                                   \n\
            }                                                       \n\
        },                                                          \n\
        {                                                           \n\
            'name': 'cli_tls',                                      \n\
            'gclass': 'C_IOGATE',                                   \n\
            'autostart': false,                                     \n\
            'autoplay': false,                                      \n\
            'children': [                                           \n\
            ],                                                      \n\
            '[^^children^^]': {                                     \n\
                '__range__': [0,1],                                 \n\
                '__vars__': {                                       \n\
                },                                                  \n\
                '__content__': {                                    \n\
                    'name': 'case-(^^__range__^^)',                 \n\
                    'gclass': 'C_CHANNEL',                          \n\
                    'children': [                                   \n\
                        {                                           \n\
                            'name': 'case-(^^__range__^^)',         \n\
                            'gclass': 'C_PROT_RAW',                 \n\
                            'children': [                           \n\
                                {                                   \n\
                                    'name': 'case-(^^__range__^^)', \n\
                                    'gclass': 'C_TCP',              \n\
                                    'kw': {                         \n\
                                        'url': 'tcps://127.0.0.1:" TEST_PORT_TLS "',\n\
                                        'timeout_between_connections': 60000,\n\
                                        'crypto': {                 \n\
                                            'library': '" TLS_LIBRARY_NAME "',\n\
'ssl_trusted_certificate': '/yuneta/agent/certs/localhost.crt',     \n\
                                            'ssl_server_name': 'localhost'\n\
                                        }                           \n\
                                    }                               \n\
                                }                                   \n\
                            ]                                       \n\
                        }                                           \n\
                    ]                                               \n\
                }                                                   \n\
            }                                                       \n\
        }                                                           \n\
    ]                                                               \n\
}                                                                   \n\
";

time_measure_t time_measure;

/***************************************************************************
 *  Authentication without a C_AUTHZ: the user is the `jwt` of the card,
 *  which C_IEVENT_SRV takes from the access_token cookie when the card has
 *  none. No jwt at all is the user of the address, unless the gate says that
 *  a page of another web opened the websocket (`foreign_page`), as C_AUTHZ.
 ***************************************************************************/
int authentications = 0;

static json_t *test_authentication_parser(hgobj gobj_service, json_t *kw, hgobj src)
{
    authentications++;
    const char *username = kw_get_str(gobj_service, kw, "jwt", "", 0);
    if(empty_string(username)) {
        if(gobj_has_attr(src, "foreign_page") && gobj_read_bool_attr(src, "foreign_page")) {
            KW_DECREF(kw)
            return json_pack("{s:i, s:s}",
                "result", -1,
                "comment", FOREIGN_COMMENT
            );
        }
        username = LOCAL_USER;
    }
    gobj_write_str_attr(src, "__username__", username);

    json_t *jn_resp = json_pack("{s:i, s:s, s:s, s:{s:[]}}",
        "result", 0,
        "comment", "test authentication",
        "username", username,
        "services_roles",
            "tester"
    );
    KW_DECREF(kw)
    return jn_resp;
}

/***************************************************************************
 *  Each refusal: ONE line (a stack is written as more lines of the same
 *  log), a WARNING of the Auth msgset that names the peer, and never the
 *  cookie
 ***************************************************************************/
int refused_lines = 0;
int refused_wrong = 0;      // not a warning, no msgset Auth, no peername, or too long
int cookie_logged = 0;      // lines that carry the token of the cookie: none

static int peer_log_write(void *v, int priority, const char *bf, size_t len)
{
    const char *token = "access_token=tester";
    if(memmem(bf, len, token, strlen(token))) {
        cookie_logged++;
    }
    if(memmem(bf, len, REFUSED_MSG, strlen(REFUSED_MSG))) {
        refused_lines++;
        const char *msgset = "\"msgset\": \"Auth\"";
        const char *peername = "\"peername\": \"127.0.0.1:";
        if(priority != LOG_WARNING || len > 1500 ||
                !memmem(bf, len, msgset, strlen(msgset)) ||
                !memmem(bf, len, peername, strlen(peername))) {
            refused_wrong++;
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
    result += register_c_test_cookie_origin();

    /*------------------------------*
     *  Start test
     *------------------------------*/
    json_t *error_list = json_array();
    for(int i = 0; i < REFUSED_CARDS; i++) {
        /*  Strict FIFO of the warnings and errors: one warning per card
         *  refused, and no error  */
        json_array_append_new(error_list, json_pack("{s:s}", "msg", REFUSED_MSG));
    }
    set_expected_results(
        APP_NAME,
        error_list,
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

    if(refused_lines != REFUSED_CARDS || refused_wrong) {
        printf("%sERROR --> %s: lines %d (expected %d), wrong %d%s\n",
            On_Red BWhite,
            "a card of an Origin not allowed is not ONE capped warning of Auth with its peername",
            refused_lines,
            REFUSED_CARDS,
            refused_wrong,
            Color_Off
        );
        result += -1;
    }
    if(authentications != ACCEPTED_CARDS + FOREIGN_CARDS) {
        printf("%sERROR --> %s: %d (expected %d)%s\n",
            On_Red BWhite,
            "the authentication is not asked for a refused cookie",
            authentications,
            ACCEPTED_CARDS + FOREIGN_CARDS,
            Color_Off
        );
        result += -1;
    }
    if(cookie_logged) {
        printf("%sERROR --> %s: %d lines%s\n",
            On_Red BWhite,
            "the token of the cookie was written to the log",
            cookie_logged,
            Color_Off
        );
        result += -1;
    }
    if(test_cookie_origin_failed) {
        result += -1;
    }
}

/***************************************************************************
 *                      Main
 ***************************************************************************/
int main(int argc, char *argv[])
{
    /*
     *  A server that cannot load its certificate exits with 0 at its first
     *  start (build_ssl_ctx()), and the test would pass having run nothing
     */
    if(access("/yuneta/agent/certs/localhost.crt", R_OK) != 0 ||
            access("/yuneta/agent/certs/localhost.key", R_OK) != 0) {
        printf("%sERROR --> %s%s\n", On_Red BWhite,
            "cannot read /yuneta/agent/certs/localhost.{crt,key}", Color_Off);
        return -1;
    }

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
        "peer_log",
        0,
        peer_log_write,
        0
    );
    gobj_log_add_handler("peer_log", "peer_log", LOG_OPT_ALL, 0);

    /*------------------------------------------------*
     *      To check memory loss
     *------------------------------------------------*/
    unsigned long memory_check_list[] = {0, 0};
    set_memory_check_list(memory_check_list);

    set_auto_kill_time(20);    // a crash-free hang must not hang the suite (the test takes ~1 s)

    /*------------------------------------------------*
     *          Start yuneta
     *------------------------------------------------*/
    helper_quote2doublequote(fixed_config);
    helper_quote2doublequote(variable_config);
    yuneta_setup(
        NULL,       // persistent_attrs
        NULL,       // command_parser
        NULL,       // stats_parser
        NULL,       // authz_checker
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
