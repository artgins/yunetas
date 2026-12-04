/****************************************************************************
 *          test_exit_code.c
 *
 *          The verdict of a test process does not hang on the sum its main
 *          keeps (testing.c: test_exit_code(), test_failures(),
 *          discard_expected_results()):
 *
 *              1. nothing failed, result 0: test_exit_code() answers 0
 *              2. a result below 0 answers -1
 *              3. a result above 0 answers -1: no check adds a positive
 *                 number, so something wrote on it
 *              4. discard_expected_results() frees the logs captured in a
 *                 setup with no verdict: nothing is counted
 *              5. a failed test_json() whose -1 met a +1 in `result`
 *                 (the sum is 0) answers -1. Up to 7.33.0 the mains ended
 *                 with `return result<0? -1 : 0` and such a test exited 0:
 *                 c_logcenter's out-of-bounds write added the +1 to the
 *                 `result` of test_logcenter_bad_priority.
 *              6. a failed test_json() whose answer is not added to
 *                 anything answers -1
 *              7. a failed test_list() is counted too
 *              8. a failed test_json_file() is counted too
 *
 *          The count never goes down and a failed verdict prints its
 *          "TEST FAILED", so each failing case runs in a child of its own:
 *          its verdict is the child's exit status, and its stdout comes
 *          through a pipe, where the line of the verdict is looked for
 *          (cases 3 and 5 to 8 say why; a result below 0 says nothing,
 *          the check that failed already did).
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <sys/wait.h>

#include <gobj.h>
#include <helpers.h>
#include <testing.h>

#define APP "test_exit_code"

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE int global_result = 0;
PRIVATE int child_result = 0;       // the `result` of the main, cases 1 to 3

#define SAID_POSITIVE   "no check adds a positive number"
#define SAID_COUNTED    "failed check(s) of testing.c, and result 0"

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void check_int(const char *what, int found, int expected)
{
    if(found != expected) {
        printf("FAIL %s: found %d, expected %d\n", what, found, expected);
        global_result += -1;
    } else {
        printf("ok   %s\n", what);
    }
}

/***************************************************************************
 *  An unexpected log is captured: the next test_json(NULL) fails
 ***************************************************************************/
PRIVATE void log_something_unexpected(const char *name)
{
    set_expected_results(name, NULL, NULL, NULL, 0);
    gobj_log_error(0, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INTERNAL,
        "msg",          "%s", "a log that no list expects",
        NULL
    );
}

/***************************************************************************
 *  Cases 2 and 3: the result of the main alone
 ***************************************************************************/
PRIVATE int child_result_alone(void)
{
    return test_exit_code(child_result);
}

/***************************************************************************
 *  Case 5: the sum of the main is 0, with a failed check in it
 ***************************************************************************/
PRIVATE int child_sum_cancelled(void)
{
    int result = 0;

    result += 1;    // what the out-of-bounds write of the code under test did
    log_something_unexpected("sum cancelled");
    result += test_json(NULL);

    if(result != 0) {
        return 0;   // not the case under test: the parent expects a failure
    }
    return test_exit_code(result);
}

/***************************************************************************
 *  Case 6: the answer of the failed check is added to nothing
 ***************************************************************************/
PRIVATE int child_answer_dropped(void)
{
    int result = 0;

    log_something_unexpected("answer dropped");
    int logs = test_json(NULL);
    (void)logs;

    return test_exit_code(result);
}

/***************************************************************************
 *  Case 7: test_list() with lists of two sizes
 ***************************************************************************/
PRIVATE int child_list_failed(void)
{
    json_t *found = json_pack("[{s:i}]", "a", 1);
    json_t *expected = json_pack("[{s:i}, {s:i}]", "a", 1, "a", 2);
    test_list(found, expected, "%s", "lists of two sizes");
    JSON_DECREF(found)
    JSON_DECREF(expected)

    return test_exit_code(0);
}

/***************************************************************************
 *  Case 8: test_json_file() of a file that is not the expected json
 ***************************************************************************/
PRIVATE int child_file_failed(void)
{
    set_expected_results("file", NULL, json_pack("{s:i}", "a", 1), NULL, 0);
    test_json_file("/nonexistent/" APP ".json");

    return test_exit_code(0);
}

/***************************************************************************
 *  Run a case in a child: return what test_exit_code() answered there
 *  (0 or -1), or -2 if the child did not end by itself or its verdict did
 *  not say `said` (NULL: it must say no "TEST FAILED" at all)
 ***************************************************************************/
PRIVATE int verdict_in_child(int (*fn)(void), const char *said)
{
    int fds[2];
    if(pipe(fds) < 0) {
        printf("FAIL pipe(): %s\n", strerror(errno));
        return -2;
    }

    fflush(stdout);
    pid_t pid = fork();
    if(pid < 0) {
        printf("FAIL fork(): %s\n", strerror(errno));
        close(fds[0]);
        close(fds[1]);
        return -2;
    }
    if(pid == 0) {
        /*
         *  The child fails on purpose, and says so: its "TEST FAILED" must
         *  not be read as one of this test
         */
        close(fds[0]);
        if(dup2(fds[1], STDOUT_FILENO) < 0) {
            _exit(3);
        }
        close(fds[1]);
        _exit(fn() < 0? 1 : 0);
    }
    close(fds[1]);

    char output[16*1024];
    size_t len = 0;
    while(1) {
        char chunk[1024];
        ssize_t n = read(fds[0], chunk, sizeof(chunk));
        if(n < 0 && errno == EINTR) {
            continue;
        }
        if(n <= 0) {
            break;
        }
        size_t room = sizeof(output) - 1 - len;
        size_t take = (size_t)n < room? (size_t)n : room;
        memcpy(output + len, chunk, take);
        len += take;
    }
    output[len] = 0;
    close(fds[0]);

    int status = 0;
    if(waitpid(pid, &status, 0) != pid || !WIFEXITED(status)) {
        printf("FAIL the child did not end by itself, status 0x%x\n", status);
        return -2;
    }
    if(WEXITSTATUS(status) != 0 && WEXITSTATUS(status) != 1) {
        printf("FAIL the child ended with %d\n", WEXITSTATUS(status));
        return -2;
    }
    if(said && !strstr(output, said)) {
        printf("FAIL the verdict of the child does not say \"%s\"\n", said);
        return -2;
    }
    if(!said && strstr(output, "TEST FAILED")) {
        printf("FAIL the verdict of the child says a \"TEST FAILED\" nobody expects\n");
        return -2;
    }
    return WEXITSTATUS(status) == 0? 0 : -1;
}

/***************************************************************************
 *              Main
 ***************************************************************************/
int main(int argc, char *argv[])
{
    setvbuf(stdout, NULL, _IOLBF, 0);   // what was checked is printed, also before a crash

    sys_malloc_fn_t malloc_func;
    sys_free_fn_t free_func;

    gbmem_get_json_allocators(&malloc_func, &free_func);
    json_set_alloc_funcs(malloc_func, free_func);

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

    gobj_log_register_handler(
        "testing",          // handler_name
        0,                  // close_fn
        capture_log_write,  // write_fn
        0                   // fwrite_fn
    );
    gobj_log_add_handler("test_capture", "testing", LOG_OPT_UP_INFO, 0);

    /*
     *  1, 2, 3: the result alone
     */
    check_int("1. nothing failed, result 0", test_exit_code(0), 0);
    child_result = -1;
    check_int("2. result -1", verdict_in_child(child_result_alone, NULL), -1);
    child_result = -3;
    check_int("2. result -3", verdict_in_child(child_result_alone, NULL), -1);
    child_result = 1;
    check_int("3. result 1", verdict_in_child(child_result_alone, SAID_POSITIVE), -1);
    child_result = 256;
    check_int("3. result 256", verdict_in_child(child_result_alone, SAID_POSITIVE), -1);
    child_result = 0;
    check_int("1. and in a child, result 0", verdict_in_child(child_result_alone, NULL), 0);

    /*
     *  4: the logs of a setup, thrown away
     */
    log_something_unexpected("setup");
    discard_expected_results();
    check_int("4. a discard counts nothing", test_failures(), 0);
    check_int("4. and the verdict is 0", test_exit_code(0), 0);
    check_int("4. the discarded logs are gone", test_json(NULL), 0);

    /*
     *  5 to 8: a failed check, whatever the sum says
     */
    check_int("5. a failed test_json() and a sum of 0",
        verdict_in_child(child_sum_cancelled, SAID_COUNTED), -1
    );
    check_int("6. a failed test_json() added to nothing",
        verdict_in_child(child_answer_dropped, SAID_COUNTED), -1
    );
    check_int("7. a failed test_list()",
        verdict_in_child(child_list_failed, SAID_COUNTED), -1
    );
    check_int("8. a failed test_json_file()",
        verdict_in_child(child_file_failed, SAID_COUNTED), -1
    );

    check_int("the failures of the children are not this process's", test_failures(), 0);

    gobj_end();

    if(get_cur_system_memory() != 0) {
        printf("FAIL system memory not free: %lu\n", (unsigned long)get_cur_system_memory());
        print_track_mem();
        global_result += -1;
    }

    printf("\n%s: %s\n", APP, global_result == 0 ? "PASS" : "FAIL");
    return test_exit_code(global_result);
}
