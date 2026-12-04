/****************************************************************************
 *          testing.h
 *
 *          Auxiliary functions to do testing
 *
 *          Copyright (c) 2019, Niyamaka.
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#pragma once

#include <sys/stat.h>
#include <inttypes.h>
#include "gtypes.h"
#include "ansi_escape_codes.h"

#ifdef __cplusplus
extern "C"{
#endif

PUBLIC int capture_log_write(void* v, int priority, const char* bf, size_t len);

/*
 *  Firstly, use set_expected_results()
 *  Then use test_json_file() or test_json() that return 0 if ok, -1 if error
 */

PUBLIC void set_expected_results(
    const char *name,
    json_t *errors_list,
    json_t *expected,  // owned
    const char **ignore_keys,
    BOOL verbose
);

/*
 *  The same, with the errors_list read as a WHITELIST instead of a script.
 *
 *  set_expected_results() is strict FIFO: every captured log must match the
 *  HEAD of the list, so the list states the exact messages, in the exact
 *  order, the exact number of times. That is the right assertion for a test
 *  that drives one sequence, and it is what nearly every test here wants.
 *
 *  It is the WRONG assertion when two independent gobjs log the same thing
 *  and nothing orders them against each other. Then the list ends up
 *  encoding which of them won a race on the machine it was written on, and
 *  the test fails on a busier box naming a message that is perfectly
 *  correct. The count can move too, not only the order: a shutdown that
 *  begins inside one side's callback can swallow the other side's last log.
 *
 *  In this mode:
 *      - a captured log matches ANY entry of the list, not only the head;
 *      - a match does not consume the entry, so a message may appear any
 *        number of times;
 *      - every entry must still be matched AT LEAST ONCE, so the list keeps
 *        saying what has to happen;
 *      - anything matching no entry is unexpected and fails the test, which
 *        is the check these lists exist for.
 *
 *  So it drops "in this order, this many times" and keeps "these things
 *  happened, and nothing else did". Reach for it only when the order really
 *  is not ours to decide -- not to quiet a test whose sequence is simply
 *  wrong.
 */
PUBLIC void set_expected_results_unordered(
    const char *name,
    json_t *errors_list,
    json_t *expected,  // owned
    const char **ignore_keys,
    BOOL verbose
);

/*
 *  These functions free JSONs set by set_expected_results()
 */
PUBLIC int test_json_file( // Compare JSON of the file with JSON in expected
    const char *file
);
PUBLIC int test_json( // Compare JSON in jn_found with JSON in expected
    json_t *jn_found  // owned
);

/*
 *  The logs captured since set_expected_results() are NOT what is tested:
 *  free them and the expected JSONs, with no verdict. For the setup of a
 *  case, whose logs are only noise. Up to 7.33.0 this was written as a
 *  test_json(NULL) whose answer was thrown away; a failed test_json() now
 *  counts for the process (see test_exit_code()), so say it with this one.
 */
PUBLIC void discard_expected_results(void);

/*
 *  The verdict of the PROCESS, for the `return` of main():
 *
 *      return test_exit_code(result);
 *
 *  Return 0 only if `result` is 0 AND no test_json(), test_json_file() or
 *  test_list() has failed in this process; else -1, saying which of the two
 *  it was.
 *
 *  The mains add every check to one int (`result += test_json(NULL)`) and
 *  used to end with `return result<0? -1 : 0`. A sum cancels: a failure (-1)
 *  met a +1 that an out-of-bounds write of the code under test had left in
 *  `result`, and the failed test exited 0 (c_logcenter, 7.33.0). So the
 *  failures are also counted here, where no sum reaches them, and a
 *  `result` above 0 is a failure too: no check adds a positive number.
 *
 *  Only those three functions are counted. A failure a test adds by hand
 *  (`result += -1`, its own check helpers) still reaches the verdict through
 *  `result` alone.
 *
 *  It flushes stdout, so a forked child can end with
 *      _exit(test_exit_code(result) < 0? 1 : 0);
 */
PUBLIC int test_exit_code(int result);

/*
 *  How many test_json(), test_json_file() and test_list() have failed in
 *  this process. It never goes down.
 */
PUBLIC int test_failures(void);

/*
 *  These functions don't use expected JSONs
 */
PUBLIC int test_directory_permission(const char *path, mode_t permission);
PUBLIC int test_file_permission_and_size(const char *path, mode_t permission, off_t size);

/*
 *  Raise the soft limit of open files to the hard one. A test that opens
 *  more than 1024 files calls it first: systemd starts what it launches
 *  (a desktop terminal) with a soft limit of 1024, whatever the hard is.
 *  A hard limit above fs.nr_open is lowered to it first
 *  (cap_open_files_limit_to_nr_open(), helpers.h): Linux refuses every
 *  setrlimit() of a process with such a limit.
 *  Return 0 if the soft limit is the hard one, -1 if error (printed).
 */
PUBLIC int raise_open_files_limit(void);

/*
 *  list and match must be two json arrays of objects
 *  sizes of both must match
 *  keys in 'expected' must match with keys in 'found'
 */
PUBLIC int test_list(json_t *found, json_t *expected, const char *msg, ...) JANSSON_ATTRS((format(printf, 3, 4)));


/***************************************************************************
 *  Measurement of Times (MT)
 *  Example:

    ...
    time_measure_t time_measure;
    MT_START_TIME(time_measure)
    ...
    MT_INCREMENT_COUNT(time_measure, MAX_KEYS*MAX_RECORDS)
    MT_PRINT_TIME(time_measure, "tranger2_append_record")
    ...

 ***************************************************************************/
typedef struct {
    struct timespec start, middle, end;
    uint64_t count;
} time_measure_t;

extern PUBLIC time_measure_t yev_time_measure; // to measure yev times

#define MT_START_TIME(time_measure) \
    clock_gettime(CLOCK_MONOTONIC_RAW, &time_measure.start); \
    time_measure.end = time_measure.middle = time_measure.start; \
    time_measure.count = 0;

#define MT_START_TIME2(time_measure, cnt) \
    clock_gettime(CLOCK_MONOTONIC_RAW, &time_measure.start); \
    time_measure.end = time_measure.middle = time_measure.start; \
    time_measure.count = cnt;

#define MT_INCREMENT_COUNT(time_measure, cnt) \
    time_measure.count += (cnt);

#define MT_SET_COUNT(time_measure, cnt) \
    time_measure.count = (cnt);

#define MT_PRINT_TIME(time_measure, prefix) \
    time_measure.middle = time_measure.end; \
    clock_gettime(CLOCK_MONOTONIC_RAW, &time_measure.end); \
    mt_print_time(&time_measure, prefix);

/***************************************************************************
 *
 ***************************************************************************/
static inline uint64_t mt_get_time_ns(time_measure_t *time_measure)
{
    const uint64_t NSEC_PER_SEC = 1000000000ULL;

    uint64_t start_ns = (uint64_t)time_measure->start.tv_sec * NSEC_PER_SEC + time_measure->start.tv_nsec;
    uint64_t end_ns   = (uint64_t)time_measure->end.tv_sec   * NSEC_PER_SEC + time_measure->end.tv_nsec;

    return end_ns - start_ns;
}

/***************************************************************************
 *
 ***************************************************************************/
static inline uint64_t mt_get_time_middle_ns(time_measure_t *time_measure)
{
    const uint64_t NSEC_PER_SEC = 1000000000ULL;

    uint64_t middle_ns = (uint64_t)time_measure->middle.tv_sec * NSEC_PER_SEC + time_measure->middle.tv_nsec;
    uint64_t end_ns   = (uint64_t)time_measure->end.tv_sec   * NSEC_PER_SEC + time_measure->end.tv_nsec;

    return end_ns - middle_ns;
}

/***************************************************************************
 *
 ***************************************************************************/
static inline double mt_get_time(time_measure_t *time_measure)
{
    return (double)mt_get_time_ns(time_measure) * 1e-9;
}

/***************************************************************************
 *
 ***************************************************************************/
static inline void mt_print_time(time_measure_t *time_measure, const char *label)
{
    uint64_t elapsed_ns = mt_get_time_ns(time_measure);
    uint64_t elapsed_middle_ns = mt_get_time_middle_ns(time_measure);
    uint64_t count = time_measure->count ? time_measure->count : 1;

    uint64_t ops_per_sec = 0;
    if(elapsed_ns > 0) {
        ops_per_sec = (count * 1000000000ULL) / elapsed_ns;
    }

    const char *label_str = label ? label : "";

    printf("%s#TIME (count: %" PRIu64 "): elapsed %10" PRIu64 " ns, ops/sec %10" PRIu64 "%s : %s\n",
        On_Black RGreen,
        time_measure->count,
        elapsed_middle_ns,
        ops_per_sec,
        Color_Off,
        label_str
    );
}

PUBLIC void set_measure_times(int types); // Set the measure of times of types (-1 all)
PUBLIC int get_measure_times(void); // return yevent types measuring

#ifdef CONFIG_DEBUG_PRINT_YEV_LOOP_TIMES
extern int measuring_cur_type;
#endif


#ifdef __cplusplus
}
#endif
