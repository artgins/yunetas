/****************************************************************************
 *          C_TEST_QIOGATE_SAVE_BATCH.C
 *
 *          GClass to test the attribute save_batch_msgs of C_QIOGATE
 *
 *          One gate with save_batch_msgs 5, and this gobj is its bottom side:
 *          it takes what the gate sends.
 *
 *              1. The messages of a turn of the loop are not in the queue
 *                 inside their send; at the end of the turn they are saved
 *                 together and sent, in order.
 *              2. The fifth message saves the five at once.
 *              3. The `ack` of a sender comes back when its message is in the
 *                 disk, and never inside the send.
 *              4. save_batch_msgs put to 1 with messages that wait: the next
 *                 message does not go before them.
 *              5. A gate that stops with messages that wait saves them: they
 *                 are in the queue, and sent, at the next start.
 *              6. A message whose time is no date is refused in its send, and
 *                 the others of its batch are saved. The same with no batch,
 *                 and the queue goes on.
 *              7. A disk that gets full in the middle of a batch: what fits is
 *                 saved and sent, the rest is counted in dropped_msgs, and
 *                 each `ack` says which is which.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <stdint.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/resource.h>
#include <yunetas.h>
#include "c_test_qiogate_save_batch.h"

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
PRIVATE int send_messages(hgobj gobj, int n, BOOL with_ack);
PRIVATE void expect(hgobj gobj, const char *step, const char *what, json_t *jn_got, json_t *jn_expected);

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
int test_qiogate_save_batch_failed = 0;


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
    int sent;           // the number of the last message sent to the gate
    int queued_inside;  // msgs_in_queue after each send of send_messages(), the last one
    json_t *taken;      // the numbers of the messages the gate sent to its bottom side, in order
    json_t *synced;     // [[result, ack, ...], ...]: the EV_QUEUE_SYNCED, in order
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
    priv->synced = json_array();
    priv->taken = json_array();
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    JSON_DECREF(priv->synced)
    JSON_DECREF(priv->taken)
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

    hgobj gate = gobj_find_service("output-q", TRUE);
    gobj_set_bottom_gobj(gate, gobj);
    gobj_subscribe_event(gate, EV_QUEUE_SYNCED, 0, gobj);
    gobj_start_tree(gate);
    gobj_send_event(gate, EV_ON_OPEN, 0, gobj);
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
    hgobj gate = gobj_find_service("output-q", TRUE);
    if(gobj_is_running(gate)) {
        gobj_stop_tree(gate);
    }
    gobj_unsubscribe_event(gate, EV_QUEUE_SYNCED, 0, gobj);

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
        test_qiogate_save_batch_failed++;
    }
}

/***************************************************************************
 *  `n` messages to the gate, numbered from the last one sent
 ***************************************************************************/
PRIVATE int send_messages(hgobj gobj, int n, BOOL with_ack)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    hgobj gate = gobj_find_service("output-q", TRUE);

    int ret = 0;
    for(int i = 0; i < n; i++) {
        json_t *kw = json_pack("{s:s, s:i, s:{s:s}}",
            "id", "1",
            "n", ++priv->sent,
            "__temp__", "channel", "input-1"    // as C_IOGATE leaves it
        );
        if(with_ack) {
            json_object_set_new(json_object_get(kw, "__temp__"), "ack", json_integer(priv->sent));
        }
        ret += gobj_send_event(gate, EV_SEND_MESSAGE, kw, gobj);
    }
    priv->queued_inside = (int)gobj_read_integer_attr(gate, "msgs_in_queue");
    return ret;
}

/***************************************************************************
 *  A message whose time (the tkey of the queue) is a text that is no date
 ***************************************************************************/
PRIVATE int send_bad_time(hgobj gobj)
{
    return gobj_send_event(gobj_find_service("output-q", TRUE), EV_SEND_MESSAGE,
        json_pack("{s:s, s:s, s:{s:s, s:i}}",
            "id", "1",
            "tm", "yesterday or so",
            "__temp__", "channel", "input-2", "ack", 1000
        ),
        gobj
    );
}

/***************************************************************************
 *  Compare a list with the expected one, and empty it
 ***************************************************************************/
PRIVATE void expect(hgobj gobj, const char *step, const char *what, json_t *jn_got, json_t *jn_expected)  // owned
{
    if(!json_equal(jn_got, jn_expected)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST FAIL",
            "step",         "%s", step,
            "what",         "%s", what,
            "got",          "%j", jn_got,
            "expected",     "%j", jn_expected,
            NULL
        );
        test_qiogate_save_batch_failed++;
    }
    JSON_DECREF(jn_expected)
    json_array_clear(jn_got);
}

/***************************************************************************
 *  The size of the file of the contents of the queue
 ***************************************************************************/
PRIVATE off_t content_size(hgobj gobj)
{
    char path[PATH_MAX];
    char command[2*PATH_MAX];
    build_path(path, sizeof(path), gobj_read_str_attr(gobj_find_service("output-q", TRUE), "tranger_path"), "output-q/msgs/keys", NULL);
    snprintf(command, sizeof(command), "find '%s' -name '*.json' -size +0 | head -1", path);
    FILE *f = popen(command, "r");
    char file[PATH_MAX] = "";
    if(!f || !fgets(file, sizeof(file), f)) {
        check(gobj, "the file of the queue is there", FALSE);
    }
    if(f) {
        pclose(f);
    }
    left_justify(file);
    struct stat st = {0};
    check(gobj, "the file of the queue has a size", stat(file, &st) == 0);
    return st.st_size;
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
    hgobj gate = gobj_find_service("output-q", TRUE);

    switch(++priv->phase) {
        case 1:
            check(gobj, "1. the messages are taken", send_messages(gobj, 3, FALSE) == 0);
            check(gobj, "1. not in the queue inside the send", priv->queued_inside == 0);
            expect(gobj, "1. inside the send", "sent", priv->taken, json_array());
            break;

        case 2:
            check(gobj, "1. in the queue", gobj_read_integer_attr(gate, "msgs_in_queue") == 3);
            check(gobj, "1. one save", gobj_read_integer_attr(gate, "batch_saves") == 1);
            check(gobj, "1. no read of the disk", gobj_read_integer_attr(gate, "msgs_read_from_disk") == 0);
            expect(gobj, "1. at the end of the turn", "sent", priv->taken, json_pack("[i,i,i]", 1, 2, 3));

            send_messages(gobj, 7, FALSE);
            check(gobj, "2. five saved at once", priv->queued_inside == 3 + 5);
            expect(gobj, "2. inside the send", "sent", priv->taken, json_pack("[i,i,i,i,i]", 4, 5, 6, 7, 8));
            break;

        case 3:
            check(gobj, "2. the rest at the end of the turn", gobj_read_integer_attr(gate, "msgs_in_queue") == 10);
            check(gobj, "2. two saves more", gobj_read_integer_attr(gate, "batch_saves") == 3);
            expect(gobj, "2. at the end of the turn", "sent", priv->taken, json_pack("[i,i]", 9, 10));

            send_messages(gobj, 6, TRUE);
            expect(gobj, "3. nothing is said inside the send", "acks", priv->synced, json_array());
            break;

        case 4: {
            /*  The first five and the sixth can come in one event or in two  */
            json_t *jn_acks = json_array();
            int idx; json_t *jn_event;
            json_array_foreach(priv->synced, idx, jn_event) {
                check(gobj, "3. in the disk", json_integer_value(json_array_get(jn_event, 0)) == 0);
                json_array_remove(jn_event, 0);
                json_array_extend(jn_acks, jn_event);
            }
            json_array_clear(priv->synced);
            expect(gobj, "3. in the disk", "acks", jn_acks, json_pack("[i,i,i,i,i,i]", 11, 12, 13, 14, 15, 16));
            JSON_DECREF(jn_acks)
            json_array_clear(priv->taken);

            send_messages(gobj, 2, FALSE);
            gobj_write_integer_attr(gate, "save_batch_msgs", 1);
            send_messages(gobj, 2, FALSE);
            expect(gobj, "4. in order", "sent", priv->taken, json_pack("[i,i,i,i]", 17, 18, 19, 20));
            gobj_write_integer_attr(gate, "save_batch_msgs", 5);

            send_messages(gobj, 2, FALSE);
            gobj_send_event(gate, EV_ON_CLOSE, 0, gobj);
            gobj_stop_tree(gate);
            expect(gobj, "5. a gate that stops", "sent", priv->taken, json_array());
            gobj_start_tree(gate);
            check(gobj, "5. saved by the stop", gobj_read_integer_attr(gate, "msgs_in_queue") == 22);
            gobj_send_event(gate, EV_ON_OPEN, 0, gobj);
            check(gobj, "5. all sent again", json_array_size(priv->taken) == 22);
            check(gobj, "5. the last one", json_integer_value(json_array_get(priv->taken, 21)) == 22);
            json_array_clear(priv->taken);
            break;
        }

        case 5:
            send_messages(gobj, 1, TRUE);
            check(gobj, "6. refused in a batch", send_bad_time(gobj) == -1);
            send_messages(gobj, 2, TRUE);
            break;

        case 6:
            expect(gobj, "6. the others are sent", "sent", priv->taken, json_pack("[i,i,i]", 23, 24, 25));
            expect(gobj, "6. the others are in the disk", "acks", priv->synced, json_pack("[[i,i,i,i]]", 0, 23, 24, 25));

            gobj_write_integer_attr(gate, "save_batch_msgs", 1);
            check(gobj, "6. refused alone", send_bad_time(gobj) == -1);
            check(gobj, "6. the queue goes on", send_messages(gobj, 1, FALSE) == 0);
            expect(gobj, "6. the next one is sent", "sent", priv->taken, json_pack("[i]", 26));
            check(gobj, "6. counted", gobj_read_integer_attr(gate, "dropped_msgs") == 2);
            gobj_write_integer_attr(gate, "save_batch_msgs", 5);
            break;

        case 7: {
            /*  Room for two messages and a bit: all have the same size  */
            size_t size = strlen("{\"id\":\"1\",\"n\":27,\"__rowid__\":\"__rowid__\"}") + 1;
            signal(SIGXFSZ, SIG_IGN);
            struct rlimit rl;
            getrlimit(RLIMIT_FSIZE, &rl);
            struct rlimit full = {(rlim_t)content_size(gobj) + 2*size + 5, rl.rlim_max};
            setrlimit(RLIMIT_FSIZE, &full);
            send_messages(gobj, 5, TRUE);
            setrlimit(RLIMIT_FSIZE, &rl);

            expect(gobj, "7. nothing is said inside the send", "acks", priv->synced, json_array());
            expect(gobj, "7. what fits is sent", "sent", priv->taken, json_pack("[i,i]", 27, 28));
            check(gobj, "7. the rest is counted", gobj_read_integer_attr(gate, "dropped_msgs") == 2 + 3);
            break;
        }

        case 8: {
            json_t *jn_saved = json_array();
            json_t *jn_lost = json_array();
            int idx; json_t *jn_event;
            json_array_foreach(priv->synced, idx, jn_event) {
                BOOL saved = json_integer_value(json_array_get(jn_event, 0)) == 0;
                json_array_remove(jn_event, 0);
                json_array_extend(saved? jn_saved: jn_lost, jn_event);
            }
            expect(gobj, "7. in the disk", "acks", jn_saved, json_pack("[i,i]", 27, 28));
            expect(gobj, "7. not saved", "acks", jn_lost, json_pack("[i,i,i]", 29, 30, 31));
            JSON_DECREF(jn_saved)
            JSON_DECREF(jn_lost)
            set_yuno_must_die();
            KW_DECREF(kw)
            return 0;
        }
    }
    set_timeout(priv->timer, 200);

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  A message that the gate sends to its bottom side, this gobj
 ***************************************************************************/
PRIVATE int ac_send_message(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gbuffer_t *gbuf = (gbuffer_t *)(uintptr_t)kw_get_int(gobj, kw, "gbuffer", 0, KW_REQUIRED);
    json_t *jn_msg = gbuf2json(gbuffer_incref(gbuf), 2);
    json_array_append(priv->taken, json_object_get(jn_msg, "n"));
    JSON_DECREF(jn_msg)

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
    json_array_append_new(priv->synced, jn_event);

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
GOBJ_DEFINE_GCLASS(C_TEST_QIOGATE_SAVE_BATCH);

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
        {EV_SEND_MESSAGE,           ac_send_message,            0},
        {0,0,0}
    };

    states_t states[] = {
        {ST_IDLE,                   st_idle},
        {0, 0}
    };

    event_type_t event_types[] = {
        {EV_TIMEOUT,                0},
        {EV_QUEUE_SYNCED,           0},
        {EV_SEND_MESSAGE,           0},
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
PUBLIC int register_c_test_qiogate_save_batch(void)
{
    return create_gclass(C_TEST_QIOGATE_SAVE_BATCH);
}
