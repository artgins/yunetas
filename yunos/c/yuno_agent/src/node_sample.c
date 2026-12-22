/****************************************************************************
 *          node_sample.c
 *
 *          The readings of the machine and of the process of a yuno that
 *          watch-yuno-stats sends with node=1. See node_sample.h.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <stdio.h>
#include <errno.h>
#include <limits.h>
#include <ctype.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/sysmacros.h>

#include "node_sample.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define SECTOR_BYTES    512     // /proc/diskstats counts sectors of 512 bytes, whatever the disk

/***************************************************************************
 *  A figure rounded to one decimal (no libm in a static yuno)
 ***************************************************************************/
PRIVATE double one_decimal(double v)
{
    return (double)(long long)(v * 10.0 + (v >= 0? 0.5 : -0.5)) / 10.0;
}

/***************************************************************************
 *  A file that cannot be read is said once, until it can be read again
 ***************************************************************************/
PRIVATE void say_unreadable(hgobj gobj, json_t *jn_state, const char *what, const char *path)
{
    json_t *jn_said = json_object_get(jn_state, "said");
    if(!jn_said) {
        jn_said = json_object();
        json_object_set_new(jn_state, "said", jn_said);
    }
    if(json_object_get(jn_said, what)) {
        return;
    }
    json_object_set_new(jn_said, what, json_true());
    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_SYSTEM,
        "msg",          "%s", "a file of the node readings cannot be read: its figures are left out",
        "what",         "%s", what,
        "path",         "%s", path,
        "errno",        "%d", errno,
        "serrno",       "%s", strerror(errno),
        NULL
    );
}

PRIVATE void readable_again(json_t *jn_state, const char *what)
{
    json_object_del(json_object_get(jn_state, "said"), what);
}

/***************************************************************************
 *  A rate from two counters, per second; null with no previous sample, a
 *  counter that went down, or no time between them
 ***************************************************************************/
PRIVATE json_t *rate_per_s(json_t *jn_prev, const char *key, uint64_t now_v, uint64_t now_ms, double scale)
{
    json_t *jn_v = json_object_get(jn_prev, key);
    json_t *jn_t = json_object_get(jn_prev, "t");
    if(!json_is_integer(jn_v) || !json_is_integer(jn_t)) {
        return json_null();
    }
    uint64_t prev_v = (uint64_t)json_integer_value(jn_v);
    uint64_t prev_t = (uint64_t)json_integer_value(jn_t);
    if(now_v < prev_v || now_ms <= prev_t) {
        return json_null();
    }
    double per_s = (double)(now_v - prev_v) * scale * 1000.0 / (double)(now_ms - prev_t);
    return json_real(one_decimal(per_s));
}

/***************************************************************************
 *  The figures of the last sample of `jn_last` ({"t", "data"}): yours, a
 *  copy. NULL when there is none or it is older than `max_age_ms`.
 ***************************************************************************/
PRIVATE json_t *last_data(json_t *jn_last, uint64_t now_ms, uint64_t max_age_ms)
{
    json_t *jn_data = json_object_get(jn_last, "data");
    uint64_t t = (uint64_t)json_integer_value(json_object_get(jn_last, "t"));
    if(!jn_data || now_ms < t || now_ms - t >= max_age_ms) {
        return NULL;
    }
    return json_deep_copy(jn_data);
}

/***************************************************************************
 *  See node_sample.h
 ***************************************************************************/
PUBLIC json_t *node_sample_last(json_t *jn_state, uint64_t now_ms, uint64_t max_age_ms)
{
    return last_data(json_object_get(jn_state, "node"), now_ms, max_age_ms);
}

/***************************************************************************
 *  See node_sample.h
 ***************************************************************************/
PUBLIC json_t *proc_sample_last(json_t *jn_state, pid_t pid, uint64_t now_ms, uint64_t max_age_ms)
{
    char spid[32];
    snprintf(spid, sizeof(spid), "%d", (int)pid);
    return last_data(json_object_get(json_object_get(jn_state, "procs"), spid), now_ms, max_age_ms);
}

/***************************************************************************
 *  /proc/stat: the busy and the total jiffies of the machine, and its
 *  threads. iowait counts as idle: the kernel counts the waits of io_uring
 *  as iowait, most of the time of an idle Yuneta node.
 ***************************************************************************/
PRIVATE int read_proc_stat(const char *path, uint64_t *busy, uint64_t *total, int *cpus)
{
    FILE *fp = fopen(path, "r");
    if(!fp) {
        return -1;
    }
    char line[1024];
    BOOL got = FALSE;
    *cpus = 0;
    while(fgets(line, sizeof(line), fp)) {
        if(strncmp(line, "cpu ", 4) == 0) {
            unsigned long long v[8] = {0};
            if(sscanf(line + 4, "%llu %llu %llu %llu %llu %llu %llu %llu",
                    &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7]) >= 4) {
                *busy = v[0] + v[1] + v[2] + v[5] + v[6] + v[7];    // user nice system irq softirq steal
                *total = *busy + v[3] + v[4];                       // + idle iowait
                got = TRUE;
            }
        } else if(strncmp(line, "cpu", 3) == 0 && isdigit((unsigned char)line[3])) {
            (*cpus)++;
        }
    }
    fclose(fp);
    if(!got) {
        errno = EINVAL;
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  /proc/meminfo: MemTotal and MemAvailable, in kB
 ***************************************************************************/
PRIVATE int read_meminfo(const char *path, uint64_t *total_kb, uint64_t *available_kb)
{
    FILE *fp = fopen(path, "r");
    if(!fp) {
        return -1;
    }
    char line[256];
    int got = 0;
    while(fgets(line, sizeof(line), fp)) {
        unsigned long long v;
        if(strncmp(line, "MemTotal:", 9) == 0 && sscanf(line + 9, "%llu", &v) == 1) {
            *total_kb = v;
            got |= 1;
        } else if(strncmp(line, "MemAvailable:", 13) == 0 && sscanf(line + 13, "%llu", &v) == 1) {
            *available_kb = v;
            got |= 2;
        }
    }
    fclose(fp);
    if(got != 3) {
        errno = EINVAL;
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  A name of /proc/diskstats that is a disk worth a reading: a whole block
 *  device (in /sys/block), not a loop, a ramdisk, a zram or a removable
 *  drive
 ***************************************************************************/
PRIVATE BOOL is_disk_to_read(const char *sys_dir, const char *name)
{
    static const char *skip[] = {"loop", "ram", "zram", "sr", "fd", 0};
    for(int i = 0; skip[i]; i++) {
        if(strncmp(name, skip[i], strlen(skip[i])) == 0) {
            return FALSE;
        }
    }
    char path[PATH_MAX];
    if(!build_path(path, sizeof(path), sys_dir, "block", name, NULL)) {
        return FALSE;   // Error already logged
    }
    return is_directory(path);
}

/***************************************************************************
 *  /proc/diskstats: each disk's busy time and its bytes, as rates
 ***************************************************************************/
PRIVATE int read_disks(
    const char *path,
    const char *sys_dir,
    json_t *jn_disks,       // not owned: filled
    json_t *jn_state_disks, // not owned: updated
    uint64_t now_ms
)
{
    FILE *fp = fopen(path, "r");
    if(!fp) {
        return -1;
    }
    char line[512];
    while(fgets(line, sizeof(line), fp)) {
        unsigned int major, minor;
        char name[NAME_MAX + 1];
        unsigned long long rd, rdm, rsect, rms, wr, wrm, wsect, wms, inflight, io_ticks;
        if(sscanf(line, "%u %u %255s %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu",
                &major, &minor, name, &rd, &rdm, &rsect, &rms, &wr, &wrm, &wsect, &wms,
                &inflight, &io_ticks) != 13) {
            continue;
        }
        if(rd + wr == 0 || !is_disk_to_read(sys_dir, name)) {
            continue;
        }
        json_t *jn_prev = json_object_get(jn_state_disks, name);
        json_t *jn_busy = rate_per_s(jn_prev, "ticks", io_ticks, now_ms, 0.1);   // ms per s -> %
        if(json_is_real(jn_busy) && json_real_value(jn_busy) > 100.0) {
            json_decref(jn_busy);
            jn_busy = json_real(100.0);
        }
        json_object_set_new(jn_disks, name, json_pack("{s:o, s:o, s:o}",
            "busy_percent", jn_busy,
            "read_kbs", rate_per_s(jn_prev, "rsect", rsect, now_ms, SECTOR_BYTES / 1024.0),
            "write_kbs", rate_per_s(jn_prev, "wsect", wsect, now_ms, SECTOR_BYTES / 1024.0)
        ));
        json_object_set_new(jn_state_disks, name, json_pack("{s:I, s:I, s:I, s:I}",
            "ticks", (json_int_t)io_ticks,
            "rsect", (json_int_t)rsect,
            "wsect", (json_int_t)wsect,
            "t", (json_int_t)now_ms
        ));
    }
    fclose(fp);
    return 0;
}

/***************************************************************************
 *  Copy a name, cut to the buffer (a device name is never that long)
 ***************************************************************************/
PRIVATE void copy_name(char *bf, size_t bfsize, const char *name)
{
    size_t l = strlen(name);
    if(l >= bfsize) {
        l = bfsize - 1;
    }
    memcpy(bf, name, l);
    bf[l] = 0;
}

/***************************************************************************
 *  The disk of a filesystem: its device in /sys/dev/block, and the disk
 *  that holds it when it is a partition ("sda" of "sda3"). "" when it is
 *  no block device (a tmpfs).
 ***************************************************************************/
PRIVATE void disk_of_dev(const char *sys_dir, dev_t dev, char *bf, size_t bfsize)
{
    *bf = 0;
    char path[PATH_MAX];
    char devname[32];
    snprintf(devname, sizeof(devname), "%u:%u", major(dev), minor(dev));
    if(!build_path(path, sizeof(path), sys_dir, "dev", "block", devname, NULL)) {
        return; // Error already logged
    }
    char target[PATH_MAX];
    ssize_t n = readlink(path, target, sizeof(target) - 1);
    if(n <= 0) {
        return; // no block device: a tmpfs, an overlay
    }
    target[n] = 0;
    char *last = strrchr(target, '/');
    if(!last) {
        copy_name(bf, bfsize, target);
        return;
    }
    *last = 0;
    last++;
    char *prev = strrchr(target, '/');
    prev = prev? prev + 1 : target;
    copy_name(bf, bfsize, strcmp(prev, "block") == 0? last : prev);
}

/***************************************************************************
 *  See node_sample.h
 ***************************************************************************/
PUBLIC json_t *node_sample_read(
    hgobj gobj,
    const char *proc_dir,
    const char *sys_dir,
    const char *store_path,
    json_t *jn_state,
    uint64_t now_ms
)
{
    json_t *jn_data = node_sample_last(jn_state, now_ms, NODE_SAMPLE_MIN_MS);
    if(jn_data) {
        return jn_data;     // too soon for another one
    }
    jn_data = json_object();
    char path[PATH_MAX];

    /*
     *  CPU
     */
    uint64_t busy = 0, total = 0;
    int cpus = 0;
    if(build_path(path, sizeof(path), proc_dir, "stat", NULL) &&
            read_proc_stat(path, &busy, &total, &cpus) == 0) {
        readable_again(jn_state, "stat");
        json_t *jn_prev = json_object_get(jn_state, "cpu");
        json_t *jn_pct = json_null();
        json_t *jn_threads = json_null();
        uint64_t prev_busy = (uint64_t)json_integer_value(json_object_get(jn_prev, "busy"));
        uint64_t prev_total = (uint64_t)json_integer_value(json_object_get(jn_prev, "total"));
        if(jn_prev && total > prev_total && busy >= prev_busy) {
            double share = (double)(busy - prev_busy) / (double)(total - prev_total);
            json_decref(jn_pct);
            json_decref(jn_threads);
            jn_pct = json_real(one_decimal(share * 100.0));
            jn_threads = json_real(one_decimal(share * cpus));
        }
        json_object_set_new(jn_data, "cpus", json_integer(cpus));
        json_object_set_new(jn_data, "cpu_percent", jn_pct);
        json_object_set_new(jn_data, "cpu_threads", jn_threads);
        json_object_set_new(jn_state, "cpu", json_pack("{s:I, s:I}",
            "busy", (json_int_t)busy,
            "total", (json_int_t)total
        ));
    } else {
        say_unreadable(gobj, jn_state, "stat", path);
    }

    /*
     *  Memory
     */
    uint64_t total_kb = 0, available_kb = 0;
    if(build_path(path, sizeof(path), proc_dir, "meminfo", NULL) &&
            read_meminfo(path, &total_kb, &available_kb) == 0) {
        readable_again(jn_state, "meminfo");
        json_object_set_new(jn_data, "mem_total_mb", json_integer((json_int_t)(total_kb / 1024)));
        json_object_set_new(jn_data, "mem_available_mb", json_integer((json_int_t)(available_kb / 1024)));
    } else {
        say_unreadable(gobj, jn_state, "meminfo", path);
    }

    /*
     *  Disks
     */
    json_t *jn_state_disks = json_object_get(jn_state, "disks");
    if(!jn_state_disks) {
        jn_state_disks = json_object();
        json_object_set_new(jn_state, "disks", jn_state_disks);
    }
    json_t *jn_disks = json_object();
    if(build_path(path, sizeof(path), proc_dir, "diskstats", NULL) &&
            read_disks(path, sys_dir, jn_disks, jn_state_disks, now_ms) == 0) {
        readable_again(jn_state, "diskstats");
        json_object_set_new(jn_data, "disks", jn_disks);
    } else {
        say_unreadable(gobj, jn_state, "diskstats", path);
        json_decref(jn_disks);
    }

    /*
     *  The filesystem of the stores
     */
    struct statvfs vfs;
    struct stat st;
    if(!empty_string(store_path) && statvfs(store_path, &vfs) == 0 && vfs.f_blocks > 0 &&
            stat(store_path, &st) == 0) {
        readable_again(jn_state, "store");
        char disk[NAME_MAX + 1];
        disk_of_dev(sys_dir, st.st_dev, disk, sizeof(disk));
        uint64_t gb = 1024ULL * 1024ULL * 1024ULL;
        json_object_set_new(jn_data, "store", json_pack("{s:s, s:s, s:I, s:I, s:I}",
            "path", store_path,
            "disk", disk,
            "size_gb", (json_int_t)(((uint64_t)vfs.f_frsize * vfs.f_blocks) / gb),
            "free_gb", (json_int_t)(((uint64_t)vfs.f_frsize * vfs.f_bavail) / gb),
            "free_percent", (json_int_t)((vfs.f_bavail * 100) / vfs.f_blocks)
        ));
    } else if(!empty_string(store_path)) {
        say_unreadable(gobj, jn_state, "store", store_path);
    }

    json_object_set_new(jn_state, "node", json_pack("{s:I, s:O}",
        "t", (json_int_t)now_ms,
        "data", jn_data
    ));
    return jn_data;
}

/***************************************************************************
 *  /proc/<pid>/stat: its threads, its CPU in clock ticks, its start time
 *  and its resident pages. The name of the process (between parentheses)
 *  may hold anything: the fields are read after its last ')'.
 ***************************************************************************/
PRIVATE int read_pid_stat(
    const char *path,
    uint64_t *ticks,
    uint64_t *start,
    uint64_t *rss_pages,
    int *threads
)
{
    FILE *fp = fopen(path, "r");
    if(!fp) {
        return -1;
    }
    char line[2048];
    char *got = fgets(line, sizeof(line), fp);
    fclose(fp);
    if(!got) {
        errno = EINVAL;
        return -1;
    }
    char *p = strrchr(line, ')');
    if(!p) {
        errno = EINVAL;
        return -1;
    }
    p++;
    /*
     *  From the state (field 3): utime 14, stime 15, num_threads 20,
     *  starttime 22, rss 24
     */
    unsigned long long utime, stime, starttime, rss;
    long nthreads;
    if(sscanf(p,
            " %*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %llu %llu %*d %*d %*d %*d %ld %*d %llu %*u %llu",
            &utime, &stime, &nthreads, &starttime, &rss) != 5) {
        errno = EINVAL;
        return -1;
    }
    *ticks = utime + stime;
    *start = starttime;
    *rss_pages = rss;
    *threads = (int)nthreads;
    return 0;
}

/***************************************************************************
 *  /proc/<pid>/io: the bytes it made the storage read and write, the
 *  writes that were cancelled (a page truncated before it was written) out
 ***************************************************************************/
PRIVATE int read_pid_io(const char *path, uint64_t *read_bytes, uint64_t *write_bytes)
{
    FILE *fp = fopen(path, "r");
    if(!fp) {
        return -1;
    }
    char line[256];
    unsigned long long rb = 0, wb = 0, cwb = 0;
    int got = 0;
    while(fgets(line, sizeof(line), fp)) {
        if(strncmp(line, "read_bytes:", 11) == 0 && sscanf(line + 11, "%llu", &rb) == 1) {
            got |= 1;
        } else if(strncmp(line, "write_bytes:", 12) == 0 && sscanf(line + 12, "%llu", &wb) == 1) {
            got |= 2;
        } else if(strncmp(line, "cancelled_write_bytes:", 22) == 0 &&
                sscanf(line + 22, "%llu", &cwb) == 1) {
            got |= 4;
        }
    }
    fclose(fp);
    if(got != 7) {
        errno = EINVAL;
        return -1;
    }
    *read_bytes = rb;
    *write_bytes = wb > cwb? wb - cwb : 0;
    return 0;
}

/***************************************************************************
 *  /proc/<pid>/smaps_rollup: its proportional set size, in kB
 ***************************************************************************/
PRIVATE int read_pid_pss(const char *path, uint64_t *pss_kb)
{
    FILE *fp = fopen(path, "r");
    if(!fp) {
        return -1;
    }
    char line[256];
    BOOL got = FALSE;
    while(fgets(line, sizeof(line), fp)) {
        unsigned long long v;
        if(strncmp(line, "Pss:", 4) == 0 && sscanf(line + 4, "%llu", &v) == 1) {
            *pss_kb = v;
            got = TRUE;
            break;
        }
    }
    fclose(fp);
    if(!got) {
        errno = EINVAL;
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  See node_sample.h
 ***************************************************************************/
PUBLIC json_t *proc_sample_read(
    hgobj gobj,
    const char *proc_dir,
    pid_t pid,
    json_t *jn_state,
    uint64_t now_ms
)
{
    if(pid <= 0) {
        return NULL;    // no process
    }
    char spid[32];
    snprintf(spid, sizeof(spid), "%d", (int)pid);
    char path[PATH_MAX];

    uint64_t ticks = 0, start = 0, rss_pages = 0;
    int threads = 0;
    if(!build_path(path, sizeof(path), proc_dir, spid, "stat", NULL) ||
            read_pid_stat(path, &ticks, &start, &rss_pages, &threads) < 0) {
        return NULL;    // gone between two samples: no error
    }

    json_t *jn_procs = json_object_get(jn_state, "procs");
    if(!jn_procs) {
        jn_procs = json_object();
        json_object_set_new(jn_state, "procs", jn_procs);
    }
    json_t *jn_prev = json_object_get(jn_procs, spid);
    if(jn_prev && (uint64_t)json_integer_value(json_object_get(jn_prev, "start")) != start) {
        jn_prev = NULL;     // the pid of another process now
    }
    json_t *jn_last = last_data(jn_prev, now_ms, NODE_SAMPLE_MIN_MS);
    if(jn_last) {
        json_object_set_new(jn_prev, "seen", json_true());
        return jn_last;     // too soon for another one
    }

    long clk_tck = sysconf(_SC_CLK_TCK);
    long page_kb = sysconf(_SC_PAGESIZE) / 1024;
    json_t *jn_cpu = json_null();
    if(clk_tck > 0) {
        json_decref(jn_cpu);
        jn_cpu = rate_per_s(jn_prev, "ticks", ticks, now_ms, 100.0 / (double)clk_tck);
    }

    json_t *jn_data = json_pack("{s:i, s:i, s:o, s:I}",
        "pid", (int)pid,
        "threads", threads,
        "cpu_percent", jn_cpu,
        "rss_kb", (json_int_t)(rss_pages * (uint64_t)(page_kb > 0? page_kb : 4))
    );

    /*
     *  The PSS of a large process is not read in every sample: node_sample.h
     */
    json_t *jn_pss = json_object_get(jn_prev, "pss_kb");
    json_int_t pss_t = json_integer_value(json_object_get(jn_prev, "pss_t"));
    if(json_is_integer(jn_pss) &&
            json_integer_value(json_object_get(jn_data, "rss_kb")) > PSS_LARGE_RSS_KB &&
            now_ms - (uint64_t)pss_t < PSS_LARGE_PERIOD_MS) {
        json_object_set(jn_data, "pss_kb", jn_pss);
    } else {
        uint64_t pss_kb = 0;
        pss_t = (json_int_t)now_ms;
        if(build_path(path, sizeof(path), proc_dir, spid, "smaps_rollup", NULL) &&
                read_pid_pss(path, &pss_kb) == 0) {
            readable_again(jn_state, "smaps_rollup");
            json_object_set_new(jn_data, "pss_kb", json_integer((json_int_t)pss_kb));
        } else {
            say_unreadable(gobj, jn_state, "smaps_rollup", path);
            json_object_set_new(jn_data, "pss_kb", json_null());
        }
    }

    json_t *jn_next = json_pack("{s:I, s:I, s:I, s:b, s:O, s:I, s:O}",
        "start", (json_int_t)start,
        "ticks", (json_int_t)ticks,
        "t", (json_int_t)now_ms,
        "seen", 1,
        "pss_kb", json_object_get(jn_data, "pss_kb"),
        "pss_t", pss_t,
        "data", jn_data
    );
    uint64_t read_bytes = 0, write_bytes = 0;
    if(build_path(path, sizeof(path), proc_dir, spid, "io", NULL) &&
            read_pid_io(path, &read_bytes, &write_bytes) == 0) {
        readable_again(jn_state, "io");
        json_object_set_new(jn_data, "read_bytes", json_integer((json_int_t)read_bytes));
        json_object_set_new(jn_data, "write_bytes", json_integer((json_int_t)write_bytes));
        json_object_set_new(jn_data, "read_kbs", rate_per_s(jn_prev, "rb", read_bytes, now_ms, 1.0 / 1024.0));
        json_object_set_new(jn_data, "write_kbs", rate_per_s(jn_prev, "wb", write_bytes, now_ms, 1.0 / 1024.0));
        json_object_set_new(jn_next, "rb", json_integer((json_int_t)read_bytes));
        json_object_set_new(jn_next, "wb", json_integer((json_int_t)write_bytes));
    } else {
        say_unreadable(gobj, jn_state, "io", path);
        json_object_set_new(jn_data, "read_bytes", json_null());
        json_object_set_new(jn_data, "write_bytes", json_null());
        json_object_set_new(jn_data, "read_kbs", json_null());
        json_object_set_new(jn_data, "write_kbs", json_null());
    }
    json_object_set_new(jn_procs, spid, jn_next);
    return jn_data;
}

/***************************************************************************
 *  See node_sample.h
 ***************************************************************************/
PUBLIC void node_sample_forget_procs(json_t *jn_state)
{
    json_t *jn_procs = json_object_get(jn_state, "procs");
    void *n;
    const char *spid;
    json_t *jn_proc;
    json_object_foreach_safe(jn_procs, n, spid, jn_proc) {
        if(json_is_true(json_object_get(jn_proc, "seen"))) {
            json_object_set_new(jn_proc, "seen", json_false());
        } else {
            json_object_del(jn_procs, spid);
        }
    }
}
