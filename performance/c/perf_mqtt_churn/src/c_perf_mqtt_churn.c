/***********************************************************************
 *          c_perf_mqtt_churn.c
 *          Perf_mqtt_churn GClass.
 *
 *          The client of perf_mqtt_churn (from perf_mqtt): what a device
 *          that comes and goes costs the broker and the client side.
 *            1. The timer fires: start the MQTT client (`__output_side__`)
 *            2. EV_ON_OPEN (CONNACK): subscribe to "perf/topic"
 *            3. EV_MQTT_SUBSCRIBE (SUBACK): drop the connection (the
 *               client sends its DISCONNECT, and closes its transport once
 *               the DISCONNECT is written)
 *            4. EV_ON_CLOSE: the next connection, from an event posted to
 *               itself (the close is published by the tree that connects)
 *          `connections` times, timed from the first CONNACK; then it
 *          dies. The client has Clean Start 1, the same client id in every
 *          connection, and the Session Expiry Interval 0xFFFFFFFF (the
 *          default `-1` of mqtt_session_expiry_interval): the broker opens
 *          its session, its subscription and its queues at each CONNECT,
 *          and the next CONNECT deletes them. An error fails it.
 *
 *          With `stored_sessions` N, N clients more, each one with its own
 *          client id, connect, subscribe and disconnect ONCE before the
 *          timed ones: their sessions stay in the broker, so the figure is
 *          the cost of a connection to a broker that holds N sessions.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <stdio.h>
#include <limits.h>
#include <string.h>

#include <c_mqtt_broker.h>
#include <c_prot_mqtt2.h>
#include "c_perf_mqtt_churn.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define TOPIC "perf/topic"
#define TIMED_CLIENT_ID "perf_client_1"

/***************************************************************************
 *              Structures
 ***************************************************************************/

/***************************************************************************
 *              Prototypes
 ***************************************************************************/

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
extern time_measure_t time_measure;

/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type--------name----------------flag----------------default-----description---------- */
SDATA (DTP_POINTER, "subscriber",       0,                  0,          "Subscriber of output-events"),
SDATA (DTP_INTEGER, "connections",      SDF_RD,             "2000",     "Connections timed: CONNECT, SUBSCRIBE of one topic, DISCONNECT"),
SDATA (DTP_INTEGER, "stored_sessions",  SDF_RD,             "0",        "Sessions the broker holds before the timed connections: as many clients, each with its own client id, connect, subscribe and disconnect once, not timed"),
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
    hgobj gobj_output_side;
    hgobj gobj_prot;        // the MQTT protocol of the client: it holds the client id
    hgobj gobj_tcp;         // the transport of the client: it connects on demand
    json_int_t connections_max;
    json_int_t connections;
    json_int_t stored_sessions_max;
    json_int_t stored_sessions;
    struct timespec cpu_start;  // CPU time of the process at the first timed CONNACK
    BOOL subscribed;        // this connection got its SUBACK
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
    }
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

    gobj_stop(priv->timer);
    return 0;
}

/***************************************************************************
 *      Framework Method play
 ***************************************************************************/
PRIVATE int mt_play(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->gobj_output_side = gobj_find_service("__output_side__", TRUE);
    gobj_subscribe_event(priv->gobj_output_side, NULL, 0, gobj);

    hgobj bottom = priv->gobj_output_side;
    while(gobj_bottom_gobj(bottom)) {
        bottom = gobj_bottom_gobj(bottom);
        if(gobj_typeof_gclass(bottom, C_PROT_MQTT2)) {
            priv->gobj_prot = bottom;
        }
    }
    if(!priv->gobj_prot || !gobj_typeof_gclass(bottom, C_TCP)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "perf_mqtt_churn FAILED: the client is not a C_PROT_MQTT2 over a C_TCP",
            "bottom",       "%s", gobj_full_name(bottom),
            NULL
        );
        set_yuno_must_die();
        return -1;
    }
    priv->gobj_tcp = bottom;
    priv->connections_max = gobj_read_integer_attr(gobj, "connections");
    priv->stored_sessions_max = gobj_read_integer_attr(gobj, "stored_sessions");

    set_timeout(priv->timer, 500);

    return 0;
}

/***************************************************************************
 *      Framework Method pause
 ***************************************************************************/
PRIVATE int mt_pause(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    clear_timeout(priv->timer);
    return 0;
}




                    /***************************
                     *      Commands
                     ***************************/




                    /***************************
                     *      Local Methods
                     ***************************/




/***************************************************************************
 *  The client id of the next connection: a new one for each session to
 *  store, and always the same one for the timed connections
 ***************************************************************************/
PRIVATE void set_client_id(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char client_id[NAME_MAX];
    if(priv->stored_sessions < priv->stored_sessions_max) {
        snprintf(client_id, sizeof(client_id), "perf_stored_%ld", (long)priv->stored_sessions);
    } else {
        snprintf(client_id, sizeof(client_id), "%s", TIMED_CLIENT_ID);
    }
    gobj_write_str_attr(priv->gobj_prot, "mqtt_client_id", client_id);
}

/***************************************************************************
 *  The times of the timed connections, broker and client: the growth
 *  with the stored sessions shows in the CPU, the wall clock is mostly disk
 ***************************************************************************/
PRIVATE void print_times(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    struct timespec now;
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &now);
    double cpu = (double)(now.tv_sec - priv->cpu_start.tv_sec) +
        (double)(now.tv_nsec - priv->cpu_start.tv_nsec)/1e9;
    double seconds = (double)mt_get_time_ns(&time_measure)/1e9;

    printf("{\"bench\": \"perf_mqtt_churn\", \"case\": \"connect_subscribe_disconnect\", "
        "\"stored_sessions\": %ld, \"seconds\": %.6f, \"cpu_seconds\": %.6f, "
        "\"ops\": %ld, \"us_per_op\": %.3f, \"cpu_us_per_op\": %.3f}\n",
        (long)priv->stored_sessions,
        seconds, cpu, (long)priv->connections,
        priv->connections > 0? seconds*1e6/(double)priv->connections : 0.0,
        priv->connections > 0? cpu*1e6/(double)priv->connections : 0.0
    );
    fflush(stdout);
}

                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  The timer fired: start the MQTT client tree (initiate the connection)
 ***************************************************************************/
PRIVATE int ac_connect(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    set_client_id(gobj);
    gobj_start_tree(priv->gobj_output_side);

    JSON_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Connected (CONNACK): subscribe the topic
 ***************************************************************************/
PRIVATE int ac_on_open(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->connections == 0 && priv->stored_sessions == priv->stored_sessions_max) {
        clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &priv->cpu_start);
        MT_START_TIME(time_measure)
    }
    priv->subscribed = FALSE;

    json_t *kw_sub = json_pack("{s:[s], s:i, s:i}",
        "subs",     TOPIC,
        "qos",      0,
        "options",  0
    );
    json_t *kw_iev = iev_create(gobj, EV_MQTT_SUBSCRIBE, kw_sub);
    gobj_send_event(priv->gobj_output_side, EV_SEND_IEV, kw_iev, gobj);

    JSON_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Subscribed (SUBACK): disconnect. The drop of the gate makes the client
 *  send its DISCONNECT, and C_PROT_MQTT2 drops its transport when the
 *  DISCONNECT is written (ws_close()), as a device closes the connection
 *  after its DISCONNECT. Up to 7.33.0 the client waited `timeout_close`
 *  for the broker to close, and this driver dropped the C_TCP itself
 ***************************************************************************/
PRIVATE int ac_suback(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->subscribed = TRUE;
    gobj_send_event(priv->gobj_output_side, EV_DROP, json_object(), gobj);

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The connection closed: the next one, or the end. A close before the
 *  SUBACK is an error
 ***************************************************************************/
PRIVATE int ac_on_close(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->subscribed) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_APP,
            "msg",          "%s", "perf_mqtt_churn FAILED: connection closed before its SUBACK",
            "connections",  "%ld", (long)priv->connections,
            "stored_sessions", "%ld", (long)priv->stored_sessions,
            NULL
        );
        set_yuno_must_die();
        JSON_DECREF(kw)
        return 0;
    }
    priv->subscribed = FALSE;

    if(priv->stored_sessions < priv->stored_sessions_max) {
        priv->stored_sessions++;
    } else {
        priv->connections++;
    }
    if(priv->connections < priv->connections_max) {
        /*
         *  The close is published by the tree that must connect again:
         *  the next connection starts on the next turn of the loop
         */
        gobj_post_event(gobj, EV_PERF_NEXT_CONNECTION, 0, gobj);
    } else {
        MT_INCREMENT_COUNT(time_measure, priv->connections_max)
        MT_PRINT_TIME(time_measure, "mqtt connect, subscribe, disconnect")
        print_times(gobj);
        set_yuno_must_die();
    }

    JSON_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The next connection: the transport connects on demand
 *  (timeout_between_connections -1), and this client is who demands it
 ***************************************************************************/
PRIVATE int ac_next_connection(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    set_client_id(gobj);
    gobj_send_event(priv->gobj_tcp, EV_CONNECT, 0, gobj);

    JSON_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  A volatil child stopped: destroy it
 ***************************************************************************/
PRIVATE int ac_stopped(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    if(gobj_is_volatil(src)) {
        gobj_destroy(src);
    }

    JSON_DECREF(kw)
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
GOBJ_DEFINE_GCLASS(C_PERF_MQTT_CHURN);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/
GOBJ_DEFINE_EVENT(EV_PERF_NEXT_CONNECTION);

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
    /*
     *  ST_IDLE: the timer starts the client, then CONNACK (EV_ON_OPEN);
     *  between two connections, the next one
     */
    ev_action_t st_idle[] = {
        {EV_TIMEOUT,                ac_connect,             0},
        {EV_PERF_NEXT_CONNECTION,   ac_next_connection,     0},
        {EV_ON_OPEN,                ac_on_open,             ST_CONNECTED},
        {EV_STOPPED,                ac_stopped,             0},
        {0,0,0}
    };
    /*
     *  ST_CONNECTED: subscribe, and disconnect
     */
    ev_action_t st_connected[] = {
        {EV_MQTT_SUBSCRIBE,         ac_suback,              0},
        {EV_ON_CLOSE,               ac_on_close,            ST_IDLE},
        {EV_STOPPED,                ac_stopped,             0},
        {0,0,0}
    };

    states_t states[] = {
        {ST_IDLE,                   st_idle},
        {ST_CONNECTED,              st_connected},
        {0, 0}
    };

    /*------------------------*
     *      Events
     *------------------------*/
    event_type_t event_types[] = {
        {EV_TIMEOUT,                0},
        {EV_PERF_NEXT_CONNECTION,   0},
        {EV_ON_OPEN,                0},
        {EV_ON_CLOSE,               0},
        {EV_MQTT_SUBSCRIBE,         0},
        {EV_STOPPED,                0},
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
        0, // command_table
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
PUBLIC int register_c_perf_mqtt_churn(void)
{
    return create_gclass(C_PERF_MQTT_CHURN);
}
