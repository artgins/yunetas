/****************************************************************************
 *          test_yevent_small_ring.c
 *
 *          No contiguous memory for the ring asked.
 *
 *          The kernel wants each ring in one block of contiguous memory:
 *          2400 entries are two blocks of 256 KB. In a machine whose memory
 *          is fragmented io_uring_setup() answers ENOMEM with gigabytes
 *          free, and up to 7.44.5 the yuno aborted after five tries. Now
 *          the loop takes a smaller ring, with one WARNING.
 *
 *          Setup
 *          -----
 *          io_uring_queue_init_params() is wrapped: it computes the blocks
 *          that the kernel would ask for, answers -ENOMEM when one of them
 *          is larger than the largest free block of the test, and calls the
 *          real one if not. nanosleep() is wrapped, so the test does not
 *          wait the 3 s of the tries.
 *
 *          Process
 *          -------
 *          1. Memory for all: the ring asked, no WARNING.
 *          2. Blocks up to 128 KB: half of the entries, at once.
 *          3. Blocks up to 32 KB: 300 entries (512 in the kernel).
 *          4. Only the submission queue finds no block: the queue of the
 *             completions keeps its size.
 *          5. The memory comes back in the third try: the ring asked.
 *          6. Blocks up to 16 KB: 256 entries, the smallest ring. Also when
 *             the ring asked has 400, less than two times the smallest.
 *          7. A ring of 256 entries is not made smaller: it aborts (in a
 *             child process).
 *          In 1 to 6 a timer runs in the loop, and yev_get_loop_entries()
 *          answers the entries of the ring that it has.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <errno.h>
#include <signal.h>
#include <time.h>
#include <syslog.h>
#include <unistd.h>
#include <sys/wait.h>
#include <sys/resource.h>
#include <liburing.h>
#include <gobj.h>
#include <testing.h>
#include <ansi_escape_codes.h>
#include <yev_loop.h>
#include <helpers.h>

#define APP "test_yevent_small_ring"

#define KB          1024UL
#define NO_LIMIT    (1024UL*1024UL*1024UL)

/***************************************************************
 *              Data
 ***************************************************************/
int result = 0;
int timers_fired = 0;

/*
 *  The machine of the test: its largest free blocks, and the tries after
 *  which its memory comes back (0, never)
 */
size_t largest_sq_block = NO_LIMIT;
size_t largest_cq_block = NO_LIMIT;
int memory_back_in_try = 0;

int tries = 0;              // calls for the ring of the loop
int naps = 0;
unsigned sq_given = 0;
unsigned cq_given = 0;

/*
 *  What the log said
 */
int warnings_retry = 0;
int warnings_smaller = 0;
int warnings_other = 0;
int errors = 0;
int said_entries_got = 0;

/***************************************************************************
 *  The wraps
 ***************************************************************************/
int __real_io_uring_queue_init_params(
    unsigned entries, struct io_uring *ring, struct io_uring_params *p
);
int __wrap_io_uring_queue_init_params(
    unsigned entries, struct io_uring *ring, struct io_uring_params *p
);
int __wrap_nanosleep(const struct timespec *req, struct timespec *rem);

PRIVATE unsigned power_of_2(unsigned n)
{
    unsigned p = 1;
    while(p < n) {
        p *= 2;
    }
    return p;
}

int __wrap_io_uring_queue_init_params(
    unsigned entries,
    struct io_uring *ring,
    struct io_uring_params *p
)
{
    if(entries == 10) {
        // The ring with which the loop looks at what the kernel has
        return __real_io_uring_queue_init_params(entries, ring, p);
    }

    tries++;
    unsigned sq = power_of_2(entries);
    unsigned cq = p->flags & IORING_SETUP_CQSIZE? power_of_2(p->cq_entries) : sq*2;
    BOOL memory_back = memory_back_in_try && tries >= memory_back_in_try;
    if(!memory_back) {
        if(sq * sizeof(struct io_uring_sqe) > largest_sq_block) {
            return -ENOMEM;
        }
        if(cq * sizeof(struct io_uring_cqe) + sq * sizeof(uint32_t) > largest_cq_block) {
            return -ENOMEM;
        }
    }

    int err = __real_io_uring_queue_init_params(entries, ring, p);
    if(err >= 0) {
        sq_given = p->sq_entries;
        cq_given = p->cq_entries;
    }
    return err;
}

int __wrap_nanosleep(const struct timespec *req, struct timespec *rem)
{
    (void)req;
    (void)rem;
    naps++;
    return 0;
}

/***************************************************************************
 *  capture_log_write() ignores the two WARNINGs of this test, because in
 *  the other tests they speak of the machine: this handler counts them. The
 *  test has that handler too, with no log expected: if it took one of them,
 *  a test would fail on a machine that is short of locked memory.
 ***************************************************************************/
PRIVATE int count_log_write(void *v, int priority, const char *bf, size_t len)
{
    json_t *msg = json_loads(bf, 0, NULL);
    const char *text = json_string_value(json_object_get(msg, "msg"));
    if(!text) {
        text = "";
    }
    if(priority <= LOG_ERR) {
        errors++;
    } else if(priority == LOG_WARNING) {
        if(strstr(text, "pinned-memory pressure, retrying")) {
            warnings_retry++;
        } else if(strstr(text, "the yuno starts with a smaller one")) {
            warnings_smaller++;
            said_entries_got = (int)json_integer_value(json_object_get(msg, "entries_got"));
        } else {
            warnings_other++;
        }
    }
    JSON_DECREF(msg)
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int loop_timeout_callback(yev_event_h yev_event)
{
    return yev_event? 0 : -1;  // break the loop
}

PRIVATE int timer_callback(yev_event_h yev_event)
{
    if(!yev_event) {
        return -1;  // break the loop
    }
    timers_fired++;
    return -1;  // break the loop
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void set_machine(size_t sq_block, size_t cq_block, int back_in_try)
{
    largest_sq_block = sq_block;
    largest_cq_block = cq_block;
    memory_back_in_try = back_in_try;
    tries = 0;
    naps = 0;
    sq_given = 0;
    cq_given = 0;
    warnings_retry = 0;
    warnings_smaller = 0;
    warnings_other = 0;
    errors = 0;
    said_entries_got = 0;
    timers_fired = 0;
}

PRIVATE void check(const char *step, const char *what, int got, int expected)
{
    if(got != expected) {
        printf("%sERROR%s <-- %s: %s %d, expected %d\n",
            On_Red BWhite, Color_Off, step, what, got, expected
        );
        result += -1;
    }
}

/***************************************************************************
 *  Create a loop in the machine set, run a timer in it, destroy it
 ***************************************************************************/
PRIVATE void run_step(
    const char *step,
    unsigned entries,
    unsigned sq_expected,
    unsigned cq_expected,
    int retries_expected,
    int entries_got_expected    // 0: the ring asked
)
{
    yev_loop_h yev_loop = NULL;
    int ret = yev_loop_create(0, entries, 10, loop_timeout_callback, &yev_loop);
    check(step, "yev_loop_create()", ret, 0);
    if(!yev_loop) {
        printf("%sERROR%s <-- %s: no loop\n", On_Red BWhite, Color_Off, step);
        result += -1;
        return;
    }
    check(step, "entries of the submission queue", (int)sq_given, (int)sq_expected);
    check(step, "entries of the completion queue", (int)cq_given, (int)cq_expected);
    check(step, "WARNINGs of a retry", warnings_retry, retries_expected);
    check(step, "waits", naps, retries_expected);
    check(step, "WARNINGs of a smaller ring", warnings_smaller, entries_got_expected? 1:0);
    check(step, "entries_got of the WARNING", said_entries_got, entries_got_expected);
    check(step, "yev_get_loop_entries()", (int)yev_get_loop_entries(yev_loop),
        entries_got_expected? entries_got_expected : (int)entries
    );

    yev_event_h timer = yev_create_timer_event(yev_loop, timer_callback, NULL);
    yev_start_timer_event(timer, 10, FALSE);
    yev_loop_run(yev_loop, 5);
    check(step, "timers fired", timers_fired, 1);
    yev_destroy_event(timer);
    yev_loop_destroy(yev_loop);

    check(step, "other WARNINGs", warnings_other, 0);
    check(step, "ERRORs", errors, 0);
}

/***************************************************************************
 *              Test
 ***************************************************************************/
PRIVATE int do_test(void)
{
    set_machine(NO_LIMIT, NO_LIMIT, 0);
    run_step("1. memory for all", 2400, 4096, 8192, 0, 0);

    set_machine(128*KB, 128*KB, 0);
    run_step("2. blocks of 128 KB", 2400, 2048, 4096, 5, 1200);

    set_machine(32*KB, 32*KB, 0);
    run_step("3. blocks of 32 KB", 2400, 512, 1024, 5, 300);

    set_machine(32*KB, NO_LIMIT, 0);
    run_step("4. only the submission queue finds no block", 2400, 512, 8192, 5, 300);

    set_machine(32*KB, 32*KB, 3);
    run_step("5. the memory comes back in the third try", 2400, 4096, 8192, 2, 0);

    set_machine(16*KB, 16*KB, 0);
    run_step("6. blocks of 16 KB", 2400, 256, 512, 5, 256);

    set_machine(16*KB, 16*KB, 0);
    run_step("6. blocks of 16 KB, 400 entries asked", 400, 256, 512, 5, 256);

    /*------------------------------------------*
     *  7. Nothing smaller to try: it aborts
     *------------------------------------------*/
    set_machine(1*KB, 1*KB, 0);
    fflush(stdout);
    pid_t pid = fork();
    if(pid == 0) {
        struct rlimit no_core = {0, 0};
        setrlimit(RLIMIT_CORE, &no_core);
        yev_loop_h yev_loop = NULL;
        yev_loop_create(0, 256, 10, loop_timeout_callback, &yev_loop);
        _exit(0);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    check("7. nothing smaller", "signal of the end",
        WIFSIGNALED(status)? WTERMSIG(status):0, SIGABRT
    );

    return result;
}

/***************************************************************************
 *              Main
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
        NULL    // global_authentication_parser
    );

    signal(SIGPIPE, SIG_IGN);

    gobj_log_add_handler("stdout", "stdout", LOG_OPT_ALL, 0);
    gobj_log_register_handler("count", 0, count_log_write, 0);
    gobj_log_add_handler("count", "count", LOG_OPT_UP_WARNING, 0);
    gobj_log_register_handler("testing", 0, capture_log_write, 0);
    gobj_log_add_handler("test_capture", "testing", LOG_OPT_UP_WARNING, 0);
    set_expected_results(APP, json_array(), NULL, NULL, TRUE);

    result += do_test();
    if(test_json(NULL) < 0) {
        printf("%sERROR%s <-- %s\n", On_Red BWhite, Color_Off,
            "the harness of the tests takes a WARNING that speaks of the machine"
        );
        result += -1;
    }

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
