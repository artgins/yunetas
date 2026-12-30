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
 *
 *          The datagrams go to 255.255.255.255:7950 (refused by the kernel:
 *          the socket has no SO_BROADCAST) and to 127.0.0.1:7950 (nobody
 *          listens): the test binds no port.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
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
         *  1: the sendto() fails (EACCES, no SO_BROADCAST) and the socket
         *  is closed; 2: the socket is opened again, the record is not
         *  sent; 3: the sendto() fails again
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

    for(int i=0; i<3; i++) {    // sendto() fails, socket opened again, sendto() fails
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
