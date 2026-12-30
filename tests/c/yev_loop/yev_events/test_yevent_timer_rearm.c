/****************************************************************************
 *          test_yevent_timer_rearm.c
 *
 *          A timer started again while it runs, when its first time is over
 *          and nobody has read the expiry yet.
 *
 *          The process is busy when the first time ends (here it sleeps, as
 *          an action that takes long): the kernel reads the timerfd and
 *          leaves the completion in the ring. Then the timer is started
 *          again with another time. Up to 7.44.5 the old completion was
 *          given as the expiry of the new time: a timer of 400 ms fired at
 *          once, and a one-shot timer did not fire again at its time.
 *
 *          Each case: start(first), busy, start(second), busy again (or
 *          not), and the times of the callbacks, in ms since the second
 *          start, against what is expected:
 *            1. one-shot: once, at its new time
 *            2. periodic: at its new period, from the second start
 *            3. one-shot, the new time over too before the loop runs: once
 *            4. periodic, the new period over too: one tick for it, and
 *               the next one at its time, not two at once
 *            5. started again before its first time is over: as always
 *            6. started again and stopped: no expiry, and it can start
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <signal.h>
#include <time.h>
#include <gobj.h>
#include <testing.h>
#include <ansi_escape_codes.h>
#include <yev_loop.h>
#include <helpers.h>

#define APP "test_yevent_timer_rearm"

/***************************************************************
 *              Constants
 ***************************************************************/
#define MAX_TIMES   8
#define TOLERANCE   150     // ms that a callback can be late

/***************************************************************
 *              Structures
 ***************************************************************/
typedef struct {
    const char *name;
    int first_ms;
    int busy_ms;            // busy between the two starts
    int second_ms;
    BOOL periodic;
    int busy_again_ms;      // busy after the second start, before the loop runs
    BOOL stop_and_start;    // stopped just after the second start, and started again
    int watch_ms;           // the loop runs this time
    int expected[MAX_TIMES];// ms since the second start, 0 ends the list
} timer_case_t;

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE const timer_case_t cases[] = {
{"one-shot, its first time over",       50,  80, 400, FALSE,   0, FALSE,  900, {400}},
{"periodic, its first period over",     50,  80, 300, TRUE,    0, FALSE,  750, {300, 600}},
{"one-shot, the two times over",        50,  80,  50, FALSE,  80, FALSE,  500, {80}},
{"periodic, the two periods over",      50,  80, 300, TRUE,  350, FALSE,  400, {350, 600}},
{"one-shot, its first time not over",  300,  20, 400, FALSE,   0, FALSE,  900, {400}},
{"one-shot, stopped and started",       50,  80, 400, FALSE,   0, TRUE,   700, {}},
{0}
};

PRIVATE yev_loop_h yev_loop;
PRIVATE uint64_t t_second_start;
PRIVATE int times[MAX_TIMES];
PRIVATE int times_size;
PRIVATE int stopped_size;
PRIVATE int result = 0;

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void busy(int ms)
{
    struct timespec ts = {
        .tv_sec = ms/1000,
        .tv_nsec = (long)(ms%1000)*1000000L
    };
    while(nanosleep(&ts, &ts) < 0) {
        // a signal: go on with the rest
    }
}

/***************************************************************************
 *  The timer of the case: note when it fires
 ***************************************************************************/
PRIVATE int yev_callback_timer(yev_event_h yev_event)
{
    if(yev_get_result(yev_event) < 0) {
        stopped_size++;
        return 0;
    }
    if(times_size < MAX_TIMES) {
        times[times_size++] = (int)(start_msectimer(0) - t_second_start);
    }
    return 0;
}

/***************************************************************************
 *  The time of the case is over
 ***************************************************************************/
PRIVATE int yev_callback_end(yev_event_h yev_event)
{
    return -1;  // break the loop
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void check_case(const timer_case_t *c)
{
    int expected_size = 0;
    while(expected_size < MAX_TIMES && c->expected[expected_size]) {
        expected_size++;
    }
    BOOL ok = times_size == expected_size;
    for(int i = 0; ok && i < expected_size; i++) {
        // 1 ms less: the two ends of the measure are truncated to ms
        if(times[i] < c->expected[i] - 1 || times[i] > c->expected[i] + TOLERANCE) {
            ok = FALSE;
        }
    }
    printf("%s %s: fired %d of %d times, at (ms):",
        ok? "ok  " : "FAIL", c->name, times_size, expected_size
    );
    for(int i = 0; i < times_size; i++) {
        printf(" %d", times[i]);
    }
    printf("\n");
    if(!ok) {
        result += -1;
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void run_case(const timer_case_t *c)
{
    times_size = 0;
    stopped_size = 0;

    yev_loop_create(0, 2024, 10, NULL, &yev_loop);
    yev_event_h yev_timer = yev_create_timer_event(yev_loop, yev_callback_timer, NULL);
    yev_event_h yev_end = yev_create_timer_event(yev_loop, yev_callback_end, NULL);

    yev_start_timer_event(yev_timer, c->first_ms, c->periodic);
    busy(c->busy_ms);
    t_second_start = start_msectimer(0);
    yev_start_timer_event(yev_timer, c->second_ms, c->periodic);
    if(c->stop_and_start) {
        yev_stop_event(yev_timer);
    }
    if(c->busy_again_ms) {
        busy(c->busy_again_ms);
    }
    yev_start_timer_event(yev_end, c->watch_ms, FALSE);
    yev_loop_run(yev_loop, -1);
    check_case(c);

    if(c->stop_and_start) {
        if(stopped_size != 1) {
            printf("FAIL %s: %d callbacks of its stop, not 1\n", c->name, stopped_size);
            result += -1;
        }
        t_second_start = start_msectimer(0);
        yev_start_timer_event(yev_timer, 100, FALSE);
        yev_start_timer_event(yev_end, 400, FALSE);
        yev_loop_run(yev_loop, -1);
        timer_case_t again = {.name = "one-shot, started after its stop", .expected = {100}};
        check_case(&again);
    }

    yev_stop_event(yev_timer);
    yev_stop_event(yev_end);
    yev_loop_run_once(yev_loop);
    yev_destroy_event(yev_timer);
    yev_destroy_event(yev_end);
    yev_loop_destroy(yev_loop);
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
        NULL    // global_authentication_parser
    );

    signal(SIGPIPE, SIG_IGN);

    /*--------------------------------*
     *      Log handlers
     *--------------------------------*/
    gobj_log_add_handler("stdout", "stdout", LOG_OPT_ALL, 0);
    gobj_log_register_handler(
        "testing",          // handler_name
        0,                  // close_fn
        capture_log_write,  // write_fn
        0                   // fwrite_fn
    );
    gobj_log_add_handler("test_capture", "testing", LOG_OPT_UP_WARNING, 0);

    /*--------------------------------*
     *      Test
     *--------------------------------*/
    set_expected_results( // Check that no logs happen
        APP,        // test name
        json_array(), // error_list
        NULL,       // expected
        NULL,       // ignore_keys
        TRUE        // verbose
    );

    for(int i = 0; cases[i].name; i++) {
        run_case(&cases[i]);
    }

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
