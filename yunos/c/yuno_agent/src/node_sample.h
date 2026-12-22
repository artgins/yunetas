/****************************************************************************
 *          node_sample.h
 *
 *          The readings of the machine and of the process of a yuno that
 *          watch-yuno-stats sends with node=1: CPU, memory, the busy time
 *          and the bytes of each disk, the filesystem of the stores, and
 *          the CPU, memory and bytes read and written of a process. Read
 *          from /proc and /sys by the agent itself, with no round trip to
 *          a yuno.
 *
 *          A rate is the difference between two samples: the state of the
 *          last one (`jn_state`) is kept by the caller and updated here.
 *          The first sample of something has no rate: null, never 0.
 *          A sample asked less than NODE_SAMPLE_MIN_MS after the last one
 *          gives the last figures again and moves no state: a rate over a
 *          few milliseconds is noise (the CPU of a process counts in ticks
 *          of 10 ms: 0 % or 200 %).
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#pragma once

#include <yunetas.h>

#ifdef __cplusplus
extern "C"{
#endif

/***************************************************************
 *              Constants
 ***************************************************************/
#define NODE_SAMPLE_MIN_MS      500             // the shortest time between two samples
#define PSS_LARGE_RSS_KB        (256*1024)      // a process with more resident memory than this...
#define PSS_LARGE_PERIOD_MS     (10*1000)       // ...has its PSS read once in this time

/***************************************************************
 *              Prototypes
 ***************************************************************/
/*
 *  The `data` of a "node" reading (yours):
 *
 *      {
 *          "cpus": 8,                  // threads of the machine
 *          "cpu_percent": 38.5,        // busy, % of the whole machine (null: first sample)
 *          "cpu_threads": 3.1,         // busy, in threads (cpus x cpu_percent / 100)
 *          "mem_total_mb": 31890,
 *          "mem_available_mb": 20512,
 *          "disks": {                  // the block devices with I/O since boot
 *              "sda": {
 *                  "busy_percent": 93.0,   // time with I/O in flight (not iowait)
 *                  "read_kbs": 120.0,
 *                  "write_kbs": 66800.0
 *              }
 *          },
 *          "store": {                  // the filesystem of `store_path`
 *              "path": "/yuneta/store",
 *              "disk": "sda",          // its block device, "" when not found
 *              "size_gb": 111,
 *              "free_gb": 67,
 *              "free_percent": 60
 *          }
 *      }
 *
 *  `proc_dir` and `sys_dir` are "/proc" and "/sys" (a test gives its own
 *  files). `now_ms` is a MONOTONIC time. `jn_state` (not owned) keeps what
 *  the next sample needs. A file that cannot be read leaves its figures
 *  out, said once (a WARNING) until it can be read again.
 */
PUBLIC json_t *node_sample_read(
    hgobj gobj,
    const char *proc_dir,
    const char *sys_dir,
    const char *store_path,
    json_t *jn_state,
    uint64_t now_ms
);

/*
 *  The `data` of a "proc" reading of the process `pid` (yours), or NULL
 *  when the process is gone (no error: it ended between two samples):
 *
 *      {
 *          "pid": 4242,
 *          "threads": 3,
 *          "cpu_percent": 45.2,        // % of ONE thread (null: first sample)
 *          "rss_kb": 2048000,
 *          "pss_kb": 1990000,          // null when smaps_rollup cannot be read (*)
 *          "read_bytes": 1024,         // since the process started (storage, not cache)
 *          "write_bytes": 68000000000, // since the process started, cancelled writes out
 *          "read_kbs": 0.0,            // null: first sample
 *          "write_kbs": 66500.0
 *      }
 *
 *  (*) The kernel walks every page of the process to answer smaps_rollup
 *  (some 10 ms per GB, with the agent waiting), so the PSS of a process
 *  over PSS_LARGE_RSS_KB is read once each PSS_LARGE_PERIOD_MS and given
 *  again in between.
 *
 *  `jn_state` (not owned) keeps the last sample of each process, by pid
 *  and start time: a pid used again by another process starts with no
 *  rate. node_sample_forget_procs() drops the processes not sampled since
 *  the last call.
 */
PUBLIC json_t *proc_sample_read(
    hgobj gobj,
    const char *proc_dir,
    pid_t pid,
    json_t *jn_state,
    uint64_t now_ms
);

/*
 *  The `data` of the last sample kept in `jn_state` (yours), of the
 *  machine and of the process `pid`, with no read and moving no state.
 *  NULL when there is none, or it is older than `max_age_ms`.
 */
PUBLIC json_t *node_sample_last(json_t *jn_state, uint64_t now_ms, uint64_t max_age_ms);
PUBLIC json_t *proc_sample_last(json_t *jn_state, pid_t pid, uint64_t now_ms, uint64_t max_age_ms);

/*
 *  Drop from `jn_state` the processes that proc_sample_read() did not
 *  read since the last call to this.
 */
PUBLIC void node_sample_forget_procs(json_t *jn_state);

#ifdef __cplusplus
}
#endif
