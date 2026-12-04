/***********************************************************************
 *          C_TEST_PEER_CONFIG.C
 *
 *          GClasses to test what a remote peer may put in the `__config__`
 *          of a subscription, through C_IEVENT_SRV: of its keys only
 *          `__first_shot__`, and of that key only a flag.
 *
 *          C_TEST_PEER_CONFIG_PUB (service `publisher`) publishes
 *          EV_TEST_FEED, and counts the subscriptions made to it
 *          (mt_subscription_added) and the first shots they ask.
 *
 *          C_TEST_PEER_CONFIG (service `tester`) drives the test through a
 *          C_IEVENT_CLI connected by websocket to the C_IEVENT_SRV gate.
 *          `alice` is in session, with no role at all, and writes her
 *          frames by hand, as a hostile peer does.
 *
 *              1. `alice` subscribes EV_TEST_FEED three times, each with a
 *                 `__first_shot__` that is a string of 64 KB and a number
 *                 of its own. The value is dropped (ONE warning, which
 *                 names the key), so the three are one subscription, made
 *                 once, with nothing in its `__config__` (the second and the third
 *                 repeat it: ONE warning). Up to 7.33.0 the key was kept
 *                 with whatever value the peer gave it, which
 *                 `max_subscription_size` did not measure: three
 *                 subscriptions of 64 KB each, and as many of 1 MB as
 *                 `max_subscriptions` lets a peer hold (5000: 5 GB).
 *              2. A dict, a list and a real in `__first_shot__` are dropped
 *                 the same way (no warning more: one per 10 s); `false` and
 *                 `0` are kept as they came, each in a subscription with a
 *                 `__filter__` of its own, and no warning.
 *              3. Nothing `alice` stored in the publisher is bigger than
 *                 a few bytes: the `__config__` of her three subscriptions
 *                 (none, `false`, `0`).
 *              4. She withdraws the first with the frame she subscribed it
 *                 with (the 64 KB string): the withdrawal is filtered the
 *                 same way, quietly, and matches. And the one of `false`.
 *                 One is left.
 *
 *          A wrong result is logged as an error, which the expected-logs
 *          check of main.c does not expect.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>
#include "c_test_peer_config.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define BIG_VALUE_SIZE  (64*1024)

/***************************************************************************
 *              Structures
 ***************************************************************************/

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE int send_raw_iev(
    hgobj gobj,
    hgobj cli,
    const char *msg_type,
    gobj_event_t event,
    json_t *kw      // owned
);
PRIVATE json_t *big_first_shot(int n);
PRIVATE int check(hgobj gobj, const char *what, BOOL ok);
PRIVATE int count_alice_subscriptions(hgobj gobj, size_t *config_size);
PRIVATE json_t *alice_config_of(hgobj gobj, int n);

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
int test_peer_config_failed = 0;
PRIVATE int subscriptions_added = 0;    // mt_subscription_added of EV_TEST_FEED

GOBJ_DEFINE_EVENT(EV_TEST_FEED);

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
    hgobj publisher;
    hgobj cli_alice;
    int step;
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

    priv->publisher = gobj_find_service("publisher", TRUE);
    priv->cli_alice = gobj_find_service("cli_alice", TRUE);

    /*
     *  All events (event NULL) is a local subscription
     */
    gobj_subscribe_event(gobj_find_service("__input_side__", TRUE), NULL, 0, gobj);
    gobj_subscribe_event(priv->cli_alice, NULL, 0, gobj);
    gobj_start_tree(priv->cli_alice);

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
 *  A frame of a peer, written by hand: what a hostile client can send, and
 *  C_IEVENT_CLI never would.
 ***************************************************************************/
PRIVATE int send_raw_iev(
    hgobj gobj,
    hgobj cli,
    const char *msg_type,
    gobj_event_t event,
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
    msg_iev_set_msg_type(gobj, kw, msg_type);

    gbuffer_t *gbuf = iev_create_to_gbuffer(gobj, event, kw);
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
 *  A `__first_shot__` of 64 KB, different for each `n`: yours
 ***************************************************************************/
PRIVATE json_t *big_first_shot(int n)
{
    char *big = gbmem_malloc(BIG_VALUE_SIZE + 1);
    memset(big, 'A', BIG_VALUE_SIZE);
    big[BIG_VALUE_SIZE] = 0;
    snprintf(big, BIG_VALUE_SIZE, "%d", n);
    big[strlen(big)] = 'A';
    json_t *jn = json_string(big);
    gbmem_free(big);
    return jn;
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
        test_peer_config_failed++;
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  The subscriptions of the publisher whose subscriber is alice's channel,
 *  and the bytes, as compact json, of all their `__config__`
 ***************************************************************************/
PRIVATE int count_alice_subscriptions(hgobj gobj, size_t *config_size)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *dl_subs = gobj_find_subscriptions(priv->publisher, EV_TEST_FEED, NULL, NULL);
    int count = 0;
    *config_size = 0;
    size_t idx; json_t *subs;
    json_array_foreach(dl_subs, idx, subs) {
        hgobj subscriber = (hgobj)(uintptr_t)kw_get_int(gobj, subs, "subscriber", 0, KW_REQUIRED);
        if(!gobj_has_attr(subscriber, "__username__") ||
                strcmp(gobj_read_str_attr(subscriber, "__username__"), "alice")!=0) {
            continue;
        }
        count++;
        json_t *jn_config = json_object_get(subs, "__config__");
        if(jn_config) {
            *config_size += json_dumpb(jn_config, NULL, 0, JSON_COMPACT|JSON_ENCODE_ANY);
        }
    }
    JSON_DECREF(dl_subs)
    return count;
}

/***************************************************************************
 *  The `__config__` stored with alice's subscription of `__filter__`
 *  {n: n}; not yours, NULL if there is no such subscription
 ***************************************************************************/
PRIVATE json_t *alice_config_of(hgobj gobj, int n)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *dl_subs = gobj_find_subscriptions(priv->publisher, EV_TEST_FEED, NULL, NULL);
    json_t *jn_config = NULL;
    size_t idx; json_t *subs;
    json_array_foreach(dl_subs, idx, subs) {
        json_t *jn_n = json_object_get(json_object_get(subs, "__filter__"), "n");
        if(jn_n && json_integer_value(jn_n) == n) {
            jn_config = json_object_get(subs, "__config__");    // held by the publisher
            break;
        }
    }
    JSON_DECREF(dl_subs)
    return jn_config;
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  alice in session: the test begins
 ***************************************************************************/
PRIVATE int ac_on_open(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(src == priv->cli_alice) {
        /*
         *  1. Three subscriptions that differ only in a 64 KB `__first_shot__`
         */
        for(int i=0; i<3; i++) {
            send_raw_iev(gobj, priv->cli_alice, "__subscribing__", EV_TEST_FEED,
                json_pack("{s:{s:o}, s:{s:i}}",
                    "__config__", "__first_shot__", big_first_shot(i),
                    "__filter__", "n", 1
                )
            );
        }
        set_timeout(priv->timer, 300);
    }

    JSON_DECREF(kw)
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_on_close(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    JSON_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Each timeout is one step of the test
 ***************************************************************************/
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    size_t config_size = 0;

    switch(priv->step++) {
        case 0:
            check(gobj, "a 64 KB __first_shot__ is not stored: the three are one subscription",
                count_alice_subscriptions(gobj, &config_size) == 1
            );
            check(gobj, "a 64 KB __first_shot__ is not stored: its __config__ is none (a json null)",
                config_size <= strlen("null")
            );
            check(gobj, "the one subscription was made once", subscriptions_added == 1);

            /*
             *  2. Other values that are no flag, and the two that are
             */
            send_raw_iev(gobj, priv->cli_alice, "__subscribing__", EV_TEST_FEED,
                json_pack("{s:{s:{s:i}}, s:{s:i}}",
                    "__config__", "__first_shot__", "a", 1,
                    "__filter__", "n", 10
                )
            );
            send_raw_iev(gobj, priv->cli_alice, "__subscribing__", EV_TEST_FEED,
                json_pack("{s:{s:[i,i]}, s:{s:i}}",
                    "__config__", "__first_shot__", 1, 2,
                    "__filter__", "n", 11
                )
            );
            send_raw_iev(gobj, priv->cli_alice, "__subscribing__", EV_TEST_FEED,
                json_pack("{s:{s:f}, s:{s:i}}",
                    "__config__", "__first_shot__", 0.5,
                    "__filter__", "n", 12
                )
            );
            send_raw_iev(gobj, priv->cli_alice, "__subscribing__", EV_TEST_FEED,
                json_pack("{s:{s:b}, s:{s:i}}",
                    "__config__", "__first_shot__", 0,
                    "__filter__", "n", 2
                )
            );
            send_raw_iev(gobj, priv->cli_alice, "__subscribing__", EV_TEST_FEED,
                json_pack("{s:{s:i}, s:{s:i}}",
                    "__config__", "__first_shot__", 0,
                    "__filter__", "n", 3
                )
            );
            set_timeout(priv->timer, 300);
            break;

        case 1:
            check(gobj, "a dict in __first_shot__ is dropped",
                json_object_get(alice_config_of(gobj, 10), "__first_shot__") == NULL
            );
            check(gobj, "a list in __first_shot__ is dropped",
                json_object_get(alice_config_of(gobj, 11), "__first_shot__") == NULL
            );
            check(gobj, "a real in __first_shot__ is dropped",
                json_object_get(alice_config_of(gobj, 12), "__first_shot__") == NULL
            );
            check(gobj, "__first_shot__ false is kept",
                json_is_false(json_object_get(alice_config_of(gobj, 2), "__first_shot__"))
            );
            {
                json_t *jn_first_shot = json_object_get(alice_config_of(gobj, 3), "__first_shot__");
                check(gobj, "__first_shot__ 0 is kept",
                    json_is_integer(jn_first_shot) && json_integer_value(jn_first_shot) == 0
                );
            }
            /*
             *  3. What alice stored
             */
            check(gobj, "alice holds six subscriptions",
                count_alice_subscriptions(gobj, &config_size) == 6
            );
            check(gobj, "the __config__ of all of them is a few bytes",
                config_size > 0 && config_size < 64
            );
            check(gobj, "each one was made once", subscriptions_added == 6);

            /*
             *  4. She withdraws what she subscribed, as she sent it
             */
            send_raw_iev(gobj, priv->cli_alice, "__unsubscribing__", EV_TEST_FEED,
                json_pack("{s:{s:o}, s:{s:i}}",
                    "__config__", "__first_shot__", big_first_shot(2),
                    "__filter__", "n", 1
                )
            );
            send_raw_iev(gobj, priv->cli_alice, "__unsubscribing__", EV_TEST_FEED,
                json_pack("{s:{s:b}, s:{s:i}}",
                    "__config__", "__first_shot__", 0,
                    "__filter__", "n", 2
                )
            );
            set_timeout(priv->timer, 300);
            break;

        case 2:
            check(gobj, "the withdrawals match what was stored: four are left",
                count_alice_subscriptions(gobj, &config_size) == 4
            );
            check(gobj, "the one of __first_shot__ 0 is left",
                json_object_get(alice_config_of(gobj, 3), "__first_shot__") != NULL
            );
            gobj_stop_tree(priv->cli_alice);
            set_timeout(priv->timer, 300);
            break;

        default:
            gobj_log_info(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INFO,
                "msg",          "%s", "peer config test done",
                NULL
            );
            set_yuno_must_die();
            break;
    }

    JSON_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The publisher: counts the subscriptions made to its feed
 ***************************************************************************/
PRIVATE int pub_mt_subscription_added(hgobj gobj, json_t *subs)
{
    gobj_event_t event = (gobj_event_t)(uintptr_t)kw_get_int(gobj, subs, "event", 0, KW_REQUIRED);
    if(event == EV_TEST_FEED) {
        subscriptions_added++;
    }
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
    .mt_start = mt_start,
    .mt_stop = mt_stop,
    .mt_play = mt_play,
    .mt_pause = mt_pause,
};
PRIVATE const GMETHODS gmt_pub = {
    .mt_subscription_added = pub_mt_subscription_added,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_TEST_PEER_CONFIG);
GOBJ_DEFINE_GCLASS(C_TEST_PEER_CONFIG_PUB);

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
        {EV_TEST_FEED,              EVF_PUBLIC_EVENT|EVF_OUTPUT_EVENT|EVF_NO_WARN_SUBS},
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
PUBLIC int register_c_test_peer_config(void)
{
    int ret = create_gclass(C_TEST_PEER_CONFIG);
    ret += create_gclass_pub(C_TEST_PEER_CONFIG_PUB);
    return ret;
}
