/****************************************************************************
 *          MAIN_TEST16.C
 *
 *          Test: a peer that asks TLS for answers and does not read them
 *          (see c_test16.c)
 *
 *          The peer is a process of its own (peer_that_does_not_read()),
 *          forked before the yuno starts, with OpenSSL alone. It must see
 *          its connection dropped before it sends all its requests.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <errno.h>
#include <signal.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <yunetas.h>
#include "c_test16.h"

#ifndef CONFIG_HAVE_OPENSSL

int main(int argc, char *argv[])
{
    (void)argc;
    (void)argv;
    printf("test_tcps_test16: SKIP (CONFIG_HAVE_OPENSSL not set)\n");
    return 0;
}

#else /* CONFIG_HAVE_OPENSSL */

#include <openssl/ssl.h>
#include <openssl/err.h>

/***************************************************************************
 *                      Names
 ***************************************************************************/
#define TEST16_PORT     "7735"
#define PEER_REQUESTS   400000  // far over what the bound and the two sockets hold

#define APP_NAME        "test_tcps_test16"  // must be the executable's name
#define APP_DOC         "Test C_TCPS with a peer that does not read the answers of TLS"

#define APP_VERSION     "1.0.0"
#define APP_SUPPORT     "<support@artgins.com>"
#define APP_DATETIME    __DATE__ " " __TIME__

#define DEBUG_MEMORY            false
#define MEM_MAX_BLOCK           0       // use default
#define MEM_MAX_SYSTEM_MEMORY   0       // use default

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
        'i18n_dirname': '/yuneta/share/locale/',                    \n\
        'i18n_domain': 'test_timer',                                \n\
        'trace_levels': {                                           \n\
            'C_TCP': ['connections'],                               \n\
            'C_TCP_S': ['listen', 'not-accepted']                   \n\
        }                                                           \n\
    },                                                              \n\
    'global': {                                                     \n\
        '__input_side__.__json_config_variables__': {               \n\
            '__input_url__': 'tcps://0.0.0.0:" TEST16_PORT "',      \n\
            '__input_host__': '0.0.0.0',                            \n\
            '__input_port__': '" TEST16_PORT "'                     \n\
        }                                                           \n\
    },                                                              \n\
    'services': [                                                   \n\
        {                                                           \n\
            'name': 'c_test16',                                      \n\
            'gclass': 'C_TEST16',                                    \n\
            'default_service': true,                                \n\
            'autostart': true,                                      \n\
            'autoplay': false,                                      \n\
            'kw': {                                                 \n\
            },                                                      \n\
            'children': [                                            \n\
            ]                                                       \n\
        },                                                          \n\
        {                                                           \n\
            'name': '__input_side__',                               \n\
            'gclass': 'C_IOGATE',                                   \n\
            'autostart': false,                                     \n\
            'autoplay': false,                                      \n\
            'kw': {                                                 \n\
            },                                                      \n\
            'children': [                                            \n\
                {                                                   \n\
                    'name': 'server_port',                          \n\
                    'gclass': 'C_TCP_S',                            \n\
                    'kw': {                                         \n\
                        'crypto': {                                 \n\
                            'library': 'openssl',      \n\
'ssl_certificate': '/yuneta/agent/certs/localhost.crt',             \n\
'ssl_certificate_key': '/yuneta/agent/certs/localhost.key',         \n\
                            'trace': false                          \n\
                        },                                          \n\
                        'url': '(^^__input_url__^^)',               \n\
                        'child_tree_filter': {                      \n\
                            'kw': {                                 \n\
                                '__gclass_name__': 'C_CHANNEL',     \n\
                                '__disabled__': false,               \n\
                                'connected': false                  \n\
                            }                                       \n\
                        }                                           \n\
                    }                                               \n\
                }                                                   \n\
            ],                                                      \n\
            '[^^children^^]': {                                      \n\
                '__range__': [1,1],                                  \n\
                '__vars__': {                                        \n\
                },                                                  \n\
                '__content__': {                                     \n\
                    'name': '__input_port__-(^^__range__^^)',        \n\
                    'gclass': 'C_CHANNEL',                          \n\
                    'children': [                                    \n\
                        {                                           \n\
                            'name': '__input_port__-(^^__range__^^)', \n\
                            'gclass': 'C_PROT_RAW',               \n\
                            'kw': {                                 \n\
                            },                                      \n\
                            'children': [                            \n\
                                {                                   \n\
                                    'name': '__input_port__-(^^__range__^^)', \n\
                                    'gclass': 'C_TCP',              \n\
                                    'kw': {                         \n\
                                        'timeout_stop_tx': 1000     \n\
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
    result += register_c_test16();

    /*------------------------------------------------*
     *          Traces
     *------------------------------------------------*/
    // Avoid timer trace, too much information
    gobj_set_gclass_no_trace(gclass_find_by_name(C_TIMER0), "machine", TRUE);
    gobj_set_gclass_no_trace(gclass_find_by_name(C_TIMER), "machine", TRUE);
    gobj_set_global_no_trace("timer_periodic", TRUE);

    gobj_set_gclass_trace(gclass_find_by_name(C_IEVENT_SRV), "identity-card", TRUE);
    gobj_set_gclass_trace(gclass_find_by_name(C_IEVENT_CLI), "identity-card", TRUE);

    // Samples of global traces
    gobj_set_gobj_trace(0, "create_delete", TRUE, 0);
    gobj_set_gobj_trace(0, "start_stop", TRUE, 0);
    gobj_set_gobj_trace(0, "machine", TRUE, 0);
    gobj_set_gobj_trace(0, "liburing", TRUE, 0);

    /*------------------------------*
     *  Start test
     *------------------------------*/
    json_t *errors_list = json_pack("[{s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}]",
        "msg", "Starting yuno",
        "msg", "Listening...",
        "msg", "Playing yuno",
        "msg", "Connected",
        "msg", "TLS Handshake OK",
        "msg", "The peer does not read what TLS answers by itself, connection dropped",
        "msg", "The peer did not take the data in flight in timeout_stop_tx, connection aborted",
        "msg", "Disconnected",
        "msg", "Exit to die",
        "msg", "Pausing yuno",
        "msg", "Yuno stopped, gobj end"
    );

    set_expected_results( // Check that no logs happen
        APP_NAME, // test name
        errors_list, // errors_list,
        NULL,   // expected, NULL: we want to check only the logs
        NULL,   // ignore_keys
        1       // verbose
    );

    MT_START_TIME(time_measure)

    return result;
}

/***************************************************************************
 *  HACK This function is executed on yunetas environment (mem, log, paths)
 *  BEFORE creating the yuno
 ***************************************************************************/
static void cleaning(void)
{
    MT_INCREMENT_COUNT(time_measure, 1)
    MT_PRINT_TIME(time_measure, APP_NAME)

    result += test_json(NULL);  // NULL: we want to check only the logs
}

/***************************************************************************
 *  What OpenSSL has to send, to the socket
 ***************************************************************************/
PRIVATE int send_what_waits(SSL *ssl, int fd)
{
    char bf[16*1024];
    int n;
    while((n = BIO_read(SSL_get_wbio(ssl), bf, sizeof(bf))) > 0) {
        for(int sent = 0; sent < n;) {
            ssize_t ret = send(fd, bf + sent, (size_t)(n - sent), 0);
            if(ret <= 0) {
                return -1;
            }
            sent += (int)ret;
        }
    }
    return 0;
}

/***************************************************************************
 *  The peer: its handshake, and then requests of a change of keys, with no
 *  read. 0: the server dropped it. 3: it sent them all. Another: it did not
 *  get to send them.
 ***************************************************************************/
PRIVATE int peer_that_does_not_read(void)
{
    signal(SIGPIPE, SIG_IGN);

    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_port = htons((uint16_t)atoi(TEST16_PORT)),
        .sin_addr.s_addr = htonl(INADDR_LOOPBACK)
    };
    int fd = -1;
    for(int i = 0; i < 200; i++) {      // the server is starting: up to 20 s
        fd = socket(AF_INET, SOCK_STREAM, 0);
        int size = 4096;
        setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &size, sizeof(size));
        if(connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0) {
            break;
        }
        close(fd);
        fd = -1;
        usleep(100*1000);
    }
    if(fd < 0) {
        printf("the peer cannot connect\n");
        return 1;
    }

    SSL_CTX *ctx = SSL_CTX_new(TLS_client_method());
    SSL_CTX_set_min_proto_version(ctx, TLS1_3_VERSION);
    SSL_CTX_set_verify(ctx, SSL_VERIFY_NONE, NULL);
    SSL *ssl = SSL_new(ctx);
    SSL_set_bio(ssl, BIO_new(BIO_s_mem()), BIO_new(BIO_s_mem()));   // OpenSSL has no sockets here (no-sock)
    SSL_set_connect_state(ssl);
    while(SSL_do_handshake(ssl) != 1) {
        char bf[16*1024];
        ssize_t n = send_what_waits(ssl, fd) < 0? -1 : recv(fd, bf, sizeof(bf), 0);
        if(n <= 0) {
            printf("the peer cannot end its handshake\n");
            return 2;
        }
        BIO_write(SSL_get_rbio(ssl), bf, (int)n);
    }

    for(int i = 0; i < PEER_REQUESTS; i++) {
        if(SSL_key_update(ssl, SSL_KEY_UPDATE_REQUESTED) != 1 || SSL_do_handshake(ssl) != 1) {
            printf("the peer cannot ask for a change of keys\n");
            return 2;
        }
        if(send_what_waits(ssl, fd) < 0) {
            printf("the peer was dropped at its request %d (%s)\n", i, strerror(errno));
            return 0;
        }
    }
    printf("the peer sent its %d requests\n", PEER_REQUESTS);
    return 3;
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

    pid_t peer = fork();
    if(peer == 0) {
        int ret = peer_that_does_not_read();
        fflush(stdout);
        _exit(ret);
    }

    /*------------------------------*
     *  Captura salida logger
     *------------------------------*/
    glog_init();

    /*
     *  Add all handlers very early
     */
    gobj_log_add_handler("stdout", "stdout", LOG_OPT_ALL, 0);

    gobj_log_register_handler(
        "testing",          // handler_name
        0,                  // close_fn
        capture_log_write,  // write_fn
        0                   // fwrite_fn
    );
    gobj_log_add_handler("test_capture", "testing", LOG_OPT_UP_INFO, 0);


    /*------------------------------------------------*
     *      To check memory loss
     *------------------------------------------------*/
    unsigned long memory_check_list[] = {0, 0}; // WARNING: the list ended with 0
    set_memory_check_list(memory_check_list);

    /*------------------------------------------------*
     *          Start yuneta
     *------------------------------------------------*/
    helper_quote2doublequote(fixed_config);
    helper_quote2doublequote(variable_config);
    yuneta_setup(
        NULL,       // persistent_attrs, default internal dbsimple
        NULL,       // command_parser, default internal command_parser
        NULL,       // stats_parser, default internal stats_parser
        NULL,       // authz_checker, default Monoclass C_AUTHZ
        NULL,       // authentication_parser, default Monoclass C_AUTHZ
        MEM_MAX_BLOCK,
        MEM_MAX_SYSTEM_MEMORY
    );

    result += yuneta_entry_point(
        argc, argv,
        APP_NAME, APP_VERSION, APP_SUPPORT, APP_DOC, APP_DATETIME,
        fixed_config,
        variable_config,
        register_yuno_and_more,
        cleaning
    );

    int status = 0;
    if(peer < 0 || waitpid(peer, &status, 0) != peer || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        printf("%sERROR --> %s%s (status %d)\n", On_Red BWhite, "the peer was not dropped", Color_Off, status);
        result += -1;
    }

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

#endif /* CONFIG_HAVE_OPENSSL */
