/****************************************************************************
 *          test_log_udp_handler.c
 *
 *          The UDP client of the log (log_udp_handler.c):
 *
 *          - udpc_open() refuses a bf_size or an udp_frame_size above its
 *            limit (UDPC_MAX_BUFFER_SIZE, UDPC_MAX_UDP_FRAME_SIZE). Up to
 *            7.33.0 a bf_size of SIZE_MAX (a -1 read into a size_t)
 *            reserved bf_size + 1 = 0 bytes, and every record was then
 *            written past that block.
 *          - a sendto() that fails closes the socket, and nothing else. Up
 *            to 7.33.0 udpc_write() closed it a second time after
 *            _udpc_write() had set it to 0: a close(0).
 *          - a record that a udp log handler cannot send gets to the
 *            handlers after it. Up to 7.44.5 they did not get it.
 *          - the record after one that failed is sent. When there is no room
 *            to send, the socket is the same, so the receiver sees the gap in
 *            the sequence. Up to 7.44.5 each failure closed the socket, and
 *            the next record opened another one and was lost.
 *
 *          The datagrams go to 255.255.255.255:7950 (refused by the kernel:
 *          the socket has no SO_BROADCAST), to 127.0.0.1:7950 (nobody
 *          listens) and to a port that the kernel gives to this test.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <yunetas.h>

#define APP "test_log_udp_handler"

#define URL_REFUSED     "udp://255.255.255.255:7950"
#define URL_NOBODY      "udp://127.0.0.1:7950"

/***************************************************************************
 *      Data
 ***************************************************************************/
PRIVATE int global_result = 0;

PRIVATE void check(BOOL ok, const char *name)
{
    if(ok) {
        printf("ok   %s\n", name);
    } else {
        printf("FAIL %s\n", name);
        global_result += -1;
    }
}

/***************************************************************************
 *  The sizes udpc_open() takes
 ***************************************************************************/
PRIVATE void test_open_limits(void)
{
    udpc_t udpc;

    udpc = udpc_open(URL_NOBODY, NULL, NULL, (size_t)-1, 0, OUTPUT_FORMAT_YUNETA, FALSE);
    check(!udpc, "a bf_size of SIZE_MAX (a -1): NULL");
    if(udpc) {
        udpc_close(udpc);   // not written to: its buffer has 0 bytes
    }

    udpc = udpc_open(
        URL_NOBODY, NULL, NULL, (size_t)UDPC_MAX_BUFFER_SIZE + 1, 0, OUTPUT_FORMAT_YUNETA, FALSE
    );
    check(!udpc, "a bf_size above UDPC_MAX_BUFFER_SIZE: NULL");
    if(udpc) {
        udpc_close(udpc);
    }

    udpc = udpc_open(
        URL_NOBODY, NULL, NULL, 0, (size_t)UDPC_MAX_UDP_FRAME_SIZE + 1, OUTPUT_FORMAT_YUNETA, FALSE
    );
    check(!udpc, "an udp_frame_size above UDPC_MAX_UDP_FRAME_SIZE: NULL");
    if(udpc) {
        udpc_close(udpc);
    }

    udpc = udpc_open(URL_NOBODY, NULL, NULL, 0, (size_t)-1, OUTPUT_FORMAT_YUNETA, FALSE);
    check(!udpc, "an udp_frame_size of SIZE_MAX (a -1): NULL");
    if(udpc) {
        udpc_close(udpc);
    }

    udpc = udpc_open(URL_NOBODY, NULL, NULL, 1024, 512, OUTPUT_FORMAT_YUNETA, FALSE);
    check(udpc != NULL, "bf_size 1024, udp_frame_size 512: open");
    if(udpc) {
        char record[2000];
        memset(record, 'r', sizeof(record));
        record[sizeof(record) - 1] = 0;
        check(udpc_write(udpc, 6, record, strlen(record)) == -1,
            "a record longer than bf_size: -1, not written");
        record[900] = 0;
        check(udpc_write(udpc, 6, record, strlen(record)) == 0,
            "a record of 900 bytes in datagrams of 512: 0");
        udpc_close(udpc);
    }

    udpc = udpc_open(
        URL_NOBODY, NULL, NULL, UDPC_MAX_BUFFER_SIZE, UDPC_MAX_UDP_FRAME_SIZE, OUTPUT_FORMAT_YUNETA, FALSE
    );
    check(udpc != NULL, "bf_size and udp_frame_size at their limits: open");
    if(udpc) {
        udpc_close(udpc);
    }

    udpc = udpc_open(URL_NOBODY, NULL, NULL, 0, 0, OUTPUT_FORMAT_YUNETA, FALSE);
    check(udpc != NULL, "bf_size 0 and udp_frame_size 0, the defaults: open");
    if(udpc) {
        udpc_close(udpc);
    }
}

/***************************************************************************
 *  A sendto() that fails must not close the descriptor 0
 ***************************************************************************/
PRIVATE void test_failed_send_keeps_fd0(void)
{
    /*
     *  The descriptor 0 of this test is its own, whatever ctest gave it
     */
    int fd = open("/dev/null", O_RDONLY);
    if(fd < 0 || (fd != 0 && dup2(fd, 0) < 0)) {
        check(FALSE, "cannot open /dev/null as the descriptor 0");
        return;
    }
    if(fd > 0) {
        close(fd);
    }

    udpc_t udpc = udpc_open(URL_REFUSED, NULL, NULL, 0, 0, OUTPUT_FORMAT_YUNETA, FALSE);
    check(udpc != NULL, "open to the broadcast address");
    if(!udpc) {
        return;
    }

    for(int i=0; i<3; i++) {
        /*
         *  The sendto() fails (EACCES, no SO_BROADCAST) and the socket is
         *  closed; the next record opens it again
         */
        int ret = udpc_write(udpc, 6, "record", 6);
        check(ret == -1, "a record to the broadcast address: -1");
        check(fcntl(0, F_GETFD) != -1, "the descriptor 0 is still open");
    }

    udpc_close(udpc);
    check(fcntl(0, F_GETFD) != -1, "the descriptor 0 is still open after the close");
}

/***************************************************************************
 *  A log handler after a udp one that cannot send
 ***************************************************************************/
PRIVATE int records_counted = 0;

PRIVATE int count_write(void *h, int priority, const char *bf, size_t len)
{
    records_counted++;
    return 0;
}

PRIVATE void test_failed_send_and_next_handler(void)
{
    udpc_t udpc = udpc_open(URL_REFUSED, NULL, NULL, 0, 0, OUTPUT_FORMAT_YUNETA, FALSE);
    check(udpc != NULL, "open to the broadcast address, for a log handler");
    if(!udpc) {
        return;
    }
    gobj_log_register_handler("count", 0, count_write, 0);
    gobj_log_add_handler("refused", "udp", LOG_OPT_ALL, udpc);
    gobj_log_add_handler("count", "count", LOG_OPT_ALL, 0);

    for(int i=0; i<3; i++) {
        gobj_log_info(0, 0,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "a record that the udp handler cannot send",
            NULL
        );
    }
    check(records_counted == 3, "the handler after the udp one gets each record");

    gobj_log_del_handler("count");
    gobj_log_del_handler("refused");    // it closes the udpc
}

/***************************************************************************
 *  A connected TCP socket that takes no byte more: its sendto() gives EAGAIN
 ***************************************************************************/
PRIVATE int open_full_socket(int *peer)
{
    struct sockaddr_in addr = {0};
    socklen_t addr_len = sizeof(addr);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    int fd = -1;
    *peer = -1;
    int listener = socket(AF_INET, SOCK_STREAM, 0);
    if(listener >= 0 &&
            bind(listener, (struct sockaddr *)&addr, sizeof(addr)) == 0 &&
            listen(listener, 1) == 0 &&
            getsockname(listener, (struct sockaddr *)&addr, &addr_len) == 0) {
        fd = socket(AF_INET, SOCK_STREAM|SOCK_NONBLOCK, 0);
        if(fd >= 0 && connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0 && errno != EINPROGRESS) {
            close(fd);
            fd = -1;
        }
        if(fd >= 0) {
            *peer = accept(listener, NULL, NULL);
            char block[4096] = {0};
            while(send(fd, block, sizeof(block), 0) > 0) {
                ;
            }
        }
    }
    if(listener >= 0) {
        close(listener);
    }
    return fd;
}

/***************************************************************************
 *  Is there a record with this sequence? `port`: the one it comes from
 ***************************************************************************/
PRIVATE BOOL has_record(int fd, const char *sequence, int *port)
{
    char bf[256] = {0};
    struct sockaddr_in from = {0};
    socklen_t from_len = sizeof(from);
    if(recvfrom(fd, bf, sizeof(bf) - 1, 0, (struct sockaddr *)&from, &from_len) <= 0) {
        return FALSE;
    }
    *port = ntohs(from.sin_port);
    return strncmp(bf + 1, sequence, 8) == 0;   // after the priority
}

/***************************************************************************
 *  The records after one that failed
 ***************************************************************************/
PRIVATE void test_records_after_failed_send(void)
{
    struct sockaddr_in addr = {0};
    socklen_t addr_len = sizeof(addr);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    int full_peer;
    int full = open_full_socket(&full_peer);
    int receiver = socket(AF_INET, SOCK_DGRAM|SOCK_NONBLOCK, 0);
    if(full < 0 || receiver < 0 ||
            bind(receiver, (struct sockaddr *)&addr, sizeof(addr)) < 0 ||
            getsockname(receiver, (struct sockaddr *)&addr, &addr_len) < 0) {
        check(FALSE, "cannot open the sockets of the test");
        return;
    }

    char url[80];
    snprintf(url, sizeof(url), "udp://127.0.0.1:%d", (int)ntohs(addr.sin_port));

    int fd = dup(receiver);     // the number that the socket of the handler takes
    close(fd);
    udpc_t udpc = udpc_open(url, NULL, NULL, 0, 0, OUTPUT_FORMAT_YUNETA, FALSE);
    check(udpc != NULL, "open to a port that receives");
    if(!udpc) {
        return;
    }

    int port = 0;
    int port2 = 0;
    check(udpc_write(udpc, 6, "record", 6) == 0 && has_record(receiver, "00000000", &port),
        "the first record goes with the sequence 0");

    int saved = dup(fd);
    dup2(full, fd);
    check(udpc_write(udpc, 6, "record", 6) == -1, "no room to send (EAGAIN): -1");
    check(fcntl(fd, F_GETFD) != -1, "no room to send: the socket is not closed");
    dup2(saved, fd);
    close(saved);
    check(udpc_write(udpc, 6, "record", 6) == 0 && has_record(receiver, "00000002", &port2),
        "the next one goes with the sequence 2");
    check(port == port2, "and from the same port: the receiver sees the gap");

    close(fd);
    check(udpc_write(udpc, 6, "record", 6) == -1, "a socket that is not good (EBADF): -1");
    check(udpc_write(udpc, 6, "record", 6) == 0 && has_record(receiver, "00000004", &port2),
        "the next one opens another socket and goes");

    udpc_close(udpc);
    close(receiver);
    close(full);
    if(full_peer >= 0) {
        close(full_peer);
    }
}

/***************************************************************************
 *                      Main
 ***************************************************************************/
int main(int argc, char *argv[])
{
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

    unsigned long memory_check_list[] = {0}; // WARNING: list ended with 0
    set_memory_check_list(memory_check_list);

    gobj_start_up(
        argc,
        argv,
        NULL,   // jn_global_settings
        NULL,   // persistent_attrs
        NULL,   // global_command_parser
        NULL,   // global_stats_parser
        NULL,   // global_authz_checker
        NULL    // global_authentication_parser
    );

    gobj_log_add_handler("stdout", "stdout", LOG_OPT_ALL, 0);

    test_open_limits();
    test_failed_send_keeps_fd0();
    test_failed_send_and_next_handler();
    test_records_after_failed_send();

    gobj_end();

    int result = global_result;
    if(get_cur_system_memory()!=0) {
        printf("%sERROR --> %s%s\n", On_Red BWhite, "system memory not free", Color_Off);
        print_track_mem();
        result += -1;
    }
    if(result<0) {
        printf("<-- %sTEST FAILED%s: %s\n", On_Red BWhite, Color_Off, APP);
    } else {
        printf("\n%s: PASS\n", APP);
    }
    return test_exit_code(result);
}
