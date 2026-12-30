/***********************************************************************
 *          C_TEST_REFUSED_RECORDS.C
 *
 *          Driver of the logcenter test: records that logcenter refuses.
 *
 *          The yuno has two services: `logcenter` (C_LOGCENTER, compiled
 *          into this test, on LOGCENTER_URL) and this driver, the default
 *          one. From a plain UDP socket the driver sends, in this order
 *          (a record is in the sender's format, log_udp_handler.c, a NUL
 *          after it):
 *
 *              '6'  "record before"    filed: captured by the test
 *              5 NUL bytes, ONE datagram: five empty frames
 *                                      the WARNING "too short", records 1
 *              "6ABC"                  nothing (too short, inside the minute)
 *              0x20 {"msgset":"Test","msg":"bad cut   (not json either)
 *                                      the WARNING "invalid priority" ALONE:
 *                                      it goes BEFORE the records that are
 *                                      not json, or a parse of it would be
 *                                      hidden inside their minute
 *              '7'  {"msgset":"Test","msg":"debug cut (not json)
 *                                      nothing: DEBUG is not in the summary,
 *                                      so it is not parsed
 *              '2'  {"msgset":"Test","msg":"cut 1     (not json)
 *                                      the WARNING "not json", records 1,
 *                                      priority_byte 50 (not 32, not 55)
 *              '2'  {"msgset":"Test","msg":"cut 2     nothing
 *              '4'  {"msgset":1,"msg":"typed 1"}
 *                                      filed, and the WARNING "field of the
 *                                      wrong type", records 1
 *              '4'  {"msgset":"Test","msg":"path NOT FOUND typed 2","path":7}
 *                                      filed, nothing said
 *              '4'  {"msgset":"Queue","msg":"typed 3","queue_size":"big"}
 *                                      filed, nothing said
 *              '6'  "record after"     filed
 *
 *          The records that are not json and are parsed go as CRITICAL, a
 *          priority the capture of the test leaves out (main.c): what is
 *          not json it cannot match.
 *
 *          Then it asks logcenter's stats every 50 ms until Info is 2 (the
 *          records are processed in order, so the others are done by then),
 *          at most 5 s, and checks Critical is 2, Warning 7 (the 3 records
 *          and the 4 WARNINGs of logcenter itself) and Debug 1 (a record
 *          refused by its json or by a field is still counted by its
 *          priority) and the other four are 0.
 *
 *          Up to 7.33.0 each frame under 17 bytes was an ERROR "gbuffer too
 *          small" (six here), each record that is not json a WARNING
 *          "frame is not json" with a dump (four here, the DEBUG one and
 *          the one with the bad priority too), and each field of another
 *          type an ERROR "path MUST BE a json str" (or integer) with a
 *          stack (three here): this test is red there. The warning of each
 *          cause after the minute is not covered.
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
#include "c_test_refused_records.h"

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
    BOOL sent;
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

        send_record(gobj, '6',  1, "{\"msgset\":\"Test\",\"msg\":\"record before\"}");
        send_bytes(gobj, "\0\0\0\0\0", 5);
        send_bytes(gobj, "6ABC", 5);
        send_record(gobj, 0x20, 2, "{\"msgset\":\"Test\",\"msg\":\"bad cut");
        send_record(gobj, '7',  3, "{\"msgset\":\"Test\",\"msg\":\"debug cut");
        send_record(gobj, '2',  4, "{\"msgset\":\"Test\",\"msg\":\"cut 1");
        send_record(gobj, '2',  5, "{\"msgset\":\"Test\",\"msg\":\"cut 2");
        send_record(gobj, '4',  6, "{\"msgset\":1,\"msg\":\"typed 1\"}");
        send_record(gobj, '4',  7, "{\"msgset\":\"Test\",\"msg\":\"path NOT FOUND typed 2\",\"path\":7}");
        send_record(gobj, '4',  8, "{\"msgset\":\"Queue\",\"msg\":\"typed 3\",\"queue_size\":\"big\"}");
        send_record(gobj, '6',  9, "{\"msgset\":\"Test\",\"msg\":\"record after\"}");

        set_timeout(priv->timer, POLL_MSEC);
        KW_DECREF(kw)
        return 0;
    }

    json_t *jn_stats = gobj_stats(
        gobj_find_service("logcenter", TRUE),
        "",
        json_object(),
        gobj
    );
    json_int_t info = -1;
    if(jn_stats) {
        info = kw_get_int(gobj, jn_stats, "data`Info", -1, 0);
    }

    if(info < 2 && ++priv->polls < MAX_POLLS) {
        JSON_DECREF(jn_stats)
        set_timeout(priv->timer, POLL_MSEC);
        KW_DECREF(kw)
        return 0;
    }

    const char *wrong = NULL;
    if(info != 2) {
        wrong = "Info";
    } else {
        const struct {
            const char *name;
            json_int_t count;
        } counters[] = {
            {"Critical", 2}, {"Warning", 3 + 4}, {"Debug", 1},
            {"Alert", 0}, {"Error", 0}, {"Audit", 0}, {"Monitor", 0},
            {NULL, 0}
        };
        for(int i=0; counters[i].name; i++) {
            char path[32];
            snprintf(path, sizeof(path), "data`%s", counters[i].name);
            if(kw_get_int(gobj, jn_stats, path, -1, 0) != counters[i].count) {
                wrong = counters[i].name;
                break;
            }
        }
    }

    if(wrong) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST: logcenter's stats are not those of the records it files",
            "counter",      "%s", wrong,
            "info",         "%d", (int)info,
            "polls",        "%d", priv->polls,
            NULL
        );
    } else {
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "TEST: logcenter counted the records it files and said each refusal once",
            NULL
        );
    }

    JSON_DECREF(jn_stats)
    set_yuno_must_die();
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
    .mt_play = mt_play,
    .mt_pause = mt_pause,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_TEST_REFUSED_RECORDS);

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
PUBLIC int register_c_test_refused_records(void)
{
    return create_gclass(C_TEST_REFUSED_RECORDS);
}
