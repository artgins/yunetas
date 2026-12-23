/***********************************************************************
 *          c_perf_qiogate.c
 *          Perf_qiogate GClass.
 *
 *          Benchmark of a C_QIOGATE: what a message pays to be queued in
 *          its persistent queue (a timeranger2 topic), sent to the bottom
 *          side, and acked. It is the way out of a yuno that must not lose
 *          a message: a gate to another node, to a database.
 *
 *          The gate is the service `gate`, with a C_PERF_QSINK as its
 *          bottom side in the place of the channel to a peer: the sink
 *          takes each message and acks it when this gclass tells it to.
 *          `messages` messages (100 000) of 13 fields go through in each
 *          case. One case per timeout of its timer, so the loop runs
 *          between two:
 *            ack_each     each message is acked before the next one is
 *                         sent: one pending ack at most
 *            ack_batch    the acks arrive in batches of `batch` (100): the
 *                         gate holds up to `batch` pending acks
 *          Each case prints one line of JSON (see main.c) and the yuno
 *          dies after the last one. A case that leaves a message in the
 *          queue, or a pending ack, or whose sink did not get every
 *          message, is logged as an ERROR, and main.c counts them. The
 *          queue lives in ~/tests_yuneta/perf_qiogate and is removed at
 *          the end.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <stdio.h>
#include <limits.h>
#include <string.h>
#include <time.h>

#include "c_perf_qiogate.h"
#include "c_perf_qsink.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define BENCH       "perf_qiogate"
#define DATABASE    "perf_qiogate"  // under ~/tests_yuneta
#define STEPS       4

/***************************************************************************
 *              Structures
 ***************************************************************************/

/***************************************************************************
 *              Prototypes
 ***************************************************************************/

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
PRIVATE json_t *cmd_help(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_authzs(hgobj gobj, const char *cmd, json_t *kw, hgobj src);

PRIVATE sdata_desc_t pm_help[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "cmd",          0,              0,          "command about you want help."),
SDATAPM (DTP_INTEGER,   "level",        0,              0,          "command search level in childs"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_authzs[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "authz",        0,              0,          "permission to search"),
SDATAPM (DTP_STRING,    "service",      0,              0,          "Service where to search the permission. If empty print all service's permissions"),
SDATA_END()
};

PRIVATE const char *a_help[] = {"h", "?", 0};

PRIVATE sdata_desc_t command_table[] = {
/*-CMD---type-----------name----------------alias---------------items-----------json_fn---------description---------- */
SDATACM (DTP_SCHEMA,    "help",             a_help,             pm_help,        cmd_help,       "Command's help"),
SDATACM2 (DTP_SCHEMA,   "authzs",           0,                  0,              pm_authzs,      cmd_authzs,     "Authorization's help"),
SDATA_END()
};

/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type--------name----------------flag----------------default-----description---------- */
SDATA (DTP_POINTER, "subscriber",       0,                  0,          "Subscriber of output-events"),
SDATA (DTP_INTEGER, "messages",         SDF_RD,             "100000",   "Messages of each case"),
SDATA (DTP_INTEGER, "batch",            SDF_RD,             "100",      "Messages sent between two rounds of acks, in the case ack_batch. Under max_pending_acks of the gate (10000)"),
SDATA_END()
};

/*---------------------------------------------*
 *      GClass trace levels
 *---------------------------------------------*/
enum {
    TRACE_MESSAGES = 0x0001,
};
PRIVATE const trace_level_t s_user_trace_level[16] = {
{"messages",        "Trace messages"},
{0, 0},
};

/*---------------------------------------------*
 *      GClass authz levels
 *---------------------------------------------*/
PRIVATE sdata_desc_t authz_table[] = {
/*-AUTHZ-- type---------name----------------flag----alias---items---description--*/
SDATA_END()
};

/*---------------------------------------------*
 *              Private data
 *---------------------------------------------*/
typedef struct _PRIVATE_DATA {
    hgobj timer;
    hgobj gobj_gate;
    hgobj gobj_sink;
    char path_root[PATH_MAX];
    char path_database[PATH_MAX];
    int messages;
    int batch;
    int step;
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

    priv->timer = gobj_create_pure_child(gobj_name(gobj), C_TIMER, 0, gobj);

    /*
     *  SERVICE subscription model
     */
    hgobj subscriber = (hgobj)gobj_read_pointer_attr(gobj, "subscriber");
    if(subscriber) {
        gobj_subscribe_event(gobj, NULL, NULL, subscriber);
    } else if(gobj_is_pure_child(gobj)) {
        subscriber = gobj_parent(gobj);
        gobj_subscribe_event(gobj, NULL, NULL, subscriber);
    }

    build_path(priv->path_root, sizeof(priv->path_root), getenv("HOME"), "tests_yuneta", NULL);
    mkrdir(priv->path_root, 02770);
    build_path(priv->path_database, sizeof(priv->path_database), priv->path_root, DATABASE, NULL);
    rmrdir(priv->path_database);

    /*
     *  Do copy of heavy used parameters, for quick access.
     *  HACK The writable attributes must be repeated in mt_writing method.
     */
    SET_PRIV(messages,              (int)gobj_read_integer_attr)
    SET_PRIV(batch,                 (int)gobj_read_integer_attr)
    if(priv->batch < 1) {
        priv->batch = 1;
    }
    priv->messages -= priv->messages % 100;     // whole batches in save_batch_100
}

/***************************************************************************
 *      Framework Method writing
 ***************************************************************************/
PRIVATE void mt_writing(hgobj gobj, const char *path)
{
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*
     *  The children, the gate and its queue, are destroyed before this
     */
    rmrdir(priv->path_database);
}

/***************************************************************************
 *      Framework Method start
 ***************************************************************************/
PRIVATE int mt_start(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_start(priv->timer);

    return 0;
}

/***************************************************************************
 *      Framework Method stop
 ***************************************************************************/
PRIVATE int mt_stop(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    clear_timeout(priv->timer);
    gobj_stop(priv->timer);

    return 0;
}

/***************************************************************************
 *      Framework Method play
 ***************************************************************************/
PRIVATE int mt_play(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*
     *  No alert of a growing queue, no refusal on a disk with little
     *  free space: the run must not depend on the machine's disk
     */
    json_t *kw_gate = json_pack("{s:s, s:s, s:s, s:s, s:s, s:i, s:i}",
        "tranger_path", priv->path_root,
        "tranger_database", DATABASE,
        "topic_name", "msgs",
        "tkey", "tm",
        "system_flag", "sf_string_key",
        "alert_queue_size", 0,
        "min_free_disk_percentage", 0
    );
    priv->gobj_gate = gobj_create_service(
        "gate",
        C_QIOGATE,
        kw_gate,
        gobj
    );
    priv->gobj_sink = gobj_create_pure_child("sink", C_PERF_QSINK, 0, priv->gobj_gate);
    gobj_set_bottom_gobj(priv->gobj_gate, priv->gobj_sink);

    gobj_start(priv->gobj_gate);    // it opens its queue
    gobj_start(priv->gobj_sink);    // EV_ON_OPEN: the gate sends what it queues

    set_timeout(priv->timer, 100);

    return 0;
}

/***************************************************************************
 *      Framework Method pause
 ***************************************************************************/
PRIVATE int mt_pause(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    clear_timeout(priv->timer);
    gobj_stop(priv->gobj_sink);     // EV_ON_CLOSE
    gobj_stop(priv->gobj_gate);

    return 0;
}




                    /***************************
                     *      Commands
                     ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_help(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    KW_INCREF(kw);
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
 *
 ***************************************************************************/
PRIVATE json_t *cmd_authzs(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    KW_INCREF(kw)
    json_t *jn_resp = gobj_build_authzs_doc(gobj, cmd, kw);
    return msg_iev_build_response(
        gobj,
        0,
        0,
        0,
        jn_resp,
        kw  // owned
    );
}




                    /***************************
                     *      Local Methods
                     ***************************/




/***************************************************************************
 *  A message as a device sends them: 13 fields, about 230 bytes of json
 ***************************************************************************/
PRIVATE json_t *one_message(json_int_t n)
{
    return json_pack(
        "{s:s, s:I, s:I, s:f, s:f, s:i, s:i, s:i, s:b, s:s, s:{s:i, s:i, s:s}}",
        "id", "860000000000001",
        "n", n,
        "tm", (json_int_t)(1700000000 + n),
        "latitude", 40.416775 + (double)n/1000000,
        "longitude", -3.703790,
        "speed", 87,
        "heading", 270,
        "altitude", 655,
        "gps_fixed", 1,
        "event", "TRACKING",
        "io",
            "battery", 4100,
            "odometer", 123456,
            "status", "moving"
    );
}

/***************************************************************************
 *  One case: `messages` messages sent to the gate, their acks told in
 *  rounds of `batch`, and saved by it `save_batch` in each write
 ***************************************************************************/
PRIVATE void run_case(hgobj gobj, const char *name, int batch, int save_batch)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_write_integer_attr(priv->gobj_gate, "save_batch_msgs", save_batch);

    json_int_t received0 = gobj_read_integer_attr(priv->gobj_sink, "received");
    int failed = 0;

    struct timespec t0, t1, c0, c1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &c0);
    for(int i = 1; i <= priv->messages; i++) {
        if(gobj_send_event(priv->gobj_gate, EV_SEND_MESSAGE, one_message(i), gobj) < 0) {
            failed++;   // Error already logged
        }
        if(i % batch == 0) {
            gobj_send_event(priv->gobj_sink, EV_PERF_ACK, 0, gobj);
        }
    }
    gobj_send_event(priv->gobj_sink, EV_PERF_ACK, 0, gobj);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &c1);
    double seconds = (double)(t1.tv_sec - t0.tv_sec) + (double)(t1.tv_nsec - t0.tv_nsec)/1e9;
    double cpu = (double)(c1.tv_sec - c0.tv_sec) + (double)(c1.tv_nsec - c0.tv_nsec)/1e9;

    json_int_t received = gobj_read_integer_attr(priv->gobj_sink, "received") - received0;
    json_int_t in_queue = gobj_read_integer_attr(priv->gobj_gate, "msgs_in_queue");
    json_int_t pending_acks = gobj_read_integer_attr(priv->gobj_gate, "pending_acks");
    if(failed || received != priv->messages || in_queue != 0 || pending_acks != 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "perf_qiogate FAILED: not every message was sent and acked",
            "case",         "%s", name,
            "messages",     "%d", priv->messages,
            "failed",       "%d", failed,
            "received",     "%ld", (long)received,
            "msgs_in_queue","%ld", (long)in_queue,
            "pending_acks", "%ld", (long)pending_acks,
            NULL
        );
    }

    printf("{\"bench\": \"%s\", \"case\": \"%s\", \"seconds\": %.6f, \"cpu_seconds\": %.6f, "
        "\"ops\": %d, \"us_per_op\": %.3f, \"cpu_us_per_op\": %.3f, \"batch\": %d}\n",
        BENCH, name, seconds, cpu, priv->messages,
        priv->messages > 0? seconds*1e6/priv->messages : 0.0,
        priv->messages > 0? cpu*1e6/priv->messages : 0.0,
        batch
    );
    fflush(stdout);
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  ONE case per timeout: the loop runs between two
 ***************************************************************************/
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    switch(priv->step) {
        case 0:
            run_case(gobj, "ack_each", 1, 1);
            break;
        case 1:
            run_case(gobj, "ack_batch", priv->batch, 1);
            break;
        case 2:
            run_case(gobj, "save_batch_20", priv->batch, 20);
            break;
        case 3:
            run_case(gobj, "save_batch_100", priv->batch, 100);
            break;
        default:
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "Timeout after the last case",
                "step",         "%d", priv->step,
                NULL
            );
            KW_DECREF(kw)
            return -1;
    }
    priv->step++;

    if(priv->step < STEPS) {
        set_timeout(priv->timer, 10);
    } else {
        set_yuno_must_die();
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
    .mt_create  = mt_create,
    .mt_destroy = mt_destroy,
    .mt_start   = mt_start,
    .mt_stop    = mt_stop,
    .mt_play    = mt_play,
    .mt_pause   = mt_pause,
    .mt_writing = mt_writing,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_PERF_QIOGATE);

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

    /*------------------------*
     *      States
     *------------------------*/
    ev_action_t st_idle[] = {
        {EV_TIMEOUT,                ac_timeout,              0},
        {0,0,0}
    };

    states_t states[] = {
        {ST_IDLE, st_idle},
        {0, 0}
    };

    /*------------------------*
     *      Events
     *------------------------*/
    event_type_t event_types[] = {
        {EV_TIMEOUT,                0},
        {NULL, 0}
    };

    /*----------------------------------------*
     *          Register GClass
     *----------------------------------------*/
    __gclass__ = gclass_create(
        gclass_name,
        event_types,
        states,
        &gmt,
        0, // local methods
        attrs_table,
        sizeof(PRIVATE_DATA),
        authz_table,
        command_table,
        s_user_trace_level,
        0 // gcflags
    );
    if(!__gclass__) {
        return -1;
    }

    return 0;
}

/***************************************************************************
 *              Public access
 ***************************************************************************/
PUBLIC int register_c_perf_qiogate(void)
{
    return create_gclass(C_PERF_QIOGATE);
}
