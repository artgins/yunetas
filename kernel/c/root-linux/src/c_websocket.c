/***********************************************************************
 *          C_WEBSOCKET.C
 *          GClass of WEBSOCKET protocol.
 *
 *          Copyright (c) 2013-2014 Niyamaka.
 *          Copyright (c) 2024-2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <limits.h>
#include <string.h>
#include <strings.h>
#include <stdint.h>
#include <endian.h>
#include <time.h>
#include <errno.h>
#include <sys/random.h>
#include <arpa/inet.h>

#include <gobj.h>
#include <g_ev_kernel.h>
#include <g_st_kernel.h>
#include <helpers.h>
#include <yuneta_version.h>
#include "sha1.h"
#include "c_timer.h"
#include "c_tcp.h"
#include "ghttp_parser.h"
#include "istream.h"
#include "c_websocket.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
/*
 * # websocket supported version.
 */
#define WEBSOCKET_VERSION 13

#define MAX_LOG_DUMP_SIZE (256)     // Cap the data dump added to logs, for very large packets
#define ONE_WRITE_MAX_PAYLOAD (64*1024) // Server: a frame up to this payload goes in one write

/*
 * closing frame status codes.
 */
typedef enum {
    STATUS_NORMAL = 1000,
    STATUS_GOING_AWAY = 1001,
    STATUS_PROTOCOL_ERROR = 1002,
    STATUS_UNSUPPORTED_DATA_TYPE = 1003,
    STATUS_STATUS_NOT_AVAILABLE = 1005,
    STATUS_ABNORMAL_CLOSED = 1006,
    STATUS_INVALID_PAYLOAD = 1007,
    STATUS_POLICY_VIOLATION = 1008,
    STATUS_MESSAGE_TOO_BIG = 1009,
    STATUS_INVALID_EXTENSION = 1010,
    STATUS_UNEXPECTED_CONDITION = 1011,
    STATUS_TLS_HANDSHAKE_ERROR = 1015,
    STATUS_MAXIMUM = STATUS_TLS_HANDSHAKE_ERROR,
} STATUS_CODE;

typedef enum {
    OPCODE_CONTINUATION_FRAME = 0x0,
    OPCODE_TEXT_FRAME = 0x01,
    OPCODE_BINARY_FRAME = 0x02,

    OPCODE_CONTROL_CLOSE = 0x08,
    OPCODE_CONTROL_PING = 0x09,
    OPCODE_CONTROL_PONG = 0x0A,
} OPCODE;

/***************************************************************************
 *              Structures
 ***************************************************************************/
/*
 *  Websocket frame head.
 *  This class analyze the first two bytes of the header.
 *  The maximum size of a frame header is 14 bytes.

      0                   1
      0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5
     +-+-+-+-+-------+-+-------------+
     |F|R|R|R| opcode|M| Payload len |
     |I|S|S|S|  (4)  |A|     (7)     |
     |N|V|V|V|       |S|             |
     | |1|2|3|       |K|             |
     +-+-+-+-+-------+-+-------------+

    Full header:

      0                   1                   2                   3
      0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1
     +-+-+-+-+-------+-+-------------+-------------------------------+
     |F|R|R|R| opcode|M| Payload len |    Extended payload length    |
     |I|S|S|S|  (4)  |A|     (7)     |             (16/64)           |
     |N|V|V|V|       |S|             |   (if payload len==126/127)   |
     | |1|2|3|       |K|             |                               |
     +-+-+-+-+-------+-+-------------+ - - - - - - - - - - - - - - - +
     |     Extended payload length continued, if payload len == 127  |
     + - - - - - - - - - - - - - - - +-------------------------------+
     |                               |Masking-key, if MASK set to 1  |
     +-------------------------------+-------------------------------+
     | Masking-key (continued)       |          Payload Data         |
     +-------------------------------- - - - - - - - - - - - - - - - +
     :                     Payload Data continued ...                :
     + - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - +
     |                     Payload Data continued ...                |
     +---------------------------------------------------------------+

 */
typedef struct _FRAME_HEAD {
    // Information of the first two bytes header
    char h_fin;         // final fragment in a message
    char h_reserved_bits;
    char h_opcode;
    char h_mask;        // Set to 1 a masking key is present
    char h_payload_len;

    // state of frame
    char busy;              // in half of header
    char header_complete;   // Set True when header is completed

    // must do
    char must_read_2_extended_payload_length;
    char must_read_8_extended_payload_length;
    char must_read_masking_key;
    char must_read_payload_data;

    // information of frame
    uint8_t masking_key[4];
    size_t frame_length;
} FRAME_HEAD;

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE int send_http_message2(
    hgobj gobj, const char *format, ...) JANSSON_ATTRS((format(printf, 2, 3))
);
PRIVATE void ws_close(hgobj gobj, int code, const char *reason);

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type------------name----------------flag------------default-----description---------- */
SDATA (DTP_STRING,      "url",              SDF_PERSIST,    "",         "Url to connect"),
SDATA (DTP_STRING,      "cert_pem",         SDF_PERSIST,    "",         "SSL server certificate, PEM format"),
SDATA (DTP_INTEGER,     "timeout_handshake",SDF_PERSIST,    "30000",     "Timeout to handshake"),
SDATA (DTP_INTEGER,     "timeout_close",    SDF_PERSIST,    "3000",      "Timeout to close"),
SDATA (DTP_INTEGER,     "timeout_payload",  SDF_PERSIST,    "5000",      "Timeout to payload"),
SDATA (DTP_INTEGER,     "pingT",            SDF_PERSIST,    "0",        "Ping interval. If value <= 0 then No ping"),
SDATA (DTP_INTEGER,     "max_payload_size", SDF_RD,         "0",        "Maximum payload of a frame, in bytes; 0 (or more than a gbuffer holds): the max block of the yuno less one. A bigger frame closes the connection (1009). A message of several frames (fragmented) is not measured against it: its maximum is the max block of the yuno less one, and a bigger one closes the connection (1009) too"),
SDATA (DTP_POINTER,     "user_data",        0,              0,          "user data"),
SDATA (DTP_POINTER,     "user_data2",       0,              0,          "more user data"),
SDATA (DTP_BOOLEAN,     "iamServer",        SDF_RD,         0,          "What side? server or client"),
SDATA (DTP_STRING,      "resource",         SDF_RD,         "/",        "What a client asks for, the path and the query of its GET. With '/', the ones of the url of its transport, if it has them"),
SDATA (DTP_JSON,        "kw_connex",        SDF_RD,         0,          "DEPRECATED, Kw to create connex at client ws"),
SDATA (DTP_POINTER,     "subscriber",       0,              0,          "subscriber of output-events. Default if null is parent."),
SDATA_END()
};

/*---------------------------------------------*
 *      GClass trace levels
 *---------------------------------------------*/
enum {
    TRACE_DEBUG = 0x0001,
};
PRIVATE const trace_level_t s_user_trace_level[16] = {
{"debug",        "Trace to debug"},
{0, 0},
};

/*---------------------------------------------*
 *              Private data
 *---------------------------------------------*/
typedef struct _PRIVATE_DATA {
    hgobj timer;
    BOOL iamServer;         // What side? server or client
    int pingT;

    json_int_t timeout_handshake;
    json_int_t timeout_payload;
    json_int_t timeout_close;
    json_int_t max_payload_size;

    FRAME_HEAD frame_head;
    istream_h istream_frame;
    istream_h istream_payload;

    FRAME_HEAD message_head;
    gbuffer_t *gbuf_message;

    BOOL connected;
    char close_frame_sent;              // close frame sent
    BOOL send_closing_said;             // a message refused while closing said on this connection
    BOOL inform_on_close;

    GHTTP_PARSER *parsing_request;      // A request parser instance
    GHTTP_PARSER *parsing_response;     // A response parser instance
    char accept_due[SHA1_DIGEST_SIZE * 2];  // client: the Sec-WebSocket-Accept of the key it sent
    char ginsfsm_user_agent;    // True when user-agent is ginsfsm
                                // When user is a browser, it'll be sockjs.
                                // when user is not browser, at the moment,
                                // we only recognize ginsfsm websocket.
} PRIVATE_DATA;





            /***************************
             *      Framework Methods
             ***************************/




/***************************************************************************
 *      Framework Method create
 ***************************************************************************/
PRIVATE void mt_create(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->iamServer = gobj_read_bool_attr(gobj, "iamServer");

    priv->timer = gobj_create_pure_child(gobj_name(gobj), C_TIMER, 0, gobj);

    priv->parsing_request = ghttp_parser_create(
        gobj,
        HTTP_REQUEST,   // http_parser_type
        NULL,           // on_header_event
        NULL,           // on_body_event
        NULL,           // on_message_event
        !gobj_is_service(gobj) // TRUE use gobj_send_event(), FALSE: use gobj_publish_event()
    );

    priv->parsing_response = ghttp_parser_create(
        gobj,
        HTTP_RESPONSE,  // http_parser_type
        NULL,           // on_header_event
        NULL,           // on_body_event
        NULL,           // on_message_event ==> publish the full message in a gbuffer
        !gobj_is_service(gobj) // TRUE use gobj_send_event(), FALSE: use gobj_publish_event()
    );


    // The maximum size of a frame header is 14 bytes.
    priv->istream_frame = istream_create(gobj, 14, 14);
    if(!priv->istream_frame) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "istream_create() FAILED",
            NULL
        );
        return;
    }

    /*
     *  CHILD subscription model
     */
    hgobj subscriber = (hgobj)gobj_read_pointer_attr(gobj, "subscriber");
    if(!subscriber) {
        subscriber = gobj_parent(gobj);
    }
    gobj_subscribe_event(gobj, NULL, NULL, subscriber);

    /*
     *  Do copy of heavy-used parameters, for quick access.
     *  HACK The writable attributes must be repeated in mt_writing method.
     */
    SET_PRIV(pingT,                 gobj_read_integer_attr)
    SET_PRIV(timeout_handshake,     gobj_read_integer_attr)
    SET_PRIV(timeout_payload,       gobj_read_integer_attr)
    SET_PRIV(timeout_close,         gobj_read_integer_attr)
    SET_PRIV(max_payload_size,      gobj_read_integer_attr)
}

/***************************************************************************
 *      Framework Method writing
 ***************************************************************************/
PRIVATE void mt_writing(hgobj gobj, const char *path)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    IF_EQ_SET_PRIV(pingT,                   gobj_read_integer_attr)
    ELIF_EQ_SET_PRIV(timeout_handshake,     gobj_read_integer_attr)
    ELIF_EQ_SET_PRIV(timeout_payload,       gobj_read_integer_attr)
    ELIF_EQ_SET_PRIV(timeout_close,         gobj_read_integer_attr)
    ELIF_EQ_SET_PRIV(max_payload_size,      gobj_read_integer_attr)
    END_EQ_SET_PRIV()
}

/***************************************************************************
 *      Framework Method start
 *
 *      Start Point for external http server
 *      They must pass the `tcp0` with the connection done
 *      and the http `request`.
 ***************************************************************************/
PRIVATE int mt_start(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*
     *  The bottom must be a C_TCP (it has manual start/stop!).
     *  If it's a client then start to begin the connection.
     *  If it's a server, wait to give the connection done by C_TCP_S.
     */

    if(!priv->iamServer) {
        /*
         *  Client side
         */
        hgobj bottom_gobj = gobj_bottom_gobj(gobj);
        if(!bottom_gobj) {
            const char *url = gobj_read_str_attr(gobj, "url");
            if(empty_string(url)) {
                // HACK, legacy kw_connex
                json_t *kw_connex = gobj_read_json_attr(gobj, "kw_connex");
                url = kw_get_str(gobj, kw_connex, "url", "", 0);
                if(empty_string(url)) {
                    json_t *jn_urls = kw_get_list(gobj, kw_connex, "urls", 0, 0);
                    if(jn_urls) {
                        json_t *jn_url = json_array_get(jn_urls, 0);
                        url = json_string_value(jn_url);
                    }
                }
            }

            json_t *kw = json_pack("{s:s, s:s}",
                "cert_pem", gobj_read_str_attr(gobj, "cert_pem"), // TODO review
                "url", url
            );

#ifdef ESP_PLATFORM
            bottom_gobj = gobj_create_pure_child(gobj_name(gobj), C_ESP_TRANSPORT, kw, gobj);
#endif
#ifdef __linux__
            bottom_gobj = gobj_create_pure_child(gobj_name(gobj), C_TCP, kw, gobj);
#endif
            gobj_set_bottom_gobj(gobj, bottom_gobj);
        }

        gobj_start(bottom_gobj);
    }

    return 0;
}

/***************************************************************************
 *      Framework Method stop
 ***************************************************************************/
PRIVATE int mt_stop(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->connected) {
        if(!gobj_is_shutdowning()) {
            ws_close(gobj, STATUS_NORMAL, 0);
        }
    }
    clear_timeout(priv->timer);

    /*
     *  A server's transport runs only while a connection is accepted on it:
     *  stopping it idle logged "GObj NOT RUNNING" (C_IOGATE disable-channel)
     */
    hgobj gobj_bottom = gobj_bottom_gobj(gobj);
    if(gobj_bottom && gobj_is_running(gobj_bottom)) {
        gobj_stop(gobj_bottom);
    }

    return 0;
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->parsing_request) {
        ghttp_parser_destroy(priv->parsing_request);
        priv->parsing_request = 0;
    }
    if(priv->parsing_response) {
        ghttp_parser_destroy(priv->parsing_response);
        priv->parsing_response = 0;
    }
    if(priv->istream_frame) {
        istream_destroy(priv->istream_frame);
        priv->istream_frame = 0;
    }
    if(priv->istream_payload) {
        istream_destroy(priv->istream_payload);
        priv->istream_payload = 0;
    }
    if(priv->gbuf_message) {
        gbuffer_decref(priv->gbuf_message);
        priv->gbuf_message = 0;
    }
}




            /***************************
             *      Local Methods
             ***************************/




/***************************************************************************
 *  Start to wait frame header
 ***************************************************************************/
PRIVATE void start_wait_frame_header(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!gobj_is_running(gobj)) {
        return;
    }
    gobj_change_state(gobj, ST_WAIT_FRAME_HEADER);
    if(priv->pingT>0) {
        set_timeout(priv->timer, priv->pingT);
    }
    istream_reset_wr(priv->istream_frame);  // Reset buffer for next frame
    priv->frame_head.busy = FALSE;
    priv->frame_head.header_complete = FALSE;
}

/***************************************************************************
 *  What a connection leaves of a message: the fragments of a message begun,
 *  a payload half read. A connection starts and ends without them: up to
 *  7.30.15 a fragment begun stayed in the gobj, and the next peer of a
 *  static channel that sent a continuation got the bytes of the peer
 *  before it. (The frame header is reset by start_wait_frame_header() when
 *  the session begins.)
 ***************************************************************************/
PRIVATE void reset_message_state(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    GBUFFER_DECREF(priv->gbuf_message)
    memset(&priv->message_head, 0, sizeof(FRAME_HEAD));
    if(priv->istream_payload) {
        istream_destroy(priv->istream_payload);
        priv->istream_payload = 0;
    }
}

/***************************************************************************
 *  mask or unmask data: a xor of each byte with the byte of the key of its
 *  position, the first one being at `offset` of the payload.
 *  Eight bytes at a time: the key, from that position, twice in a word, and
 *  each word of the data read and written with memcpy(). The bytes of both
 *  are in the order of memory, so the xor is the same on any byte order.
 *  mask_key: 4 bytes
 *  data: data to mask/unmask.
 ***************************************************************************/
PRIVATE void mask(const char *mask_key, char *data, size_t len, size_t offset)
{
    unsigned char key8[8];
    uint64_t key, w;
    size_t i;

    for(i=0; i<8; i++) {
        key8[i] = (unsigned char)mask_key[(offset + i) % 4];
    }
    memcpy(&key, key8, 8);

    for(i=0; i + 8 <= len; i += 8) {
        memcpy(&w, data + i, 8);
        w ^= key;
        memcpy(data + i, &w, 8);
    }
    for(; i<len; i++) {
        data[i] ^= mask_key[(offset + i) % 4];
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int _add_frame_header(hgobj gobj, gbuffer_t *gbuf, char h_fin, char h_opcode, size_t ln)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    unsigned char byte1, byte2;

    if (h_fin) {
        byte1 = h_opcode | 0x80;
    } else {
        byte1 = h_opcode;
    }

    if (ln < 126) {
        byte2 = ln;
        if (!priv->iamServer) {
            byte2 |= 0x80;
        }
        gbuffer_append(gbuf, (char *)&byte1, 1);
        gbuffer_append(gbuf, (char *)&byte2, 1);

    } else if (ln <= 0xFFFF) {
        byte2 = 126;
        if (!priv->iamServer) {
            byte2 |= 0x80;
        }
        gbuffer_append(gbuf, (char *)&byte1, 1);
        gbuffer_append(gbuf, (char *)&byte2, 1);
        uint16_t u16 = htons((uint16_t)ln);
        gbuffer_append(gbuf, (char *)&u16, 2);

    } else if (ln <= 0xFFFFFFFF) {
        byte2 = 127;
        if (!priv->iamServer) {
            byte2 |= 0x80;
        }
        gbuffer_append(gbuf, (char *)&byte1, 1);
        gbuffer_append(gbuf, (char *)&byte2, 1);
        uint64_t u64 = htobe64((uint64_t)ln);
        gbuffer_append(gbuf, (char *)&u64, 8);

    } else {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "data TOO LONG",
            "ln",           "%d", ln,
            NULL
        );
        return -1;
    }

    return 0;
}

/***************************************************************************
 *  A random 32-bit value: the masking key of a frame, and the pieces of the
 *  Sec-WebSocket-Key of a client
 ***************************************************************************/
PRIVATE uint32_t dev_urandom(void)
{
    /*
     *  The masking key of a frame a client sends: RFC 6455 (5.3) asks for
     *  one that cannot be predicted, from a strong source of entropy. The
     *  kernel's generator (getrandom(), what /dev/urandom reads), a pool
     *  of keys at a time: one system call per 64 frames. Up to 7.27.7 it
     *  was rand() seeded with srand(time(0)) at every frame: every frame
     *  of the same second carried the same key, and the process's own
     *  rand() sequence was reset at every frame.
     */
    static uint32_t pool[64];
    static size_t pool_left = 0;
    static uint32_t fallback = 0;

    if(pool_left == 0) {
        size_t got = 0;
        while(got < sizeof(pool)) {
            ssize_t ret = getrandom((char *)pool + got, sizeof(pool) - got, 0);
            if(ret < 0 && errno == EINTR) {
                continue;
            }
            if(ret <= 0) {
                /*
                 *  errno is only the cause of a -1: a 0 sets none
                 */
                int last_errno = (ret < 0)? errno : 0;
                gobj_log_error(0, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_SYSTEM,
                    "msg",          "%s", "getrandom() FAILED: a masking key that can be predicted",
                    "ret",          "%d", (int)ret,
                    "got",          "%d", (int)got,
                    "errno",        "%d", last_errno,
                    "serrno",       "%s", last_errno? strerror(last_errno) : "no error, no bytes",
                    NULL
                );
                fallback = fallback*1664525u + 1013904223u + (uint32_t)time(0);
                return fallback;
            }
            got += (size_t)ret;     // a short read is no failure: read the rest
        }
        pool_left = sizeof(pool)/sizeof(pool[0]);
    }
    return pool[--pool_left];
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int _write_control_frame(hgobj gobj, char h_fin, char h_opcode, char *data, size_t ln)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    gbuffer_t *gbuf;

    gbuf = gbuffer_create(
        14+ln,
        14+ln
        // TODO ??? h_opcode==OPCODE_TEXT_FRAME?codec_utf_8:codec_binary
    );
    if(!gbuf) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "gbuffer_create() FAILED",
            NULL
        );
        return -1;
    }
    _add_frame_header(gobj, gbuf, h_fin, h_opcode, ln);

    if (!priv->iamServer) {
        uint32_t mask_key = dev_urandom();
        gbuffer_append(gbuf, (char *)&mask_key, 4);
        if(ln) {
            mask((char *)&mask_key, data, ln, 0);
        }
    }

    if(ln) {
        gbuffer_append(gbuf, data, ln);
    }

    json_t *kw = json_pack("{s:I}",
        "gbuffer", (json_int_t)(uintptr_t)gbuf
    );
    if(h_opcode == OPCODE_CONTROL_CLOSE) {
        //TODO NOOOO disconnect_on_last_transmit
        //json_object_set_new(kw, "disconnect_on_last_transmit", json_true());
    }
    gobj_send_event(gobj_bottom_gobj(gobj), EV_TX_DATA, kw, gobj);

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void send_close_frame(hgobj gobj, int status, const char *reason)
{
    uint32_t status_code;

    status_code = status;
    if(status_code < STATUS_NORMAL || status_code >= STATUS_MAXIMUM) {
        status_code = STATUS_NORMAL;
    }
    status_code = htons(status_code);
    _write_control_frame(gobj, TRUE, OPCODE_CONTROL_CLOSE, (char *)&status_code, 2);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void ws_close(hgobj gobj, int code, const char *reason)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    // Change firstly for avoid new messages from client
    gobj_change_state(gobj, ST_DISCONNECTED);

    /*
     *  WARNING: feedback, retroalimentación
     *  Set timer close before send drop, could be event disconnect come immediately
     */
    set_timeout(priv->timer, priv->timeout_close);

    if(!priv->close_frame_sent) {
        priv->close_frame_sent = TRUE;
        send_close_frame(gobj, code, reason);
    }

    if(priv->iamServer) {
        hgobj tcp0 = gobj_bottom_gobj(gobj);
        if(gobj_is_running(tcp0)) {
            // Our Close frame, and what was sent before it, must arrive
            gobj_send_event(tcp0, EV_DROP, json_pack("{s:b}", "after_tx", 1), gobj);
        }
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void ping(hgobj gobj)
{
    _write_control_frame(gobj, TRUE, OPCODE_CONTROL_PING, 0, 0);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void pong(hgobj gobj, char *bf, size_t ln)
{
    _write_control_frame(gobj, TRUE, OPCODE_CONTROL_PONG, bf, ln);
}

/***************************************************************************
 *  Reset variables for a new read.
 ***************************************************************************/
PRIVATE int framehead_prepare_new_frame(FRAME_HEAD *frame)
{
    /*
     *  state of frame
     */
    frame->busy = 1;    //in half of header
    frame->header_complete = 0; // Set True when header is completed

    /*
     *  must do
     */
    frame->must_read_2_extended_payload_length = 0;
    frame->must_read_8_extended_payload_length = 0;
    frame->must_read_masking_key = 0;
    frame->must_read_payload_data = 0;

    /*
     *  information of frame
     */
    memset(frame->masking_key, 0, sizeof(frame->masking_key));
    frame->frame_length = 0;

    return 0;
}

/***************************************************************************
 *  Decode the two bytes head.
 ***************************************************************************/
PRIVATE int decode_head(FRAME_HEAD *frame, char *data)
{
    unsigned char byte1, byte2;

    byte1 = *(data+0);
    byte2 = *(data+1);

    /*
     *  decod byte1
     */
    frame->h_fin = byte1 & 0x80;
    frame->h_reserved_bits = byte1 & 0x70;
    frame->h_opcode = byte1 & 0x0f;

    /*
     *  decod byte2
     */
    frame->h_mask = byte2 & 0x80;
    frame->h_payload_len = byte2 & 0x7f;

    /*
     *  analize
     */

    if (frame->h_mask) {
        /*
         *  must read 4 bytes of masking key
         */
        frame->must_read_masking_key = TRUE;
    }

    int ln = frame->h_payload_len;
    if (ln == 0) {
        /*
         * no data to read
         */
    } else {
        frame->must_read_payload_data = TRUE;
        if (ln < 126) {
            /*
             *  Got all we need to read data
             */
            frame->frame_length = frame->h_payload_len;
        } else if(ln == 126) {
            /*
             *  must read 2 bytes of extended payload length
             */
            frame->must_read_2_extended_payload_length = TRUE;
        } else {/* ln == 127 */
            /*
             *  must read 8 bytes of extended payload length
             */
            frame->must_read_8_extended_payload_length = TRUE;
        }
    }

    return 0;
}

/***************************************************************************
 *  Consume input data to get and analyze the frame header.
 *  Return the consumed size.
 ***************************************************************************/
PRIVATE int framehead_consume(FRAME_HEAD *frame, istream_h istream, char *bf, size_t len)
{
    int total_consumed = 0;
    int consumed;
    char *data;

    /*
     *
     */
    if (!frame->busy) {
        /*
         * waiting the first two byte's head
         */
        istream_read_until_num_bytes(istream, 2, 0); // idempotent
        consumed = istream_consume(istream, bf, len);
        total_consumed += consumed;
        bf += consumed;
        len -= consumed;
        if(!istream_is_completed(istream)) {
            return total_consumed;  // wait more data
        }

        /*
         *  we've got enough data! Start a new frame
         */
        framehead_prepare_new_frame(frame);  // `busy` flag is set.
        data = istream_extract_matched_data(istream, 0);
        decode_head(frame, data);
    }

    /*
     *  processing extended header
     */
    if (frame->must_read_2_extended_payload_length) {
        istream_read_until_num_bytes(istream, 2, 0);  // idempotent
        consumed = istream_consume(istream, bf, len);
        total_consumed += consumed;
        bf += consumed;
        len -= consumed;
        if(!istream_is_completed(istream)) {
            return total_consumed;  // wait more data
        }

        /*
         *  Read 2 bytes of extended payload length
         */
        data = istream_extract_matched_data(istream, 0);
        uint16_t word;
        memcpy((char *)&word, data, 2);
        frame->frame_length = ntohs(word);
        frame->must_read_2_extended_payload_length = FALSE;
    }

    if (frame->must_read_8_extended_payload_length) {
        istream_read_until_num_bytes(istream, 8, 0);  // idempotent
        consumed = istream_consume(istream, bf, len);
        total_consumed += consumed;
        bf += consumed;
        len -= consumed;
        if(!istream_is_completed(istream)) {
            return total_consumed;  // wait more data
        }

        /*
         *  Read 8 bytes of extended payload length
         */
        data = istream_extract_matched_data(istream, 0);
        uint64_t ddword;
        memcpy((char *)&ddword, data, 8);
        frame->frame_length = be64toh(ddword);
        frame->must_read_8_extended_payload_length = FALSE;
    }

    if (frame->must_read_masking_key) {
        istream_read_until_num_bytes(istream, 4, 0);  // idempotent
        consumed = istream_consume(istream, bf, len);
        total_consumed += consumed;
        bf += consumed;
        len -= consumed;
        if(!istream_is_completed(istream)) {
            return total_consumed;  // wait more data
        }

        /*
         *  Read 4 bytes of masking key
         */
        data = istream_extract_matched_data(istream, 0);
        memcpy(frame->masking_key, data, 4);
        frame->must_read_masking_key = FALSE;
    }

    frame->header_complete = TRUE;
    return total_consumed;
}

/***************************************************************************
 *  Unmask data, in place: the payload is in `gbuf` already, contiguous.
 *  Return the same gbuf (owned), its bytes unmasked.
 ***************************************************************************/
PRIVATE gbuffer_t * unmask_data(hgobj gobj, gbuffer_t *gbuf, uint8_t *h_mask)
{
    size_t ln = gbuffer_leftbytes(gbuf);
    if(ln > 0) {
        mask((const char *)h_mask, gbuffer_cur_rd_pointer(gbuf), ln, 0);
    }
    return gbuf;
}

/***************************************************************************
 *  A frame the peer must not send, and the connection is closed for it:
 *  ONE warning, and the first bytes of its payload in a trace dump
 ***************************************************************************/
PRIVATE void log_bad_frame(hgobj gobj, const char *msg, gbuffer_t *payload)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    FRAME_HEAD *frame_head = &priv->frame_head;

    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PROTOCOL,
        "msg",          "%s", msg,
        "opcode",       "%d", (int)frame_head->h_opcode,
        "fin",          "%d", frame_head->h_fin? 1 : 0,
        "rsv",          "%d", (int)(frame_head->h_reserved_bits >> 4),
        "frame_length", "%lu", (unsigned long)frame_head->frame_length,
        "peername",     "%s", gobj_read_str_attr(gobj, "peername"),
        "sockname",     "%s", gobj_read_str_attr(gobj, "sockname"),
        NULL
    );
    if(payload && gbuffer_leftbytes(payload) > 0) {
        gobj_trace_dump(
            gobj,
            gbuffer_cur_rd_pointer(payload),
            MIN(gbuffer_leftbytes(payload), MAX_LOG_DUMP_SIZE),
            "%s", msg
        );
    }
}

/***************************************************************************
 *  Check utf8
 ***************************************************************************/
PRIVATE BOOL check_utf8(gbuffer_t *gbuf)
{
    // Available in jannson library
    extern int utf8_check_string(const char *string, size_t length);
    size_t length = gbuffer_leftbytes(gbuf);
    const char *string = gbuffer_cur_rd_pointer(gbuf);

    return utf8_check_string(string, length);
}

/***************************************************************************
 *  A frame of a fragmented message joins the frames before it.
 *  `fragment` is owned. Return 0, or -1 when the message does not fit in a
 *  gbuffer (the max block of the yuno, less one byte): ONE warning, the
 *  message is dropped and the connection closed with 1009.
 *  Up to 7.33.0 the append was not checked: each frame past the max wrote
 *  three errors with a stack, and the final one published the message cut
 *  at the max as if it were whole.
 ***************************************************************************/
PRIVATE int append_fragment(hgobj gobj, gbuffer_t *fragment)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    size_t max_message = gbmem_get_maximum_block() - 1;
    size_t have = gbuffer_leftbytes(priv->gbuf_message);
    size_t more = gbuffer_leftbytes(fragment);

    if(have > max_message || more > max_message - have) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", "Websocket fragmented message bigger than the max message, connection closed",
            "peername",     "%s", gobj_read_str_attr(gobj, "peername"),
            "sockname",     "%s", gobj_read_str_attr(gobj, "sockname"),
            "message_length", "%lu", (unsigned long)have,
            "frame_length", "%lu", (unsigned long)more,
            "max_message",  "%lu", (unsigned long)max_message,
            NULL
        );
        gbuffer_decref(fragment);
        reset_message_state(gobj);
        ws_close(gobj, STATUS_MESSAGE_TOO_BIG, "");
        return -1;
    }

    if(more > 0 && gbuffer_append_gbuf(priv->gbuf_message, fragment) < 0) {
        // Error already logged: no memory to grow the message
        gbuffer_decref(fragment);
        reset_message_state(gobj);
        ws_close(gobj, STATUS_MESSAGE_TOO_BIG, "");
        return -1;
    }
    gbuffer_decref(fragment);
    return 0;
}

/***************************************************************************
 *  Process the completed frame
 ***************************************************************************/
PRIVATE int frame_completed(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    FRAME_HEAD *frame_head = &priv->frame_head;
    int ret = 0;
    gbuffer_t *unmasked = 0;

    if (frame_head->frame_length) {
        unmasked = istream_pop_gbuffer(priv->istream_payload);
        istream_destroy(priv->istream_payload);
        priv->istream_payload = 0;

        size_t ln = gbuffer_leftbytes(unmasked);
        if(ln != frame_head->frame_length) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "BAD message LENGTH",
                "frame_length", "%d", frame_head->frame_length,
                "ln",           "%d", ln,
                NULL
            );
        }

        if (frame_head->h_mask) {
            unmasked = unmask_data(
                gobj,
                unmasked,
                frame_head->masking_key
            );
        }
    }

    if (frame_head->h_fin) {
        /*------------------------------*
         *          Final
         *------------------------------*/
        int operation;

        /*------------------------------*
         *  Get data
         *------------------------------*/
        operation = frame_head->h_opcode;

        if(operation == OPCODE_CONTINUATION_FRAME) {
            /*---------------------------*
             *  End of Fragmented data
             *---------------------------*/
            if (!priv->gbuf_message) {
                log_bad_frame(gobj, "Websocket continuation frame with no message begun, connection closed", unmasked);
                if(unmasked) {
                    gbuffer_decref(unmasked);
                    unmasked = 0;
                }
                ws_close(gobj, STATUS_PROTOCOL_ERROR, 0);
                return -1;
            }
            operation = priv->message_head.h_opcode;
            memset(&priv->message_head, 0, sizeof(FRAME_HEAD));
            if(unmasked) {
                if(append_fragment(gobj, unmasked) < 0) {
                    // Warning already logged, connection closed
                    return -1;
                }
                unmasked = 0;
            }
            unmasked = priv->gbuf_message;
            priv->gbuf_message = 0;

        } else {
            /*-------------------------------*
             *  End of NOT Fragmented data
             *-------------------------------*/
            if(operation <= OPCODE_BINARY_FRAME) {
                if (priv->gbuf_message) {
                    /*
                    *  We cannot have data of previous fragmented data
                    */
                    log_bad_frame(gobj, "Websocket data frame inside a fragmented message, connection closed", unmasked);
                    if(unmasked) {
                        gbuffer_decref(unmasked);
                        unmasked = 0;
                    }
                    ws_close(gobj, STATUS_PROTOCOL_ERROR, 0);
                    return -1;
                }
            }

            if(!unmasked) {
                unmasked = gbuffer_create(0,0);
                if(!unmasked) {
                    gobj_log_error(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_INTERNAL,
                        "msg",          "%s", "gbuffer_create() FAILED",
                        NULL
                    );
                    ws_close(gobj, STATUS_PROTOCOL_ERROR, 0);
                    return -1;
                }
            }
        }

        /*------------------------------*
         *  Check rsv
         *------------------------------*/
        int rsv;
        rsv = frame_head->h_reserved_bits;
        if(rsv) {
            /*
             *  If there is no extensions, break the connection
             */
            log_bad_frame(gobj, "Websocket frame with RSV bits and no extension, connection closed", unmasked);
            if(unmasked) {
                gbuffer_decref(unmasked);
                unmasked = 0;
            }
            ws_close(gobj, STATUS_PROTOCOL_ERROR, 0);
            return 0;
        }

        /*------------------------------*
         *  Exec opcode
         *------------------------------*/
        switch(operation) {
            case OPCODE_TEXT_FRAME:
                {
                    /*
                     *  Check valid utf-8
                     */
                    if(!check_utf8(unmasked)) {
                        log_bad_frame(gobj, "Websocket text frame not utf-8, connection closed", unmasked);
                        if(unmasked) {
                            gbuffer_decref(unmasked);
                            unmasked = 0;
                        }
                        ws_close(gobj, STATUS_INVALID_PAYLOAD, 0);
                        return -1;
                    }
                    json_t *kw = json_pack("{s:I}",
                        "gbuffer", (json_int_t)(uintptr_t)unmasked
                    );
                    gbuffer_reset_rd(unmasked);

                    ret = gobj_publish_event(gobj, EV_ON_MESSAGE, kw);

                    unmasked = 0;
                }
                break;

            case OPCODE_BINARY_FRAME:
                {
                    json_t *kw = json_pack("{s:I}",
                        "gbuffer", (json_int_t)(uintptr_t)unmasked
                    );
                    gbuffer_reset_rd(unmasked);

                    ret = gobj_publish_event(gobj, EV_ON_MESSAGE, kw);

                    unmasked = 0;
                }
                break;

            case OPCODE_CONTROL_CLOSE:
                {
                    /*
                     *  The peer's code and reason are the only record of
                     *  WHY it ended the session: without them this side
                     *  logs no more than its own drop ("Local dropping").
                     */
                    int close_code = 0;
                    int peer_code = 0;
                    char reason[128] = {0};   // a Close carries 123 bytes of reason at most
                    BOOL bad_frame = FALSE;
                    if(frame_head->frame_length==0) {
                        close_code = STATUS_NORMAL;
                        peer_code = STATUS_STATUS_NOT_AVAILABLE;    // a Close with no code
                    } else if (frame_head->frame_length<2) {
                        close_code = STATUS_PROTOCOL_ERROR;
                        bad_frame = TRUE;
                    } else if (frame_head->frame_length>=126) {
                        close_code = STATUS_PROTOCOL_ERROR;
                        bad_frame = TRUE;
                    } else {
                        close_code = STATUS_NORMAL;

                        char *p = gbuffer_get(unmasked, 2);

                        close_code = ntohs(*((uint16_t*)p));
                        peer_code = close_code;
                        if(!((close_code>=STATUS_NORMAL &&
                                close_code<=STATUS_UNSUPPORTED_DATA_TYPE) ||
                             (close_code>=STATUS_INVALID_PAYLOAD &&
                                close_code<=STATUS_UNEXPECTED_CONDITION) ||
                             (close_code>=3000 &&
                                close_code<5000))) {
                            close_code = STATUS_PROTOCOL_ERROR;
                            bad_frame = TRUE;
                        }
                        if(!check_utf8(unmasked)) {
                            close_code = STATUS_INVALID_PAYLOAD;
                            bad_frame = TRUE;
                        } else {
                            size_t ln = gbuffer_leftbytes(unmasked);
                            if(ln >= sizeof(reason)) {
                                ln = sizeof(reason) - 1;
                            }
                            if(ln > 0) {
                                memcpy(reason, gbuffer_cur_rd_pointer(unmasked), ln);
                            }
                        }
                    }

                    if(bad_frame) {
                        gobj_log_warning(gobj, 0,
                            "function",     "%s", __FUNCTION__,
                            "msgset",       "%s", MSGSET_PROTOCOL,
                            "msg",          "%s", "Websocket BAD Close frame",
                            "frame_length", "%lu", (unsigned long)frame_head->frame_length,
                            "peer_code",    "%d", peer_code,
                            "close_code",   "%d", close_code,
                            "peername",     "%s", gobj_read_str_attr(gobj, "peername"),
                            "sockname",     "%s", gobj_read_str_attr(gobj, "sockname"),
                            NULL
                        );
                        if(unmasked) {
                            gbuffer_reset_rd(unmasked);
                            size_t ln = gbuffer_leftbytes(unmasked);
                            gobj_trace_dump(
                                gobj,
                                gbuffer_cur_rd_pointer(unmasked),
                                MIN(ln, MAX_LOG_DUMP_SIZE),
                                "Websocket BAD Close frame"
                            );
                        }
                    } else {
                        gobj_log_info(gobj, 0,
                            "function",     "%s", __FUNCTION__,
                            "msgset",       "%s", MSGSET_CONNECT_DISCONNECT,
                            "msg",          "%s", "Websocket Close received",
                            "close_code",   "%d", peer_code,
                            "reason",       "%s", reason,
                            "peername",     "%s", gobj_read_str_attr(gobj, "peername"),
                            "sockname",     "%s", gobj_read_str_attr(gobj, "sockname"),
                            NULL
                        );
                    }

                    if(unmasked) {
                        gbuffer_decref(unmasked);
                        unmasked = 0;
                    }
                    ws_close(gobj, close_code, 0);
                }
                return 0;

            case OPCODE_CONTROL_PING:
                if(frame_head->frame_length >= 126) {
                    log_bad_frame(gobj, "Websocket control frame of 126 bytes or more, connection closed", unmasked);
                    if(unmasked) {
                        gbuffer_decref(unmasked);
                        unmasked = 0;
                    }
                    ws_close(gobj, STATUS_PROTOCOL_ERROR, 0);
                    return 0;
                } else {
                    size_t ln = gbuffer_leftbytes(unmasked);
                    char *p=0;
                    if(ln) {
                        p = gbuffer_get(unmasked, ln);
                    }
                    pong(gobj, p, ln);
                    gbuffer_decref(unmasked);
                    unmasked = 0;
                }
                break;

            case OPCODE_CONTROL_PONG:
                if(unmasked) {
                    gbuffer_decref(unmasked);
                    unmasked = 0;
                }
                // Must start inactivity time here?
                break;

            default:
                if(unmasked) {
                    gbuffer_decref(unmasked);
                    unmasked = 0;
                }
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_PROTOCOL,
                    "msg",          "%s", "Websocket BAD OPCODE",
                    "opcode",       "%d", operation,
                    NULL
                );
                ws_close(gobj, STATUS_PROTOCOL_ERROR, 0);
                return -1;
        }

    } else {
        /*------------------------------*
         *          NO Final
         *------------------------------*/
        /*--------------------------------*
         *  Message with several frames
         *--------------------------------*/

        /*-------------------------------------------*
         *  control message MUST NOT be fragmented.
         *-------------------------------------------*/
        if (frame_head->h_opcode > OPCODE_BINARY_FRAME) {
            log_bad_frame(gobj, "Websocket control frame fragmented, connection closed", unmasked);
            if(unmasked) {
                gbuffer_decref(unmasked);
                unmasked = 0;
            }
            ws_close(gobj, STATUS_PROTOCOL_ERROR, 0);
            return -1;
        }

        /*-------------------------------------------*
         *  No extension is agreed: no RSV bit, in
         *  any frame (up to 7.30.15 only a final
         *  frame was looked at)
         *-------------------------------------------*/
        if (frame_head->h_reserved_bits) {
            log_bad_frame(gobj, "Websocket frame with RSV bits and no extension, connection closed", unmasked);
            if(unmasked) {
                gbuffer_decref(unmasked);
                unmasked = 0;
            }
            ws_close(gobj, STATUS_PROTOCOL_ERROR, 0);
            return -1;
        }

        if(!priv->gbuf_message) {
            /*------------------------------*
             *      First frame
             *------------------------------*/
            if(frame_head->h_opcode == OPCODE_CONTINUATION_FRAME) {
                /*
                 *  The first fragmented frame must be a valid opcode.
                 */
                log_bad_frame(gobj, "Websocket continuation frame with no message begun, connection closed", unmasked);
                if(unmasked) {
                    gbuffer_decref(unmasked);
                    unmasked = 0;
                }
                ws_close(gobj, STATUS_PROTOCOL_ERROR, 0);
                return -1;
            }
            memcpy(&priv->message_head, frame_head, sizeof(FRAME_HEAD));
            priv->gbuf_message = gbuffer_create(
                4*1024,
                gbmem_get_maximum_block()
            );
            if(!priv->gbuf_message) {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_INTERNAL,
                    "msg",          "%s", "gbuffer_create() FAILED",
                    NULL
                );
                if(unmasked) {
                    gbuffer_decref(unmasked);
                    unmasked = 0;
                }
                ws_close(gobj, STATUS_MESSAGE_TOO_BIG, "");
                return -1;
            }
        } else {
            /*------------------------------*
             *      Next frame
             *------------------------------*/
            if(frame_head->h_opcode != OPCODE_CONTINUATION_FRAME) {
                /*
                 *  Next frames must be OPCODE_CONTINUATION_FRAME
                 */
                log_bad_frame(gobj, "Websocket data frame inside a fragmented message, connection closed", unmasked);
                if(unmasked) {
                    gbuffer_decref(unmasked);
                    unmasked = 0;
                }
                ws_close(gobj, STATUS_PROTOCOL_ERROR, 0);
                return -1;
            }
        }

        if(unmasked) {
            if(append_fragment(gobj, unmasked) < 0) {
                // Warning already logged, connection closed
                return -1;
            }
            unmasked = 0;
        }
    }

    /*
     *  Check the state, now, with liburing the EV_DISCONNECTED can be inside this function
     */
    if(gobj_current_state(gobj) != ST_DISCONNECTED) {
        start_wait_frame_header(gobj);
    }

    return ret;
}

/***************************************************************************
 *  The bytes of this read that are payload of the frame being read go to
 *  it. Return what frame_completed() returns when they end the frame,
 *  else 0 (the payload timeout is armed again).
 ***************************************************************************/
PRIVATE int consume_payload(hgobj gobj, gbuffer_t *gbuf)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int ret = 0;

    clear_timeout(priv->timer);

    size_t bf_len = gbuffer_leftbytes(gbuf);
    char *bf = gbuffer_cur_rd_pointer(gbuf);

    size_t consumed = istream_consume(priv->istream_payload, bf, bf_len);
    if(consumed > 0) {
        gbuffer_get(gbuf, consumed);  // take out the bytes consumed
    }
    if(istream_is_completed(priv->istream_payload)) {
        ret = frame_completed(gobj);
    } else {
        set_timeout(priv->timer, priv->timeout_payload);
    }
    return ret;
}

/***************************************************************************
 *  `in` in base64 into `out`, with its NUL: 0, or -1 (logged), with `out`
 *  empty, when it does not fit
 ***************************************************************************/
PRIVATE int bin_to_base64_str(hgobj gobj, const uint8_t *in, size_t in_len, char *out, size_t out_size)
{
    if(out_size > 0) {
        *out = 0;
    }

    gbuffer_t *gbuf = gbuffer_binary_to_base64((const char *)in, in_len);
    if(!gbuf) {
        // Error already logged
        return -1;
    }

    size_t len = gbuffer_leftbytes(gbuf);
    if(len + 1 > out_size) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "base64 does not fit in its buffer",
            "len",          "%d", (int)len,
            "out_size",     "%d", (int)out_size,
            NULL
        );
        gbuffer_decref(gbuf);
        return -1;
    }
    memcpy(out, gbuffer_cur_rd_pointer(gbuf), len);
    out[len] = 0;

    gbuffer_decref(gbuf);
    return 0;
}

/***************************************************************************
 *  The Sec-WebSocket-Accept of a Sec-WebSocket-Key (RFC 6455 4.2.2): the
 *  SHA-1 of the key and the GUID, in base64. 0, or -1 (logged), with
 *  `accept` empty.
 ***************************************************************************/
PRIVATE int accept_of_key(hgobj gobj, const char *key, char *accept, size_t size)
{
    static const char *magic = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    char concat[100];
    uint8_t sha1mac[SHA1_DIGEST_SIZE];

    snprintf(concat, sizeof(concat), "%s%s", key, magic);
    sha1_digest(concat, strlen(concat), sha1mac);
    return bin_to_base64_str(gobj, sha1mac, sizeof(sha1mac), accept, size);
}

/***************************************************************************
 *  Send a http message
 ***************************************************************************/
PRIVATE int send_http_message(hgobj gobj, const char *http_message)
{
    gbuffer_t *gbuf = gbuffer_create(256, 4*1024);
    if(!gbuf) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "gbuffer_create() FAILED",
            NULL
        );
        return -1;
    }
    gbuffer_append(gbuf, (char *)http_message, strlen(http_message));

    json_t *kw = json_pack("{s:I}",
        "gbuffer", (json_int_t)(uintptr_t)gbuf
    );
    return gobj_send_event(gobj_bottom_gobj(gobj), EV_TX_DATA, kw, gobj);
}

/***************************************************************************
 *  Send a http message with format
 ***************************************************************************/
PRIVATE int send_http_message2(hgobj gobj, const char *format, ...)
{
    va_list ap;

    gbuffer_t *gbuf = gbuffer_create(256, 4*1024);
    if(!gbuf) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "gbuffer_create() FAILED",
            NULL
        );
        return -1;
    }
    va_start(ap, format);
    gbuffer_vprintf(gbuf, format, ap);
    va_end(ap);

    json_t *kw = json_pack("{s:I}",
        "gbuffer", (json_int_t)(uintptr_t)gbuf
    );
    return gobj_send_event(gobj_bottom_gobj(gobj), EV_TX_DATA, kw, gobj);
}

/***************************************************************************
 *  The 16 bytes of a Sec-WebSocket-Key: random (RFC 6455 4.1), from the
 *  generator of the masking keys. Up to 7.30.14 they were the clock in hex.
 ***************************************************************************/
PRIVATE void get_random_key(unsigned char bf[16])
{
    for(int i = 0; i < 4; i++) {
        uint32_t r = dev_urandom();
        memcpy(bf + i*4, &r, sizeof(r));
    }
}

/***************************************************************************
 *  The parts of an url that the request says, in the url itself: its host
 *  with its port, and its path with its query. The fragment is not for the
 *  server. A part that is not there has a length of 0.
 ***************************************************************************/
PRIVATE void parts_of_url(
    const char *url,
    const char **host,
    int *host_len,
    const char **resource,
    int *resource_len
)
{
    *host = *resource = "";
    *host_len = *resource_len = 0;
    const char *p = url? strstr(url, "://") : NULL;
    if(!p) {
        return;
    }
    p += strlen("://");
    *host = p;
    *host_len = (int)strcspn(p, "/?#");
    *resource = p + *host_len;
    *resource_len = (int)strcspn(*resource, "#");
}

/***************************************************************************
 *  Send a request to upgrade to websocket
 ***************************************************************************/
PRIVATE BOOL do_request(
    hgobj gobj,
    const char *peername,
    const char *sockname,
    const char *resource,
    json_t *options)
{
    gbuffer_t *gbuf;
    unsigned char uuid[16];
    char key_b64[40];

    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    get_random_key(uuid);
    bin_to_base64_str(gobj, uuid, sizeof(uuid), key_b64, sizeof(key_b64));
    accept_of_key(gobj, key_b64, priv->accept_due, sizeof(priv->accept_due));

    gbuf = gbuffer_create(256, 4*1024);
    if(!gbuf) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "gbuffer_create() FAILED",
            NULL
        );
        return FALSE;
    }
    /*
     *  The Host is the one of the url: a web server with more than one site in
     *  an address chooses by it, and the address of the peer names none
     */
    const char *url_host;
    const char *url_resource;
    int url_host_len;
    int url_resource_len;
    hgobj transport = gobj_bottom_gobj(gobj);
    parts_of_url(
        gobj_has_attr(transport, "url")? gobj_read_str_attr(transport, "url") : "",
        &url_host, &url_host_len, &url_resource, &url_resource_len
    );
    if(url_resource_len > 0 && (empty_string(resource) || strcmp(resource, "/")==0)) {
        gbuffer_printf(gbuf, "GET %s%.*s HTTP/1.1\r\n", *url_resource=='/'? "" : "/", url_resource_len, url_resource);
    } else {
        gbuffer_printf(gbuf, "GET %s HTTP/1.1\r\n", empty_string(resource)? "/" : resource);
    }
    gbuffer_printf(gbuf, "User-Agent: yuneta-%s\r\n",  YUNETA_VERSION);
    gbuffer_printf(gbuf, "Upgrade: websocket\r\n");
    gbuffer_printf(gbuf, "Connection: Upgrade\r\n");
    if(url_host_len > 0) {
        gbuffer_printf(gbuf, "Host: %.*s\r\n", url_host_len, url_host);
    } else {
        gbuffer_printf(gbuf, "Host: %s\r\n", peername);
    }
    gbuffer_printf(gbuf, "Origin: %s\r\n", sockname);

    gbuffer_printf(gbuf, "Sec-WebSocket-Key: %s\r\n", key_b64);
    gbuffer_printf(gbuf, "Sec-WebSocket-Version: %d\r\n", 13);

//     if "header" in options:
//         headers.extend(options["header"])
//
    gbuffer_printf(gbuf, "\r\n");

    json_t *kw = json_pack("{s:I}",
        "gbuffer", (json_int_t)(uintptr_t)gbuf
    );
    gobj_send_event(gobj_bottom_gobj(gobj), EV_TX_DATA, kw, gobj);
    return TRUE;
}

/***************************************************************************
 *  RFC 6455 4.2.2: a server answers ONE of the subprotocols offered, or none.
 *  Nobody validates them yet, so it is the first one offered. One that is no
 *  token, or does not fit, is refused whole: a value cut would be a value
 *  the client never offered, and it would fail the connection.
 ***************************************************************************/
PRIVATE BOOL select_subprotocol(hgobj gobj, const char *offered, char *selected, size_t size)
{
    static const char tchar[] =
        "!#$%&'*+-.^_`|~0123456789"
        "abcdefghijklmnopqrstuvwxyz"
        "ABCDEFGHIJKLMNOPQRSTUVWXYZ";

    const char *p = offered + strspn(offered, ", \t");
    size_t len = strcspn(p, ",");
    while(len > 0 && (p[len-1] == ' ' || p[len-1] == '\t')) {
        len--;
    }
    if(len == 0) {
        return FALSE;
    }

    if(len >= size || strspn(p, tchar) < len) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", "A subprotocol offered is no token, or too long: none selected",
            "length",       "%d", (int)len,
            "offered",      "%.64s", offered,
            NULL
        );
        return FALSE;
    }

    memcpy(selected, p, len);
    selected[len] = 0;
    return TRUE;
}

/***************************************************************************
 *  Got the request: analyze it and send the response.
 *  TODO why don't return a negative error internal code?
 *      So the caller can log the reason
 ***************************************************************************/
PRIVATE BOOL do_response(hgobj gobj, GHTTP_PARSER *request)
{
    /*
     * Websocket only supports GET method
     */
    if (llhttp_get_method(&request->llhttp) != HTTP_GET) {
        const char *data =
            "HTTP/1.1 405 Method Not Allowed\r\n"
            "Allow: GET\r\n"
            "Connection: Close\r\n"
            "\r\n";
        send_http_message(gobj, data);
        return FALSE;
    }

//     if hasattr(self.request, 'environ'):
//         environ = self.request.environEV_SET_TIMER
//     else:
//         environ = build_environment(self.request, '', '', '')
//
//     user_agent = environ.get("HTTP_USER_AGENT", "").lower()
//     ln = len("ginsfsm")
//     if len(user_agent) >= ln:
//         if user_agent[0:ln] == "ginsfsm":
//             self.ginsfsm_user_agent = True
//
    /*
     *  Upgrade header should be present and should be equal to WebSocket
     */
    const char *upgrade = kw_get_str(gobj, request->jn_headers, "UPGRADE", 0, 0);
    if(!upgrade || strcasecmp(upgrade, "websocket")!=0) {
        const char *data =
            "HTTP/1.1 400 Bad Request\r\n"
            "Connection: Close\r\n"
            "\r\n"
            "Can \"Upgrade\" only to \"WebSocket\".";
        send_http_message(gobj, data);
        return FALSE;
    }

    /*
     *  Connection header should be upgrade.
     *  Some proxy servers/load balancers
     *  might mess with it.
     */

//     connection = list(
//         map(
//             lambda s: s.strip().lower(),
//             environ.get("HTTP_CONNECTION", "").split(",")
//         )
//     )
//     if "upgrade" not in connection:

    const char *connection = kw_get_str(gobj, request->jn_headers, "CONNECTION", 0, 0);
    if(!connection || !strcasestr(connection, "upgrade")) {    // a token: no case (RFC 7230)
        const char *data =
            "HTTP/1.1 400 Bad Request\r\n"
            "Connection: Close\r\n"
            "\r\n"
            "\"Connection\" must be \"Upgrade\".";
        send_http_message(gobj, data);
        return FALSE;
    }

    /*
     *  The difference between version 8 and 13 is that in 8 the
     *  client sends a "Sec-Websocket-Origin" header
     *  and in 13 it's simply "Origin".
     */
    const char *version = kw_get_str(gobj, request->jn_headers, "SEC-WEBSOCKET-VERSION", 0, 0);
    if(!version || strtol(version, (char **) NULL, 10) < 8) {
        const char *data =
            "HTTP/1.1 426 Upgrade Required\r\n"
            "Sec-WebSocket-Version: 13\r\n\r\n";
        send_http_message(gobj, data);
        return FALSE;
    }

    const char *host = kw_get_str(gobj, request->jn_headers, "HOST", 0, 0);
    if(!host) {
        const char *data =
            "HTTP/1.1 400 Bad Request\r\n"
            "Connection: Close\r\n"
            "\r\n"
            "Missing Host header.";
        send_http_message(gobj, data);
        return FALSE;
    }

    const char *sec_websocket_key = kw_get_str(
        gobj,
        request->jn_headers,
        "SEC-WEBSOCKET-KEY",
        0,
        0
    );
    if(!sec_websocket_key || strlen(sec_websocket_key) != 24) {
        /*
         *  RFC 6455 4.2.1: the key is 16 bytes in base64, 24 characters.
         *  A longer one did not fit where its accept is computed.
         */
        const char *data =
            "HTTP/1.1 400 Bad Request\r\n"
            "Connection: Close\r\n"
            "\r\n"
            "Sec-Websocket-Key is missing or an invalid key.";
        send_http_message(gobj, data);
        return FALSE;
    }

//     key = environ.get("HTTP_SEC_WEBSOCKET_KEY", None)
//     if not key or len(base64.b64decode(bytes_(key))) != 16:
//         data = bytes_(
//             "HTTP/1.1 400 Bad Request\r\n"
//             "Connection: Close\r\n"
//             "\r\n"
//             "Sec-Websocket-Key is invalid key."
//         )
//         #self.send_event(self.tcp0, 'EV_TX_DATA', data=data)
//         #return False
//
    /*------------------------------*
     *  Accept the connection
     *------------------------------*/
    {
        char subprotocol_header[NAME_MAX + 64] = {0};
        char subprotocol[NAME_MAX + 1];
        const char *offered = kw_get_str(
            gobj,
            request->jn_headers,
            "SEC-WEBSOCKET-PROTOCOL",
            "",
            0
        );
        if(!empty_string(offered) && select_subprotocol(gobj, offered, subprotocol, sizeof(subprotocol))) {
            snprintf(subprotocol_header, sizeof(subprotocol_header), "%s: %s\r\n",
                "Sec-Websocket-Protocol",
                subprotocol
            );
        }

        char b64_sha[SHA1_DIGEST_SIZE * 2];
        accept_of_key(gobj, sec_websocket_key, b64_sha, sizeof(b64_sha));

        send_http_message2(gobj,
            "HTTP/1.1 101 Switching Protocols\r\n"
            "Upgrade: websocket\r\n"
            "Connection: Upgrade\r\n"
            "Sec-WebSocket-Accept: %s\r\n"
            "%s"
            "\r\n",
                b64_sha,
                subprotocol_header
        );
    }
    return TRUE;
}

/***************************************************************************
 *  Parse a http message
 *  Return -1 if error: you must close the socket.
 *  Return 0 if no new request.
 *  Return 1 if new request available in `request`.
 ***************************************************************************/
PRIVATE int parse_http_message(hgobj gobj, gbuffer_t *gbuf, GHTTP_PARSER *parser)
{
    while (gbuffer_leftbytes(gbuf)) {
        size_t ln = gbuffer_leftbytes(gbuf);
        char *bf = gbuffer_cur_rd_pointer(gbuf);
        int n = ghttp_parser_received(parser, bf, ln);
        if (n == -1) {
            // Error already logged
            // Http protocol violation, caller must to close the socket.
            // No parser reset here: a fresh parser is built by
            // ac_connected() on the next connection.
            return -1;
        } else if (n > 0) {
            gbuffer_get(gbuf, n);  // take out the bytes consumed
        }

        if (parser->message_completed || llhttp_get_upgrade(&parser->llhttp)) {
            /*
             *  The cur_request (with the body) is ready to use.
             */
            return 1;
        }
    }
    return 0;
}




            /***************************
             *      Actions
             ***************************/




/***************************************************************************
 *  iam client. send the request
 ***************************************************************************/
PRIVATE int ac_connected(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->connected = TRUE;
    priv->inform_on_close = FALSE;
    priv->close_frame_sent = FALSE;
    priv->send_closing_said = FALSE;
    reset_message_state(gobj);

    /*
     *  Rebuild both handshake parsers for the new connection.
     *  A plain re-init of llhttp is not exposed any more; we use the
     *  destroy+create cycle so every connection starts with a pristine
     *  state machine.
     */
    if(priv->parsing_request) {
        ghttp_parser_destroy(priv->parsing_request);
    }
    priv->parsing_request = ghttp_parser_create(
        gobj,
        HTTP_REQUEST,
        NULL, NULL, NULL,
        !gobj_is_service(gobj)
    );
    if(priv->parsing_response) {
        ghttp_parser_destroy(priv->parsing_response);
    }
    priv->parsing_response = ghttp_parser_create(
        gobj,
        HTTP_RESPONSE,
        NULL, NULL, NULL,
        !gobj_is_service(gobj)
    );

    if (priv->iamServer) {
        /*
         * wait the request
         */
    } else {
        /*
         * We are client
         * send the request
         */
        const char *peername = gobj_read_str_attr(gobj_bottom_gobj(gobj), "peername");
        const char *sockname = gobj_read_str_attr(gobj_bottom_gobj(gobj), "sockname");

        do_request(
            gobj,
            peername,
            sockname,
            gobj_read_str_attr(gobj, "resource"),
            0
        );
    }
    set_timeout(priv->timer, priv->timeout_handshake);
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_disconnected(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    clear_timeout(priv->timer);

    priv->connected = FALSE;

    if(gobj_is_volatil(src)) {
        gobj_set_bottom_gobj(gobj, 0);
    }

    /*
     *  Signal end-of-stream to both handshake parsers.  In practice
     *  the handshake exchange has already completed by the time we
     *  upgrade to the websocket frame stream, so this is defensive
     *  and errors are ignored.
     */
    if(priv->parsing_request) {
        (void)ghttp_parser_finish(priv->parsing_request);
    }
    if(priv->parsing_response) {
        (void)ghttp_parser_finish(priv->parsing_response);
    }

    reset_message_state(gobj);
    if (priv->inform_on_close) {
        /*
         *  We had a real session (EV_ON_OPEN was published after the
         *  101 handshake) and the channel just dropped.  Tell the
         *  subscribers — backend FSMs need this to reset their state.
         *  inform_on_close is one-shot: re-armed by the next
         *  successful handshake.
         */
        priv->inform_on_close = FALSE;

        gobj_publish_event(gobj, EV_ON_CLOSE, 0);
    }
    /*
     *  Transport closed BEFORE the WebSocket upgrade ever completed
     *  (inform_on_close was FALSE) is a normal, transient condition
     *  while the upper layer keeps reconnecting — the bottom transport
     *  just dropped before the 101 handshake.  We publish nothing here:
     *  EV_ON_OPEN_ERROR is a high-level event and belongs to the
     *  session layer (C_IEVENT_CLI), which already emits it with the
     *  remote-yuno identity.  Synthesizing it from this transport gclass
     *  only reaches gate-stack relays (C_CHANNEL in ST_CLOSED, …) that
     *  do not declare it, turning a benign reconnect into a spurious
     *  "Event NOT DEFINED in state".  The connection layer already logs
     *  the connect failure for monitors.
     */

    KW_DECREF(kw)

    return 0;
}

/***************************************************************************
 *  Child stopped
 ***************************************************************************/
PRIVATE int ac_stopped(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    if(gobj_is_volatil(src)) {
        gobj_destroy(src);
    }
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Process handshake rx data.
 *  We can be server or client.
 *  A part of the handshake does not stop timeout_handshake: only its end
 *  does. Up to 7.30.15 every read stopped it and nothing armed it again,
 *  so a peer that sent one byte held its connection, and a channel of the
 *  pool, for ever.
 ***************************************************************************/
PRIVATE int ac_process_handshake(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    gbuffer_t *gbuf = (gbuffer_t *)(uintptr_t)kw_get_int(gobj, kw, "gbuffer", 0, FALSE);

    if (priv->iamServer) {
        /*
         * analyze the request and respond
         */
        int result = parse_http_message(gobj, gbuf, priv->parsing_request);
        if(result != 0) {
            clear_timeout(priv->timer);
        }
        if (result < 0) {
            gobj_send_event(gobj_bottom_gobj(gobj), EV_DROP, 0, gobj);

        } else if (result > 0) {
            int ok = do_response(gobj, priv->parsing_request);
            if (!ok) {
                /*
                 * request refused! Drop connection. The peer was told why
                 * (a 400 with the reason); this side says it too.
                 * TODO but here the reason is not logged
                 */
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_PROTOCOL,
                    "msg",          "%s", "Websocket upgrade request refused",
                    "peername",     "%s", gobj_read_str_attr(gobj, "peername"),
                    "sockname",     "%s", gobj_read_str_attr(gobj, "sockname"),
                    NULL
                );
                priv->close_frame_sent = TRUE;      // no websocket: no Close frame
                priv->inform_on_close = FALSE;
                ws_close(gobj, STATUS_PROTOCOL_ERROR, 0);   // the answer first, timeout_close bounds it
            } else {
                /*------------------------------------*
                 *   Upgrade to websocket
                 *------------------------------------*/
                start_wait_frame_header(gobj);

                priv->inform_on_close = TRUE;

                /*
                 *  Pass the Cookie header from the HTTP Upgrade
                 *  request to the upper layer (c_ievent_srv) so it can
                 *  authenticate via httpOnly cookie JWT without relying on
                 *  a JWT field in the IDENTITY_CARD message.
                 *  And its Origin and Host: a cookie is sent by the browser,
                 *  whatever page opened the websocket, so the upper layer
                 *  takes it only from an Origin it allows.
                 */
                const char *cookie = kw_get_str(
                    gobj,
                    priv->parsing_request->jn_headers,
                    "COOKIE",
                    "",
                    0
                );
                const char *origin = kw_get_str(
                    gobj,
                    priv->parsing_request->jn_headers,
                    "ORIGIN",
                    "",
                    0
                );
                const char *host = kw_get_str(
                    gobj,
                    priv->parsing_request->jn_headers,
                    "HOST",
                    "",
                    0
                );
                json_t *kw_open = json_pack("{s:s, s:s, s:s}",
                    "http_cookie", cookie,
                    "http_origin", origin,
                    "http_host", host
                );
                gobj_publish_event(gobj, EV_ON_OPEN, kw_open);
            }
        }
    } else {
        /*
         * analyze the response
         */
        int result = parse_http_message(gobj, gbuf, priv->parsing_response);
        if(result != 0) {
            clear_timeout(priv->timer);
        }
        if (result < 0) {
            gobj_send_event(gobj_bottom_gobj(gobj), EV_DROP, 0, gobj);

        } else if (result > 0) {
            /*
             *  RFC 6455 4.1: a 101 that upgrades to websocket, proves the
             *  server read our key, and names no subprotocol and no
             *  extension, because this client offers none
             */
            int status = llhttp_get_status_code(&priv->parsing_response->llhttp);
            json_t *jn_headers = priv->parsing_response->jn_headers;
            const char *upgrade = json_string_value(json_object_get(jn_headers, "UPGRADE"));
            const char *connection = json_string_value(json_object_get(jn_headers, "CONNECTION"));
            const char *accept = json_string_value(json_object_get(jn_headers, "SEC-WEBSOCKET-ACCEPT"));
            const char *protocol = json_string_value(json_object_get(jn_headers, "SEC-WEBSOCKET-PROTOCOL"));
            const char *extensions = json_string_value(json_object_get(jn_headers, "SEC-WEBSOCKET-EXTENSIONS"));
            const char *refused = NULL;
            if(status != 101) {
                refused = "NO 101 HTTP Response";
            } else if(!upgrade || strcasecmp(upgrade, "websocket") != 0 ||
                    !connection || !strcasestr(connection, "upgrade")) {    // tokens: no case (RFC 7230)
                refused = "Websocket handshake refused: no Upgrade: websocket, or no Connection: upgrade";
            } else if(!accept || empty_string(priv->accept_due) || strcmp(accept, priv->accept_due) != 0) {
                refused = "Websocket handshake refused: Sec-WebSocket-Accept missing or wrong";
            } else if(!empty_string(protocol)) {
                refused = "Websocket handshake refused: a subprotocol that was not offered";
            } else if(!empty_string(extensions)) {
                refused = "Websocket handshake refused: an extension that was not asked for";
            }

            if(!refused) {
                /*------------------------------------*
                 *   Upgrade to websocket
                 *------------------------------------*/
                start_wait_frame_header(gobj);

                priv->inform_on_close = TRUE;

                gobj_publish_event(gobj, EV_ON_OPEN, 0);

                if(gbuffer_leftbytes(gbuf) > 0 && gobj_current_state(gobj) == ST_WAIT_FRAME_HEADER) {
                    // The frames a server wrote with its 101, in the same read
                    return gobj_send_event(gobj, EV_RX_DATA, kw, gobj);
                }

            } else {
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_PROTOCOL,
                    "msg",          "%s", refused,
                    "status",       "%d", status,
                    "accept",       "%.64s", accept? accept : "",
                    "protocol",     "%.64s", protocol? protocol : "",
                    "extensions",   "%.64s", extensions? extensions : "",
                    "peername",     "%s", gobj_read_str_attr(gobj, "peername"),
                    "sockname",     "%s", gobj_read_str_attr(gobj, "sockname"),
                    NULL
                );
                gbuffer_reset_rd(gbuf);     // the read of the end of the head
                size_t ln = gbuffer_leftbytes(gbuf);
                char *bf = gbuffer_cur_rd_pointer(gbuf);
                gobj_trace_dump(gobj, bf, MIN(ln, MAX_LOG_DUMP_SIZE), "%s", refused);

                priv->close_frame_sent = TRUE;
                priv->inform_on_close = FALSE;
                ws_close(gobj, STATUS_PROTOCOL_ERROR, 0);
                gobj_send_event(gobj_bottom_gobj(gobj), EV_DROP, 0, gobj);
            }
        }
    }
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Too much time waiting the handshake.
 ***************************************************************************/
PRIVATE int ac_timeout_wait_handshake(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_log_warning(gobj, 0,
        "msgset",       "%s", MSGSET_PROTOCOL,
        "msg",          "%s", "Timeout waiting websocket handshake",
        "peername",     "%s", gobj_read_str_attr(gobj, "peername"),
        "sockname",     "%s", gobj_read_str_attr(gobj, "sockname"),
        NULL
    );

    priv->inform_on_close = FALSE;  // no on_open was broadcasted
    priv->close_frame_sent = TRUE;
    ws_close(gobj, STATUS_PROTOCOL_ERROR, 0);
    gobj_send_event(gobj_bottom_gobj(gobj), EV_DROP, 0, gobj);
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Data while closing. ws_close() moved us to ST_DISCONNECTED and sent our
 *  Close frame; a client keeps the connection until the server drops it or
 *  timeout_close runs out, and RFC 6455 lets an endpoint that sent a Close
 *  go on receiving (5.5.1). What arrives meanwhile -- the rest of a frame
 *  we gave up on, the peer's own Close -- belongs to a session that is
 *  over: nothing is decoded, nothing is published.
 ***************************************************************************/
PRIVATE int ac_rx_data_while_closing(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    if(gobj_trace_level(gobj) & TRACE_DEBUG) {
        gbuffer_t *gbuf = (gbuffer_t *)(uintptr_t)kw_get_int(gobj, kw, "gbuffer", 0, 0);
        gobj_log_debug(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", "websocket rx data while closing, discarded",
            "bytes",        "%lu", (unsigned long)(gbuf?gbuffer_leftbytes(gbuf):0),
            NULL
        );
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Too much time waiting disconnected
 ***************************************************************************/
PRIVATE int ac_timeout_wait_disconnected(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    gobj_log_warning(gobj, 0,
        "msgset",       "%s", MSGSET_PROTOCOL,
        "msg",          "%s", "Timeout waiting websocket disconnected",
        "peername",     "%s", gobj_read_str_attr(gobj, "peername"),
        "sockname",     "%s", gobj_read_str_attr(gobj, "sockname"),
        NULL
    );

    gobj_send_event(gobj_bottom_gobj(gobj), EV_DROP, 0, gobj);
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Process the header.
 ***************************************************************************/
PRIVATE int ac_process_frame_header(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gbuffer_t *gbuf = (gbuffer_t *)(uintptr_t)kw_get_int(gobj, kw, "gbuffer", 0, FALSE);
    FRAME_HEAD *frame = &priv->frame_head;
    istream_h istream = priv->istream_frame;
    int ret = 0;

    if(priv->pingT>0) {
        set_timeout(priv->timer, priv->pingT);
    }

    while (gbuffer_leftbytes(gbuf)) {
        size_t ln = gbuffer_leftbytes(gbuf);
        char *bf = gbuffer_cur_rd_pointer(gbuf);
        int n = framehead_consume(frame, istream, bf, ln);
        if (n <= 0) {
            /*
             *  No progress. After a frame of this read closed the session
             *  (its own warning said why) the rest is not parsed; else it
             *  is a header that cannot be decoded.
             */
            if(gobj_current_state(gobj) != ST_DISCONNECTED) {
                log_bad_frame(gobj, "Websocket frame header not decoded, connection closed", NULL);
            }
            ws_close(gobj, STATUS_PROTOCOL_ERROR, "");
            ret = -1;
            break;
        } else if (n > 0) {
            gbuffer_get(gbuf, n);  // take out the bytes consumed
        }

        if (frame->header_complete) {
//             printf("rx OPCODE=%d, FIN=%s, RSV=%d, PAYLOAD_LEN=%ld\n",
//                 frame->h_opcode,
//                 frame->h_fin?"TRUE":"FALSE",
//                 0,
//                 frame->frame_length
//             );
            if (frame->must_read_payload_data) {
                /*
                 *
                 */
                if(priv->istream_payload) {
                    istream_destroy(priv->istream_payload);
                    priv->istream_payload = 0;
                    gobj_log_error(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_INTERNAL,
                        "msg",          "%s", "istream_payload NOT NULL",
                        NULL
                    );
                }

                /*
                 *  Creat a new buffer for payload data
                 */
                size_t frame_length = frame->frame_length;
                if(!frame_length) {
                    gobj_log_error(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_MEMORY,
                        "msg",          "%s", "no memory for istream_payload",
                        "frame_length", "%d", frame_length,
                        NULL
                    );
                    ws_close(gobj, STATUS_INVALID_PAYLOAD, "");
                    ret = -1;
                    break;
                }
                /*
                 *  The length is the PEER's word, written in the header
                 *  before any of the payload comes: the buffer starts small
                 *  and grows with what arrives, up to the max. Reserved
                 *  whole at once, a few connections that each claimed the
                 *  max block reserved it each, with a few bytes sent.
                 */
                /*
                 *  What one gbuffer can hold: one byte less than the max
                 *  block (its NUL), and a bigger max_payload_size is capped
                 *  to it. Up to 7.25.22 the default was the max block
                 *  itself: a frame of exactly that length was taken, its
                 *  buffer could not grow to hold it, and it never ended
                 */
                size_t max_payload = gbmem_get_maximum_block() - 1;
                if(priv->max_payload_size > 0 && (size_t)priv->max_payload_size < max_payload) {
                    max_payload = (size_t)priv->max_payload_size;
                }
                if(frame_length > max_payload) {
                    gobj_log_warning(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_PROTOCOL,
                        "msg",          "%s", "Websocket frame bigger than the max payload, connection closed",
                        "peername",     "%s", gobj_read_str_attr(gobj, "peername"),
                        "sockname",     "%s", gobj_read_str_attr(gobj, "sockname"),
                        "frame_length", "%lu", (unsigned long)frame_length,
                        "max_payload",  "%lu", (unsigned long)max_payload,
                        NULL
                    );
                    ws_close(gobj, STATUS_MESSAGE_TOO_BIG, "");
                    ret = -1;
                    break;
                }
                /*
                 *  Small at first, grown by what arrives; its max is what
                 *  THIS frame needs, + 1: a gbuffer holds one byte less
                 *  than its max, and up to 7.25.21 a frame of exactly
                 *  max_payload_size never ended
                 */
                priv->istream_payload = istream_create(
                    gobj,
                    MIN(frame_length, 4*1024),
                    frame_length + 1
                );
                if(!priv->istream_payload) {
                    gobj_log_error(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_MEMORY,
                        "msg",          "%s", "no memory for istream_payload",
                        "frame_length", "%d", frame_length,
                        NULL
                    );
                    ws_close(gobj, STATUS_MESSAGE_TOO_BIG, "");
                    ret = -1;
                    break;
                }
                istream_read_until_num_bytes(priv->istream_payload, frame_length, 0);

                gobj_change_state(gobj, ST_WAIT_PAYLOAD);
                set_timeout(priv->timer, priv->timeout_payload);

                /*
                 *  The payload that came in this read is taken here, and
                 *  this loop goes on with the frame behind it. Up to 7.33.0
                 *  the rest of the read was sent to this gobj again, from
                 *  here and from the action of the payload: two nested
                 *  gobj_send_event() per frame, so the depth of the stack
                 *  was the peer's to choose (a read full of 3-byte frames
                 *  took megabytes of it).
                 */
                ret = consume_payload(gobj, gbuf);
                if(gobj_current_state(gobj) == ST_WAIT_FRAME_HEADER) {
                    continue;   // the frame ended: the next one
                }
                if(gobj_current_state(gobj) == ST_WAIT_PAYLOAD) {
                    break;      // the payload goes on in the next read
                }
                /*
                 *  The frame closed the session: what is left of the read
                 *  is for the state it left (ST_DISCONNECTED discards it)
                 */
                if(gbuffer_leftbytes(gbuf)) {
                    return gobj_send_event(gobj, EV_RX_DATA, kw, gobj);
                }
                break;

            } else {
                if(frame_completed(gobj) == -1) {
                    ret = -1;
                    break;
                }
                /*
                 *  An empty frame can close the session too (a Close,
                 *  its RSV bits, what its message did above): the same as
                 *  after a payload
                 */
                if(gobj_current_state(gobj) != ST_WAIT_FRAME_HEADER) {
                    if(gbuffer_leftbytes(gbuf)) {
                        return gobj_send_event(gobj, EV_RX_DATA, kw, gobj);
                    }
                    break;
                }
            }
        }
    }

    KW_DECREF(kw)
    return ret;
}

/***************************************************************************
 *  No activity, send ping
 ***************************************************************************/
PRIVATE int ac_timeout_wait_frame_header(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->pingT > 0) {
        set_timeout(priv->timer, priv->pingT);
        ping(gobj);
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Get payload data
 ***************************************************************************/
PRIVATE int ac_process_payload_data(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    gbuffer_t *gbuf = (gbuffer_t *)(uintptr_t)kw_get_int(gobj, kw, "gbuffer", 0, FALSE);

    int ret = consume_payload(gobj, gbuf);
    if(gbuffer_leftbytes(gbuf)) {
        /*
         *  The frame ended and the read has more: for the state the frame
         *  left. ST_WAIT_FRAME_HEADER takes every frame left in its loop,
         *  it does not come back here.
         */
        return gobj_send_event(gobj, EV_RX_DATA, kw, gobj);
    }

    KW_DECREF(kw)
    return ret;
}

/***************************************************************************
 *  Too much time waiting payload data
 ***************************************************************************/
PRIVATE int ac_timeout_wait_payload_data(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    gobj_log_info(gobj, 0,
        "msgset",       "%s", MSGSET_PROTOCOL,
        "msg",          "%s", "Timeout waiting websocket PAYLOAD data",
        NULL
    );

    ws_close(gobj, STATUS_PROTOCOL_ERROR, "");
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Send data
 ***************************************************************************/
PRIVATE int ac_send_message(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    gbuffer_t *gbuf_data = (gbuffer_t *)(uintptr_t)kw_get_int(gobj, kw, "gbuffer", 0, FALSE);
    if(!gbuf_data) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "gbuf NULL",
            NULL
        );
        KW_DECREF(kw)
        return -1;
    }

    size_t ln = gbuffer_leftbytes(gbuf_data);
    char h_opcode = OPCODE_TEXT_FRAME; // OPCODE_BINARY_FRAME not used

    /*-------------------------------------------------*
     *  Server: no need of mask.
     *
     *  A frame of up to ONE_WRITE_MAX_PAYLOAD goes in
     *  one write, its header and its payload in one
     *  buffer: written apart (up to 7.27.7) the peer
     *  often read the header alone, and armed and
     *  cleared its payload timer for it, and every
     *  frame cost one more write and one more read.
     *  C_TCP counts the frame as one message (txMsgs).
     *  A bigger one is not copied: its header, and
     *  then the gbuf itself, as before.
     *-------------------------------------------------*/
    if (priv->iamServer) {
        if(ln <= ONE_WRITE_MAX_PAYLOAD && 14 + ln + 1 <= gbmem_get_maximum_block()) {
            gbuffer_t *gbuf = gbuffer_create(
                14+ln,
                14+ln
            );
            if(gbuf) {
                if(gbuffer_is_secret(gbuf_data)) {
                    gbuffer_set_secret(gbuf, TRUE);
                }
                _add_frame_header(gobj, gbuf, TRUE, h_opcode, ln);
                if(ln > 0) {
                    gbuffer_append(gbuf, gbuffer_cur_rd_pointer(gbuf_data), ln);
                }

                json_t *kww = json_object();
                json_object_set_new(kww, "gbuffer", json_integer((json_int_t)(uintptr_t)gbuf));
                json_t *jn_secret = json_object_get(kw, "__secret__");
                if(jn_secret) {
                    json_object_set(kww, "__secret__", jn_secret);  // C_TCP hides its dump
                }
                int ret = gobj_send_event(gobj_bottom_gobj(gobj), EV_TX_DATA, kww, gobj);

                KW_DECREF(kw)
                return ret;
            }
            // Error already logged: in two writes, as a bigger one
        }

        gbuffer_t *gbuf_header = gbuffer_create(
            14,
            14
        );
        _add_frame_header(gobj, gbuf_header, TRUE, h_opcode, ln);

        json_t *kww = json_pack("{s:I, s:I}",
            "gbuffer", (json_int_t)(uintptr_t)gbuf_header,
            "message_bytes", (json_int_t)(gbuffer_leftbytes(gbuf_header) + ln)
        );
        if(gobj_send_event(gobj_bottom_gobj(gobj), EV_TX_DATA, kww, gobj) < 0) {    // header
            // Error already logged, by the transport
            KW_DECREF(kw)
            return -1;
        }
        return gobj_send_event(gobj_bottom_gobj(gobj), EV_TX_DATA, kw, gobj);     // payload
    }

    /*-------------------------------------------------*
     *  Client: recreate the gbuf for mask the data
     *-------------------------------------------------*/
    gbuffer_t *gbuf = gbuffer_create(
        14+ln,
        14+ln
    );
    if(!gbuf) {
        // Error already logged
        KW_DECREF(kw)
        return -1;
    }
    if(gbuffer_is_secret(gbuf_data)) {
        gbuffer_set_secret(gbuf, TRUE);     // the mask goes beside the data: it hides nothing
    }
    _add_frame_header(gobj, gbuf, TRUE, h_opcode, ln);

    /*
     *  write the mask
     */
    uint32_t mask_key = dev_urandom();
    gbuffer_append(gbuf, (char *)&mask_key, 4);

    /*
     *  write the data masked data
     */
    while((ln=gbuffer_chunk(gbuf_data))>0) {
        char *p = gbuffer_get(gbuf_data, ln);
        mask((char *)&mask_key, p, ln, 0);
        gbuffer_append(gbuf, p, ln);
    }

    json_t *kww = json_pack("{s:I}",
        "gbuffer", (json_int_t)(uintptr_t)gbuf
    );
    json_t *jn_secret = json_object_get(kw, "__secret__");
    if(jn_secret) {
        json_object_set(kww, "__secret__", jn_secret);  // C_TCP hides its dump
    }
    int ret = gobj_send_event(gobj_bottom_gobj(gobj), EV_TX_DATA, kww, gobj);

    KW_DECREF(kw)
    return ret;
}

/***************************************************************************
 *  A message for a connection that is closing (ws_close()): the channel is
 *  open for its host until the transport is gone. Refused, said once per
 *  connection. Without a connection it is a fault of the host.
 ***************************************************************************/
PRIVATE int ac_send_message_closing(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->connected) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Websocket not connected, message not sent",
            "src",          "%s", gobj_short_name(src),
            NULL
        );
    } else if(!priv->send_closing_said) {
        priv->send_closing_said = TRUE;
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", "Websocket: the connection is closing, message not sent",
            "peername",     "%s", gobj_read_str_attr(gobj, "peername"),
            "sockname",     "%s", gobj_read_str_attr(gobj, "sockname"),
            "src",          "%s", gobj_short_name(src),
            NULL
        );
    }

    KW_DECREF(kw)
    return -1;
}

/***************************************************************************
 *  A drop of a connection that is closing: a plain one ends it at once
 ***************************************************************************/
PRIVATE int ac_drop_closing(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->connected) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Websocket not connected, nothing to drop",
            "src",          "%s", gobj_short_name(src),
            NULL
        );
        KW_DECREF(kw)
        return -1;
    }
    return gobj_send_event(gobj_bottom_gobj(gobj), EV_DROP, kw, gobj);
}

/***************************************************************************
 *  The kw goes down: "after_tx" is of the transport
 ***************************************************************************/
PRIVATE int ac_drop(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    return gobj_send_event(gobj_bottom_gobj(gobj), EV_DROP, kw, gobj);
}

/***************************************************************************
 *                          FSM
 ***************************************************************************/
/*---------------------------------------------*
 *          Global methods table
 *---------------------------------------------*/
PRIVATE const GMETHODS gmt = {
    .mt_create = mt_create,
    .mt_writing = mt_writing,
    .mt_destroy = mt_destroy,
    .mt_start = mt_start,
    .mt_stop = mt_stop,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_WEBSOCKET);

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
    ev_action_t st_disconnected[] = {
        {EV_CONNECTED,          ac_connected,                       ST_WAIT_HANDSHAKE},
        {EV_RX_DATA,            ac_rx_data_while_closing,           0},
        {EV_DISCONNECTED,       ac_disconnected,                    0},
        {EV_TIMEOUT,            ac_timeout_wait_disconnected,       0},
        {EV_SEND_MESSAGE,       ac_send_message_closing,            0},
        {EV_DROP,               ac_drop_closing,                    0},
        {EV_STOPPED,            ac_stopped,                         0},
        {EV_TX_READY,           0,                                  0},
        {0,0,0}
    };
    ev_action_t st_wait_handshake[] = {
        {EV_RX_DATA,            ac_process_handshake,               0},
        {EV_DISCONNECTED,       ac_disconnected,                    ST_DISCONNECTED},
        {EV_TIMEOUT,            ac_timeout_wait_handshake,          0},
        {EV_DROP,               ac_drop,                            0},
        {EV_TX_READY,           0,                                  0},
        {0,0,0}
    };
    ev_action_t st_wait_frame_header[] = {
        {EV_RX_DATA,            ac_process_frame_header,            0},
        {EV_SEND_MESSAGE,       ac_send_message,                    0},
        {EV_DISCONNECTED,       ac_disconnected,                    ST_DISCONNECTED},
        {EV_TIMEOUT,            ac_timeout_wait_frame_header,       0},
        {EV_DROP,               ac_drop,                            0},
        {EV_TX_READY,           0,                                  0},
        {0,0,0}
    };
    ev_action_t st_wait_payload[] = {
        {EV_RX_DATA,            ac_process_payload_data,            0},
        {EV_SEND_MESSAGE,       ac_send_message,                    0},
        {EV_DISCONNECTED,       ac_disconnected,                    ST_DISCONNECTED},
        {EV_TIMEOUT,            ac_timeout_wait_payload_data,       0},
        {EV_DROP,               ac_drop,                            0},
        {EV_TX_READY,           0,                                  0},
        {0,0,0}
    };

    states_t states[] = {
        {ST_DISCONNECTED,           st_disconnected},
        {ST_WAIT_HANDSHAKE,         st_wait_handshake},
        {ST_WAIT_FRAME_HEADER,      st_wait_frame_header},
        {ST_WAIT_PAYLOAD,           st_wait_payload},
        {0, 0}
    };

    event_type_t event_types[] = {
        {EV_RX_DATA,            0},
        {EV_SEND_MESSAGE,       0},
        {EV_ON_MESSAGE,         EVF_OUTPUT_EVENT},
        {EV_ON_OPEN,            EVF_OUTPUT_EVENT},
        {EV_ON_CLOSE,           EVF_OUTPUT_EVENT},
        {EV_TX_READY,           0},
        {EV_TIMEOUT,            0},
        {EV_CONNECTED,          0},
        {EV_DISCONNECTED,       0},
        {EV_STOPPED,            0},
        {EV_DROP,               0},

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

    /*----------------------------------------*
     *          Register comm protocol
     *----------------------------------------*/
    comm_prot_register(gclass_name, "ws");
    comm_prot_register(gclass_name, "wss");

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int register_c_websocket(void)
{
    return create_gclass(C_WEBSOCKET);
}
