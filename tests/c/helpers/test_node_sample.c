/****************************************************************************
 *          test_node_sample.c
 *
 *          The readings of the machine and of a process that
 *          watch-yuno-stats sends with node=1:
 *          yunos/c/yuno_agent/src/node_sample.c, compiled into this test,
 *          on /proc and /sys files written here.
 *
 *          Cases:
 *          1. the first sample has no rate (null, never 0); the second
 *             gives the CPU of the machine, the busy time and the bytes of
 *             a disk, the CPU and the bytes of a process, from the
 *             differences;
 *          2. a partition, a loop device and a disk with no I/O since boot
 *             are left out of the disks;
 *          3. a process with an odd name (spaces and parentheses) is read;
 *             one that is gone answers NULL; a pid of another process (its
 *             start time changed) starts again with no rate; the writes
 *             that were cancelled are taken out;
 *          4. a process not read between two calls of
 *             node_sample_forget_procs() is forgotten;
 *          5. a file that cannot be read leaves its figures out, said once
 *             until it can be read again.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <unistd.h>
#include <sys/stat.h>
#include <yunetas.h>
#include "node_sample.h"

#define APP     "test_node_sample"

PRIVATE int global_result = 0;
PRIVATE int unreadable_logs = 0;
PRIVATE char root[PATH_MAX];

/***************************************************************************
 *  Counts the logs of a file that cannot be read
 ***************************************************************************/
PRIVATE int count_log_write(void *v, int priority, const char *bf, size_t len)
{
    if(strstr(bf, "a file of the node readings cannot be read")) {
        unreadable_logs++;
    }
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void check(BOOL ok, const char *name)
{
    if(ok) {
        printf("ok   %s\n", name);
    } else {
        printf("FAIL %s\n", name);
        global_result += -1;
    }
}

PRIVATE BOOL real_is(json_t *jn, double v)
{
    if(!json_is_number(jn)) {
        return FALSE;
    }
    double d = json_number_value(jn) - v;
    return d < 0.05 && d > -0.05;
}

/***************************************************************************
 *  A file of the fixture: `rel` under the root, with its directories
 ***************************************************************************/
PRIVATE void write_file(const char *rel, const char *content)
{
    char path[PATH_MAX];
    build_path(path, sizeof(path), root, rel, NULL);
    char dir[PATH_MAX];
    snprintf(dir, sizeof(dir), "%s", path);
    char *slash = strrchr(dir, '/');
    *slash = 0;
    mkrdir(dir, 0700);
    FILE *fp = fopen(path, "w");
    if(!fp) {
        printf("FAIL cannot write %s\n", path);
        global_result += -1;
        return;
    }
    fputs(content, fp);
    fclose(fp);
}

PRIVATE void make_dir(const char *rel)
{
    char path[PATH_MAX];
    build_path(path, sizeof(path), root, rel, NULL);
    mkrdir(path, 0700);
}

PRIVATE void remove_file(const char *rel)
{
    char path[PATH_MAX];
    build_path(path, sizeof(path), root, rel, NULL);
    unlink(path);
}

/***************************************************************************
 *  The files of a sample: the counters `k` steps on
 ***************************************************************************/
PRIVATE void write_sample(int k)
{
    char bf[1024];

    /*  cpu: busy 200 + 300k, total 1000 + 1000k: 30 % of the machine  */
    snprintf(bf, sizeof(bf),
        "cpu  %d 0 %d %d %d 0 0 0 0 0\n"
        "cpu0 1 0 1 1 1 0 0 0 0 0\n"
        "cpu1 1 0 1 1 1 0 0 0 0 0\n"
        "cpu2 1 0 1 1 1 0 0 0 0 0\n"
        "cpu3 1 0 1 1 1 0 0 0 0 0\n"
        "intr 12345\n",
        100 + 200*k, 100 + 100*k, 700 + 600*k, 100 + 100*k
    );
    write_file("proc/stat", bf);

    write_file("proc/meminfo",
        "MemTotal:        8192000 kB\n"
        "MemFree:         1000000 kB\n"
        "MemAvailable:    4096000 kB\n"
    );

    /*
     *  sda: 4096 sectors read and 40960 written per step (2 s): 1024 and
     *  10240 KB/s, 1800 ms busy: 90 %. sda3 a partition, loop0 a loop,
     *  sdb with no I/O since boot.
     */
    snprintf(bf, sizeof(bf),
        "   8       0 sda 100 0 %d 0 200 0 %d 0 0 %d 0\n"
        "   8       3 sda3 100 0 %d 0 200 0 %d 0 0 %d 0\n"
        "   7       0 loop0 50 0 100 0 0 0 0 0 0 10 0\n"
        "   8      16 sdb 0 0 0 0 0 0 0 0 0 0 0\n",
        2000 + 4096*k, 4000 + 40960*k, 1000 + 1800*k,
        2000 + 4096*k, 4000 + 40960*k, 1000 + 1800*k
    );
    write_file("proc/diskstats", bf);

    /*
     *  Process 4242, with an odd name: 200 ticks per step (2 s of CPU in
     *  2 s: 100 % of one thread with CLK_TCK 100)
     */
    snprintf(bf, sizeof(bf),
        "4242 (my (odd) name) S 1 4242 4242 0 -1 4194560 100 0 0 0 %d %d 0 0 20 0 3 0 12345 1000000 500 0\n",
        150 + 100*k, 50 + 100*k
    );
    write_file("proc/4242/stat", bf);
    snprintf(bf, sizeof(bf),
        "rchar: 1\nwchar: 1\nsyscr: 1\nsyscw: 1\n"
        "read_bytes: %d\nwrite_bytes: %d\ncancelled_write_bytes: 1000\n",
        1048576*k, 2000 + 4194304*k
    );
    write_file("proc/4242/io", bf);
    write_file("proc/4242/smaps_rollup", "Rss:   2000 kB\nPss:   1234 kB\n");
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void test_samples(void)
{
    make_dir("sys/block/sda");
    make_dir("sys/block/sdb");
    make_dir("sys/block/loop0");

    char proc[PATH_MAX], sys[PATH_MAX];
    build_path(proc, sizeof(proc), root, "proc", NULL);
    build_path(sys, sizeof(sys), root, "sys", NULL);

    json_t *jn_state = json_object();
    long clk_tck = sysconf(_SC_CLK_TCK);
    long page_kb = sysconf(_SC_PAGESIZE) / 1024;

    /*
     *  1. The first sample: figures, no rates
     */
    write_sample(0);
    json_t *jn_node = node_sample_read(0, proc, sys, root, jn_state, 1000);
    check(json_integer_value(json_object_get(jn_node, "cpus")) == 4, "first: 4 threads of the machine");
    check(json_is_null(json_object_get(jn_node, "cpu_percent")), "first: no cpu_percent (null)");
    check(json_integer_value(json_object_get(jn_node, "mem_total_mb")) == 8000, "first: mem_total_mb");
    check(json_integer_value(json_object_get(jn_node, "mem_available_mb")) == 4000, "first: mem_available_mb");
    json_t *jn_sda = json_object_get(json_object_get(jn_node, "disks"), "sda");
    check(jn_sda && json_is_null(json_object_get(jn_sda, "busy_percent")), "first: sda with no busy_percent (null)");
    check(json_object_size(json_object_get(jn_node, "disks")) == 1,
        "the partition, the loop and the disk with no I/O are left out");
    json_t *jn_store = json_object_get(jn_node, "store");
    check(jn_store && json_integer_value(json_object_get(jn_store, "size_gb")) >= 0 &&
        strcmp(json_string_value(json_object_get(jn_store, "disk")), "") == 0,
        "the filesystem of the store, with no block device in this /sys");
    JSON_DECREF(jn_node)

    json_t *jn_proc = proc_sample_read(0, proc, 4242, jn_state, 1000);
    check(jn_proc && json_integer_value(json_object_get(jn_proc, "threads")) == 3,
        "first: the process with an odd name is read, 3 threads");
    check(json_is_null(json_object_get(jn_proc, "cpu_percent")), "first: no cpu_percent of the process");
    check(json_integer_value(json_object_get(jn_proc, "rss_kb")) == 500 * page_kb, "rss_kb from the pages");
    check(json_integer_value(json_object_get(jn_proc, "pss_kb")) == 1234, "pss_kb from smaps_rollup");
    check(json_integer_value(json_object_get(jn_proc, "write_bytes")) == 1000,
        "write_bytes without the cancelled writes");
    JSON_DECREF(jn_proc)

    /*
     *  2. The second sample, 2 s later: the rates
     */
    write_sample(1);
    jn_node = node_sample_read(0, proc, sys, root, jn_state, 3000);
    check(real_is(json_object_get(jn_node, "cpu_percent"), 30.0), "cpu_percent 30 % of the machine");
    check(real_is(json_object_get(jn_node, "cpu_threads"), 1.2), "cpu_threads 1.2");
    jn_sda = json_object_get(json_object_get(jn_node, "disks"), "sda");
    check(real_is(json_object_get(jn_sda, "busy_percent"), 90.0), "sda busy 90 %");
    check(real_is(json_object_get(jn_sda, "read_kbs"), 1024.0), "sda read 1024 KB/s");
    check(real_is(json_object_get(jn_sda, "write_kbs"), 10240.0), "sda write 10240 KB/s");
    JSON_DECREF(jn_node)

    jn_proc = proc_sample_read(0, proc, 4242, jn_state, 3000);
    check(real_is(json_object_get(jn_proc, "cpu_percent"), 200.0 * 100.0 / (double)clk_tck / 2.0),
        "the process: cpu_percent from its ticks");
    check(real_is(json_object_get(jn_proc, "read_kbs"), 512.0), "the process: read 512 KB/s");
    check(real_is(json_object_get(jn_proc, "write_kbs"), 2048.0), "the process: write 2048 KB/s");
    JSON_DECREF(jn_proc)

    /*
     *  3. Another process with the same pid: no rate. A pid gone: NULL.
     */
    write_file("proc/4242/stat",
        "4242 (other) S 1 4242 4242 0 -1 4194560 100 0 0 0 999 999 0 0 20 0 1 0 99999 1000000 500 0\n");
    jn_proc = proc_sample_read(0, proc, 4242, jn_state, 5000);
    check(jn_proc && json_is_null(json_object_get(jn_proc, "cpu_percent")),
        "a pid of another process (its start time changed): no rate");
    JSON_DECREF(jn_proc)
    jn_proc = proc_sample_read(0, proc, 4343, jn_state, 5000);
    check(jn_proc == NULL, "a process that is gone: NULL");

    /*
     *  4. Forgotten when not read between two calls
     */
    node_sample_forget_procs(jn_state);
    check(json_object_get(json_object_get(jn_state, "procs"), "4242") != NULL, "read since the last call: kept");
    node_sample_forget_procs(jn_state);
    check(json_object_get(json_object_get(jn_state, "procs"), "4242") == NULL, "not read since: forgotten");

    /*
     *  5. A file that cannot be read: said once
     */
    remove_file("proc/meminfo");
    unreadable_logs = 0;
    jn_node = node_sample_read(0, proc, sys, root, jn_state, 7000);
    check(json_object_get(jn_node, "mem_total_mb") == NULL, "no meminfo: no memory figures");
    JSON_DECREF(jn_node)
    jn_node = node_sample_read(0, proc, sys, root, jn_state, 9000);
    JSON_DECREF(jn_node)
    check(unreadable_logs == 1, "a file that cannot be read is said once");
    write_sample(2);
    jn_node = node_sample_read(0, proc, sys, root, jn_state, 11000);
    check(json_integer_value(json_object_get(jn_node, "mem_total_mb")) == 8000, "readable again: its figures come back");
    JSON_DECREF(jn_node)
    remove_file("proc/meminfo");
    jn_node = node_sample_read(0, proc, sys, root, jn_state, 13000);
    JSON_DECREF(jn_node)
    check(unreadable_logs == 2, "unreadable again after it was read: said again");

    JSON_DECREF(jn_state)
}

/***************************************************************************
 *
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

    gobj_log_register_handler("counting", 0, count_log_write, 0);
    gobj_log_add_handler("count", "counting", LOG_OPT_UP_WARNING, 0);

    snprintf(root, sizeof(root), "/tmp/%s.XXXXXX", APP);
    if(!mkdtemp(root)) {
        printf("FAIL cannot make a temporary directory\n");
        return test_exit_code(-1);
    }

    test_samples();

    rmrdir(root);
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
