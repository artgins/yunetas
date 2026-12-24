/****************************************************************************
 *          test_yevent_fsync.c
 *
 *          yev_create_fsync_event(): a file, or a directory, is written to
 *          its disk without blocking the loop.
 *
 *          Cases
 *          -----
 *          A.  A file, with fsync(): IDLE, result 0.
 *          B.  The same event, started again from its callback with another
 *              file and YEV_FLAG_DATASYNC, and then with a directory.
 *          C.  What has no fsync (a pipe): STOPPED, -EINVAL. The event is
 *              started again with a file and works.
 *          D.  Stopped with its fsync in the kernel, and the fd closed: one
 *              callback, no warning, whatever ends first (the fsync or its
 *              cancel). Many times, each one with an event of its own: the
 *              end of an fsync can come late in a machine with load.
 *          E.  Destroyed with its fsync in the kernel: no callback.
 *          F.  No fd: it does not start.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <unistd.h>
#include <signal.h>

#include <gobj.h>
#include <testing.h>
#include <ansi_escape_codes.h>
#include <yev_loop.h>
#include <helpers.h>

#define APP     "test_yevent_fsync"
#define ROUNDS  50

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE yev_loop_h yev_loop;
PRIVATE char directory[PATH_MAX];
PRIVATE int result = 0;

PRIVATE int callbacks = 0;
PRIVATE int cb_result = 99;
PRIVATE yev_state_t cb_state;

PRIVATE int next_fds[2] = {-1, -1};     // what the callback syncs next, 0 ends
PRIVATE BOOL next_datasync[2];
PRIVATE int next = 2;

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void expect_int(const char *what, long found, long expected)
{
    if(found != expected) {
        printf("%sERROR%s --> %s: %ld, expected %ld\n",
            On_Red BWhite, Color_Off, what, found, expected);
        result += -1;
    }
}

PRIVATE int fsync_callback(yev_event_h yev_event)
{
    callbacks++;
    cb_result = yev_get_result(yev_event);
    cb_state = yev_get_state(yev_event);
    if(next < 2) {
        yev_set_fd(yev_event, next_fds[next]);
        yev_set_flag(yev_event, YEV_FLAG_DATASYNC, next_datasync[next]);
        next++;
        expect_int("B. started from the callback", yev_start_event(yev_event), 0);
    }
    return 0;
}

PRIVATE int new_file(const char *name)
{
    char path[PATH_MAX];
    build_path(path, sizeof(path), directory, name, NULL);
    int fd = open(path, O_CREAT|O_TRUNC|O_WRONLY|O_CLOEXEC, 0660);
    char bf[4096];
    memset(bf, 'x', sizeof(bf));
    if(fd < 0 || write(fd, bf, sizeof(bf)) != (ssize_t)sizeof(bf)) {
        expect_int("cannot write the file, errno", errno, 0);
    }
    return fd;
}

/***************************************************************************
 *  Run the loop until `n` callbacks came, two seconds at most
 ***************************************************************************/
PRIVATE void wait_callbacks(int n)
{
    uint64_t timeout = start_msectimer(2000);
    while(callbacks < n && !test_msectimer(timeout)) {
        yev_loop_run_once(yev_loop);
    }
}

PRIVATE void spend_ms(int ms)
{
    uint64_t timeout = start_msectimer(ms);
    while(!test_msectimer(timeout)) {
        yev_loop_run_once(yev_loop);
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void do_test(void)
{
    int fd = new_file("one");
    int fd2 = new_file("two");
    int dir_fd = open(directory, O_RDONLY|O_DIRECTORY|O_CLOEXEC);
    int not_a_file[2];
    if(pipe(not_a_file) < 0) {
        expect_int("no pipe, errno", errno, 0);
        return;
    }

    set_expected_results("A, B. files and a directory", NULL, NULL, NULL, 1);
    yev_event_h yev_event = yev_create_fsync_event(yev_loop, fsync_callback, 0, fd);
    next_fds[0] = fd2;
    next_datasync[0] = TRUE;
    next_fds[1] = dir_fd;
    next_datasync[1] = FALSE;
    next = 0;
    expect_int("A. the start", yev_start_event(yev_event), 0);
    expect_int("A. no callback inside the start", callbacks, 0);
    wait_callbacks(3);
    expect_int("B. the callbacks", callbacks, 3);
    expect_int("B. the result", cb_result, 0);
    expect_int("B. the state", cb_state, YEV_ST_IDLE);
    result += test_json(NULL);

    set_expected_results("C. what has no fsync", NULL, NULL, NULL, 1);
    callbacks = 0;
    yev_set_fd(yev_event, not_a_file[0]);
    yev_start_event(yev_event);
    wait_callbacks(1);
    expect_int("C. the result", cb_result, -EINVAL);
    expect_int("C. the state", cb_state, YEV_ST_STOPPED);
    yev_set_fd(yev_event, fd);
    expect_int("C. started again", yev_start_event(yev_event), 0);
    wait_callbacks(2);
    expect_int("C. the result now", cb_result, 0);
    result += test_json(NULL);

    set_expected_results("D. stopped with its fsync in the kernel", NULL, NULL, NULL, 1);
    for(int i = 0; i < ROUNDS; i++) {
        callbacks = 0;
        int fd3 = new_file("three");
        yev_event_h yev_event3 = yev_create_fsync_event(yev_loop, fsync_callback, 0, fd3);
        yev_start_event(yev_event3);
        expect_int("D. the stop", yev_stop_event(yev_event3), 0);
        close(fd3);
        wait_callbacks(1);
        expect_int("D. one callback", callbacks, 1);
        expect_int("D. the state", cb_state, YEV_ST_STOPPED);
        if(cb_result >= 0) {
            expect_int("D. the result is not negative", cb_result, -ECANCELED);
        }
        spend_ms(5);    // the end of an fsync that the cancel did not reach
        expect_int("D. still one callback", callbacks, 1);
        yev_destroy_event(yev_event3);
    }
    result += test_json(NULL);

    set_expected_results("E. destroyed with its fsync in the kernel", NULL, NULL, NULL, 1);
    callbacks = 0;
    int fd4 = new_file("four");
    yev_set_fd(yev_event, fd4);
    yev_start_event(yev_event);
    yev_stop_event(yev_event);
    yev_destroy_event(yev_event);
    close(fd4);
    spend_ms(50);
    expect_int("E. no callback", callbacks, 0);
    result += test_json(NULL);

    set_expected_results("F. no fd",
        json_pack("[{s:s}]", "msg", "Cannot start event: fd negative"), NULL, NULL, 1
    );
    yev_event = yev_create_fsync_event(yev_loop, fsync_callback, 0, -1);
    expect_int("F. the start", yev_start_event(yev_event), -1);
    yev_destroy_event(yev_event);
    result += test_json(NULL);

    close(fd);
    close(fd2);
    close(dir_fd);
    close(not_a_file[0]);
    close(not_a_file[1]);
}

/***************************************************************************
 *              Main
 ***************************************************************************/
int main(int argc, char *argv[])
{
    sys_malloc_fn_t malloc_func;
    sys_free_fn_t free_func;
    gbmem_get_json_allocators(&malloc_func, &free_func);
    json_set_alloc_funcs(malloc_func, free_func);

    unsigned long memory_check_list[] = {0, 0};
    set_memory_check_list(memory_check_list);

    init_backtrace_with_backtrace(argv[0]);
    set_show_backtrace_fn(show_backtrace_with_backtrace);

    gobj_start_up(argc, argv, NULL, NULL, NULL, NULL, NULL, NULL);

    gobj_log_add_handler("stdout", "stdout", LOG_OPT_ALL, 0);
    gobj_log_register_handler("testing", 0, capture_log_write, 0);
    gobj_log_add_handler("test_capture", "testing", LOG_OPT_UP_INFO, 0);

    build_path(directory, sizeof(directory), getenv("HOME"), "tests_yuneta", "yev_fsync", NULL);
    mkrdir(directory, 02770);

    yev_loop_create(0, 2024, 10, NULL, &yev_loop);
    do_test();
    yev_loop_stop(yev_loop);
    yev_loop_destroy(yev_loop);
    rmrdir(directory);

    gobj_end();

    if(get_cur_system_memory() != 0) {
        printf("%sERROR --> %s%s\n", On_Red BWhite, "system memory not free", Color_Off);
        print_track_mem();
        result += -1;
    }

    if(result < 0) {
        printf("<-- %sTEST FAILED%s: %s\n", On_Red BWhite, Color_Off, APP);
    } else {
        printf("<-- %sTEST OK%s: %s\n", On_Green BWhite, Color_Off, APP);
    }
    return test_exit_code(result);
}
