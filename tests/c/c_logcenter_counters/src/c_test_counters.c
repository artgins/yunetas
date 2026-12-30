/***********************************************************************
 *          C_TEST_COUNTERS.C
 *
 *          Driver of the logcenter test: what its counters count.
 *
 *          The yuno has two services: `logcenter` (C_LOGCENTER, compiled
 *          into this test, on LOGCENTER_URL, with a log file of 1 MB at
 *          most and send_summary_disabled) and this driver, the default one.
 *
 *          1. The lost records. The driver sends INFO records:
 *              - three with each of two udp handlers of this process
 *                (udpc_open()), in turns: each handler numbers its own, so
 *                none is lost. Up to 7.44.5 the sequence was one for the
 *                process, and each handler left gaps
 *              - from a plain socket, with the sequence it chooses:
 *                  5, 6    the first one seen loses nothing
 *                  9       two lost: the WARNING, `records` 2
 *                  8       it was late: one lost
 *                  12      two more lost, inside the minute: not said
 *                  0, 1    another process with the same port
 *             The stats and display-summary must say Lost 4, Info 17, and
 *             Warning 1: the WARNING of logcenter itself.
 *
 *          2. A new log file. The file is made longer than its maximum, so
 *             the next record begins another one, and the counters begin
 *             with it: Info 1, Lost 0, and the summary has that record
 *             alone. Up to 7.44.5, with send_summary_disabled, they went on
 *             adding up until reset-counters or a restart.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>
#include <stdio.h>
#include <inttypes.h>
#include <errno.h>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include "c_test_counters.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define POLL_MSEC   50
#define MAX_POLLS   100     /* 5 s, below logcenter's first disk and memory check (10 s) */

/***************************************************************************
 *              Structures
 ***************************************************************************/

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE void send_record(hgobj gobj, int priority_byte, uint32_t sequence, const char *body);
PRIVATE void send_bytes(hgobj gobj, const char *bf, size_t len);
PRIVATE BOOL counters_are(
    hgobj gobj,
    int info,
    int lost,
    int warning,
    const char *expected_infos,
    BOOL verbose
);

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type------------name----------------flag----------------default-----description--*/
SDATA (DTP_POINTER,     "user_data",        0,                  0,          "user data"),
SDATA (DTP_POINTER,     "user_data2",       0,                  0,          "more user data"),
SDATA (DTP_POINTER,     "subscriber",       0,                  0,          "subscriber of output-events. Not a child gobj."),
SDATA_END()
};

/*---------------------------------------------*
 *      GClass trace levels
 *---------------------------------------------*/
PRIVATE const trace_level_t s_user_trace_level[16] = {
{0, 0},
};

/*---------------------------------------------*
 *              Private data
 *---------------------------------------------*/
typedef struct _PRIVATE_DATA {
    hgobj timer;
    int peer_fd;
    udpc_t handlers[2];
    BOOL sent;
    int phase;              // 0: the lost records; 1: the new file
    int polls;
    struct sockaddr_in server_addr;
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

    priv->peer_fd = -1;
    priv->timer = gobj_create_pure_child(gobj_name(gobj), C_TIMER, 0, gobj);
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->peer_fd >= 0) {
        close(priv->peer_fd);
        priv->peer_fd = -1;
    }
    for(int i=0; i<2; i++) {
        udpc_close(priv->handlers[i]);
        priv->handlers[i] = NULL;
    }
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
 *  The default service plays BEFORE the autoplay services: logcenter does
 *  not listen yet, so nothing is sent here.
 ***************************************************************************/
PRIVATE int mt_play(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    set_timeout(priv->timer, 200);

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
 *  One record in the sender's format, with its crc, and the NUL that ends
 *  a frame for C_GSS_UDP_S
 ***************************************************************************/
PRIVATE void send_record(hgobj gobj, int priority_byte, uint32_t sequence, const char *body)
{
    char frame[512];
    char head[12];
    uint32_t crc = 0;

    snprintf(head, sizeof(head), "%c%08"PRIX32, priority_byte, sequence);
    for(size_t i=0; i<strlen(head); i++) {
        crc += (uint32_t)(unsigned char)head[i];
    }
    for(size_t i=0; i<strlen(body); i++) {
        crc += (uint32_t)(unsigned char)body[i];
    }
    snprintf(frame, sizeof(frame), "%s%s%08"PRIX32, head, body, crc);

    send_bytes(gobj, frame, strlen(frame) + 1);
}

/***************************************************************************
 *  One datagram, as it is
 ***************************************************************************/
PRIVATE void send_bytes(hgobj gobj, const char *bf, size_t len)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(sendto(priv->peer_fd, bf, len, 0,
            (struct sockaddr *)&priv->server_addr, sizeof(priv->server_addr)) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "TEST: sendto() FAILED",
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
    }
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  First: send the records. Then: ask the stats until the last one is in
 ***************************************************************************/
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->sent) {
        priv->sent = TRUE;

        memset(&priv->server_addr, 0, sizeof(priv->server_addr));
        priv->server_addr.sin_family = AF_INET;
        priv->server_addr.sin_port = htons(LOGCENTER_PORT);
        priv->server_addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

        priv->peer_fd = socket(AF_INET, SOCK_DGRAM, 0);
        if(priv->peer_fd < 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "TEST: socket() FAILED",
                "errno",        "%d", errno,
                "serrno",       "%s", strerror(errno),
                NULL
            );
            set_yuno_must_die();
            KW_DECREF(kw)
            return -1;
        }

        for(int i=0; i<2; i++) {
            priv->handlers[i] = udpc_open(LOGCENTER_URL, 0, 0, 0, 0, OUTPUT_FORMAT_YUNETA, FALSE);
        }
        for(int n=0; n<3; n++) {
            for(int i=0; i<2; i++) {
                char body[80];
                snprintf(body, sizeof(body), "{\"msgset\":\"Test\",\"msg\":\"h%d\"}", i+1);
                if(udpc_write(priv->handlers[i], LOG_INFO, body, strlen(body)) < 0) {
                    gobj_log_error(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_SYSTEM,
                        "msg",          "%s", "TEST: udpc_write() FAILED",
                        NULL
                    );
                }
            }
        }

        const uint32_t sequences[] = {5, 6, 9, 8, 12, 0, 1, 2000002, 7, 7, 9};
        for(size_t i=0; i<ARRAY_SIZE(sequences); i++) {
            char body[80];
            snprintf(body, sizeof(body), "{\"msgset\":\"Test\",\"msg\":\"s%d\"}", (int)sequences[i]);
            send_record(gobj, '6', sequences[i], body);
        }

        set_timeout(priv->timer, POLL_MSEC);
        KW_DECREF(kw)
        return 0;
    }

    int info = priv->phase == 0? 17:1;
    int lost = priv->phase == 0? 4:0;
    int warning = priv->phase == 0? 1:0;    // its own, of the records lost
    const char *infos = priv->phase == 0?
        "{'Test': {'h1': 3, 'h2': 3, 's5': 1, 's6': 1, 's9': 2, 's8': 1, 's12': 1, "
        "'s0': 1, 's1': 1, 's2000002': 1, 's7': 2}}":
        "{'Test': {'a new file': 1}}";

    BOOL last_poll = ++priv->polls >= MAX_POLLS;
    if(!counters_are(gobj, info, lost, warning, infos, last_poll)) {
        if(!last_poll) {
            set_timeout(priv->timer, POLL_MSEC);
            KW_DECREF(kw)
            return 0;
        }
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST: the counters are not the ones expected",
            "phase",        "%d", priv->phase,
            NULL
        );
        set_yuno_must_die();
        KW_DECREF(kw)
        return 0;
    }

    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INFO,
        "msg",          "%s", priv->phase == 0?
            "TEST: the lost records are counted":
            "TEST: the counters are of the new file",
        NULL
    );

    if(priv->phase == 0) {
        priv->phase = 1;
        priv->polls = 0;
        if(truncate(LOG_FILE, 1024*1024 + 1) < 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "TEST: truncate() FAILED",
                "errno",        "%d", errno,
                "serrno",       "%s", strerror(errno),
                NULL
            );
        }
        send_record(gobj, '6', 2, "{\"msgset\":\"Test\",\"msg\":\"a new file\"}");
        set_timeout(priv->timer, POLL_MSEC);
    } else {
        set_yuno_must_die();
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Do the stats and display-summary give these counters, and these infos?
 *  (json with single quotes). What they give is printed at the last poll.
 ***************************************************************************/
PRIVATE BOOL counters_are(
    hgobj gobj,
    int info,
    int lost,
    int warning,
    const char *expected_infos,
    BOOL verbose
)
{
    hgobj logcenter = gobj_find_service("logcenter", TRUE);
    char bf[512];

    json_t *jn_stats = gobj_stats(logcenter, "", json_object(), gobj);
    json_t *jn_resp = gobj_command(logcenter, "display-summary", json_object(), gobj);
    json_t *jn_data = kw_get_dict(gobj, jn_resp, "data", 0, 0);

    snprintf(bf, sizeof(bf), "%s", expected_infos);
    helper_quote2doublequote(bf);
    json_t *jn_infos = string2json(bf, TRUE);
    json_t *jn_counters = json_pack("{s:i, s:i, s:i, s:i, s:i, s:i, s:i, s:i, s:i}",
        "Alert", 0, "Critical", 0, "Error", 0, "Warning", warning, "Info", info,
        "Debug", 0, "Audit", 0, "Monitor", 0, "Lost", lost
    );

    BOOL ret = json_equal(json_object_get(jn_stats, "data"), jn_counters) &&
        json_equal(json_object_get(jn_data, "Global Counters"), jn_counters) &&
        json_equal(json_object_get(jn_data, "Global Infos"), jn_infos);
    if(!ret && verbose) {
        char *s_stats = json2uglystr(jn_stats);
        char *s_resp = json2uglystr(jn_resp);
        printf("TEST: stats %s\n      summary %s\n      expected Info %d, Lost %d, Warning %d, %s\n",
            s_stats, s_resp, info, lost, warning, bf
        );
        GBMEM_FREE(s_stats)
        GBMEM_FREE(s_resp)
    }

    JSON_DECREF(jn_counters)
    JSON_DECREF(jn_infos)
    JSON_DECREF(jn_stats)
    JSON_DECREF(jn_resp)
    return ret;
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
    .mt_play = mt_play,
    .mt_pause = mt_pause,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_TEST_COUNTERS);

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
    ev_action_t st_idle[] = {
        {EV_TIMEOUT,            ac_timeout,         0},
        {0, 0, 0}
    };

    states_t states[] = {
        {ST_IDLE,               st_idle},
        {0, 0}
    };

    event_type_t event_types[] = {
        {EV_TIMEOUT,            0},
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
        0,  // command_table,
        s_user_trace_level,
        0   // gcflag_t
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
PUBLIC int register_c_test_counters(void)
{
    return create_gclass(C_TEST_COUNTERS);
}
