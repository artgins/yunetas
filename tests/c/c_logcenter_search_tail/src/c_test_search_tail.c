/***********************************************************************
 *          C_TEST_SEARCH_TAIL.C
 *
 *          Driver of the logcenter test: what `search` and `tail` answer.
 *
 *          The yuno has two services: `logcenter` (C_LOGCENTER, compiled
 *          into this test, on LOGCENTER_URL, with the log file LOG_FILE)
 *          and this driver, the default one. From a plain UDP socket the
 *          driver sends records in the sender's format (log_udp_handler.c),
 *          a NUL after each:
 *
 *              INFO     "zq-alpha one"
 *              INFO     "zq-beta \"quoted\" two"   escapes in the file
 *              WARNING  "zq-alpha three"
 *              INFO     "zq-alpha four"  \  ONE datagram: two records and
 *              INFO     "five"            > the first half of a third
 *              INFO     "zq-alpha six"   /  (its end in the next datagram)
 *              INFO     "zq-gamma seven"
 *              DEBUG    "zq-alpha cut      20 times: cut, not json
 *              INFO     "zq-gamma eight"
 *              INFO     "zq-alpha nine"
 *
 *          "five" has the text only in a key ("zq-alpha-key") and in a
 *          nested value: a search reads the string values of the first
 *          level.
 *
 *          It asks logcenter's stats every 50 ms until Info is 8, at most
 *          5 s, flushes the log file, and checks the `msg` of what these
 *          commands answer:
 *
 *              search zq-alpha             one, three, four, six, nine
 *              search zq-alpha maxcount=2  one, three
 *              search "quoted"             two
 *              search zq-alpha-key         nothing
 *              search zq-alpha nested      nothing
 *              search zq-nothing           nothing
 *              tail 1                      nine
 *              tail 2                      eight, nine
 *              tail 3                      seven, eight, nine
 *
 *          The cut records are in the file and are not json: no command
 *          answers them, and `tail 3` goes back over the twenty of them.
 *
 *          Then it removes the log file and asks again: `search` and
 *          `tail` must answer result -1 and a comment that starts with
 *          the yuno and names the file. Up to 7.33.0 they answered
 *          result 0 and an empty list, as if no record matched.
 *
 *          The test pins what the commands answer: it is green before and
 *          after the change that made them parse only the records they
 *          can answer (7.33.0).
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>
#include <stdio.h>
#include <inttypes.h>
#include <errno.h>
#include <limits.h>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include "c_test_search_tail.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define POLL_MSEC   50
#define MAX_POLLS   100     /* 5 s, below logcenter's first disk and memory check (10 s) */
#define GOOD_INFOS  8       /* the INFO records sent */
#define CUT_RECORDS 20      /* the DEBUG records sent cut, not json */

/***************************************************************************
 *              Structures
 ***************************************************************************/

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE size_t make_record(
    hgobj gobj,
    char *frame,
    size_t frame_size,
    int priority_byte,
    const char *body
);
PRIVATE void send_datagram(hgobj gobj, const char *bf, size_t len);
PRIVATE void send_record(hgobj gobj, int priority_byte, const char *body);
PRIVATE BOOL check_answer(
    hgobj gobj,
    const char *command,
    const char *text,
    const char *count,
    const char *expected
);
PRIVATE BOOL remove_log_file(hgobj gobj);
PRIVATE BOOL check_failure(
    hgobj gobj,
    const char *command,
    const char *text,
    const char *text_in_comment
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
    BOOL sent;
    int polls;
    uint32_t sequence;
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

    /*
     *  The log file of a run before: logcenter opens it when it plays
     */
    if(unlink(LOG_FILE) < 0 && errno != ENOENT) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "TEST: cannot remove the log file of a run before",
            "path",         "%s", LOG_FILE,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
    }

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
 *  One record in the sender's format, with its crc. Return its length,
 *  without the NUL that ends a frame for C_GSS_UDP_S (the NUL is there)
 ***************************************************************************/
PRIVATE size_t make_record(
    hgobj gobj,
    char *frame,
    size_t frame_size,
    int priority_byte,
    const char *body
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char head[12];
    uint32_t crc = 0;

    snprintf(head, sizeof(head), "%c%08"PRIX32, priority_byte, ++priv->sequence);
    for(size_t i=0; i<strlen(head); i++) {
        crc += (uint32_t)(unsigned char)head[i];
    }
    for(size_t i=0; i<strlen(body); i++) {
        crc += (uint32_t)(unsigned char)body[i];
    }
    snprintf(frame, frame_size, "%s%s%08"PRIX32, head, body, crc);
    return strlen(frame);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void send_datagram(hgobj gobj, const char *bf, size_t len)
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

/***************************************************************************
 *  One record in one datagram, with its NUL
 ***************************************************************************/
PRIVATE void send_record(hgobj gobj, int priority_byte, const char *body)
{
    char frame[512];

    size_t len = make_record(gobj, frame, sizeof(frame), priority_byte, body);
    send_datagram(gobj, frame, len + 1);
}

/***************************************************************************
 *  Run a command of logcenter and compare the `msg` of the records it
 *  answers, joined by '|', with `expected`
 ***************************************************************************/
PRIVATE BOOL check_answer(
    hgobj gobj,
    const char *command,
    const char *text,
    const char *count,
    const char *expected
)
{
    char got[512] = "";
    json_t *kw_command = json_object();
    if(text) {
        json_object_set_new(kw_command, "text", json_string(text));
    }
    if(count) {
        json_object_set_new(
            kw_command,
            strcmp(command, "tail")==0? "lines":"maxcount",
            json_string(count)
        );
    }

    json_t *jn_response = gobj_command(
        gobj_find_service("logcenter", TRUE),
        command,
        kw_command,
        gobj
    );
    json_t *jn_data = kw_get_list(gobj, jn_response, "data", 0, 0);
    int idx; json_t *jn_record;
    json_array_foreach(jn_data, idx, jn_record) {
        const char *msg = json_string_value(json_object_get(jn_record, "msg"));
        size_t ln = strlen(got);
        snprintf(got + ln, sizeof(got) - ln, "%s%s", ln? "|":"", msg? msg:"?");
    }
    JSON_DECREF(jn_response)

    if(strcmp(got, expected)!=0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST: wrong answer of a command of logcenter",
            "command",      "%s", command,
            "text",         "%s", text? text:"",
            "count",        "%s", count? count:"",
            "expected",     "%s", expected,
            "got",          "%s", got,
            NULL
        );
        return FALSE;
    }
    return TRUE;
}

/***************************************************************************
 *  Remove the log file of logcenter
 ***************************************************************************/
PRIVATE BOOL remove_log_file(hgobj gobj)
{
    if(unlink(LOG_FILE) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "TEST: unlink() FAILED",
            "path",         "%s", LOG_FILE,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return FALSE;
    }
    return TRUE;
}

/***************************************************************************
 *  Run a command of logcenter that must fail: result -1, no data, and a
 *  comment that starts with the yuno and has `text_in_comment`
 ***************************************************************************/
PRIVATE BOOL check_failure(
    hgobj gobj,
    const char *command,
    const char *text,
    const char *text_in_comment
)
{
    char prefix[NAME_MAX];
    json_t *kw_command = json_object();
    if(text) {
        json_object_set_new(kw_command, "text", json_string(text));
    }

    json_t *jn_response = gobj_command(
        gobj_find_service("logcenter", TRUE),
        command,
        kw_command,
        gobj
    );
    json_int_t result = kw_get_int(gobj, jn_response, "result", 0, 0);
    const char *comment = kw_get_str(gobj, jn_response, "comment", "", 0);
    json_t *jn_data = json_object_get(jn_response, "data");
    snprintf(prefix, sizeof(prefix), "%s: ", gobj_yuno_role_plus_name());

    BOOL ok = TRUE;
    if(result != -1 || !json_is_null(jn_data) ||
            strncmp(comment, prefix, strlen(prefix))!=0 ||
            !strstr(comment, text_in_comment)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST: a command of logcenter did not answer its failure",
            "command",      "%s", command,
            "result",       "%d", (int)result,
            "comment",      "%s", comment,
            "data_items",   "%d", (int)json_array_size(jn_data),
            NULL
        );
        ok = FALSE;
    }
    JSON_DECREF(jn_response)
    return ok;
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  First: send the records. Then: ask the stats until the last one is in,
 *  and ask the commands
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

        send_record(gobj, '6', "{\"msgset\":\"Test\",\"msg\":\"zq-alpha one\"}");
        send_record(gobj, '6', "{\"msgset\":\"Test\",\"msg\":\"zq-beta \\\"quoted\\\" two\"}");
        send_record(gobj, '4', "{\"msgset\":\"Test\",\"msg\":\"zq-alpha three\"}");

        /*
         *  Two records and the first half of a third in one datagram, its
         *  second half in the next
         */
        char bf[1024];
        size_t len = 0;
        len += make_record(gobj, bf + len, sizeof(bf) - len, '6',
            "{\"msgset\":\"Test\",\"msg\":\"zq-alpha four\"}") + 1;
        len += make_record(gobj, bf + len, sizeof(bf) - len, '6',
            "{\"msgset\":\"Test\",\"msg\":\"five\",\"zq-alpha-key\":\"v\","
            "\"sub\":{\"msg\":\"zq-alpha nested\"}}") + 1;
        size_t third = make_record(gobj, bf + len, sizeof(bf) - len, '6',
            "{\"msgset\":\"Test\",\"msg\":\"zq-alpha six\"}") + 1;
        send_datagram(gobj, bf, len + third/2);
        send_datagram(gobj, bf + len + third/2, third - third/2);

        send_record(gobj, '6', "{\"msgset\":\"Test\",\"msg\":\"zq-gamma seven\"}");
        for(int i=0; i<CUT_RECORDS; i++) {
            send_record(gobj, '7', "{\"msgset\":\"Test\",\"msg\":\"zq-alpha cut");
        }
        send_record(gobj, '6', "{\"msgset\":\"Test\",\"msg\":\"zq-gamma eight\"}");
        send_record(gobj, '6', "{\"msgset\":\"Test\",\"msg\":\"zq-alpha nine\"}");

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

    if(info < GOOD_INFOS && ++priv->polls < MAX_POLLS) {
        JSON_DECREF(jn_stats)
        set_timeout(priv->timer, POLL_MSEC);
        KW_DECREF(kw)
        return 0;
    }

    if(info != GOOD_INFOS ||
            kw_get_int(gobj, jn_stats, "data`Warning", -1, 0) != 1 ||
            kw_get_int(gobj, jn_stats, "data`Debug", -1, 0) != CUT_RECORDS) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST: logcenter did not get the records",
            "info",         "%d", (int)info,
            "polls",        "%d", priv->polls,
            NULL
        );
    } else {
        /*
         *  The commands read the file: what the handler holds goes to it
         */
        rotatory_flush(0);

        int wrong = 0;
        wrong += !check_answer(gobj, "search", "zq-alpha", NULL,
            "zq-alpha one|zq-alpha three|zq-alpha four|zq-alpha six|zq-alpha nine");
        wrong += !check_answer(gobj, "search", "zq-alpha", "2",
            "zq-alpha one|zq-alpha three");
        wrong += !check_answer(gobj, "search", "\"quoted\"", NULL,
            "zq-beta \"quoted\" two");
        wrong += !check_answer(gobj, "search", "zq-alpha-key", NULL, "");
        wrong += !check_answer(gobj, "search", "zq-alpha nested", NULL, "");
        wrong += !check_answer(gobj, "search", "zq-nothing", NULL, "");
        wrong += !check_answer(gobj, "tail", NULL, "1",
            "zq-alpha nine");
        wrong += !check_answer(gobj, "tail", NULL, "2",
            "zq-gamma eight|zq-alpha nine");
        wrong += !check_answer(gobj, "tail", NULL, "3",
            "zq-gamma seven|zq-gamma eight|zq-alpha nine");

        /*
         *  With no file to read, the commands say so. The file is removed
         *  before each one: the ERROR the first one logs goes to this same
         *  log file, and the handler makes it again.
         */
        wrong += !remove_log_file(gobj);
        wrong += !check_failure(gobj, "search", "zq-alpha", LOG_FILE);
        wrong += !remove_log_file(gobj);
        wrong += !check_failure(gobj, "tail", NULL, LOG_FILE);

        if(!wrong) {
            gobj_log_info(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INFO,
                "msg",          "%s", "TEST: search and tail answer the records of the log file",
                NULL
            );
        }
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
GOBJ_DEFINE_GCLASS(C_TEST_SEARCH_TAIL);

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
PUBLIC int register_c_test_search_tail(void)
{
    return create_gclass(C_TEST_SEARCH_TAIL);
}
