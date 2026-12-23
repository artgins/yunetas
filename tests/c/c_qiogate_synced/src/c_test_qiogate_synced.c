/****************************************************************************
 *          C_TEST_QIOGATE_SYNCED.C
 *
 *          GClass to test that a C_QIOGATE says when a message is in the disk
 *
 *          The sender of a message that puts an `ack` of its own in the
 *          `__temp__` of its EV_SEND_MESSAGE gets it back in EV_QUEUE_SYNCED
 *          when the message is in the disk of the queue. The gates of the
 *          yuno, none with its bottom side open:
 *
 *              output-q    a C_QIOGATE;
 *              digits      a C_MQIOGATE `lastdigits` with two queues;
 *              all         a C_MQIOGATE `broadcast` with two queues;
 *              some        the same, and its second queue refuses every
 *                          message (min_free_disk_percentage 101).
 *
 *              1. Nothing is said inside the send. `acks_waiting` counts the
 *                 senders that wait, and not the messages with no `ack`.
 *              2. Each `ack` comes back once, as it was given (a dict, a
 *                 string, a number), in the order of its queue. The one of a
 *                 broadcast comes when its two queues have the message, and
 *                 never if one of them refused it (the send answered -1).
 *              3. The disk fails (an EV_TRANGER_SYNCED of -1 sent to the
 *                 gate): result -1. For a broadcast, when one of its queues
 *                 fails, and after the other one has answered.
 *              4. A gate that stops with senders waiting says nothing.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <stdint.h>
#include <yunetas.h>
#include "c_test_qiogate_synced.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/

/***************************************************************************
 *              Structures
 ***************************************************************************/

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE void check(hgobj gobj, const char *what, BOOL ok);
PRIVATE int send_message(hgobj gobj, const char *gate, const char *id, json_t *jn_ack);
PRIVATE void the_disk_fails(hgobj gobj, hgobj queue);
PRIVATE void expect(hgobj gobj, const char *step, json_t *jn_expected);

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
int test_qiogate_synced_failed = 0;

PRIVATE const char *gates[] = {"output-q", "digits", "all", "some", 0};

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
    int phase;
    json_t *synced;     // {"<gate>": [[result, ack, ...], ...]}: the EV_QUEUE_SYNCED, in order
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
    priv->synced = json_object();
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    JSON_DECREF(priv->synced)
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
 ***************************************************************************/
PRIVATE int mt_play(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_set_bottom_gobj(gobj_find_service("output-q", TRUE), gobj);
    for(int i = 1; gates[i]; i++) {
        hgobj gate = gobj_find_service(gates[i], TRUE);
        gobj_set_bottom_gobj(gobj_child_by_index(gate, 1), gobj);
        gobj_set_bottom_gobj(gobj_child_by_index(gate, 2), gobj);
    }
    for(int i = 0; gates[i]; i++) {
        hgobj gate = gobj_find_service(gates[i], TRUE);
        gobj_subscribe_event(gate, EV_QUEUE_SYNCED, 0, gobj);
        gobj_start_tree(gate);
    }
    set_timeout(priv->timer, 100);

    return 0;
}

/***************************************************************************
 *      Framework Method pause
 ***************************************************************************/
PRIVATE int mt_pause(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    clear_timeout(priv->timer);
    for(int i = 0; gates[i]; i++) {
        hgobj gate = gobj_find_service(gates[i], TRUE);
        if(gobj_is_running(gate)) {
            gobj_stop_tree(gate);
        }
        gobj_unsubscribe_event(gate, EV_QUEUE_SYNCED, 0, gobj);
    }

    return 0;
}




                    /***************************
                     *      Local Methods
                     ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void check(hgobj gobj, const char *what, BOOL ok)
{
    if(!ok) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST FAIL",
            "what",         "%s", what,
            NULL
        );
        test_qiogate_synced_failed++;
    }
}

/***************************************************************************
 *  A message to a gate, with an `ack` (NULL: nobody waits)
 ***************************************************************************/
PRIVATE int send_message(hgobj gobj, const char *gate, const char *id, json_t *jn_ack)
{
    json_t *kw = json_pack("{s:s, s:{s:s}}",
        "id", id,
        "__temp__", "channel", "input-1"    // as C_IOGATE leaves it
    );
    if(jn_ack) {
        json_object_set_new(json_object_get(kw, "__temp__"), "ack", jn_ack);
    }
    return gobj_send_event(gobj_find_service(gate, TRUE), EV_SEND_MESSAGE, kw, gobj);
}

/***************************************************************************
 *  What the store of the queue publishes when a sync fails
 ***************************************************************************/
PRIVATE void the_disk_fails(hgobj gobj, hgobj queue)
{
    gobj_send_event(queue, EV_TRANGER_SYNCED,
        json_pack("{s:I, s:i}", "gen", (json_int_t)INT64_MAX, "result", -1), gobj
    );
}

/***************************************************************************
 *  Compare the events got with the expected ones, and forget them
 ***************************************************************************/
PRIVATE void expect(hgobj gobj, const char *step, json_t *jn_expected)  // owned
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!json_equal(priv->synced, jn_expected)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST FAIL",
            "what",         "%s", step,
            "got",          "%j", priv->synced,
            "expected",     "%j", jn_expected,
            NULL
        );
        test_qiogate_synced_failed++;
    }
    JSON_DECREF(jn_expected)
    json_object_clear(priv->synced);
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    hgobj output_q = gobj_find_service("output-q", TRUE);

    switch(++priv->phase) {
        case 1:
            check(gobj, "output-q takes a message", send_message(gobj, "output-q", "1", json_pack("{s:i}", "n", 1)) == 0);
            check(gobj, "output-q takes one with no ack", send_message(gobj, "output-q", "1", NULL) == 0);
            check(gobj, "output-q takes another one", send_message(gobj, "output-q", "1", json_string("three")) == 0);
            check(gobj, "two senders wait", gobj_read_integer_attr(output_q, "acks_waiting") == 2);

            check(gobj, "digits takes a message", send_message(gobj, "digits", "1", json_integer(1)) == 0);
            check(gobj, "digits takes another one", send_message(gobj, "digits", "2", json_integer(2)) == 0);

            check(gobj, "all takes a message", send_message(gobj, "all", "1", json_pack("{s:i}", "b", 1)) == 0);
            check(gobj, "all takes one with no ack", send_message(gobj, "all", "1", NULL) == 0);
            check(gobj, "some refuses a message", send_message(gobj, "some", "1", json_integer(9)) == -1);

            expect(gobj, "1. nothing is said inside the send", json_object());
            set_timeout(priv->timer, 300);
            break;

        case 2:
            expect(gobj, "2. in the disk", json_pack("{s:[[i,{s:i}],[i,s]], s:[[i,i],[i,i]], s:[[i,{s:i}]]}",
                "output-q",
                    0, "n", 1,      // the first one asked a sync, and the third came with it on
                    0, "three",
                "digits",
                    0, 1,
                    0, 2,
                "all",
                    0, "b", 1
            ));
            check(gobj, "nobody waits", gobj_read_integer_attr(output_q, "acks_waiting") == 0);

            send_message(gobj, "output-q", "1", json_integer(4));
            the_disk_fails(gobj, output_q);
            send_message(gobj, "all", "1", json_integer(5));
            the_disk_fails(gobj, gobj_child_by_index(gobj_find_service("all", TRUE), 1));
            expect(gobj, "3. the disk fails", json_pack("{s:[[i,i]]}",
                "output-q",
                    -1, 4
            ));
            set_timeout(priv->timer, 300);
            break;

        case 3:
            expect(gobj, "3. the disk of one queue of a broadcast failed", json_pack("{s:[[i,i]]}",
                "all",
                    -1, 5
            ));

            send_message(gobj, "output-q", "1", json_integer(6));
            send_message(gobj, "all", "1", json_integer(7));
            gobj_stop_tree(output_q);
            gobj_stop_tree(gobj_find_service("all", TRUE));
            check(gobj, "nobody waits in a queue stopped", gobj_read_integer_attr(output_q, "acks_waiting") == 0);
            set_timeout(priv->timer, 300);
            break;

        default:
            expect(gobj, "4. a gate that stops says nothing", json_object());
            set_yuno_must_die();
            break;
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_queue_synced(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_event = json_array();
    json_array_append(jn_event, json_object_get(kw, "result"));
    json_array_extend(jn_event, json_object_get(kw, "acks"));

    json_t *jn_events = json_object_get(priv->synced, gobj_name(src));
    if(!jn_events) {
        jn_events = json_array();
        json_object_set_new(priv->synced, gobj_name(src), jn_events);
    }
    json_array_append_new(jn_events, jn_event);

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
GOBJ_DEFINE_GCLASS(C_TEST_QIOGATE_SYNCED);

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
        {EV_QUEUE_SYNCED,           ac_queue_synced,            0},
        {0,0,0}
    };

    states_t states[] = {
        {ST_IDLE,                   st_idle},
        {0, 0}
    };

    event_type_t event_types[] = {
        {EV_TIMEOUT,                0},
        {EV_QUEUE_SYNCED,           0},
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
PUBLIC int register_c_test_qiogate_synced(void)
{
    return create_gclass(C_TEST_QIOGATE_SYNCED);
}
