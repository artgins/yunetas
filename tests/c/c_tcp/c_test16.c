/***********************************************************************
 *          C_TEST16.C
 *
 *          A class to test C_TCP: a client whose host does not resolve.
 *
 *          It is the state of the network (a node that starts before its
 *          DNS), not a defect, and the client tries again by itself:
 *
 *              1. the C_TCP (a child of this gclass) starts with the url of
 *                 a host that no DNS can know: the label of its name has
 *                 more than 63 bytes, so the resolver refuses it with no
 *                 question to the network. It is said with ONE WARNING
 *                 while it lasts, and no ERROR: see main_test16.c
 *              2. 200 ms later it waits in ST_DISCONNECTED, with its
 *                 disconnect_cause, and has published nothing
 *              3. a try more (timeout_between_connections, 300 ms) fails as
 *                 the first one, and nothing more is logged. The test sees
 *                 it in the disconnect_cause, which it changed. Then it
 *                 writes the url of another host, whose answers are of the
 *                 test
 *              4. that one does not resolve either: one WARNING more, of it.
 *                 A failure of this machine in the middle (EAI_SYSTEM) is an
 *                 ERROR with its errno, and a try after it is not said again
 *              5. it resolves, and the client connects to a listener of the
 *                 test: nobody sends it an EV_CONNECT. One INFO says that the
 *                 host resolves now
 *              6. the test drops the connection and writes the url of 1: one
 *                 WARNING again. Then the url is the address of the listener:
 *                 the INFO says that it is another host, and not that the one
 *                 of 1 resolves
 *
 *          Up to 7.46.0 each lookup logged an ERROR with a stack
 *          ("getaddrinfo() FAILED"), and each connect one more ("Cannot
 *          connect tcp gobj").
 *
 *          Copyright (c) 2027, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <netdb.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include "c_test16.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define CAUSE_OF_THE_TEST   "TEST: written by the test"
#define MAX_LOOKS           40
#define LOOK_MS             100

/***************************************************************************
 *  The resolver of the yuno (--wrap): for HOST_THAT_RESOLVES_LATER, one
 *  answer for each lookup, and the last one for the rest
 ***************************************************************************/
#ifdef CONFIG_FULLY_STATIC
#define REAL_GETADDRINFO    __real_yuneta_getaddrinfo
#define WRAP_GETADDRINFO    __wrap_yuneta_getaddrinfo
#else
#define REAL_GETADDRINFO    __real_getaddrinfo
#define WRAP_GETADDRINFO    __wrap_getaddrinfo
#endif
int REAL_GETADDRINFO(const char *node, const char *service, const struct addrinfo *hints, struct addrinfo **res);
int WRAP_GETADDRINFO(const char *node, const char *service, const struct addrinfo *hints, struct addrinfo **res);

PRIVATE const int answers[] = {EAI_AGAIN, EAI_AGAIN, EAI_SYSTEM, EAI_AGAIN, 0};
PRIVATE int answered = 0;

int WRAP_GETADDRINFO(const char *node, const char *service, const struct addrinfo *hints, struct addrinfo **res)
{
    if(!node || strcmp(node, HOST_THAT_RESOLVES_LATER)!=0) {
        return REAL_GETADDRINFO(node, service, hints, res);
    }
    int last = (int)ARRAY_SIZE(answers) - 1;
    int answer = answers[answered < last? answered: last];
    answered++;
    if(answer == 0) {
        return REAL_GETADDRINFO("127.0.0.1", service, hints, res);
    }
    errno = ENFILE;
    return answer;
}

/***************************************************************************
 *              Structures
 ***************************************************************************/

/***************************************************************************
 *              Prototypes
 ***************************************************************************/

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/

/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type------------name----------------flag----------------default-----description--*/
SDATA (DTP_POINTER,     "user_data",        0,                  0,          "user data"),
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
    hgobj gobj_tcp;
    int fd_listen;
    int port;
    int phase;
    int looks;
    int connected;
    int disconnected;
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
     *  A listener of the test, on a port of the kernel
     */
    priv->fd_listen = socket(AF_INET, SOCK_STREAM|SOCK_CLOEXEC, 0);
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t addrlen = sizeof(addr);
    if(priv->fd_listen < 0 ||
            bind(priv->fd_listen, (struct sockaddr *)&addr, sizeof(addr))<0 ||
            listen(priv->fd_listen, 4)<0 ||
            getsockname(priv->fd_listen, (struct sockaddr *)&addr, &addrlen)<0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "TEST: cannot create the listener",
            NULL
        );
    } else {
        priv->port = (int)ntohs(addr.sin_port);
    }

    priv->gobj_tcp = gobj_create(
        "tcp_client",
        C_TCP,
        json_pack("{s:s, s:i}",
            "url", "tcp://" HOST_THAT_DOES_NOT_RESOLVE ":4000",
            "timeout_between_connections", 300
        ),
        gobj
    );
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->fd_listen >= 0) {
        close(priv->fd_listen);
        priv->fd_listen = -1;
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
    if(gobj_is_running(priv->gobj_tcp)) {
        gobj_stop(priv->gobj_tcp);
    }

    return 0;
}

/***************************************************************************
 *      Framework Method play
 ***************************************************************************/
PRIVATE int mt_play(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_start(priv->gobj_tcp);
    set_timeout(priv->timer, 200);      // the lookup fails at once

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
                     *      Local Methods
                     ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void test_fail(hgobj gobj, const char *what)
{
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INTERNAL,
        "msg",          "%s", what,
        NULL
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void next_phase(hgobj gobj, int phase)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->phase = phase;
    priv->looks = 0;
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  A try connected by itself: of the host that resolves now, and at the end
 *  of the address of the listener
 ***************************************************************************/
PRIVATE int ac_connected(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->connected++;
    if(priv->phase != 2 && priv->phase != 5) {
        test_fail(gobj, "TEST: connected before the host resolves");
    }
    if(!empty_string(gobj_read_str_attr(priv->gobj_tcp, "disconnect_cause"))) {
        test_fail(gobj, "TEST: connected, and disconnect_cause keeps the failure of before");
    }
    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INFO,
        "msg",          "%s", "TEST: connected when the host resolves",
        NULL
    );
    if(priv->phase == 2) {
        if(answered != (int)ARRAY_SIZE(answers)) {
            test_fail(gobj, "TEST: the lookups of the second host are not the ones of the test");
        }
        next_phase(gobj, 3);
    } else {
        priv->phase = 6;
        clear_timeout(priv->timer);
        set_yuno_must_die();
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The test drops the first connection, and the end of the yuno the second
 ***************************************************************************/
PRIVATE int ac_disconnected(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->disconnected++;
    if(priv->disconnected > priv->connected) {
        test_fail(gobj, "TEST: EV_DISCONNECTED of a client that never connected");
    }
    if(priv->phase == 4) {
        gobj_write_str_attr(priv->gobj_tcp, "disconnect_cause", CAUSE_OF_THE_TEST);
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The other events of the transport: nothing to do
 ***************************************************************************/
PRIVATE int ac_transport_event(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The phases
 ***************************************************************************/
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *cause = gobj_read_str_attr(priv->gobj_tcp, "disconnect_cause");
    BOOL waiting = strcmp(cause, CAUSE_OF_THE_TEST)==0? TRUE: FALSE;
    char url[PATH_MAX];

    if(++priv->looks > MAX_LOOKS) {
        test_fail(gobj, "TEST: the C_TCP did not try again");
        set_yuno_must_die();
        KW_DECREF(kw)
        return 0;
    }

    switch(priv->phase) {
        case 0:
            if(!gobj_in_this_state(priv->gobj_tcp, ST_DISCONNECTED)) {
                test_fail(gobj, "TEST: the C_TCP does not wait in ST_DISCONNECTED for its next try");
            }
            if(empty_string(cause)) {
                test_fail(gobj, "TEST: the C_TCP does not say why it is not connected");
            }
            gobj_write_str_attr(priv->gobj_tcp, "disconnect_cause", CAUSE_OF_THE_TEST);
            next_phase(gobj, 1);
            break;

        case 1:     // until the second try
            if(!waiting) {
                snprintf(url, sizeof(url), "tcp://%s:%d", HOST_THAT_RESOLVES_LATER, priv->port);
                gobj_write_str_attr(priv->gobj_tcp, "url", url);
                next_phase(gobj, 2);
            }
            break;

        case 3:     // connected, and out of the publication of it
            gobj_write_str_attr(priv->gobj_tcp, "url", "tcp://" HOST_THAT_DOES_NOT_RESOLVE ":4000");
            next_phase(gobj, 4);
            gobj_send_event(priv->gobj_tcp, EV_DROP, 0, gobj);
            break;

        case 4:     // until a try after the drop
            if(priv->disconnected == 1 && !waiting) {
                snprintf(url, sizeof(url), "tcp://127.0.0.1:%d", priv->port);
                gobj_write_str_attr(priv->gobj_tcp, "url", url);
                next_phase(gobj, 5);
            }
            break;

        default:    // 2 and 5: until EV_CONNECTED
            break;
    }
    set_timeout(priv->timer, LOOK_MS);

    KW_DECREF(kw)
    return 0;
}




                    /***************************
                     *      FSM
                     ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE const GMETHODS gmt = {
    .mt_create  = mt_create,
    .mt_destroy = mt_destroy,
    .mt_start   = mt_start,
    .mt_stop    = mt_stop,
    .mt_play    = mt_play,
    .mt_pause   = mt_pause,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_TEST16);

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
        {EV_CONNECTED,          ac_connected,       0},
        {EV_DISCONNECTED,       ac_disconnected,    0},
        {EV_STOPPED,            ac_transport_event, 0},
        {EV_RX_DATA,            ac_transport_event, 0},
        {EV_TX_READY,           ac_transport_event, 0},
        {0, 0, 0}
    };

    states_t states[] = {
        {ST_IDLE,               st_idle},
        {0, 0}
    };

    event_type_t event_types[] = {
        {EV_TIMEOUT,            0},
        {EV_CONNECTED,          0},
        {EV_DISCONNECTED,       0},
        {EV_STOPPED,            0},
        {EV_RX_DATA,            0},
        {EV_TX_READY,           0},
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
        0,              // lmt
        attrs_table,
        sizeof(PRIVATE_DATA),
        0,              // authz_table
        0,              // command_table
        s_user_trace_level,
        0               // gcflag_t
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
PUBLIC int register_c_test16(void)
{
    return create_gclass(C_TEST16);
}
