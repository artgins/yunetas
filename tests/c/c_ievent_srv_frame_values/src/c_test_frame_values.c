/***********************************************************************
 *          C_TEST_FRAME_VALUES.C
 *
 *          GClasses to test what a frame of a peer may cost to parse:
 *          `max_frame_values` of C_IEVENT_SRV.
 *
 *          C_TEST_FRAME_PUB (service `publisher`): the service the peers
 *          open their session with. It declares EV_TEST_PEER_MSG public,
 *          so the gate knows the event.
 *
 *          C_TEST_FRAME_VALUES (service `tester`) drives the test through
 *          two C_IEVENT_CLI connected by websocket to the C_IEVENT_SRV
 *          gate, and hears what the gate hands on (it subscribes the
 *          C_IOGATE). `alice` and `bob` are in session, with no role at
 *          all, and their frames are written by hand, as a hostile peer
 *          writes them.
 *
 *              1. `alice`, on a gate with the default (1000000 values):
 *                  - a frame with ONE string of 3 MB (a binary sent as
 *                    `content64`, in small): delivered. Bytes are not what
 *                    is limited.
 *                  - a frame with a list of 200000 integers: delivered.
 *                  - a frame of 2 MB with a list of 1000001 integers: not
 *                    parsed, a warning, her channel closed. Up to 7.33.0 it
 *                    was parsed (40 MB) and delivered; as `[{},{},...]` the
 *                    same count takes 232 MB, and the 16 MB of a default
 *                    max block 1.26 GB.
 *              2. `bob`, on a gate with `max_frame_values` 1000:
 *                  - a frame of 2 values in its kw, one a string of 300 KB
 *                    made of `[{},{},\"` (150000 brackets, braces, commas
 *                    and escaped quotes that are text): delivered.
 *                  - a frame of EXACTLY 1000 values, most of them `{}`:
 *                    delivered. The count is exact for a json: the test
 *                    counts the values of the frame it built.
 *                  - the same with one value more, 1001: not parsed, a
 *                    warning, his channel closed.
 *
 *          A wrong result is logged as an error, which the expected-logs
 *          check of main.c does not expect.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>
#include "c_test_frame_values.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define BIG_STRING_SIZE     (3*1024*1024)
#define LEGIT_VALUES        200000
#define DEFAULT_MAX_VALUES  1000000
#define SMALL_MAX_VALUES    1000

/***************************************************************************
 *              Structures
 ***************************************************************************/

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE int send_raw_frame(
    hgobj gobj,
    hgobj cli,
    json_t *kw      // owned
);
PRIVATE json_t *frame_of_values(hgobj gobj, const char *what, size_t values, BOOL dicts);
PRIVATE size_t count_values(json_t *jn);
PRIVATE int check(hgobj gobj, const char *what, BOOL ok);
PRIVATE hgobj find_gate_of(hgobj gobj, const char *username);

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
int test_frame_values_failed = 0;

GOBJ_DEFINE_EVENT(EV_TEST_PEER_MSG);

/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type------------name----------------flag----------------default-----description--*/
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
    hgobj cli_alice;
    hgobj cli_bob;
    int opened;
    int step;
    json_t *delivered;      // "what" of each frame the gate handed on -> the size of its "pad"
    BOOL alice_closed;
    BOOL bob_closed;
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
    priv->delivered = json_object();
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    JSON_DECREF(priv->delivered)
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

    priv->cli_alice = gobj_find_service("cli_alice", TRUE);
    priv->cli_bob = gobj_find_service("cli_bob", TRUE);

    /*
     *  All events (event NULL) is a local subscription
     */
    gobj_subscribe_event(gobj_find_service("__input_side__", TRUE), NULL, 0, gobj);
    gobj_subscribe_event(priv->cli_alice, NULL, 0, gobj);
    gobj_subscribe_event(priv->cli_bob, NULL, 0, gobj);
    gobj_start_tree(priv->cli_alice);
    gobj_start_tree(priv->cli_bob);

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
 *  A frame of a peer in session, written by hand: the event
 *  EV_TEST_PEER_MSG with `kw`, routed to the `publisher`, as compact json.
 ***************************************************************************/
PRIVATE int send_raw_frame(
    hgobj gobj,
    hgobj cli,
    json_t *kw      // owned
)
{
    json_t *jn_ievent_id = json_pack("{s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s}",
        "dst_yuno", "",
        "dst_role", "",
        "dst_service", "publisher",
        "src_yuno", gobj_yuno_name(),
        "src_role", gobj_yuno_role(),
        "src_service", gobj_name(gobj),
        "user", "",
        "host", ""
    );
    msg_iev_push_stack(gobj, kw, IEVENT_STACK_ID, jn_ievent_id);
    msg_iev_set_msg_type(gobj, kw, "__message__");

    gbuffer_t *gbuf = iev_create_to_gbuffer(gobj, EV_TEST_PEER_MSG, kw);
    if(!gbuf) {
        // Error already logged
        return -1;
    }
    return gobj_send_event(
        gobj_bottom_gobj(cli),
        EV_SEND_MESSAGE,
        json_pack("{s:I}", "gbuffer", (json_int_t)(uintptr_t)gbuf),
        cli
    );
}

/***************************************************************************
 *  The json values of `jn`, itself included: what its parse allocates
 ***************************************************************************/
PRIVATE size_t count_values(json_t *jn)
{
    size_t values = 1;
    if(json_is_object(jn)) {
        const char *key; json_t *jn_value;
        json_object_foreach(jn, key, jn_value) {
            values += count_values(jn_value);
        }
    } else if(json_is_array(jn)) {
        size_t idx; json_t *jn_value;
        json_array_foreach(jn, idx, jn_value) {
            values += count_values(jn_value);
        }
    }
    return values;
}

/***************************************************************************
 *  The kw of a frame that, sent by send_raw_frame(), holds EXACTLY `values`
 *  json values: {"what": what, "list": [...]}, the list filled with `{}`
 *  (`dicts`) or with integers. The frame adds its own: the root, its
 *  "event", its routing; they are counted on a frame built the same way.
 ***************************************************************************/
PRIVATE json_t *frame_of_values(hgobj gobj, const char *what, size_t values, BOOL dicts)
{
    /*
     *  The values of the frame with an empty list
     */
    json_t *kw_probe = json_pack("{s:s, s:[]}", "what", what, "list");
    json_t *jn_ievent_id = json_pack("{s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s}",
        "dst_yuno", "",
        "dst_role", "",
        "dst_service", "publisher",
        "src_yuno", gobj_yuno_name(),
        "src_role", gobj_yuno_role(),
        "src_service", gobj_name(gobj),
        "user", "",
        "host", ""
    );
    msg_iev_push_stack(gobj, kw_probe, IEVENT_STACK_ID, jn_ievent_id);
    msg_iev_set_msg_type(gobj, kw_probe, "__message__");
    size_t base = 2 + count_values(kw_probe);   // the root and its "event"
    JSON_DECREF(kw_probe)

    json_t *jn_list = json_array();
    for(size_t i=base; i<values; i++) {
        json_array_append_new(jn_list, dicts? json_object(): json_integer(0));
    }
    return json_pack("{s:s, s:o}", "what", what, "list", jn_list);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int check(hgobj gobj, const char *what, BOOL ok)
{
    if(!ok) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST FAIL",
            "what",         "%s", what,
            NULL
        );
        test_frame_values_failed++;
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  The C_IEVENT_SRV of the channel of `username`, on the server side
 ***************************************************************************/
PRIVATE hgobj find_gate_of(hgobj gobj, const char *username)
{
    hgobj input_side = gobj_find_service("__input_side__", TRUE);
    for(hgobj channel = gobj_first_child(input_side); channel; channel = gobj_next_child(channel)) {
        for(hgobj child = gobj_first_child(channel); child; child = gobj_next_child(child)) {
            if(gobj_typeof_gclass(child, C_IEVENT_SRV) &&
                    strcmp(gobj_read_str_attr(child, "__username__"), username)==0) {
                return child;
            }
        }
    }
    return NULL;
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  A client in session. With the two, the test begins.
 ***************************************************************************/
PRIVATE int ac_on_open(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(src == priv->cli_alice || src == priv->cli_bob) {
        if(++priv->opened == 2) {
            set_timeout(priv->timer, 100);
        }
    }

    JSON_DECREF(kw)
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_on_close(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(src == priv->cli_alice) {
        priv->alice_closed = TRUE;
    } else if(src == priv->cli_bob) {
        priv->bob_closed = TRUE;
    }
    JSON_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  A frame of a peer, as the gate hands it on (through its channel and the
 *  C_IOGATE, which this gobj subscribes): keep its name and what it held
 ***************************************************************************/
PRIVATE int ac_peer_msg(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *what = kw_get_str(gobj, kw, "what", "", 0);
    json_t *jn_pad = json_object_get(kw, "pad");
    json_t *jn_list = json_object_get(kw, "list");
    json_object_set_new(
        priv->delivered,
        what,
        json_integer(jn_pad?
            (json_int_t)json_string_length(jn_pad) :
            (json_int_t)json_array_size(jn_list)
        )
    );

    JSON_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Each timeout is one step of the test
 ***************************************************************************/
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    switch(priv->step++) {
        case 0:
            /*
             *  1. alice, the default: bytes are not limited, nor a list a
             *  yuno sends
             */
            {
                char *pad = gbmem_malloc(BIG_STRING_SIZE + 1);
                memset(pad, 'A', BIG_STRING_SIZE);
                pad[BIG_STRING_SIZE] = 0;
                send_raw_frame(gobj, priv->cli_alice,
                    json_pack("{s:s, s:s}", "what", "big string", "pad", pad)
                );
                gbmem_free(pad);

                json_t *jn_list = json_array();
                for(int i=0; i<LEGIT_VALUES; i++) {
                    json_array_append_new(jn_list, json_integer(0));
                }
                send_raw_frame(gobj, priv->cli_alice,
                    json_pack("{s:s, s:o}", "what", "legit list", "list", jn_list)
                );
            }
            set_timeout(priv->timer, 1000);
            break;

        case 1:
            check(gobj, "default: a frame with a 3 MB string is delivered",
                kw_get_int(gobj, priv->delivered, "big string", -1, 0) == BIG_STRING_SIZE
            );
            check(gobj, "default: a frame with 200000 values is delivered",
                kw_get_int(gobj, priv->delivered, "legit list", -1, 0) == LEGIT_VALUES
            );
            check(gobj, "default: alice is in session", !priv->alice_closed);

            /*
             *  1. alice, the default: one value more than the maximum
             */
            send_raw_frame(gobj, priv->cli_alice,
                frame_of_values(gobj, "over default", DEFAULT_MAX_VALUES + 1, FALSE)
            );

            /*
             *  2. bob, 1000 values: punctuation inside a string is text
             */
            {
                hgobj gate_bob = find_gate_of(gobj, "bob");
                check(gobj, "the gate of bob's channel", gate_bob != NULL);
                if(gate_bob) {
                    gobj_write_integer_attr(gate_bob, "max_frame_values", SMALL_MAX_VALUES);
                }
                const char unit[] = "[{},{},\"";    // 8 bytes: 9 in the frame, the quote escaped
                size_t units = 300*1024/(sizeof(unit)-1);
                char *pad = gbmem_malloc(units*(sizeof(unit)-1) + 1);
                for(size_t i=0; i<units; i++) {
                    memcpy(pad + i*(sizeof(unit)-1), unit, sizeof(unit)-1);
                }
                pad[units*(sizeof(unit)-1)] = 0;
                send_raw_frame(gobj, priv->cli_bob,
                    json_pack("{s:s, s:s}", "what", "punctuation", "pad", pad)
                );
                json_object_set_new(priv->delivered, "punctuation expected",
                    json_integer((json_int_t)(units*(sizeof(unit)-1)))
                );
                gbmem_free(pad);
            }
            send_raw_frame(gobj, priv->cli_bob,
                frame_of_values(gobj, "exactly the maximum", SMALL_MAX_VALUES, TRUE)
            );
            set_timeout(priv->timer, 1000);
            break;

        case 2:
            check(gobj, "default: a frame of 1000001 values is not delivered",
                !kw_has_key(priv->delivered, "over default")
            );
            check(gobj, "default: a frame of 1000001 values closes the channel",
                priv->alice_closed
            );
            check(gobj, "1000: punctuation inside a string is not counted",
                kw_get_int(gobj, priv->delivered, "punctuation", -1, 0) ==
                kw_get_int(gobj, priv->delivered, "punctuation expected", -2, 0)
            );
            check(gobj, "1000: a frame of exactly 1000 values is delivered",
                kw_get_int(gobj, priv->delivered, "exactly the maximum", -1, 0) > 900
            );
            check(gobj, "1000: bob is in session", !priv->bob_closed);
            gobj_stop_tree(priv->cli_alice);

            /*
             *  2. bob: one value more
             */
            send_raw_frame(gobj, priv->cli_bob,
                frame_of_values(gobj, "over the maximum", SMALL_MAX_VALUES + 1, TRUE)
            );
            set_timeout(priv->timer, 500);
            break;

        case 3:
            check(gobj, "1000: a frame of 1001 values is not delivered",
                !kw_has_key(priv->delivered, "over the maximum")
            );
            check(gobj, "1000: a frame of 1001 values closes the channel",
                priv->bob_closed
            );
            gobj_stop_tree(priv->cli_bob);
            set_timeout(priv->timer, 300);
            break;

        default:
            gobj_log_info(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INFO,
                "msg",          "%s", "frame values test done",
                NULL
            );
            set_yuno_must_die();
            break;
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
    .mt_create = mt_create,
    .mt_destroy = mt_destroy,
    .mt_start = mt_start,
    .mt_stop = mt_stop,
    .mt_play = mt_play,
    .mt_pause = mt_pause,
};
PRIVATE const GMETHODS gmt_pub = {
    0
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_TEST_FRAME_VALUES);
GOBJ_DEFINE_GCLASS(C_TEST_FRAME_PUB);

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
        {EV_TIMEOUT,                ac_timeout,                 0},
        {EV_ON_OPEN,                ac_on_open,                 0},
        {EV_ON_CLOSE,               ac_on_close,                0},
        {EV_TEST_PEER_MSG,          ac_peer_msg,                0},
        {0,0,0}
    };

    states_t states[] = {
        {ST_IDLE,                   st_idle},
        {0, 0}
    };

    event_type_t event_types[] = {
        {EV_TIMEOUT,                0},
        {EV_ON_OPEN,                0},
        {EV_ON_CLOSE,               0},
        {EV_TEST_PEER_MSG,          0},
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
PRIVATE int create_gclass_pub(gclass_name_t gclass_name)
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
        {0,0,0}
    };

    states_t states[] = {
        {ST_IDLE,                   st_idle},
        {0, 0}
    };

    event_type_t event_types[] = {
        {EV_TEST_PEER_MSG,          EVF_PUBLIC_EVENT|EVF_OUTPUT_EVENT|EVF_NO_WARN_SUBS},  // public: the gate must know it
        {0, 0}
    };

    __gclass__ = gclass_create(
        gclass_name,
        event_types,
        states,
        &gmt_pub,
        0,  // lmt,
        attrs_table,
        0,  // priv size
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
PUBLIC int register_c_test_frame_values(void)
{
    int ret = create_gclass(C_TEST_FRAME_VALUES);
    ret += create_gclass_pub(C_TEST_FRAME_PUB);
    return ret;
}
