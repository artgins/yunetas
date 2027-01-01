/****************************************************************************
 *          yev_loop.h
 *
 *          Yunetas Event Loop
 *
 *          Copyright (c) 2023 Niyamaka.
 *          Copyright (c) 2024-2027, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#pragma once

#include <netdb.h>  // need it by struct addrinfo
#include <time.h>

#include <gtypes.h>
#include <gbuffer.h>

#ifdef __cplusplus
extern "C"{
#endif

/*

                                    Callback:
           FLAG_IN_RING              RESPONSE
                ▲                       │
                │                       ▼
                ┌───────────────────────┐
                │                       │
                │                       │
    ────────────┘                       └───────────────────────┼────
                ▲                       │                       ▲
                │                       ▼                       │
              start                  reset FLAG_IN_RING        stop
                                        │                       │
                                        ▼                       ▼
                                   publish EV_???11          publish EV_STOPPED

   States:
                │                       │
   ───IDLE──────┼─RUNNING───────────────┴─IDLE────────────────────────────
   ───STOPPED───┘



                                                                Callback:
           FLAG_IN_RING    -1     FLAG_CANCELING  -1    -1       CANCELED
                ▲           ▲           ▲          ▲     ▲          │
                │           │           │          │     │          ▼
                ┌───────────┼───────────┼==========┼=====┼==========┐
                │                                                   │
                │                                                   │                   -1
    ────────────┘                                                   └───────────────────┼────
                ▲           ▲           ▲          ▲     ▲          │                   ▲
                │           │           │          │     │          │                   │
              start       start       stop       stop  start        ▼                  stop
                                                                 reset FLAG_IN_RING
                                                                 reset FLAG_CANCELING
                                                                    │
                                                                    ▼
                                                             publish EV_STOPPED

   States:
                │                       │                           │
   ───IDLE──────┼─RUNNING───────────────┴─WAIT_STOPPED──────────────┴─STOPPED──
───STOPPED──────┘


    States:     YEV_ST_STOPPED
                YEV_ST_RUNNING,         // IN_RING (active, not cancelling)
                YEV_ST_CANCELING,    // IN_RING CANCELING

 */


/***************************************************************
 *              Constants
 ***************************************************************/
#define DEFAULT_ENTRIES 2400    /* 2400 is recommended for manage 1000 connections */

typedef enum  { // WARNING 16 bits only
    YEV_CONNECT_TYPE    = 0x01,
    YEV_ACCEPT_TYPE     = 0x02,
    YEV_READ_TYPE       = 0x04,
    YEV_WRITE_TYPE      = 0x08,
    YEV_TIMER_TYPE      = 0x10,
    YEV_POLL_TYPE       = 0x20,
    YEV_RECVMSG_TYPE    = 0x40,
    YEV_SENDMSG_TYPE    = 0x80,
    YEV_FSYNC_TYPE      = 0x100,
} yev_type_t;

typedef enum  { // WARNING 8 bits only, strings in yev_flag_s[]
    YEV_FLAG_TIMER_PERIODIC     = 0x01,
    YEV_FLAG_USE_TLS            = 0x02,
    YEV_FLAG_CONNECTED          = 0x04,     // user
    YEV_FLAG_ACCEPT_DUP         = 0x08,
    YEV_FLAG_ACCEPT_DUP2        = 0x10,
    YEV_FLAG_DATASYNC           = 0x20,     // user, for yev_create_fsync_event()
} yev_flag_t;

typedef enum  {
    YEV_ST_IDLE = 0,        // not in ring, ready for more operations
    YEV_ST_RUNNING,         // IN_RING (active, not cancelling)
    YEV_ST_CANCELING,       // IN_RING CANCELING
    YEV_ST_STOPPED,         // not inn ring, ready for die
} yev_state_t;

/***************************************************************
 *              Structures
 ***************************************************************/
typedef void *yev_loop_h;

typedef struct yev_event_s yev_event_t;
typedef yev_event_t *yev_event_h;

typedef struct {
    struct sockaddr_storage addr;   // IPv4 or IPv6 (up to 7.25.4 a struct sockaddr: IPv4 only)
    socklen_t addrlen;
    int ai_family;              // default: AF_UNSPEC,  Allow IPv4 or IPv6
    int ai_flags;               // default: AI_V4MAPPED | AI_ADDRCONFIG
    char *unresolved_url;       // YEV_CONNECT_TYPE: url of the last lookup that failed (its WARNING is logged)
} sock_info_t;

typedef int (*yev_callback_t)(
    yev_event_h event
);

struct yev_event_s {
    yev_loop_h yev_loop;
    uint16_t type;          // yev_type_t
    uint8_t flag;           // yev_flag_t
    uint8_t state;          // yev_state_t
    int fd;
    uint64_t timer_bf;      // expirations read from the timerfd, 0 while the read waits
    gbuffer_t *gbuf;
    hgobj gobj;             // If yev_loop→yuno is null, it can be used as a generic user data pointer
    yev_callback_t callback; // if return -1 the loop in yev_loop_run will break;
    void *user_data;
    int result;             // In YEV_ACCEPT_TYPE event it has the socket of cli_srv

    sock_info_t *sock_info; // Used in YEV_ACCEPT_TYPE,YEV_CONNECT_TYPE,YEV_RECVMSG_TYPE types
    int dup_idx;            // Duplicate events with the same fd
    unsigned poll_mask;     // Used in POLL
    struct msghdr *msghdr;  // Used in YEV_RECVMSG_TYPE,YEV_SENDMSG_TYPE types
    struct iovec iov;       // Used in YEV_RECVMSG_TYPE,YEV_SENDMSG_TYPE types

    int in_flight;             // # of submitted SQEs whose CQE has not been reaped yet
    uint8_t destroy_requested; // set when destroyed while in-flight; free is deferred to callback_cqe
    uint8_t in_dispatch;       // set while callback_cqe is dispatching this event's callback / re-arm
    uint8_t gbuf_release_pending; // stopped with its operation in the kernel: the gbuffer is
                                  // released at the last completion of the event, not at the stop
    uint8_t timer_expired_before_rearm; // a timer started again while it ran had expired: its
                               // completion is still to come, and it is not of the new time
    uint8_t zc_notif_pending;  // a zero-copy send had its result (IORING_CQE_F_MORE) and not yet
                               // its notification: the kernel may still read the gbuffer
    yev_event_t *dying_prev;   // destroyed with completions still to come: in the list of
    yev_event_t *dying_next;   // the loop, which frees it (callback_cqe, yev_loop_destroy)
};

typedef int (*yev_protocol_fill_hints_fn_t)( // fill hints according the schema
    const char *schema,
    struct addrinfo *hints,
    int *secure // fill true if needs TLS
);

/***************************************************************
 *              Data
 ***************************************************************/

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int yev_loop_create(
    hgobj yuno,
    unsigned entries,
    int keep_alive,
    yev_callback_t callback, // if return -1 the loop in yev_loop_run will break;
                             // if the callback in another function is NULL then this callback will be used.
    yev_loop_h *yev_loop
);
PUBLIC void yev_loop_destroy(yev_loop_h yev_loop);

PUBLIC int yev_loop_run(yev_loop_h yev_loop, int timeout_in_seconds);
PUBLIC int yev_loop_run_once(yev_loop_h yev_loop);
PUBLIC int yev_loop_stop(yev_loop_h yev_loop);
PUBLIC void yev_loop_reset_running(yev_loop_h yev_loop);

static inline BOOL yev_event_is_stopping(yev_event_h yev_event)
{
    return (yev_event->state==YEV_ST_CANCELING)?TRUE:FALSE;
}

static inline BOOL yev_event_is_stopped(yev_event_h yev_event)
{
    return (yev_event->state==YEV_ST_STOPPED)?TRUE:FALSE;
}

static inline BOOL yev_event_is_running(yev_event_h yev_event)
{
    return (yev_event->state==YEV_ST_RUNNING)?TRUE:FALSE;
}

static inline BOOL yev_event_is_idle(yev_event_h yev_event)
{
    return (yev_event->state==YEV_ST_IDLE)?TRUE:FALSE;
}

PUBLIC int yev_protocol_set_protocol_fill_hints_fn( // Set your own table of protocols
    yev_protocol_fill_hints_fn_t yev_protocol_fill_hints_fn
);

PUBLIC const char *yev_get_state_name(yev_event_h yev_event);

/*
 *  A completion of `yev_event` the kernel has posted and the loop has not
 *  delivered yet (it is in the completion ring, behind the one being
 *  delivered): 1 and its result in `*result` (a read: the bytes it took),
 *  0 if there is none, -1 if it cannot be known (completions overflowed
 *  the ring and wait in the kernel).
 *  Not from the event's own callback: the completion being delivered is
 *  still in the ring then (the loop marks it seen after the callback), and
 *  it would be found as a waiting one. Only the ring is looked at, not the
 *  completions the loop keeps aside to deliver later (kept_cqes).
 */
PUBLIC int yev_get_waiting_completion(yev_event_h yev_event, int *result);

PUBLIC int yev_set_gbuffer( // only for yev_create_read_event() and yev_create_write_event()
                            // you can set the same gbuffer without warning.
                            // you get a warning if overwritten the current gbuf,
                            // but it's set and the old removed.
    yev_event_h yev_event,
    gbuffer_t *gbuf // WARNING if there is previous gbuffer it will be free
                    // if NULL reset the current gbuf
);

static inline gbuffer_t *yev_get_gbuf(yev_event_h yev_event)
{
    return yev_event->gbuf;
}

static inline sock_info_t *yev_get_sock_info(yev_event_h yev_event)
{
    return yev_event->sock_info;
}

static inline PUBLIC int yev_get_fd(yev_event_h yev_event)
{
    return yev_event->fd;
}

static inline void yev_set_fd( // only for yev_create_read_event(), yev_create_write_event(), yev_create_poll_event(), yev_create_fsync_event()
    yev_event_h yev_event,
    int fd
) {
    yev_event->fd = fd;
}

static inline void yev_set_flag(
    yev_event_h yev_event,
    yev_flag_t flag,
    BOOL set
){
    if(set) {
        yev_event->flag |= flag;
    } else {
        yev_event->flag &= ~flag;
    }
}

static inline yev_type_t yev_get_type(yev_event_h yev_event)
{
    return yev_event->type;
}

static inline yev_callback_t yev_get_callback(yev_event_h yev_event)
{
    return yev_event->callback;
}

static inline yev_loop_h yev_get_loop(yev_event_h yev_event)
{
    return yev_event->yev_loop;
}

static inline yev_flag_t yev_get_flag(yev_event_h yev_event)
{
    return yev_event->flag;
}

static inline yev_state_t yev_get_state(yev_event_h yev_event)
{
    return yev_event->state;
}

static inline int yev_get_result(yev_event_h yev_event)
{
    return yev_event->result;
}

static inline int yev_get_dup_idx(yev_event_h yev_event)
{
    return yev_event->dup_idx;
}

static inline hgobj yev_get_gobj(yev_event_h yev_event)
{
    return yev_event->gobj;
}

PUBLIC hgobj yev_get_yuno(yev_loop_h yev_loop);
PUBLIC unsigned yev_get_loop_entries(yev_loop_h yev_loop); // of the ring that the loop has: less than the asked if there was no memory

static inline int yev_set_user_data(
    yev_event_h yev_event,
    void *user_data
)
{
    yev_event->user_data = user_data;
    return 0;
}

static inline void * yev_get_user_data(yev_event_h yev_event)
{
    return yev_event->user_data;
}

/*
 *  To start a timer event, don't use this yev_start_event(), use yev_start_timer_event().
 */
PUBLIC int yev_start_event(
    yev_event_h yev_event
);
PUBLIC int yev_start_timer_event( // Create the handler fd for timer if not exist
    yev_event_h yev_event,
    time_t timeout_ms,  // 1 or more: 0 or less is refused, stop a timer with yev_stop_event()
    BOOL periodic
);

/*
 *  A timer can be started again in idle, stopped or running. Running, the new
 *  time replaces the old one, counted from the call: the callback never comes
 *  for the old time, not even when that time was already over.
 */
PUBLIC int yev_stop_event(yev_event_h yev_event); // IDEMPOTENT close fd (timer, connect)


/*
 *  In `timer`, `accept` and `connect` events, the socket (the fd the event
 *  created) will be closed. The `read`, `write`, `recvmsg`, `sendmsg` and
 *  `poll` events do NOT own their fd: it is the caller's, and it stays open.
 */
PUBLIC void yev_destroy_event(yev_event_h yev_event);

PUBLIC yev_event_h yev_create_timer_event(
    yev_loop_h yev_loop,
    yev_callback_t callback, // if return -1 the loop in yev_loop_run will break;
    hgobj gobj
);

PUBLIC yev_event_h yev_create_connect_event( // create the socket to connect in yev_event->fd
    yev_loop_h yev_loop,
    yev_callback_t callback, // if return -1 the loop in yev_loop_run will break;
    const char *dst_url,
    const char *src_url,    /* local bind: "host:port", "[ipv6]:port" or "schema://host:port" */
    int ai_family,          /* default: AF_UNSPEC, Allow IPv4 or IPv6  (AF_INET AF_INET6) */
    int ai_flags,           /* default: AI_V4MAPPED | AI_ADDRCONFIG */
    hgobj gobj
);

PUBLIC int yev_rearm_connect_event( // re-create the socket to connect in yev_event->fd
                                    // If fd already set, let it and return
                                    // To recreate fd, previously close it and set -1
    yev_event_h yev_event,
    const char *dst_url,
    const char *src_url,    /* local bind: "host:port", "[ipv6]:port" or "schema://host:port" */
    int ai_family,          /* default: AF_UNSPEC, Allow IPv4 or IPv6  (AF_INET AF_INET6) */
    int ai_flags            /* default: AI_V4MAPPED | AI_ADDRCONFIG */
);

/*
 *  NULL on failure, with errno set to the errno of the socket(), bind() or
 *  listen() that failed, or to 0 when it failed elsewhere (the url, the
 *  resolution). EADDRINUSE, the address taken, is logged as a WARNING and
 *  every other failure as an ERROR: whether a taken address is an error is
 *  the caller's to say (C_TCP_S listens again for `listen_retry_msec`).
 */
PUBLIC yev_event_h yev_create_accept_event( // create the socket listening in yev_event->fd
    yev_loop_h yev_loop,
    yev_callback_t callback, // if return -1 the loop in yev_loop_run will break;
    const char *listen_url,
    int backlog,            /* queue of pending connections for socket listening */
    BOOL shared,            /* open socket as shared */
    int ai_family,          /* default: AF_UNSPEC, Allow IPv4 or IPv6  (AF_INET AF_INET6) */
    int ai_flags,           /* default: AI_V4MAPPED | AI_ADDRCONFIG */
    hgobj gobj
);

PUBLIC yev_event_h yev_dup_accept_event( // Create a duplicate of accept events using the socket of yev_server_accept (created with yev_create_accept_event()). It's managed in callback of the same yev_create_accept_event(). It needs 'child_tree_filter'.
    yev_event_h yev_server_accept,
    int dup_idx,
    hgobj gobj
);

PUBLIC yev_event_h yev_dup2_accept_event( // Create a duplicate of accept events using the listen socket (created with yev_create_accept_event()), but managed in another callback of another child (usually C_TCP) gobj
    yev_loop_h yev_loop,
    yev_callback_t callback, // if return -1 the loop in yev_loop_run will break;
    int fd_listen,
    hgobj gobj
);

PUBLIC yev_event_h yev_create_poll_event( // create a poll event of yev_event->fd
    yev_loop_h yev_loop,
    yev_callback_t callback, // if return -1 the loop in yev_loop_run will break;
    hgobj gobj,
    int fd,
    unsigned poll_mask
);

/*
 *  Ask the kernel to write to its disk what the file (or the directory) of
 *  `fd` has: an fsync() that does not block the loop. The callback gets the
 *  event IDLE with the result 0 when it is on the disk, or STOPPED with
 *  -errno. With the flag YEV_FLAG_DATASYNC it is an fdatasync().
 *
 *  The event does not own `fd`. It serves one file after another: set the
 *  next one with yev_set_fd() in the callback, and start it again.
 *
 *  A stop does not interrupt an fsync that the kernel has begun: the
 *  callback gets the event STOPPED and the write goes on. The caller may
 *  close `fd` after the stop, the kernel holds the file.
 */
PUBLIC yev_event_h yev_create_fsync_event( // create a fsync event of yev_event->fd
    yev_loop_h yev_loop,
    yev_callback_t callback, // if return -1 the loop in yev_loop_run will break;
    hgobj gobj,
    int fd
);

PUBLIC yev_event_h yev_create_read_event(
    yev_loop_h yev_loop,
    yev_callback_t callback, // if return -1 the loop in yev_loop_run will break;
    hgobj gobj,
    int fd,
    gbuffer_t *gbuf
);
PUBLIC yev_event_h yev_create_write_event(
    yev_loop_h yev_loop,
    yev_callback_t callback, // if return -1 the loop in yev_loop_run will break;
    hgobj gobj,
    int fd,
    gbuffer_t *gbuf
);

PUBLIC yev_event_h yev_create_recvmsg_event(
    yev_loop_h yev_loop,
    yev_callback_t callback, // if return -1 the loop in yev_loop_run will break;
    hgobj gobj,
    int fd,
    gbuffer_t *gbuf
);
PUBLIC yev_event_h yev_create_sendmsg_event(
    yev_loop_h yev_loop,
    yev_callback_t callback, // if return -1 the loop in yev_loop_run will break;
    hgobj gobj,
    int fd,
    gbuffer_t *gbuf,
    const struct sockaddr *dst_addr, // not copied: it must live as long as the event
    socklen_t dst_addrlen   // sizeof(struct sockaddr_in) or sizeof(struct sockaddr_in6)
);

PUBLIC const char *yev_event_type_name(yev_event_h yev_event);
PUBLIC const char **yev_flag_strings(void);

#ifdef __cplusplus
}
#endif
