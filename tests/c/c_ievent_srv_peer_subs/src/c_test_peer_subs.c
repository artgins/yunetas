/***********************************************************************
 *          C_TEST_PEER_SUBS.C
 *
 *          GClasses to test what a remote peer may put in a subscription,
 *          and what it may hold.
 *
 *          C_TEST_PEER_SINK: a local subscriber, keeps what it gets under
 *          its name.
 *
 *          C_TEST_PEER_PUB (service `publisher`) publishes:
 *              EV_TEST_FEED    {topic_name, node, secret}
 *              EV_TEST_OPEN    {what}
 *              EV_TEST_SECRET  EVF_AUTHZ_SUBSCRIBE: only `bob` may
 *
 *          C_TEST_PEER_SUBS (service `tester`) drives the test through two
 *          C_IEVENT_CLI connected by websocket to the C_IEVENT_SRV gate,
 *          whose channels allow 4 subscriptions of 512 bytes at most.
 *          `alice` writes her frames by hand, as a hostile peer would;
 *          `bob` is a plain client.
 *
 *              1. The subscribers of EV_TEST_FEED, in this order:
 *                  - `strip`, local, with __local__ {secret} and
 *                    __global__ {sink: strip}
 *                  - `alice`, with __global__ {topic_name: users, node:
 *                    FORGED, __md_iev__, __service__}, __local__ {secret}
 *                    and a key that is none of them
 *                  - `bob`, with __filter__ {topic_name: devices} and
 *                    __global__ {tag: bob}
 *                  - `local`, local, plain
 *                 and `alice` subscribes EV_TEST_OPEN with __global__
 *                 {gbuffer: 1}.
 *                 The publisher publishes {topic_name: devices, node: dev1,
 *                 secret}. Each one gets what IT asked, and nobody else's:
 *                 `bob` and `local` the event whole (up to 7.25.4 the
 *                 publish shared one kw, and `bob` got nothing -- alice's
 *                 topic_name failed his filter -- and `local` got alice's
 *                 forgery without the secret, and her __md_iev__), `alice`
 *                 her keys but not the framework's, and the secret (a peer
 *                 may not remove keys), and the publisher's kw is left as it
 *                 was. The keys dropped are logged once.
 *              2. `alice` holds 3; she asks 4 more of EV_TEST_OPEN: 1 is
 *                 accepted, 3 refused (max_subscriptions, logged once), 2
 *                 with a __filter__ over 512 bytes are refused (logged
 *                 once); she withdraws 5 times what she never had, with a
 *                 2 KB key (logged once, capped); she asks EV_TEST_SECRET 3
 *                 times (refused, logged once). Up to 7.25.4 there was no
 *                 cap, and each of these frames wrote its log line, as big
 *                 as the peer wanted.
 *              3. `bob` withdraws his subscription, with its __global__: it
 *                 goes (up to 7.25.4 the server compared it with the one it
 *                 had stored, which carries the back-metadata of the gate,
 *                 and it stayed until the channel closed).
 *              3b. `alice` sends a command, a stats request and an event,
 *                 and a subscription, each with its own `__username__`
 *                 ("admin") and, in the routing stack, `__username__`,
 *                 `input_channel` and `input_service`: the service sees the
 *                 gate's values, never the peer's (up to 7.25.4
 *                 kw_set_dict_value() kept a key that was already there, so
 *                 the peer's `__username__` reached command_parser's authz).
 *              3c. EV_TEST_BIN carries a gbuffer, to two remote
 *                 subscribers (`alice`, `bob`: each subscription a twin of
 *                 the kw, sharing its gbuffer) and one local (`local`, the
 *                 kw itself). Each gets the bytes, and when the publish
 *                 returns the gbuffer holds only the publisher's reference:
 *                 no twin releases it twice, none keeps it.
 *              4. The publisher publishes EV_TEST_OPEN: `alice`'s
 *                 subscription without filter gets it, without the
 *                 `gbuffer` she set (up to 7.25.4 the gate took her integer
 *                 for a gbuffer when it serialized the event: a crash).
 *                 Her `gbuffer` no longer reaches the gate (it did up to
 *                 7.30.16): the parse of the frame drops it, with its own
 *                 WARNING.
 *              5. What the gate keeps to route the events back:
 *                 `alice`'s EV_TEST_OPEN frame carries a 4 KB key of her
 *                 own in `__md_iev__`, which is not stored (up to 7.25.4 the
 *                 whole `__md_iev__` was, after max_subscription_size was
 *                 measured), and a subscription whose routing (a 1 KB
 *                 `host`) is over the 512 bytes is refused, logged once.
 *              6. `alice` repeats her EV_TEST_BIN subscription 3 times: it
 *                 is kept as it is (no delete and add again, no second
 *                 mt_subscription_added), logged once. Up to 7.25.4 each
 *                 repeat logged a warning with a stack and the whole kw.
 *              7. `alice` sends 3 commands, with a 2 KB key, to `tester`, a
 *                 service her channel may not reach: 3 negative answers,
 *                 ONE warning, capped; 2 commands that name no command: 2
 *                 negative answers, ONE warning; a command whose routing is
 *                 her own service and whose `service` is `__yuno__`: a
 *                 negative answer, no warning more (the same kind of log,
 *                 capped; up to 7.30.14 it reached `__yuno__`: its `help`,
 *                 and `write-attr`, `shutdown`...); then a frame without routing (no
 *                 `__md_iev__`, 50 KB): a warning, capped, and her channel
 *                 is closed. Up to 7.25.4 each such frame logged an error
 *                 with a stack and the whole kw, and was processed.
 *              8b. The transport of bob's channel says EV_ON_OPEN to its
 *                 gate in the session: an event of the gate's own tree that
 *                 its FSM does not take there is an ERROR, and is not sent to
 *                 bob. Up to 7.30.14 every such event went to the peer as a
 *                 frame (the EV_TIMEOUT of a card refused in a session).
 *              8. The server sends `bob` two events of its own, through the
 *                 gate of his channel: with no __service__ it reaches the
 *                 subscribers of his transport (the service of his identity
 *                 card), with __service__ the service named. Up to 7.26.9 both
 *                 closed his channel: the gate addressed an anonymous yuno by
 *                 its own label for it ("It's not my name").
 *
 *              9. `alice` sends two answers to `tester`, which asked her
 *                 nothing: neither reaches it, no warning more (the kind of
 *                 7, capped), and her channel stays. `tester` sends a
 *                 command and a stats request to `bob` by the gate of his
 *                 channel: both answers reach it, although bob has no role
 *                 in `tester`, and his channel stays. So does an event of
 *                 his that is no answer (a console is a stream of them). A
 *                 command of bob to
 *                 `tester` is still refused (his own warning): to be asked
 *                 gives him no right to ask. Up to 7.34.55 each of
 *                 these answers closed the channel: a command through the
 *                 link of a control center to its own agent cut the node.
 *
 *             10. Two services of `bob` (two views of one page) subscribe
 *                 EV_TEST_FEED with the same __filter__: two subscriptions.
 *                 One withdraws its own, and the other one stays and gets
 *                 the next event. Up to 7.34.57 both went, and the second
 *                 view got no more events.
 *
 *             11. Each subscription refused above is told to the client
 *                 (EV_SUBSCRIPTION_REFUSED): `tester`, the service that
 *                 alice's frames name, gets the event, the service, the
 *                 cause and the filter of each one, with no filter when the
 *                 cause is the size. An event that `publisher` does not
 *                 publish is refused, and told, too: `not_public` to bob,
 *                 and `authz` to alice, who has no permission and so does
 *                 not learn which events are public. A subscription that
 *                 `publisher` itself refuses (EV_TEST_OWN, in its
 *                 mt_subscription_added) is told to bob as
 *                 `refused_by_service`. The client says it in
 *                 ONE warning. Up to 7.44.5 the client knew nothing.
 *
 *          A wrong result is logged as an error, which the expected-logs
 *          check of main.c does not expect.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>
#include "c_test_peer_subs.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/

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
PRIVATE int send_raw_iev2(
    hgobj gobj,
    hgobj cli,
    const char *msg_type,
    gobj_event_t event,
    json_t *kw,     // owned
    const char *dst_service,
    const char *host
);
PRIVATE int send_frame_without_routing(hgobj gobj, hgobj cli, gobj_event_t event, json_t *kw);
PRIVATE void check_alice_routing(hgobj gobj);
PRIVATE int check(hgobj gobj, const char *what, BOOL ok);
PRIVATE json_t *received_one(hgobj gobj, const char *name);
PRIVATE int count_subscriptions_of(hgobj gobj, hgobj publisher, gobj_event_t event, const char *username);
PRIVATE void record_feed(const char *name, json_t *kw);
PRIVATE void check_stamped(hgobj gobj, const char *what);
PRIVATE void record_bin(hgobj gobj, const char *name, json_t *kw);
PRIVATE hgobj find_gate_of(hgobj gobj, const char *username);
PRIVATE void check_refusals(hgobj gobj, const char *cause, int count, gobj_event_t event, BOOL filter);

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
int test_peer_subs_failed = 0;
PRIVATE json_t *received = 0;   // subscriber name -> [kw, ...] of EV_TEST_FEED
PRIVATE json_t *stamped = 0;    // "command", "stats", "event" -> the kw the service saw
PRIVATE json_t *bins = 0;       // subscriber name -> the bytes of EV_TEST_BIN it got
PRIVATE int bin_refcount_after = -1;    // the gbuffer's refcount when the publish returned
PRIVATE int bin_subscriptions_added = 0;    // mt_subscription_added of EV_TEST_BIN
PRIVATE int bin_added_before_repeat = -1;
PRIVATE int asked_answers = 0;          // 9. answers of the peers to `tester`, by the gate
PRIVATE int unasked_answers = 0;
PRIVATE int negative_answers = 0;       // command answers with a negative result
PRIVATE BOOL alice_closed = FALSE;
PRIVATE json_t *refusals = 0;   // 11. cause -> [kw, ...] of EV_SUBSCRIPTION_REFUSED

GOBJ_DEFINE_EVENT(EV_TEST_FEED);
GOBJ_DEFINE_EVENT(EV_TEST_OPEN);
GOBJ_DEFINE_EVENT(EV_TEST_SECRET);
GOBJ_DEFINE_EVENT(EV_TEST_OWN);
GOBJ_DEFINE_EVENT(EV_TEST_EMIT);
GOBJ_DEFINE_EVENT(EV_TEST_PEER_MSG);
GOBJ_DEFINE_EVENT(EV_TEST_BIN);

/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type------------name----------------flag----------------default-----description--*/
SDATA (DTP_POINTER,     "subscriber",       0,                  0,          "subscriber of output-events. Not a child gobj."),
SDATA_END()
};

/*---------------------------------------------*
 *      Authz of the publisher: its `read` is also what a subscription asks
 *---------------------------------------------*/
PRIVATE const char *read_alias[] = {"__subscribe_event__", 0};

PRIVATE sdata_desc_t pub_authz_table[] = {
/*-AUTHZ-- type---------name------------flag----alias-------items---description--*/
SDATAAUTHZ (DTP_SCHEMA, "read",         0,      read_alias, 0,      "Permission to read the feed"),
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
    hgobj cli_bob;
    int opened;
    int step;
    int opens_to_alice;
    int unaddressed_to_bob;     // 8. heard through bob's transport, sent with no __service__
    int addressed_to_bob;       // 8. delivered by name, with __service__
    hgobj sink_strip;
    hgobj sink_local;
    hgobj view_1;               // 10. two services of bob
    hgobj view_2;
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
    priv->sink_strip = gobj_create_pure_child("strip", C_TEST_PEER_SINK, 0, gobj);
    priv->sink_local = gobj_create_pure_child("local", C_TEST_PEER_SINK, 0, gobj);
    priv->view_1 = gobj_create_service("view_1", C_TEST_PEER_SINK, 0, gobj);
    priv->view_2 = gobj_create_service("view_2", C_TEST_PEER_SINK, 0, gobj);
    received = json_object();
    stamped = json_object();
    bins = json_object();
    refusals = json_object();
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    JSON_DECREF(received)
    JSON_DECREF(stamped)
    JSON_DECREF(bins)
    JSON_DECREF(refusals)
}

/***************************************************************************
 *      Framework Method start
 ***************************************************************************/
PRIVATE int mt_start(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_start(priv->timer);
    gobj_start(priv->sink_strip);
    gobj_start(priv->sink_local);
    gobj_start(priv->view_1);
    gobj_start(priv->view_2);
    return 0;
}

/***************************************************************************
 *      Framework Method stop
 ***************************************************************************/
PRIVATE int mt_stop(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_stop(priv->timer);
    gobj_stop(priv->sink_strip);
    gobj_stop(priv->sink_local);
    gobj_stop(priv->view_1);
    gobj_stop(priv->view_2);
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
    priv->cli_bob = gobj_find_service("cli_bob", TRUE);

    gobj_write_bool_attr(gobj_yuno(), "enable_subscription_authz", TRUE);

    /*
     *  The first subscriber: removes `secret` and adds `sink` in ITS event
     */
    gobj_subscribe_event(
        priv->publisher,
        EV_TEST_FEED,
        json_pack("{s:{s:i}, s:{s:s}}",
            "__local__", "secret", 1,
            "__global__", "sink", "strip"
        ),
        priv->sink_strip
    );
    gobj_subscribe_event(priv->publisher, EV_TEST_BIN, 0, priv->sink_local);

    /*
     *  All events (event NULL) is a local subscription: C_IEVENT_CLI sends
     *  only explicit events to the remote side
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
 *  11. The refusals of `event` by `cause` that `tester` got: all of
 *  `publisher`, each with the filter its frame had, or with none
 ***************************************************************************/
PRIVATE void check_refusals(hgobj gobj, const char *cause, int count, gobj_event_t event, BOOL filter)
{
    char what[NAME_MAX];
    snprintf(what, sizeof(what), "%s %s", cause, event);
    json_t *jn_list = json_object_get(refusals, what);
    snprintf(what, sizeof(what), "%d refusals of %s told by '%s' (got %d)",
        count, event, cause, (int)json_array_size(jn_list)
    );
    check(gobj, what, (int)json_array_size(jn_list) == count);

    json_int_t last_n = -1;
    int idx; json_t *kw;
    json_array_foreach(jn_list, idx, kw) {
        snprintf(what, sizeof(what), "'%s' names its service", cause);
        check(gobj, what,
            strcmp(kw_get_str(gobj, kw, "service", "", KW_REQUIRED), "publisher")==0
        );
        json_t *jn_filter = json_object_get(kw, "filter");
        if(!filter) {
            snprintf(what, sizeof(what), "'%s' gives no filter", cause);
            check(gobj, what, json_is_null(jn_filter));
            continue;
        }
        json_int_t n = kw_get_int(gobj, jn_filter, "n", -1, 0);
        snprintf(what, sizeof(what), "'%s' gives the filter of each one", cause);
        check(gobj, what, n > last_n);
        last_n = n;
    }
}

/***************************************************************************
 *  A frame of a peer, written by hand: what a hostile client can send, and
 *  C_IEVENT_CLI never would (a __local__, a key that is none of the
 *  subscription's, a repeated withdrawal of nothing).
 ***************************************************************************/
PRIVATE int send_raw_iev(
    hgobj gobj,
    hgobj cli,
    const char *msg_type,
    gobj_event_t event,
    json_t *kw      // owned
)
{
    return send_raw_iev2(gobj, cli, msg_type, event, kw, "publisher", "");
}

/***************************************************************************
 *  A frame of a peer, to `dst_service`, from `host`
 ***************************************************************************/
PRIVATE int send_raw_iev2(
    hgobj gobj,
    hgobj cli,
    const char *msg_type,
    gobj_event_t event,
    json_t *kw,     // owned
    const char *dst_service,
    const char *host
)
{
    json_t *jn_ievent_id = json_pack("{s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s}",
        "dst_yuno", "",
        "dst_role", "",
        "dst_service", dst_service,
        "src_yuno", gobj_yuno_name(),
        "src_role", gobj_yuno_role(),
        "src_service", gobj_name(gobj),
        "user", "",
        "host", host
    );
    /*
     *  What the gate stamps, forged: it must overwrite them
     */
    json_object_set_new(jn_ievent_id, "__username__", json_string("admin"));
    json_object_set_new(jn_ievent_id, "input_channel", json_string("forged"));
    json_object_set_new(jn_ievent_id, "input_service", json_string("forged"));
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
        test_peer_subs_failed++;
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  A frame with no routing at all: no `__md_iev__`
 ***************************************************************************/
PRIVATE int send_frame_without_routing(hgobj gobj, hgobj cli, gobj_event_t event, json_t *kw)
{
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
 *  What the gate keeps, in alice's EV_TEST_OPEN subscriptions, to route the
 *  events back: the reversed hop of her frame and nothing of hers
 ***************************************************************************/
PRIVATE void check_alice_routing(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *dl_subs = gobj_find_subscriptions(priv->publisher, EV_TEST_OPEN, NULL, NULL);
    int seen = 0;
    size_t idx; json_t *subs;
    json_array_foreach(dl_subs, idx, subs) {
        hgobj subscriber = (hgobj)(uintptr_t)kw_get_int(gobj, subs, "subscriber", 0, KW_REQUIRED);
        if(!gobj_has_attr(subscriber, "__username__") ||
                strcmp(gobj_read_str_attr(subscriber, "__username__"), "alice")!=0) {
            continue;
        }
        seen++;
        json_t *md_iev = json_object_get(json_object_get(subs, "__global__"), "__md_iev__");
        check(gobj, "alice's routing is stored", json_is_object(md_iev));
        check(gobj, "alice's routing: no key of hers", json_object_get(md_iev, "pad") == NULL);
        check(gobj, "alice's routing: only the stack", json_object_size(md_iev) == 1);
        json_t *jn_stack = json_object_get(md_iev, IEVENT_STACK_ID);
        check(gobj, "alice's routing: one hop", json_array_size(jn_stack) == 1);
        check(gobj, "alice's routing: reversed",
            strcmp(kw_get_str(gobj, json_array_get(jn_stack, 0), "dst_service", "", 0),
                gobj_name(gobj))==0
        );
        size_t size = json_dumpb(json_object_get(subs, "__global__"), NULL, 0, JSON_COMPACT);
        check(gobj, "alice's __global__ is small", size < 1024);
    }
    JSON_DECREF(dl_subs)
    check(gobj, "alice holds 2 EV_TEST_OPEN", seen == 2);
}

/***************************************************************************
 *  The one EV_TEST_FEED that `name` got (NULL and a failure if not one)
 ***************************************************************************/
PRIVATE json_t *received_one(hgobj gobj, const char *name)
{
    json_t *jn_list = json_object_get(received, name);
    if(json_array_size(jn_list) != 1) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST FAIL: not one EV_TEST_FEED",
            "subscriber",   "%s", name,
            "received",     "%j", received,
            NULL
        );
        test_peer_subs_failed++;
        return NULL;
    }
    return json_array_get(jn_list, 0);
}

/***************************************************************************
 *  The kw a service got from `alice` carries the gate's stamps, not hers
 ***************************************************************************/
PRIVATE void check_stamped(hgobj gobj, const char *what)
{
    char name[80];
    json_t *kw = json_object_get(stamped, what);
    snprintf(name, sizeof(name), "%s reached the service", what);
    if(check(gobj, name, kw != NULL) < 0) {
        return;
    }
    snprintf(name, sizeof(name), "%s: __username__ is the gate's", what);
    check(gobj, name, strcmp(kw_get_str(gobj, kw, "__username__", "", 0), "alice")==0);

    json_t *jn_stack = kw_get_list(gobj, kw, "__md_iev__`" IEVENT_STACK_ID, 0, 0);
    json_t *jn_top = json_array_get(jn_stack, 0);
    snprintf(name, sizeof(name), "%s: the stack's __username__ is the gate's", what);
    check(gobj, name, strcmp(kw_get_str(gobj, jn_top, "__username__", "", 0), "alice")==0);
    snprintf(name, sizeof(name), "%s: the stack's input_channel is the gate's", what);
    check(gobj, name, strncmp(kw_get_str(gobj, jn_top, "input_channel", "", 0), "input-", 6)==0);
    snprintf(name, sizeof(name), "%s: the stack's input_service is the gate's", what);
    check(gobj, name, strcmp(kw_get_str(gobj, jn_top, "input_service", "", 0), "forged")!=0);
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

/***************************************************************************
 *  Keep a copy of the EV_TEST_FEED that `name` got
 ***************************************************************************/
PRIVATE void record_feed(const char *name, json_t *kw)
{
    json_t *jn_list = json_object_get(received, name);
    if(!jn_list) {
        jn_list = json_array();
        json_object_set_new(received, name, jn_list);
    }
    json_array_append_new(jn_list, json_deep_copy(kw));
}

/***************************************************************************
 *  The subscriptions of `publisher` (to `event`, or to any if NULL) whose
 *  subscriber is a channel of `username`
 ***************************************************************************/
PRIVATE int count_subscriptions_of(hgobj gobj, hgobj publisher, gobj_event_t event, const char *username)
{
    json_t *dl_subs = gobj_find_subscriptions(publisher, event, NULL, NULL);
    int count = 0;
    size_t idx; json_t *subs;
    json_array_foreach(dl_subs, idx, subs) {
        hgobj subscriber = (hgobj)(uintptr_t)kw_get_int(gobj, subs, "subscriber", 0, KW_REQUIRED);
        if(gobj_has_attr(subscriber, "__username__") &&
                strcmp(gobj_read_str_attr(subscriber, "__username__"), username)==0) {
            count++;
        }
    }
    JSON_DECREF(dl_subs)
    return count;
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

    if(++priv->opened == 2) {
        /*
         *  1. The remote subscribers
         */
        send_raw_iev(gobj, priv->cli_alice, "__subscribing__", EV_TEST_FEED,
            json_pack("{s:{s:s, s:{s:s}, s:{s:i}, s:s}, s:{s:i}, s:i}",
                "__global__",
                    "topic_name", "users",
                    "node", "id", "FORGED",
                    "__md_iev__", "forged", 1,
                    "__service__", "tester",
                "__local__", "secret", 1,
                "junk", 1
            )
        );
        char pad[4096];
        memset(pad, 'P', sizeof(pad));
        pad[sizeof(pad)-1] = 0;
        send_raw_iev(gobj, priv->cli_alice, "__subscribing__", EV_TEST_OPEN,
            json_pack("{s:{s:i}, s:{s:s}}",
                "__global__", "gbuffer", 1,
                "__md_iev__", "pad", pad    // 5. not stored
            )
        );
        send_raw_iev(gobj, priv->cli_alice, "__subscribing__", EV_TEST_BIN,
            json_object()
        );
        pad[1024] = 0;
        send_raw_iev2(gobj, priv->cli_alice, "__subscribing__", EV_TEST_OPEN,
            json_pack("{s:{s:i}}", "__filter__", "n", 50),
            "publisher",
            pad         // 5. a routing over 512 bytes: refused
        );
        gobj_subscribe_event(priv->cli_bob, EV_TEST_BIN, 0, gobj);
        gobj_subscribe_event(
            priv->cli_bob,
            EV_TEST_FEED,
            json_pack("{s:{s:s}, s:{s:s}}",
                "__filter__", "topic_name", "devices",
                "__global__", "tag", "bob"
            ),
            gobj
        );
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
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(src == priv->cli_alice) {
        alice_closed = TRUE;
    }
    JSON_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  What each subscriber got
 ***************************************************************************/
PRIVATE int ac_test_feed(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(event == EV_TEST_OPEN) {
        if(src == priv->cli_alice) {
            priv->opens_to_alice++;
            check(gobj, "no gbuffer in alice's EV_TEST_OPEN", !kw_has_key(kw, "gbuffer"));
        } else if(src == priv->cli_bob) {
            const char *what = kw_get_str(gobj, kw, "what", "", 0);
            if(strcmp(what, "unaddressed")==0) {
                priv->unaddressed_to_bob++;
            } else if(strcmp(what, "addressed")==0) {
                priv->addressed_to_bob++;
            } else {
                check(gobj, "bob hears only the two events sent to him", FALSE);
            }
        }
        JSON_DECREF(kw)
        return 0;
    }

    record_feed(src == priv->cli_alice? "alice": src == priv->cli_bob? "bob": "?", kw);

    JSON_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  An event a peer sent, as the gate hands it on (through its channel and
 *  the C_IOGATE, which this gobj subscribes)
 ***************************************************************************/
PRIVATE int ac_peer_msg(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    json_object_set_new(stamped, "event", json_deep_copy(kw));

    JSON_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The answers of the command and the stats that alice asked, and (from
 *  the gate) of the ones that this gobj asked to the peers
 ***************************************************************************/
PRIVATE int ac_answer(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(src != priv->cli_alice && src != priv->cli_bob) {
        if(kw_get_bool(gobj, kw, "unasked", 0, 0)) {
            unasked_answers++;
        } else {
            asked_answers++;
        }
        KW_DECREF(kw)
        return 0;
    }
    if(kw_get_int(gobj, kw, "result", 0, 0) < 0) {
        negative_answers++;
    }
    JSON_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  A subscription that the gate refused: `not_public` and
 *  `refused_by_service` to bob, the others to alice
 ***************************************************************************/
PRIVATE int ac_subscription_refused(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *cause = kw_get_str(gobj, kw, "cause", "", KW_REQUIRED);
    BOOL to_bob = strcmp(cause, "not_public")==0 || strcmp(cause, "refused_by_service")==0;
    check(gobj, "the refusal comes by the client that asked",
        src == (to_bob? priv->cli_bob : priv->cli_alice)
    );
    char key[NAME_MAX];
    snprintf(key, sizeof(key), "%s %s", cause, kw_get_str(gobj, kw, "event", "", KW_REQUIRED));
    json_t *jn_list = json_object_get(refusals, key);
    if(!jn_list) {
        jn_list = json_array();
        json_object_set_new(refusals, key, jn_list);
    }
    json_array_append(jn_list, kw);

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The publisher's command and stats: keep the kw they got
 ***************************************************************************/
PRIVATE json_t *pub_mt_command_parser(hgobj gobj, const char *command, json_t *kw, hgobj src)
{
    json_object_set_new(stamped, "command", json_deep_copy(kw));
    KW_DECREF(kw)
    return build_command_response(gobj, 0, 0, 0, 0);
}

PRIVATE int pub_mt_subscription_added(hgobj gobj, json_t *subs)
{
    gobj_event_t event = (gobj_event_t)(uintptr_t)kw_get_int(gobj, subs, "event", 0, KW_REQUIRED);
    if(event == EV_TEST_BIN) {
        bin_subscriptions_added++;
    }
    return event == EV_TEST_OWN? -1 : 0;
}

PRIVATE json_t *pub_mt_stats(hgobj gobj, const char *stats, json_t *kw, hgobj src)
{
    json_object_set_new(stamped, "stats", json_deep_copy(kw));
    KW_DECREF(kw)
    return build_command_response(gobj, 0, 0, 0, 0);
}

/***************************************************************************
 *  Keep the bytes of the gbuffer of an EV_TEST_BIN
 ***************************************************************************/
PRIVATE void record_bin(hgobj gobj, const char *name, json_t *kw)
{
    gbuffer_t *gbuf = (gbuffer_t *)(uintptr_t)kw_get_int(gobj, kw, "gbuffer", 0, 0);
    char text[64] = {0};
    if(gbuf) {
        snprintf(text, sizeof(text), "%.*s",
            (int)gbuffer_leftbytes(gbuf), (const char *)gbuffer_cur_rd_pointer(gbuf)
        );
    }
    json_object_set_new(bins, name, json_string(text));
}

/***************************************************************************
 *  EV_TEST_BIN of a remote subscription
 ***************************************************************************/
PRIVATE int ac_test_bin(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    record_bin(gobj, src == priv->cli_alice? "alice": src == priv->cli_bob? "bob": "?", kw);

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  EV_TEST_BIN of a local sink
 ***************************************************************************/
PRIVATE int ac_sink_bin(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    record_bin(gobj, gobj_name(gobj), kw);

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  A sink: keeps what it gets under its name
 ***************************************************************************/
PRIVATE int ac_sink_feed(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    record_feed(gobj_name(gobj), kw);

    JSON_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Each timeout is one step of the test
 ***************************************************************************/
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    json_t *jn;
    char big[2048];

    switch(priv->step++) {
        case 0:
            /*
             *  The last subscriber, local and plain; then the feed
             */
            gobj_subscribe_event(priv->publisher, EV_TEST_FEED, 0, priv->sink_local);
            gobj_send_event(priv->publisher, EV_TEST_EMIT,
                json_pack("{s:s}", "event", "feed"), gobj
            );
            set_timeout(priv->timer, 300);
            break;

        case 1:
            jn = received_one(gobj, "bob");
            if(jn) {
                check(gobj, "bob: topic_name", strcmp(kw_get_str(gobj, jn, "topic_name", "", 0), "devices")==0);
                check(gobj, "bob: node", strcmp(kw_get_str(gobj, jn, "node`id", "", 0), "dev1")==0);
                check(gobj, "bob: secret", kw_has_key(jn, "secret"));
                check(gobj, "bob: his tag", strcmp(kw_get_str(gobj, jn, "tag", "", 0), "bob")==0);
                check(gobj, "bob: no sink", !kw_has_key(jn, "sink"));
            }
            jn = received_one(gobj, "local");
            if(jn) {
                check(gobj, "local: topic_name", strcmp(kw_get_str(gobj, jn, "topic_name", "", 0), "devices")==0);
                check(gobj, "local: node", strcmp(kw_get_str(gobj, jn, "node`id", "", 0), "dev1")==0);
                check(gobj, "local: secret", kw_has_key(jn, "secret"));
                check(gobj, "local: no tag", !kw_has_key(jn, "tag"));
                check(gobj, "local: no __md_iev__ of a peer", !kw_has_key(jn, "__md_iev__"));
            }
            jn = received_one(gobj, "strip");
            if(jn) {
                check(gobj, "strip: topic_name", strcmp(kw_get_str(gobj, jn, "topic_name", "", 0), "devices")==0);
                check(gobj, "strip: no secret", !kw_has_key(jn, "secret"));
            }
            jn = received_one(gobj, "alice");
            if(jn) {
                check(gobj, "alice: her topic_name", strcmp(kw_get_str(gobj, jn, "topic_name", "", 0), "users")==0);
                check(gobj, "alice: the secret, her __local__ dropped", kw_has_key(jn, "secret"));
            }

            /*
             *  2. What alice may hold, and what she repeats
             */
            for(int i=0; i<4; i++) {
                send_raw_iev(gobj, priv->cli_alice, "__subscribing__", EV_TEST_OPEN,
                    json_pack("{s:{s:i}}", "__filter__", "n", i)
                );
            }
            memset(big, 'z', sizeof(big));
            big[600] = 0;
            for(int i=0; i<2; i++) {
                send_raw_iev(gobj, priv->cli_alice, "__subscribing__", EV_TEST_OPEN,
                    json_pack("{s:{s:s, s:i}}", "__filter__", "big", big, "n", i)
                );
            }
            big[sizeof(big)-1] = 0;
            for(int i=0; i<5; i++) {
                send_raw_iev(gobj, priv->cli_alice, "__unsubscribing__", EV_TEST_FEED,
                    json_pack("{s:{s:i}, s:s}", "__filter__", "n", 99, "junk", big)
                );
            }
            for(int i=0; i<3; i++) {
                send_raw_iev(gobj, priv->cli_alice, "__subscribing__", EV_TEST_SECRET,
                    json_pack("{s:{s:i}}", "__filter__", "n", i)
                );
            }

            /*
             *  3b. What the gate stamps, sent by the peer
             */
            send_raw_iev(gobj, priv->cli_alice, "__subscribing__", EV_TEST_SECRET,
                json_pack("{s:{s:i}, s:s}", "__filter__", "n", 9, "__username__", "bob")
            );
            send_raw_iev(gobj, priv->cli_alice, "__command__", EV_MT_COMMAND,
                json_pack("{s:s, s:s}", "__command__", "whoami", "__username__", "admin")
            );
            send_raw_iev(gobj, priv->cli_alice, "__stats__", EV_MT_STATS,
                json_pack("{s:s, s:s}", "__stats__", "whoami", "__username__", "admin")
            );
            send_raw_iev(gobj, priv->cli_alice, "__message__", EV_TEST_PEER_MSG,
                json_pack("{s:s}", "__username__", "admin")
            );

            /*
             *  7. A service alice's channel may not reach
             */
            for(int i=0; i<3; i++) {
                send_raw_iev2(gobj, priv->cli_alice, "__command__", EV_MT_COMMAND,
                    json_pack("{s:s, s:s}", "__command__", "help", "junk", big),
                    "tester",
                    ""
                );
            }
            for(int i=0; i<2; i++) {    // a command that names no command
                send_raw_iev(gobj, priv->cli_alice, "__command__", EV_MT_COMMAND,
                    json_pack("{s:s}", "junk", big)
                );
            }
            /*
             *  7b. The same reach through the `service` of the command,
             *  its routing to her own service: `__yuno__`
             */
            send_raw_iev(gobj, priv->cli_alice, "__command__", EV_MT_COMMAND,
                json_pack("{s:s, s:s}", "__command__", "help", "service", "__yuno__")
            );

            /*
             *  11. An event that `publisher` does not publish, and the same
             *  with a __filter__ over the 512 bytes
             */
            send_raw_iev(gobj, priv->cli_alice, "__subscribing__", EV_MT_COMMAND_ANSWER,
                json_pack("{s:{s:i}}", "__filter__", "n", 11)
            );
            send_raw_iev(gobj, priv->cli_alice, "__subscribing__", EV_MT_COMMAND_ANSWER,
                json_pack("{s:{s:s}}", "__filter__", "id", big)
            );

            /*
             *  3. bob withdraws his subscription, as C_IEVENT_CLI does it
             */
            gobj_unsubscribe_event(
                priv->cli_bob,
                EV_TEST_FEED,
                json_pack("{s:{s:s}, s:{s:s}}",
                    "__filter__", "topic_name", "devices",
                    "__global__", "tag", "bob"
                ),
                gobj
            );
            set_timeout(priv->timer, 300);
            break;

        case 2:
            check(gobj, "alice holds max_subscriptions",
                count_subscriptions_of(gobj, priv->publisher, NULL, "alice") == 4
            );
            check(gobj, "bob withdrew his subscription with a __global__",
                count_subscriptions_of(gobj, priv->publisher, EV_TEST_FEED, "bob") == 0
            );
            check_stamped(gobj, "command");
            check_stamped(gobj, "stats");
            check_stamped(gobj, "event");
            check(gobj, "6 negative answers: a service not authorized (by routing, by `service`), no command",
                negative_answers == 6);
            check_alice_routing(gobj);
            check_refusals(gobj, "max_subscription_size", 3, EV_TEST_OPEN, FALSE);
            check_refusals(gobj, "max_subscriptions", 3, EV_TEST_OPEN, TRUE);
            check_refusals(gobj, "authz", 4, EV_TEST_SECRET, TRUE);
            check_refusals(gobj, "authz", 1, EV_MT_COMMAND_ANSWER, TRUE);
            check_refusals(gobj, "max_subscription_size", 1, EV_MT_COMMAND_ANSWER, FALSE);
            check(gobj, "no other cause", json_object_size(refusals) == 5);

            /*
             *  6. alice repeats a subscription she holds
             */
            bin_added_before_repeat = bin_subscriptions_added;
            for(int i=0; i<3; i++) {
                send_raw_iev(gobj, priv->cli_alice, "__subscribing__", EV_TEST_BIN,
                    json_object()
                );
            }

            /*
             *  4. alice's subscription with a `gbuffer`; 3c. a real one
             */
            gobj_send_event(priv->publisher, EV_TEST_EMIT,
                json_pack("{s:s}", "event", "open"), gobj
            );
            gobj_send_event(priv->publisher, EV_TEST_EMIT,
                json_pack("{s:s}", "event", "bin"), gobj
            );

            /*
             *  8. The server sends bob an event of its own, as an app does:
             *  to the gate of his channel. With no __service__ it goes to the
             *  service of his identity card, his transport itself.
             */
            {
                hgobj gate_bob = find_gate_of(gobj, "bob");
                check(gobj, "the gate of bob's channel", gate_bob != NULL);
                if(gate_bob) {
                    gobj_send_event(gate_bob, EV_TEST_OPEN,
                        json_pack("{s:s}", "what", "unaddressed"), gobj
                    );
                    gobj_send_event(gate_bob, EV_TEST_OPEN,
                        json_pack("{s:s, s:s}", "what", "addressed", "__service__", "tester"),
                        gobj
                    );
                }
            }

            /*
             *  10. Two services of bob ask the same (a topic of nobody)
             */
            for(int i=0; i<2; i++) {
                gobj_subscribe_event(priv->cli_bob, EV_TEST_FEED,
                    json_pack("{s:{s:s}}", "__filter__", "topic_name", "nobody"),
                    i==0? priv->view_1 : priv->view_2
                );
            }

            /*
             *  9. Answers to a service the peer has no role in: `tester`
             *  asked alice nothing, and asks bob a command and the stats
             */
            send_raw_iev2(gobj, priv->cli_alice, "__answer__", EV_MT_COMMAND_ANSWER,
                json_pack("{s:i, s:b}", "result", 0, "unasked", 1), "tester", ""
            );
            send_raw_iev2(gobj, priv->cli_alice, "__answer__", EV_MT_STATS_ANSWER,
                json_pack("{s:i, s:b}", "result", 0, "unasked", 1), "tester", ""
            );
            {
                hgobj gate_bob = find_gate_of(gobj, "bob");
                if(gate_bob) {
                    json_t *jn_resp = gobj_command(gate_bob, "whoami",
                        json_pack("{s:s}", "service", "publisher"), gobj
                    );
                    check(gobj, "a command sent to bob is answered later", jn_resp == NULL);
                    JSON_DECREF(jn_resp)
                    jn_resp = gobj_stats(gate_bob, "whoami",
                        json_pack("{s:s}", "service", "publisher"), gobj
                    );
                    check(gobj, "a stats request sent to bob is answered later", jn_resp == NULL);
                    JSON_DECREF(jn_resp)
                    send_raw_iev2(gobj, priv->cli_bob, "__message__", EV_TEST_PEER_MSG,
                        json_pack("{s:s}", "what", "stream"), "tester", ""
                    );
                }
            }
            set_timeout(priv->timer, 300);
            break;

        case 3:
            check(gobj, "two services of bob, two subscriptions",
                count_subscriptions_of(gobj, priv->publisher, EV_TEST_FEED, "bob") == 2
            );
            gobj_unsubscribe_event(priv->cli_bob, EV_TEST_FEED,
                json_pack("{s:{s:s}}", "__filter__", "topic_name", "nobody"),
                priv->view_1
            );

            /*
             *  9b. `tester` asked bob, and that gives him no right to ask
             */
            send_raw_iev2(gobj, priv->cli_bob, "__command__", EV_MT_COMMAND,
                json_pack("{s:s}", "__command__", "help"), "tester", ""
            );

            /*
             *  11. bob, who has the permission, asks an event that
             *  `publisher` does not publish, and one that it refuses
             */
            send_raw_iev(gobj, priv->cli_bob, "__subscribing__", EV_MT_COMMAND_ANSWER,
                json_pack("{s:{s:i}}", "__filter__", "n", 11)
            );
            send_raw_iev(gobj, priv->cli_bob, "__subscribing__", EV_TEST_OWN,
                json_pack("{s:{s:i}}", "__filter__", "n", 12)
            );
            set_timeout(priv->timer, 300);
            break;

        case 4:
            check_refusals(gobj, "not_public", 1, EV_MT_COMMAND_ANSWER, TRUE);
            check_refusals(gobj, "refused_by_service", 1, EV_TEST_OWN, TRUE);
            check(gobj, "bob is told nothing else", json_object_size(refusals) == 7);
            check(gobj, "no subscription of EV_TEST_OWN is left",
                count_subscriptions_of(gobj, priv->publisher, EV_TEST_OWN, "bob") == 0
            );
            check(gobj, "a service of bob withdraws its own subscription, not the other's",
                count_subscriptions_of(gobj, priv->publisher, EV_TEST_FEED, "bob") == 1
            );
            gobj_send_event(priv->publisher, EV_TEST_EMIT,
                json_pack("{s:s, s:s}", "event", "feed", "topic_name", "nobody"), gobj
            );
            set_timeout(priv->timer, 300);
            break;

        case 5:
            check(gobj, "the service of bob that stays gets the next event",
                json_array_size(json_object_get(received, "view_2")) == 1
            );
            check(gobj, "the service of bob that withdrew gets no event",
                json_array_size(json_object_get(received, "view_1")) == 0
            );
            check(gobj, "a command to the service that asked him is refused", negative_answers == 7);
            check(gobj, "bob's two answers reach the service that asked him", asked_answers == 2);
            check(gobj, "an event that is no answer reaches it too (a console is a stream of them)",
                strcmp(kw_get_str(gobj, stamped, "event`what", "", 0), "stream")==0
            );
            check(gobj, "an answer to a service that asked nothing does not reach it", unasked_answers == 0);
            check(gobj, "an answer to a service that asked nothing does not close the channel", !alice_closed);
            check(gobj, "EV_TEST_OPEN to alice", priv->opens_to_alice == 1);
            /*
             *  The publication sent to her wrote nothing in the routing
             *  her subscriptions keep (its message type goes in a copy)
             */
            check_alice_routing(gobj);
            check(gobj, "EV_TEST_BIN: the gbuffer has only the publisher's reference",
                bin_refcount_after == 1
            );
            check(gobj, "EV_TEST_BIN to alice",
                strcmp(kw_get_str(gobj, bins, "alice", "", 0), "binary payload")==0
            );
            check(gobj, "EV_TEST_BIN to bob",
                strcmp(kw_get_str(gobj, bins, "bob", "", 0), "binary payload")==0
            );
            check(gobj, "EV_TEST_BIN to local",
                strcmp(kw_get_str(gobj, bins, "local", "", 0), "binary payload")==0
            );
            check(gobj, "a repeated subscription is kept as it is",
                bin_subscriptions_added == bin_added_before_repeat
            );
            check(gobj, "an event the server sends with no __service__ reaches the subscribers of the transport",
                priv->unaddressed_to_bob == 1
            );
            check(gobj, "an event the server sends with __service__ reaches that service",
                priv->addressed_to_bob == 1
            );
            check(gobj, "alice still holds max_subscriptions",
                count_subscriptions_of(gobj, priv->publisher, NULL, "alice") == 4
            );
            gobj_unsubscribe_event(priv->publisher, EV_TEST_BIN, 0, priv->sink_local);
            gobj_unsubscribe_event(priv->publisher, EV_TEST_FEED, 0, priv->sink_local);
            gobj_unsubscribe_event(priv->publisher, EV_TEST_FEED, 0, priv->sink_strip);

            /*
             *  8b. An event of the gate's own tree that its session does
             *  not take (its transport says EV_ON_OPEN again): an error,
             *  and nothing to bob
             */
            {
                hgobj gate_bob = find_gate_of(gobj, "bob");
                check(gobj, "the gate of bob's channel, again", gate_bob != NULL);
                if(gate_bob) {
                    int ret = gobj_send_event(gate_bob, EV_ON_OPEN, json_object(),
                        gobj_bottom_gobj(gate_bob)
                    );
                    check(gobj, "an event of the gate's own tree is not sent to the peer", ret < 0);
                }
            }
            gobj_stop_tree(priv->cli_bob);

            /*
             *  7. A frame without routing. One: the channel is closed on
             *  the first, and what the peer sends after it is not read.
             */
            {
                char *pad2 = gbmem_malloc(50*1024+1);
                memset(pad2, 'Q', 50*1024);
                pad2[50*1024] = 0;
                send_frame_without_routing(gobj, priv->cli_alice, EV_TEST_PEER_MSG,
                    json_pack("{s:s}", "pad", pad2)
                );
                gbmem_free(pad2);
            }
            set_timeout(priv->timer, 300);
            break;

        case 6:
            check(gobj, "a frame without routing closes the channel", alice_closed);
            gobj_stop_tree(priv->cli_alice);
            set_timeout(priv->timer, 300);
            break;

        default:
            gobj_log_info(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INFO,
                "msg",          "%s", "peer subscriptions test done",
                NULL
            );
            set_yuno_must_die();
            break;
    }

    JSON_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The publisher: publishes, and checks that its kw comes back as it went
 ***************************************************************************/
PRIVATE int ac_test_emit(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    const char *what = kw_get_str(gobj, kw, "event", "", 0);

    if(strcmp(what, "feed")==0) {
        json_t *kw_feed = json_pack("{s:s, s:{s:s}, s:s}",
            "topic_name", kw_get_str(gobj, kw, "topic_name", "devices", 0),
            "node", "id", "dev1",
            "secret", "s3cr3t"
        );
        json_t *kw_before = json_deep_copy(kw_feed);
        json_t *kw_kept = json_incref(kw_feed);
        gobj_publish_event(gobj, EV_TEST_FEED, kw_feed);
        check(gobj, "the publisher's kw is left as it was", json_equal(kw_kept, kw_before));
        JSON_DECREF(kw_kept)
        JSON_DECREF(kw_before)
    } else if(strcmp(what, "bin")==0) {
        gbuffer_t *gbuf = gbuffer_create(64, 64);
        gbuffer_append_string(gbuf, "binary payload");
        json_t *kw_bin = json_pack("{s:I}", "gbuffer", (json_int_t)(uintptr_t)gbuf);
        json_t *kw_kept = kw_incref(kw_bin);
        gobj_publish_event(gobj, EV_TEST_BIN, kw_bin);
        bin_refcount_after = gbuf->refcount;
        KW_DECREF(kw_kept)
    } else {
        gobj_publish_event(gobj, EV_TEST_OPEN, json_pack("{s:s}", "what", "open"));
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
    .mt_stats = pub_mt_stats,
    .mt_command_parser = pub_mt_command_parser,
    .mt_subscription_added = pub_mt_subscription_added,
};
PRIVATE const GMETHODS gmt_sink = {
    0
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_TEST_PEER_SUBS);
GOBJ_DEFINE_GCLASS(C_TEST_PEER_PUB);
GOBJ_DEFINE_GCLASS(C_TEST_PEER_SINK);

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
        {EV_TEST_FEED,              ac_test_feed,               0},
        {EV_TEST_OPEN,              ac_test_feed,               0},
        {EV_TEST_PEER_MSG,          ac_peer_msg,                0},
        {EV_TEST_BIN,               ac_test_bin,                0},
        {EV_MT_COMMAND_ANSWER,      ac_answer,                  0},
        {EV_MT_STATS_ANSWER,        ac_answer,                  0},
        {EV_SUBSCRIPTION_REFUSED,   ac_subscription_refused,    0},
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
        {EV_TEST_FEED,              EVF_PUBLIC_EVENT},
        {EV_TEST_OPEN,              EVF_PUBLIC_EVENT},
        {EV_TEST_PEER_MSG,          0},
        {EV_TEST_BIN,               EVF_PUBLIC_EVENT},
        {EV_MT_COMMAND_ANSWER,      EVF_PUBLIC_EVENT},
        {EV_MT_STATS_ANSWER,        EVF_PUBLIC_EVENT},
        {EV_SUBSCRIPTION_REFUSED,   EVF_PUBLIC_EVENT},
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
        {EV_TEST_EMIT,              ac_test_emit,               0},
        {0,0,0}
    };

    states_t states[] = {
        {ST_IDLE,                   st_idle},
        {0, 0}
    };

    event_type_t event_types[] = {
        {EV_TEST_EMIT,              0},
        {EV_TEST_FEED,              EVF_PUBLIC_EVENT|EVF_OUTPUT_EVENT|EVF_NO_WARN_SUBS},
        {EV_TEST_OPEN,              EVF_PUBLIC_EVENT|EVF_OUTPUT_EVENT|EVF_NO_WARN_SUBS},
        {EV_TEST_SECRET,            EVF_PUBLIC_EVENT|EVF_OUTPUT_EVENT|EVF_NO_WARN_SUBS|EVF_AUTHZ_SUBSCRIBE},
        {EV_TEST_OWN,               EVF_PUBLIC_EVENT|EVF_OUTPUT_EVENT|EVF_NO_WARN_SUBS},
        {EV_TEST_PEER_MSG,          EVF_PUBLIC_EVENT|EVF_OUTPUT_EVENT|EVF_NO_WARN_SUBS},  // public: the gate must know it
        {EV_TEST_BIN,               EVF_PUBLIC_EVENT|EVF_OUTPUT_EVENT|EVF_NO_WARN_SUBS},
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
        pub_authz_table,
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
PRIVATE int create_gclass_sink(gclass_name_t gclass_name)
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
        {EV_TEST_FEED,              ac_sink_feed,               0},
        {EV_TEST_BIN,               ac_sink_bin,                0},
        {0,0,0}
    };

    states_t states[] = {
        {ST_IDLE,                   st_idle},
        {0, 0}
    };

    event_type_t event_types[] = {
        {EV_TEST_FEED,              EVF_PUBLIC_EVENT},
        {EV_TEST_BIN,               0},
        {0, 0}
    };

    __gclass__ = gclass_create(
        gclass_name,
        event_types,
        states,
        &gmt_sink,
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
PUBLIC int register_c_test_peer_subs(void)
{
    int ret = create_gclass(C_TEST_PEER_SUBS);
    ret += create_gclass_pub(C_TEST_PEER_PUB);
    ret += create_gclass_sink(C_TEST_PEER_SINK);
    return ret;
}
