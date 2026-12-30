/***********************************************************************
 *          C_TEST_SUMMARY_BOUND.C
 *
 *          Driver of the logcenter test: the summary is bounded
 *          (`max_summary_keys`), and a record of the msgset "Queue"
 *          restarts the node only with a queue_size.
 *
 *          The yuno has two services: `logcenter` (C_LOGCENTER, compiled
 *          into this test, on LOGCENTER_URL, with max_summary_keys 5,
 *          restart_on_alarm, queue_restart_limit 10000 and "exit 3" as its
 *          restart command) and this driver, the default one. From a plain
 *          UDP socket the driver sends, in this order (WARNING records but
 *          the last, in the sender's format, log_udp_handler.c):
 *
 *              Queue / "Queue opened: the gate accepts messages"
 *                          no queue_size: NO restart. Entries 1 and 2.
 *              Flood / m1  entries 3 and 4
 *              Flood / m2  entry 5: the summary is full
 *              Flood / m3  the WARNING "Summary full", once;
 *                          counted as Flood / (others)
 *              Other / m4  counted as (others) / (others)
 *              Flood / m1  an entry it has: counted there (2)
 *              Flood / "path NOT FOUND x", path p1
 *                          Flood / (others) becomes a dict of details:
 *                          "" 1 (m3), (others) 1
 *              Queue / alarm, queue_size 20000
 *                          the restart command runs (its exit 3 is the
 *                          ERROR "The restart yuneta command failed");
 *                          counted as Queue / (others)
 *              INFO Test / "record after"
 *                          counted as (others) / (others) of the infos
 *
 *          When logcenter's stats say Info 1, display-summary must give
 *          exactly that, and its own WARNING, "Summary full", as another one
 *          of (others) / (others). Then reset-counters, and two records more:
 *          New / n1 (WARNING) and Test / "record after the reset" (INFO):
 *          the summary takes entries again, and holds those two alone.
 *
 *          Up to 7.33.0 there was no bound, and the first record ran the
 *          restart command (a record with no queue_size counted as 10000):
 *          this test is red there.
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
#include "c_test_summary_bound.h"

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
PRIVATE BOOL summary_is(hgobj gobj, const char *expected_warnings, const char *expected_infos);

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
    int phase;              // 0: the bounded summary; 1: after reset-counters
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

        send_record(gobj, '4',  1, "{\"msgset\":\"Queue\",\"msg\":\"Queue opened: the gate accepts messages\"}");
        send_record(gobj, '4',  2, "{\"msgset\":\"Flood\",\"msg\":\"m1\"}");
        send_record(gobj, '4',  3, "{\"msgset\":\"Flood\",\"msg\":\"m2\"}");
        send_record(gobj, '4',  4, "{\"msgset\":\"Flood\",\"msg\":\"m3\"}");
        send_record(gobj, '4',  5, "{\"msgset\":\"Other\",\"msg\":\"m4\"}");
        send_record(gobj, '4',  6, "{\"msgset\":\"Flood\",\"msg\":\"m1\"}");
        send_record(gobj, '4',  7, "{\"msgset\":\"Flood\",\"msg\":\"path NOT FOUND x\",\"path\":\"p1\"}");
        send_record(gobj, '4',  8, "{\"msgset\":\"Queue\",\"msg\":\"alarm\",\"queue_size\":20000}");
        send_record(gobj, '6',  9, "{\"msgset\":\"Test\",\"msg\":\"record after\"}");

        set_timeout(priv->timer, POLL_MSEC);
        KW_DECREF(kw)
        return 0;
    }

    hgobj logcenter = gobj_find_service("logcenter", TRUE);
    json_t *jn_stats = gobj_stats(logcenter, "", json_object(), gobj);
    json_int_t info = -1;
    if(jn_stats) {
        info = kw_get_int(gobj, jn_stats, "data`Info", -1, 0);
    }
    JSON_DECREF(jn_stats)

    if(info < 1 && ++priv->polls < MAX_POLLS) {
        set_timeout(priv->timer, POLL_MSEC);
        KW_DECREF(kw)
        return 0;
    }

    if(priv->phase == 0) {
        if(info == 1 && summary_is(gobj,
                "{'Queue': {'Queue opened: the gate accepts messages': 1, '(others)': 1},"
                " 'Flood': {'m1': 2, 'm2': 1, '(others)': {'': 1, '(others)': 1}},"
                " '(others)': {'(others)': 2}}",
                "{'(others)': {'(others)': 1}}")) {
            gobj_log_info(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INFO,
                "msg",          "%s", "TEST: the summary is bounded",
                NULL
            );
        } else {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "TEST: the summary is not the bounded one expected",
                "info",         "%d", (int)info,
                NULL
            );
        }

        json_t *jn_resp = gobj_command(logcenter, "reset-counters", json_object(), gobj);
        JSON_DECREF(jn_resp)
        send_record(gobj, '4', 10, "{\"msgset\":\"New\",\"msg\":\"n1\"}");
        send_record(gobj, '6', 11, "{\"msgset\":\"Test\",\"msg\":\"record after the reset\"}");
        priv->phase = 1;
        priv->polls = 0;
        set_timeout(priv->timer, POLL_MSEC);
        KW_DECREF(kw)
        return 0;
    }

    if(info == 1 && summary_is(gobj,
            "{'New': {'n1': 1}}",
            "{'Test': {'record after the reset': 1}}")) {
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "TEST: the summary takes entries again after reset-counters",
            NULL
        );
    } else {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST: the summary after reset-counters is not the one expected",
            "info",         "%d", (int)info,
            NULL
        );
    }

    set_yuno_must_die();
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Does display-summary give these warnings and infos? (json with single
 *  quotes). What it gives is printed when it does not.
 ***************************************************************************/
PRIVATE BOOL summary_is(hgobj gobj, const char *expected_warnings, const char *expected_infos)
{
    char bf[512];
    BOOL ret = TRUE;

    json_t *jn_resp = gobj_command(
        gobj_find_service("logcenter", TRUE), "display-summary", json_object(), gobj
    );
    json_t *jn_data = kw_get_dict(gobj, jn_resp, "data", 0, 0);

    const char *names[] = {"Global Warnings", "Global Infos"};
    const char *expected[] = {expected_warnings, expected_infos};
    for(int i=0; i<2; i++) {
        snprintf(bf, sizeof(bf), "%s", expected[i]);
        helper_quote2doublequote(bf);
        json_t *jn_expected = string2json(bf, TRUE);
        json_t *jn_got = jn_data? json_object_get(jn_data, names[i]) : NULL;
        if(!jn_expected || !jn_got || !json_equal(jn_got, jn_expected)) {
            char *s_got = jn_got? json2uglystr(jn_got) : NULL;
            printf("TEST: %s is %s\n      expected %s\n", names[i], s_got? s_got : "(none)", bf);
            GBMEM_FREE(s_got)
            ret = FALSE;
        }
        JSON_DECREF(jn_expected)
    }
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
GOBJ_DEFINE_GCLASS(C_TEST_SUMMARY_BOUND);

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
PUBLIC int register_c_test_summary_bound(void)
{
    return create_gclass(C_TEST_SUMMARY_BOUND);
}
