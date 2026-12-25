/***********************************************************************
 *          C_UDP_S0.C
 *          GClass of UDP server level 0 uv-mixin.
 *
 *          Mixin uv-gobj
 *
 *          Copyright (c) 2014-2021 Niyamaka.
 *          Copyright (c) 2025-2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>
#include <time.h>
#include <errno.h>
#include <sys/socket.h>

#include <gobj.h>
#include <g_ev_kernel.h>
#include <g_st_kernel.h>
#include <helpers.h>
#include <yev_loop.h>
#include <ytls.h>
#include "c_yuno.h"
#include "c_timer.h"
#include "c_udp_s.h"
#include "msg_ievent.h"


/***************************************************************************
 *              Constants
 ***************************************************************************/
/*
 *  A refused datagram is said with a WARNING on the transition: the first
 *  one of a cause, then at most one each REFUSAL_WARN_MSEC, with the count
 *  of the ones dropped in between. The source of a datagram can be forged:
 *  a warning per datagram was a flood of the log. Timed on the monotonic
 *  clock (msectimer): a clock set back must not silence the warnings.
 */
#define REFUSAL_WARN_MSEC       60000

/*
 *  A listen that fails is tried again at each timeout of its C_TIMER, the
 *  wait doubling from RETRY_FIRST_MSEC up to RETRY_MAX_MSEC (listen_failed())
 */
#define RETRY_FIRST_MSEC        1000
#define RETRY_MAX_MSEC          60000

/*
 *  An address in use, with exitOnError: tried again each ADDR_IN_USE_RETRY_MSEC
 *  for `listen_retry_msec` before the yuno exits. A yuno killed and launched
 *  again at once finds its port held by the dead one for some milliseconds
 *  (its io_uring ring holds the socket after the process is gone), and a
 *  socket of 7.33.0 or before (SO_REUSEADDR) and one of now (SO_REUSEPORT)
 *  cannot be bound side by side: the first relaunch of a node on a new
 *  release met it.
 */
#define ADDR_IN_USE_RETRY_MSEC  200

typedef enum {
    REFUSAL_DENIED = 0,     // the peer is in denied_ips
    REFUSAL_NOT_ALLOWED,    // only_allowed_ips, and the peer is not in allowed_ips
    REFUSAL_CAUSES
} refusal_cause_t;

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE int yev_callback(yev_event_h yev_event);
PRIVATE int start_listening(hgobj gobj);
PRIVATE void say_health(hgobj gobj, const char *why, const char *detail);
PRIVATE int listen_failed(hgobj gobj, const char *msg, const char *msgset, int err, BOOL retry);
PRIVATE int udp_set_broadcast(int fd, int on);
// PRIVATE int send_data(hgobj gobj, gbuffer_t *gbuf);
PRIVATE void try_to_stop_yevents(hgobj gobj);  // IDEMPOTENT
PRIVATE void release_the_send(hgobj gobj, yev_event_h yev_write_event);
PRIVATE int reload_ytls_from_attrs(hgobj gobj);
PRIVATE json_t *cmd_help(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_reload_certs(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_view_cert(hgobj gobj, const char *cmd, json_t *kw, hgobj src);

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/

/*---------------------------------------------*
 *      Commands
 *---------------------------------------------*/
PRIVATE sdata_desc_t pm_help[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "cmd",          0,              0,          "command about you want help."),
SDATAPM (DTP_INTEGER,   "level",        0,              0,          "level=1: search in bottoms, level=2: search in all childs"),
SDATA_END()
};
PRIVATE const char *a_help[] = {"h", "?", 0};

PRIVATE sdata_desc_t pm_reload_certs[] = {
SDATA_END()
};
PRIVATE sdata_desc_t pm_view_cert[] = {
SDATA_END()
};

PRIVATE sdata_desc_t command_table[] = {
SDATACM(DTP_SCHEMA, "help",         a_help, pm_help,        cmd_help,         "Available commands or help about a command."),
SDATACM(DTP_SCHEMA, "reload-certs", 0, pm_reload_certs, cmd_reload_certs, "Reload TLS certificates from the 'crypto' attribute without dropping active connections"),
SDATACM(DTP_SCHEMA, "view-cert",    0, pm_view_cert,    cmd_view_cert,    "Show metadata of the currently loaded TLS server certificate (subject, issuer, not_before, not_after, serial, days_remaining) and the url it listens on"),
SDATA_END()
};

/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
SDATA (DTP_STRING,      "url",              SDF_RD,  0, "url of udp server"),
SDATA (DTP_STRING,      "lHost",            SDF_RD,  0, "Listening ip, got internally from url"),
SDATA (DTP_STRING,      "lPort",            SDF_RD,  0, "Listening port, got internally from url"),
SDATA (DTP_DICT,        "crypto",           SDF_WR|SDF_PERSIST, "{}", "Crypto config"),
SDATA (DTP_BOOLEAN,     "only_allowed_ips", SDF_WR|SDF_PERSIST, 0, "Only allowed ips"),
SDATA (DTP_BOOLEAN,     "trace_tls",        SDF_WR|SDF_PERSIST, 0, "Trace TLS"),
SDATA (DTP_BOOLEAN,     "use_ssl",          SDF_RD,  "FALSE", "Always FALSE: a secure url (udps://) is refused at the start, there is no DTLS"),
SDATA (DTP_BOOLEAN,     "exitOnError",      SDF_RD,  "1", "What a listen that fails does to the yuno (a bad url, udps://, a socket or its read that cannot be made, an address in use past listen_retry_msec). TRUE: the yuno exits with code 0, its watcher does not launch it again. FALSE: the server degrades, the yuno goes on: it does not listen, says it with ONE ERROR (listening), and tries again from 1 s up to each 60 s (a bad url only at a start). Set FALSE where the listener is secondary for the yuno"),
SDATA (DTP_INTEGER,     "listen_retry_msec", SDF_WR|SDF_PERSIST, "5000", "With exitOnError: how long a listen whose address is in use (EADDRINUSE) is tried again, each 200 ms, before the yuno exits. A yuno killed and launched at once finds its port held by the dead one for some milliseconds (its io_uring ring holds the socket), and a socket of 7.33.0 or before (SO_REUSEADDR) is not bound beside one of now (SO_REUSEPORT). 0: no retry"),
SDATA (DTP_BOOLEAN,     "listening",        SDF_RD|SDF_STATS, 0, "Listening now. False while stopped, and with exitOnError FALSE while a failed listen is tried again (from 1 s up to each 60 s), and when its url is bad (said at the start). Running and not listening: the yuno goes on, one ERROR said why"),
SDATA (DTP_BOOLEAN,     "set_broadcast",    SDF_WR|SDF_PERSIST, 0, "Set udp broadcast"),
SDATA (DTP_BOOLEAN,     "shared",           SDF_WR|SDF_PERSIST, 0, "Not used: a UDP port is always opened with SO_REUSEPORT, which lets another socket of the SAME user bind it (a yuno launched again at once), and no other user"),
SDATA (DTP_INTEGER,     "rx_buffer_size",   SDF_WR|SDF_PERSIST, "4096", "Rx buffer size"),

SDATA (DTP_INTEGER,     "txBytes",          SDF_RSTATS,     "0", "Bytes transmitted"),
SDATA (DTP_INTEGER,     "rxBytes",          SDF_RSTATS,     "0", "Bytes received"),
SDATA (DTP_INTEGER,     "txMsgs",           SDF_RSTATS,     "0", "Messages transmitted"),
SDATA (DTP_INTEGER,     "rxMsgs",           SDF_RSTATS,     "0", "Messages received"),
SDATA (DTP_INTEGER,     "rxRefusedMsgs",    SDF_RSTATS,     "0", "Datagrams dropped: their peer is in denied_ips, or not in allowed_ips with only_allowed_ips"),
SDATA (DTP_STRING,      "sockname",         SDF_VOLATIL|SDF_STATS, "",  "Sockname"),
SDATA (DTP_POINTER,     "user_data",        0,  0, "user data"),
SDATA (DTP_POINTER,     "user_data2",       0,  0, "more user data"),
SDATA (DTP_POINTER,     "subscriber",       0,  0, "subscriber of output-events. Default if null is parent."),
SDATA_END()
};

/*---------------------------------------------*
 *      GClass trace levels
 *---------------------------------------------*/
enum {
    TRACE_TRAFFIC   = 0x0001,
    TRACE_TLS       = 0x0002,
};
PRIVATE const trace_level_t s_user_trace_level[16] = {
{"traffic",         "Trace dump traffic"},
{"tls",             "Trace tls"},
{0, 0},
};

/*---------------------------------------------*
 *              Private data
 *---------------------------------------------*/
#define BFINPUT_SIZE (2*1024)

/*
 *  A publish of an event hands control to the subscribers, which may stop
 *  the gobj or, through its host, destroy it: the call that published keeps
 *  a marker on its stack, the markers are chained, and mt_destroy() clears
 *  them all. Read after the publish: FALSE, the gobj is gone and nothing of
 *  it may be touched (the same as C_TCP).
 */
typedef struct alive_s {
    BOOL alive;
    struct alive_s *prev;
} alive_t;

/*
 *  A send in flight. Several can be: a stop does not wait for the sends of
 *  a start that follows it in the same turn, nor those for them.
 */
typedef struct send_in_flight_s {
    DL_ITEM_FIELDS
    yev_event_h yev_event;
} send_in_flight_t;

typedef struct _PRIVATE_DATA {
    // Conf
    const char *url;
    BOOL exitOnError;

    hgobj gobj_timer;               // the tries of a listen that failed
    BOOL listen_down;               // its listen failed, and it was said: until it listens, or stops
    json_int_t listen_backoff_msec; // the wait of the next try of a failed listen; 0: no try armed
    uint64_t t_addr_in_use;         // end of the wait for an address in use (msectimer); 0: none
    BOOL fault_said;                // the yuno was told that this server has a fault (say_health())

    yev_event_h yev_server_udp;
    yev_event_h yev_reading;
    hytls ytls;
    hsskt sskt;
    BOOL use_ssl;

    json_int_t connxs;
    json_int_t txMsgs;
    json_int_t rxMsgs;
    json_int_t txBytes;
    json_int_t rxBytes;
    json_int_t rxRefusedMsgs;

    uint64_t t_refusal_warn[REFUSAL_CAUSES];        // next warning of a cause (msectimer)
    json_int_t refused_since_warn[REFUSAL_CAUSES];  // dropped since the last warning

    dl_list_t dl_tx;
    gbuffer_t *gbuf_txing;
    dl_list_t dl_sends;             // the sends in flight (send_in_flight_t)

    int tx_in_progress;

    BOOL trace_tls;
    BOOL only_allowed_ips;

    char bfinput[BFINPUT_SIZE];

    alive_t *alive;                 // the markers of the publishes in progress (see alive_t)
} PRIVATE_DATA;




            /***************************
             *      Framework Methods
             ***************************/




/***************************************************************************
 *      Framework Method create
 ***************************************************************************/
PRIVATE void mt_create(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*
     *  Do copy of heavy used parameters, for quick access.
     *  HACK The writable attributes must be repeated in mt_writing method.
     */
    SET_PRIV(url,               gobj_read_str_attr)
    SET_PRIV(exitOnError,       gobj_read_bool_attr)
    SET_PRIV(trace_tls,         gobj_read_bool_attr)
    SET_PRIV(only_allowed_ips,  gobj_read_bool_attr)

    dl_init(&priv->dl_sends, gobj);

    priv->gobj_timer = gobj_create_pure_child(gobj_name(gobj), C_TIMER, 0, gobj);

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
 *      Framework Method writing
 ***************************************************************************/
PRIVATE void mt_writing(hgobj gobj, const char *path)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    IF_EQ_SET_PRIV(trace_tls,           gobj_read_bool_attr)
    ELIF_EQ_SET_PRIV(only_allowed_ips,  gobj_read_bool_attr)
    END_EQ_SET_PRIV()

    /*
     *  `stats=__reset__` writes the defaults of the SDF_RSTATS attrs: the
     *  counters live in priv (mt_reading), so they are zeroed here. Up to
     *  7.25.21 they were not, and kept counting from where they were
     */
    if(path && strcmp(path, "txBytes")==0) {
        priv->txBytes = 0;
    } else if(path && strcmp(path, "rxBytes")==0) {
        priv->rxBytes = 0;
    } else if(path && strcmp(path, "txMsgs")==0) {
        priv->txMsgs = 0;
    } else if(path && strcmp(path, "rxMsgs")==0) {
        priv->rxMsgs = 0;
    } else if(path && strcmp(path, "rxRefusedMsgs")==0) {
        priv->rxRefusedMsgs = 0;
    }

    /*
     * If the 'crypto' attribute is written while the listener is running with
     * TLS enabled, hot-reload the certificates. Active TLS sessions keep
     * working with the old state until they close; new sessions use the new.
     */
    if(path && strcmp(path, "crypto") == 0) {
        if(priv->use_ssl && priv->ytls && gobj_is_running(gobj)) {
            reload_ytls_from_attrs(gobj);
        }
    }
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    for(alive_t *marker = priv->alive; marker; marker = marker->prev) {
        marker->alive = FALSE;  // destroyed inside a publish: its caller must not go on
    }

    /*
     *  A C_UDP_S destroyed before its stop ended (in ST_WAIT_STOPPED) is no
     *  misuse and says nothing: it is how every yuno ends (stop_services()
     *  and then gobj_end(), with no turn of the loop between them), and a
     *  host may take the same shortcut. What is in flight is canceled here,
     *  and the loop frees it when its completion comes, with no callback.
     *  A destroy of a running gobj is said by gobj_destroy(), which stops
     *  it first.
     */

    /*
     *  The sends in flight: canceled, and freed by the loop when their
     *  completions come, with no callback, so they never reach the freed
     *  gobj.
     */
    send_in_flight_t *send;
    while((send = dl_first(&priv->dl_sends)) != NULL) {
        if(!yev_event_is_stopped(send->yev_event)) {
            yev_stop_event(send->yev_event);
        }
        release_the_send(gobj, send->yev_event);
    }

    EXEC_AND_RESET(yev_destroy_event, priv->yev_server_udp)
    EXEC_AND_RESET(yev_destroy_event, priv->yev_reading)

    GBUFFER_DECREF(priv->gbuf_txing);
    dl_flush(&priv->dl_tx, (fnfree)gbuffer_decref);
}

/***************************************************************************
 *      Framework Method start - return nonstart flag
 ***************************************************************************/
PRIVATE int mt_start(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->yev_server_udp) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "yev_server_udp ALREADY exists",
            "state",        "%s", gobj_current_state(gobj),
            NULL
        );
        return -1;
    }

    return start_listening(gobj);
}

/***************************************************************************
 *  Listen: the socket, and its read
 ***************************************************************************/
PRIVATE int start_listening(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(empty_string(priv->url)) {
        return listen_failed(gobj, "URL NULL", MSGSET_CONNECT_DISCONNECT, 0, FALSE);
    }

    char schema[20], host[120], port[40];
    if(parse_url(
        gobj,
        priv->url,
        schema, sizeof(schema),
        host, sizeof(host),
        port, sizeof(port),
        0, 0,
        0, 0,
        FALSE
    )<0) {
        return listen_failed(gobj, "Parsing url failed", MSGSET_PARAMETER, 0, FALSE);
    }

    if(atoi(port) == 0) {
        return listen_failed(gobj, "Cannot Listen on port 0", MSGSET_CONNECT_DISCONNECT, 0, FALSE);
    }

    /*--------------------------------*
     *      Setup server
     *--------------------------------*/
    BOOL shared = gobj_read_bool_attr(gobj, "shared");
    priv->yev_server_udp = yev_create_accept_event(
        yuno_event_loop(),
        yev_callback,
        priv->url,    // server_url,
        0,      // backlog,
        shared, // shared
        0,      // ai_family AF_UNSPEC
        0,      // ai_flags AI_V4MAPPED | AI_ADDRCONFIG
        gobj
    );
    if(!priv->yev_server_udp) {
        int err = errno;    // the cause, set by yev_create_accept_event()
        return listen_failed(gobj, "yev_create_accept_event() FAILED", MSGSET_SYSTEM, err, TRUE);
    }

    /*
     *  A secure url is refused: TLS over datagrams is DTLS, which ytls
     *  does not implement, and C_UDP_S has no TLS session to decrypt with.
     *  Up to 7.25.4 udps:// was accepted, the server listened with no
     *  session, and the first datagram crashed the yuno
     *  (ytls_decrypt_data() with a NULL session).
     */
    if(yev_get_flag(priv->yev_server_udp) & YEV_FLAG_USE_TLS) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "A secure url (udps://) is not supported by C_UDP_S: there is no DTLS",
            "url",          "%s", priv->url,
            NULL
        );
        EXEC_AND_RESET(yev_destroy_event, priv->yev_server_udp)
        if(priv->exitOnError) {
            exit(0); //WARNING exit with 0 to stop daemon watcher!
        }
        return -1;  // a url does not fix itself: said at each start
    }

    udp_set_broadcast(
        yev_get_fd(priv->yev_server_udp),
        gobj_read_bool_attr(gobj, "set_broadcast")
    );

    gobj_write_str_attr(gobj, "lHost", host);
    gobj_write_str_attr(gobj, "lPort", port);

    char temp[60];
    get_sockname(temp, sizeof(temp), yev_get_fd(priv->yev_server_udp));
    gobj_write_str_attr(gobj, "sockname", temp);

    /*-------------------------------*
     *      Setup reading event
     *-------------------------------*/
    /*
     *  A new read, on the NEW socket. The read of a previous start keeps
     *  the number of the socket its stop closed: up to 7.25.4 it was
     *  started again on that number, which by then could be any other
     *  file of the process (logcenter opens its log file before it
     *  starts its listener), and the server stopped reading with nothing
     *  logged. A read still canceling (a start in the same turn as the
     *  stop) is destroyed too: the loop frees it at the end of its cancel,
     *  without calling back.
     */
    EXEC_AND_RESET(yev_destroy_event, priv->yev_reading)

    json_int_t rx_buffer_size = gobj_read_integer_attr(gobj, "rx_buffer_size");
    priv->yev_reading = yev_create_recvmsg_event(
        yuno_event_loop(),
        yev_callback,
        gobj,
        yev_get_fd(priv->yev_server_udp),
        gbuffer_create(rx_buffer_size, rx_buffer_size)
    );
    if(!priv->yev_reading || yev_start_event(priv->yev_reading) < 0) {
        EXEC_AND_RESET(yev_destroy_event, priv->yev_reading)
        EXEC_AND_RESET(yev_destroy_event, priv->yev_server_udp)
        return listen_failed(   // the cause logged by yev_start_event(), at each try
            gobj,
            "Cannot start the read of the UDP server",
            MSGSET_SYSTEM,
            0,
            TRUE
        );
    }

    /*
     *  Info of "listening...": when it listens, once. Up to the fix of a
     *  read that cannot be started it was said before the read, at each try
     */
    gobj_log_info(gobj, 0,
        "msgset",       "%s", MSGSET_CONNECT_DISCONNECT,
        "msg",          "%s", "UDP listening ...",
        "msg2",         "%s", "UDP Listening...🔷",
        "url",          "%s", priv->url,
        "sockname",     "%s", gobj_read_str_attr(gobj, "sockname"),
        NULL
    );

    if(priv->listen_down) {
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_CONNECT_DISCONNECT,
            "msg",          "%s", "Listening again after a failed listen",
            "url",          "%s", priv->url,
            NULL
        );
        priv->listen_down = FALSE;
    }
    if(priv->t_addr_in_use) {
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_CONNECT_DISCONNECT,
            "msg",          "%s", "Listening after an address in use",
            "url",          "%s", priv->url,
            NULL
        );
        priv->t_addr_in_use = 0;
    }
    priv->listen_backoff_msec = 0;
    say_health(gobj, NULL, NULL);

    gobj_change_state(gobj, ST_IDLE);

    return 0;
}

/***************************************************************************
 *      Framework Method stop
 ***************************************************************************/
PRIVATE int mt_stop(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->listen_down = FALSE;      // a stop takes back the tries of its start
    priv->listen_backoff_msec = 0;
    priv->t_addr_in_use = 0;
    clear_timeout(priv->gobj_timer);
    say_health(gobj, NULL, NULL);   // stopped is no fault

    try_to_stop_yevents(gobj);

    gobj_reset_volatil_attrs(gobj);

    return 0;
}

/***************************************************************************
 *      Framework Method reading
 ***************************************************************************/
PRIVATE SData_Value_t mt_reading(hgobj gobj, const char *name)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    SData_Value_t v = {0,{0}};
    if(strcmp(name, "txBytes")==0) {
        v.found = 1;
        v.v.i = priv->txBytes;
    } else if(strcmp(name, "rxBytes")==0) {
        v.found = 1;
        v.v.i = priv->rxBytes;
    } else if(strcmp(name, "txMsgs")==0) {
        v.found = 1;
        v.v.i = priv->txMsgs;
    } else if(strcmp(name, "rxMsgs")==0) {
        v.found = 1;
        v.v.i = priv->rxMsgs;
    } else if(strcmp(name, "rxRefusedMsgs")==0) {
        v.found = 1;
        v.v.i = priv->rxRefusedMsgs;
    } else if(strcmp(name, "listening")==0) {
        v.found = 1;
        v.v.b = gobj_in_this_state(gobj, ST_IDLE);
    } else if(strcmp(name, "cur_tx_queue")==0) {
        v.v.i = (json_int_t)dl_size(&priv->dl_tx);
    }

    return v;
}




            /***************************
             *      Local Methods
             ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int udp_set_broadcast(int fd, int on)
{
    if(setsockopt(fd,
        SOL_SOCKET,
        SO_BROADCAST,
        &on,
        sizeof(on))
    ) {
        gobj_log_error(0, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "setsockopt() FAILED",
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return -1;
    }

    return 0;
}

/***************************************************************************
 *  What an EV_TX_DATA must not carry. 0: send it. 1: an empty gbuffer,
 *  nothing to send: ignored, with a warning (up to 7.29.3 it was a send
 *  that cannot start: two errors, and the datagram dropped). C_UDP_S
 *  publishes no EV_TX_READY at all. -1: a gbuffer already queued or in
 *  flight here, whose bytes the first send consumes: refused, with an error
 *  (up to 7.29.3 it was queued again, which failed and lost a reference).
 *  A gbuffer in flight in ANOTHER transport is not seen: a gbuffer handed
 *  to a transport is its own until its send is done.
 ***************************************************************************/
PRIVATE int check_tx_data(hgobj gobj, gbuffer_t *gbuf)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(gbuffer_leftbytes(gbuf) == 0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "udp tx data empty, ignored",
            NULL
        );
        return 1;
    }
    if(gbuf->__dl__ || gbuf == priv->gbuf_txing) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "udp tx data already queued or in flight, refused",
            "len",          "%d", (int)gbuffer_leftbytes(gbuf),
            NULL
        );
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  Enqueue data
 ***************************************************************************/
PRIVATE int enqueue_write(hgobj gobj, gbuffer_t *gbuf)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    dl_add(&priv->dl_tx, gbuf);

    return 0;
}

/***************************************************************************
 *  Write the current gbuffer
 ***************************************************************************/
PRIVATE int write_data(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gbuffer_t *gbuf = priv->gbuf_txing;

    uint32_t trace_level = gobj_trace_level(gobj);
    if(trace_level & TRACE_TRAFFIC) {
        struct sockaddr *addr = gbuffer_getaddr(gbuf);
        char peername[80];
        print_socket_address(peername, sizeof(peername), addr);
        gobj_trace_dump_gbuf(gobj, gbuf, "%s: %s%s%s",
            gobj_short_name(gobj),
            gobj_read_str_attr(gobj, "sockname"),
            " ⏩ ",
            peername
        );
    }

    if(priv->sskt) {
        GBUFFER_INCREF(gbuf)
        if(ytls_encrypt_data(priv->ytls, priv->sskt, gbuf)<0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "ytls_encrypt_data() FAILED",
                "error",        "%s", ytls_get_last_error(priv->ytls, priv->sskt),
                NULL
            );
            try_to_stop_yevents(gobj);
        }
        if(gbuffer_leftbytes(gbuf) > 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "NEED a queue, NOT ALL DATA being encrypted",
                NULL
            );
        }
    } else {
        priv->txMsgs++;

        /*
         *  Transmit
         */
        int fd =yev_get_fd(priv->yev_server_udp);
        yev_event_h yev_write_event = yev_create_sendmsg_event(
            yuno_event_loop(),
            yev_callback,
            gobj,
            fd,
            gbuffer_incref(gbuf),
            gbuffer_getaddr(gbuf),      // it lives in the gbuffer, held by the event
            gbuffer_getaddrlen(gbuf)
        );
        if(!yev_write_event) {
            GBUFFER_DECREF(gbuf)    // Error already logged: the reference given to the event
            return -1;
        }
        send_in_flight_t *send = gbmem_malloc(sizeof(send_in_flight_t));
        if(!send) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MEMORY,
                "msg",          "%s", "No memory to keep a send: datagram dropped",
                "len",          "%d", (int)gbuffer_leftbytes(gbuf),
                NULL
            );
            yev_destroy_event(yev_write_event);
            return -1;
        }
        send->yev_event = yev_write_event;

        /*
         *  A send that does not start (a gbuffer with no peer address, or
         *  no memory to keep the submission: logged by yev_start_event)
         *  will not complete: the callback never frees the event nor
         *  counts it done. Up to 7.25.4 the event and its gbuffer leaked,
         *  tx_in_progress never went back to 0 (the stop waited for ever)
         *  and gbuf_txing held every later datagram in the queue.
         */
        if(yev_start_event(yev_write_event) < 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot send datagram: dropped",
                "len",          "%d", (int)gbuffer_leftbytes(gbuf),
                NULL
            );
            gbmem_free(send);
            yev_destroy_event(yev_write_event);
            return -1;
        }
        dl_add(&priv->dl_sends, send);
        priv->tx_in_progress++;
    }
    return 0;
}

/***************************************************************************
 *  Free a send event of this C_UDP_S, and forget it
 ***************************************************************************/
PRIVATE void release_the_send(hgobj gobj, yev_event_h yev_write_event)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    send_in_flight_t *send = dl_first(&priv->dl_sends);
    while(send) {
        send_in_flight_t *next = dl_next(send);
        if(send->yev_event == yev_write_event) {
            dl_delete(&priv->dl_sends, send, gbmem_free);
            break;
        }
        send = next;
    }
    yev_destroy_event(yev_write_event);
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
     *  Get the next tx msg: a datagram that cannot be sent is dropped
     *  (logged by write_data) and the next one is tried
     */
    gbuffer_t *gbuf_txing;
    while((gbuf_txing = dl_first(&priv->dl_tx)) != NULL) {
        priv->gbuf_txing = gbuf_txing;
        dl_delete(&priv->dl_tx, gbuf_txing, 0);
        if(write_data(gobj) == 0) {
            break;
        }
        GBUFFER_DECREF(priv->gbuf_txing)    // Error already logged
    }
}

/***************************************************************************
 *  Send data
 *  udp_channel is "ip:port" and it's in the label of gbuf.
 ***************************************************************************/
#ifdef PEPE
PRIVATE int send_data(hgobj gobj, gbuffer_t *gbuf)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(gbuf) {
        if(priv->gbuf_txing) {
            dl_add(&priv->dl_tx, gbuf);
            return 0;
        } else {
            priv->gbuf_txing = gbuf;
        }
    } else {
        gbuf = priv->gbuf_txing;
    }
    const char *udp_channel = gbuffer_getlabel(gbuf);
    if(!udp_channel) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "udp_channel NULL",
            NULL
        );
        GBUFFER_DECREF(priv->gbuf_txing);
        return -1;
    }

    size_t ln = gbuffer_chunk(gbuf);
    if(ln > 1500) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "UPD lenght must not be greater than 1500",
            "ln",           "%d", ln,
            NULL
        );
        ln = 1500;
    }
    char *bf = gbuffer_get(gbuf, ln);

    uv_buf_t b[] = {
        {.base = bf, .len = ln}
    };

    priv->req_send.data = gobj;

    if(gobj_trace_level(gobj) & TRACE_TRAFFIC) {
        gobj_trace_dump(gobj,
            0,
            b[0].base,
            b[0].len,
            "%s: %s %s %s",
                gobj_full_name(gobj),
                priv->sockname,
                "->",
                udp_channel
        );
    }

    *priv->ptxBytes += ln;

    char ip[60];
    int port=0;
    {
        strncpy(ip, udp_channel, sizeof(ip));
        char *p = strrchr(ip, ':');
        if(p) {
            *p = 0;
            p++;    // point to port
            port = atoi(p);
        }
    }
    if(!port) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "UDP port is 0",
            "udp_channel", "%s", udp_channel,
            NULL
        );
    }

    struct sockaddr send_addr;
    int ret;
    if(priv->ipp_sockname.is_ip6) {
        // TODO V641 The size of the '& send_addr' buffer is not a multiple of the element size of the type 'struct sockaddr_in6'
        ret = uv_ip6_addr(ip, port, (struct sockaddr_in6 *)&send_addr);
    } else {
        ret = uv_ip4_addr(ip, port, (struct sockaddr_in *)&send_addr);
    }
    if(ret < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_LIBURING,
            "msg",          "%s", "uv_ip?_addr() FAILED",
            "uv_error",     "%s", uv_err_name(ret),
            "udp_channel", "%s", udp_channel,
            NULL
        );
    }

    if(gobj_trace_level(gobj) & TRACE_UV) {
        log_debug_printf(0, ">>>upd_send(%s:%s)",
            gobj_gclass_name(gobj), gobj_name(gobj)
        );
    }
    ret = uv_udp_send(
        &priv->req_send,
        &priv->uv_udp,
        b,
        1,
        &send_addr,
        on_upd_send_cb
    );
    if(ret < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_LIBURING,
            "msg",          "%s", "uv_udp_send() FAILED",
            "uv_error",     "%s", uv_err_name(ret),
            "udp_channel", "%s", udp_channel,
            NULL
        );
    }

    return 0;
}
#endif

/***************************************************************************
 *  Tell the yuno a fault of this server (`why`), or that it is over (NULL:
 *  EV_YUNO_HEALTH). On the transitions only: nothing is sent while there was
 *  no fault.
 ***************************************************************************/
PRIVATE void say_health(hgobj gobj, const char *why, const char *detail)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(why) {
        priv->fault_said = TRUE;
        gobj_send_event(gobj_yuno(), EV_YUNO_HEALTH, json_pack("{s:s, s:s, s:s}",
            "health", "degraded",
            "why", why,
            "detail", detail
        ), gobj);
    } else if(priv->fault_said) {
        priv->fault_said = FALSE;
        gobj_send_event(gobj_yuno(), EV_YUNO_HEALTH, json_pack("{s:s}", "health", "ok"), gobj);
    }
}

/***************************************************************************
 *  The listen failed. With exitOnError (TRUE by default) the yuno exits
 *  with code 0, as always: its watcher does not launch it again. With
 *  exitOnError FALSE -- a listener that is secondary for its yuno -- there
 *  is no listen and the yuno goes on (7.30.18 did this for every yuno):
 *  a port held by another process, or a host not on the machine yet at
 *  boot, is tried again. Return -1, or 0 when a try is armed.
 *
 *  `retry` (the socket or its read could not be made: an address in use, a
 *  host not on this machine yet, a name that does not resolve yet): tried
 *  again at the next timeout of the timer, the wait doubling from
 *  RETRY_FIRST_MSEC up to RETRY_MAX_MSEC. Said ONCE, at the first failure;
 *  each try still writes the cause of yev_create_accept_event(). One info
 *  when it listens (start_listening()).
 *
 *  Not `retry` (a bad url: empty, unparsable, of port 0, udps://): nothing
 *  to wait for, the url is read only. Said at each start.
 ***************************************************************************/
PRIVATE int listen_failed(hgobj gobj, const char *msg, const char *msgset, int err, BOOL retry)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_int_t listen_retry_msec = gobj_read_integer_attr(gobj, "listen_retry_msec");
    if(priv->exitOnError && retry && err == EADDRINUSE && listen_retry_msec > 0) {
        if(!priv->t_addr_in_use) {
            priv->t_addr_in_use = start_msectimer((uint64_t)listen_retry_msec);
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_CONNECT_DISCONNECT,
                "msg",          "%s", "Address in use: listening again",
                "url",          "%s", priv->url,
                "wait_msec",    "%d", (int)listen_retry_msec,
                NULL
            );
        }
        if(!test_msectimer(priv->t_addr_in_use)) {
            priv->listen_backoff_msec = ADDR_IN_USE_RETRY_MSEC;
            set_timeout(priv->gobj_timer, priv->listen_backoff_msec);
            return 0;
        }
    }

    if(priv->exitOnError) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", msgset,
            "msg",          "%s", msg,
            "url",          "%s", priv->url,
            "errno",        "%d", err,
            "strerror",     "%s", err? strerror(err) : "",
            "then",         "%s", "exiting with code 0 (exitOnError)",
            NULL
        );
        exit(0); //WARNING exit with 0 to stop daemon watcher!
    }

    if(!retry || !priv->listen_down) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", msgset,
            "msg",          "%s", msg,
            "url",          "%s", priv->url,
            "errno",        "%d", err,
            "strerror",     "%s", err? strerror(err) : "",
            "then",         "%s", retry?
                "not listening, the yuno goes on: tried again from 1 s up to each 60 s" :
                "not listening, the yuno goes on: a good url and a start are needed",
            NULL
        );
        say_health(gobj, "not_listening", priv->url);
    }

    if(!retry) {
        return -1;
    }
    priv->listen_down = TRUE;
    if(priv->listen_backoff_msec == 0) {
        priv->listen_backoff_msec = RETRY_FIRST_MSEC;
    } else {
        priv->listen_backoff_msec *= 2;
        if(priv->listen_backoff_msec > RETRY_MAX_MSEC) {
            priv->listen_backoff_msec = RETRY_MAX_MSEC;
        }
    }
    set_timeout(priv->gobj_timer, priv->listen_backoff_msec);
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

    if(priv->yev_server_udp) {
        yev_stop_event(priv->yev_server_udp);
        if(yev_event_is_stopped(priv->yev_server_udp)) {
            yev_destroy_event(priv->yev_server_udp);
            priv->yev_server_udp = 0;
        } else {
            to_wait_stopped = TRUE;
        }
    }

    if(priv->yev_reading) {
        if(!yev_event_is_stopped(priv->yev_reading)) {
            yev_stop_event(priv->yev_reading);
            if(!yev_event_is_stopped(priv->yev_reading)) {
                to_wait_stopped = TRUE;
            }
        }
    }

    if(priv->tx_in_progress > 0) {
        to_wait_stopped = TRUE;
    }

    /*
     *  What waits to be sent goes with the stop. The datagram in flight
     *  is held by its send event, which completes on its own. Up to 7.25.4
     *  gbuf_txing was kept: after a start every datagram waited behind it
     *  in the queue, and nothing was sent again.
     */
    size_t queued = dl_size(&priv->dl_tx);
    if(queued > 0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_CONNECT_DISCONNECT,
            "msg",          "%s", "UDP server stopped: the datagrams waiting to be sent are dropped",
            "url",          "%s", gobj_read_str_attr(gobj, "url"),
            "dropped",      "%d", (int)queued,
            NULL
        );
    }
    GBUFFER_DECREF(priv->gbuf_txing)
    dl_flush(&priv->dl_tx, (fnfree)gbuffer_decref);

    if(to_wait_stopped) {
        gobj_change_state(gobj, ST_WAIT_STOPPED);
    } else {
        gobj_change_state(gobj, ST_STOPPED);
        gobj_publish_event(gobj, EV_STOPPED, 0);
    }
}

/***************************************************************************
 *  The peer of a recvmsg or sendmsg event, "ip:port" or "[ipv6]:port"
 ***************************************************************************/
PRIVATE void get_peer_of_event(char *peername, size_t size, yev_event_h yev_event)
{
    peername[0] = 0;
    if(yev_event->msghdr && yev_event->msghdr->msg_name &&
            yev_event->msghdr->msg_namelen > 0) {
        if(print_socket_address(peername, size, yev_event->msghdr->msg_name) < 0) {
            peername[0] = 0;
        }
    }
}

/***************************************************************************
 *  A peer on this host: 127.0.0.x, ::1, or 127.0.0.x seen by a dual-stack
 *  socket. The same exemption as in C_TCP_S.
 ***************************************************************************/
PRIVATE BOOL is_loopback_peer(const char *peername)
{
    const char *loopbacks[] = {"127.0.0.", "[::1]", "[::ffff:127.0.0.", 0};
    for(int i=0; loopbacks[i]; i++) {
        if(strncmp(peername, loopbacks[i], strlen(loopbacks[i]))==0) {
            return TRUE;
        }
    }
    return FALSE;
}

/***************************************************************************
 *  Is the datagram of this peer refused? The yuno's ip lists, as C_TCP_S
 *  asks them at accept. A loopback peer is exempt from both; a peer in
 *  `denied_ips` is refused always, and wins; with `only_allowed_ips`, a
 *  peer not in `allowed_ips` is refused.
 ***************************************************************************/
PRIVATE BOOL peer_is_refused(hgobj gobj, const char *peername, refusal_cause_t *cause)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(is_loopback_peer(peername)) {
        return FALSE;
    }
    if(is_ip_denied(peername)) {
        *cause = REFUSAL_DENIED;
        return TRUE;
    }
    if(priv->only_allowed_ips && !is_ip_allowed(peername)) {
        *cause = REFUSAL_NOT_ALLOWED;
        return TRUE;
    }
    return FALSE;
}

/***************************************************************************
 *  A refused datagram: counted always (rxRefusedMsgs), said on the
 *  transition. The first one of a cause is a WARNING, then at most one each
 *  REFUSAL_WARN_MSEC, with the datagrams of that cause dropped since the
 *  last one (`dropped`, this one included). Said on the transition: a
 *  flood of a forged source must not be a flood of the log.
 ***************************************************************************/
PRIVATE void note_refused_datagram(
    hgobj gobj,
    refusal_cause_t cause,
    const char *peername,
    size_t len
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->rxRefusedMsgs++;
    priv->refused_since_warn[cause]++;

    if(priv->t_refusal_warn[cause] != 0 && !test_msectimer(priv->t_refusal_warn[cause])) {
        return; // counted, said at the next warning of this cause
    }

    const char *refusal = (cause == REFUSAL_DENIED)?
        "UDP_S: Ip denied, datagram dropped":
        "UDP_S: Ip not allowed, datagram dropped";
    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_CONNECT_DISCONNECT,
        "msg",          "%s", refusal,
        "msg2",         "%s", refusal,
        "url",          "%s", priv->url,
        "peername",     "%s", peername,
        "len",          "%d", (int)len,
        "dropped",      "%ld", (long)priv->refused_since_warn[cause],
        "rxRefusedMsgs", "%ld", (long)priv->rxRefusedMsgs,
        "next_warning_in_ms", "%d", REFUSAL_WARN_MSEC,
        NULL
    );
    priv->refused_since_warn[cause] = 0;
    priv->t_refusal_warn[cause] = start_msectimer(REFUSAL_WARN_MSEC);
}

/***************************************************************************
 *  Read the next datagram. The gbuffer of the one just published is used
 *  again when nobody kept it, the common case. When the host kept it --
 *  it answered IN it (EV_TX_DATA with the kw of the EV_RX_DATA: the peer
 *  address is there already), and the answer waits in the queue or is in
 *  flight -- the next datagram goes to a NEW gbuffer. Up to 7.25.4 it was
 *  cleared and read into again: the answer was sent empty (dropped, "Cannot
 *  send datagram"), or with the bytes and the peer of the next datagram,
 *  and a zero-copy send could read memory the next read was writing.
 ***************************************************************************/
PRIVATE void rearm_read(hgobj gobj, yev_event_h yev_event)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gbuffer_t *gbuf = yev_get_gbuf(yev_event);

    if(gbuf && gbuf->refcount > 1) {
        json_int_t rx_buffer_size = gobj_read_integer_attr(gobj, "rx_buffer_size");
        gbuffer_t *gbuf_new = gbuffer_create((size_t)rx_buffer_size, (size_t)rx_buffer_size);
        if(!gbuf_new) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MEMORY,
                "msg",          "%s", "UDP: no memory for the next read, the server stops listening",
                "url",          "%s", gobj_read_str_attr(gobj, "url"),
                "rx_buffer_size", "%ld", (long)rx_buffer_size,
                NULL
            );
            say_health(gobj, "not_listening", priv->url);
            try_to_stop_yevents(gobj);
            return;
        }
        yev_set_gbuffer(yev_event, NULL);       // the host keeps its reference
        yev_set_gbuffer(yev_event, gbuf_new);   // owned by the event
    } else {
        gbuffer_clear(gbuf);
    }

    /*
     *  A read that does not start leaves the server deaf: said, and the
     *  server stops (EV_STOPPED), as when the read fails. Up to 7.25.4 the
     *  failure was ignored: the server stayed in ST_IDLE, "running", and
     *  read nothing more.
     */
    if(yev_start_event(yev_event) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_CONNECT_DISCONNECT,
            "msg",          "%s", "UDP: the read cannot be started again, the server stops listening",
            "url",          "%s", gobj_read_str_attr(gobj, "url"),
            "rx_buffer_size", "%ld", (long)gobj_read_integer_attr(gobj, "rx_buffer_size"),
            NULL
        );
        say_health(gobj, "not_listening", priv->url);
        try_to_stop_yevents(gobj);
    }
}

/***************************************************************************
 *  The marker of a publish in progress (see alive_t)
 ***************************************************************************/
PRIVATE void alive_push(PRIVATE_DATA *priv, alive_t *marker)
{
    marker->alive = TRUE;
    marker->prev = priv->alive;
    priv->alive = marker;
}

PRIVATE void alive_pop(PRIVATE_DATA *priv, alive_t *marker)
{
    priv->alive = marker->prev;     // only while the gobj lives
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int yev_callback(yev_event_h yev_event)
{
    if(!yev_event) {
        /*
         *  It's the timeout
         */
        return 0;
    }

    hgobj gobj = yev_get_gobj(yev_event);
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    uint32_t trace_level = gobj_trace_level(gobj);
    int trace = (int)trace_level & TRACE_URING;
    if(trace) {
        json_t *jn_flags = bits2jn_strlist(yev_flag_strings(), yev_get_flag(yev_event));
        gobj_log_debug(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_YEV_LOOP,
            "msg",          "%s", "yev callback",
            "msg2",         "%s", "UDP 🌐🌐💥 yev callback",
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

    /*
     *  The peer, always: it is the label of the EV_RX_DATA gbuffer, and
     *  C_GSS_UDP_S keys its channels by it. Up to 7.25.4 it was written
     *  only when tracing: every peer shared the channel "", and the pieces
     *  of the long messages of two peers were joined in one frame.
     */
    char peername[80];
    get_peer_of_event(peername, sizeof(peername), yev_event);

    yev_state_t yev_state = yev_get_state(yev_event);

    switch(yev_get_type(yev_event)) {
        case YEV_RECVMSG_TYPE:
            {
                /*
                 *  yev_get_gbuf(yev_event) can be null if yev_stop_event() was called
                 */
                gbuffer_t *gbuf = yev_get_gbuf(yev_event);

                if(yev_state == YEV_ST_IDLE) {
                    /*
                     *  The peer, with the length the kernel gave: an answer
                     *  written in this gbuffer goes back to it (write_data;
                     *  the next read takes a new gbuffer, see rearm_read())
                     */
                    gbuffer_setaddr(
                        gbuf,
                        yev_event->msghdr->msg_name,
                        yev_event->msghdr->msg_namelen
                    );

                    if(trace_level & TRACE_TRAFFIC) {
                        gobj_trace_dump_gbuf(gobj, gbuf, "%s: %s%s%s",
                            gobj_short_name(gobj),
                            gobj_read_str_attr(gobj, "sockname"),
                            " ⏪ ",
                            peername
                        );
                    }

                    refusal_cause_t cause;
                    if(peer_is_refused(gobj, peername, &cause)) {
                        /*
                         *  Up to 7.25.4 `only_allowed_ips` was documented
                         *  and never read, and the deny-list not asked:
                         *  every peer was heard
                         */
                        note_refused_datagram(gobj, cause, peername, gbuffer_leftbytes(gbuf));
                        rearm_read(gobj, yev_event);
                        break;
                    }

                    priv->rxMsgs++;
                    priv->rxBytes += (json_int_t)gbuffer_leftbytes(gbuf);

                    int ret = 0;

                    /*
                     *  The clear data is published (EV_RX_DATA): a
                     *  subscriber may stop the gobj, or its host destroy it
                     *  (see alive_t)
                     */
                    alive_t marker;
                    alive_push(priv, &marker);
                    if(priv->use_ssl) {
                        GBUFFER_INCREF(gbuf)
                        ret = ytls_decrypt_data(priv->ytls, priv->sskt, gbuf);
                        if(!marker.alive) {
                            break;  // the gobj is gone
                        }
                        alive_pop(priv, &marker);
                        if(ret < -1000) { // Mark as TLS error
                            try_to_stop_yevents(gobj);
                            break;
                        }
                        // a subscriber's own error: the reading goes on

                    } else {
                        GBUFFER_INCREF(gbuf)
                        json_t *kw = json_pack("{s:I}",
                            "gbuffer", (json_int_t)(uintptr_t)gbuf
                        );
                        gbuffer_setlabel(gbuf, peername);
                        ret = gobj_publish_event(gobj, EV_RX_DATA, kw);
                        if(!marker.alive) {
                            break;  // the gobj is gone
                        }
                        alive_pop(priv, &marker);
                    }

                    /*
                     *  Re-arm read (a new gbuffer if the host kept this one).
                     *  The gobj lives (the marker): if try_to_stop_yevents()
                     *  was called (mt_stop, EV_DROP,...) this event is not
                     *  idle, and is not re-armed. A subscriber that answered
                     *  an error does not stop the reading: up to 7.25.22 it
                     *  did (ret was asked to be 0), and the server went deaf
                     *  in silence.
                     */
                    if(yev_event_is_idle(yev_event)) {
                        rearm_read(gobj, yev_event);
                    }

                } else {
                    /*
                     *  The read ends: canceled by a stop, or the socket failed
                     */
                    gobj_log_set_last_message("%s", strerror(-yev_get_result(yev_event)));

                    if(gobj_is_running(gobj) && yev_get_result(yev_event) != -ECANCELED) {
                        gobj_log_error(gobj, 0,
                            "function",     "%s", __FUNCTION__,
                            "msgset",       "%s", MSGSET_CONNECT_DISCONNECT,
                            "msg",          "%s", "UDP: read FAILED, the server stops listening",
                            "msg2",         "%s", "🌐UDP: read FAILED, the server stops listening",
                            "url",          "%s", gobj_read_str_attr(gobj, "url"),
                            "local-addr",   "%s", gobj_read_str_attr(gobj, "sockname"),
                            "errno",        "%d", -yev_get_result(yev_event),
                            "strerror",     "%s", strerror(-yev_get_result(yev_event)),
                            "fd",           "%d", yev_get_fd(yev_event),
                            NULL
                        );
                        say_health(gobj, "not_listening", priv->url);
                    } else if(trace) {
                        gobj_log_debug(gobj, 0,
                            "function",     "%s", __FUNCTION__,
                            "msgset",       "%s", MSGSET_CONNECT_DISCONNECT,
                            "msg",          "%s", "UDP: read stopped",
                            "msg2",         "%s", "🌐UDP: read stopped",
                            "url",          "%s", gobj_read_str_attr(gobj, "url"),
                            "local-addr",   "%s", gobj_read_str_attr(gobj, "sockname"),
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

        case YEV_SENDMSG_TYPE:
            {
                priv->tx_in_progress--;

                /*
                 *  The completion of the datagram being sent, not of one
                 *  sent before a stop and a start (its gbuffer was dropped
                 *  by the stop)
                 */
                BOOL is_txing = priv->gbuf_txing &&
                    yev_get_gbuf(yev_event) == priv->gbuf_txing;

                if(!gobj_is_running(gobj)) {
                    /*
                     *  A stop waits for its sends: destroy the write event
                     */
                    release_the_send(gobj, yev_event);
                    try_to_stop_yevents(gobj);
                    break;
                }

                if(yev_state == YEV_ST_IDLE) {
                    int sent = yev_get_result(yev_event);
                    if(sent > 0) {
                        priv->txBytes += (json_int_t)sent;
                    }

                    /*
                     *  See if all data was transmitted
                     */
                    gbuffer_t *gbuf = yev_get_gbuf(yev_event);
                    if(sent > 0 && gbuf && gbuffer_leftbytes(gbuf) > 0) {
                        if(trace_level & TRACE_MACHINE) {
                            trace_machine("🔄🍄🍄mach(%s%s^%s), st: %s transmit PENDING data %ld",
                                !gobj_is_running(gobj)?"!!":"",
                                gobj_gclass_name(gobj), gobj_name(gobj),
                                gobj_current_state(gobj),
                                (long)gbuffer_leftbytes(gbuf)
                            );
                        }

                        /*
                         *  Up to 7.29.3 a rest that did not start was
                         *  counted in flight for ever: a stop waited in
                         *  ST_WAIT_STOPPED for ever
                         */
                        if(yev_start_event(yev_event) == 0) {
                            priv->tx_in_progress++;
                            break;      // the same send, still in flight
                        }
                        gobj_log_error(gobj, 0,
                            "function",     "%s", __FUNCTION__,
                            "msgset",       "%s", MSGSET_SYSTEM,
                            "msg",          "%s", "Cannot send the rest of a datagram: dropped",
                            "len",          "%d", (int)gbuffer_leftbytes(gbuf),
                            NULL
                        );
                    }

                } else {
                    /*
                     *  The kernel refused THIS datagram (a peer port 0 or an
                     *  address of another family: EINVAL, EAFNOSUPPORT; a
                     *  broadcast without set_broadcast: EACCES; too big:
                     *  EMSGSIZE). It is dropped and the next one is sent.
                     *  Up to 7.25.4 it was taken as a disconnection: the
                     *  whole server stopped, and only a trace said so.
                     */
                    gobj_log_warning(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_CONNECT_DISCONNECT,
                        "msg",          "%s", "UDP: datagram refused by the kernel, dropped",
                        "msg2",         "%s", "🌐UDP: datagram refused by the kernel, dropped",
                        "url",          "%s", gobj_read_str_attr(gobj, "url"),
                        "remote-addr",  "%s", peername,
                        "local-addr",   "%s", gobj_read_str_attr(gobj, "sockname"),
                        "errno",        "%d", -yev_get_result(yev_event),
                        "strerror",     "%s", strerror(-yev_get_result(yev_event)),
                        NULL
                    );
                }

                /*
                 *  The next datagram. Up to 7.25.4 this asked for
                 *  ST_CONNECTED, a state C_UDP_S does not have: the
                 *  first datagram was sent, and every later one
                 *  waited in the queue for ever.
                 */
                if(is_txing && gobj_in_this_state(gobj, ST_IDLE)) {
                    try_more_writes(gobj);
                }
                release_the_send(gobj, yev_event);

                /*
                 *  A stop the server made by itself (its read failed or
                 *  could not start again) while the gobj still runs waits
                 *  for this send too. Up to 7.25.4 it was ended only on
                 *  the path of a stopped gobj: the server stayed in
                 *  ST_WAIT_STOPPED, EV_STOPPED was never published, and
                 *  every EV_TX_DATA answered "Event NOT DEFINED in state".
                 */
                if(gobj_in_this_state(gobj, ST_WAIT_STOPPED)) {
                    try_to_stop_yevents(gobj);
                }
            }
            break;

        default:
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "UDP: event type NOT IMPLEMENTED",
                "msg2",         "%s", "🌐UDP: event type NOT IMPLEMENTED",
                "url",          "%s", gobj_read_str_attr(gobj, "url"),
                "remote-addr",  "%s", peername,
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
 *  Read the current 'crypto' attribute and invoke ytls_reload_certificates().
 *  Returns 0 on success, -1 on failure (old ytls kept intact).
 ***************************************************************************/
PRIVATE int reload_ytls_from_attrs(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->use_ssl || !priv->ytls) {
        return -1;
    }

    /*
     *  `crypto` is DTP_JSON with a null default, so an unset one arrives as
     *  json_null(), a valid pointer: `if(!jn_crypto)` was dead code and the
     *  reload went on to hand a json null to ytls.
     */
    json_t *jn_crypto = gobj_read_json_attr(gobj, "crypto");
    if(empty_json(jn_crypto)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "reload-certs: 'crypto' attribute is empty",
            NULL
        );
        return -1;
    }

    uint32_t trace_level = gobj_trace_level(gobj);
    json_object_set_new(
        jn_crypto,
        "trace_tls",
        json_boolean(priv->trace_tls || (trace_level & TRACE_TLS))
    );

    int ret = ytls_reload_certificates(priv->ytls, jn_crypto);
    if(ret == 0) {
        gobj_log_info(gobj, 0,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "TLS certificates reloaded successfully",
            "url",          "%s", priv->url ? priv->url : "",
            NULL
        );
    }
    return ret;
}




                    /***************************
                     *      Commands
                     ***************************/




/***************************************************************************
 *  Command: help
 ***************************************************************************/
PRIVATE json_t *cmd_help(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    KW_INCREF(kw)
    json_t *jn_resp = gobj_build_cmds_doc(gobj, kw);
    return msg_iev_build_response(
        gobj,
        0,
        jn_resp,
        0,
        0,
        kw  // owned
    );
}

/***************************************************************************
 *  Command: reload-certs
 ***************************************************************************/
PRIVATE json_t *cmd_reload_certs(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->use_ssl || !priv->ytls) {
        return msg_iev_build_response(gobj,
            -1,
            json_sprintf("Listener is not TLS-enabled or not running"),
            0,
            0,
            kw
        );
    }

    int ret = reload_ytls_from_attrs(gobj);
    if(ret < 0) {
        return msg_iev_build_response(gobj,
            -1,
            json_sprintf("reload-certs FAILED (check logs)"),
            0,
            0,
            kw
        );
    }

    return msg_iev_build_response(gobj,
        0,
        json_sprintf("TLS certificates reloaded"),
        0,
        0,
        kw
    );
}

/***************************************************************************
 *  Command: view-cert
 ***************************************************************************/
PRIVATE json_t *cmd_view_cert(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->use_ssl || !priv->ytls) {
        return msg_iev_build_response(gobj,
            -1,
            json_sprintf("Listener is not TLS-enabled or not running"),
            0,
            0,
            kw
        );
    }

    json_t *info = ytls_get_cert_info(priv->ytls);
    if(!info) {
        return msg_iev_build_response(gobj,
            -1,
            json_sprintf("No certificate info available"),
            0,
            0,
            kw
        );
    }

    json_int_t not_after = kw_get_int(gobj, info, "not_after", 0, 0);
    if(not_after > 0) {
        time_t now = time(NULL);
        json_int_t days = (not_after - (json_int_t)now) / 86400;
        json_object_set_new(info, "days_remaining", json_integer(days));
    }
    json_object_set_new(info, "url", json_string(priv->url ? priv->url : ""));

    return msg_iev_build_response(gobj, 0, 0, 0, info, kw);
}




            /***************************
             *      Actions
             ***************************/




/***************************************************************************
 *  udp_channel is "ip:port" and it's in the label of gbuff.
 ***************************************************************************/
PRIVATE int ac_tx_data(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gbuffer_t *gbuf = (gbuffer_t *)(uintptr_t)kw_get_int(gobj, kw, "gbuffer", 0, 0);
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
    int checked = check_tx_data(gobj, gbuf);
    if(checked != 0) {
        KW_DECREF(kw)
        return checked < 0? -1 : 0;     // Error already logged
    }

    if(!priv->gbuf_txing) {
        priv->gbuf_txing = gbuffer_incref(gbuf);
        if(write_data(gobj) < 0) {
            try_more_writes(gobj);  // Error already logged: this one is dropped
        }
    } else {
        enqueue_write(gobj, gbuffer_incref(gbuf));
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  A try of a listen that failed (listen_failed()). A stop in between
 *  took it back.
 ***************************************************************************/
PRIVATE int ac_listen_retry(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->listen_backoff_msec > 0 && gobj_is_running(gobj) && gobj_in_this_state(gobj, ST_STOPPED)) {
        if(start_listening(gobj) < 0) {
            // Error already logged
        }
    }
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *                          FSM
 ***************************************************************************/
/*---------------------------------------------*
 *          Global methods table
 *---------------------------------------------*/
PRIVATE const GMETHODS gmt = {
    .mt_create = mt_create,
    .mt_destroy = mt_destroy,
    .mt_start = mt_start,
    .mt_stop = mt_stop,
    .mt_writing = mt_writing,
    .mt_reading = mt_reading,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_UDP_S);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int create_gclass(gclass_name_t gclass_name)
{
    static hgclass __gclass__ = 0;
    if(__gclass__) {
        gobj_log_error(0, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "GClass ALREADY created",
            "gclass",       "%s", gclass_name,
            NULL
        );
        return -1;
    }

    /*----------------------------------------*
     *          Define States
     *----------------------------------------*/
    ev_action_t st_stopped[] = {
        {EV_TIMEOUT,            ac_listen_retry,    0},
        {0, 0, 0}
    };
    ev_action_t st_wait_stopped[] = {
        {EV_TIMEOUT,            ac_listen_retry,    0},
        {0, 0, 0}
    };
    ev_action_t st_idle[] = {
        {EV_TX_DATA,            ac_tx_data,         0},
        {EV_TIMEOUT,            ac_listen_retry,    0},
        {0, 0, 0}
    };

    states_t states[] = {
        {ST_STOPPED,            st_stopped},
        {ST_WAIT_STOPPED,       st_wait_stopped},
        {ST_IDLE,               st_idle},
        {0, 0}
    };

    event_type_t event_types[] = {
        {EV_TX_DATA,            0},
        {EV_TIMEOUT,            0},
        {EV_RX_DATA,            EVF_OUTPUT_EVENT},
        {EV_TX_READY,           EVF_OUTPUT_EVENT},
        {EV_STOPPED,            EVF_OUTPUT_EVENT},
        {0, 0}
    };

    /*----------------------------------------*
     *          Create the gclass
     *----------------------------------------*/
    __gclass__ = gclass_create(
        gclass_name,
        event_types,
        states,
        &gmt,
        0,  // lmt
        attrs_table,
        sizeof(PRIVATE_DATA),
        0,  // authz_table
        command_table,
        s_user_trace_level,
        0   // gcflag
    );
    if(!__gclass__) {
        // Error already logged
        return -1;
    }

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int register_c_udp_s(void)
{
    return create_gclass(C_UDP_S);
}
