/****************************************************************************
 *          testing.c
 *
 *          Auxiliary functions to do testing
 *
 *          Copyright (c) 2019, Niyamaka.
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <inttypes.h>
#include <string.h>
#include <errno.h>
#include <sys/resource.h>

#include "kwid.h"
#include "testing.h"

/***************************************************************************
 *      Constants
 ***************************************************************************/

/***************************************************************************
 *      Structures
 ***************************************************************************/

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE BOOL check_log_result(int current_result);

/***************************************************************************
 *      Data
 ***************************************************************************/
PRIVATE const char *test_name = "";
PRIVATE json_t *expected_log_messages = 0;
PRIVATE json_t *unexpected_log_messages = 0;
/*
 *  Whitelist mode (set_expected_results_unordered): the expected list is
 *  not consumed, so what says an entry has been honoured is this parallel
 *  array of flags, one per entry, in the same order.
 */
PRIVATE BOOL expected_unordered = FALSE;
PRIVATE json_t *seen_log_messages = 0;
PRIVATE json_t *expected = 0;
PRIVATE int verbose = FALSE;
PRIVATE const char **ignore_keys = NULL;
/*
 *  Failed test_json(), test_json_file() and test_list() of the process.
 *  Only ever incremented, and read by test_exit_code(): the verdict of a
 *  test must not hang on the sum its main keeps.
 */
PRIVATE int test_failures_count = 0;

PUBLIC time_measure_t yev_time_measure;

#ifdef CONFIG_DEBUG_PRINT_YEV_LOOP_TIMES
PUBLIC int measuring_times = 0;
PUBLIC int measuring_cur_type = 0;
#endif

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int capture_log_write(void* v, int priority, const char* bf, size_t len)
{
    json_t *msg = string2json(bf, FALSE);

    /*
     *  The priority is not in the logged json: it is added here, so that an
     *  expected entry can ask for it ("__priority__": "WARNING"). An entry
     *  that does not name it matches any priority, as before (and
     *  nothing kept a WARNING from turning into an ERROR again).
     */
    if(json_is_object(msg)) {
        json_object_set_new(msg, "__priority__", json_string(gobj_get_log_priority_name(priority)));
    }

    /*
     *  A retry of the io_uring ring on pinned-memory pressure speaks of
     *  the MACHINE (other processes holding locked pages at that moment),
     *  not of the code under test: the loop retries and goes on, with a
     *  smaller ring at the end. They are still printed by the other log
     *  handlers.
     */
    if(strcmp(kw_get_str(0, msg, "msg", "", 0),
            "io_uring_queue_init_params() pinned-memory pressure, retrying")==0 ||
        strcmp(kw_get_str(0, msg, "msg", "", 0),
            "No memory for the io_uring ring asked: the yuno starts with a smaller one")==0
    ) {
        JSON_DECREF(msg)
        return 0;
    }

    /*
     *  So does the hard limit of open files the test was started with: a
     *  yuno that finds it above fs.nr_open lowers it and says so (c_yuno.c,
     *  set_limit_open_files()). It is the limit of the shell that runs the
     *  suite (the console of an agent started with LimitNOFILE=infinity),
     *  and every test with a yuno would fail there on a log it did not
     *  expect.
     */
    if(strcmp(kw_get_str(0, msg, "msg", "", 0),
            "Hard limit of open files above fs.nr_open: lowered to it")==0) {
        JSON_DECREF(msg)
        return 0;
    }

    if(expected_log_messages && expected_unordered) {
        /*
         *  A WHITELIST: any entry, not only the head, and the entry stays
         *  so the same message may arrive again. What is recorded is that
         *  it has been seen at all.
         */
        int idx; json_t *expected_msg;
        json_array_foreach(expected_log_messages, idx, expected_msg) {
            /*  kw_match_simple() OWNS its filter, so the incref is the
             *  ownership it takes -- on every iteration, match or not.
             *  No decref afterwards: the entry stays in the list, and
             *  the ordered branch below only decrefs because its
             *  KW_EXTRACT handed it a reference of its own.  */
            JSON_INCREF(expected_msg)
            if(kw_match_simple(msg, expected_msg)) {
                json_array_set_new(seen_log_messages, idx, json_true());
                JSON_DECREF(msg)
                return 0;
            }
        }
    } else if(expected_log_messages) {
        json_t *expected_msg = kw_get_list_value(0, expected_log_messages, 0, 0);
        if(expected_msg) {
            JSON_INCREF(expected_msg)
            if(kw_match_simple(msg, expected_msg)) {
                kw_get_list_value(0, expected_log_messages, 0, KW_EXTRACT);
                JSON_DECREF(expected_msg)
                JSON_DECREF(msg)
                // return -1; // It's only mine
                return 0;
            }
        }
    }
    json_array_append_new(unexpected_log_messages, msg);
    // return -1; // It's only mine
    return 0;
}

/***************************************************************************
 *  Return TRUE if all is ok.
 ***************************************************************************/
PRIVATE BOOL check_log_result(int current_result)
{
    if(json_array_size(unexpected_log_messages)>0) {
        if(verbose) {
            printf("<-- %sERROR%s %s\n", On_Red BWhite,Color_Off, test_name);
            int idx; json_t *value;
            printf("      Unexpected error:\n");
            json_array_foreach(unexpected_log_messages, idx, value) {
                printf("          \"%s\"\n", kw_get_str(0, value, "msg", "?", 0));
            }
            printf("\n");
        }
        return FALSE;
    }

    if(expected_unordered) {
        /*
         *  The list is a whitelist and was never consumed, so what is
         *  missing is an entry nothing ever matched: the flow the list
         *  describes did not happen, however free its order was.
         */
        int idx; json_t *value;
        BOOL all_seen = TRUE;
        json_array_foreach(expected_log_messages, idx, value) {
            if(!json_is_true(json_array_get(seen_log_messages, idx))) {
                all_seen = FALSE;
                break;
            }
        }
        if(!all_seen) {
            if(verbose) {
                printf("<-- %sERROR%s %s\n", On_Red BWhite, Color_Off, test_name);
                printf("      Expected error never seen:\n");
                json_array_foreach(expected_log_messages, idx, value) {
                    if(!json_is_true(json_array_get(seen_log_messages, idx))) {
                        printf("          \"%s\"\n", kw_get_str(0, value, "msg", "?", 0));
                    }
                }
                printf("\n");
            }
            return FALSE;
        }

    } else if(json_array_size(expected_log_messages)>0) {
        if(verbose) {
            printf("<-- %sERROR%s %s\n", On_Red BWhite, Color_Off, test_name);
            int idx; json_t *value;
            printf("      Expected error not consumed:\n");
            json_array_foreach(expected_log_messages, idx, value) {
                printf("          \"%s\"\n", kw_get_str(0, value, "msg", "?", 0));
            }
            printf("\n");
        }
        return FALSE;
    }

    if(verbose) {
        if(current_result < 0) {
            printf("<-- %sERROR---%s   \"%s\"\n\n", On_Red BWhite, Color_Off, test_name);
        } else {
            printf("<-- %sOK%s   \"%s\"\n\n", On_Green BWhite, Color_Off, test_name);
        }
    }
    return TRUE;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void set_expected_results_(
    const char *name_,
    json_t *errors_list,
    json_t *expected_, // owned
    const char **ignore_keys_,
    int verbose_,
    BOOL unordered
)
{
    test_name = name_;
    verbose = verbose_;
    if(verbose) {
        printf("--> Test \"%s\"\n", test_name?test_name:"");
    }
    JSON_DECREF(expected_log_messages)
    JSON_DECREF(unexpected_log_messages)
    JSON_DECREF(seen_log_messages)
    JSON_DECREF(expected)

    expected_log_messages = errors_list?errors_list:json_array();
    unexpected_log_messages = json_array();
    expected = expected_;
    ignore_keys = ignore_keys_;
    expected_unordered = unordered;

    /*
     *  One flag per entry, built here and not on demand: in whitelist mode
     *  the entries are never removed, so the flags are what says an entry
     *  has been honoured, and json_array_set_new() needs the slot to exist.
     */
    seen_log_messages = json_array();
    if(unordered) {
        size_t i;
        for(i = 0; i < json_array_size(expected_log_messages); i++) {
            json_array_append_new(seen_log_messages, json_false());
        }
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC void set_expected_results(
    const char *name_,
    json_t *errors_list,
    json_t *expected_, // owned
    const char **ignore_keys_,
    int verbose_
)
{
    set_expected_results_(
        name_, errors_list, expected_, ignore_keys_, verbose_, FALSE
    );
}

/***************************************************************************
 *  The errors_list as a WHITELIST: see testing.h for what it gives up.
 ***************************************************************************/
PUBLIC void set_expected_results_unordered(
    const char *name_,
    json_t *errors_list,
    json_t *expected_, // owned
    const char **ignore_keys_,
    int verbose_
)
{
    set_expected_results_(
        name_, errors_list, expected_, ignore_keys_, verbose_, TRUE
    );
}

/***************************************************************************
 *  Return 0 if ok, -1 if error
 ***************************************************************************/
PUBLIC int test_json_file(const char *file)
{
    int result = 0;
    json_t *jn_found = load_json_from_file(0, file, "", 0);

    if(!kwid_compare_records(0, jn_found, expected, ignore_keys, FALSE, FALSE, verbose)) {
        result = -1;
        if(verbose > 1) {
            gobj_trace_json(0, expected, "Record expected");
            gobj_trace_json(0, jn_found, "Record found");
            printf("  <-- %sERROR%s in test: \"%s\"\n", On_Red BWhite, Color_Off, test_name);
        }
    } else {
        if(!check_log_result(result)) {
            result = -1;
        }
    }

    JSON_DECREF(jn_found)

    JSON_DECREF(expected_log_messages)
    JSON_DECREF(unexpected_log_messages)
    JSON_DECREF(seen_log_messages)
    JSON_DECREF(expected)

    if(result < 0) {
        test_failures_count++;
    }
    return result;
}

/***************************************************************************
 *  Return 0 if ok, -1 if error
 ***************************************************************************/
PUBLIC int test_json(
    json_t *jn_found   // owned
)
{
    int result = 0;

    /*
     *  If jn_found && expected are NULL we want to check only the logs
     */
    if(jn_found && expected) {
        if(!kwid_compare_records(0, jn_found, expected, ignore_keys, FALSE, FALSE, verbose)) {
            result = -1;
            if(verbose > 1) {
                gobj_trace_json(0, expected, "Record expected");
                gobj_trace_json(0, jn_found, "Record found");
            }
            printf("  <-- %sERROR%s in test: \"%s\"\n", On_Red BWhite, Color_Off, test_name);
        } else {
            if(!check_log_result(result)) {
                result = -1;
            }
        }
    } else {
        if(!check_log_result(result)) {
            result = -1;
        }
    }

    JSON_DECREF(jn_found)

    JSON_DECREF(expected_log_messages)
    JSON_DECREF(unexpected_log_messages)
    JSON_DECREF(seen_log_messages)
    JSON_DECREF(expected)

    if(result < 0) {
        test_failures_count++;
    }
    return result;
}

/***************************************************************************
 *  Free the captured logs and the expected JSONs, with no verdict
 ***************************************************************************/
PUBLIC void discard_expected_results(void)
{
    JSON_DECREF(expected_log_messages)
    JSON_DECREF(unexpected_log_messages)
    JSON_DECREF(seen_log_messages)
    JSON_DECREF(expected)
}

/***************************************************************************
 *  The verdict of the process: 0 if ok, -1 if error
 ***************************************************************************/
PUBLIC int test_exit_code(int result)
{
    int exit_code = 0;

    if(result > 0) {
        printf("<-- %sTEST FAILED%s: result %d, and no check adds a positive number\n",
            On_Red BWhite, Color_Off, result
        );
        exit_code = -1;
    } else if(result < 0) {
        exit_code = -1;
    }

    if(test_failures_count != 0) {
        if(result == 0) {
            printf("<-- %sTEST FAILED%s: %d failed check(s) of testing.c, and result 0\n",
                On_Red BWhite, Color_Off, test_failures_count
            );
        }
        exit_code = -1;
    }

    fflush(stdout);     // a forked child ends with _exit(), that flushes nothing

    return exit_code;
}

/***************************************************************************
 *  Failed test_json(), test_json_file() and test_list() of the process
 ***************************************************************************/
PUBLIC int test_failures(void)
{
    return test_failures_count;
}

/***************************************************************************
 *  Return 0 if ok, -1 if error
 ***************************************************************************/
PUBLIC int test_directory_permission(const char *path, mode_t permission)
{
    mode_t mode = file_permission(path);

    if(mode != permission) {
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  Return 0 if ok, -1 if error
 ***************************************************************************/
PUBLIC int test_file_permission_and_size(const char *path, mode_t permission, off_t size)
{
    mode_t mode = file_permission(path);

    if(mode != permission) {
        return -1;
    }

    off_t sz = file_size(path);
    if(sz != size) {
        return -1;
    }

    return 0;
}

/***************************************************************************
 *  Raise the soft limit of open files to the hard one. A hard limit above
 *  fs.nr_open comes down to it first: Linux refuses every setrlimit() of
 *  a process with such a limit (cap_open_files_limit_to_nr_open()).
 ***************************************************************************/
PUBLIC int raise_open_files_limit(void)
{
    struct rlimit rl;
    if(cap_open_files_limit_to_nr_open(0, NULL, NULL) < 0) {
        printf("%sERROR%s --> the hard limit of open files could not be checked against fs.nr_open\n",
            On_Red BWhite, Color_Off);
        return -1;
    }
    if(getrlimit(RLIMIT_NOFILE, &rl) != 0) {
        printf("%sERROR%s --> getrlimit(RLIMIT_NOFILE) FAILED: %s\n",
            On_Red BWhite, Color_Off, strerror(errno));
        return -1;
    }
    if(rl.rlim_cur == rl.rlim_max) {
        return 0;
    }
    rl.rlim_cur = rl.rlim_max;
    if(setrlimit(RLIMIT_NOFILE, &rl) != 0) {
        printf("%sERROR%s --> setrlimit(RLIMIT_NOFILE, %llu) FAILED: %s\n",
            On_Red BWhite, Color_Off, (unsigned long long)rl.rlim_max, strerror(errno));
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  list and match must be two json arrays of objects
 *  sizes of both must match
 *  keys in 'matches' must match with keys in 'list'
 ***************************************************************************/
PUBLIC int test_list(json_t *list_found, json_t *list_expected, const char *msg, ...)
{
    char message[256];
    int ret = 0;

    va_list ap;
    va_start(ap, msg);
    vsnprintf(message, sizeof(message), msg, ap);
    va_end(ap);

    if(json_array_size(list_found) != json_array_size(list_expected)) {
        printf("  <-- %sERROR%s in test: \"%s\", sizes don't match (found %d, expected %d)\n", On_Red BWhite, Color_Off,
               message,
               (int)json_array_size(list_found),
               (int)json_array_size(list_expected)
        );
        //print_json("found", list_found);
        //print_json("expected", list_expected);
        ret += -1;
    }

    int idx;
    json_t *record;
    json_array_foreach(list_found, idx, record) {
        json_t *object_expected = json_array_get(list_expected, idx);
        if(!object_expected) {
            // Error already logged with sizes don't object_expected
            ret += -1;
            break;
        }

        const char *key;
        json_t *expected_value;
        json_object_foreach(object_expected, key, expected_value) {
            json_t *found_value = json_object_get(record, key);
            if(!json_is_identical(expected_value, found_value)) {
                char *expected_ = json2uglystr(expected_value);
                char *found_ = json2uglystr(found_value);
                // Error already logged with sizes don't object_expected
                printf("  <-- %sERROR%s in test: \"%s\", %s don't object_expected, idx %d, expected %s, found %s\n",
                    On_Red BWhite, Color_Off, message, key, idx, expected_, found_
                );
                ret += -1;
                GBMEM_FREE(expected_)
                GBMEM_FREE(found_)
                break;
            }
        }
    }

    if(ret < 0) {
        test_failures_count++;
    }
    return ret;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC void set_measure_times(int types) // Set the measure of times of types (-1 all)
{
#ifdef CONFIG_DEBUG_PRINT_YEV_LOOP_TIMES
    measuring_times = types;
#else
    gobj_log_error(0, LOG_OPT_TRACE_STACK,
         "function",     "%s", __FUNCTION__,
         "msgset",       "%s", MSGSET_PARAMETER,
         "msg",          "%s", "CONFIG_DEBUG_PRINT_YEV_LOOP_TIMES not set",
         NULL
    );
#endif
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int get_measure_times(void)
{
#ifdef CONFIG_DEBUG_PRINT_YEV_LOOP_TIMES
    return measuring_times;
#else
    gobj_log_error(0, LOG_OPT_TRACE_STACK,
         "function",     "%s", __FUNCTION__,
         "msgset",       "%s", MSGSET_PARAMETER,
         "msg",          "%s", "CONFIG_DEBUG_PRINT_YEV_LOOP_TIMES not set",
         NULL
    );
    return 0;
#endif
}
