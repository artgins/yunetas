/****************************************************************************
 *          c_tcp_s.c
 *
 *          TCP Server
 *          Low level linux with io_uring
 *
 *          Copyright (c) 2023 Niyamaka.
 *          Copyright (c) 2024-2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <errno.h>
#include <limits.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>

#include <gobj.h>
#include <g_ev_kernel.h>
#include <g_st_kernel.h>
#include <helpers.h>
#include <ytls.h>
#include <yev_loop.h>
#include "c_yuno.h"
#include "c_channel.h"
#include "c_tcp.h"
#include "c_timer.h"
#include "c_tcp_s.h"
#include "msg_ievent.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
/*
 *  A connection refused by the ip lists is said on the transition: the
 *  first one of a cause, then at most one each REFUSAL_LOG_MSEC, with the
 *  count of the ones refused in between (as C_UDP_S does with a refused
 *  datagram). A denied host that reconnects in a loop must not be a flood
 *  of the log. Timed on the monotonic clock (msectimer).
 */
#define REFUSAL_LOG_MSEC        60000

/*
 *  A listen whose address is in use is tried again at each timeout of its
 *  C_TIMER, for `listen_retry_msec` (listen_again_later()). The C_TIMER
 *  fires at the yuno's periodic tick, so this is the soonest, not the when.
 */
#define LISTEN_RETRY_MSEC       100

/*
 *  A TLS url whose context cannot be loaded (the certificate, its key or the
 *  trusted certificate of `crypto` is missing or bad) does not listen: it
 *  tries again at each timeout of its C_TIMER, the wait doubling from
 *  RETRY_FIRST_MSEC up to RETRY_MAX_MSEC (tls_again_later()). A try loads
 *  nothing while the files and `crypto` are as at the last refusal. A
 *  listen that fails (listen_failed()) is tried again with the same waits,
 *  and so is an accept that fails (accept_failed()): the server's own
 *  (child_tree_filter), or the one of a clisrv of its channels (the new
 *  method), which tells it with EV_ACCEPT_FAILED.
 */
#define RETRY_FIRST_MSEC        1000
#define RETRY_MAX_MSEC          60000

/***************************************************************************
 *              Structures
 ***************************************************************************/
typedef enum {
    REFUSAL_DENIED = 0,     // the peer is in denied_ips
    REFUSAL_NOT_ALLOWED,    // only_allowed_ips, and the peer is not in allowed_ips
    REFUSAL_NO_FREE_CHANNEL,// child_tree_filter found no free channel: the server is full
    REFUSAL_CAUSES
} refusal_cause_t;

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE int yev_callback(yev_event_h yev_event);
PRIVATE hgobj find_free_channel(hgobj gobj, json_t *jn_filter);
GOBJ_DECLARE_EVENT(EV_LISTEN_AGAIN);
PRIVATE int start_listening(hgobj gobj);
PRIVATE void say_health(hgobj gobj, const char *why, const char *detail);
PRIVATE BOOL listen_again_later(hgobj gobj);
PRIVATE int listen_failed(hgobj gobj, const char *msg, const char *msgset, int err, BOOL retry);
PRIVATE void tls_again_later(hgobj gobj);
PRIVATE int try_tls_again(hgobj gobj);
PRIVATE void accept_failed(hgobj gobj, int err);
PRIVATE void accept_again_later(hgobj gobj);
PRIVATE void accept_again(hgobj gobj);
PRIVATE void accept_recovered(hgobj gobj);
PRIVATE void stop_clisrvs(hgobj gobj);
PRIVATE BOOL stop_is_pending(hgobj gobj);
PRIVATE void end_of_stop(hgobj gobj);
PRIVATE BOOL is_loopback_peer(const char *peername);
PRIVATE void count_connections(hgobj gobj, json_int_t *connxs, json_int_t *tconnxs);
PRIVATE void note_refused_connection(
    hgobj gobj,
    refusal_cause_t cause,
    const char *peername
);
PRIVATE int reload_ytls_from_attrs(hgobj gobj);
PRIVATE json_t *certs_fingerprint(json_t *jn_crypto);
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
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATA_END()
};
PRIVATE sdata_desc_t pm_view_cert[] = {
SDATA_END()
};

PRIVATE sdata_desc_t command_table[] = {
/*-CMD---type-----------name-------------alias---items------------json_fn-----------description---------- */
SDATACM(DTP_SCHEMA,     "help",          a_help, pm_help,         cmd_help,         "Available commands or help about a command."),
SDATACM(DTP_SCHEMA,     "reload-certs",  0,      pm_reload_certs, cmd_reload_certs, "Reload TLS certificates from the 'crypto' attribute without dropping active connections"),
SDATACM(DTP_SCHEMA,     "view-cert",     0,      pm_view_cert,    cmd_view_cert,    "Show metadata of the currently loaded TLS server certificate (subject, issuer, not_before, not_after, serial, days_remaining) and the url it listens on"),
SDATA_END()
};

/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type------------name--------------------flag----------------default---------description---------- */
SDATA (DTP_STRING,      "url",                  SDF_WR|SDF_PERSIST, 0,              "url listening"),
SDATA (DTP_INTEGER,     "backlog",              SDF_WR|SDF_PERSIST, "4096",         "Value for listen() backlog argument. It must be lower or equal to net.core.somaxconn. Change dynamically with 'sysctl -w net.core.somaxconn=?'. Change persistent with a file in /etc/sysctl.d/. Consult with 'cat /proc/sys/net/core/somaxconn'."),
SDATA (DTP_BOOLEAN,     "shared",               SDF_WR|SDF_PERSIST, 0,              "Share the port"),
SDATA (DTP_INTEGER,     "use_dups",             SDF_WR|SDF_PERSIST, 0,              "Use yev_dup_accept_event() to set more accept yev_events, only with legacy method (with child_tree_filter). (I don't see more speed using it)"),
SDATA (DTP_DICT,        "crypto",               SDF_WR|SDF_PERSIST, "{}",           "Crypto config"),
SDATA (DTP_BOOLEAN,     "only_allowed_ips",     SDF_WR|SDF_PERSIST, 0,              "Only allowed ips"),
SDATA (DTP_BOOLEAN,     "trace_tls",            SDF_WR|SDF_PERSIST, 0,              "Trace TLS"),
SDATA (DTP_BOOLEAN,     "use_ssl",              SDF_RD,             "FALSE",        "True if schema is secure. Set internally"),
SDATA (DTP_BOOLEAN,     "listening",            SDF_RD|SDF_STATS,   0,              "Listening now. False while stopped, while an address in use is tried again (listen_retry_msec), and with exitOnError 0 while a failed listen is tried again or its url is bad, and while a TLS url has no TLS context (tls_ready), and from an accept that failed (its own with child_tree_filter, a clisrv's with the new method) until a connection is accepted after the accepts were started again: its port stays open meanwhile, and with the new method the clisrvs whose accept did not fail go on accepting. Running and not listening: the yuno goes on, one ERROR said why"),
SDATA (DTP_BOOLEAN,     "tls_ready",            SDF_RD|SDF_STATS,   0,              "A TLS url (use_ssl) with its TLS context loaded. use_ssl and not tls_ready (exitOnError 0): the certificate, key or trusted certificate of 'crypto' cannot be loaded; the server does not listen and tries again (from 1 s up to each 60 s, and at reload-certs), the yuno goes on"),
SDATA (DTP_STRING,      "lHost",                SDF_RD,             0,              "Listening ip, got internally from url"),
SDATA (DTP_STRING,      "lPort",                SDF_RD,             0,              "Listening port, got internally from url"),
SDATA (DTP_INTEGER,     "exitOnError",          SDF_RD,             "-1",           "What a listen that fails does to the yuno (a bad url, a socket that cannot be made, an address in use past listen_retry_msec, a TLS url whose TLS context cannot be loaded). Not 0: the yuno exits with this code (-1: its watcher launches it again), and with code 0 when it is the TLS context (not launched again). 0: the server degrades, the yuno goes on: it does not listen, says it with ONE ERROR (listening, tls_ready), and tries again from 1 s up to each 60 s, a TLS url also at reload-certs. Set 0 where the listener is secondary for the yuno (the agent's)"),
SDATA (DTP_INTEGER,     "listen_retry_msec",    SDF_WR|SDF_PERSIST, "5000",         "How long a listen whose address is in use (EADDRINUSE) is tried again, at each tick of the yuno's periodic timeout, before it fails as any other listen (exitOnError). A yuno killed and launched at once finds its port held by the dead one for a while: the io_uring ring of a process is torn down after it is gone, with the accept that holds the socket. 0: no fast retry"),
SDATA (DTP_DICT,        "child_tree_filter",    SDF_RD,             0,              "tree of children to create on new accept, legacy method"),

SDATA (DTP_DICT,        "clisrv_kw",            SDF_RD,             0,              "kw of clisrv gobj"),
SDATA (DTP_INTEGER,     "connxs",               SDF_RD|SDF_STATS,   "0",            "Current connections: the connected clisrvs of the channels this server serves"),
SDATA (DTP_INTEGER,     "tconnxs",              SDF_RD|SDF_STATS,   "0",            "Total connections accepted since the gobj was created (a stop and a start do not reset it)"),
SDATA (DTP_INTEGER,     "refusedConnxs",        SDF_RD|SDF_RSTATS,  "0",            "Connections refused at accept: the peer is in denied_ips, or not in allowed_ips with only_allowed_ips"),
SDATA (DTP_INTEGER,     "noChannelConnxs",      SDF_RD|SDF_RSTATS,  "0",            "Connections not accepted because no channel was free (child_tree_filter): the server is full"),
SDATA (DTP_POINTER,     "user_data",            0,                  0,              "user data"),
SDATA (DTP_POINTER,     "user_data2",           0,                  0,              "more user data"),
SDATA (DTP_POINTER,     "subscriber",           0,                  0,              "subscriber of output-events. Default if null is parent."),
SDATA_END()
};

/*---------------------------------------------*
 *      GClass trace levels
 *---------------------------------------------*/
enum {
    TRACE_LISTEN        = 0x0001,
    TRACE_NOT_ACCEPTED  = 0x0002,
    TRACE_ACCEPTED      = 0x0004,
    TRACE_TLS           = 0x0008,
};
PRIVATE const trace_level_t s_user_trace_level[16] = {
{"listen",          "Trace listen"},
{"not-accepted",    "Trace not accepted connections"},
{"accepted",        "Trace accepted connections"},
{"tls",             "Trace tls"},
{0, 0},
};

/*---------------------------------------------*
 *              Private data
 *---------------------------------------------*/
typedef struct _PRIVATE_DATA {
    const char *url;
    int exitOnError;

    json_t * clisrv_kw;
    BOOL trace_tls;

    json_int_t tconnxs;             // accepted here (legacy method)
    int clisrvs_created;            // names of the clisrvs created (new method), unique across restarts
    BOOL start_pending;             // started while its last stop still waited: listens when it ends
    json_t *certs_loaded;           // certs_fingerprint() of what ytls has loaded
    json_int_t refusedConnxs;
    json_int_t noChannelConnxs;

    uint64_t t_refusal_log[REFUSAL_CAUSES];         // next log of a cause (msectimer)
    json_int_t refused_since_log[REFUSAL_CAUSES];   // refused since the last log

    hgobj gobj_timer;               // the retries of a listen whose address is in use, or of a TLS context
    uint64_t t_listen_retry_end;    // msectimer: the retries end
    int listen_retries;             // retries armed since the address was found in use
    json_int_t tls_retry_msec;      // the wait of the next try of a TLS context; 0: it has one, or no try armed
    BOOL listen_down;               // its listen failed, and it was said: until it listens, or stops
    json_int_t listen_backoff_msec; // the wait of the next try of a failed listen; 0: no try armed
    json_t *certs_refused;          // certs_fingerprint() of the last TLS context refused
    BOOL accept_down;               // an accept failed (its own, or a clisrv's), and it was said: until one is accepted, or it stops
    BOOL accept_retry_armed;        // the timer runs for the accepts that failed
    json_int_t accept_backoff_msec; // the wait of that timer; 0: no accept failed since the last one accepted
    BOOL fault_said;                // the yuno was told that this server has a fault (say_health())

    yev_event_h yev_server_accept;
    int use_dups;
    yev_event_h *yev_dups;
    int fd_listen;
    hytls ytls;
    BOOL use_ssl;

    BOOL only_allowed_ips;
    json_t *child_tree_filter;

    hgobj subscriber;
} PRIVATE_DATA;





                    /******************************
                     *      Framework Methods
                     ******************************/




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
    SET_PRIV(exitOnError,       gobj_read_integer_attr)
    SET_PRIV(trace_tls,         gobj_read_bool_attr)
    SET_PRIV(only_allowed_ips,  gobj_read_bool_attr)
    SET_PRIV(child_tree_filter, gobj_read_json_attr)
    SET_PRIV(use_dups,          (int)gobj_read_integer_attr)
    SET_PRIV(clisrv_kw,         gobj_read_json_attr)

    priv->gobj_timer = gobj_create_pure_child(gobj_name(gobj), C_TIMER, 0, gobj);

    /*
     *  CHILD subscription model
     */
    hgobj subscriber = (hgobj)(uintptr_t)gobj_read_integer_attr(gobj, "subscriber");
    if(!subscriber) {
        subscriber = gobj_parent(gobj);
    }
    gobj_subscribe_event(gobj, NULL, NULL, subscriber);
}

/***************************************************************************
 *      Framework Method reading
 ***************************************************************************/
PRIVATE SData_Value_t mt_reading(hgobj gobj, const char *name)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    SData_Value_t v = {0,{0}};
    if(strcmp(name, "refusedConnxs")==0) {
        v.found = 1;
        v.v.i = priv->refusedConnxs;
    } else if(strcmp(name, "noChannelConnxs")==0) {
        v.found = 1;
        v.v.i = priv->noChannelConnxs;
    } else if(strcmp(name, "connxs")==0) {
        json_int_t connxs, tconnxs;
        count_connections(gobj, &connxs, &tconnxs);
        v.found = 1;
        v.v.i = connxs;
    } else if(strcmp(name, "tconnxs")==0) {
        json_int_t connxs, tconnxs;
        count_connections(gobj, &connxs, &tconnxs);
        v.found = 1;
        v.v.i = tconnxs;
    } else if(strcmp(name, "listening")==0) {
        v.found = 1;
        v.v.b = gobj_in_this_state(gobj, ST_IDLE) && !priv->accept_down;
    } else if(strcmp(name, "tls_ready")==0) {
        v.found = 1;
        v.v.b = priv->use_ssl && priv->ytls;
    }

    return v;
}

/***************************************************************************
 *      Framework Method writing
 ***************************************************************************/
PRIVATE void mt_writing(hgobj gobj, const char *path)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    IF_EQ_SET_PRIV(url,                 gobj_read_str_attr)
        /*
         *  A url written while its listen is down (a bad url, or a listen
         *  that failed) is tried at once. Listening, it is taken at the
         *  next start, as always.
         */
        if(priv->listen_down && !priv->start_pending &&
                gobj_is_running(gobj) && gobj_in_this_state(gobj, ST_STOPPED)) {
            clear_timeout(priv->gobj_timer);
            priv->listen_backoff_msec = 0;
            if(start_listening(gobj) < 0) {
                // Error already logged
            }
        }
    ELIF_EQ_SET_PRIV(exitOnError,       gobj_read_integer_attr)
    ELIF_EQ_SET_PRIV(trace_tls,         gobj_read_bool_attr)
    ELIF_EQ_SET_PRIV(only_allowed_ips,  gobj_read_bool_attr)
    END_EQ_SET_PRIV()

    /*
     *  `stats=__reset__` writes the defaults of the SDF_RSTATS attrs: the
     *  counters live in priv (mt_reading), so they are zeroed here. Up to
     *  7.25.21 they were not, and kept counting from where they were
     */
    if(path && strcmp(path, "refusedConnxs")==0) {
        priv->refusedConnxs = 0;
    } else if(path && strcmp(path, "noChannelConnxs")==0) {
        priv->noChannelConnxs = 0;
    }

    /*
     * If the 'crypto' attribute is written while the listener is running with
     * TLS enabled, hot-reload the certificates. New connections will use the
     * new cert/key; existing TLS sessions keep working until they close.
     * With no TLS context yet, the next try loads it (try_tls_again()).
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

    /*
     *  The clisrvs forget this server: a `tcp_s` left behind would name
     *  whatever gobj is made at this address next, and a clisrv posts to it
     *  at its destroy (the framework already removed the subscriptions).
     *  The bottom of EVERY child of the parent: with child_tree_filter the
     *  accept takes whatever gobj the filter matches, a C_CHANNEL or not.
     */
    hgobj parent = gobj_parent(gobj);
    hgobj child = parent? gobj_first_child(parent) : 0;
    while(child) {
        hgobj clisrv = gobj_last_bottom_gobj(child);
        if(clisrv &&
            gobj_gclass_name(clisrv) == C_TCP &&
            gobj_read_pointer_attr(clisrv, "tcp_s") == gobj
        ) {
            gobj_write_pointer_attr(clisrv, "tcp_s", NULL);
        }
        child = gobj_next_child(child);
    }

    // WARNING It must be in mt_destroy, the childs tcp are using in mt_stop
    EXEC_AND_RESET(ytls_cleanup, priv->ytls)
    JSON_DECREF(priv->certs_loaded)
    JSON_DECREF(priv->certs_refused)

    EXEC_AND_RESET(yev_destroy_event, priv->yev_server_accept)

    if(priv->yev_dups) {
        for(int dup_idx=1; dup_idx <= priv->use_dups; dup_idx++) {
            if(priv->yev_dups[dup_idx]) {
                yev_destroy_event(priv->yev_dups[dup_idx]);
                priv->yev_dups[dup_idx] = 0;
            }
        }

        GBMEM_FREE(priv->yev_dups)
    }
}

/***************************************************************************
 *      Framework Method start - return nonstart flag
 ***************************************************************************/
PRIVATE int mt_start(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*
     *  Its last stop still waits for the cancel of an accept (or the stop of
     *  a clisrv): the listen socket is open yet, and a new one could not
     *  bind, nor could the pending events be overwritten. It listens when
     *  that stop ends (end_of_stop()).
     */
    if(gobj_in_this_state(gobj, ST_WAIT_STOPPED)) {
        priv->start_pending = TRUE;
        if(gobj_trace_level(gobj) & TRACE_LISTEN) {
            gobj_log_info(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_CONNECT_DISCONNECT,
                "msg",          "%s", "Started while its last stop ends: listens after it",
                "url",          "%s", priv->url,
                NULL
            );
        }
        return 0;
    }
    return start_listening(gobj);
}

/***************************************************************************
 *  Listen: the accept event, and with the new method the clisrvs of the
 *  channels
 ***************************************************************************/
PRIVATE int start_listening(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(empty_string(priv->url)) {
        return listen_failed(gobj, "URL NULL", MSGSET_CONNECT_DISCONNECT, 0, FALSE);
    }

    char schema[40];
    char host[120];
    char port[40];

    const char *url = gobj_read_str_attr(gobj, "url");
    if(parse_url(
        gobj,
        url,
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
    int backlog = (int)gobj_read_integer_attr(gobj, "backlog");
    BOOL shared = gobj_read_bool_attr(gobj, "shared");
    priv->yev_server_accept = yev_create_accept_event(
        yuno_event_loop(),
        yev_callback,
        url,    // server_url,
        backlog,
        shared, // shared
        0,      // ai_family AF_UNSPEC
        0,      // ai_flags AI_V4MAPPED | AI_ADDRCONFIG
        gobj
    );

    if(!priv->yev_server_accept) {
        int err = errno;    // the cause, set by yev_create_accept_event()
        if(err == EADDRINUSE && priv->listen_backoff_msec == 0 && listen_again_later(gobj)) {
            return 0;   // it listens at a retry (EV_TIMEOUT)
        }
        return listen_failed(gobj, "yev_create_accept_event() FAILED", MSGSET_SYSTEM, err, TRUE);
    }
    priv->listen_backoff_msec = 0;

    if(priv->listen_retries > 0) {
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_CONNECT_DISCONNECT,
            "msg",          "%s", "Listening: its address in use was released",
            "url",          "%s", url,
            "listen_retries", "%d", priv->listen_retries,
            NULL
        );
        priv->listen_retries = 0;
    }

    if(yev_get_flag(priv->yev_server_accept) & YEV_FLAG_USE_TLS) {
        priv->use_ssl = TRUE;
        gobj_write_bool_attr(gobj, "use_ssl", TRUE);

        json_t *jn_crypto = gobj_read_json_attr(gobj, "crypto");

        uint32_t trace_level = gobj_trace_level(gobj);
        if(json_object_set_new(
            jn_crypto,
            "trace_tls",
            json_boolean(priv->trace_tls || (trace_level & TRACE_TLS))
        )<0) {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "Cannot set 'trace_tls', 'crypto' is not a dict",
                NULL
            );
        }

        if(priv->ytls) {
            /*
             *  A start again: the SAME ytls, which the clisrvs of the
             *  connections that outlived the stop (child_tree_filter) still
             *  use, with the certificates of `crypto` reloaded -- as
             *  reload-certs does: new connections take them, a live one
             *  keeps the context it was made with. It is freed in
             *  mt_destroy. Up to 7.25.20 it was freed here and made again:
             *  the next record of such a connection was decrypted with
             *  freed memory.
             */
            json_t *fingerprint = certs_fingerprint(jn_crypto);
            if(priv->certs_loaded && json_equal(fingerprint, priv->certs_loaded)) {
                JSON_DECREF(fingerprint)    // the same certificates: nothing to reload, nothing to say
            } else if(ytls_reload_certificates(priv->ytls, jn_crypto) < 0) {
                JSON_DECREF(fingerprint)    // Error already logged: the previous certificates are kept
            } else {
                JSON_DECREF(priv->certs_loaded)
                priv->certs_loaded = fingerprint;
            }
        } else {
            json_t *fingerprint = certs_fingerprint(jn_crypto);
            priv->ytls = ytls_init(gobj, jn_crypto, TRUE);
            if(priv->ytls) {
                JSON_DECREF(priv->certs_loaded)
                priv->certs_loaded = fingerprint;
                JSON_DECREF(priv->certs_refused)
            } else {
                JSON_DECREF(priv->certs_refused)    // Error already logged: the cause
                priv->certs_refused = fingerprint;
            }
        }

        if(!priv->ytls && priv->exitOnError) {
            /*
             *  As up to 7.30.17, when ytls itself exited: code 0, the
             *  watcher does not launch it again. Never listen without a
             *  context: up to 7.30.14 (mbedTLS) the first peer crashed the
             *  yuno in ytls_new_secure_filter().
             */
            gobj_log_error(gobj, LOG_OPT_EXIT_ZERO,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_CONNECT_DISCONNECT,
                "msg",          "%s", "TLS server without its TLS context: exiting",
                "url",          "%s", url,
                "exitOnError",  "%d", priv->exitOnError,
                NULL
            );
        }
        if(!priv->ytls) {
            /*
             *  exitOnError 0: no TLS context, no listen. The socket is
             *  closed before any accept was asked; the yuno and its other
             *  listeners go on (7.30.18 did this for every yuno).
             */
            yev_destroy_event(priv->yev_server_accept);
            priv->yev_server_accept = 0;
            tls_again_later(gobj);
            return 0;   // it listens at a try that loads its context (EV_TIMEOUT, reload-certs)
        }
        if(priv->tls_retry_msec > 0) {
            gobj_log_info(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_CONNECT_DISCONNECT,
                "msg",          "%s", "TLS context loaded: listening",
                "url",          "%s", url,
                NULL
            );
            priv->tls_retry_msec = 0;
        }
    } else {
        priv->use_ssl = FALSE;  // a url no longer secure; a ytls of before stays for its connections
        gobj_write_bool_attr(gobj, "use_ssl", FALSE);
    }

    gobj_write_str_attr(gobj, "lHost", host);
    gobj_write_str_attr(gobj, "lPort", port);

    /*
     *  Info of "listening..."
     */
    uint32_t trace_level = gobj_trace_level(gobj);
    if(trace_level & TRACE_LISTEN) {
        gobj_log_info(gobj, 0,
            "msgset",       "%s", MSGSET_CONNECT_DISCONNECT,
            "msg",          "%s", "Listening...",
            "msg2",          "%s", "Listening...🔷",
            "url",          "%s", priv->url,
            "lHost",        "%s", host,
            "lPort",        "%s", port,
            NULL
        );
    }

    if(priv->listen_down) {
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_CONNECT_DISCONNECT,
            "msg",          "%s", "Listening again after a failed listen",
            "url",          "%s", url,
            NULL
        );
        priv->listen_down = FALSE;
    }
    say_health(gobj, NULL, NULL);

    gobj_change_state(gobj, ST_IDLE);

    if(json_object_size(priv->child_tree_filter) > 0) {
        /*--------------------------------*
         *      Legacy method
         *--------------------------------*/
        if(yev_start_event(priv->yev_server_accept) < 0) {
            accept_failed(gobj, ENOMEM);    // the cause logged by yev_start_event()
        }
        if(priv->use_dups > 0) {
            GBMEM_FREE(priv->yev_dups)  // of the last start: all its events destroyed (end_of_stop)
            priv->yev_dups = GBMEM_MALLOC((priv->use_dups + 1)* sizeof(yev_event_h *));
            for(int dup_idx=1; dup_idx<=priv->use_dups; dup_idx++) {
                priv->yev_dups[dup_idx] = yev_dup_accept_event(priv->yev_server_accept, dup_idx, gobj);
                if(yev_start_event(priv->yev_dups[dup_idx]) < 0) {
                    accept_failed(gobj, ENOMEM);    // the cause logged by yev_start_event()
                }
            }
        }

    } else {
        /*-------------------------------------------*
         *      New method
         *  Set an accept yev_event in each TCP gobj
         *-------------------------------------------*/
        hgobj parent = gobj_parent(gobj);
        hgobj child = gobj_first_child(parent);
        int fd_listen = yev_get_fd(priv->yev_server_accept);
        int channels = 0;
        int taken = 0;              // clisrvs running for another server
        hgobj taken_by = NULL;
        while(child) {
            if(gobj_gclass_name(child) == C_CHANNEL ||
                gobj_typeof_inherited_gclass(child, C_CHANNEL) // TODO review TODO in c_ievent_srv.c
            ) {
                hgobj gobj_bottom = gobj_last_bottom_gobj(child);
                if(!gobj_bottom) {
                    gobj_log_error(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_PARAMETER,
                        "msg",          "%s", "Bottom gobj not found",
                        "child",        "%s", gobj_full_name(child),
                        "url",          "%s", priv->url,
                        NULL
                    );
                    child = gobj_next_child(child);
                    continue;
                }

                /*----------------------------------------*
                 *  Create the clisrv gobj if not exist
                 *----------------------------------------*/
                hgobj clisrv = NULL;
                if(gobj_gclass_name(gobj_bottom) != C_TCP) {
                    /*
                     *  Create a tcp gobj
                     */
                    json_t *kw_clisrv = json_deep_copy(priv->clisrv_kw);
                    if(!kw_clisrv) {
                        kw_clisrv = json_object();
                    }

                    /*-------------------*
                     *  Name of clisrv
                     *-------------------*/
                    priv->clisrvs_created++;
                    char xname[NAME_MAX];
                    snprintf(xname, sizeof(xname), "clisrv-%d", priv->clisrvs_created);

                    clisrv = gobj_create_pure_child(
                        xname, // the same name as the filter.
                        C_TCP,
                        kw_clisrv,
                        gobj_bottom
                    );
                    gobj_set_bottom_gobj(gobj_bottom, clisrv);

                    /*
                     *  srvsock needs to know of disconnected event
                     *  for deleting gobjs or do statistics TODO sure? review
                     */
                    // TODO json_t *kw_subs = json_pack("{s:{s:b}}", "__config__", "__hard_subscription__", 1);
                    //  gobj_subscribe_event(clisrv, EV_STOPPED, kw_subs, gobj);

                } else {
                    clisrv = gobj_bottom;
                    /*
                     *  A clisrv running for another server of the pool: its
                     *  accept is on that server's socket. Up to 7.25.21 it
                     *  was taken, silently (its `tcp_s` and `fd_listen`
                     *  written over, "GObj ALREADY RUNNING" at its start):
                     *  the other server, listening, accepted nobody, and
                     *  its stop and its counts missed them.
                     */
                    hgobj owner = (hgobj)gobj_read_pointer_attr(clisrv, "tcp_s");
                    if(owner && owner != gobj && gobj_is_running(clisrv)) {
                        taken++;
                        taken_by = owner;
                        child = gobj_next_child(child);
                        continue;
                    }
                }

                gobj_write_bool_attr(clisrv, "__clisrv__", TRUE);
                gobj_write_bool_attr(clisrv, "use_ssl", priv->use_ssl);
                gobj_write_pointer_attr(clisrv, "ytls", priv->ytls);
                gobj_write_integer_attr(clisrv, "fd_clisrv", -1);
                gobj_write_integer_attr(clisrv, "fd_listen", fd_listen);
                /*
                 *  Its end is the end of a stop of this server (end_of_stop()).
                 *  Asked by the subscription itself, not by `tcp_s`: a server
                 *  made at the address of a destroyed one would find its
                 *  own pointer there, and never be told.
                 */
                json_t *dl_subs = gobj_find_subscriptions(clisrv, EV_STOPPED, NULL, gobj);
                if(json_array_size(dl_subs) == 0) {
                    gobj_subscribe_event(clisrv, EV_STOPPED, 0, gobj);
                }
                JSON_DECREF(dl_subs)
                gobj_write_pointer_attr(clisrv, "tcp_s", gobj);
                gobj_start(clisrv); // this will create a yev_dup2_accept_event
                channels++;
            }

            /*
             *  Next child
             */
            child = gobj_next_child(child);
        }

        if(taken) {
            /*
             *  Each server of the new method accepts in the channels it
             *  starts: a pool shared by two servers is for child_tree_filter
             *  (the legacy method), where a channel is taken at each accept
             */
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "C_TCP_S new method: channels served by another running C_TCP_S, left to it",
                "msg2",         "%s", "a pool of channels shared by two C_TCP_S needs child_tree_filter",
                "url",          "%s", url,
                "channels",     "%d", taken,
                "other",        "%s", gobj_short_name(taken_by),
                NULL
            );
        }
        if(!channels && !taken) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "C_TCP_S new method: No channels found",
                "url",          "%s", url,
                NULL
            );
        }
    }

    return 0;
}

/***************************************************************************
 *      Framework Method stop
 ***************************************************************************/
PRIVATE int mt_stop(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->start_pending = FALSE;
    priv->listen_retries = 0;   // a stop takes back the retries of its start
    priv->tls_retry_msec = 0;
    priv->listen_down = FALSE;
    priv->listen_backoff_msec = 0;
    priv->accept_down = FALSE;
    priv->accept_retry_armed = FALSE;
    priv->accept_backoff_msec = 0;
    clear_timeout(priv->gobj_timer);
    say_health(gobj, NULL, NULL);   // stopped is no fault

    if(priv->yev_server_accept) {
        yev_stop_event(priv->yev_server_accept);
        if(yev_event_is_stopped(priv->yev_server_accept)) {
            yev_destroy_event(priv->yev_server_accept);
            priv->yev_server_accept = 0;
        }
    }

    if(priv->yev_dups) {
        for(int dup_idx=1; dup_idx<=priv->use_dups; dup_idx++) {
            if(!priv->yev_dups[dup_idx]) {
                continue;
            }
            yev_stop_event(priv->yev_dups[dup_idx]);
            if(yev_event_is_stopped(priv->yev_dups[dup_idx])) {
                yev_destroy_event(priv->yev_dups[dup_idx]);
                priv->yev_dups[dup_idx] = 0;
            }
        }
    }

    /*
     *  What its start started goes with its stop: with the new method the
     *  clisrvs accept on the socket of this server, which is closed now.
     *  Up to 7.25.20 they were left running: they accepted on a socket
     *  number the stop closed, and the next start answered "GObj ALREADY
     *  RUNNING" for each one.
     */
    stop_clisrvs(gobj);

    end_of_stop(gobj);

    return 0;
}




                    /***************************
                     *      Local Methods
                     ***************************/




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
 *  A peer on this host: 127.0.0.x, ::1, or 127.0.0.x seen by a dual-stack
 *  socket. The same exemption the allow-list always had.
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
 *  The address of the listen is IN USE: try again at each timeout of the
 *  timer, for `listen_retry_msec`. Return TRUE when a retry is armed.
 *
 *  A yuno killed and launched at once -- the agent's restart of a node
 *  (`deactivate-snap`), a kill-yuno and a run-yuno -- finds its port held
 *  by the dead one for a while: the io_uring ring of a process is torn
 *  down after the process is gone, and the accept pending on it holds the
 *  listening socket until then (measured 2026-10-20 with SIGKILL and
 *  waitpid(): 4-10 ms on an idle 2-cpu VM, and more than 117 ms when the
 *  agent killed seven yunos at once). Up to 7.27.3 the start failed at
 *  once: the yuno exited (exitOnError), and its watcher launched it again
 *  2 s later with a "Daemon relaunched" ERROR, which read as a crash. When
 *  the wait is over it fails as any other listen (listen_failed()).
 *
 *  Said on the transitions: the first refusal here, and the listen that
 *  comes after it (start_listening()). Each try still writes the warning
 *  of yev_create_accept_event().
 ***************************************************************************/
PRIVATE BOOL listen_again_later(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_int_t retry_msec = gobj_read_integer_attr(gobj, "listen_retry_msec");
    if(retry_msec <= 0) {
        return FALSE;
    }
    if(priv->listen_retries == 0) {
        priv->t_listen_retry_end = start_msectimer(retry_msec);
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_CONNECT_DISCONNECT,
            "msg",          "%s", "Address in use: listening again",
            "url",          "%s", priv->url,
            "listen_retry_msec", "%ld", (long)retry_msec,
            NULL
        );
    } else if(test_msectimer(priv->t_listen_retry_end)) {
        return FALSE;   // the wait is over: it fails as any other listen
    }
    priv->listen_retries++;
    set_timeout(priv->gobj_timer, LISTEN_RETRY_MSEC);
    return TRUE;
}

/***************************************************************************
 *  The listen failed. With exitOnError (-1 by default) the yuno exits with
 *  that code, as always: the listener is its role, its watcher launches it
 *  again (2 s later, then longer). With exitOnError 0 -- a listener that is
 *  secondary for its yuno, as the agent's 1991 and 1993 -- there is no
 *  listen and the yuno goes on (7.30.18 did this for every yuno). Return
 *  -1, or 0 when a try is armed.
 *
 *  `retry` (the socket could not be made: an address held past
 *  listen_retry_msec, a host not on this machine yet, a name that does not
 *  resolve yet): tried again at the next timeout of the timer, the wait
 *  doubling from RETRY_FIRST_MSEC up to RETRY_MAX_MSEC. Said ONCE, at the
 *  first failure; each try still writes the cause of
 *  yev_create_accept_event(). One info when it listens (start_listening()).
 *
 *  Not `retry` (a bad url: empty, unparsable, of port 0): nothing to wait
 *  for, a url does not fix itself. Said at each start, and writing a `url`
 *  tries it at once (mt_writing()).
 ***************************************************************************/
PRIVATE int listen_failed(hgobj gobj, const char *msg, const char *msgset, int err, BOOL retry)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->exitOnError) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", msgset,
            "msg",          "%s", msg,
            "url",          "%s", priv->url,
            "errno",        "%d", err,
            "strerror",     "%s", err? strerror(err) : "",
            "listen_retries", "%d", priv->listen_retries,
            NULL
        );
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Exiting",
            "exitOnError",  "%d", priv->exitOnError,
            NULL
        );
        exit(priv->exitOnError); //WARNING exit with 0 to stop daemon watcher!
    }

    if(!retry || !priv->listen_down) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", msgset,
            "msg",          "%s", msg,
            "url",          "%s", priv->url,
            "errno",        "%d", err,
            "strerror",     "%s", err? strerror(err) : "",
            "listen_retries", "%d", priv->listen_retries,
            "then",         "%s", retry?
                "not listening, the yuno goes on: tried again from 1 s up to each 60 s" :
                "not listening, the yuno goes on: write a good url to listen",
            NULL
        );
        say_health(gobj, "not_listening", priv->url);
    }
    priv->listen_down = TRUE;
    priv->listen_retries = 0;

    if(!retry) {
        return -1;
    }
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
 *  A TLS url with no TLS context (start_listening()): try again at the next
 *  timeout of the timer, the wait doubling from RETRY_FIRST_MSEC up to
 *  RETRY_MAX_MSEC. Said on the transition: ONE error when it stops
 *  listening for it (after the ERROR of its cause, from ytls), one info when
 *  a context is loaded and it listens. Only with exitOnError 0: a secondary
 *  listener of a yuno -- the 1993 of the agent without its pair -- must not
 *  end the yuno: the yuno goes on with its other listeners, and this one
 *  opens the moment its certificates are there (`yuneta-agent-cert ensure`,
 *  cert-sync).
 ***************************************************************************/
PRIVATE void tls_again_later(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->tls_retry_msec == 0) {
        json_t *jn_crypto = gobj_read_json_attr(gobj, "crypto");
        priv->tls_retry_msec = RETRY_FIRST_MSEC;
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_CONNECT_DISCONNECT,
            "msg",          "%s", "TLS server without its TLS context: not listening, trying again",
            "url",          "%s", priv->url,
            "ssl_certificate", "%s", kw_get_str(gobj, jn_crypto, "ssl_certificate", "", 0),
            "ssl_certificate_key", "%s", kw_get_str(gobj, jn_crypto, "ssl_certificate_key", "", 0),
            "ssl_trusted_certificate", "%s", kw_get_str(gobj, jn_crypto, "ssl_trusted_certificate", "", 0),
            NULL
        );
        say_health(gobj, "no_tls_context", priv->url);
    } else {
        priv->tls_retry_msec *= 2;
        if(priv->tls_retry_msec > RETRY_MAX_MSEC) {
            priv->tls_retry_msec = RETRY_MAX_MSEC;
        }
    }
    set_timeout(priv->gobj_timer, priv->tls_retry_msec);
}

/***************************************************************************
 *  A try of the TLS context (tls_again_later()). While the files and
 *  `crypto` are as at the last refusal it loads nothing, says nothing, and
 *  waits longer: a stat() of each file is the whole cost. Otherwise it
 *  listens again, which loads them.
 *
 *  This timer is a deliberate exception to "no polling": nothing tells a
 *  yuno that a certificate file appeared (`yuneta-agent-cert ensure`, a
 *  copy by hand), and a listener that waits for an operator stays closed
 *  on a node nobody can reach. reload-certs (cert-sync sends it, an
 *  operator can) tries at once.
 ***************************************************************************/
PRIVATE int try_tls_again(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *fingerprint = certs_fingerprint(gobj_read_json_attr(gobj, "crypto"));
    BOOL same = priv->certs_refused && json_equal(fingerprint, priv->certs_refused);
    JSON_DECREF(fingerprint)
    if(same) {
        tls_again_later(gobj);
        return 0;
    }
    return start_listening(gobj);
}

/***************************************************************************
 *  An accept on the socket of this server failed by itself, with no stop
 *  asked: the process or the system is out of files (EMFILE, ENFILE) or of
 *  memory (ENOBUFS, ENOMEM). The loop leaves such an event stopped and
 *  does not arm it again (callback_cqe()); the socket stays open, so the
 *  port stays bound and the kernel keeps taking connections into its
 *  backlog. The accept is the server's own (the legacy method,
 *  yev_callback()) or the one of a clisrv of its channels (the new method:
 *  the C_TCP tells it, ac_accept_failed()). With the new method each
 *  connection that comes meanwhile fails the accept of one more clisrv:
 *  it is one failure of the port, said and tried again here, once.
 *
 *  The event is kept, and started again at the next timeout of the timer
 *  (accept_again()), the wait doubling from RETRY_FIRST_MSEC up to
 *  RETRY_MAX_MSEC. Never at once: an accept that gets no socket number
 *  fails the moment it is submitted, and the connection it failed for is
 *  still in the backlog. Said on the transition: ONE error at the first
 *  failure, one info at the first connection accepted with every accept
 *  started again (accept_recovered()).
 *
 *  exitOnError is not asked: it is of a listen that fails, and this one
 *  listens. A yuno that exits for want of a file drops every connection it
 *  holds, for a cause that may pass by itself.
 *
 *  Up to 7.33.0 the failure was taken for the end of a stop: the event
 *  destroyed, its socket closed, ST_STOPPED, nothing said and nothing
 *  tried. The port of a running yuno was closed until its restart.
 ***************************************************************************/
PRIVATE void accept_failed(hgobj gobj, int err)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->accept_down) {
        priv->accept_down = TRUE;
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Accept failed: not accepting, trying again",
            "url",          "%s", priv->url,
            "errno",        "%d", err,
            "strerror",     "%s", strerror(err),
            "then",         "%s", "the port stays open, the yuno goes on: tried again from 1 s up to each 60 s",
            NULL
        );
        say_health(gobj, "not_accepting", priv->url);
    }
    accept_again_later(gobj);
}

/***************************************************************************
 *  Arm the timer for the accepts that failed. With use_dups, or with the
 *  new method, several can fail before it fires: one timer starts them all
 *  again.
 ***************************************************************************/
PRIVATE void accept_again_later(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->accept_retry_armed) {
        return;
    }
    priv->accept_retry_armed = TRUE;
    if(priv->accept_backoff_msec == 0) {
        priv->accept_backoff_msec = RETRY_FIRST_MSEC;
    } else {
        priv->accept_backoff_msec *= 2;
        if(priv->accept_backoff_msec > RETRY_MAX_MSEC) {
            priv->accept_backoff_msec = RETRY_MAX_MSEC;
        }
    }
    set_timeout(priv->gobj_timer, priv->accept_backoff_msec);
}

/***************************************************************************
 *  Start again the accepts that failed (accept_failed()). One that fails
 *  again comes back through yev_callback(), and waits longer. So does one
 *  the loop did not start: yev_start_event() answers 0 and submits nothing
 *  when the number is not a TCP socket any more, and says nothing.
 *
 *  With the new method the accepts are of the clisrvs: each one waiting
 *  for a connection is asked (EV_ACCEPT_AGAIN). The one whose accept is
 *  stopped starts it, or answers -1, and each of them tells of the next
 *  connection it takes (EV_ACCEPT_RECOVERED). With none waiting (the one
 *  that failed was stopped alone, the others hold a connection) nobody
 *  would tell: asked again later.
 ***************************************************************************/
PRIVATE void accept_again(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    BOOL not_started = FALSE;
    int asked = 0;

    priv->accept_retry_armed = FALSE;

    /*
     *  Stopped (it failed) or, in the legacy method, idle (its first start
     *  failed: it was never submitted). In the new method the accept of the
     *  server is idle by design: the clisrvs accept, each with a dup of it.
     */
    BOOL legacy = (json_object_size(priv->child_tree_filter) > 0)? TRUE : FALSE;
    if(priv->yev_server_accept &&
            (yev_event_is_stopped(priv->yev_server_accept) ||
             (legacy && yev_event_is_idle(priv->yev_server_accept)))) {
        if(yev_start_event(priv->yev_server_accept) < 0 ||
                !yev_event_is_running(priv->yev_server_accept)) {
            not_started = TRUE; // logged, or the ERROR of accept_failed() stands
        }
    }
    if(priv->yev_dups) {
        for(int dup_idx=1; dup_idx<=priv->use_dups; dup_idx++) {
            if(priv->yev_dups[dup_idx] &&
                    (yev_event_is_stopped(priv->yev_dups[dup_idx]) ||
                     yev_event_is_idle(priv->yev_dups[dup_idx]))) {
                if(yev_start_event(priv->yev_dups[dup_idx]) < 0 ||
                        !yev_event_is_running(priv->yev_dups[dup_idx])) {
                    not_started = TRUE; // logged, or the ERROR of accept_failed() stands
                }
            }
        }
    }

    if(json_object_size(priv->child_tree_filter) == 0) {
        hgobj child = gobj_first_child(gobj_parent(gobj));
        while(child) {
            if(gobj_gclass_name(child) == C_CHANNEL ||
                gobj_typeof_inherited_gclass(child, C_CHANNEL)
            ) {
                hgobj clisrv = gobj_last_bottom_gobj(child);
                if(clisrv &&
                    gobj_gclass_name(clisrv) == C_TCP &&
                    gobj_read_pointer_attr(clisrv, "tcp_s") == gobj &&
                    gobj_is_running(clisrv) &&
                    gobj_in_this_state(clisrv, ST_DISCONNECTED)
                ) {
                    asked++;
                    if(gobj_send_event(clisrv, EV_ACCEPT_AGAIN, 0, gobj) < 0) {
                        not_started = TRUE; // logged, or the ERROR of accept_failed() stands
                    }
                }
            }
            child = gobj_next_child(child);
        }
        if(asked == 0) {
            not_started = TRUE;
        }
    }

    if(not_started) {
        accept_again_later(gobj);
    }
}

/***************************************************************************
 *  A connection was accepted by an accept of this server, or by a clisrv
 *  asked at the last retry (accept_again()). While the timer still runs
 *  for an accept that failed (use_dups, or the clisrvs of the new method:
 *  another one can take a connection meanwhile) it is not accepting again
 *  yet.
 ***************************************************************************/
PRIVATE void accept_recovered(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->accept_down && !priv->accept_retry_armed) {
        priv->accept_down = FALSE;
        priv->accept_backoff_msec = 0;
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_CONNECT_DISCONNECT,
            "msg",          "%s", "Accepting again after a failed accept",
            "url",          "%s", priv->url,
            NULL
        );
        say_health(gobj, NULL, NULL);
    }
}

/***************************************************************************
 *  The clisrvs this server started (new method): stopped with it
 ***************************************************************************/
PRIVATE void stop_clisrvs(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(json_object_size(priv->child_tree_filter) > 0) {
        return; // legacy: a clisrv is a connection, which a stop of the listener keeps
    }

    hgobj child = gobj_first_child(gobj_parent(gobj));
    while(child) {
        if(gobj_gclass_name(child) == C_CHANNEL ||
            gobj_typeof_inherited_gclass(child, C_CHANNEL)
        ) {
            hgobj clisrv = gobj_last_bottom_gobj(child);
            if(clisrv &&
                gobj_gclass_name(clisrv) == C_TCP &&
                gobj_read_pointer_attr(clisrv, "tcp_s") == gobj &&
                gobj_is_running(clisrv)
            ) {
                gobj_stop(clisrv);
            }
        }
        child = gobj_next_child(child);
    }
}

/***************************************************************************
 *  Does the stop of this server still wait: an accept being canceled, or
 *  (new method) a clisrv of it not yet stopped?
 ***************************************************************************/
PRIVATE BOOL stop_is_pending(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->yev_server_accept) {
        return TRUE;
    }
    if(priv->yev_dups) {
        for(int dup_idx=1; dup_idx<=priv->use_dups; dup_idx++) {
            if(priv->yev_dups[dup_idx]) {
                return TRUE;
            }
        }
    }
    if(json_object_size(priv->child_tree_filter) > 0) {
        return FALSE;
    }

    hgobj child = gobj_first_child(gobj_parent(gobj));
    while(child) {
        if(gobj_gclass_name(child) == C_CHANNEL ||
            gobj_typeof_inherited_gclass(child, C_CHANNEL)
        ) {
            hgobj clisrv = gobj_last_bottom_gobj(child);
            if(clisrv &&
                gobj_gclass_name(clisrv) == C_TCP &&
                gobj_read_pointer_attr(clisrv, "tcp_s") == gobj &&
                !gobj_in_this_state(clisrv, ST_STOPPED)
            ) {
                return TRUE;
            }
        }
        child = gobj_next_child(child);
    }
    return FALSE;
}

/***************************************************************************
 *  A stop ends when nothing of it waits: ST_STOPPED, and a start that came
 *  meanwhile listens, on the next cycle of the loop (EV_LISTEN_AGAIN: this
 *  runs inside the callback of the event, or of the clisrv, that ended it).
 *  Until then ST_WAIT_STOPPED.
 ***************************************************************************/
PRIVATE void end_of_stop(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(stop_is_pending(gobj)) {
        if(!gobj_in_this_state(gobj, ST_WAIT_STOPPED)) {
            gobj_change_state(gobj, ST_WAIT_STOPPED);
        }
        return;
    }

    gobj_change_state(gobj, ST_STOPPED);
    if(priv->start_pending) {
        gobj_post_event(gobj, EV_LISTEN_AGAIN, json_object(), gobj);
    }
}

/***************************************************************************
 *  The connections of this server, read from the clisrvs of the channels
 *  it serves (the channels of its parent, as mt_start and the accept find
 *  them): no clisrv tells this gobj of its connection or of its end, and
 *  with the new method the accept is the clisrv's own.
 *
 *  A clisrv is this server's when its `tcp_s` names it: written at the
 *  accept (legacy method) or at the start (new method). Two servers can
 *  share one pool of channels, the agent's do, and even a port (on two
 *  hosts); a socket number is reused after a stop.
 *
 *  `connxs`: the clisrvs of this server connected now.
 *  `tconnxs`: the accepts counted here (legacy method), or the connections
 *  of each clisrv of this server, each accepting by itself (new method,
 *  its `connxs`).
 *
 *  Up to 7.25.20 both stats read 0: SDF_STATS attrs whose priv counters no
 *  mt_reading served, a `connxs` that was never decremented (its EV_STOPPED
 *  subscription was left commented out), and no count at all for the new
 *  method.
 ***************************************************************************/
PRIVATE void count_connections(hgobj gobj, json_int_t *connxs, json_int_t *tconnxs)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    *connxs = 0;
    *tconnxs = priv->tconnxs;

    if(empty_string(gobj_read_str_attr(gobj, "lPort"))) {
        return; // never started
    }
    BOOL new_method = json_object_size(priv->child_tree_filter) == 0;

    /*
     *  The bottom of every child of the parent, as mt_destroy clears them:
     *  with child_tree_filter the accept takes whatever gobj the filter
     *  matches, a C_CHANNEL or not. `tcp_s` says whose it is.
     */
    hgobj child = gobj_first_child(gobj_parent(gobj));
    while(child) {
        hgobj clisrv = gobj_last_bottom_gobj(child);
        if(clisrv &&
            gobj_gclass_name(clisrv) == C_TCP &&
            gobj_read_bool_attr(clisrv, "__clisrv__") &&
            gobj_read_pointer_attr(clisrv, "tcp_s") == gobj
        ) {
            if(gobj_read_bool_attr(clisrv, "connected")) {
                (*connxs)++;
            }
            if(new_method) {
                *tconnxs += gobj_read_integer_attr(clisrv, "connxs");
            }
        }
        child = gobj_next_child(child);
    }
}

/***************************************************************************
 *  A connection refused: counted always (refusedConnxs by the ip lists,
 *  noChannelConnxs when no channel was free), said on the transition. The
 *  first one of a cause is logged, then at most one each REFUSAL_LOG_MSEC,
 *  with the connections of that cause refused since the last one
 *  (`refused`, this one included). Up to 7.25.4 each refusal by the ip
 *  lists wrote its line, and up to 7.25.21 each one of a full server an
 *  ERROR: peers that retry made 38,156 of them in minutes (600 channels,
 *  1000 clients). A full server is a matter of capacity: a warning.
 ***************************************************************************/
PRIVATE void note_refused_connection(
    hgobj gobj,
    refusal_cause_t cause,
    const char *peername
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    static const char *refusals[REFUSAL_CAUSES] = {
        [REFUSAL_DENIED]            = "TCP_S: Ip denied",
        [REFUSAL_NOT_ALLOWED]       = "TCP_S: Ip not allowed",
        [REFUSAL_NO_FREE_CHANNEL]   = "TCP_S: Connection not accepted: no free child tree found",
    };

    if(cause == REFUSAL_NO_FREE_CHANNEL) {
        priv->noChannelConnxs++;
    } else {
        priv->refusedConnxs++;
    }
    priv->refused_since_log[cause]++;

    if(priv->t_refusal_log[cause] != 0 && !test_msectimer(priv->t_refusal_log[cause])) {
        return; // counted, said at the next log of this cause
    }

    if(cause == REFUSAL_NO_FREE_CHANNEL) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_CONNECT_DISCONNECT,
            "msg",          "%s", refusals[cause],
            "msg2",         "%s", refusals[cause],
            "url",          "%s", priv->url,
            "peername",     "%s", peername,
            "refused",      "%ld", (long)priv->refused_since_log[cause],
            "noChannelConnxs", "%ld", (long)priv->noChannelConnxs,
            "next_log_in_ms", "%d", REFUSAL_LOG_MSEC,
            NULL
        );
    } else {
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_CONNECT_DISCONNECT,
            "msg",          "%s", refusals[cause],
            "msg2",         "%s", refusals[cause],
            "url",          "%s", priv->url,
            "peername",     "%s", peername,
            "refused",      "%ld", (long)priv->refused_since_log[cause],
            "refusedConnxs", "%ld", (long)priv->refusedConnxs,
            "next_log_in_ms", "%d", REFUSAL_LOG_MSEC,
            NULL
        );
    }
    priv->refused_since_log[cause] = 0;
    priv->t_refusal_log[cause] = start_msectimer(REFUSAL_LOG_MSEC);
}

/***************************************************************************
 *  The first channel of the filter whose C_TCP is not running. The filter
 *  cannot tell: {"connected": false} reads the first `connected` of the
 *  chain, and a protocol can have its own (C_PROT_MQTT, removed after
 *  7.30.26, had one true only at its session) while its C_TCP already
 *  holds a socket and maybe a secure filter. An accept on it
 *  rewrote its fd and its ytls: with a second server with no TLS, a peer
 *  with a socket on each port ended the yuno in ytls_free_secure_filter()
 *  (up to 7.30.1). The walk stops at the first one: it is on the accept
 *  path, and matching and listing every channel cost O(channels) per
 *  accept (up to 7.30.14). jn_filter NULL (no "kw" in child_tree_filter):
 *  every child is a candidate.
 *
 *  The running C_TCP is asked FIRST, the filter after: a busy channel is
 *  never the answer, and telling it costs three pointers, while the filter
 *  is a json match (several lookups of the filter and of the attributes of
 *  the channel). Up to 7.33.0 the filter went first, so an accept matched
 *  every busy channel in front of the free one. The channel answered is the
 *  same: both conditions must hold, in either order.
 ***************************************************************************/
PRIVATE hgobj find_free_channel(hgobj gobj, json_t *jn_filter)
{
    hgobj child = gobj_first_child(gobj_parent(gobj));
    while(child) {
        hgobj bottom = gobj_last_bottom_gobj(child);
        if(!bottom || gobj_gclass_name(bottom) != C_TCP || !gobj_is_running(bottom)) {
            if(!jn_filter || gobj_match_gobj(child, json_incref(jn_filter))) {
                return child;
            }
        }
        child = gobj_next_child(child);
    }
    return NULL;
}

/***************************************************************************
 *  Accept cb
 *  WARNING yev_callback() return -1 will break the loop of yevent
 ***************************************************************************/
PRIVATE int yev_callback(yev_event_h yev_event)
{
    hgobj gobj = yev_get_gobj(yev_event);
    if(!gobj) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "gobj NULL",
            NULL
        );
        return 0;
    }

    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    uint32_t trace_level = gobj_trace_level(gobj);
    int trace = trace_level & TRACE_URING;
    if(trace) {
        json_t *jn_flags = bits2jn_strlist(yev_flag_strings(), yev_get_flag(yev_event));
        gobj_log_debug(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_YEV_LOOP,
            "msg",          "%s", "yev callback",
            "msg2",         "%s", "TCP_S 🌐🌐💥 yev callback",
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

    if(yev_event_is_stopped(yev_event)) {
        /*
         *  A stop of this server leaves ST_IDLE before any of its accepts
         *  ends (mt_stop), and a loop that ends cancels them (ECANCELED):
         *  an accept that ends any other way failed by itself.
         */
        BOOL failed = gobj_is_running(gobj) && gobj_in_this_state(gobj, ST_IDLE) &&
            yev_get_result(yev_event) != -ECANCELED;

        if(priv->yev_server_accept == yev_event) {
            if(failed) {
                accept_failed(gobj, -yev_get_result(yev_event));
                return 0;
            }
            yev_destroy_event(yev_event);
            priv->yev_server_accept = 0;
            end_of_stop(gobj);
        } else {
            int dup_idx = yev_get_dup_idx(yev_event);
            if(priv->yev_dups && dup_idx > 0 && dup_idx <= priv->use_dups &&
                    yev_event == priv->yev_dups[dup_idx]) {
                if(failed) {
                    accept_failed(gobj, -yev_get_result(yev_event));
                    return 0;
                }
                yev_destroy_event(yev_event);
                priv->yev_dups[dup_idx] = 0;
                end_of_stop(gobj);
            } else {
                gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_INTERNAL,
                    "msg",          "%s", "dup_idx not match",
                    NULL
                );
            }
        }

        return 0;
    }

    if(yev_get_type(yev_event) != YEV_ACCEPT_TYPE) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "TCP_S: event type NOT IMPLEMENTED",
            "msg2",         "%s", "🌐TCP_S: event type NOT IMPLEMENTED",
            "event_type",   "%s", yev_event_type_name(yev_event),
            NULL
        );
        return 0;
    }

    /*-------------------------------------------------*
     *  WARNING: Here only with YEV_ACCEPT_TYPE event
     *-------------------------------------------------*/
    int fd_clisrv = yev_get_result(yev_event);
    if(fd_clisrv<0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "TCP_S: yev_callback fd_clisrv FAILED ",
            "msg2",         "%s", "🌐TCP_S: yev_callback fd_clisrv FAILED ",
            "event_type",   "%s", yev_event_type_name(yev_event),
            NULL
        );
        return 0;
    }

    set_cloexec(fd_clisrv);

    accept_recovered(gobj);

    /*
     *  The yuno's ip lists, before anything is spent on the peer.
     *  The deny-list applies whenever it names the peer; the allow-list only
     *  with `only_allowed_ips`. Denied wins over allowed. Loopback is exempt
     *  from both: the local control plane can never be locked out by a list.
     *  Up to 7.25.4 only the allow-list was asked, so a denied ip was refused
     *  only by an authenticating gate, at login, after its channel was built.
     */
    char peername[80];
    get_peername(peername, sizeof(peername), fd_clisrv);
    if(!is_loopback_peer(peername)) {
        if(is_ip_denied(peername)) {
            note_refused_connection(gobj, REFUSAL_DENIED, peername);
            close(fd_clisrv);
            return 0;
        }
        if(priv->only_allowed_ips && !is_ip_allowed(peername)) {
            note_refused_connection(gobj, REFUSAL_NOT_ALLOWED, peername);
            close(fd_clisrv);
            return 0;
        }
    }

    /*-----------------------------------------------------------*
     *  Create a filter, if.
     *  A filter is a top level gobj tree over the clisrv gobj.
     *-----------------------------------------------------------*/
    if(json_object_size(priv->child_tree_filter) > 0) {
        /*--------------------------------*
         *      Legacy method
         *--------------------------------*/
        hgobj gobj_top = 0;
        hgobj gobj_bottom = 0;

        // obsolete: const char *op = kw_get_str(gobj, jn_child_tree_filter, "op", "find", 0);
        json_t *jn_filter = kw_get_dict(gobj, priv->child_tree_filter, "kw", 0, 0);
        gobj_top = find_free_channel(gobj, jn_filter);
        if(!gobj_top) {
            note_refused_connection(gobj, REFUSAL_NO_FREE_CHANNEL, peername);
            close(fd_clisrv);
            return 0;
        }

        gobj_bottom = gobj_last_bottom_gobj(gobj_top);
        if(!gobj_bottom) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_CONNECT_DISCONNECT,
                "msg",          "%s", "TCP_S: Connection not accepted: no gobj_bottom found",
                "msg2",         "%s", "🌐TCP_S: Connection not accepted: no gobj_bottom  found",
                "lHost",        "%s", gobj_read_str_attr(gobj, "lHost"),
                "lPort",        "%s", gobj_read_str_attr(gobj, "lPort"),
                NULL
            );
            close(fd_clisrv);
            return 0;
        }

        priv->tconnxs++;

        if(trace_level & TRACE_ACCEPTED) {
            const char *top_tree = gobj_full_name(gobj_top);
            const char *bottom_tree = gobj_full_name(gobj_bottom);
            gobj_log_info(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_CONNECT_DISCONNECT,
                "msg",          "%s", "Clisrv accepted",
                "msg2",         "%s", "🌐TCP_S: Clisrv accepted...🔷👍",
                "top_tree",     "%s", top_tree,
                "bottom_tree",  "%s", bottom_tree,
                NULL
            );
        }

        /*----------------------------------------*
         *  Create the clisrv gobj if not exist
         *----------------------------------------*/
        hgobj clisrv = NULL;
        if(gobj_gclass_name(gobj_bottom) != C_TCP) {
            /*
             *  Legacy method, create a volatil tcp gobj
             */
            json_t *kw_clisrv = json_deep_copy(priv->clisrv_kw);
            if(!kw_clisrv) {
                kw_clisrv = json_object();
            }

            /*-------------------*
             *  Name of clisrv
             *-------------------*/
            char xname[80];
            snprintf(xname, sizeof(xname), "clisrv-%"JSON_INTEGER_FORMAT,
                priv->tconnxs
            );

            clisrv = gobj_create_volatil(
                xname, // the same name as the filter.
                C_TCP,
                kw_clisrv,
                gobj_bottom
            );
            gobj_set_bottom_gobj(gobj_bottom, clisrv);

            /*
             *  srvsock needs to know of disconnected event
             *  for deleting gobjs or do statistics TODO sure? review
             */
            // TODO json_t *kw_subs = json_pack("{s:{s:b}}", "__config__", "__hard_subscription__", 1);
            //  gobj_subscribe_event(clisrv, EV_STOPPED, kw_subs, gobj);
        } else {
            clisrv = gobj_bottom;
        }

        gobj_write_pointer_attr(clisrv, "ytls", priv->ytls);
        gobj_write_bool_attr(clisrv, "use_ssl", priv->use_ssl);
        gobj_write_bool_attr(clisrv, "__clisrv__", TRUE);
        gobj_write_integer_attr(clisrv, "fd_clisrv", fd_clisrv);
        gobj_write_pointer_attr(clisrv, "tcp_s", gobj);

        gobj_start(clisrv); // this call set_connected(clisrv);

    } else {
        /*-------------------------------------------*
         *      New method
         *  WARNING Connection cannot come by here!!
         *-------------------------------------------*/
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_CONNECT_DISCONNECT,
            "msg",          "%s", "TCP_S: child_tree_filter NULL",
            "msg2",         "%s", "🌐TCP_S: child_tree_filter NULL",
            "lHost",        "%s", gobj_read_str_attr(gobj, "lHost"),
            "lPort",        "%s", gobj_read_str_attr(gobj, "lPort"),
            NULL
        );
        close(fd_clisrv);
        return 0;
    }

    return 0;
}

/***************************************************************************
 *  What the certificates of `crypto` are: the config (trace_tls included:
 *  a change of it is applied by the reload) and, for each file it names,
 *  its inode, size, mtime and ctime. A start again reloads them only when
 *  this changed: a pause and a play of a yuno must not say "TLS
 *  certificates reloaded" each time. Taken BEFORE a load, so a file
 *  swapped between the load and the stat is not recorded as loaded. The
 *  system CA bundle (ssl_use_system_ca) is not in it: its update is not
 *  seen, reload-certs applies it. Return is yours.
 ***************************************************************************/
PRIVATE json_t *certs_fingerprint(json_t *jn_crypto)
{
    json_t *fingerprint = json_object();
    json_t *jn_config = json_deep_copy(jn_crypto);
    json_object_set_new(fingerprint, "crypto", jn_config? jn_config : json_null());

    const char *files[] = {"ssl_certificate", "ssl_certificate_key", "ssl_trusted_certificate", 0};
    for(int i=0; files[i]; i++) {
        const char *path = kw_get_str(0, jn_crypto, files[i], "", 0);
        if(empty_string(path)) {
            continue;
        }
        struct stat st;
        char id[128] = "missing";
        if(stat(path, &st) == 0) {
            snprintf(id, sizeof(id), "%lu:%lld:%lld.%09ld:%lld.%09ld",
                (unsigned long)st.st_ino,
                (long long)st.st_size,
                (long long)st.st_mtim.tv_sec,
                (long)st.st_mtim.tv_nsec,
                (long long)st.st_ctim.tv_sec,   // cp -p, touch -r, rsync set the mtime; nothing sets the ctime
                (long)st.st_ctim.tv_nsec
            );
        }
        json_object_set_new(fingerprint, files[i], json_string(id));
    }
    return fingerprint;
}

/***************************************************************************
 *  Read the current 'crypto' attribute, build a jn_crypto payload (as
 *  mt_start does) and invoke ytls_reload_certificates(). Returns 0 on
 *  success, -1 on failure (old ytls kept intact).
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

    json_t *fingerprint = certs_fingerprint(jn_crypto);
    int ret = ytls_reload_certificates(priv->ytls, jn_crypto);
    if(ret == 0) {
        JSON_DECREF(priv->certs_loaded)
        priv->certs_loaded = fingerprint;
        gobj_log_info(gobj, 0,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "TLS certificates reloaded successfully",
            "url",          "%s", priv->url ? priv->url : "",
            NULL
        );
    } else {
        JSON_DECREF(fingerprint)    // Error already logged: the previous certificates are kept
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
 *  Reload TLS certificates from the current 'crypto' attribute.
 ***************************************************************************/
PRIVATE json_t *cmd_reload_certs(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->tls_retry_msec > 0 && gobj_is_running(gobj) && gobj_in_this_state(gobj, ST_STOPPED)) {
        /*
         *  No TLS context yet: load it now, and listen
         */
        clear_timeout(priv->gobj_timer);
        if(start_listening(gobj) < 0) {
            // Error already logged
        }
        if(!priv->ytls) {
            return msg_iev_build_response(gobj,
                -1,
                json_sprintf("%s: TLS context cannot be loaded (check logs): not listening, trying again",
                    gobj_yuno_role_plus_name()
                ),
                0,
                0,
                kw
            );
        }
        return msg_iev_build_response(gobj,
            0,
            json_sprintf("%s: TLS context loaded: listening", gobj_yuno_role_plus_name()),
            0,
            0,
            kw
        );
    }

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
 *  Introspect the currently loaded TLS server certificate and include
 *  `days_remaining` so operators and the expiry monitor can use the same
 *  output.
 ***************************************************************************/
PRIVATE json_t *cmd_view_cert(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->use_ssl && !priv->ytls) {
        return msg_iev_build_response(gobj,
            -1,
            json_sprintf("%s: TLS server without its TLS context: not listening",
                gobj_yuno_role_plus_name()
            ),
            0,
            0,
            kw
        );
    }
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

    /* Derived field: days remaining (negative = already expired). */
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
 *  A clisrv of this server (new method) stopped: it may end a stop of this
 *  server. Nothing is counted here: `connxs` is read from the clisrvs
 *  (count_connections()). Up to 7.25.20 this decremented a count that
 *  nobody read, for a stop nobody sent.
 ***************************************************************************/
PRIVATE int ac_clisrv_stopped(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    if(gobj_in_this_state(gobj, ST_WAIT_STOPPED)) {
        end_of_stop(gobj);
    }
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The accept of a clisrv of this server (new method) failed by itself:
 *  the clisrv keeps its accept, stopped, and the server says it and starts
 *  it again later (accept_failed()).
 ***************************************************************************/
PRIVATE int ac_accept_failed(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    accept_failed(gobj, (int)kw_get_int(gobj, kw, "errno", 0, KW_REQUIRED));

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  A clisrv asked to start its accept again (accept_again()) took a
 *  connection, its first since
 ***************************************************************************/
PRIVATE int ac_accept_recovered(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    accept_recovered(gobj);

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The stop that a start waited for ended: listen. A stop that came after
 *  that start took it back (start_pending cleared), and a start after it
 *  listened by itself: then there is nothing to do.
 ***************************************************************************/
PRIVATE int ac_listen_again(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->start_pending && gobj_is_running(gobj) && gobj_in_this_state(gobj, ST_STOPPED)) {
        priv->start_pending = FALSE;
        if(start_listening(gobj) < 0) {
            // Error already logged
        }
    }
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  A retry of a listen whose address was in use (listen_again_later()), of
 *  a TLS context (tls_again_later()), of a listen that failed
 *  (listen_failed()), or, listening, of an accept that failed
 *  (accept_failed()). A stop in between took it back.
 ***************************************************************************/
PRIVATE int ac_listen_retry(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->accept_retry_armed && gobj_is_running(gobj) && gobj_in_this_state(gobj, ST_IDLE)) {
        accept_again(gobj);
    } else if(priv->listen_retries > 0 && gobj_is_running(gobj) && gobj_in_this_state(gobj, ST_STOPPED)) {
        if(start_listening(gobj) < 0) {
            // Error already logged
        }
    } else if(priv->tls_retry_msec > 0 && gobj_is_running(gobj) && gobj_in_this_state(gobj, ST_STOPPED)) {
        if(try_tls_again(gobj) < 0) {
            // Error already logged
        }
    } else if(priv->listen_backoff_msec > 0 && gobj_is_running(gobj) && gobj_in_this_state(gobj, ST_STOPPED)) {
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
    .mt_writing = mt_writing,
    .mt_destroy = mt_destroy,
    .mt_start = mt_start,
    .mt_stop = mt_stop,
    .mt_reading = mt_reading,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_TCP_S);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/
GOBJ_DEFINE_EVENT(EV_LISTEN_AGAIN);   // a start that waited for the end of a stop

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
        {EV_STOPPED,            ac_clisrv_stopped,       0},
        {EV_LISTEN_AGAIN,       ac_listen_again,         0},
        {EV_TIMEOUT,            ac_listen_retry,         0},
        {0,0,0}
    };
    ev_action_t st_wait_stopped[] = {
        {EV_STOPPED,            ac_clisrv_stopped,       0},
        {EV_LISTEN_AGAIN,       ac_listen_again,         0},
        {EV_TIMEOUT,            ac_listen_retry,         0},
        {0,0,0}
    };
    ev_action_t st_idle[] = {
        {EV_STOPPED,            ac_clisrv_stopped,       0},
        {EV_LISTEN_AGAIN,       ac_listen_again,         0},
        {EV_TIMEOUT,            ac_listen_retry,         0},
        {EV_ACCEPT_FAILED,      ac_accept_failed,        0},
        {EV_ACCEPT_RECOVERED,   ac_accept_recovered,     0},
        {0,0,0}
    };

    states_t states[] = {
        {ST_STOPPED,            st_stopped},
        {ST_WAIT_STOPPED,       st_wait_stopped},
        {ST_IDLE,               st_idle},
        {0, 0}
    };

    event_type_t event_types[] = {
        {EV_STOPPED,        0},
        {EV_LISTEN_AGAIN,   0},
        {EV_TIMEOUT,        0},
        {EV_ACCEPT_FAILED,  0},
        {EV_ACCEPT_RECOVERED, 0},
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
        0,  // lmt,
        attrs_table,
        sizeof(PRIVATE_DATA),
        0,  // authz_table,
        command_table,
        s_user_trace_level,
        0 // gclass_flag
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
PUBLIC int register_c_tcp_s(void)
{
    return create_gclass(C_TCP_S);
}
