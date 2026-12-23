/***********************************************************************
 *          C_TEST_QIOGATE_SEND.C
 *
 *          GClass to test what a C_QIOGATE sends to its bottom side
 *
 *          A C_QIOGATE saves each message in its queue and sends it to its
 *          bottom side: at once when the bottom side is open and the
 *          messages before it are sent, and again from the queue when the
 *          bottom side opens, or an ack makes room. The frame of a message
 *          must be the same whichever send it is: the message as it was
 *          queued, plus its `__md_trq__` (`__msg_rowid__`,
 *          `__msg_md_rowid__`, `__msg_t__`), which the peer sends back as
 *          its ack. The send that follows the append sends the json it
 *          has just saved (up to 7.33.0 it read it back from the disk and
 *          parsed it); the sends from the queue read it.
 *
 *          This gclass is the bottom side of the two gates of the yuno
 *          (it sets itself as their bottom gobj): `output-q` (the metadata
 *          of a message is filtered, the default) and `output-qm`
 *          (`with_metadata`). It keeps the frames they send, as text.
 *
 *          Tasks, for each gate
 *          - Bottom side open. Each message of MESSAGES is sent at once:
 *            one frame, the message (without the keys of the queue's
 *            store, `__rowid__` and `__md_tranger__`, and without its
 *            metadata, or only without `__temp__` in `output-qm`) plus its
 *            `__md_trq__`. The kw of the sender is left as it was.
 *          - Bottom side closed and open again: the gate sends them all
 *            again, from the queue. Each frame has the same BYTES as the
 *            one sent after the append.
 *          - A message with a gbuffer: the same.
 *          - All acked but two, and the gate stopped and started: the
 *            queue loads the two not acked (the acks reached their rows on
 *            disk), and sends them again, the same bytes.
 *          - Bottom side closed: a message is queued and not sent; sent
 *            when it opens.
 *          - `max_pending_acks` 1: of two messages the first is sent, the
 *            second when the ack of the first comes.
 *          - A message not sent at once (the bottom side closed, the window
 *            full) is kept in memory (`msgs_cached`) and sent from there,
 *            with no read of the disk (`msgs_read_from_disk` stays); what
 *            was sent and is sent again (the bottom side open again) is
 *            read from the disk. With `max_cached_msgs` 0 it is read from
 *            the disk, the same bytes, and so with `max_cached_bytes` 1
 *            (no message fits); `msgs_cached_bytes` counts what is kept.
 *          - The bottom side closes INSIDE a send, as a C_TCP whose write
 *            cannot start does: the message is not taken as sent, and no
 *            more are sent. When it opens again they all go. Up to 7.34.57
 *            the rest of the window went to the closed bottom side, and
 *            all were taken as sent: the gate sent nothing until the next
 *            close.
 *          - BATCH_MESSAGES queued with the bottom side closed go, when it
 *            opens, SENDS_PER_TURN (1000, c_qiogate.c) in that call and the
 *            rest on the next turns of the loop, in order, none read from
 *            the disk. Up to 7.34.23 one call sent the whole window.
 *          - `batch_msgs` 3: seven messages go at the end of the turn as
 *            two frames {"__trq_batch__": [3 messages]} and one plain frame,
 *            in order (`batch_frames` 2); one ack of the seven
 *            ({"__trq_acks__": [...]}, trq_answers()) empties the queue.
 *            With `batch_max_bytes` 1 each message goes in a plain frame.
 *            A payload with the keys `__trq_batch__` and `__trq_acks__` is
 *            queued without them (`with_metadata` too), and a frame with its
 *            `__md_trq__` is one message for trq_frame_msgs(), whatever keys
 *            it has.
 *
 *          No warning nor error is expected.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>

#include "c_test_qiogate_send.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define N_MESSAGES      4
#define BATCH_MESSAGES  2500
#define SENDS_PER_TURN  1000    // as c_qiogate.c

/***************************************************************************
 *              Structures
 ***************************************************************************/

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE void check(hgobj gobj, const char *what, const char *gate, BOOL ok);
PRIVATE json_t *build_message(int i);
PRIVATE json_t *expected_content(json_t *jn_msg, BOOL with_metadata);
PRIVATE void check_frame(
    hgobj gobj,
    const char *gate,
    const char *frame,
    json_t *jn_expected,    // owned
    json_int_t rowid
);
PRIVATE void send_ack(hgobj gobj, hgobj q, const char *frame);
PRIVATE BOOL frame_is(json_t *frames, int idx, const char *expected);
PRIVATE void test_gate(hgobj gobj, hgobj q, BOOL with_metadata);
PRIVATE void test_close_inside_a_send(hgobj gobj, hgobj q);
PRIVATE void start_batch(hgobj gobj, hgobj q);
PRIVATE void check_batch(hgobj gobj, hgobj q);
PRIVATE json_int_t frame_rowid(const char *frame);
PRIVATE void start_batch_frames(hgobj gobj, hgobj q);
PRIVATE void check_batch_frames(hgobj gobj, hgobj q);
PRIVATE void check_batch_max_bytes(hgobj gobj, hgobj q);

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
int test_qiogate_send_failed = 0;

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
    json_t *frames;     // the frames the gates sent, as text, in order
    int phase;          // 0: the gates, 1: the batch sent in turns, 2 and 3: batch frames
    json_int_t batch_disk_reads;    // msgs_read_from_disk before the batch
    BOOL close_at_next_frame;       // the bottom side closes inside the next send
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
    priv->frames = json_array();
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    JSON_DECREF(priv->frames)
}

/***************************************************************************
 *      Framework Method start
 ***************************************************************************/
PRIVATE int mt_start(hgobj gobj)
{
    return 0;
}

/***************************************************************************
 *      Framework Method stop
 ***************************************************************************/
PRIVATE int mt_stop(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    clear_timeout(priv->timer);

    return 0;
}

/***************************************************************************
 *      Framework Method play
 *  The gates are started here, with this gobj as their bottom side
 ***************************************************************************/
PRIVATE int mt_play(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_set_bottom_gobj(gobj_find_service("output-q", TRUE), gobj);
    gobj_set_bottom_gobj(gobj_find_service("output-qm", TRUE), gobj);
    gobj_start_tree(gobj_find_service("output-q", TRUE));
    gobj_start_tree(gobj_find_service("output-qm", TRUE));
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

    return 0;
}




                    /***************************
                     *      Commands
                     ***************************/




                    /***************************
                     *      Local Methods
                     ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void check(hgobj gobj, const char *what, const char *gate, BOOL ok)
{
    if(!ok) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST FAIL",
            "what",         "%s", what,
            "gate",         "%s", gate,
            NULL
        );
        test_qiogate_send_failed++;
    }
}

/***************************************************************************
 *  Is that the frame sent at `idx`? FALSE when it was not sent
 ***************************************************************************/
PRIVATE BOOL frame_is(json_t *frames, int idx, const char *expected)
{
    const char *frame = json_string_value(json_array_get(frames, idx));
    return frame && strcmp(frame, expected)==0;
}

/***************************************************************************
 *  The messages: values whose text must come back as it went (reals, a
 *  NUL in a string, an integer over 2^53), keys in no order, metadata of
 *  the sender, and the two keys the queue's store writes in a record
 ***************************************************************************/
PRIVATE json_t *build_message(int i)
{
    switch(i) {
        case 0:
            return json_pack(
                "{s:s, s:i, s:f, s:f, s:f, s:f, s:I, s:b, s:b, s:n, s:s, s:o,"
                " s:{s:[i, i, {s:[]}], s:{}}}",
                "zeta", "the keys are in no order",
                "id", 1,
                "latitude", 40.416775,
                "longitude", -3.70379,
                "big", 1e22,
                "tenth", 0.1,
                "over_2_53", (json_int_t)9007199254740993LL,
                "yes", 1,
                "no", 0,
                "nothing",
                "utf8", "a\xc3\xb1o \xe2\x98\x83",
                "nul", json_stringn("a\0b", 3),
                "alpha",
                    "list", 1, 2, "empty_list",
                    "empty_dict"
            );
        case 1:
            return json_object();
        case 2:
            return json_pack("{s:s, s:{s:i}, s:{s:[{s:s}]}, s:{s:s}, s:{s:i}, s:s}",
                "id", "with metadata",
                "__temp__", "channel", 1,
                "__md_iev__", "ievent_gate_stack", "dst_service", "x",
                "__md_yuno__", "yuno_role", "r",
                "__md_tranger__", "rowid", 7,
                "__rowid__", "the sender's"
            );
        default:
            return json_pack("{s:s, s:I}",
                "id", "last",
                "tm", (json_int_t)1700000000
            );
    }
}

/***************************************************************************
 *  What a gate sends of a message, without its __md_trq__
 ***************************************************************************/
PRIVATE json_t *expected_content(json_t *jn_msg, BOOL with_metadata)
{
    json_t *jn_expected = json_deep_copy(jn_msg);
    if(with_metadata) {
        json_object_del(jn_expected, "__temp__");
        json_object_del(jn_expected, "__md_tranger__");
        json_object_del(jn_expected, "__rowid__");
    } else {
        void *n; const char *key; json_t *v;
        json_object_foreach_safe(jn_expected, n, key, v) {
            if(strncmp(key, "__", 2)==0) {
                json_object_del(jn_expected, key);
            }
        }
    }
    return jn_expected;
}

/***************************************************************************
 *  A frame: the content expected, and the __md_trq__ of its rowid
 ***************************************************************************/
PRIVATE void check_frame(
    hgobj gobj,
    const char *gate,
    const char *frame,
    json_t *jn_expected,    // owned
    json_int_t rowid
)
{
    json_t *jn_frame = json_loads(frame? frame : "", JSON_ALLOW_NUL, NULL);
    check(gobj, "the frame is a json dict", gate, json_is_object(jn_frame));

    json_t *trq_md = json_object_get(jn_frame, "__md_trq__");
    check(gobj, "__md_trq__ has its three keys", gate, json_object_size(trq_md) == 3);
    check(gobj, "__msg_rowid__", gate,
        json_is_integer(json_object_get(trq_md, "__msg_rowid__")) &&
        json_integer_value(json_object_get(trq_md, "__msg_rowid__")) == rowid
    );
    check(gobj, "__msg_md_rowid__", gate,
        json_is_integer(json_object_get(trq_md, "__msg_md_rowid__")) &&
        json_integer_value(json_object_get(trq_md, "__msg_md_rowid__")) == rowid
    );
    check(gobj, "__msg_t__", gate, json_integer_value(json_object_get(trq_md, "__msg_t__")) > 0);

    json_object_del(jn_frame, "__md_trq__");
    check(gobj, "the frame is the message as it was queued", gate,
        json_equal(jn_frame, jn_expected)
    );
    if(!json_equal(jn_frame, jn_expected)) {
        gobj_trace_json(gobj, jn_frame, "frame");
        gobj_trace_json(gobj, jn_expected, "expected");
    }

    JSON_DECREF(jn_frame)
    JSON_DECREF(jn_expected)
}

/***************************************************************************
 *  The ack of a frame, as the peer answers it: its __md_trq__, and a result
 ***************************************************************************/
PRIVATE void send_ack(hgobj gobj, hgobj q, const char *frame)
{
    json_t *jn_frame = json_loads(frame? frame : "", JSON_ALLOW_NUL, NULL);
    json_t *jn_ack = trq_answer(jn_frame, 0);
    JSON_DECREF(jn_frame)

    gbuffer_t *gbuf = json2gbuf(0, jn_ack, JSON_COMPACT);
    gobj_send_event(
        q,
        EV_ON_MESSAGE,
        json_pack("{s:I}", "gbuffer", (json_int_t)(uintptr_t)gbuf),
        gobj
    );
}

/***************************************************************************
 *  The whole test of one gate
 ***************************************************************************/
PRIVATE void test_gate(hgobj gobj, hgobj q, BOOL with_metadata)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    const char *gate = gobj_name(q);
    char first[N_MESSAGES + 1][2048];
    json_int_t rowid = 0;
    json_int_t disk_reads = gobj_read_integer_attr(q, "msgs_read_from_disk");

    /*
     *  Each message sent at once, after its append
     */
    json_array_clear(priv->frames);
    gobj_send_event(q, EV_ON_OPEN, 0, gobj);
    for(int i = 0; i < N_MESSAGES; i++) {
        json_t *kw_msg = build_message(i);
        json_t *kw_before = json_deep_copy(kw_msg);
        json_t *kw_kept = kw_incref(kw_msg);

        check(gobj, "the gate takes the message", gate,
            gobj_send_event(q, EV_SEND_MESSAGE, kw_msg, gobj) == 0
        );
        check(gobj, "the sender's kw is left as it was", gate, json_equal(kw_kept, kw_before));
        check(gobj, "a message is sent at once", gate, json_array_size(priv->frames) == i + 1);

        const char *frame = json_string_value(json_array_get(priv->frames, i));
        snprintf(first[i], sizeof(first[i]), "%s", frame? frame : "");
        check_frame(gobj, gate, frame, expected_content(kw_before, with_metadata), ++rowid);

        KW_DECREF(kw_kept)
        JSON_DECREF(kw_before)
    }

    /*
     *  A message with a gbuffer
     */
    {
        gbuffer_t *gbuf = gbuffer_create(64, 64);
        gbuffer_append_string(gbuf, "binary payload");
        json_t *kw_bin = json_pack("{s:s, s:I}",
            "id", "bin",
            "gbuffer", (json_int_t)(uintptr_t)gbuf
        );
        check(gobj, "the gate takes a message with a gbuffer", gate,
            gobj_send_event(q, EV_SEND_MESSAGE, kw_bin, gobj) == 0
        );
        check(gobj, "a message with a gbuffer is sent at once", gate,
            json_array_size(priv->frames) == N_MESSAGES + 1
        );
        const char *frame = json_string_value(json_array_get(priv->frames, N_MESSAGES));
        snprintf(first[N_MESSAGES], sizeof(first[N_MESSAGES]), "%s", frame? frame : "");
        check(gobj, "the frame carries the bytes of the gbuffer, in base64", gate,
            strstr(first[N_MESSAGES], "\"data\":\"YmluYXJ5IHBheWxvYWQ=\"") != NULL
        );
        rowid++;
    }
    check(gobj, "the queue holds them all", gate,
        gobj_read_integer_attr(q, "msgs_in_queue") == N_MESSAGES + 1 &&
        gobj_read_integer_attr(q, "pending_acks") == N_MESSAGES + 1
    );

    /*
     *  All of them again, from the queue: the same bytes
     */
    json_array_clear(priv->frames);
    gobj_send_event(q, EV_ON_CLOSE, 0, gobj);
    gobj_send_event(q, EV_ON_OPEN, 0, gobj);
    check(gobj, "the gate sends them all again when its bottom side opens", gate,
        json_array_size(priv->frames) == N_MESSAGES + 1
    );
    for(int i = 0; i < N_MESSAGES + 1; i++) {
        const char *frame = json_string_value(json_array_get(priv->frames, i));
        check(gobj, "the frame sent after the append is the frame read from the queue", gate,
            frame && strcmp(frame, first[i])==0
        );
        if(frame && strcmp(frame, first[i])!=0) {
            gobj_trace_msg(gobj, "after the append: %s", first[i]);
            gobj_trace_msg(gobj, "from the queue  : %s", frame);
        }
    }
    check(gobj, "the frames sent again are read from the disk", gate,
        gobj_read_integer_attr(q, "msgs_read_from_disk") == disk_reads + N_MESSAGES + 1
    );
    disk_reads = gobj_read_integer_attr(q, "msgs_read_from_disk");

    /*
     *  All acked but the second and the last of MESSAGES; the gate stopped
     *  and started loads those two, and sends them
     */
    for(int i = 0; i < N_MESSAGES + 1; i++) {
        if(i != 1 && i != N_MESSAGES - 1) {
            send_ack(gobj, q, first[i]);
        }
    }
    check(gobj, "two messages wait for their ack", gate,
        gobj_read_integer_attr(q, "msgs_in_queue") == 2 &&
        gobj_read_integer_attr(q, "pending_acks") == 2
    );
    send_ack(gobj, q, first[0]);    // an ack repeated is nothing
    check(gobj, "an ack repeated changes nothing", gate,
        gobj_read_integer_attr(q, "msgs_in_queue") == 2
    );

    gobj_send_event(q, EV_ON_CLOSE, 0, gobj);
    gobj_stop_tree(q);
    gobj_start_tree(q);
    check(gobj, "the queue loads the two messages not acked", gate,
        gobj_read_integer_attr(q, "msgs_in_queue") == 2 &&
        gobj_read_integer_attr(q, "pending_acks") == 0
    );
    json_array_clear(priv->frames);
    gobj_send_event(q, EV_ON_OPEN, 0, gobj);
    check(gobj, "the two messages loaded are sent", gate, json_array_size(priv->frames) == 2);
    check(gobj, "the first loaded is the second sent", gate,
        frame_is(priv->frames, 0, first[1])
    );
    check(gobj, "the second loaded is the last sent", gate,
        frame_is(priv->frames, 1, first[N_MESSAGES - 1])
    );
    check(gobj, "the messages loaded at the start are read from the disk", gate,
        gobj_read_integer_attr(q, "msgs_read_from_disk") == disk_reads + 2
    );
    disk_reads = gobj_read_integer_attr(q, "msgs_read_from_disk");
    send_ack(gobj, q, first[1]);
    send_ack(gobj, q, first[N_MESSAGES - 1]);
    check(gobj, "the queue is empty", gate,
        gobj_read_integer_attr(q, "msgs_in_queue") == 0 &&
        gobj_read_integer_attr(q, "pending_acks") == 0
    );

    /*
     *  Bottom side closed: queued, and sent when it opens
     */
    json_array_clear(priv->frames);
    gobj_send_event(q, EV_ON_CLOSE, 0, gobj);
    {
        json_t *kw_msg = build_message(0);
        json_t *jn_expected = expected_content(kw_msg, with_metadata);
        gobj_send_event(q, EV_SEND_MESSAGE, kw_msg, gobj);
        check(gobj, "bottom side closed: nothing is sent", gate, json_array_size(priv->frames) == 0);
        check(gobj, "bottom side closed: the message is queued", gate,
            gobj_read_integer_attr(q, "msgs_in_queue") == 1
        );
        check(gobj, "bottom side closed: the message is kept in memory", gate,
            gobj_read_integer_attr(q, "msgs_cached") == 1 &&
            gobj_read_integer_attr(q, "msgs_cached_bytes") > 0
        );
        gobj_send_event(q, EV_ON_OPEN, 0, gobj);
        check(gobj, "sent when the bottom side opens", gate, json_array_size(priv->frames) == 1);
        check(gobj, "sent from the memory, not read from the disk", gate,
            gobj_read_integer_attr(q, "msgs_cached") == 0 &&
            gobj_read_integer_attr(q, "msgs_cached_bytes") == 0 &&
            gobj_read_integer_attr(q, "msgs_read_from_disk") == disk_reads
        );
        const char *frame = json_string_value(json_array_get(priv->frames, 0));
        check_frame(gobj, gate, frame, jn_expected, ++rowid);
        send_ack(gobj, q, frame);
    }

    /*
     *  max_pending_acks 1: the second message waits for the ack of the first
     */
    json_array_clear(priv->frames);
    gobj_write_integer_attr(q, "max_pending_acks", 1);
    {
        json_t *kw_msg = build_message(3);
        json_t *jn_expected = expected_content(kw_msg, with_metadata);
        gobj_send_event(q, EV_SEND_MESSAGE, kw_msg, gobj);
        gobj_send_event(q, EV_SEND_MESSAGE, build_message(0), gobj);
        check(gobj, "max_pending_acks: only the first is sent", gate,
            json_array_size(priv->frames) == 1
        );
        check(gobj, "max_pending_acks: the second is kept in memory", gate,
            gobj_read_integer_attr(q, "msgs_cached") == 1
        );
        check_frame(gobj, gate,
            json_string_value(json_array_get(priv->frames, 0)), jn_expected, ++rowid
        );
        send_ack(gobj, q, json_string_value(json_array_get(priv->frames, 0)));
        check(gobj, "max_pending_acks: the second is sent after the ack", gate,
            json_array_size(priv->frames) == 2
        );
        check(gobj, "max_pending_acks: the second is sent from the memory", gate,
            gobj_read_integer_attr(q, "msgs_cached") == 0 &&
            gobj_read_integer_attr(q, "msgs_read_from_disk") == disk_reads
        );
        kw_msg = build_message(0);
        check_frame(gobj, gate,
            json_string_value(json_array_get(priv->frames, 1)),
            expected_content(kw_msg, with_metadata),
            ++rowid
        );
        JSON_DECREF(kw_msg)
        send_ack(gobj, q, json_string_value(json_array_get(priv->frames, 1)));
    }
    /*
     *  max_cached_msgs 0: nothing is kept, the second is read from the disk
     */
    json_array_clear(priv->frames);
    gobj_write_integer_attr(q, "max_cached_msgs", 0);
    {
        gobj_send_event(q, EV_SEND_MESSAGE, build_message(3), gobj);
        gobj_send_event(q, EV_SEND_MESSAGE, build_message(0), gobj);
        check(gobj, "max_cached_msgs 0: nothing is kept in memory", gate,
            json_array_size(priv->frames) == 1 &&
            gobj_read_integer_attr(q, "msgs_cached") == 0
        );
        send_ack(gobj, q, json_string_value(json_array_get(priv->frames, 0)));
        check(gobj, "max_cached_msgs 0: the second is read from the disk", gate,
            json_array_size(priv->frames) == 2 &&
            gobj_read_integer_attr(q, "msgs_read_from_disk") == disk_reads + 1
        );
        json_t *kw_msg = build_message(0);
        check_frame(gobj, gate,
            json_string_value(json_array_get(priv->frames, 1)),
            expected_content(kw_msg, with_metadata),
            rowid + 2
        );
        rowid += 2;
        JSON_DECREF(kw_msg)
        send_ack(gobj, q, json_string_value(json_array_get(priv->frames, 1)));
    }
    gobj_write_integer_attr(q, "max_cached_msgs", 50000);

    /*
     *  max_cached_bytes 1: no message fits, the second is read from the disk
     */
    json_array_clear(priv->frames);
    gobj_write_integer_attr(q, "max_cached_bytes", 1);
    disk_reads = gobj_read_integer_attr(q, "msgs_read_from_disk");
    {
        gobj_send_event(q, EV_SEND_MESSAGE, build_message(3), gobj);
        gobj_send_event(q, EV_SEND_MESSAGE, build_message(0), gobj);
        check(gobj, "max_cached_bytes 1: nothing is kept in memory", gate,
            json_array_size(priv->frames) == 1 &&
            gobj_read_integer_attr(q, "msgs_cached") == 0 &&
            gobj_read_integer_attr(q, "msgs_cached_bytes") == 0
        );
        send_ack(gobj, q, json_string_value(json_array_get(priv->frames, 0)));
        check(gobj, "max_cached_bytes 1: the second is read from the disk", gate,
            json_array_size(priv->frames) == 2 &&
            gobj_read_integer_attr(q, "msgs_read_from_disk") == disk_reads + 1
        );
        rowid += 2;
        send_ack(gobj, q, json_string_value(json_array_get(priv->frames, 1)));
    }
    gobj_write_integer_attr(q, "max_cached_bytes", 67108864);

    test_close_inside_a_send(gobj, q);

    check(gobj, "the queue is empty at the end", gate,
        gobj_read_integer_attr(q, "msgs_in_queue") == 0 &&
        gobj_read_integer_attr(q, "pending_acks") == 0
    );

    gobj_send_event(q, EV_ON_CLOSE, 0, gobj);
    gobj_stop_tree(q);
}

/***************************************************************************
 *  The bottom side closes inside a send: from the queue, and after an append
 ***************************************************************************/
PRIVATE void test_close_inside_a_send(hgobj gobj, hgobj q)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    const char *gate = gobj_name(q);

    gobj_write_integer_attr(q, "max_pending_acks", 3);
    gobj_send_event(q, EV_ON_CLOSE, 0, gobj);
    for(int i = 0; i < 3; i++) {
        gobj_send_event(q, EV_SEND_MESSAGE, json_pack("{s:i}", "n", i), gobj);
    }

    json_array_clear(priv->frames);
    priv->close_at_next_frame = TRUE;
    gobj_send_event(q, EV_ON_OPEN, 0, gobj);
    check(gobj, "closed inside a send: no more are sent", gate, json_array_size(priv->frames) == 1);
    check(gobj, "closed inside a send: nothing waits for its ack", gate,
        gobj_read_integer_attr(q, "pending_acks") == 0
    );

    json_array_clear(priv->frames);
    gobj_send_event(q, EV_ON_OPEN, 0, gobj);
    check(gobj, "closed inside a send: all are sent when it opens again", gate,
        json_array_size(priv->frames) == 3
    );
    size_t idx; json_t *jn_frame;
    json_array_foreach(priv->frames, idx, jn_frame) {
        send_ack(gobj, q, json_string_value(jn_frame));
    }

    json_array_clear(priv->frames);
    priv->close_at_next_frame = TRUE;
    gobj_send_event(q, EV_SEND_MESSAGE, json_pack("{s:i}", "n", 3), gobj);
    check(gobj, "closed inside the send of an append: nothing waits for its ack", gate,
        json_array_size(priv->frames) == 1 &&
        gobj_read_integer_attr(q, "pending_acks") == 0
    );
    gobj_send_event(q, EV_ON_OPEN, 0, gobj);
    check(gobj, "closed inside the send of an append: sent when it opens again", gate,
        json_array_size(priv->frames) == 2
    );
    send_ack(gobj, q, json_string_value(json_array_get(priv->frames, 0)));
}

/***************************************************************************
 *  batch_msgs 3, the bottom side open: seven messages, none sent at once
 ***************************************************************************/
PRIVATE void start_batch_frames(hgobj gobj, hgobj q)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    const char *gate = gobj_name(q);

    gobj_start_tree(q);
    gobj_write_integer_attr(q, "max_pending_acks", 100);   // test_gate() left it at 1
    gobj_write_integer_attr(q, "batch_msgs", 3);
    gobj_send_event(q, EV_ON_OPEN, 0, gobj);
    json_array_clear(priv->frames);
    for(int i = 0; i < 7; i++) {
        gobj_send_event(q, EV_SEND_MESSAGE, json_pack("{s:i}", "in_batch", i), gobj);
    }
    check(gobj, "batch_msgs: nothing is sent at once, it goes at the end of the turn", gate,
        json_array_size(priv->frames) == 0
    );
}

/***************************************************************************
 *  Two batches of three and one plain frame, in order; one ack of them all
 ***************************************************************************/
PRIVATE void check_batch_frames(hgobj gobj, hgobj q)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    const char *gate = gobj_name(q);

    check(gobj, "batch_msgs 3: seven messages in three frames", gate,
        json_array_size(priv->frames) == 3
    );
    check(gobj, "batch_msgs 3: two frames of more than one message", gate,
        gobj_read_integer_attr(q, "batch_frames") == 2
    );

    json_t *jn_answers = trq_answers();
    int n = 0;
    BOOL in_order = TRUE;
    size_t idx; json_t *jn_text;
    json_array_foreach(priv->frames, idx, jn_text) {
        json_t *jn_frame = json_loads(json_string_value(jn_text), 0, NULL);
        json_t *jn_msgs = trq_frame_msgs(jn_frame);
        check(gobj, "a frame of the batch is read by trq_frame_msgs()", gate, jn_msgs != NULL);
        size_t expected = (idx < 2)? 3 : 1;
        check(gobj, "batch_msgs 3: 3, 3 and 1 messages", gate,
            json_array_size(jn_msgs) == expected &&
            ((idx < 2) == (json_object_get(jn_frame, "__trq_batch__") != NULL))
        );
        size_t i; json_t *jn_msg;
        json_array_foreach(jn_msgs, i, jn_msg) {
            if(json_integer_value(json_object_get(jn_msg, "in_batch")) != n) {
                in_order = FALSE;
            }
            check(gobj, "each message of a batch has its __md_trq__", gate,
                trq_answers_add(jn_answers, jn_msg, 0) == 0
            );
            n++;
        }
        JSON_DECREF(jn_msgs)
        JSON_DECREF(jn_frame)
    }
    check(gobj, "batch_msgs 3: the seven, in the order of the queue", gate, in_order && n == 7);

    gbuffer_t *gbuf = json2gbuf(0, jn_answers, JSON_COMPACT);
    gobj_send_event(q, EV_ON_MESSAGE, json_pack("{s:I}", "gbuffer", (json_int_t)(uintptr_t)gbuf), gobj);
    check(gobj, "one ack of the seven empties the queue", gate,
        gobj_read_integer_attr(q, "msgs_in_queue") == 0 &&
        gobj_read_integer_attr(q, "pending_acks") == 0
    );

    /*
     *  batch_max_bytes 1: a batch ends at each message
     */
    gobj_write_integer_attr(q, "batch_max_bytes", 1);
    json_array_clear(priv->frames);
    gobj_send_event(q, EV_SEND_MESSAGE, json_pack("{s:i}", "in_batch", 7), gobj);
    gobj_send_event(q, EV_SEND_MESSAGE,
        json_pack("{s:i, s:[{s:s}], s:[]}",
            "in_batch", 8,
            "__trq_batch__", "id", "forged",    // a payload with the keys of the queue's frames
            "__trq_acks__"
        ),
        gobj
    );

    /*
     *  A frame with its __md_trq__ is one message, whatever keys it has
     */
    json_t *jn_forged = json_pack("{s:[{s:s}], s:{s:i}}",
        "__trq_batch__", "id", "forged",
        "__md_trq__", "__msg_rowid__", 1
    );
    json_t *jn_msgs = trq_frame_msgs(jn_forged);
    check(gobj, "a frame with __md_trq__ and __trq_batch__ is one message", gate,
        json_array_size(jn_msgs) == 1 && json_array_get(jn_msgs, 0) == jn_forged
    );
    JSON_DECREF(jn_msgs)
    JSON_DECREF(jn_forged)
}

/***************************************************************************
 *  batch_max_bytes 1: two plain frames
 ***************************************************************************/
PRIVATE void check_batch_max_bytes(hgobj gobj, hgobj q)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    const char *gate = gobj_name(q);

    check(gobj, "batch_max_bytes 1: each message in a plain frame", gate,
        json_array_size(priv->frames) == 2 &&
        gobj_read_integer_attr(q, "batch_frames") == 2
    );
    const char *second = json_string_value(json_array_get(priv->frames, 1));
    check(gobj, "the keys of the queue's frames are not queued, with_metadata too", gate,
        second && !strstr(second, "__trq_batch__") && !strstr(second, "__trq_acks__")
    );
    size_t idx; json_t *jn_text;
    json_array_foreach(priv->frames, idx, jn_text) {
        send_ack(gobj, q, json_string_value(jn_text));
    }
    check(gobj, "batch_max_bytes 1: the queue is empty", gate,
        gobj_read_integer_attr(q, "msgs_in_queue") == 0
    );

    gobj_send_event(q, EV_ON_CLOSE, 0, gobj);
    gobj_stop_tree(q);
}

/***************************************************************************
 *  The rowid of a frame (its __md_trq__), 0 when it has none
 ***************************************************************************/
PRIVATE json_int_t frame_rowid(const char *frame)
{
    json_t *jn_frame = json_loads(frame? frame : "", JSON_ALLOW_NUL, NULL);
    json_int_t rowid = json_integer_value(
        json_object_get(json_object_get(jn_frame, "__md_trq__"), "__msg_rowid__")
    );
    JSON_DECREF(jn_frame)
    return rowid;
}

/***************************************************************************
 *  BATCH_MESSAGES queued with the bottom side closed, a window wide enough:
 *  when it opens, SENDS_PER_TURN go in this call, the rest on the next
 *  turns of the loop (check_batch())
 ***************************************************************************/
PRIVATE void start_batch(hgobj gobj, hgobj q)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    const char *gate = gobj_name(q);

    gobj_start_tree(q);
    gobj_write_integer_attr(q, "max_pending_acks", BATCH_MESSAGES * 2);
    json_array_clear(priv->frames);
    for(int i = 0; i < BATCH_MESSAGES; i++) {
        gobj_send_event(q, EV_SEND_MESSAGE, json_pack("{s:i}", "batch", i), gobj);
    }
    check(gobj, "batch: all queued and kept in memory", gate,
        gobj_read_integer_attr(q, "msgs_in_queue") == BATCH_MESSAGES &&
        gobj_read_integer_attr(q, "msgs_cached") == BATCH_MESSAGES
    );
    priv->batch_disk_reads = gobj_read_integer_attr(q, "msgs_read_from_disk");

    gobj_send_event(q, EV_ON_OPEN, 0, gobj);
    check(gobj, "batch: the open sends SENDS_PER_TURN, no more", gate,
        json_array_size(priv->frames) == SENDS_PER_TURN
    );
}

/***************************************************************************
 *  The batch, after some turns of the loop: all sent, in order, from memory
 ***************************************************************************/
PRIVATE void check_batch(hgobj gobj, hgobj q)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    const char *gate = gobj_name(q);

    check(gobj, "batch: the rest is sent on the next turns", gate,
        json_array_size(priv->frames) == BATCH_MESSAGES
    );
    json_int_t first = frame_rowid(json_string_value(json_array_get(priv->frames, 0)));
    BOOL in_order = first > 0;
    size_t idx; json_t *jn_frame;
    json_array_foreach(priv->frames, idx, jn_frame) {
        if(frame_rowid(json_string_value(jn_frame)) != first + (json_int_t)idx) {
            in_order = FALSE;
        }
    }
    check(gobj, "batch: in the order of the queue", gate, in_order);
    check(gobj, "batch: none read from the disk", gate,
        gobj_read_integer_attr(q, "msgs_read_from_disk") == priv->batch_disk_reads &&
        gobj_read_integer_attr(q, "msgs_cached") == 0
    );

    json_array_foreach(priv->frames, idx, jn_frame) {
        send_ack(gobj, q, json_string_value(jn_frame));
    }
    check(gobj, "batch: the queue is empty", gate,
        gobj_read_integer_attr(q, "msgs_in_queue") == 0 &&
        gobj_read_integer_attr(q, "pending_acks") == 0
    );

    gobj_send_event(q, EV_ON_CLOSE, 0, gobj);
    gobj_stop_tree(q);
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  The whole test, once the gates are started
 ***************************************************************************/
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->phase == 0) {
        test_gate(gobj, gobj_find_service("output-q", TRUE), FALSE);
        test_gate(gobj, gobj_find_service("output-qm", TRUE), TRUE);
        start_batch(gobj, gobj_find_service("output-q", TRUE));
        priv->phase = 1;
        set_timeout(priv->timer, 200);  // the loop sends the rest of the batch meanwhile
    } else if(priv->phase == 1) {
        check_batch(gobj, gobj_find_service("output-q", TRUE));
        start_batch_frames(gobj, gobj_find_service("output-qm", TRUE));
        priv->phase = 2;
        set_timeout(priv->timer, 200);
    } else if(priv->phase == 2) {
        check_batch_frames(gobj, gobj_find_service("output-qm", TRUE));
        priv->phase = 3;
        set_timeout(priv->timer, 200);
    } else {
        check_batch_max_bytes(gobj, gobj_find_service("output-qm", TRUE));
        set_yuno_must_die();
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  A frame of a gate, to its bottom side: kept as text
 ***************************************************************************/
PRIVATE int ac_send_message(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gbuffer_t *gbuf = (gbuffer_t *)(uintptr_t)kw_get_int(gobj, kw, "gbuffer", 0, KW_REQUIRED);
    if(gbuf) {
        json_array_append_new(
            priv->frames,
            json_stringn(gbuffer_cur_rd_pointer(gbuf), gbuffer_leftbytes(gbuf))
        );
    }
    if(priv->close_at_next_frame) {
        priv->close_at_next_frame = FALSE;
        gobj_send_event(src, EV_ON_CLOSE, 0, gobj);
    }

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
GOBJ_DEFINE_GCLASS(C_TEST_QIOGATE_SEND);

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
        {EV_SEND_MESSAGE,           ac_send_message,            0},
        {0,0,0}
    };

    states_t states[] = {
        {ST_IDLE,                   st_idle},
        {0, 0}
    };

    event_type_t event_types[] = {
        {EV_TIMEOUT,                0},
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
PUBLIC int register_c_test_qiogate_send(void)
{
    return create_gclass(C_TEST_QIOGATE_SEND);
}
