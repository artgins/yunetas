/***********************************************************************
 *          C_TEST_AGENT_NODE_PORTS.C
 *
 *          GClass to test the ports of the node (the agent's own
 *          node_ports.c): the range of ports of a realm, the first free
 *          port of a range, the lines of /proc/net, and the sockets that a
 *          process listens on.
 *
 *              - check_range_ports() takes a list of ports and of
 *                [first, last] pairs, an empty list too, and refuses the
 *                rest with the reason;
 *              - first_free_port() gives the first port of the range, in
 *                its order, that is not used, and 0 when there is none;
 *              - parse_proc_net_line() takes a tcp socket in LISTEN and a
 *                udp socket bound to a port below the ephemeral range, and
 *                leaves out the rest (another state, an ephemeral port, a
 *                connected udp socket, the line of the titles);
 *              - a socket that this test listens on is found in
 *                node_listening_sockets(), with its port, and its inode in
 *                socket_inodes_of_pid() of the test.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>
#include <stdio.h>
#include <errno.h>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>

#include "node_ports.h"
#include "c_test_agent_node_ports.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/

/***************************************************************************
 *              Structures
 ***************************************************************************/

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE json_t *cmd_help(hgobj gobj, const char *cmd, json_t *kw, hgobj src);

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
PRIVATE sdata_desc_t pm_help[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "cmd",          0,              0,          "command about you want help."),
SDATAPM (DTP_INTEGER,   "level",        0,              0,          "level of help"),
SDATA_END()
};

PRIVATE const char *a_help[] = {"h", "?", 0};

PRIVATE sdata_desc_t command_table[] = {
/*-CMD---type-----------name----------------alias-------items-------json_fn---------description--*/
SDATACM (DTP_SCHEMA,    "help",             a_help,     pm_help,    cmd_help,       "Command's help"),
SDATA_END()
};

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
enum {
    TRACE_MESSAGES  = 0x0001,
};
PRIVATE const trace_level_t s_user_trace_level[16] = {
{"messages",        "Trace messages"},
{0, 0},
};

/*---------------------------------------------*
 *      GClass authz levels
 *---------------------------------------------*/
PRIVATE sdata_desc_t authz_table[] = {
/*-AUTHZ-- type---------name--------------------flag----alias---items---description--*/
SDATA_END()
};

/*---------------------------------------------*
 *      Private data
 *---------------------------------------------*/
typedef struct _PRIVATE_DATA {
    hgobj timer;
} PRIVATE_DATA;

/***************************************************************************
 *              Framework Method Create
 ***************************************************************************/
PRIVATE void mt_create(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->timer = gobj_create_pure_child(gobj_name(gobj), C_TIMER, 0, gobj);
}

/***************************************************************************
 *              Framework Method Start
 ***************************************************************************/
PRIVATE int mt_start(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_start(priv->timer);

    return 0;
}

/***************************************************************************
 *              Framework Method Stop
 ***************************************************************************/
PRIVATE int mt_stop(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    clear_timeout(priv->timer);
    gobj_stop(priv->timer);

    return 0;
}

/***************************************************************************
 *              Framework Method Play
 ***************************************************************************/
PRIVATE int mt_play(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*
     *  Fire a one-shot timer to run tests inside the event loop
     */
    set_timeout(priv->timer, 100);

    return 0;
}

/***************************************************************************
 *  A failed check, logged. Returns -1.
 ***************************************************************************/
PRIVATE int fail(hgobj gobj, const char *what, const char *got)
{
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INTERNAL,
        "msg",          "%s", "TEST FAIL",
        "what",         "%s", what,
        "got",          "%s", got,
        NULL
    );
    return -1;
}

/***************************************************************************
 *  check_range_ports() of a json text
 ***************************************************************************/
PRIVATE int check_range(hgobj gobj, const char *text, BOOL valid, const char *why_expected)
{
    json_t *jn = legalstring2json(text, TRUE);
    char why[160] = "";
    int r = check_range_ports(jn, why, sizeof(why));
    JSON_DECREF(jn)
    if((r == 0) != valid) {
        return fail(gobj, text, valid? "refused" : "taken");
    }
    if(why_expected && strcmp(why, why_expected) != 0) {
        return fail(gobj, text, why);
    }
    return 0;
}

/***************************************************************************
 *  first_free_port() of a range and the ports used, as json texts
 ***************************************************************************/
PRIVATE int check_free(hgobj gobj, const char *range, const char *used, unsigned expected)
{
    json_t *jn_range = legalstring2json(range, TRUE);
    json_t *jn_used = legalstring2json(used, TRUE);
    unsigned port = first_free_port(jn_range, jn_used);
    JSON_DECREF(jn_range)
    JSON_DECREF(jn_used)
    if(port != expected) {
        char got[16];
        snprintf(got, sizeof(got), "%u", port);
        return fail(gobj, range, got);
    }
    return 0;
}

/***************************************************************************
 *  parse_proc_net_line() of a line
 ***************************************************************************/
PRIVATE int check_line(
    hgobj gobj,
    const char *line,
    BOOL ipv6,
    BOOL udp,
    int expected,
    const char *ip_expected,
    unsigned port_expected,
    unsigned long inode_expected
)
{
    char ip[64] = "";
    unsigned port = 0;
    unsigned long inode = 0;
    int r = parse_proc_net_line(line, ipv6, udp, 32768, ip, sizeof(ip), &port, &inode);
    if(r != expected) {
        char got[16];
        snprintf(got, sizeof(got), "%d", r);
        return fail(gobj, line, got);
    }
    if(r == 1 && (strcmp(ip, ip_expected) != 0 || port != port_expected || inode != inode_expected)) {
        char got[128];
        snprintf(got, sizeof(got), "%s %u %lu", ip, port, inode);
        return fail(gobj, line, got);
    }
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int run_tests(hgobj gobj)
{
    int result = 0;

    /*
     *  The range of ports of a realm
     */
    result += check_range(gobj, "[[11100, 11199]]", TRUE, NULL);
    result += check_range(gobj, "[11100, [11200, 11210]]", TRUE, NULL);
    result += check_range(gobj, "[]", TRUE, NULL);
    result += check_range(gobj, "[[1, 65535]]", TRUE, NULL);
    result += check_range(gobj, "{}", FALSE,
        "range_ports must be a list of ports and of [first, last] pairs");
    result += check_range(gobj, "[0]", FALSE,
        "item 0 of range_ports is not a port from 1 to 65535");
    result += check_range(gobj, "[11100, 70000]", FALSE,
        "item 1 of range_ports is not a port from 1 to 65535");
    result += check_range(gobj, "[[11199, 11100]]", FALSE,
        "item 0 of range_ports has its first port above its last");
    result += check_range(gobj, "[[11100, 11150, 11199]]", FALSE,
        "item 0 of range_ports is not a pair [first, last] of ports from 1 to 65535");
    result += check_range(gobj, "[[\"11100\", 11199]]", FALSE, NULL);

    /*
     *  The first free port
     */
    result += check_free(gobj, "[[100, 103]]", "{}", 100);
    result += check_free(gobj, "[[100, 103]]", "{\"100\": true, \"101\": true}", 102);
    result += check_free(gobj, "[105, [100, 101]]", "{\"105\": true}", 100);
    result += check_free(gobj, "[[100, 101]]", "{\"100\": true, \"101\": true}", 0);
    result += check_free(gobj, "[]", "{}", 0);
    result += check_free(gobj, "[[101, 100]]", "{}", 0);

    /*
     *  The lines of /proc/net
     */
    result += check_line(gobj,
        "  sl  local_address rem_address   st tx_queue rx_queue tr tm->when retrnsmt   uid  timeout inode",
        FALSE, FALSE, 0, "", 0, 0);
    result += check_line(gobj,
        "   0: 0100007F:07C7 00000000:0000 0A 00000000:00000000 00:00000000 00000000  1000        0 123456 1 0000000000000000 100 0 0 10 0",
        FALSE, FALSE, 1, "127.0.0.1", 1991, 123456);
    result += check_line(gobj,
        "   1: 0100007F:07C7 0100007F:D0A2 01 00000000:00000000 00:00000000 00000000  1000        0 123457 1 0000000000000000 20 4 30 10 -1",
        FALSE, FALSE, 0, "", 0, 0);
    result += check_line(gobj,
        "   2: 00000000000000000000000000000000:01BB 00000000000000000000000000000000:0000 0A 00000000:00000000 00:00000000 00000000     0        0 7777 1 0000000000000000 100 0 0 10 0",
        TRUE, FALSE, 1, "::", 443, 7777);
    result += check_line(gobj,
        " 1234: 0100007F:07C8 00000000:0000 07 00000000:00000000 00:00000000 00000000  1000        0 999 2 0000000000000000 0",
        FALSE, TRUE, 1, "127.0.0.1", 1992, 999);
    result += check_line(gobj,
        " 1235: 00000000:B4BA 00000000:0000 07 00000000:00000000 00:00000000 00000000  1000        0 998 2 0000000000000000 0",
        FALSE, TRUE, 0, "", 0, 0);
    result += check_line(gobj,
        " 1236: 0100007F:07C9 0100007F:07C8 01 00000000:00000000 00:00000000 00000000  1000        0 997 2 0000000000000000 0",
        FALSE, TRUE, 0, "", 0, 0);
    result += check_line(gobj, "garbage", FALSE, FALSE, -1, "", 0, 0);

    /*
     *  A socket that this test listens on, found in /proc
     */
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in sin = {0};
    sin.sin_family = AF_INET;
    sin.sin_port = 0;   // any free port
    sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t sin_len = sizeof(sin);
    if(fd < 0 || bind(fd, (struct sockaddr *)&sin, sizeof(sin)) < 0 || listen(fd, 1) < 0 ||
            getsockname(fd, (struct sockaddr *)&sin, &sin_len) < 0) {
        result += fail(gobj, "cannot listen on 127.0.0.1", strerror(errno));
    } else {
        int port = ntohs(sin.sin_port);
        json_t *jn_sockets = node_listening_sockets(gobj);
        json_t *jn_inodes = socket_inodes_of_pid(getpid());
        const char *found = NULL;
        int idx; json_t *jn_inode;
        json_array_foreach(jn_inodes, idx, jn_inode) {
            json_t *jn_socket = json_object_get(jn_sockets, json_string_value(jn_inode));
            if(jn_socket && kw_get_int(gobj, jn_socket, "port", 0, 0) == port &&
                    strcmp(kw_get_str(gobj, jn_socket, "proto", "", 0), "tcp") == 0 &&
                    strcmp(kw_get_str(gobj, jn_socket, "ip", "", 0), "127.0.0.1") == 0) {
                found = json_string_value(jn_inode);
            }
        }
        if(!found) {
            char got[32];
            snprintf(got, sizeof(got), "%d", port);
            result += fail(gobj, "the socket the test listens on is not found in /proc", got);
        }
        JSON_DECREF(jn_inodes)
        JSON_DECREF(jn_sockets)
    }
    if(fd >= 0) {
        close(fd);
    }

    /*
     *  A udp socket bound below the ephemeral range, as the logcenter's
     *  udp 1992: found too
     */
    int ufd = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in usin = {0};
    usin.sin_family = AF_INET;
    usin.sin_port = htons(12345);
    usin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if(ufd < 0 || bind(ufd, (struct sockaddr *)&usin, sizeof(usin)) < 0) {
        result += fail(gobj, "cannot bind udp 127.0.0.1:12345", strerror(errno));
    } else {
        json_t *jn_sockets = node_listening_sockets(gobj);
        json_t *jn_inodes = socket_inodes_of_pid(getpid());
        BOOL found = FALSE;
        int idx; json_t *jn_inode;
        json_array_foreach(jn_inodes, idx, jn_inode) {
            json_t *jn_socket = json_object_get(jn_sockets, json_string_value(jn_inode));
            if(jn_socket && kw_get_int(gobj, jn_socket, "port", 0, 0) == 12345 &&
                    strcmp(kw_get_str(gobj, jn_socket, "proto", "", 0), "udp") == 0) {
                found = TRUE;
            }
        }
        if(!found) {
            char *dump = json2uglystr(jn_sockets);
            result += fail(gobj, "the udp socket the test binds is not found in /proc", dump? dump : "");
            GBMEM_FREE(dump)
        }
        JSON_DECREF(jn_inodes)
        JSON_DECREF(jn_sockets)
    }
    if(ufd >= 0) {
        close(ufd);
    }

    if(result == 0) {
        gobj_log_info(gobj, 0,
            "msgset", "%s", MSGSET_INFO,
            "msg", "%s", "All node_ports tests PASSED",
            NULL
        );
    }
    return result;
}

/***************************************************************************
 *  EV_TIMEOUT -- runs the tests inside the event loop, then exits
 ***************************************************************************/
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    run_tests(gobj);

    gobj_log_info(gobj, 0,
        "msgset", "%s", MSGSET_INFO,
        "msg", "%s", "Exit to die",
        NULL
    );
    set_yuno_must_die();

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  EV_STOPPED
 ***************************************************************************/
PRIVATE int ac_stopped(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *              Command: help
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
 *              GClass
 ***************************************************************************/
PRIVATE const GMETHODS gmt = {
    .mt_create = mt_create,
    .mt_start = mt_start,
    .mt_stop = mt_stop,
    .mt_play = mt_play,
};

GOBJ_DEFINE_GCLASS(C_TEST_AGENT_NODE_PORTS);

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

    ev_action_t st_idle[] = {
        {EV_TIMEOUT,                ac_timeout,         0},
        {EV_STOPPED,                ac_stopped,         0},
        {0, 0, 0}
    };

    states_t states[] = {
        {ST_IDLE, st_idle},
        {0, 0}
    };

    event_type_t event_types[] = {
        {EV_TIMEOUT,                0},
        {EV_STOPPED,                0},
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
        0,  //lmt,
        attrs_table,
        sizeof(PRIVATE_DATA),
        authz_table,
        command_table,
        s_user_trace_level,
        0   // gcflag_t
    );
    return __gclass__ ? 0 : -1;
}

/***************************************************************************
 *              Registration
 ***************************************************************************/
PUBLIC int register_c_test_agent_node_ports(void)
{
    return create_gclass(C_TEST_AGENT_NODE_PORTS);
}
