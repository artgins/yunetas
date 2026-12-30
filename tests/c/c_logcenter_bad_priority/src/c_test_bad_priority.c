/***********************************************************************
 *          C_TEST_BAD_PRIORITY.C
 *
 *          Driver of the logcenter test: records with a bad priority.
 *
 *          The yuno has two services: `logcenter` (C_LOGCENTER, compiled
 *          into this test, on LOGCENTER_URL) and this driver, the default
 *          one. From a plain UDP socket the driver sends six records in
 *          the sender's format (log_udp_handler.c), a NUL after each:
 *
 *              '6'     "record before"     filed: captured by the test
 *              0x20    "bad 1"             the WARNING, records 1
 *              '/'     "bad 2"             nothing (inside the minute)
 *              ':'     "bad 3"             nothing
 *              0xFF    "bad 4"             nothing
 *              '6'     "record after"      filed
 *
 *          Then it asks logcenter's stats every 50 ms until Info is 2 (the
 *          records are processed in order, so the four bad ones are done by
 *          then), at most 5 s, and checks that Warning is 1, the one of
 *          logcenter itself, and the other six are 0.
 *
 *          Up to 7.33.0 nothing was said for a bad priority: this test is
 *          red there because the WARNING is missing. The bytes 0x20 and '/'
 *          also added 1 to a word BEFORE priority_counter[] (indices -16
 *          and -1): that write is not seen from outside, only by a
 *          sanitised build of this test. The warning after the minute is
 *          not covered.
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
#include "c_test_bad_priority.h"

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
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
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

    if(sendto(priv->peer_fd, frame, strlen(frame) + 1, 0,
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
        send_record(gobj, 0x20, 2, "{\"msgset\":\"Test\",\"msg\":\"bad 1\"}");
        send_record(gobj, '/',  3, "{\"msgset\":\"Test\",\"msg\":\"bad 2\"}");
        send_record(gobj, ':',  4, "{\"msgset\":\"Test\",\"msg\":\"bad 3\"}");
        send_record(gobj, 0xFF, 5, "{\"msgset\":\"Test\",\"msg\":\"bad 4\"}");
        send_record(gobj, '6',  6, "{\"msgset\":\"Test\",\"msg\":\"record after\"}");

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
        const char *names[] = {
            "Alert", "Critical", "Error", "Warning", "Debug", "Audit", "Monitor", NULL
        };
        for(int i=0; names[i]; i++) {
            char path[32];
            snprintf(path, sizeof(path), "data`%s", names[i]);
            int own = strcmp(names[i], "Warning")==0? 1 : 0;
            if(kw_get_int(gobj, jn_stats, path, -1, 0) != own) {
                wrong = names[i];
                break;
            }
        }
    }

    if(wrong) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST: logcenter's stats are not the two valid records",
            "counter",      "%s", wrong,
            "info",         "%d", (int)info,
            "polls",        "%d", priv->polls,
            NULL
        );
    } else {
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "TEST: logcenter counted the two valid records and said the bad priorities once",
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
GOBJ_DEFINE_GCLASS(C_TEST_BAD_PRIORITY);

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
PUBLIC int register_c_test_bad_priority(void)
{
    return create_gclass(C_TEST_BAD_PRIORITY);
}
