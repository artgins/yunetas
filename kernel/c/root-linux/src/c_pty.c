/***********************************************************************
 *          C_PTY.C
 *          Pty GClass.
 *
 *          Pseudoterminal uv-mixin.
 *
 *          Flow control of the host: `rx_paused`, as C_TCP's. Written
 *          TRUE, no more reads of the terminal are started: the read in
 *          flight still ends and publishes its EV_TTY_DATA, and then the
 *          terminal's buffer fills and the process writing to it blocks
 *          (as behind an ssh that does not read). Written FALSE, the read
 *          held by the pause starts again; a resume while a read is in
 *          flight starts nothing. A stop while paused ends at once. Up to
 *          7.30.26 a C_PTY read as fast as its process wrote, and a host
 *          that could not send the output on as fast had to keep it all.
 *
 *          Code inspired in the project: https://github.com/tsl0922/ttyd
 *          Copyright (c) 2016 Shuanglei Tao <tsl0922@gmail.com>
 *          MIT License (see THIRD-PARTY-NOTICES)
 *
 *          Copyright (c) 2021 Niyamaka.
 *          Copyright (c) 2025-2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <limits.h>
#include <pty.h>
#include <errno.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <fcntl.h>

#include <yev_loop.h>
#include <g_ev_kernel.h>
#include <g_st_kernel.h>
#include "c_yuno.h"
#include "c_pty.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/

/***************************************************************************
 *              Structures
 ***************************************************************************/

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE void kill_child(hgobj gobj);
PRIVATE int fd_duplicate(int fd);
PRIVATE int on_read_cb(hgobj gobj, gbuffer_t *gbuf);
PRIVATE int yev_callback(yev_event_h yev_event);
PRIVATE void try_to_stop_yevents(hgobj gobj);  // IDEMPOTENT
PRIVATE void try_more_writes(hgobj gobj);
PRIVATE char *resolve_process_path(hgobj gobj, const char *process);


/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/

/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type------------name--------------------flag--------default-description---------- */
SDATA (DTP_STRING,      "process",              SDF_RD,     "bash", "Process to execute in pseudo terminal"),
SDATA (DTP_INTEGER,     "rows",                 SDF_RD,     "24",   "Rows"),
SDATA (DTP_INTEGER,     "cols",                 SDF_RD,     "80",   "Columns"),
SDATA (DTP_STRING,      "cwd",                  SDF_RD,     "",     "Current work directory"),
SDATA (DTP_INTEGER,     "max_tx_queue",         SDF_WR,     "0",    "Maximum messages in tx queue. Default is 0: no limit."),
SDATA (DTP_BOOLEAN,     "rx_paused",            SDF_WR|SDF_STATS,"FALSE","Flow control of the host. TRUE: no more reads of the terminal are started (the read in flight still ends and publishes its data), so the process writing to it blocks when the terminal's buffer is full. FALSE: the read held by the pause starts again. A host that sends the output on pauses while its transport has too much to send, and resumes when it drains"),
SDATA (DTP_POINTER,     "user_data",            0,          0,      "user data"),
SDATA (DTP_POINTER,     "user_data2",           0,          0,      "more user data"),
SDATA (DTP_POINTER,     "subscriber",           0,          0,      "subscriber of output-events. If it's null then subscriber is the parent."),
SDATA_END()
};

/*---------------------------------------------*
 *      GClass trace levels
 *---------------------------------------------*/
enum {
    TRACE_TRAFFIC           = 0x0001,
};
PRIVATE const trace_level_t s_user_trace_level[16] = {
{"traffic",             "Trace dump traffic"},
{0, 0},
};


/*---------------------------------------------*
 *              Private data
 *---------------------------------------------*/
#define BFINPUT_SIZE (2*1024)

typedef struct _PRIVATE_DATA {
    int rows;
    int cols;
    char *argv[2]; // HACK Command or process (by the moment) without arguments

    int uv_in;   // Duplicated fd of master_fd, use for put data into terminal
    int uv_out;  // Duplicated fd of master_fd, use for get the output of the terminal

    yev_event_h yev_reading;
    BOOL rx_paused;
    yev_event_h yev_writing;    // the write in flight, one at a time
    BOOL *publishing_data;  // inside the EV_TTY_DATA of a read: a stop ends after it, a destroy sets it FALSE

    int master_fd;    // file descriptor of pseudoterminal
    int pid;    // child pid

    dl_list_t dl_tx;
    gbuffer_t *gbuf_txing;
    json_int_t max_tx_queue;
    int tx_in_progress;
    json_int_t txMsgs;

    char slave_name[NAME_MAX+1];
    char bfinput[BFINPUT_SIZE];
} PRIVATE_DATA;





            /******************************
             *      Framework Methods
             ******************************/




/***************************************************************************
 *  Resolve the 'process' attribute to a trusted absolute path before exec.
 *
 *  The 'process' value is remote-controlled (set by the authz-gated
 *  'open-console' command in the embedder). To stop a planted $PATH entry
 *  from hijacking a benign name and to forbid arbitrary PATH-relative
 *  binaries, we never let exec consult the inherited $PATH:
 *    - an absolute path is accepted only if it is executable,
 *    - a relative name is resolved against a fixed list of trusted system
 *      directories (not getenv("PATH")),
 *    - anything else fails closed (returns empty argv[0] -> tty_empty, no exec).
 ***************************************************************************/
PRIVATE char *resolve_process_path(hgobj gobj, const char *process)
{
    static const char *trusted_dirs[] = {
        "/bin", "/usr/bin", "/sbin", "/usr/sbin", "/usr/local/bin", 0
    };

    if(empty_string(process)) {
        return (char *)gbmem_strdup("");
    }

    if(process[0] == '/') {
        if(access(process, X_OK) == 0) {
            return (char *)gbmem_strdup(process);
        }
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "process not executable, refusing to exec",
            "process",      "%s", process,
            NULL
        );
        return (char *)gbmem_strdup("");
    }

    if(strchr(process, '/') != NULL) {
        // PATH-relative-with-slash (e.g. "./x", "sub/x"): reject, fail closed.
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "process must be absolute or a bare name, refusing to exec",
            "process",      "%s", process,
            NULL
        );
        return (char *)gbmem_strdup("");
    }

    for(int i = 0; trusted_dirs[i] != 0; i++) {
        char candidate[PATH_MAX];
        int n = snprintf(candidate, sizeof(candidate), "%s/%s", trusted_dirs[i], process);
        if(n <= 0 || n >= (int)sizeof(candidate)) {
            continue;
        }
        if(access(candidate, X_OK) == 0) {
            return (char *)gbmem_strdup(candidate);
        }
    }

    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PARAMETER,
        "msg",          "%s", "process not found in trusted dirs, refusing to exec",
        "process",      "%s", process,
        NULL
    );
    return (char *)gbmem_strdup("");
}


/***************************************************************************
 *      Framework Method create
 ***************************************************************************/
PRIVATE void mt_create(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *process = gobj_read_str_attr(gobj, "process");
    priv->argv[0] = resolve_process_path(gobj, process);
    priv->argv[1] = 0;

    dl_init(&priv->dl_tx, gobj);
    priv->master_fd = -1;
    priv->uv_in = -1;
    priv->uv_out = -1;

    /*
     *  Do copy of heavy used parameters, for quick access.
     *  HACK The writable attributes must be repeated in mt_writing method.
     */
    SET_PRIV(rows,          gobj_read_integer_attr)
    SET_PRIV(cols,          gobj_read_integer_attr)
    SET_PRIV(max_tx_queue,  gobj_read_integer_attr)
    SET_PRIV(rx_paused,     gobj_read_bool_attr)

    /*
     *  CHILD subscription model
     */
    hgobj subscriber = (hgobj)gobj_read_pointer_attr(gobj, "subscriber");
    if(!subscriber) {
        subscriber = gobj_parent(gobj);
    }
    gobj_subscribe_event(gobj, NULL, NULL, subscriber);

}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->publishing_data) {
        *priv->publishing_data = FALSE; // destroyed inside its EV_TTY_DATA: its read must not go on
    }

    GBUFFER_DECREF(priv->gbuf_txing)
    dl_flush(&priv->dl_tx, (fnfree)gbuffer_decref);

    /*
     *  Destroyed before its stop ended (ST_WAIT_STOPPED): the write in
     *  flight is freed by the loop when its completion comes, with no
     *  callback, and the child does not outlive its terminal
     */
    if(priv->yev_writing) {
        if(!yev_event_is_stopped(priv->yev_writing)) {
            yev_stop_event(priv->yev_writing);
        }
        EXEC_AND_RESET(yev_destroy_event, priv->yev_writing)
    }
    EXEC_AND_RESET(yev_destroy_event, priv->yev_reading)
    kill_child(gobj);

    GBMEM_FREE(priv->argv[0]);
}

/***************************************************************************
 *      Framework Method writing
 ***************************************************************************/
PRIVATE void mt_writing(hgobj gobj, const char *path)
{
     PRIVATE_DATA *priv = gobj_priv_data(gobj);

     IF_EQ_SET_PRIV(max_tx_queue,   gobj_read_integer_attr)
     ELIF_EQ_SET_PRIV(rx_paused,    gobj_read_bool_attr)
        if(!priv->rx_paused && priv->yev_reading && priv->uv_out != -1 &&
                yev_event_is_idle(priv->yev_reading)) {
            gbuffer_clear(yev_get_gbuf(priv->yev_reading));
            yev_start_event(priv->yev_reading);     // the read held by the pause
        }
     END_EQ_SET_PRIV()
}

/***************************************************************************
 *      Framework Method start
 ***************************************************************************/
PRIVATE int mt_start(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int master, pid;

    if(priv->master_fd != -1) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "master_fd terminal ALREADY open",
            NULL
        );
        return -1;
    }

    BOOL tty_empty = (empty_string(priv->argv[0]))?TRUE:FALSE;

    struct winsize size = {
        priv->rows,
        priv->cols,
        0,
        0
    };
    pid = forkpty(&master, priv->slave_name, NULL, &size);
    if (pid < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "forkpty() FAILED",
            "errno",        "%d", errno,
            "strerror",     "%s", strerror(errno),
            NULL
        );
        return -1;

    } else if (pid == 0) {
        // Child
        setsid();

        putenv("TERM=linux");

        const char *cwd = gobj_read_str_attr(gobj, "cwd");
        if(!empty_string(cwd)) {
            int x = chdir(cwd);
            if(x) {} // avoid warning
        }

        if(!tty_empty) {
            /*
             *  The command of the console starts with no signal blocked,
             *  every signal at its default and no fd of the yuno: up to
             *  7.29.3 the shell had the yuno's signalfd set blocked (a
             *  ctrl+c did nothing) and every fd of the yuno without
             *  O_CLOEXEC. _exit(), not exit(): this is a copy of the yuno.
             */
            clean_child_before_exec(-1);
            int ret = execv(priv->argv[0], priv->argv);
            if(ret < 0) {
                print_error(0, "forkpty() FAILED: %s", strerror(errno));
            }
            _exit(0); // Child will die after exit of execute command
        } else {
            print_error(0, "🙋 exit master_fd, tty empty");
            _exit(0); // Child will die after receive signal
        }
    }

    set_nonblocking(master);
    set_cloexec(master);

    if(1) {
        priv->uv_in = fd_duplicate(master);
        if(priv->uv_in < 0) {
           gobj_log_error(gobj, 0,
               "function",     "%s", __FUNCTION__,
               "msgset",       "%s", MSGSET_SYSTEM,
               "msg",          "%s", "fd_duplicate() FAILED",
               "errno",        "%d", errno,
               "strerror",     "%s", strerror(errno),
               NULL
           );
           close(master);
           kill(pid, SIGKILL);
           waitpid(pid, NULL, 0);
           return -1;
       }
    }

    if(1) {
        priv->uv_out = fd_duplicate(master);
        if(priv->uv_out < 0) {
           gobj_log_error(gobj, 0,
               "function",     "%s", __FUNCTION__,
               "msgset",       "%s", MSGSET_SYSTEM,
               "msg",          "%s", "fd_duplicate() FAILED",
               "errno",        "%d", errno,
               "strerror",     "%s", strerror(errno),
               NULL
           );
           close(master);
           kill(pid, SIGKILL);
           waitpid(pid, NULL, 0);
           return -1;
       }
    }

    priv->master_fd = master;     // file descriptor of pseudoterminal
    priv->pid = pid;        // child pid

    if(priv->uv_out != -1) {
        /*-------------------------------*
         *      Setup reading event
         *-------------------------------*/
        json_int_t rx_buffer_size = 1024;
        if(!priv->yev_reading) {
            priv->yev_reading = yev_create_read_event(
                yuno_event_loop(),
                yev_callback,
                gobj,
                priv->uv_out,
                gbuffer_create(rx_buffer_size, rx_buffer_size)
            );
        }

        if(priv->yev_reading) {
            yev_set_fd(priv->yev_reading, priv->uv_out);

            if(!yev_get_gbuf(priv->yev_reading)) {
                yev_set_gbuffer(
                    priv->yev_reading,
                    gbuffer_create(rx_buffer_size, rx_buffer_size)
                );
            } else {
                gbuffer_clear(yev_get_gbuf(priv->yev_reading));
            }

            if(!priv->rx_paused) {
                yev_start_event(priv->yev_reading);   // paused: started by the resume (mt_writing)
            }
        }
    }

    json_t *kw_on_open = json_pack("{s:s, s:s, s:s, s:s, s:s, s:i, s:i, s:i}",
        "name", gobj_name(gobj),
        "process", priv->argv[0],
        "uuid", node_uuid(),
        "slave_name", priv->slave_name,
        "cwd", gobj_read_str_attr(gobj, "cwd"),
        "fd", master,
        "rows", (int)priv->rows,
        "cols", (int)priv->cols
    );
    gobj_publish_event(gobj, EV_TTY_OPEN, kw_on_open);

    return 0;
}

/***************************************************************************
 *      Framework Method stop
 ***************************************************************************/
PRIVATE int mt_stop(hgobj gobj)
{
    try_to_stop_yevents(gobj);

    return 0;
}




            /***************************
             *      Local Methods
             ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int yev_callback(yev_event_h yev_event)
{
    hgobj gobj = yev_get_gobj(yev_event);
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!yev_event) {
        /*
         *  It's the timeout
         */
        return 0;
    }

    uint32_t trace_level = gobj_trace_level(gobj);
    int trace = trace_level & TRACE_URING;
    if(trace) {
        json_t *jn_flags = bits2jn_strlist(yev_flag_strings(), yev_get_flag(yev_event));
        gobj_log_debug(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_YEV_LOOP,
            "msg",          "%s", "yev callback",
            "msg2",         "%s", "🌐🌐💥 yev callback",
            "event type",   "%s", yev_event_type_name(yev_event),
            "state",        "%s", yev_get_state_name(yev_event),
            "result",       "%d", yev_get_result(yev_event),
            "sres",         "%s", (yev_get_result(yev_event)<0)? strerror(-yev_get_result(yev_event)):"",
            "flag",         "%j", jn_flags,
            "p",            "%p", yev_event,
            "fd",           "%d", yev_get_fd(yev_event),
            "gbuffer",      "%p", yev_get_gbuf(yev_event),
            NULL
        );
        json_decref(jn_flags);
    }

    yev_state_t yev_state = yev_get_state(yev_event);

    switch(yev_get_type(yev_event)) {
        case YEV_READ_TYPE:
            {
                if(yev_state == YEV_ST_IDLE) {
                    /*
                     *  yev_get_gbuf(yev_event) can be null if yev_stop_event() was called
                     */
                    BOOL alive = TRUE;

                    priv->publishing_data = &alive;
                    int ret = on_read_cb(gobj, yev_get_gbuf(yev_event));
                    if(!alive) {
                        break;  // destroyed inside its EV_TTY_DATA
                    }
                    priv->publishing_data = NULL;

                    if(gobj_current_state(gobj) == ST_WAIT_STOPPED) {
                        try_to_stop_yevents(gobj);  // a volatil gobj is gone
                        break;
                    }

                    /*
                     *  Clear buffer, re-arm read
                     *  Check ret is 0 because the EV_RX_DATA could provoke
                     *      stop or destroy of gobj
                     *      or order to disconnect (EV_DROP)
                     *  If try_to_stop_yevents() has been called (mt_stop, EV_DROP,...)
                     *      this event will be in stopped state.
                     *  If it's in idle then re-arm
                     */
                    if(ret == 0 && yev_event_is_idle(yev_event) && !priv->rx_paused) {
                        gbuffer_clear(yev_get_gbuf(yev_event));
                        yev_start_event(yev_event);
                    }

                } else {
                    if(trace) {
                        gobj_log_debug(gobj, 0,
                            "function",     "%s", __FUNCTION__,
                            "msgset",       "%s", MSGSET_CONNECT_DISCONNECT,
                            "msg",          "%s", "read FAILED",
                            "errno",        "%d", -yev_get_result(yev_event),
                            "strerror",     "%s", strerror(-yev_get_result(yev_event)),
                            "p",            "%p", yev_event,
                            "fd",           "%d", yev_get_fd(yev_event),
                            NULL
                        );
                    }
                    try_to_stop_yevents(gobj);
                }
            }
            break;

        case YEV_WRITE_TYPE:
            {
                priv->tx_in_progress--;

                if(yev_state == YEV_ST_IDLE) {
                    if(gobj_is_running(gobj)) {
                        /*
                         *  See if all data was transmitted
                         */
                        if(gbuffer_leftbytes(yev_get_gbuf(yev_event)) > 0) {
                            if(trace_level & TRACE_MACHINE) {
                                trace_machine("🔄🍄🍄mach(%s%s^%s), st: %s transmit PENDING data %ld",
                                    !gobj_is_running(gobj)?"!!":"",
                                    gobj_gclass_name(gobj), gobj_name(gobj),
                                    gobj_current_state(gobj),
                                    (long)gbuffer_leftbytes(yev_get_gbuf(yev_event))
                                );
                            }

                            priv->tx_in_progress++;
                            yev_start_event(yev_event);
                            break;
                        }

                        EXEC_AND_RESET(yev_destroy_event, priv->yev_writing)
                        try_more_writes(gobj);
                    } else {
                        EXEC_AND_RESET(yev_destroy_event, priv->yev_writing)
                        try_to_stop_yevents(gobj);
                    }

                } else {
                    /*
                     *  Disconnected
                     */
                    gobj_log_set_last_message("%s", strerror(-yev_get_result(yev_event)));

                    if(trace) {
                        gobj_log_debug(gobj, 0,
                            "function",     "%s", __FUNCTION__,
                            "msgset",       "%s", MSGSET_CONNECT_DISCONNECT,
                            "msg",          "%s", "write FAILED",
                            "errno",        "%d", -yev_get_result(yev_event),
                            "strerror",     "%s", strerror(-yev_get_result(yev_event)),
                            "p",            "%p", yev_event,
                            "fd",           "%d", yev_get_fd(yev_event),
                            NULL
                        );
                    }

                    EXEC_AND_RESET(yev_destroy_event, priv->yev_writing)
                    try_to_stop_yevents(gobj);
                }

            }
            break;

        default:
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "TCP: event type NOT IMPLEMENTED",
                "msg2",         "%s", "🌐TCP: event type NOT IMPLEMENTED",
                "url",          "%s", gobj_read_str_attr(gobj, "url"),
                "remote-addr",  "%s", gobj_read_str_attr(gobj, "peername"),
                "local-addr",   "%s", gobj_read_str_attr(gobj, "sockname"),
                "event_type",   "%s", yev_event_type_name(yev_event),
                "p",            "%p", yev_event,
                NULL
            );
            break;
    }

    return 0;
}

/***************************************************************************
 *  Stop all events, is someone is running go to WAIT_STOPPED else STOPPED
 *  IMPORTANT this is the only place to set ST_WAIT_STOPPED state
 ***************************************************************************/
PRIVATE void try_to_stop_yevents(hgobj gobj)  // IDEMPOTENT
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    BOOL to_wait_stopped = FALSE;

    if(gobj_current_state(gobj)==ST_STOPPED) {
        return;
    }

    uint32_t trace_level = gobj_trace_level(gobj);
    if(trace_level & TRACE_URING) {
        gobj_log_debug(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_YEV_LOOP,
            "msg",          "%s", "try_to_stop_yevents",
            "msg2",         "%s", "🟥🟥 try_to_stop_yevents",
            "gobj_",        "%s", gobj?gobj_short_name(gobj):"",
            NULL
        );
    }

    if(priv->master_fd != -1) {
        close(priv->master_fd);
        priv->master_fd = -1;
    }
    if(priv->uv_in != -1) {
        close(priv->uv_in);
        priv->uv_in = -1;
    }
    if(priv->uv_out != -1) {
        close(priv->uv_out);
        priv->uv_out = -1;
    }

    if(priv->tx_in_progress > 0 || priv->publishing_data) {
        to_wait_stopped = TRUE;
    }

    if(priv->yev_reading) {
        if(!yev_event_is_stopped(priv->yev_reading)) {
            yev_stop_event(priv->yev_reading);
            if(!yev_event_is_stopped(priv->yev_reading)) {
                to_wait_stopped = TRUE;
            }
        }
    }

    if(to_wait_stopped) {
        gobj_change_state(gobj, ST_WAIT_STOPPED);
    } else {
        gobj_change_state(gobj, ST_STOPPED);
        json_t *kw_on_close = json_pack("{s:s, s:s, s:s, s:s}",
            "name", gobj_name(gobj),
            "process", priv->argv[0],
            "uuid", node_uuid(),
            "slave_name", priv->slave_name
        );
        gobj_publish_event(gobj, EV_TTY_CLOSE, kw_on_close);

        kill_child(gobj);

        if(gobj_is_volatil(gobj)) {
            if(gobj_is_running(gobj)) {
                gobj_stop(gobj);
            }
            gobj_destroy(gobj);  // auto-destroy
        } else {
            gobj_publish_event(gobj, EV_STOPPED, 0);
        }
    }
}

/***************************************************************************
 *  End the child of the terminal, if it lives
 ***************************************************************************/
PRIVATE void kill_child(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->pid > 0) {
        if(kill(priv->pid, 0) == 0) {
            kill(priv->pid, SIGKILL);
            waitpid(priv->pid, NULL, 0);
        }
        priv->pid = -1;
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int fd_duplicate(int fd)
{
    int fd_dup = dup(fd);
    if (fd_dup < 0) {
        return -1;
    }

    set_cloexec(fd_dup);

    return fd_dup;
}

/***************************************************************************
 *  on read callback
 ***************************************************************************/
PRIVATE int on_read_cb(hgobj gobj, gbuffer_t *gbuf)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    size_t nread = gbuffer_leftbytes(gbuf);
    char *base = gbuffer_cur_rd_pointer(gbuf);

    if(nread == 0) {
        // Yes, sometimes arrive with nread 0.
        return 0;
    }

    if(gobj_trace_level(gobj) & TRACE_TRAFFIC) {
        gobj_trace_dump(gobj,
            base,
            nread,
            "READ from PTY %s",
            gobj_short_name(gobj)
        );
    }

    gbuffer_t *gbuf_base64 = gbuffer_binary_to_base64(base, nread);
    if(!gbuf_base64) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MEMORY,
            "msg",          "%s", "gbuffer_binary_to_base64() FAILED",
            NULL
        );
        return -1;
    }

    json_t *kw = json_pack("{s:s, s:s, s:s, s:s}",
        "name", gobj_name(gobj),
        "process", priv->argv[0],
        "slave_name", priv->slave_name,
        "content64", gbuffer_cur_rd_pointer(gbuf_base64)
    );
    gobj_publish_event(gobj, EV_TTY_DATA, kw);
    gbuffer_decref(gbuf_base64);

    return 0;
}

/***************************************************************************
 *  Not used, on purpose (since 2025-09-26): a ^C, ^Z or ^\ written to the
 *  master is a signal already, sent by the line discipline (ISIG) to the
 *  foreground process group of the terminal, and a program in raw mode (an
 *  editor) wants the byte, which this took away to killpg() instead.
 *  Nor is a killpg() missing at the close: the close kills the child, as
 *  the C_PTY before v7 did, and when that session leader dies the kernel
 *  sends SIGHUP to the foreground group of its terminal. What the shell
 *  runs in the background is in groups of its own: it lives on (as nohup
 *  asks), and a killpg() of the child's group would not reach it either.
 ***************************************************************************/
// PRIVATE int tty_send_signal(hgobj gobj, int sig)
// {
//     PRIVATE_DATA *priv = gobj_priv_data(gobj);
//
// #ifdef TIOCSIG
//     if(ioctl(priv->master_fd, TIOCSIG, sig) == 0) {   /* pass value, not pointer */
//         return 0;
//     }
//     gobj_log_error(gobj, 0,
//         "function", "%s", __FUNCTION__,
//         "msgset",   "%s", MSGSET_SYSTEM,
//         "msg",      "%s", "TIOCSIG failed",
//         "errno",    "%d", errno,
//         "strerror", "%s", strerror(errno),
//         NULL
//     );
// #endif
//
//     pid_t pgid = 0;
//     if(ioctl(priv->master_fd, TIOCGPGRP, &pgid) == 0 && pgid > 0) {
//         if(killpg(pgid, sig) == 0) {
//             return 0;
//         }
//         gobj_log_error(gobj, 0,
//             "function", "%s", __FUNCTION__,
//             "msg",      "%s", "killpg failed",
//             "errno",    "%d", errno,
//             "strerror", "%s", strerror(errno),
//             "pgid",     "%d", (int)pgid,
//             NULL
//         );
//     }
//     return -1;
// }

/***************************************************************************
 *  Write data to pseudo terminal
 ***************************************************************************/
PRIVATE int write_data_to_pty(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gbuffer_t *gbuf = priv->gbuf_txing;

    size_t ln = gbuffer_chunk(gbuf);
    char *bf = gbuffer_cur_rd_pointer(gbuf);

    if(gobj_trace_level(gobj) & TRACE_TRAFFIC) {
        gobj_trace_dump(gobj,
            bf,
            ln,
            "WRITE to PTY %s",
            gobj_short_name(gobj)
        );
    }

    // if(ln > 0) {
    //     unsigned char c = (unsigned char)bf[0];
    //
    //     if(c == 0x03) {          /* ^C */
    //         tty_send_signal(gobj, SIGINT);
    //         try_more_writes(gobj);
    //         return 0;
    //     }
    //     if(c == 0x1A) {          /* ^Z */
    //         tty_send_signal(gobj, SIGTSTP);
    //         try_more_writes(gobj);
    //         return 0;
    //     }
    //     if(c == 0x1C) {          /* ^\ */
    //         tty_send_signal(gobj, SIGQUIT);
    //         try_more_writes(gobj);
    //         return 0;
    //     }
    // }

    priv->txMsgs++;

    /*
     *  Transmit
     */
    priv->yev_writing = yev_create_write_event(
        yuno_event_loop(),
        yev_callback,
        gobj,
        priv->uv_in,
        gbuffer_incref(gbuf)
    );

    priv->tx_in_progress++;
    yev_start_event(priv->yev_writing);

    return 0;
}

/***************************************************************************
 *  Try more writes
 ***************************************************************************/
PRIVATE void try_more_writes(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*
     *  Clear the current tx msg
     */
    GBUFFER_DECREF(priv->gbuf_txing)

    /*
     *  Get the next tx msg
     */
    gbuffer_t *gbuf_txing = dl_first(&priv->dl_tx);
    if(!gbuf_txing) {
        //
    } else {
        priv->gbuf_txing = gbuf_txing;
        dl_delete(&priv->dl_tx, gbuf_txing, 0);
        write_data_to_pty(gobj);
    }
}

/***************************************************************************
 *  Enqueue data
 ***************************************************************************/
PRIVATE int enqueue_write(hgobj gobj, gbuffer_t *gbuf)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    static int counter = 0;
    size_t size = dl_size(&priv->dl_tx);

    if(priv->max_tx_queue > 0 && size >= priv->max_tx_queue) {
        if((counter % priv->max_tx_queue)==0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "throw away pty tx message",
                "counter",      "%d", (int)counter,
                NULL
            );
        }
        counter++;
        gbuffer_t *gbuf_first = dl_first(&priv->dl_tx);
        dl_delete(&priv->dl_tx, gbuf_first, 0);
        gbuffer_decref(gbuf_first);
    }

    dl_add(&priv->dl_tx, gbuf);

    return 0;
}




            /***************************
             *      Actions
             ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_write_tty(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gbuffer_t *gbuf = (gbuffer_t *)(uintptr_t)kw_get_int(gobj, kw, "gbuffer", 0, TRUE);
    if(!gbuf) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "gbuffer NULL",
            NULL
        );
        KW_DECREF(kw)
        return -1;
    }

    if(!priv->gbuf_txing) {
        priv->gbuf_txing = gbuffer_incref(gbuf);
        write_data_to_pty(gobj);
    } else {
        enqueue_write(gobj, gbuffer_incref(gbuf));
    }

    KW_DECREF(kw);
    return 0;
}

/***********************************************************************
 *                          FSM
 ***********************************************************************/

/*---------------------------------------------*
 *          Global methods table
 *---------------------------------------------*/
PRIVATE const GMETHODS gmt = {
    .mt_create  = mt_create,
    .mt_destroy = mt_destroy,
    .mt_start   = mt_start,
    .mt_stop    = mt_stop,
    .mt_writing = mt_writing,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_PTY);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/

/***************************************************************************
 *          Create the GClass
 ***************************************************************************/
PRIVATE int create_gclass(gclass_name_t gclass_name)
{
    static hgclass __gclass__ = 0;
    if(__gclass__) {
        gobj_log_error(0, 0,
            "function", "%s", __FUNCTION__,
            "msgset",   "%s", MSGSET_INTERNAL,
            "msg",      "%s", "GClass ALREADY created",
            "gclass",   "%s", gclass_name,
            NULL
        );
        return -1;
    }

    /*----------------------------------------*
     *          Define States
     *----------------------------------------*/
    ev_action_t st_idle[] = {
        {EV_WRITE_TTY,  ac_write_tty,   0},
        {0,0,0}
    };

    ev_action_t st_wait_stopped[] = {
        {0,0,0}
    };

    ev_action_t st_stopped[] = {
        {0,0,0}
    };

    states_t states[] = {
        {ST_IDLE,               st_idle},
        {ST_WAIT_STOPPED,       st_wait_stopped},
        {ST_STOPPED,            st_stopped},
        {0,0}
    };

    /*------------------------*
     *      Events
     *------------------------*/
    event_type_t event_types[] = {
        /* Public outputs first (for quick search) */
        {EV_TTY_DATA,   EVF_PUBLIC_EVENT|EVF_OUTPUT_EVENT},
        {EV_TTY_OPEN,   EVF_PUBLIC_EVENT|EVF_OUTPUT_EVENT},
        {EV_TTY_CLOSE,  EVF_PUBLIC_EVENT|EVF_OUTPUT_EVENT},
        {EV_STOPPED,    EVF_OUTPUT_EVENT},  // a C_PTY that is not volatile, at its stop

        /* Entradas */
        {EV_WRITE_TTY,  0},

        {0,0}
    };

    /*----------------------------------------*
     *          Register GClass
     *----------------------------------------*/
    __gclass__ = gclass_create(
        gclass_name,
        event_types,
        states,
        &gmt,
        0,                  /* lmt (no hay métodos locales) */
        attrs_table,
        sizeof(PRIVATE_DATA),
        0,                  /* authz_table */
        0,                  /* command_table */
        s_user_trace_level,
        0                   /* gcflag */
    );
    if(!__gclass__) {
        // Error already logged
        return -1;
    }
    return 0;
}

/***************************************************************************
 *          Public access
 ***************************************************************************/
PUBLIC int register_c_pty(void)
{
    return create_gclass(C_PTY);
}
