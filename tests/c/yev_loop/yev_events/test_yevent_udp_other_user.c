/****************************************************************************
 *          test_yevent_udp_other_user.c
 *
 *          Who can bind beside a UDP listener: a socket of the same user,
 *          and nobody else.
 *
 *          Up to 7.33.0 yev_create_accept_event() set SO_REUSEADDR on a UDP
 *          socket. Beside such a socket the kernel lets ANY user bind the
 *          same address with the same option, and the last socket bound
 *          gets the datagrams: a local account took the log lines sent to
 *          logcenter (udp://127.0.0.1:1992) and the datagrams of every
 *          C_UDP_S. Now a UDP listener has SO_REUSEPORT, which the kernel
 *          checks against the uid.
 *
 *          Cases
 *          -----
 *          A.  A UDP listener has no SO_REUSEADDR, and has SO_REUSEPORT.
 *          B.  A second socket with SO_REUSEADDR cannot bind its address
 *              (EADDRINUSE). Red up to 7.33.0: it bound.
 *          C.  A second socket of the same user with SO_REUSEPORT binds:
 *              a yuno launched again at once finds the socket of the dead
 *              one still there (its io_uring ring holds it a while).
 *          D.  Only when the test runs as root: a process of another user
 *              (nobody) cannot bind it, with both options set.
 *          E.  A TCP listener keeps SO_REUSEADDR, and has no SO_REUSEPORT
 *              without `shared`.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <signal.h>
#include <grp.h>
#include <sys/wait.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <gobj.h>
#include <testing.h>
#include <ansi_escape_codes.h>
#include <yev_loop.h>
#include <helpers.h>

#define APP "test_yevent_udp_other_user"

#define UID_NOBODY  65534

/***************************************************************
 *              Prototypes
 ***************************************************************/
PRIVATE void yuno_catch_signals(void);

/***************************************************************
 *              Data
 ***************************************************************/
yev_loop_h yev_loop;
int result = 0;

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void fail(const char *what)
{
    printf("%sERROR%s <-- %s\n", On_Red BWhite, Color_Off, what);
    result += -1;
}

/***************************************************************************
 *  The loop callback: its timeout ends a run
 ***************************************************************************/
PRIVATE int yev_loop_callback(yev_event_h yev_event)
{
    if(!yev_event) {
        return -1;  // break the loop
    }
    return 0;
}

/***************************************************************************
 *  A socket option of a listener, -1 if it cannot be read
 ***************************************************************************/
PRIVATE int sock_option(int fd, int option)
{
    int value = 0;
    socklen_t len = sizeof(value);
    if(getsockopt(fd, SOL_SOCKET, option, &value, &len) < 0) {
        return -1;
    }
    return value? 1 : 0;
}

/***************************************************************************
 *  Bind a UDP socket to `addr` with these options.
 *  Return 0 when it binds, else the errno of the bind.
 ***************************************************************************/
PRIVATE int bind_beside(struct sockaddr_in *addr, BOOL reuseaddr, BOOL reuseport)
{
    int fd = socket(AF_INET, SOCK_DGRAM|SOCK_CLOEXEC, 0);
    if(fd < 0) {
        return errno;
    }
    int on = 1;
    if(reuseaddr) {
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
    }
    if(reuseport) {
        setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &on, sizeof(on));
    }
    int err = 0;
    if(bind(fd, (struct sockaddr *)addr, sizeof(*addr)) < 0) {
        err = errno;
    }
    close(fd);
    return err;
}

/***************************************************************************
 *  The same, in a process of the user `nobody`. Return what bind_beside()
 *  returns there, or -1 if the process could not be that user.
 ***************************************************************************/
PRIVATE int bind_beside_as_nobody(struct sockaddr_in *addr)
{
    pid_t pid = fork();
    if(pid < 0) {
        return -1;
    }
    if(pid == 0) {
        if(setgroups(0, NULL) < 0 || setgid(UID_NOBODY) < 0 || setuid(UID_NOBODY) < 0) {
            _exit(255);
        }
        _exit(bind_beside(addr, TRUE, TRUE));
    }
    int status = 0;
    if(waitpid(pid, &status, 0) < 0 || !WIFEXITED(status) || WEXITSTATUS(status) == 255) {
        return -1;
    }
    return WEXITSTATUS(status);
}

/***************************************************************************
 *              Test
 ***************************************************************************/
PRIVATE int do_test(void)
{
    char temp[256];

    /*--------------------------------*
     *  Create the event loop
     *--------------------------------*/
    yev_loop_create(
        0,
        2024,
        10,
        yev_loop_callback,
        &yev_loop
    );

    /*------------------------------------------------------------*
     *  A.  The options of a UDP listener
     *------------------------------------------------------------*/
    yev_event_h yev_udp = yev_create_accept_event(
        yev_loop,
        yev_loop_callback,
        "udp://127.0.0.1:0",    // a free port, taken by the kernel
        0,          // backlog
        FALSE,      // shared
        AF_INET,    // ai_family
        0,          // ai_flags
        0           // gobj
    );
    if(!yev_udp) {
        fail("A: yev_create_accept_event(udp://127.0.0.1:0) FAILED");
        yev_loop_destroy(yev_loop);
        return result;
    }
    int fd_udp = yev_get_fd(yev_udp);
    if(sock_option(fd_udp, SO_REUSEADDR) != 0) {
        fail("A: a UDP listener has SO_REUSEADDR: any user can bind its address");
    }
    if(sock_option(fd_udp, SO_REUSEPORT) != 1) {
        fail("A: a UDP listener has no SO_REUSEPORT: a yuno launched again at once cannot bind");
    }

    struct sockaddr_in udp_addr;
    socklen_t addrlen = sizeof(udp_addr);
    memset(&udp_addr, 0, sizeof(udp_addr));
    if(getsockname(fd_udp, (struct sockaddr *)&udp_addr, &addrlen) < 0) {
        fail("A: getsockname() FAILED");
    }

    /*------------------------------------------------------------*
     *  B.  SO_REUSEADDR does not bind beside it
     *------------------------------------------------------------*/
    int err = bind_beside(&udp_addr, TRUE, FALSE);
    if(err != EADDRINUSE) {
        snprintf(temp, sizeof(temp),
            "B: a socket with SO_REUSEADDR bound the address of the listener (errno %d), expected EADDRINUSE",
            err
        );
        fail(temp);
    }
    err = bind_beside(&udp_addr, FALSE, FALSE);
    if(err != EADDRINUSE) {
        snprintf(temp, sizeof(temp),
            "B: a socket with no option bound the address of the listener (errno %d), expected EADDRINUSE",
            err
        );
        fail(temp);
    }

    /*------------------------------------------------------------*
     *  C.  The same user binds with SO_REUSEPORT
     *------------------------------------------------------------*/
    err = bind_beside(&udp_addr, FALSE, TRUE);
    if(err != 0) {
        snprintf(temp, sizeof(temp),
            "C: a socket of the same user with SO_REUSEPORT did not bind: errno %d %s",
            err, strerror(err)
        );
        fail(temp);
    }

    /*------------------------------------------------------------*
     *  D.  Another user does not, whatever its options
     *------------------------------------------------------------*/
    if(geteuid() == 0) {
        err = bind_beside_as_nobody(&udp_addr);
        if(err < 0) {
            printf("  D: no process of another user could be made: case skipped\n");
        } else if(err != EADDRINUSE) {
            snprintf(temp, sizeof(temp),
                "D: another user bound the address of the listener (errno %d), expected EADDRINUSE",
                err
            );
            fail(temp);
        }
    } else {
        printf("  D: not root, no process of another user: case skipped\n");
    }

    /*------------------------------------------------------------*
     *  E.  A TCP listener is as it was
     *------------------------------------------------------------*/
    yev_event_h yev_tcp = yev_create_accept_event(
        yev_loop,
        yev_loop_callback,
        "tcp://127.0.0.1:0",
        16,         // backlog
        FALSE,      // shared
        AF_INET,    // ai_family
        0,          // ai_flags
        0           // gobj
    );
    if(!yev_tcp) {
        fail("E: yev_create_accept_event(tcp://127.0.0.1:0) FAILED");
    } else {
        if(sock_option(yev_get_fd(yev_tcp), SO_REUSEADDR) != 1) {
            fail("E: a TCP listener has no SO_REUSEADDR");
        }
        if(sock_option(yev_get_fd(yev_tcp), SO_REUSEPORT) != 0) {
            fail("E: a TCP listener not shared has SO_REUSEPORT");
        }
        yev_destroy_event(yev_tcp);
    }

    /*--------------------------------*
     *  End
     *--------------------------------*/
    yev_destroy_event(yev_udp);

    yev_loop_stop(yev_loop);
    yev_loop_run_once(yev_loop);
    yev_loop_destroy(yev_loop);

    return result;
}

/***************************************************************************
 *              Main
 ***************************************************************************/
int main(int argc, char *argv[])
{
    /*----------------------------------*
     *      Startup gobj system
     *----------------------------------*/
    sys_malloc_fn_t malloc_func;
    sys_free_fn_t free_func;

    gbmem_get_json_allocators(
        &malloc_func,
        &free_func
    );

    json_set_alloc_funcs(
        malloc_func,
        free_func
    );

    init_backtrace_with_backtrace(argv[0]);
    set_show_backtrace_fn(show_backtrace_with_backtrace);

    gobj_start_up(
        argc,
        argv,
        NULL,   // jn_global_settings
        NULL,   // persistent_attrs
        NULL,   // global_command_parser
        NULL,   // global_stats_parser
        NULL,   // global_authz_checker
        NULL   // global_authentication_parser
    );

    yuno_catch_signals();

    /*--------------------------------*
     *      Log handlers
     *--------------------------------*/
    gobj_log_add_handler("stdout", "stdout", LOG_OPT_ALL, 0);

    /*------------------------------*
     *  Captura salida logger
     *------------------------------*/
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

    /*--------------------------------*
     *      Test
     *--------------------------------*/
    const char *test = APP;
    set_expected_results( // No log at all
        test,       // test name
        NULL,       // error_list
        NULL,       // expected
        NULL,       // ignore_keys
        1           // verbose
    );

    time_measure_t time_measure;
    MT_START_TIME(time_measure)

    result += do_test();

    MT_INCREMENT_COUNT(time_measure, 1)
    MT_PRINT_TIME(time_measure, test)

    result += test_json(NULL);

    gobj_end();

    if(get_cur_system_memory()!=0) {
        printf("%sERROR%s <-- %s\n", On_Red BWhite, Color_Off, "system memory not free");
        print_track_mem();
        result += -1;
    }

    if(result<0) {
        printf("<-- %sTEST FAILED%s: %s\n", On_Red BWhite, Color_Off, APP);
    }
    return test_exit_code(result);
}

/***************************************************************************
 *      Signal handlers
 ***************************************************************************/
PRIVATE void quit_sighandler(int sig)
{
    static int xtimes_once = 0;
    xtimes_once++;
    yev_loop_reset_running(yev_loop);
    if(xtimes_once > 1) {
        exit(-1);
    }
}

PUBLIC void yuno_catch_signals(void)
{
    struct sigaction sigIntHandler;

    signal(SIGPIPE, SIG_IGN);
    signal(SIGTERM, SIG_IGN);

    memset(&sigIntHandler, 0, sizeof(sigIntHandler));
    sigIntHandler.sa_handler = quit_sighandler;
    sigemptyset(&sigIntHandler.sa_mask);
    sigIntHandler.sa_flags = SA_NODEFER|SA_RESTART;
    sigaction(SIGALRM, &sigIntHandler, NULL);   // to debug in kdevelop
    sigaction(SIGQUIT, &sigIntHandler, NULL);
    sigaction(SIGINT, &sigIntHandler, NULL);    // ctrl+c
}
