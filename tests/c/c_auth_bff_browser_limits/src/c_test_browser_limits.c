/***********************************************************************
 *          C_TEST_BROWSER_LIMITS.C
 *
 *          Driver of test_c_auth_bff_browser_limits.
 *
 *          The browser side of a C_AUTH_BFF is open to anybody, and its
 *          channels are a pool. Up to 7.33.0 nothing bounded it but the
 *          defaults of C_PROT_HTTP_SR: a body up to half the largest
 *          memory block, held whole (and parsed when json) before the BFF
 *          saw the request, and a connection kept for as long as a byte
 *          came every 300 s. The BFF now gives its own limits to the
 *          C_PROT_HTTP_SR below it (browser_max_body_size,
 *          browser_timeout_request, browser_timeout_inactivity).
 *
 *          The peers are raw sockets, looked at every 100 ms (the tick of
 *          the yuno is 100 ms too). The steps, each on a connection of its
 *          own, the next one 300 ms after the one before ends:
 *
 *          1. On the BFF with every limit by default (7912): the
 *             C_PROT_HTTP_SR below it reads max_body_size 16384,
 *             timeout_request 10000 and timeout_inactivity 75, with an
 *             empty kw of its own. A POST whose body is 16385 bytes is
 *             answered "413 Content Too Large". ONE warning.
 *          2. The same BFF: a POST whose body is 16384 bytes is not
 *             refused by the HTTP server: the BFF answers it (400, it is
 *             not json). The warning of the BFF.
 *          3. On the BFF with browser_timeout_request 3000 (7911, ONE
 *             channel): a peer sends the start of a request and then a
 *             byte every 500 ms. A second peer that connects meanwhile is
 *             closed at once: the only channel is taken. The first one
 *             reads "408 Request Timeout" between 2.9 and 4.5 s after its
 *             open, whatever it goes on sending. ONE warning.
 *          4. A peer connects and sends nothing: that it could connect
 *             says the channel of step 3 is free. It is dropped between
 *             2.9 and 4.5 s after its open, with no answer. Nothing said.
 *          5. A peer sends a preflight, reads its 204, and goes silent: it
 *             is dropped between 1.9 and 2.85 s after it (the inactivity,
 *             2 s, not the deadline of a request). Nothing said.
 *          6. A peer sends a preflight and reads its 204; 1.5 s later the
 *             first half of a second one, and its second half 1.7 s after
 *             that, 3.2 s after the open: it reads the second 204. The
 *             deadline of a request that is not the first one starts at
 *             its first byte.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include "c_test_browser_limits.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define LAST_STEP           6
#define TICK                100         // milliseconds
#define STEP_PAUSE          300         // the server sees the close of a peer before the next one connects
#define BODY_LIMIT          16384       // the default of browser_max_body_size
#define LATE_NOT_BEFORE     2900        // browser_timeout_request 3000, the clocks of two gobjs
#define LATE_NOT_AFTER      4500
#define IDLE_NOT_BEFORE     1900        // browser_timeout_inactivity 2
#define IDLE_NOT_AFTER      2850        // before the deadline of a request
#define ANSWER_NOT_AFTER    1000        // an answer the server gives at once
#define DRIP_EVERY          500
#define BUSY_PEER_AT        1000
#define SECOND_HALF_1_AT    1500
#define SECOND_HALF_2_AT    3200        // after the open: past the deadline of a FIRST request

#define PREFLIGHT           "OPTIONS /auth/login HTTP/1.1\r\nHost: localhost\r\nOrigin: http://localhost\r\n\r\n"
#define PREFLIGHT_HALF_1    "OPTIONS /auth/login HTTP/1.1\r\nHost: localhost\r\n"
#define PREFLIGHT_HALF_2    "Origin: http://localhost\r\n\r\n"
#define DRIP_START          "POST /auth/login HTTP/1.1\r\nHost: localhost\r\nX-Drip: "

/***************************************************************************
 *              Structures
 ***************************************************************************/
typedef struct {
    int fd;
    char rx[1024];          // the start of what the server sent
    size_t rx_len;
    BOOL closed;            // the server closed
} peer_t;

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE void open_peer(hgobj gobj, peer_t *peer, int port);
PRIVATE void close_peer(peer_t *peer);
PRIVATE void send_to_peer(hgobj gobj, peer_t *peer, const char *data, size_t len);
PRIVATE void read_peer(peer_t *peer);
PRIVATE int count_answers(peer_t *peer, const char *status);
PRIVATE void test_error(hgobj gobj, const char *msg, int step, int got, int expected);
PRIVATE void send_body(hgobj gobj, peer_t *peer, size_t body_size);
PRIVATE void check_default_limits(hgobj gobj);
PRIVATE void next_step(hgobj gobj);

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
int browser_limits_reached_end = 0;

PRIVATE const sdata_desc_t attrs_table[] = {
/*-ATTR-type------------name----------------flag------------default---------description---------- */
SDATA (DTP_POINTER,     "user_data",        0,              0,              "user data"),
SDATA (DTP_POINTER,     "subscriber",       0,              0,              "subscriber of output-events"),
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
    int step;
    int sub;                // what the step did so far
    uint64_t t_step;        // when the step began (the open of its peer)
    uint64_t t_mark;        // a moment inside the step
    uint64_t t_pause;       // the pause before the next step
    int drips;
    peer_t peer;
    peer_t peer2;
} PRIVATE_DATA;

PRIVATE hgclass __gclass__ = 0;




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
    priv->peer.fd = -1;
    priv->peer2.fd = -1;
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
    close_peer(&priv->peer);
    close_peer(&priv->peer2);
    return 0;
}

/***************************************************************************
 *      Framework Method play
 ***************************************************************************/
PRIVATE int mt_play(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->t_pause = start_msectimer(STEP_PAUSE);
    set_timeout_periodic(priv->timer, TICK);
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
 *  A raw socket connected to 127.0.0.1:<port>, not blocking once connected
 ***************************************************************************/
PRIVATE void open_peer(hgobj gobj, peer_t *peer, int port)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    memset(peer, 0, sizeof(*peer));
    peer->fd = socket(AF_INET, SOCK_STREAM|SOCK_CLOEXEC, 0);
    if(peer->fd < 0) {
        test_error(gobj, "TEST: cannot make the socket of a peer", priv->step, errno, 0);
        return;
    }
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if(connect(peer->fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        test_error(gobj, "TEST: a peer cannot connect", priv->step, errno, 0);
    }
    int flags = fcntl(peer->fd, F_GETFL, 0);
    if(flags < 0 || fcntl(peer->fd, F_SETFL, flags|O_NONBLOCK) < 0) {
        test_error(gobj, "TEST: cannot set a peer not blocking", priv->step, errno, 0);
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void close_peer(peer_t *peer)
{
    if(peer->fd >= 0) {
        close(peer->fd);
    }
    peer->fd = -1;
}

/***************************************************************************
 *  Everything the steps send fits in the buffer of a socket. A send to a
 *  connection the server has closed fails, and it is no error of the test:
 *  the step says what it expected of the server.
 ***************************************************************************/
PRIVATE void send_to_peer(hgobj gobj, peer_t *peer, const char *data, size_t len)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(peer->fd < 0) {
        return;     // Error already logged (open_peer)
    }
    ssize_t sent = send(peer->fd, data, len, MSG_NOSIGNAL);
    if(sent < 0 && (errno == EPIPE || errno == ECONNRESET)) {
        peer->closed = TRUE;
        return;
    }
    if(sent != (ssize_t)len) {
        test_error(gobj, "TEST: a send of a peer did not take all its bytes",
            priv->step, (int)sent, (int)len
        );
    }
}

/***************************************************************************
 *  What the server sent since the last look, and whether it closed
 ***************************************************************************/
PRIVATE void read_peer(peer_t *peer)
{
    if(peer->fd < 0) {
        peer->closed = TRUE;    // Error already logged (open_peer)
        return;
    }
    while(!peer->closed) {
        char bf[4096];
        ssize_t n = recv(peer->fd, bf, sizeof(bf), 0);
        if(n > 0) {
            size_t room = sizeof(peer->rx) - 1 - peer->rx_len;
            size_t take = MIN((size_t)n, room);
            memcpy(peer->rx + peer->rx_len, bf, take);
            peer->rx_len += take;
            peer->rx[peer->rx_len] = 0;
        } else if(n == 0) {
            peer->closed = TRUE;
        } else {
            if(errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                peer->closed = TRUE;    // reset by the server
            }
            break;
        }
    }
}

/***************************************************************************
 *  The answers with that status the peer has read (no step makes an
 *  answer with a body that holds a status line)
 ***************************************************************************/
PRIVATE int count_answers(peer_t *peer, const char *status)
{
    char line[64];
    snprintf(line, sizeof(line), "HTTP/1.1 %s", status);

    int n = 0;
    const char *p = peer->rx;
    while((p = strstr(p, line)) != NULL) {
        n++;
        p += strlen(line);
    }
    return n;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void test_error(hgobj gobj, const char *msg, int step, int got, int expected)
{
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INTERNAL,
        "msg",          "%s", msg,
        "step",         "%d", step,
        "got",          "%d", got,
        "expected",     "%d", expected,
        NULL
    );
}

/***************************************************************************
 *  A login whose body is `body_size` bytes that are not json
 ***************************************************************************/
PRIVATE void send_body(hgobj gobj, peer_t *peer, size_t body_size)
{
    char head[256];
    int head_len = snprintf(head, sizeof(head),
        "POST /auth/login HTTP/1.1\r\n"
        "Host: localhost\r\n"
        "Origin: http://localhost\r\n"
        "Content-Type: text/plain\r\n"
        "Content-Length: %lu\r\n"
        "\r\n",
        (unsigned long)body_size
    );
    send_to_peer(gobj, peer, head, (size_t)head_len);

    char *body = gbmem_malloc(body_size);
    if(!body) {
        return;     // Error already logged
    }
    memset(body, 'A', body_size);
    send_to_peer(gobj, peer, body, body_size);
    gbmem_free(body);
}

/***************************************************************************
 *  The C_PROT_HTTP_SR below a BFF with no limit configured has the BFF's
 *  defaults, with an empty kw of its own
 ***************************************************************************/
PRIVATE void check_default_limits(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    hgobj gate = gobj_find_service("__bff_defaults__", TRUE);
    json_t *dl = gobj_match_children_tree(gate, json_pack("{s:s}", "__gclass_name__", C_PROT_HTTP_SR));
    hgobj http_sr = NULL;
    if(dl && json_array_size(dl) > 0) {
        http_sr = (hgobj)(size_t)json_integer_value(json_array_get(dl, 0));
    }
    gobj_free_iter(dl);
    if(!http_sr) {
        test_error(gobj, "TEST: no C_PROT_HTTP_SR below the BFF", priv->step, 0, 1);
        return;
    }
    const struct {
        const char *name;
        int expected;
    } limits[] = {
        {"max_body_size",       BODY_LIMIT},
        {"timeout_request",     10000},
        {"timeout_inactivity",  75},
        {0, 0}
    };
    for(int i = 0; limits[i].name; i++) {
        if(!gobj_has_attr(http_sr, limits[i].name)) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "TEST: the HTTP server of the browser side has no such limit",
                "limit",        "%s", limits[i].name,
                NULL
            );
            continue;
        }
        int got = (int)gobj_read_integer_attr(http_sr, limits[i].name);
        if(got != limits[i].expected) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "TEST: the BFF did not give its limit to the HTTP server of the browser side",
                "limit",        "%s", limits[i].name,
                "got",          "%d", got,
                "expected",     "%d", limits[i].expected,
                NULL
            );
        }
    }
}

/***************************************************************************
 *  The step ended: its peers are closed, and the next one begins after a
 *  pause, or the test ends
 ***************************************************************************/
PRIVATE void next_step(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    close_peer(&priv->peer);
    close_peer(&priv->peer2);
    priv->sub = 0;
    priv->drips = 0;
    priv->t_pause = start_msectimer(STEP_PAUSE);
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  The tick: the peers are read, and the step goes on
 ***************************************************************************/
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    KW_DECREF(kw)

    if(priv->t_pause) {
        if(!test_msectimer(priv->t_pause)) {
            return 0;
        }
        priv->t_pause = 0;
        priv->step++;
        if(priv->step == LAST_STEP + 1) {
            /*
             *  The servers stop before the yuno does: their trees are
             *  destroyed stopped
             */
            gobj_stop_tree(gobj_find_service("__bff_side__", TRUE));
            gobj_stop_tree(gobj_find_service("__bff_defaults__", TRUE));
            priv->t_pause = start_msectimer(STEP_PAUSE);
            return 0;
        }
        if(priv->step > LAST_STEP) {
            browser_limits_reached_end = 1;
            clear_timeout(priv->timer);
            set_yuno_must_die();
            return 0;
        }
        open_peer(gobj, &priv->peer, (priv->step <= 2)? DEFAULTS_PORT : LIMITS_PORT);
        priv->t_step = time_in_milliseconds_monotonic();
        priv->t_mark = priv->t_step;
    }

    uint64_t now = time_in_milliseconds_monotonic();
    int elapsed = (int)(now - priv->t_step);
    int since_mark = (int)(now - priv->t_mark);
    peer_t *peer = &priv->peer;
    read_peer(peer);

    switch(priv->step) {
        case 1:
            /*
             *  A body one byte over the default limit: 413
             */
            if(priv->sub == 0) {
                check_default_limits(gobj);
                send_body(gobj, peer, BODY_LIMIT + 1);
                priv->sub = 1;
            } else if(peer->rx_len > 0 || peer->closed || elapsed > ANSWER_NOT_AFTER) {
                if(count_answers(peer, "413 Content Too Large") != 1) {
                    gobj_log_error(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_INTERNAL,
                        "msg",          "%s", "TEST: a body over browser_max_body_size was not refused with 413",
                        "answer",       "%.40s", peer->rx,
                        NULL
                    );
                }
                next_step(gobj);
            }
            break;

        case 2:
            /*
             *  A body at the limit: the BFF sees it, and answers
             */
            if(priv->sub == 0) {
                send_body(gobj, peer, BODY_LIMIT);
                priv->sub = 1;
            } else if(peer->rx_len > 0 || peer->closed || elapsed > ANSWER_NOT_AFTER) {
                if(count_answers(peer, "400 Bad Request") != 1) {
                    gobj_log_error(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_INTERNAL,
                        "msg",          "%s", "TEST: a body at browser_max_body_size did not reach the BFF",
                        "answer",       "%.40s", peer->rx,
                        NULL
                    );
                }
                next_step(gobj);
            }
            break;

        case 3:
            /*
             *  A request that drips: 408 at browser_timeout_request, and
             *  meanwhile the only channel is taken
             */
            if(priv->sub == 0) {
                send_to_peer(gobj, peer, DRIP_START, strlen(DRIP_START));
                priv->sub = 1;
            }
            if(!peer->closed && peer->rx_len == 0 && elapsed >= (priv->drips + 1)*DRIP_EVERY) {
                priv->drips++;
                send_to_peer(gobj, peer, "a", 1);
            }
            if(priv->sub == 1 && elapsed >= BUSY_PEER_AT) {
                open_peer(gobj, &priv->peer2, LIMITS_PORT);
                priv->sub = 2;
            } else if(priv->sub == 2 && elapsed >= BUSY_PEER_AT + 2*TICK) {
                read_peer(&priv->peer2);
                if(!priv->peer2.closed || priv->peer2.rx_len > 0) {
                    test_error(gobj, "TEST: a second peer was not closed with the only channel taken",
                        priv->step, priv->peer2.closed, 1
                    );
                }
                close_peer(&priv->peer2);
                priv->sub = 3;
            }
            if(peer->rx_len > 0 || peer->closed) {
                if(count_answers(peer, "408 Request Timeout") != 1) {
                    gobj_log_error(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_INTERNAL,
                        "msg",          "%s", "TEST: a request that drips was not refused with 408",
                        "answer",       "%.40s", peer->rx,
                        NULL
                    );
                }
                if(elapsed < LATE_NOT_BEFORE) {
                    test_error(gobj, "TEST: a request was refused before browser_timeout_request",
                        priv->step, elapsed, LATE_NOT_BEFORE
                    );
                }
                next_step(gobj);
            } else if(elapsed > LATE_NOT_AFTER) {
                test_error(gobj, "TEST: a peer that drips a request holds its channel past browser_timeout_request",
                    priv->step, elapsed, LATE_NOT_AFTER
                );
                next_step(gobj);
            }
            break;

        case 4:
            /*
             *  A connection that sends nothing: dropped at
             *  browser_timeout_request, with no answer
             */
            if(peer->closed) {
                if(peer->rx_len > 0) {
                    gobj_log_error(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_INTERNAL,
                        "msg",          "%s", "TEST: a connection that asked nothing got an answer",
                        "answer",       "%.40s", peer->rx,
                        NULL
                    );
                }
                if(elapsed < LATE_NOT_BEFORE) {
                    test_error(gobj, "TEST: a silent connection was dropped before browser_timeout_request",
                        priv->step, elapsed, LATE_NOT_BEFORE
                    );
                }
                next_step(gobj);
            } else if(elapsed > LATE_NOT_AFTER) {
                test_error(gobj, "TEST: a silent connection holds its channel past browser_timeout_request",
                    priv->step, elapsed, LATE_NOT_AFTER
                );
                next_step(gobj);
            }
            break;

        case 5:
            /*
             *  A request answered, then silence: dropped at
             *  browser_timeout_inactivity
             */
            if(priv->sub == 0) {
                send_to_peer(gobj, peer, PREFLIGHT, strlen(PREFLIGHT));
                priv->sub = 1;
            } else if(priv->sub == 1) {
                if(count_answers(peer, "204") == 1) {
                    priv->t_mark = now;
                    priv->sub = 2;
                } else if(peer->closed || elapsed > ANSWER_NOT_AFTER) {
                    test_error(gobj, "TEST: a preflight was not answered", priv->step, 0, 1);
                    next_step(gobj);
                }
            } else if(peer->closed) {
                if(since_mark < IDLE_NOT_BEFORE) {
                    test_error(gobj, "TEST: an idle connection was dropped before browser_timeout_inactivity",
                        priv->step, since_mark, IDLE_NOT_BEFORE
                    );
                }
                next_step(gobj);
            } else if(since_mark > IDLE_NOT_AFTER) {
                test_error(gobj, "TEST: an idle connection holds its channel past browser_timeout_inactivity",
                    priv->step, since_mark, IDLE_NOT_AFTER
                );
                next_step(gobj);
            }
            break;

        case 6:
            /*
             *  A second request, slow but in its time, which starts at its
             *  first byte
             */
            if(priv->sub == 0) {
                send_to_peer(gobj, peer, PREFLIGHT, strlen(PREFLIGHT));
                priv->sub = 1;
            } else if(priv->sub == 1 && elapsed >= SECOND_HALF_1_AT) {
                if(count_answers(peer, "204") != 1) {
                    test_error(gobj, "TEST: a preflight was not answered", priv->step, 0, 1);
                }
                send_to_peer(gobj, peer, PREFLIGHT_HALF_1, strlen(PREFLIGHT_HALF_1));
                priv->sub = 2;
            } else if(priv->sub == 2 && elapsed >= SECOND_HALF_2_AT) {
                send_to_peer(gobj, peer, PREFLIGHT_HALF_2, strlen(PREFLIGHT_HALF_2));
                priv->t_mark = now;
                priv->sub = 3;
            } else if(priv->sub == 3) {
                if(count_answers(peer, "204") == 2) {
                    next_step(gobj);
                } else if(peer->closed || since_mark > ANSWER_NOT_AFTER) {
                    gobj_log_error(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_INTERNAL,
                        "msg",          "%s", "TEST: a second request in its time was not answered",
                        "answer",       "%.40s", peer->rx,
                        "closed",       "%d", peer->closed,
                        NULL
                    );
                    next_step(gobj);
                }
            }
            break;

        default:
            break;
    }

    return 0;
}




                    /***************************
                     *          FSM
                     ***************************/




/*---------------------------------------------*
 *          Global methods table
 *---------------------------------------------*/
PRIVATE const GMETHODS gmt = {
    .mt_create = mt_create,
    .mt_start = mt_start,
    .mt_stop = mt_stop,
    .mt_play = mt_play,
    .mt_pause = mt_pause,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_TEST_BROWSER_LIMITS);

/***************************************************************************
 *          Create the GClass
 ***************************************************************************/
PRIVATE int create_gclass(gclass_name_t gclass_name)
{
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

    /*------------------------*
     *      States
     *------------------------*/
    ev_action_t st_idle[] = {
        {EV_TIMEOUT_PERIODIC,       ac_timeout,                 0},
        {0, 0, 0}
    };

    states_t states[] = {
        {ST_IDLE,                   st_idle},
        {0, 0}
    };

    event_type_t event_types[] = {
        {EV_TIMEOUT_PERIODIC,       0},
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
PUBLIC int register_c_test_browser_limits(void)
{
    return create_gclass(C_TEST_BROWSER_LIMITS);
}
