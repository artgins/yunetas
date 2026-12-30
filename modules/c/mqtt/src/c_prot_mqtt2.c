/***********************************************************************
 *          C_MQTT.C
 *          GClass of MQTT protocol.
 *
 *          This is an adaptation of mosquitto logic to Yunetas'GClass and TreeDB/Timeranger
 *
 *          Copyright (c) 2009-2020 Roger Light <roger@atchoo.org>
 *
 *          This file includes code from the Mosquitto project.
 *          It is made available under the terms of the Eclipse Public License 2.0
 *          and the Eclipse Distribution License v1.0 which accompany this distribution.
 *
 *          EPL: https://www.eclipse.org/legal/epl-2.0/
 *          EDL: https://www.eclipse.org/org/documents/edl-v10.php
 *
 *          SPDX-License-Identifier: EPL-2.0 OR BSD-3-Clause
 *
 *          Modifications:
 *              2025 ArtGins – refactoring, added new functions, structural changes.
 *
 *          Copyright (c) 2025-2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>
#include <stdint.h>
#include <endian.h>
#include <time.h>

#include <gobj.h>
#include <g_ev_kernel.h>
#include <g_st_kernel.h>
#include <helpers.h>

#include "command_parser.h"
#include "msg_ievent.h"
#include "c_timer.h"
#include "c_tcp.h"
#include "istream.h"
#include "tr2q_mqtt.h"
#include "mqtt_util.h"
#include "c_prot_mqtt2.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define MQTT_MSB(A) (uint8_t)((A & 0xFF00) >> 8)
#define MQTT_LSB(A) (uint8_t)(A & 0x00FF)

#define UNUSED(A) (void)(A)

#define SAFE_PRINT(A) (A)?(A):""

#define MAX_LOG_DUMP_SIZE (256)     // Cap the data dump added to logs, for very large packets

#define MQTT_MAX_PAYLOAD 268435455U

#define FRAMEHEAD_PACKET_TOO_LARGE (-2)  // framehead_consume(): over max_packet_size, DISCONNECT 0x95
#define MAX_CONNECT_SIZE (64*1024)  // a CONNECT: the peer is not yet authenticated

/* Error values */
typedef enum mqtt_err_s {
    MQTT_ERR_SUCCESS = 0,
    MQTT_ERR_NOMEM = -1,
    MQTT_ERR_PROTOCOL = -2,
    MQTT_ERR_CONN_REFUSED = -3,
    MQTT_ERR_NOT_FOUND = -4,
    MQTT_ERR_UNKNOWN = -5,
    MQTT_ERR_MALFORMED_PACKET = -6,
    MQTT_ERR_DUPLICATE_PROPERTY = -7,
    MQTT_ERR_QOS_NOT_SUPPORTED = -8,
    MQTT_ERR_OVERSIZE_PACKET = -9,
    MQTT_ERR_RETAIN_NOT_SUPPORTED = -10,
    MQTT_ERR_TOPIC_ALIAS_INVALID = -11,
    MQTT_ERR_ADMINISTRATIVE_ACTION = -12,
} mqtt_err_t;

/* MQTT specification restricts client ids to a maximum of 23 characters */
#define MQTT_ID_MAX_LENGTH 23

/*
 *  What an answer waiting in the send queue costs besides its bytes: its
 *  gbuffer and the headers of its two blocks (a PINGRESP of 2 bytes holds
 *  about 340 bytes of memory)
 */
#define ANSWER_BUFFER_COST (sizeof(gbuffer_t) + 64)

/*
 *  What refuse_message_not_taken() says
 */
#define MSG_NOT_TAKEN "Mqtt: PUBLISH not taken by the upper level: not acknowledged, disconnecting"
#define MSG_NOT_SAVED "Mqtt: PUBLISH not saved in the input queue: not acknowledged, disconnecting"

/***************************************************************************
 *              Structures
 ***************************************************************************/
typedef struct _FRAME_HEAD {
    // Information of the first two bytes header
    mqtt_message_t command; // byte1 & 0xF0;
    uint8_t flags;          // byte1 & 0x0F; (command&0x0F in mosquitto)

    // state of frame
    char busy;              // in half of header
    char header_complete;   // Set True when header is completed

    // must do
    char must_read_remaining_length_2;  // byte2 & 0x80
    char must_read_remaining_length_3;
    char must_read_remaining_length_4;

    size_t frame_length;    // byte2 & 0x7F;
} FRAME_HEAD;

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
GOBJ_DECLARE_EVENT(EV_RX_RESUME);   // internal: the answers of a paused reading written
PRIVATE void restore_client_attributes(hgobj gobj);
PRIVATE int send__publish(
    hgobj gobj,
    uint16_t mid,
    const char *topic,
    gbuffer_t *payload,
    uint8_t qos,
    BOOL retain,
    BOOL dup,
    json_t *properties, // not owned
    uint32_t expiry_interval
);
PRIVATE int send__suback(
    hgobj gobj,
    uint16_t mid,
    gbuffer_t *gbuf_payload,  // owned
    json_t *properties  // owned
);
PRIVATE int send__unsuback(
    hgobj gobj,
    uint16_t mid,
    gbuffer_t *gbuf_payload,  // owned
    json_t *properties  // owned
);
PRIVATE int send__pubrel(
    hgobj gobj,
    uint16_t mid,
    json_t *properties
);
PRIVATE int send__pubrec(
    hgobj gobj,
    uint16_t mid,
    uint8_t reason_code,
    json_t *properties
);
PRIVATE int send__disconnect(
    hgobj gobj,
    uint8_t reason_code,
    json_t *properties
);
PRIVATE void send_drop(hgobj gobj, int reason);
PRIVATE void ws_close(hgobj gobj, int reason);
PRIVATE void release_held_read(hgobj gobj);
PRIVATE void resume_reading(hgobj gobj);
PRIVATE void hold_rest_of_read(hgobj gobj, json_t *kw);
PRIVATE uint16_t mqtt_mid_generate(hgobj gobj);
PRIVATE int db__message_write_queued_in(hgobj gobj);
PRIVATE void db__message_write_queued_out(hgobj gobj);

/***************************************************************************
 *  The peer this connection speaks for, for a LOG.
 *
 *  A decoder warning names a malformed or hostile packet, and the one
 *  thing an operator needs of it is who sent it -- the message alone
 *  says a broker with a thousand sessions had a bad packet, which is
 *  not actionable. The name lives on the bottom gobj (the transport),
 *  not here, and the bottom can be gone by the time a late error is
 *  logged, so this answers "" rather than dereferencing nothing.
 ***************************************************************************/
PRIVATE const char *peer_of(hgobj gobj)
{
    hgobj bottom = gobj_bottom_gobj(gobj);
    return bottom? gobj_read_str_attr(bottom, "peername") : "";
}

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
PRIVATE json_t *cmd_help(hgobj gobj, const char *cmd, json_t *kw, hgobj src);

PRIVATE sdata_desc_t pm_help[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "cmd",          0,              0,          "command about you want help."),
SDATAPM (DTP_INTEGER,   "level",        0,              0,          "level=1: search in bottoms, level=2: search in all childs"),
SDATA_END()
};

PRIVATE const char *a_help[] = {"h", "?", 0};

PRIVATE sdata_desc_t command_table[] = {
/*-CMD---type-----------name------------flag------------alias---items-----------json_fn---------description---------- */
SDATACM2(DTP_SCHEMA,    "help",         0,              a_help, pm_help,        cmd_help,       "Command's help"),
SDATA_END()
};

/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type------------name----------------flag--------default-description---------- */
SDATA (DTP_BOOLEAN,     "iamServer",        SDF_RD,     0,      "What side? server or client"),
SDATA (DTP_POINTER,     "tranger_queues",   0,          0,      "Queues TimeRanger for mqtt messages with qos > 0. If null then no persistence queues are used and max qos is limited to 0"),
SDATA (DTP_BOOLEAN,     "ack_by_upper_level",SDF_RD,    0,      "Server without queues (a gate): a QoS 1 or 2 message that the upper level takes is acknowledged when the upper level says so, by the ack_id of its kw, and not at its return. For a gate that acknowledges a message when its own queue has it in the disk (EV_QUEUE_SYNCED of C_QIOGATE). The upper level must acknowledge every message it takes: see EV_MQTT_MESSAGE in c_prot_mqtt2.h. A protocol with queues ignores it"),
SDATA (DTP_STRING,      "treedb_name",      SDF_RD,     "treedb_mqtt_broker", "Name of the treedb service used for authentication"),
SDATA (DTP_STRING,      "alert_message",    SDF_RD,     "ALERT Queuing", "Alert message"),
SDATA (DTP_INTEGER,     "backup_queue_size",SDF_RD,     "60000","Do backup at this size, using rowid as mid therefore backup_queue_size cannot be greater than 65535"),
SDATA (DTP_INTEGER,     "alert_queue_size", SDF_RD,     "2000", "Limit alert queue size"),
SDATA (DTP_INTEGER,     "timeout_ack",      SDF_RD,     "60",   "Timeout ack in seconds"),

// HACK set by c_authz, this gclass is an external entry gate!
SDATA (DTP_STRING,      "__username__",     SDF_VOLATIL,"",     "Username, WARNING set by c_authz"),
SDATA (DTP_STRING,      "__session_id__",   SDF_VOLATIL,"",     "Session ID, WARNING set by c_authz"),
SDATA (DTP_JSON,        "jwt_payload",      SDF_VOLATIL,0,      "JWT payload (decoded user data) of authenticated user, WARNING set by c_authz"),

/*
 *  Used by mqtt client
 */
SDATA (DTP_STRING,      "mqtt_client_id",   SDF_RD,     "",     "MQTT Client id, used by mqtt client"),
SDATA (DTP_STRING,      "mqtt_protocol",    SDF_RD,     "mqttv5", "MQTT Protocol. Can be mqttv5, mqttv311 or mqttv31. Defaults to mqttv5."),
SDATA (DTP_STRING,      "mqtt_clean_session",0,         "1",            "MQTT clean_session. Default 1. Set to 0 enable persistent mode and the client id must be set. The broker will be instructed not to clean existing sessions for the same client id when the client connects, and sessions will never expire when the client disconnects. MQTT v5 clients can change their session expiry interval"),

SDATA (DTP_STRING,      "mqtt_session_expiry_interval",0,"-1",          "MQTT session expiry interval.  This option allows the session of persistent clients (those with clean session set to false) that are not currently connected to be removed if they do not reconnect within a certain time frame. This is a non-standard option in MQTT v3.1. MQTT v3.1.1 and v5.0 allow brokers to remove client sessions.\n"
"Badly designed clients may set clean session to false whilst using a randomly generated client id. This leads to persistent clients that connect once and never reconnect. This option allows these clients to be removed. This option allows persistent clients (those with clean session set to false) to be removed if they do not reconnect within a certain time frame.\nAs this is a non-standard option, the default if not set is to never expire persistent clients."),

SDATA (DTP_STRING,      "mqtt_keepalive",   0,         "60",    "MQTT keepalive. The number of seconds between sending PING commands to the broker for the purposes of informing it we are still connected and functioning. Defaults to 60 seconds."),

SDATA (DTP_STRING,      "mqtt_connect_properties",0,    "",     "MQTT CONNECT properties as JSON string (MQTT v5 only). Keys are standard MQTT property names (e.g. 'receive-maximum', 'topic-alias-maximum'). session-expiry-interval is always set from mqtt_session_expiry_interval."),
SDATA (DTP_STRING,      "mqtt_will_topic",  0,          "",     "MQTT will topic"),
SDATA (DTP_STRING,      "mqtt_will_payload",0,          "",     "MQTT will payload"),
SDATA (DTP_STRING,      "mqtt_will_qos",    0,          "",     "MQTT will qos"),
SDATA (DTP_STRING,      "mqtt_will_retain", 0,          "",     "MQTT will retain"),
SDATA (DTP_STRING,      "mqtt_will_properties",0,       "",     "MQTT will properties as JSON string (MQTT v5 only). E.g. '{\"will-delay-interval\":30,\"message-expiry-interval\":60}'."),

SDATA (DTP_STRING,      "user_id",          0,          "",     "MQTT Username or OAuth2 User Id (interactive jwt)"),
SDATA (DTP_STRING,      "user_passw",       SDF_SECRET,          "",     "MQTT Password or OAuth2 User password (interactive jwt)"),
SDATA (DTP_STRING,      "jwt",              SDF_SECRET,          "",     "Jwt"),

/*
 *  Configuration
 */
SDATA (DTP_STRING,      "url",              SDF_RD,     "",     "Url to connect"),
SDATA (DTP_STRING,      "cert_pem",         SDF_RD,     "",     "SSL server certificate, PEM format"),
SDATA (DTP_INTEGER,     "timeout_handshake",SDF_RD,     "5000",  "Timeout to handshake"),
SDATA (DTP_INTEGER,     "timeout_payload",  SDF_RD,     "5000",  "Timeout to payload"),
SDATA (DTP_INTEGER,     "timeout_close",    SDF_RD,     "3000",  "Timeout to close"),
SDATA (DTP_INTEGER,     "timeout_periodic", SDF_RD,     "1000",  "Timeout periodic"),
SDATA (DTP_INTEGER,     "timeout_backup",   SDF_RD,     "1",     "Timeout to check backup, in seconds"),

/*
 *  Configuration
 */

SDATA (DTP_INTEGER,     "max_inflight_bytes",SDF_WR,        0,      "Outgoing QoS 1 and 2 messages will be allowed in flight until this byte limit is reached. This allows control of outgoing message rate based on message size rather than message count. If the limit is set to 100, messages of over 100 bytes are still allowed, but only a single message can be in flight at once. Defaults to 0. (No limit)."),

SDATA (DTP_INTEGER,     "max_inflight_messages",SDF_WR,     "20",   "The maximum number of outgoing QoS 1 or 2 messages that can be in the process of being transmitted simultaneously. This includes messages currently going through handshakes and messages that are being retried. Defaults to 20. Set to 0 for no maximum. If set to 1, this will guarantee in-order delivery of messages. mid is an uint16_t, max_inflight_messages (max_pending_acks) cannot be greater than 65535"),

SDATA (DTP_INTEGER,     "max_queued_bytes", SDF_WR,         0,      "Server: bytes that the QoS 1 and 2 messages waiting for a client may take in its queue, above the ones in flight: the size of their records in the store (the payload in base64 plus its fields). 0, the default: no limit. A message that arrives with that many bytes waiting is dropped, as past max_queued_messages. If both max_queued_messages and max_queued_bytes are set, messages are queued until the first limit is reached."),

SDATA (DTP_INTEGER,     "max_queued_messages",SDF_WR,       0,      "Server: the maximum number of QoS 1 or 2 messages to hold in the queue (per client) above those messages that are currently in flight. 0, the default: no maximum, the queue of a client that takes nothing grows without bound, in memory and on disk (as up to 7.33.0, when this attribute was declared and not applied, with a default of 1000). With a maximum, a message that arrives with the queue full is dropped: the subscriber does not get it, and the publisher is not told (its PUBACK or PUBCOMP says the broker took the message), so a slow QoS 1 or 2 subscriber loses what is past it. Said with one WARNING when the dropping starts and one INFO, with the count, at the first message taken with the queue empty again; counted in msgs_dropped_queue_full. With a limit set, max_inflight_messages 0 and no Receive Maximum of the client, nothing is queued and the limit bounds the messages in flight. The limits are saved with the queue: while the session has no connection the broker applies them to every message that waits for it, in flight or not. See also max_queued_bytes."),

SDATA (DTP_INTEGER,     "message_size_limit",SDF_WR,        0,      "This option sets the maximum publish payload size that the broker will allow. Received messages that exceed this size will not be accepted by the broker. This means that the message will not be forwarded on to subscribing clients, but the QoS flow will be completed for QoS 1 or QoS 2 messages. MQTT v5 clients using QoS 1 or QoS 2 will receive a PUBACK or PUBREC with the 'implementation specific error' reason code. The default value is 0, which means that all valid MQTT messages are accepted. MQTT imposes a maximum payload size of 268435455 bytes."),

SDATA (DTP_INTEGER,     "max_packet_size",  SDF_WR,         0,      "For MQTT v5 clients, it is possible to have the server send a 'maximum packet size' value that will instruct the client it will not accept MQTT packets with size greater than value bytes. This applies to the full MQTT packet, not just the payload. Setting this option to a positive value will set the maximum packet size to that number of bytes. If a client sends a packet which is larger than this value, it will be disconnected. This applies to all clients regardless of the protocol version they are using, but v3.1.1 and earlier clients will of course not have received the maximum packet size information. Defaults to 0: the limit is the one of MQTT (256 MB) or the largest memory block of the yuno, the smaller, and it is not announced. This option applies to all clients, not just those using MQTT v5, but it is not possible to notify clients using MQTT v3.1.1 or MQTT v3.1 of the limit. Setting below 20 bytes is forbidden because it is likely to interfere with normal client operation even with small payloads. A client refuses a larger packet of its broker too, before its bytes are kept, and announces the limit in its MQTT 5 CONNECT. The size is the whole packet (fixed header, Remaining Length field and the rest); over it an MQTT 5 peer gets DISCONNECT 0x95. A CONNECT is refused over 64 KB whatever this says (or over this, when smaller): it comes before the peer is authenticated."),

SDATA (DTP_BOOLEAN,     "retain_available", SDF_WR,         "1",   "If set to FALSE, then retained messages are not supported. Clients that send a message with the retain bit will be disconnected if this option is set to FALSE. Defaults to TRUE."),

SDATA (DTP_INTEGER,     "max_qos",          SDF_WR,         "2",      "Limit the QoS value allowed for clients connecting to this listener. Defaults to 2, which means any QoS can be used. Set to 0 or 1 to limit to those QoS values. This makes use of an MQTT v5 feature to notify clients of the limitation. MQTT v3.1.1 clients will not be aware of the limitation. Clients publishing to this listener with a too-high QoS will be disconnected."),

SDATA (DTP_BOOLEAN,     "allow_zero_length_clientid",SDF_WR, "1",   "MQTT 3.1.1 and MQTT 5 allow clients to connect with a zero length client id and have the broker generate a client id for them. Use this option to allow/disallow this behaviour. Defaults to TRUE."),

SDATA (DTP_INTEGER,     "max_keepalive",    SDF_WR,         "60",     "For MQTT v5 clients, the server will send a 'server keepalive' value that will override the keepalive value set by the client. Clients may only connect with keepalive less than or equal to this value, otherwise they will be sent a server keepalive telling them to use max_keepalive. Set to 0 to allow clients to set keepalive = 0 (no keepalive checks). The maximum value allowable is 65535. Defaults to 60. An MQTT v3.1 or v3.1.1 client cannot be told another value: it keeps its own, also 0 (timeout_inactivity of C_TCP closes the ones that stay silent)."),

SDATA (DTP_INTEGER,     "max_topic_alias",  SDF_WR,         "10",     "This option sets the maximum number topic aliases that an MQTT v5 client is allowed to create. This option applies per listener. Defaults to 10. Set to 0 to disallow topic aliases. The maximum value possible is 65535."),

SDATA (DTP_BOOLEAN,     "allow_anonymous",  SDF_RD,         "0",    "Server: accept every CONNECT without asking the authentication of the yuno (C_AUTHZ). A username and a password, if the client sends them, are not checked, and the client has no user and no roles. For a gate whose devices have no account. Default false: the CONNECT is authenticated (treedb_name)."),

SDATA (DTP_INTEGER,     "max_subscriptions_per_client",SDF_WR, "100", "Server: topic filters a client may hold on ONE connection, 0 no limit. Each new filter of a SUBSCRIBE past it is refused in the SUBACK (MQTT 5: 0x97 Quota exceeded; 3.1.1: 0x80 Failure) and the client is kept. Said with one WARNING per connection. In a broker the same limit is of the SESSION too: the filters a persistent session kept from its earlier connections count, and a new one past it gets the same refusal (the broker says it with one WARNING every 10 s)."),

SDATA (DTP_INTEGER,     "max_topic_filter_length",SDF_WR,   "256",  "Server: maximum length in bytes of a topic filter, 0 no limit (MQTT allows 65535). A filter of a SUBSCRIBE past it is refused in the SUBACK (MQTT 5: 0x8F Topic Filter invalid; 3.1.1: 0x80 Failure) and the client is kept. Said with one WARNING per connection. An UNSUBSCRIBE is never refused by it."),

SDATA (DTP_INTEGER,     "max_unwritten_bytes",SDF_WR,       "100000", "Server: memory that the answers of the protocol (PINGRESP, PUBACK, PUBREC, PUBREL, PUBCOMP, SUBACK, UNSUBACK...) may hold in the send queue of the transport before the reading of the peer is paused, 0 no limit. Each answer counts its size plus the ~300 bytes of its buffer. Past it, nothing more of the peer is read (rx_paused of its C_TCP) until the transport has written everything (EV_TX_READY): a peer that reads, however much it pipelines, is slowed and never dropped. A peer that takes nothing of what waits for it during timeout_close is dropped, with one WARNING. A connection holds about this of answers plus the rest of one read. The messages a broker sends to a subscriber are not answers: they do not count."),

SDATA (DTP_INTEGER,     "max_qos0_unwritten_bytes",SDF_WR,  0,      "Server: memory that may wait in the send queue of the transport of a client before the QoS 0 messages to it are dropped. 0, the default: no limit, the QoS 0 messages forwarded to a subscriber that does not read its socket wait in the transport without bound, in memory (as up to 7.33.0). What waits counts every packet for the client (its QoS 0, 1 and 2 PUBLISH and its answers): the bytes of each plus the ~300 bytes of its buffer. With a limit, a QoS 0 message that arrives with that much or more waiting is dropped: the subscriber does not get it (QoS 0, at most once), nobody else is touched, and QoS 1 and 2 messages are not dropped by it (see max_queued_messages). Said with one WARNING when the dropping starts and one INFO, with the count, at the first QoS 0 message sent with the send queue empty again; counted in msgs_dropped_qos0. The transport writes one packet per turn of the loop, so a subscriber that reads holds for a moment what the publishers sent in one turn: set it well above that (megabytes), or a burst is dropped for a client that reads."),

/*
 *  Dynamic Data
 */
SDATA (DTP_BOOLEAN,     "in_session",       SDF_VOLATIL|SDF_STATS,0,    "CONNECT mqtt done"),
SDATA (DTP_BOOLEAN,     "send_disconnect",  SDF_VOLATIL,        0,      "send DISCONNECT"),
SDATA (DTP_INTEGER,     "last_mid",         SDF_VOLATIL,        0,      "Last mid"),
SDATA (DTP_INTEGER,     "msgs_dropped_queue_full", SDF_VOLATIL|SDF_STATS, 0, "Server: QoS 1 and 2 messages to the client dropped on this connection: its queue was full (max_queued_messages, max_queued_bytes)"),
SDATA (DTP_INTEGER,     "msgs_dropped_qos0", SDF_VOLATIL|SDF_STATS, 0, "Server: QoS 0 messages to the client dropped on this connection: it did not read, and max_qos0_unwritten_bytes or more waited in the send queue of its transport"),
SDATA (DTP_INTEGER,     "msgs_lost_qos0",   SDF_VOLATIL|SDF_STATS, 0, "Server: QoS 0 messages of the client lost on this connection: the upper level did not take them. The first one is said with a WARNING, and all with an INFO at the close"),

SDATA (DTP_STRING,      "protocol_name",    SDF_VOLATIL,        0,      "Protocol name"),
SDATA (DTP_INTEGER,     "protocol_version", SDF_VOLATIL,        0,      "Protocol version"),
SDATA (DTP_BOOLEAN,     "is_bridge",        SDF_VOLATIL,        0,      "Connexion is a bridge"),
SDATA (DTP_BOOLEAN,     "assigned_id",      SDF_VOLATIL,        0,      "Auto client id"),
SDATA (DTP_STRING,      "client_id",        SDF_VOLATIL,        0,      "Client id"),

SDATA (DTP_BOOLEAN,     "clean_start",      SDF_VOLATIL,        0,      "New session"),
SDATA (DTP_INTEGER,     "session_expiry_interval",SDF_VOLATIL,  0,      "Session expiry interval in ?"),
SDATA (DTP_INTEGER,     "keepalive",        SDF_VOLATIL,        0,      "Keepalive"),
SDATA (DTP_STRING,      "auth_method",      SDF_VOLATIL,        0,      "Auth method"),
SDATA (DTP_STRING,      "auth_data",        SDF_VOLATIL|SDF_SECRET, 0,      "Auth data (in base64)"),

SDATA (DTP_INTEGER,     "msgs_out_inflight_maximum", SDF_VOLATIL,0,     "Connect property"),
SDATA (DTP_INTEGER,     "msgs_out_inflight_quota", SDF_VOLATIL, 0,      "Connect property"),
SDATA (DTP_INTEGER,     "maximum_packet_size", SDF_VOLATIL,     0,      "Connect property"),
SDATA (DTP_INTEGER,     "msgs_dropped_oversize", SDF_VOLATIL|SDF_STATS, 0, "PUBLISH packets not sent on this connection: larger than the Maximum Packet Size its peer announced. The first one is said with a WARNING"),

SDATA (DTP_BOOLEAN,     "will",             SDF_VOLATIL,        0,      "Will"),
SDATA (DTP_STRING,      "will_topic",       SDF_VOLATIL,        0,      "Will topic"),
SDATA (DTP_BOOLEAN,     "will_retain",      SDF_VOLATIL,        0,      "Will retain"),
SDATA (DTP_INTEGER,     "will_qos",         SDF_VOLATIL,        0,      "QoS"),
SDATA (DTP_INTEGER,     "will_delay_interval", SDF_VOLATIL,     0,      "Will property"),
SDATA (DTP_INTEGER,     "will_expiry_interval",SDF_VOLATIL,     0,      "Will property"),

SDATA (DTP_POINTER,     "user_data",        0,                  0,      "user data"),
SDATA (DTP_POINTER,     "user_data2",       0,                  0,      "more user data"),
SDATA (DTP_POINTER,     "subscriber",       0,                  0,      "subscriber of output-events. Default if null is parent."),
SDATA_END()
};

/*---------------------------------------------*
 *      GClass trace levels
 *---------------------------------------------*/
enum {
    TRAFFIC                     = 0x0001,
    SHOW_DECODE                 = 0x0002,
    TRAFFIC_PAYLOAD             = 0x0004,
    MESSAGES2                   = 0x0008,
};
PRIVATE const trace_level_t s_user_trace_level[16] = {
{"traffic",         "Trace input/output data (without payload"},
{"show-decode",     "Print decode"},
{"traffic-payload", "Trace payload data"},
{"messages2",       "Trace messages more simple (with icons)"},
{0, 0},
};

/*
 *  A message that the upper level acknowledges (ack_by_upper_level)
 */
typedef struct {
    DL_ITEM_FIELDS

    json_int_t ack_id;
    uint16_t mid;
    uint8_t qos;
    uint8_t reason_code;
    BOOL taken;     // the upper level has returned from it: it was not refused
    BOOL acked;     // the upper level has acknowledged it
} waiting_ack_t;

/*
 *  Of the process, not of a connection: the answer to a message of a
 *  connection that ended never acknowledges one of the next
 */
PRIVATE json_int_t last_ack_id = 0;

/*---------------------------------------------*
 *              Private data
 *---------------------------------------------*/
typedef struct _PRIVATE_DATA {
    hgobj gobj_timer;
    hgobj gobj_timer_periodic;
    BOOL iamServer;             // What side? server or client
    time_t timer_ping;          // Timer to send ping (client) or check keepalive timeout (server)
    time_t timer_check_ping;    // Timer to check ping response (client only)

    json_int_t timeout_handshake;
    json_int_t timeout_payload;
    json_int_t timeout_close;
    json_int_t timeout_periodic;
    json_int_t timeout_backup;
    time_t t_backup;

    FRAME_HEAD frame_head;
    istream_h istream_frame;
    istream_h istream_payload;

    FRAME_HEAD message_head;

    BOOL inform_on_close;
    json_t *jn_alias_list;              // incoming alias map from remote peer (alias_id -> topic)
    json_t *jn_outgoing_alias_map;      // outgoing alias map to remote peer (topic -> alias_id)
    int client_topic_alias_max;         // server mode: max aliases client accepts (from CONNECT)
    int server_topic_alias_max;         // client mode: max aliases broker accepts (from CONNACK)
    int next_outgoing_alias;            // next alias number to assign for outgoing direction

    json_t *tranger_queues;
    q2_msg_t *qmsg_in_delivery;         // of trq_in_msgs: with the upper level now, still in the queue
    tr2_queue_t *trq_in_msgs;
    tr2_queue_t *trq_out_msgs;

    /*
     *  Config
     */
    int max_inflight_bytes;
    int max_inflight_messages;
    int max_queued_bytes;
    int max_queued_messages;
    int max_packet_size;
    int message_size_limit;
    BOOL retain_available;
    BOOL allow_zero_length_clientid;
    int max_keepalive;
    int max_topic_alias;
    BOOL allow_anonymous;
    int max_subscriptions_per_client;
    int max_topic_filter_length;
    json_int_t max_unwritten_bytes;
    json_int_t max_qos0_unwritten_bytes;

    /*
     *  Dynamic data (reset per connection)
     */
    BOOL in_session;
    BOOL send_disconnect;
    const char *protocol_name;
    mqtt_protocol_t protocol_version;
    BOOL is_bridge;
    BOOL assigned_id;
    const char *client_id;
    BOOL clean_start;
    uint32_t session_expiry_interval;
    uint32_t keepalive;
    const char *auth_method;
    const char *auth_data;
    uint32_t msgs_out_inflight_maximum;
    uint32_t msgs_out_inflight_quota;
    uint32_t maximum_packet_size;
    uint16_t last_mid;
    uint32_t max_qos;

    BOOL will;
    const char *will_topic;
    BOOL will_retain;
    uint32_t will_qos;
    uint32_t will_delay_interval;
    uint32_t will_expiry_interval;
    gbuffer_t *gbuf_will_payload;
    json_t *jn_will_properties;
    int out_packet_count;

    BOOL queues_deferred;           // server: queues not open yet, see open_deferred_queues()
    json_t *jn_subscriptions;       // server: filters held on this connection (filter -> true)
    BOOL subscriptions_capped;      // server: max_subscriptions_per_client said on this connection
    BOOL filters_capped;            // server: max_topic_filter_length said on this connection
    BOOL unknown_ack_said;          // an ack of an unknown packet id said on this connection
    BOOL mid_in_use_said;           // server: a QoS 2 PUBLISH with a packet id in use said on this connection
    BOOL disconnect_received;       // the peer's DISCONNECT read, nothing after it is
    BOOL send_closing_said;         // a message refused while closing said on this connection
    BOOL too_large_said;            // server: a PUBLISH past message_size_limit said on this connection
    BOOL oversize_said;             // an outgoing PUBLISH past the peer's Maximum Packet Size said on this connection
    json_int_t msgs_dropped_oversize;   // how many of them on this connection
    BOOL acl_skipped_said;          // server: "ACL skipped, C_MQTT_BROKER service not found" said on this connection
    json_int_t msgs_lost_qos0;      // server: QoS 0 PUBLISH that the upper level did not take on this connection (the first one is said)
    BOOL tx_pending;                // a packet sent and its transport's EV_TX_READY not come yet
    BOOL drop_after_tx;             // the drop waits for the EV_TX_READY (ws_close()): a server's answers, a client's DISCONNECT
    json_int_t tx_since_check;      // server: packets handed to the transport since the last check
    json_int_t answers_since_check; // server: memory of the answers handed since the last check
    BOOL rx_hold;                   // server: the read paused until the answers are written
    BOOL rx_resume_posted;          // server: EV_RX_RESUME posted, not delivered yet
    json_t *kw_rx_held;             // server: the rest of the read paused (a copy), or NULL
    json_int_t rx_hold_queue;       // server: the send queue at the last look of the pause
    json_int_t rx_hold_tx;          // server: tx_since_check at the last look of the pause
    json_t *jn_qos2_in_mids;        // server without queues: QoS 2 packet ids waiting for PUBREL
    BOOL ack_by_upper_level;
    dl_list_t dl_waiting_acks;      // server without queues, ack_by_upper_level: messages not acknowledged yet, in their order (waiting_ack_t)
    BOOL out_queue_full;            // server: messages to the client are being dropped, its queue full (said)
    json_int_t out_queue_dropped;   // server: how many since out_queue_full
    json_int_t msgs_dropped_queue_full; // server: how many on this connection
    json_int_t tx_bytes_since_empty;    // server: memory of the packets handed to the transport since its send queue was last empty
    BOOL qos0_dropping;             // server: QoS 0 messages to the client are being dropped, it does not read (said)
    json_int_t qos0_dropped;        // server: how many since qos0_dropping
    json_int_t msgs_dropped_qos0;   // server: how many on this connection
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
    dl_init(&priv->dl_waiting_acks, gobj);
    priv->gobj_timer = gobj_create_pure_child(gobj_name(gobj), C_TIMER, 0, gobj);
    char timer_name[NAME_MAX];
    snprintf(timer_name, sizeof(timer_name), "%s-PERIODIC", gobj_name(gobj));
    priv->gobj_timer_periodic = gobj_create_pure_child(timer_name, C_TIMER, 0, gobj);

    // The maximum size of a frame header is 5 bytes.
    priv->istream_frame = istream_create(gobj, 5, 5);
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
     *  Do copy of heavy used parameters, for quick access.
     *  HACK The writable attributes must be repeated in mt_writing method.
     */
    SET_PRIV(last_mid,                  gobj_read_integer_attr)
    SET_PRIV(timeout_handshake,         gobj_read_integer_attr)
    SET_PRIV(timeout_payload,           gobj_read_integer_attr)
    SET_PRIV(timeout_close,             gobj_read_integer_attr)
    SET_PRIV(timeout_periodic,          gobj_read_integer_attr)
    SET_PRIV(timeout_backup,            gobj_read_integer_attr)
    SET_PRIV(in_session,                gobj_read_bool_attr)
    SET_PRIV(send_disconnect,           gobj_read_bool_attr)

    SET_PRIV(max_inflight_bytes,        gobj_read_integer_attr)
    SET_PRIV(max_inflight_messages,     gobj_read_integer_attr)
    SET_PRIV(max_queued_bytes,          gobj_read_integer_attr)
    SET_PRIV(max_queued_messages,       gobj_read_integer_attr)
    SET_PRIV(max_packet_size,           gobj_read_integer_attr)
    SET_PRIV(message_size_limit,        gobj_read_integer_attr)
    SET_PRIV(retain_available,          gobj_read_bool_attr)
    SET_PRIV(max_qos,                   gobj_read_integer_attr)
    SET_PRIV(allow_zero_length_clientid,gobj_read_bool_attr)
    SET_PRIV(max_keepalive,             gobj_read_integer_attr)
    SET_PRIV(max_topic_alias,           gobj_read_integer_attr)
    SET_PRIV(allow_anonymous,           gobj_read_bool_attr)
    SET_PRIV(max_subscriptions_per_client, gobj_read_integer_attr)
    SET_PRIV(max_topic_filter_length,   gobj_read_integer_attr)
    SET_PRIV(max_unwritten_bytes,       gobj_read_integer_attr)
    SET_PRIV(max_qos0_unwritten_bytes,  gobj_read_integer_attr)

    SET_PRIV(protocol_name,             gobj_read_str_attr)
    SET_PRIV(protocol_version,          gobj_read_integer_attr)
    SET_PRIV(is_bridge,                 gobj_read_bool_attr)
    SET_PRIV(assigned_id,               gobj_read_bool_attr)
    SET_PRIV(client_id,                 gobj_read_str_attr)
    SET_PRIV(clean_start,               gobj_read_bool_attr)
    SET_PRIV(session_expiry_interval,   gobj_read_integer_attr)
    SET_PRIV(keepalive,                 gobj_read_integer_attr)
    SET_PRIV(auth_method,               gobj_read_str_attr)
    SET_PRIV(auth_data,                 gobj_read_str_attr)

    SET_PRIV(msgs_out_inflight_maximum, gobj_read_integer_attr)
    SET_PRIV(msgs_out_inflight_quota,   gobj_read_integer_attr)
    SET_PRIV(maximum_packet_size,       gobj_read_integer_attr)

    SET_PRIV(will,                      gobj_read_bool_attr)
    SET_PRIV(will_topic,                gobj_read_str_attr)
    SET_PRIV(will_retain,               gobj_read_bool_attr)
    SET_PRIV(will_qos,                  gobj_read_integer_attr)
    SET_PRIV(will_delay_interval,       gobj_read_integer_attr)
    SET_PRIV(will_expiry_interval,      gobj_read_integer_attr)

    SET_PRIV(tranger_queues,            gobj_read_pointer_attr)
    SET_PRIV(ack_by_upper_level,        gobj_read_bool_attr)
}

/***************************************************************************
 *      Framework Method writing
 ***************************************************************************/
PRIVATE void mt_writing(hgobj gobj, const char *path)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    IF_EQ_SET_PRIV(last_mid,                    gobj_read_integer_attr)
    ELIF_EQ_SET_PRIV(timeout_handshake,         gobj_read_integer_attr)
    ELIF_EQ_SET_PRIV(timeout_payload,           gobj_read_integer_attr)
    ELIF_EQ_SET_PRIV(timeout_close,             gobj_read_integer_attr)
    ELIF_EQ_SET_PRIV(timeout_periodic,          gobj_read_integer_attr)
    ELIF_EQ_SET_PRIV(timeout_backup,            gobj_read_integer_attr)
    ELIF_EQ_SET_PRIV(in_session,                gobj_read_bool_attr)
    ELIF_EQ_SET_PRIV(send_disconnect,           gobj_read_bool_attr)

    ELIF_EQ_SET_PRIV(max_inflight_bytes,        gobj_read_integer_attr)
    ELIF_EQ_SET_PRIV(max_inflight_messages,     gobj_read_integer_attr)
    ELIF_EQ_SET_PRIV(max_queued_bytes,          gobj_read_integer_attr)
    ELIF_EQ_SET_PRIV(max_queued_messages,       gobj_read_integer_attr)
    ELIF_EQ_SET_PRIV(max_packet_size,           gobj_read_integer_attr)
    ELIF_EQ_SET_PRIV(message_size_limit,        gobj_read_integer_attr)
    ELIF_EQ_SET_PRIV(retain_available,          gobj_read_bool_attr)
    ELIF_EQ_SET_PRIV(max_qos,                   gobj_read_integer_attr)
    ELIF_EQ_SET_PRIV(allow_zero_length_clientid,gobj_read_bool_attr)
    ELIF_EQ_SET_PRIV(max_keepalive,             gobj_read_integer_attr)
    ELIF_EQ_SET_PRIV(max_topic_alias,           gobj_read_integer_attr)
    ELIF_EQ_SET_PRIV(max_subscriptions_per_client, gobj_read_integer_attr)
    ELIF_EQ_SET_PRIV(max_topic_filter_length,   gobj_read_integer_attr)
    ELIF_EQ_SET_PRIV(max_unwritten_bytes,       gobj_read_integer_attr)
    ELIF_EQ_SET_PRIV(max_qos0_unwritten_bytes,  gobj_read_integer_attr)

    ELIF_EQ_SET_PRIV(protocol_name,             gobj_read_str_attr)
    ELIF_EQ_SET_PRIV(protocol_version,          gobj_read_integer_attr)
    ELIF_EQ_SET_PRIV(is_bridge,                 gobj_read_bool_attr)
    ELIF_EQ_SET_PRIV(assigned_id,               gobj_read_bool_attr)
    ELIF_EQ_SET_PRIV(client_id,                 gobj_read_str_attr)
    ELIF_EQ_SET_PRIV(clean_start,               gobj_read_bool_attr)
    ELIF_EQ_SET_PRIV(session_expiry_interval,   gobj_read_integer_attr)
    ELIF_EQ_SET_PRIV(keepalive,                 gobj_read_integer_attr)
    ELIF_EQ_SET_PRIV(auth_method,               gobj_read_str_attr)
    ELIF_EQ_SET_PRIV(auth_data,                 gobj_read_str_attr)

    ELIF_EQ_SET_PRIV(msgs_out_inflight_maximum, gobj_read_integer_attr)
    ELIF_EQ_SET_PRIV(msgs_out_inflight_quota,   gobj_read_integer_attr)
    ELIF_EQ_SET_PRIV(maximum_packet_size,       gobj_read_integer_attr)

    ELIF_EQ_SET_PRIV(will,                      gobj_read_bool_attr)
    ELIF_EQ_SET_PRIV(will_topic,                gobj_read_str_attr)
    ELIF_EQ_SET_PRIV(will_retain,               gobj_read_bool_attr)
    ELIF_EQ_SET_PRIV(will_qos,                  gobj_read_integer_attr)
    ELIF_EQ_SET_PRIV(will_delay_interval,       gobj_read_integer_attr)
    ELIF_EQ_SET_PRIV(will_expiry_interval,      gobj_read_integer_attr)

    ELIF_EQ_SET_PRIV(tranger_queues,            gobj_read_pointer_attr)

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
            json_t *kw = json_pack("{s:s, s:s}",
                "cert_pem", gobj_read_str_attr(gobj, "cert_pem"),
                "url", gobj_read_str_attr(gobj, "url")
            );

#ifdef ESP_PLATFORM
            bottom_gobj = gobj_create_pure_child(gobj_name(gobj), C_ESP_TRANSPORT, kw, gobj);
#endif
#ifdef __linux__
            bottom_gobj = gobj_create_pure_child(gobj_name(gobj), C_TCP, kw, gobj);
#endif
            gobj_set_bottom_gobj(gobj, bottom_gobj);
            //gobj_write_str_attr(bottom_gobj, "tx_ready_event_name", 0);
        }

        gobj_start(bottom_gobj);
    }

    restore_client_attributes(gobj);

    return 0;
}

/***************************************************************************
 *      Framework Method stop
 ***************************************************************************/
PRIVATE int mt_stop(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    clear_timeout(priv->gobj_timer);
    clear_timeout(priv->gobj_timer_periodic);

    hgobj tcp0 = gobj_bottom_gobj(gobj);
    if(tcp0) {
        if(gobj_is_running(tcp0)) {
            gobj_stop(tcp0);
        }
    }

    return 0;
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->istream_frame) {
        istream_destroy(priv->istream_frame);
        priv->istream_frame = 0;
    }
    if(priv->istream_payload) {
        istream_destroy(priv->istream_payload);
        priv->istream_payload = 0;
    }
    JSON_DECREF(priv->jn_alias_list)
    JSON_DECREF(priv->jn_outgoing_alias_map)
    JSON_DECREF(priv->jn_subscriptions)
    JSON_DECREF(priv->jn_qos2_in_mids)
    dl_flush(&priv->dl_waiting_acks, gbmem_free);
    release_held_read(gobj);

    /*
     *  Queues still open at the end: a connection dropped whose transport
     *  was still stopping (timeout_stop_tx) when the yuno ended, so its
     *  EV_DISCONNECTED never came. Only freed: the timeranger may be gone,
     *  and the broker deletes the topics of a session not kept at its next
     *  CONNECT. Up to 7.30.26 they leaked ("system memory not free"), with
     *  every QoS 1 or 2 message they held
     */
    if(priv->trq_in_msgs) {
        tr2q_close(priv->trq_in_msgs);
        priv->trq_in_msgs = NULL;
    }
    if(priv->trq_out_msgs) {
        tr2q_close(priv->trq_out_msgs);
        priv->trq_out_msgs = NULL;
    }
}




                    /***************************
                     *      Commands
                     ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_help(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    KW_INCREF(kw);
    json_t *jn_resp = gobj_build_cmds_doc(gobj, kw);
    return msg_iev_build_response(
        gobj,
        0,
        jn_resp,
        0,
        0,
        kw  // owned
    );
}




                    /***************************
                     *      Local Methods
                     ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void restore_client_attributes(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->iamServer) {
        return;
    }
    gobj_write_str_attr(gobj, "client_id", gobj_read_str_attr(gobj, "mqtt_client_id"));
}

/***************************************************************************
 *  The message of a queue with this packet id. A protocol without queues
 *  (tranger_queues NULL, a gate) has no message waiting in either
 *  direction, so an ack of the peer finds nothing: up to 7.30.25 the
 *  lookup walked the NULL queue, and a PUBACK, PUBREC, PUBCOMP or PUBREL
 *  of any peer crashed the yuno.
 ***************************************************************************/
PRIVATE q2_msg_t *find_msg_by_mid(tr2_queue_t *trq, uint16_t mid)
{
    if(!trq) {
        return NULL;
    }
    return tr2q_get_by_mid(trq, mid);
}

/***************************************************************************
 *  HACK input queues will use only inflight messages
 *       output queues will use both inflight and queued messages
 ***************************************************************************/
PRIVATE int open_queues(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char queue_name[NAME_MAX];

    /*
     *  Input messages
     */
    build_queue_name(
        queue_name,
        sizeof(queue_name),
        priv->client_id,
        mqtt_md_in
    );

    priv->trq_in_msgs = tr2q_open(
        priv->tranger_queues,
        queue_name,
        "tm",
        0,  // system_flag
        priv->max_inflight_messages,
        gobj_read_integer_attr(gobj, "backup_queue_size")
    );

    if(gobj_trace_level(gobj) & MESSAGES2) {
        tr2q_set_verbose(priv->trq_in_msgs, TRUE);
    }
    tr2q_load(priv->trq_in_msgs);

    /*
     *  Output messages
     */
    build_queue_name(
        queue_name,
        sizeof(queue_name),
        priv->client_id,
        mqtt_md_out
    );

    /*
     *  Use client's receive-maximum if set, otherwise server's max_inflight_messages.
     *  If both are set, use the smaller of the two.
     */
    int out_max_inflight = priv->max_inflight_messages;
    if(priv->msgs_out_inflight_maximum > 0) {
        if(out_max_inflight == 0 || (int)priv->msgs_out_inflight_maximum < out_max_inflight) {
            out_max_inflight = (int)priv->msgs_out_inflight_maximum;
        }
    }

    priv->trq_out_msgs = tr2q_open(
        priv->tranger_queues,
        queue_name,
        "tm",
        0,  // system_flag
        out_max_inflight,
        gobj_read_integer_attr(gobj, "backup_queue_size")
    );

    if(gobj_trace_level(gobj) & MESSAGES2) {
        tr2q_set_verbose(priv->trq_out_msgs, TRUE);
    }
    tr2q_load(priv->trq_out_msgs);

    if(priv->iamServer && priv->trq_out_msgs) {
        /*
         *  Saved with the queue: the broker applies them while the session
         *  has no connection
         */
        tr2q_set_queued_limits(
            priv->trq_out_msgs,
            (priv->max_queued_messages > 0)? (size_t)priv->max_queued_messages : 0,
            (priv->max_queued_bytes > 0)? (size_t)priv->max_queued_bytes : 0
        );
    }

    return 0;
}

/***************************************************************************
 *  Server: the queues of a NEW session that ends with its connection (MQTT
 *  5: Session Expiry 0; MQTT 3.1.1: clean session) are not opened at its
 *  CONNECT, but here, at its first outgoing QoS 1 or 2 message, or incoming
 *  QoS 2 (an incoming QoS 1 is acknowledged at once and queued nowhere).
 *  Opening them creates two topics in the store (directories, files,
 *  durable writes, a watcher each) and its close deletes them: more than
 *  300 system calls and 4 fsync for each connection, also for the clients
 *  that only ever use QoS 0. Nothing can wait in them before that message: the
 *  session is new (the broker deleted what a previous one of the client id
 *  left), and a session with Session Expiry 0 cannot become persistent
 *  [MQTT-3.14.2.2.2]. Until they are open every reader finds no message,
 *  as in queues open and empty.
 ***************************************************************************/
PRIVATE void open_deferred_queues(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->queues_deferred) {
        priv->queues_deferred = FALSE;
        if(priv->tranger_queues) {
            open_queues(gobj);
        }
    }
}

/***************************************************************************
 *  Does the session of the connection end with it? As a server: in MQTT 5
 *  when its Session Expiry Interval is 0 at the close (a DISCONNECT may
 *  have changed it [MQTT-3.14.2.2.2]), in MQTT 3.1.1 when it has a clean
 *  session (read at the CONNECT as an expiry of 0; otherwise one that never
 *  ends). Clean Start of MQTT 5 cleans at the CONNECT only [MQTT-3.1.2-4]:
 *  up to 7.30.26 it ended the session at the close too, and a session with
 *  Clean Start 1 and Session Expiry > 0 lost its queued messages at each
 *  close. As a client, its clean_start (not set by the client itself).
 ***************************************************************************/
PRIVATE BOOL session_ends_with_connection(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->iamServer) {
        return (priv->session_expiry_interval == 0)? TRUE : FALSE;
    }
    return priv->clean_start;
}

/***************************************************************************
 *  Close the queues of the connection, and delete their topics when
 *  delete_topics: its session ends with it (session_ends_with_connection()),
 *  or a take-over by a connection that does not keep it ("delete_session"
 *  of the broker's EV_DROP). A take-over that KEEPS the session closes them
 *  without deleting: the topics are the new connection's. Up to 7.30.26 a
 *  take-over with a clean session left the topics of a persistent session,
 *  and the new connection, opening them, got the old session's messages
 *  [MQTT-3.1.2-4] (5.0), [MQTT-3.1.2-6] (3.1.1); and the close of a
 *  connection taken over keeping its session deleted, when it had come
 *  with Clean Start 1, the topics the new connection had open (its queue
 *  then read a freed topic every second: an ERROR, or a crash).
 *
 *  A close can come inside the delivery of an incoming QoS 2 message (its
 *  client is a subscriber too, and the send to it failed): the message is
 *  with the upper level, so it leaves the queue here, or the PUBREL of the
 *  next connection delivers it again, as up to 7.44.5.
 ***************************************************************************/
PRIVATE void close_queues(hgobj gobj, BOOL delete_topics)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char queue_name[NAME_MAX];
    delete_topics = delete_topics && priv->tranger_queues;

    /*
     *  Queues not opened yet are not opened after their close: the
     *  connection is going, and after a take-over the topics of the client
     *  id are the taker's
     */
    priv->queues_deferred = FALSE;

    if(priv->trq_in_msgs) {
        if(priv->qmsg_in_delivery && !delete_topics) {
            tr2q_unload_msg(priv->qmsg_in_delivery, 0);
        }
        priv->qmsg_in_delivery = NULL;
        tr2q_close(priv->trq_in_msgs);

        if(delete_topics) {
            /*
             *  Delete the queues if it's not a persistent session
             */

            /*
             *  Input messages
             */
            build_queue_name(
                queue_name,
                sizeof(queue_name),
                priv->client_id,
                mqtt_md_in
            );

            tranger2_delete_topic(
                priv->tranger_queues,
                queue_name
            );
        }

        priv->trq_in_msgs = NULL;
    }

    if(priv->trq_out_msgs) {
        tr2q_close(priv->trq_out_msgs);

        if(delete_topics) {
            /*
             *  Delete the queues if it's not a persistent session
             */

            /*
             *  Output messages
             */
            build_queue_name(
                queue_name,
                sizeof(queue_name),
                priv->client_id,
                mqtt_md_out
            );
            tranger2_delete_topic(
                priv->tranger_queues,
                queue_name
            );
        }

        priv->trq_out_msgs = NULL;
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int message__out_update(
    hgobj gobj,
    uint16_t mid,
    enum mqtt_msg_state state,
    int qos
) {
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    tr2_queue_t *trq = priv->trq_out_msgs;

    q2_msg_t *qmsg = find_msg_by_mid(trq, mid);
    if(qmsg) {
        int msg_qos = msg_flag_get_qos_level(qmsg);
        if(msg_qos != qos) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "QoS mismatch",
                "client_id",    "%s", priv->client_id,
                "mid",          "%d", (int)mid,
                "msg_qos",      "%d", msg_qos,
                "expected_qos", "%d", qos,
                "peername",     "%s", peer_of(gobj),
                NULL
            );
            return MQTT_ERR_PROTOCOL;
        }
        msg_flag_set_state(qmsg, state);
        tr2q_save_hard_mark(qmsg, qmsg->md_record.user_flag);
        return MQTT_ERR_SUCCESS;
    }

    /*
     *  A PUBREC of a packet id we never used, or already released: the
     *  peer's. The caller, handle__pubrec(), says it as a WARNING (client_id,
     *  mid, peername) and answers PUBREL, as db__message_update_outgoing()
     *  does on the server side. Up to 7.25.20 it was also an ERROR here,
     *  with a stack trace.
     */
    return MQTT_ERR_NOT_FOUND;
}

/***************************************************************************
 *  The packet id of an output message: taken from its rowid in the queue of
 *  the client, so it is the same at every send, after a reconnect and after a
 *  restart of the broker [MQTT-4.4.0-1] (resend "using their original Packet
 *  Identifiers"), with nothing to save. Unique while the oldest message in
 *  flight is less than 65535 messages old: a client that never acknowledges
 *  one of them, and acknowledges the 65535 next ones, gets its id again. The
 *  outgoing packet ids of a server number only its QoS 1/2
 *  PUBLISHes. Up to 7.31.1 a new one was generated at each send, and a
 *  redelivery after a reconnect came with another id
 ***************************************************************************/
PRIVATE uint16_t out_msg_mid(q2_msg_t *qmsg)
{
    qmsg->mid = (uint16_t)(((uint64_t)(qmsg->rowid - 1) % 65535) + 1);
    return qmsg->mid;
}

/***************************************************************************
 *  Send the output messages in flight that were not sent (and, with
 *  `redeliver`, send again the unacknowledged ones). Return how many were
 *  discarded because they expired before they were sent.
 *
 *  A message with the state of one already sent and no packet id was sent in
 *  another connection, not in this one: it was loaded as queued, because the
 *  window of this connection is smaller, and it is sent again when it goes in
 *  flight. Up to 7.44.5 only `redeliver`, once at the start, sent them: it
 *  held its slot, never sent, to the end of the connection.
 *
 *  A send can end the connection on the spot (a transport that fails closes
 *  inside the write), and the close frees the queues and their messages:
 *  nothing of the queue is touched after a send that left another one, or
 *  none, in its place. The state of the message stays as it was on disk: it
 *  is sent again in the next connection.
 ***************************************************************************/
PRIVATE int send_out_inflight(hgobj gobj, BOOL redeliver)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    tr2_queue_t *trq = priv->trq_out_msgs;
    int expired = 0;

    q2_msg_t *qmsg, *next;
    Q2MSG_FOREACH_FORWARD_INFLIGHT_SAFE(trq, qmsg, next) {
        int qos = msg_flag_get_qos_level(qmsg);
        mqtt_msg_state_t state = msg_flag_get_state(qmsg);
        BOOL send_again = redeliver || qmsg->mid == 0;

        if(qos > 0 && state == mqtt_ms_invalid) {
            /*
             *  Assign mid and update state
             */
            uint16_t mid = out_msg_mid(qmsg);

            /*
             *  Get message content and send PUBLISH
             */
            json_t *kw_msg = tr2q_msg_json(qmsg);
            if(!kw_msg) {
                gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_INTERNAL,
                    "msg",          "%s", "No message content in queue entry",
                    "mid",          "%d", (int)mid,
                    NULL
                );
                continue;
            }
            const char *topic = kw_get_str(gobj, kw_msg, "topic", "", 0);
            gbuffer_t *gbuf = (gbuffer_t *)(uintptr_t)kw_get_int(
                gobj, kw_msg, "gbuffer", 0, 0
            );
            BOOL retain = kw_get_bool(gobj, kw_msg, "retain", 0, 0);
            BOOL dup = msg_flag_get_dup(qmsg);
            json_t *properties = kw_get_dict(gobj, kw_msg, "properties", 0, 0);
            uint32_t expiry_interval = (uint32_t)kw_get_int(
                gobj, kw_msg, "expiry_interval", 0, 0
            );

            /*
             *  [MQTT-3.3.2-18] Check message expiry and adjust interval.
             *  The Server MUST delete the message if the expiry has passed.
             *  The Server MUST set the Message Expiry Interval to the received
             *  value minus the time that the message has been waiting in the Server.
             */
            if(expiry_interval > 0) {
                time_t msg_time = (time_t)kw_get_int(gobj, kw_msg, "tm", 0, 0);
                time_t now = mqtt_time();
                time_t elapsed = now - msg_time;
                if(elapsed >= (time_t)expiry_interval) {
                    // Message has expired, discard it
                    tr2q_unload_msg(qmsg, 0);
                    expired++;
                    continue;
                }
                expiry_interval = expiry_interval - (uint32_t)elapsed;
            }

            /*
             *  What is first? send the message or save his state in disk
             */
            int ret = send__publish(
                gobj,
                mid,
                topic,
                gbuf,       // notowned
                (uint8_t)qos,
                retain,
                dup,
                properties, // not owned
                expiry_interval
            );
            if(priv->trq_out_msgs != trq) {
                return expired; // the send closed the connection: the queue is gone
            }
            if(ret == MQTT_ERR_OVERSIZE_PACKET) {
                // Error already logged. Out of the queue: tried again it took a new mid each time
                tr2q_unload_msg(qmsg, 0);
                continue;
            }
            if(ret == 0) {
                // Message sent, save state
                mqtt_msg_state_t new_state;
                if(qos == 1) {
                    new_state = mqtt_ms_wait_for_puback;
                } else {
                    new_state = mqtt_ms_wait_for_pubrec;
                }
                msg_flag_set_state(qmsg, new_state);
                tr2q_save_hard_mark(qmsg, qmsg->md_record.user_flag);
            }

        } else if(send_again && (state == mqtt_ms_wait_for_puback || state == mqtt_ms_wait_for_pubrec)) {
            /*
             *  [MQTT-4.4.0-1] Redeliver unacknowledged PUBLISH on reconnect,
             *  with its original packet id and DUP=1
             */
            uint16_t mid = out_msg_mid(qmsg);

            json_t *kw_msg = tr2q_msg_json(qmsg);
            if(!kw_msg) {
                gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_INTERNAL,
                    "msg",          "%s", "No message content for redelivery",
                    "mid",          "%d", (int)mid,
                    NULL
                );
                continue;
            }
            const char *topic = kw_get_str(gobj, kw_msg, "topic", "", 0);
            gbuffer_t *gbuf = (gbuffer_t *)(uintptr_t)kw_get_int(
                gobj, kw_msg, "gbuffer", 0, 0
            );
            BOOL retain = kw_get_bool(gobj, kw_msg, "retain", 0, 0);
            json_t *properties = kw_get_dict(gobj, kw_msg, "properties", 0, 0);
            uint32_t expiry_interval = (uint32_t)kw_get_int(
                gobj, kw_msg, "expiry_interval", 0, 0
            );

            /*
             *  Check message expiry and adjust interval for redelivery
             */
            if(expiry_interval > 0) {
                time_t msg_time = (time_t)kw_get_int(gobj, kw_msg, "tm", 0, 0);
                time_t now = mqtt_time();
                time_t elapsed = now - msg_time;
                if(elapsed >= (time_t)expiry_interval) {
                    // Message has expired, discard it
                    tr2q_unload_msg(qmsg, 0);
                    expired++;
                    continue;
                }
                expiry_interval = expiry_interval - (uint32_t)elapsed;
            }

            int ret = send__publish(
                gobj,
                mid,
                topic,
                gbuf,       // notowned
                (uint8_t)qos,
                retain,
                TRUE,       // DUP=1 for redelivery
                properties, // not owned
                expiry_interval
            );
            if(priv->trq_out_msgs != trq) {
                return expired; // the send closed the connection: the queue is gone
            }
            if(ret == MQTT_ERR_OVERSIZE_PACKET) {
                // Error already logged. The peer of this connection announced a smaller maximum
                tr2q_unload_msg(qmsg, 0);
                continue;
            }
            tr2q_save_hard_mark(qmsg, qmsg->md_record.user_flag);

        } else if(send_again && state == mqtt_ms_wait_for_pubcomp) {
            /*
             *  [MQTT-4.4.0-1] Redeliver PUBREL on reconnect
             */
            send__pubrel(gobj, out_msg_mid(qmsg), NULL);
            if(priv->trq_out_msgs != trq) {
                return expired; // the send closed the connection: the queue is gone
            }
            tr2q_save_hard_mark(qmsg, qmsg->md_record.user_flag);
        }
    }

    return expired;
}

/***************************************************************************
 *  Release output messages to the in-flight list and send them.
 *
 *  A message that expired before it was sent is discarded, and its slot
 *  goes to the next queued one: the queued messages go in flight while
 *  there is room, and are sent in the next pass (only the first pass
 *  redelivers). Up to 7.25.4 nothing was moved from the queued list after
 *  an expiry: the queued messages waited for more traffic, and with
 *  nothing in flight the periodic backup re-created the topic under them.
 ***************************************************************************/
PRIVATE int message__release_to_inflight(hgobj gobj, enum mqtt_msg_direction dir, BOOL redeliver)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(dir == mqtt_md_out && priv->trq_out_msgs) {
        int expired;
        do {
            db__message_write_queued_out(gobj);
            expired = send_out_inflight(gobj, redeliver);
            redeliver = FALSE;
        } while(expired > 0 && priv->trq_out_msgs && tr2q_queued_size(priv->trq_out_msgs) > 0);
    }

    return 0;
}

/***************************************************************************
 *  Enqueue a message in the input or output queue
 *
 *  Return -1 if the queue did not save it: it is in no queue, and who gave
 *  it must know (it was not said up to 7.44.5)
 ***************************************************************************/
PRIVATE int message__queue(
    hgobj gobj,
    json_t *kw_mqtt_msg, // owned
    mqtt_msg_direction_t dir,
    uint16_t user_flag
) {
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    q2_msg_t *qmsg = tr2q_append(
        dir == mqtt_md_out? priv->trq_out_msgs : priv->trq_in_msgs,
        0,              // __t__ if 0 then the time will be set by TimeRanger with now time
        kw_mqtt_msg,    // owned
        user_flag       // extra flags in addition to TRQ_MSG_PENDING
    );
    if(!qmsg) {
        return -1;  // Error already logged
    }

    return message__release_to_inflight(gobj, dir, FALSE);
}

/***************************************************************************
 *  Server: may one more QoS 0 message be handed to the transport of the
 *  client? A QoS 0 message is not queued by the protocol: it goes to the
 *  send queue of the transport at once, and the transport of a subscriber
 *  that does not read its socket keeps every one of them, in memory,
 *  without bound (10000 of 100 bytes hold 4.6 MB). The transport cannot
 *  bound it: it does not know which packet may be lost (its max_tx_queue
 *  discards the oldest, an answer or a QoS 1 PUBLISH as well). The
 *  protocol knows: QoS 0 is at most once.
 *
 *  With max_qos0_unwritten_bytes (0, the default: no limit, as up to
 *  7.33.0) the message is dropped when the transport holds that much or
 *  more: the bytes of what waits (cur_tx_bytes) plus the cost of the
 *  buffer of each packet (cur_tx_queue). As mosquitto's
 *  db__ready_for_flight() does for QoS 0, with the packets waiting for the
 *  socket; here in bytes, and with a limit of its own, because the
 *  transport writes one packet per turn of the loop and a subscriber that
 *  reads holds for a moment what was published in one turn.
 *
 *  The transport is asked only when what was handed to it since its queue
 *  was last empty (tx_bytes_since_empty, never less than what it holds)
 *  is over the limit: a client that reads costs a comparison.
 *
 *  Said ONCE when the dropping starts (a WARNING: the peer makes it) and
 *  counted; one INFO with the count at the first QoS 0 message sent with
 *  the send queue empty again, and the next dropping is said again. A
 *  client that reads slowly, whose queue moves around the limit, loses
 *  some messages and gets others, with that one WARNING.
 ***************************************************************************/
PRIVATE BOOL tx_ready_for_qos0(hgobj gobj, const char *topic)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->max_qos0_unwritten_bytes <= 0) {
        return TRUE;
    }

    json_int_t unwritten_packets = 0;
    json_int_t unwritten_bytes = 0;
    if(priv->tx_bytes_since_empty >= priv->max_qos0_unwritten_bytes) {
        hgobj bottom = gobj_bottom_gobj(gobj);
        if(!bottom || !gobj_has_attr(bottom, "cur_tx_queue") || !gobj_has_attr(bottom, "cur_tx_bytes")) {
            priv->tx_bytes_since_empty = 0;     // a transport with no send queue to read: no bound
            return TRUE;
        }
        unwritten_packets = gobj_read_integer_attr(bottom, "cur_tx_queue");
        unwritten_bytes = gobj_read_integer_attr(bottom, "cur_tx_bytes");
        json_int_t held = unwritten_bytes + unwritten_packets * (json_int_t)ANSWER_BUFFER_COST;
        if(held >= priv->max_qos0_unwritten_bytes) {
            priv->qos0_dropped++;
            priv->msgs_dropped_qos0++;
            gobj_write_integer_attr(gobj, "msgs_dropped_qos0", priv->msgs_dropped_qos0);
            if(!priv->qos0_dropping) {
                priv->qos0_dropping = TRUE;
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_MQTT,
                    "msg",          "%s", "Mqtt: the client does not read, QoS 0 messages to it past max_qos0_unwritten_bytes dropped",
                    "client_id",    "%s", SAFE_PRINT(priv->client_id),
                    "peername",     "%s", peer_of(gobj),
                    "topic",        "%.64s", topic,
                    "unwritten_packets", "%ld", (long)unwritten_packets,
                    "unwritten_bytes", "%ld", (long)unwritten_bytes,
                    "max_qos0_unwritten_bytes", "%ld", (long)priv->max_qos0_unwritten_bytes,
                    NULL
                );
            }
            return FALSE;
        }
        priv->tx_bytes_since_empty = held;  // what the transport holds now
    }

    if(priv->qos0_dropping && priv->tx_bytes_since_empty == 0) {
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt: the client reads again, QoS 0 messages no longer dropped",
            "client_id",    "%s", SAFE_PRINT(priv->client_id),
            "peername",     "%s", peer_of(gobj),
            "dropped",      "%ld", (long)priv->qos0_dropped,
            NULL
        );
        priv->qos0_dropping = FALSE;
        priv->qos0_dropped = 0;
    }
    return TRUE;
}

/***************************************************************************
 *  Server: is there room in the queue of the client for one more QoS 1 or
 *  2 message? (mosquitto's db__message_insert: in flight, else queued
 *  while db__ready_for_queue, else dropped). Asked BEFORE the message is
 *  appended: a message dropped takes no record, so no packet id.
 *
 *  A subscriber that does not acknowledge, or does not read, fills its
 *  queue: max_inflight_messages (or its Receive Maximum) in flight, and
 *  max_queued_messages / max_queued_bytes waiting, on disk. Past that the
 *  message is dropped here, and the caller releases it. The publisher is
 *  not told: its PUBACK or PUBCOMP says the broker took the message, and
 *  the other subscribers get it. Said ONCE when the dropping starts (a
 *  WARNING: the peer makes it) and counted; one INFO with the count at the
 *  first message taken with the queue empty again, and the next dropping
 *  is said again. With no limit (0 and 0, the default) nothing is asked
 *  and the queue grows without bound, as it did up to 7.33.0, when the
 *  two limits were declared and never asked.
 ***************************************************************************/
PRIVATE BOOL out_queue_ready(hgobj gobj, const char *topic, int qos)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    tr2_queue_t *trq = priv->trq_out_msgs;

    size_t max_queued_messages = (priv->max_queued_messages > 0)? (size_t)priv->max_queued_messages : 0;
    size_t max_queued_bytes = (priv->max_queued_bytes > 0)? (size_t)priv->max_queued_bytes : 0;
    tr2q_set_queued_limits(trq, max_queued_messages, max_queued_bytes);     // written while connected: saved now

    if(tr2q_ready_for_queue(trq)) {
        if(priv->out_queue_full && tr2q_queued_size(trq) == 0 &&
                (trq->max_inflight_messages > 0 || tr2q_inflight_size(trq) == 0)) {
            gobj_log_info(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "Mqtt: the queue of the client is empty again, messages no longer dropped",
                "client_id",    "%s", SAFE_PRINT(priv->client_id),
                "peername",     "%s", peer_of(gobj),
                "dropped",      "%ld", (long)priv->out_queue_dropped,
                NULL
            );
            priv->out_queue_full = FALSE;
            priv->out_queue_dropped = 0;
        }
        return TRUE;
    }

    priv->out_queue_dropped++;
    priv->msgs_dropped_queue_full++;
    gobj_write_integer_attr(gobj, "msgs_dropped_queue_full", priv->msgs_dropped_queue_full);
    if(!priv->out_queue_full) {
        priv->out_queue_full = TRUE;
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt: messages to the client past max_queued_messages or max_queued_bytes, dropped",
            "client_id",    "%s", SAFE_PRINT(priv->client_id),
            "peername",     "%s", peer_of(gobj),
            "topic",        "%.64s", topic,
            "qos",          "%d", qos,
            "in_flight",    "%ld", (long)tr2q_inflight_size(trq),
            "queued",       "%ld", (long)tr2q_queued_size(trq),
            "queued_bytes", "%ld", (long)trq->queued_bytes,
            "max_queued_messages", "%ld", (long)max_queued_messages,
            "max_queued_bytes", "%ld", (long)max_queued_bytes,
            NULL
        );
    }
    return FALSE;
}

/***************************************************************************
 *  Find the message with 'mid',
 *      dequeue
 *      return the message
 ***************************************************************************/
PRIVATE int message__remove(
    hgobj gobj,
    uint16_t mid,
    mqtt_msg_direction_t dir,
    int qos,
    json_t **pmsg
) {
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    if(pmsg) {
        *pmsg = NULL;
    }

    q2_msg_t *msg;
    if(dir == mqtt_md_out) {
        msg = find_msg_by_mid(priv->trq_out_msgs, mid);

    } else {
        msg = find_msg_by_mid(priv->trq_in_msgs, mid);
    }

    if(msg) {
        /*
         *  The qos LEVEL of the message, as the caller's: up to 7.25.4 its
         *  flag bits were compared (mqtt_m_qos2 is 32), and every QoS 2
         *  PUBREL of a client logged "QoS mismatch"
         */
        int msg_qos = msg_flag_get_qos_level(msg);
        if(msg_qos != qos) {
            /*
             *  Like mosquitto: an ack of another QoS is a protocol error of
             *  the peer, and the message is NOT delivered by it. Up to
             *  7.25.4 it was an ERROR, and the message was removed.
             */
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "QoS mismatch",
                "client_id",    "%s", priv->client_id,
                "peername",     "%s", peer_of(gobj),
                "mid",          "%d", (int)mid,
                "msg_qos",      "%d", msg_qos,
                "expected_qos", "%d", qos,
                NULL
            );
            return MQTT_ERR_PROTOCOL;
        }
        json_t *kw = tr2q_msg_json(msg);
        if(pmsg) {
            *pmsg = kw_incref(kw);
        }
        tr2q_unload_msg(msg, 0);
        return MQTT_ERR_SUCCESS;
    } else {
        return MQTT_ERR_NOT_FOUND;
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int message__delete(
    hgobj gobj,
    uint16_t mid,
    enum mqtt_msg_direction dir,
    int qos
) {
    json_t *kw_mqtt_msg;

    int rc = message__remove(gobj, mid, dir, qos, &kw_mqtt_msg);
    if(rc == MQTT_ERR_SUCCESS) {
        KW_DECREF(kw_mqtt_msg)
    }
    return rc;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void db__message_remove_from_inflight(
    hgobj gobj,
    tr2_queue_t *trq,
    q2_msg_t *qmsg
) {
    if(tr2q_unload_msg(qmsg, 0)<0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "tr2q_unload_msg() FAILED",
            NULL
        );
    }
}

/***************************************************************************
 * Is this context ready to take more in flight messages right now?
 *  'qos' qos for the packet of interest
 *  Return true if more in flight are allowed.
 ***************************************************************************/
PRIVATE BOOL db__ready_for_flight(hgobj gobj, enum mqtt_msg_direction dir, int qos)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    tr2_queue_t *trq;
    if(dir == mqtt_md_out) {
        trq = priv->trq_out_msgs;
    } else {
        trq = priv->trq_in_msgs;
    }
    if(!trq) {
        return qos == 0;    // without a queue no QoS 1 or 2 message can wait
    }

    /*
     *  The limit is the QUEUE's (mosquitto's msgs->inflight_maximum): in the
     *  out direction the client's Receive Maximum when it is lower than
     *  the broker's own. Up to 7.25.4 the broker's max_inflight_messages
     *  was asked here, and with it at 0 ("no maximum") the client's
     *  Receive Maximum was never honoured [MQTT-3.3.4-9].
     */
    if(trq->max_inflight_messages == 0 && priv->max_inflight_bytes == 0) {
        return TRUE;
    }

    // WARNING no maximum of bytes done by now

    if(qos == 0) {
        return TRUE;
    } else {
        if(trq->max_inflight_messages == 0) {
            return TRUE;
        }
        if(trq->max_inflight_messages > 0 &&
            tr2q_inflight_size(trq) < trq->max_inflight_messages
        ) {
            return TRUE;
        }

        if(priv->max_inflight_bytes > 0) {
        }
    }

    return FALSE;
}

/***************************************************************************
 *  Move output messages from the queued list to the in-flight one while
 *  there is room, in their order (mosquitto's db__message_write_queued_out)
 ***************************************************************************/
PRIVATE void db__message_write_queued_out(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    tr2_queue_t *trq = priv->trq_out_msgs;

    q2_msg_t *qmsg, *next;
    Q2MSG_FOREACH_FORWARD_QUEUED_SAFE(trq, qmsg, next) {
        if(!db__ready_for_flight(gobj, mqtt_md_out, msg_flag_get_qos_level(qmsg))) {
            break;
        }
        if(tr2q_move_from_queued_to_inflight(qmsg) < 0) {
            break;  // Error already logged: it stays queued
        }
    }
}

/***************************************************************************
 *  Using in handle__pubrec()
 ***************************************************************************/
PRIVATE int db__message_update_outgoing(
    hgobj gobj,
    uint16_t mid,
    enum mqtt_msg_state state,
    int qos
) {
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    tr2_queue_t *trq = priv->trq_out_msgs;

    q2_msg_t *qmsg = find_msg_by_mid(trq, mid);
    if(qmsg) {
        /*
         *  A PUBREC of a QoS 1 message is a protocol error of the peer, as
         *  in db__message_delete_outgoing(). Up to 7.25.20 it was an ERROR
         *  that named neither the client nor the peer.
         */
        int msg_qos = msg_flag_get_qos_level(qmsg);
        if(msg_qos != qos) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "QoS mismatch",
                "client_id",    "%s", priv->client_id,
                "peername",     "%s", peer_of(gobj),
                "mid",          "%d", (int)mid,
                "msg_qos",      "%d", msg_qos,
                "expected_qos", "%d", qos,
                NULL
            );
            return MQTT_ERR_PROTOCOL;
        }
        msg_flag_set_state(qmsg, state);
        tr2q_save_hard_mark(qmsg, qmsg->md_record.user_flag);
        return MQTT_ERR_SUCCESS;
    }

    // Silence please
    return MQTT_ERR_NOT_FOUND;
}

/***************************************************************************
 *  Using in handle__pubrec() and handle__pubackcomp()
 ***************************************************************************/
PRIVATE int db__message_delete_outgoing(
    hgobj gobj,
    uint16_t mid,
    enum mqtt_msg_state expect_state,
    int qos
) {
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    tr2_queue_t *trq = priv->trq_out_msgs;

    q2_msg_t *qmsg = find_msg_by_mid(trq, mid);
    if(qmsg) {
        /*
         *  Like mosquitto: an ack of another QoS, or of the wrong step of
         *  a QoS 2 exchange, is a protocol error of the peer, and the
         *  message is NOT delivered by it (it stays in flight). Up to
         *  7.25.4 both were ERRORs, and the message was removed as
         *  delivered: the returns had been commented out while the QoS
         *  compared flag bits, and every QoS 2 ack mismatched.
         */
        int msg_qos = msg_flag_get_qos_level(qmsg);
        if(msg_qos != qos) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "QoS mismatch",
                "client_id",    "%s", priv->client_id,
                "peername",     "%s", peer_of(gobj),
                "mid",          "%d", (int)mid,
                "msg_qos",      "%d", msg_qos,
                "expected_qos", "%d", qos,
                NULL
            );
            return MQTT_ERR_PROTOCOL;
        }
        if(qos == 2) {
            mqtt_msg_state_t msg_state = msg_flag_get_state(qmsg);
            if(msg_state != expect_state) {
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_MQTT,
                    "msg",          "%s", "Unexpected message state for QoS 2",
                    "client_id",    "%s", priv->client_id,
                    "peername",     "%s", peer_of(gobj),
                    "mid",          "%d", (int)mid,
                    "state",        "%s", msg_flag_state_to_str(msg_state),
                    "expected",     "%s", msg_flag_state_to_str(expect_state),
                    NULL
                );
                return MQTT_ERR_PROTOCOL;
            }
        }

        db__message_remove_from_inflight(gobj, trq, qmsg);

    } else if(!priv->unknown_ack_said) {
        /*
         *  An ack of an unknown packet id: the peer's (mosquitto says it
         *  and goes on). Said once per connection: up to 7.30.26 once per
         *  ack, without a limit
         */
        priv->unknown_ack_said = TRUE;
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Message not found in trq_out_msgs",
            "client_id",    "%s", priv->client_id,
            "peername",     "%s", peer_of(gobj),
            "mid",          "%d", mid,
            NULL
        );
    }

    /*
     *  Move queued messages to inflight while ready for flight, and send
     *  them
     */
    message__release_to_inflight(gobj, mqtt_md_out, FALSE);

    return MQTT_ERR_SUCCESS;
}

/***************************************************************************
 *  Used by handle__pubrel()
 ***************************************************************************/
PRIVATE int db__message_release_incoming(hgobj gobj, uint16_t mid)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    BOOL deleted = FALSE;

    if(!priv->trq_in_msgs && priv->jn_qos2_in_mids) {
        char key[8];
        snprintf(key, sizeof(key), "%u", (unsigned)mid);
        if(json_object_get(priv->jn_qos2_in_mids, key)) {
            json_object_del(priv->jn_qos2_in_mids, key);    // delivered at its PUBLISH
            return MQTT_ERR_SUCCESS;
        }
    }

    q2_msg_t *qmsg = find_msg_by_mid(priv->trq_in_msgs, mid);
    if(qmsg) {
        /*
         *  Only QoS 2 messages enter trq_in_msgs (message__queue() with
         *  mqtt_md_in, from the QoS 2 case of both handle__publish_*()):
         *  another QoS here is our own store broken, not the peer.
         */
        int msg_qos = msg_flag_get_qos_level(qmsg);
        if(msg_qos != 2) {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "Expected QoS 2 message",
                "client_id",    "%s", priv->client_id,
                "mid",          "%d", (int)mid,
                "msg_qos",      "%d", msg_qos,
                NULL
            );
            return MQTT_ERR_PROTOCOL;
        }

        json_t *kw_mqtt_msg = tr2q_msg_json(qmsg);
        const char *topic = kw_get_str(gobj, kw_mqtt_msg, "topic", "", 0);

        if(empty_string(topic)) {
            /*
             *  topic==NULL/empty: QoS 2 message that was denied/dropped,
             *  being processed so the client doesn't keep resending it.
             *  Don't send it to other clients.
             */
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "What's that?",
                "mid",          "%d", (int)mid,
                NULL
            );
        } else {
            /*
             *  Dispatch the message to the broker (subscribers)
             *  Here a qos 2 message is released to their subscribers.
             *  First delivered and then out of the queue, as mosquitto: if
             *  the process dies between the two, the message comes again
             *  (the other order loses it)
             */
            tr2_queue_t *trq = priv->trq_in_msgs;
            priv->qmsg_in_delivery = qmsg;
            json_t *kw_iev = iev_create(
                gobj,
                EV_MQTT_MESSAGE,
                kw_incref(kw_mqtt_msg) // owned
            );
            gobj_publish_event( // To broker, sub__messages_queue, return # subscribers
                gobj,
                EV_ON_IEV_MESSAGE,
                kw_iev
            );
            if(priv->trq_in_msgs != trq) {
                /*
                 *  This same client is a subscriber, and the send of the
                 *  message to it closed the connection: the queue is gone,
                 *  and the message left it in close_queues()
                 */
                return MQTT_ERR_SUCCESS;
            }
            priv->qmsg_in_delivery = NULL;
        }

        db__message_remove_from_inflight(
            gobj,
            priv->trq_in_msgs,
            qmsg
        );
        deleted = TRUE;
    } else if(!priv->unknown_ack_said) {
        /*
         *  A PUBREL of a packet id with no QoS 2 message waiting: the
         *  peer's (a PUBREL repeated after a reconnection, or one of a QoS
         *  1 message). It is still answered with PUBCOMP. Up to 7.25.20 it
         *  was an ERROR with a stack trace. Said once per connection.
         */
        priv->unknown_ack_said = TRUE;
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Message not found",
            "client_id",    "%s", priv->client_id,
            "peername",     "%s", peer_of(gobj),
            "mid",          "%d", (int)mid,
            NULL
        );
    }

    /*
     *  Free an inflight slot: promote next queued incoming message to inflight
     */
    db__message_write_queued_in(gobj);

    if(deleted) {
        return MQTT_ERR_SUCCESS;
    } else {
        // Silence please
        return MQTT_ERR_NOT_FOUND;
    }
}

/***************************************************************************
 *  Using in handle__publish_c()
 *  An incoming QoS 2 PUBLISH sent again (its PUBREC was lost), with DUP or
 *  without it (up to 7.44.5 only with it, see handle__publish_s()):
 *  the copy waiting for its PUBREL, found by its PACKET ID in flight or
 *  queued, is removed, and the new one takes its place. Up to 7.25.4 it
 *  was searched by the rowid of the queue record, which is not a packet
 *  id: the old copy stayed for ever (its PUBREL released only the first
 *  match), the next message with that packet id delivered the stale copy
 *  again, and an unrelated message whose rowid equalled the id was lost.
 ***************************************************************************/
PRIVATE int db__message_remove_incoming_dup(hgobj gobj, uint16_t mid)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    q2_msg_t *qmsg = find_msg_by_mid(priv->trq_in_msgs, mid);
    if(!qmsg) {
        // Silence please
        return MQTT_ERR_NOT_FOUND;
    }

    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_MQTT,
        "msg",          "%s", "QoS 2 message received again: it replaces the copy waiting for its PUBREL",
        "client_id",    "%s", SAFE_PRINT(priv->client_id),
        "mid",          "%d", (int)mid,
        "inflight",     "%d", qmsg->inflight? 1: 0,
        NULL
    );
    db__message_remove_from_inflight(
        gobj,
        priv->trq_in_msgs,
        qmsg
    );
    return MQTT_ERR_SUCCESS;
}

/***************************************************************************
 *  Move input qos-2 messages from queued list to inflight queue
 *      and send its pubrec
 *
 *  As mosquitto (db__message_write_queued_in): stop when the in-flight
 *  quota is SPENT (in flight >= max_inflight_messages), and answer with
 *  the packet id of the message -- an incoming one carries the CLIENT's,
 *  and the client releases it with a PUBREL of that id. Up to 7.25.4 the
 *  test was inverted (it stopped when nothing was in flight, and moved a
 *  message when the quota was full), a NEW id was generated and sent in
 *  the PUBREC, so the PUBREL of the client found nothing ("Message not
 *  found") and the message was never released; and the loop walked the
 *  queued list with the links of the in-flight one after the move.
 ***************************************************************************/
PRIVATE int db__message_write_queued_in(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    tr2_queue_t *trq = priv->trq_in_msgs;
    if(trq) {
        q2_msg_t *qmsg, *next;
        Q2MSG_FOREACH_FORWARD_QUEUED_SAFE(trq, qmsg, next) {
            if(trq->max_inflight_messages > 0 &&
                    tr2q_inflight_size(trq) >= trq->max_inflight_messages) {
                break;
            }

            if(tr2q_move_from_queued_to_inflight(qmsg)<0) {
                break;  // Error already logged
            }
            msg_flag_set_state(qmsg, mqtt_ms_wait_for_pubrel);
            send__pubrec(gobj, qmsg->mid, 0, NULL);
            if(priv->trq_in_msgs != trq) {
                break;  // the send closed the connection: the queue is gone
            }
            tr2q_save_hard_mark(qmsg, qmsg->md_record.user_flag);
        }
    }
    return MQTT_ERR_SUCCESS;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int mqtt_string_to_property_info(const char *propname, int *identifier, int *type)
{
    hgobj gobj = 0;

    if(empty_string(propname)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt empty property",
            NULL
        );
        *type = 0;
        *identifier = 0;
        return -1;
    }

    if(!strcasecmp(propname, "payload-format-indicator")) {
        *identifier = MQTT_PROP_PAYLOAD_FORMAT_INDICATOR;
        *type = MQTT_PROP_TYPE_BYTE;
    } else if(!strcasecmp(propname, "message-expiry-interval")) {
        *identifier = MQTT_PROP_MESSAGE_EXPIRY_INTERVAL;
        *type = MQTT_PROP_TYPE_INT32;
    } else if(!strcasecmp(propname, "content-type")) {
        *identifier = MQTT_PROP_CONTENT_TYPE;
        *type = MQTT_PROP_TYPE_STRING;
    } else if(!strcasecmp(propname, "response-topic")) {
        *identifier = MQTT_PROP_RESPONSE_TOPIC;
        *type = MQTT_PROP_TYPE_STRING;
    } else if(!strcasecmp(propname, "correlation-data")) {
        *identifier = MQTT_PROP_CORRELATION_DATA;
        *type = MQTT_PROP_TYPE_BINARY;
    } else if(!strcasecmp(propname, "subscription-identifier")) {
        *identifier = MQTT_PROP_SUBSCRIPTION_IDENTIFIER;
        *type = MQTT_PROP_TYPE_VARINT;
    } else if(!strcasecmp(propname, "session-expiry-interval")) {
        *identifier = MQTT_PROP_SESSION_EXPIRY_INTERVAL;
        *type = MQTT_PROP_TYPE_INT32;
    } else if(!strcasecmp(propname, "assigned-client-identifier")) {
        *identifier = MQTT_PROP_ASSIGNED_CLIENT_IDENTIFIER;
        *type = MQTT_PROP_TYPE_STRING;
    } else if(!strcasecmp(propname, "server-keep-alive")) {
        *identifier = MQTT_PROP_SERVER_KEEP_ALIVE;
        *type = MQTT_PROP_TYPE_INT16;
    } else if(!strcasecmp(propname, "authentication-method")) {
        *identifier = MQTT_PROP_AUTHENTICATION_METHOD;
        *type = MQTT_PROP_TYPE_STRING;
    } else if(!strcasecmp(propname, "authentication-data")) {
        *identifier = MQTT_PROP_AUTHENTICATION_DATA;
        *type = MQTT_PROP_TYPE_BINARY;
    } else if(!strcasecmp(propname, "request-problem-information")) {
        *identifier = MQTT_PROP_REQUEST_PROBLEM_INFORMATION;
        *type = MQTT_PROP_TYPE_BYTE;
    } else if(!strcasecmp(propname, "will-delay-interval")) {
        *identifier = MQTT_PROP_WILL_DELAY_INTERVAL;
        *type = MQTT_PROP_TYPE_INT32;
    } else if(!strcasecmp(propname, "request-response-information")) {
        *identifier = MQTT_PROP_REQUEST_RESPONSE_INFORMATION;
        *type = MQTT_PROP_TYPE_BYTE;
    } else if(!strcasecmp(propname, "response-information")) {
        *identifier = MQTT_PROP_RESPONSE_INFORMATION;
        *type = MQTT_PROP_TYPE_STRING;
    } else if(!strcasecmp(propname, "server-reference")) {
        *identifier = MQTT_PROP_SERVER_REFERENCE;
        *type = MQTT_PROP_TYPE_STRING;
    } else if(!strcasecmp(propname, "reason-string")) {
        *identifier = MQTT_PROP_REASON_STRING;
        *type = MQTT_PROP_TYPE_STRING;
    } else if(!strcasecmp(propname, "receive-maximum")) {
        *identifier = MQTT_PROP_RECEIVE_MAXIMUM;
        *type = MQTT_PROP_TYPE_INT16;
    } else if(!strcasecmp(propname, "topic-alias-maximum")) {
        *identifier = MQTT_PROP_TOPIC_ALIAS_MAXIMUM;
        *type = MQTT_PROP_TYPE_INT16;
    } else if(!strcasecmp(propname, "topic-alias")) {
        *identifier = MQTT_PROP_TOPIC_ALIAS;
        *type = MQTT_PROP_TYPE_INT16;
    } else if(!strcasecmp(propname, "maximum-qos")) {
        *identifier = MQTT_PROP_MAXIMUM_QOS;
        *type = MQTT_PROP_TYPE_BYTE;
    } else if(!strcasecmp(propname, "retain-available")) {
        *identifier = MQTT_PROP_RETAIN_AVAILABLE;
        *type = MQTT_PROP_TYPE_BYTE;
    } else if(!strcasecmp(propname, "user-property")) {
        *identifier = MQTT_PROP_USER_PROPERTY;
        *type = MQTT_PROP_TYPE_STRING_PAIR;
    } else if(!strcasecmp(propname, "maximum-packet-size")) {
        *identifier = MQTT_PROP_MAXIMUM_PACKET_SIZE;
        *type = MQTT_PROP_TYPE_INT32;
    } else if(!strcasecmp(propname, "wildcard-subscription-available")) {
        *identifier = MQTT_PROP_WILDCARD_SUB_AVAILABLE;
        *type = MQTT_PROP_TYPE_BYTE;
    } else if(!strcasecmp(propname, "subscription-identifier-available")) {
        *identifier = MQTT_PROP_SUBSCRIPTION_ID_AVAILABLE;
        *type = MQTT_PROP_TYPE_BYTE;
    } else if(!strcasecmp(propname, "shared-subscription-available")) {
        *identifier = MQTT_PROP_SHARED_SUB_AVAILABLE;
        *type = MQTT_PROP_TYPE_BYTE;
    } else {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt unknown property",
            "property",     "%s", propname,
            NULL
        );
        return -1;
    }
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE const char *protocol_version_name(mqtt_protocol_t protocol)
{
    switch(protocol) {
        case mqtt_p_mqtt31:
            return "mqtt31";
        case mqtt_p_mqtt311:
            return "mqtt311";
        case mqtt_p_mqtt5:
            return "mqtt5";
        case mqtt_p_invalid:
        default:
            return "invalid protocol version";
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE gbuffer_t *build_mqtt_packet(hgobj gobj, uint8_t command, uint32_t size)
{
    uint32_t remaining_length = size;
    uint8_t remaining_bytes[5], byte;

    int remaining_count = 0;
    do {
        byte = remaining_length % 128;
        remaining_length = remaining_length / 128;
        /* If there are more digits to encode, set the top bit of this digit */
        if(remaining_length > 0) {
            byte = byte | 0x80;
        }
        remaining_bytes[remaining_count] = byte;
        remaining_count++;
    } while(remaining_length > 0 && remaining_count < 5);

    if(remaining_count == 5) {
        // return MQTT_ERR_PAYLOAD_SIZE;
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt packet TOO LARGE",
            "size",         "%d", (int)size,
            NULL
        );
        return 0;
    }

    uint32_t packet_length = size + 1 + (uint8_t)remaining_count;

    gbuffer_t *gbuf = gbuffer_create(packet_length, packet_length);
    if(!gbuf) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MEMORY,
            "msg",          "%s", "Mqtt Not enough memory",
            "size",         "%d", (int)packet_length,
            NULL
        );
        return 0;
    }
    gbuffer_append_char(gbuf, command);

    for(int i=0; i<remaining_count; i++) {
        gbuffer_append_char(gbuf, remaining_bytes[i]);
    }
    return gbuf;
}

/***************************************************************************
    Protocol limit: 4 bytes for Remaining Length field (not 5)
    Maximum value: 268,435,455 bytes (~256 MB)
    Actual payload: Slightly less after subtracting headers
    According to the MQTT specification - it's strictly limited to 4 bytes maximum.
 ***************************************************************************/
PRIVATE unsigned int packet__varint_bytes(uint32_t word)
{
    if(word < 128) {
        return 1;
    } else if(word < 16384) {
        return 2;
    } else if(word < 2097152) {
        return 3;
    } else if(word < 268435456) {
        return 4;
    } else {
        return 5;
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE unsigned int property__get_length(const char *property_name, json_t *value)
{
    hgobj gobj = 0;
    size_t str_len = 0;
    unsigned long v = 0;
    int identifier = 0;
    int type = 0;
    if(mqtt_string_to_property_info(property_name, &identifier, &type) < 0) {
        // Not a standard property name; check if value has stored identifier/type (e.g. user properties)
        if(json_is_object(value)) {
            identifier = (int)kw_get_int(gobj, value, "identifier", 0, 0);
            type = (int)kw_get_int(gobj, value, "type", 0, 0);
        }
        if(identifier == 0) {
            return 0;
        }
    }

    if(json_is_object(value)) {
        value = kw_get_dict_value(gobj, value, "value", 0, KW_REQUIRED);
    }

    if(json_is_string(value)) {
        if(identifier == MQTT_PROP_CORRELATION_DATA
            || identifier == MQTT_PROP_AUTHENTICATION_DATA) {
            gbuffer_t *gbuf_binary_data = 0;
            const char *b64 = json_string_value(value);
            gbuf_binary_data = gbuffer_base64_to_binary(b64, strlen(b64));
            str_len += gbuffer_leftbytes(gbuf_binary_data);
            GBUFFER_DECREF(gbuf_binary_data);

        } else {
            str_len += strlen(json_string_value(value));
        }
    }
    if(json_is_integer(value)) {
        v = json_integer_value(value);
    }

    switch(identifier) {
        /* Byte */
        case MQTT_PROP_PAYLOAD_FORMAT_INDICATOR:
        case MQTT_PROP_REQUEST_PROBLEM_INFORMATION:
        case MQTT_PROP_REQUEST_RESPONSE_INFORMATION:
        case MQTT_PROP_MAXIMUM_QOS:
        case MQTT_PROP_RETAIN_AVAILABLE:
        case MQTT_PROP_WILDCARD_SUB_AVAILABLE:
        case MQTT_PROP_SUBSCRIPTION_ID_AVAILABLE:
        case MQTT_PROP_SHARED_SUB_AVAILABLE:
            return 2; /* 1 (identifier) + 1 byte */

        /* uint16 */
        case MQTT_PROP_SERVER_KEEP_ALIVE:
        case MQTT_PROP_RECEIVE_MAXIMUM:
        case MQTT_PROP_TOPIC_ALIAS_MAXIMUM:
        case MQTT_PROP_TOPIC_ALIAS:
            return 3; /* 1 (identifier) + 2 bytes */

        /* uint32 */
        case MQTT_PROP_MESSAGE_EXPIRY_INTERVAL:
        case MQTT_PROP_WILL_DELAY_INTERVAL:
        case MQTT_PROP_MAXIMUM_PACKET_SIZE:
        case MQTT_PROP_SESSION_EXPIRY_INTERVAL:
            return 5; /* 1 (identifier) + 4 bytes */

        /* varint - may be an array when multiple subscription IDs match */
        case MQTT_PROP_SUBSCRIPTION_IDENTIFIER:
            if(json_is_array(value)) {
                unsigned int total = 0;
                size_t idx;
                json_t *item;
                json_array_foreach(value, idx, item) {
                    json_int_t id_val = json_integer_value(item);
                    total += 1; /* identifier byte */
                    if(id_val < 128) total += 1;
                    else if(id_val < 16384) total += 2;
                    else if(id_val < 2097152) total += 3;
                    else if(id_val < 268435456) total += 4;
                }
                return total;
            }
            if(v < 128) {
                return 2;
            } else if(v < 16384) {
                return 3;
            } else if(v < 2097152) {
                return 4;
            } else if(v < 268435456) {
                return 5;
            } else {
                return 0;
            }

        /* binary */
        case MQTT_PROP_CORRELATION_DATA:
        case MQTT_PROP_AUTHENTICATION_DATA:
            return 3U + str_len; /* 1 + 2 bytes (len) + X bytes (payload) */

        /* string */
        case MQTT_PROP_CONTENT_TYPE:
        case MQTT_PROP_RESPONSE_TOPIC:
        case MQTT_PROP_ASSIGNED_CLIENT_IDENTIFIER:
        case MQTT_PROP_AUTHENTICATION_METHOD:
        case MQTT_PROP_RESPONSE_INFORMATION:
        case MQTT_PROP_SERVER_REFERENCE:
        case MQTT_PROP_REASON_STRING:
            return 3U + str_len; /* 1 + 2 bytes (len) + X bytes (string) */

        /* string pair — stored as array of {name, value} objects */
        case MQTT_PROP_USER_PROPERTY:
            if(json_is_array(value)) {
                unsigned int total = 0;
                size_t idx;
                json_t *item;
                json_array_foreach(value, idx, item) {
                    const char *item_name  = kw_get_str(gobj, item, "name",  "", 0);
                    const char *item_value = kw_get_str(gobj, item, "value", "", 0);
                    /* 1(id) + 2(name_len) + name + 2(value_len) + value */
                    total += 5U + strlen(item_name) + strlen(item_value);
                }
                return total;
            }
            return 5U + str_len;  /* fallback: should not occur with new model */

        default:
            break;
    }

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE unsigned int property__get_length_all(json_t *props)
{
    unsigned int len = 0;

    const char *property_name; json_t *value;
    json_object_foreach(props, property_name, value) {
        len += property__get_length(property_name, value);
    }
    return len;
}

/***************************************************************************
 * Return the number of bytes we need to add on to the remaining length when
 * encoding these properties.
 ***************************************************************************/
PRIVATE unsigned int property__get_remaining_length(json_t *props)
{
    unsigned int proplen, varbytes;

    proplen = property__get_length_all(props);
    varbytes = packet__varint_bytes(proplen);
    return proplen + varbytes;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int mqtt_property_add_byte(hgobj gobj, json_t *proplist, int identifier, uint8_t value)
{
    if(!proplist) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt proplist NULL",
            "identifier",   "%d", identifier,
            NULL
        );
        return -1;
    }
    if(identifier != MQTT_PROP_PAYLOAD_FORMAT_INDICATOR
            && identifier != MQTT_PROP_REQUEST_PROBLEM_INFORMATION
            && identifier != MQTT_PROP_REQUEST_RESPONSE_INFORMATION
            && identifier != MQTT_PROP_MAXIMUM_QOS
            && identifier != MQTT_PROP_RETAIN_AVAILABLE
            && identifier != MQTT_PROP_WILDCARD_SUB_AVAILABLE
            && identifier != MQTT_PROP_SUBSCRIPTION_ID_AVAILABLE
            && identifier != MQTT_PROP_SHARED_SUB_AVAILABLE)
    {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt property byte unknown",
            "identifier",   "%d", identifier,
            NULL
        );
        return -1;
    }

    const char *property_name = mqtt_property_identifier_to_string(identifier);
    json_object_set_new(proplist, property_name, json_integer(value));
    //proclient_generated = TRUE;
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int mqtt_property_add_int16(hgobj gobj, json_t *proplist, int identifier, uint16_t value)
{
    if(!proplist) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt proplist NULL",
            "identifier",   "%d", identifier,
            NULL
        );
        return -1;
    }
    if(identifier != MQTT_PROP_SERVER_KEEP_ALIVE
            && identifier != MQTT_PROP_RECEIVE_MAXIMUM
            && identifier != MQTT_PROP_TOPIC_ALIAS_MAXIMUM
            && identifier != MQTT_PROP_TOPIC_ALIAS)
    {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt property int16 unknown",
            "identifier",   "%d", identifier,
            NULL
        );
        return -1;
    }

    const char *property_name = mqtt_property_identifier_to_string(identifier);
    json_object_set_new(proplist, property_name, json_integer(value));
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int mqtt_property_add_int32(hgobj gobj, json_t *proplist, int identifier, uint32_t value)
{
    if(!proplist) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt proplist NULL",
            "identifier",   "%d", identifier,
            NULL
        );
        return -1;
    }
    if(identifier != MQTT_PROP_MESSAGE_EXPIRY_INTERVAL
            && identifier != MQTT_PROP_SESSION_EXPIRY_INTERVAL
            && identifier != MQTT_PROP_WILL_DELAY_INTERVAL
            && identifier != MQTT_PROP_MAXIMUM_PACKET_SIZE)
    {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt property int32 unknown",
            "identifier",   "%d", identifier,
            NULL
        );
        return -1;
    }

    const char *property_name = mqtt_property_identifier_to_string(identifier);
    json_object_set_new(proplist, property_name, json_integer(value));
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
// PRIVATE int mqtt_property_add_varint(hgobj gobj, json_t *proplist, int identifier, uint32_t value)
// {
//     if(!proplist || value > 268435455) {
//         gobj_log_error(gobj, 0,
//             "function",     "%s", __FUNCTION__,
//             "msgset",       "%s", MSGSET_MQTT,
//             "msg",          "%s", "Mqtt proplist NULL or value too big",
//             "identifier",   "%d", identifier,
//             NULL
//         );
//         return -1;
//     }
//     if(identifier != MQTT_PROP_SUBSCRIPTION_IDENTIFIER) {
//         gobj_log_error(gobj, 0,
//             "function",     "%s", __FUNCTION__,
//             "msgset",       "%s", MSGSET_MQTT,
//             "msg",          "%s", "No MQTT_PROP_SUBSCRIPTION_IDENTIFIER",
//             "identifier",   "%d", identifier,
//             NULL
//         );
//         return -1;
//     }
//
//     const char *property_name = mqtt_property_identifier_to_string(identifier);
//     json_object_set_new(proplist, property_name, json_integer(value));
//
//     return MQTT_ERR_SUCCESS;
// }

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int mqtt_property_add_string(
    hgobj gobj,
    json_t *proplist,
    int identifier,
    const char *value
)
{
    size_t slen = 0;

    if(!proplist) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt proplist NULL",
            "identifier",   "%d", identifier,
            NULL
        );
        return -1;
    }
    if(value) {
        slen = strlen(value);
        if(mqtt_validate_utf8(value, (int)slen)<0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "Mqtt bad utf8",
                NULL
            );
            return -1;
        }
    }

    if(identifier != MQTT_PROP_CONTENT_TYPE
            && identifier != MQTT_PROP_RESPONSE_TOPIC
            && identifier != MQTT_PROP_ASSIGNED_CLIENT_IDENTIFIER
            && identifier != MQTT_PROP_AUTHENTICATION_METHOD
            && identifier != MQTT_PROP_RESPONSE_INFORMATION
            && identifier != MQTT_PROP_SERVER_REFERENCE
            && identifier != MQTT_PROP_REASON_STRING
      ) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt property int16 unknown",
            "identifier",   "%d", identifier,
            NULL
        );
        return -1;
    }

    const char *property_name = mqtt_property_identifier_to_string(identifier);
    json_object_set_new(proplist, property_name, json_string(value?value:""));

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int mqtt_write_byte(gbuffer_t *gbuf, uint8_t byte)
{
    if(gbuffer_append_char(gbuf, byte) != 1) {
        return -1;
    }
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int mqtt_write_uint16(gbuffer_t *gbuf, uint16_t word)
{
    size_t ret = 0;
    ret += gbuffer_append_char(gbuf, MQTT_MSB(word));
    ret += gbuffer_append_char(gbuf, MQTT_LSB(word));
    return (ret==2)?0:-1;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int mqtt_write_uint32(gbuffer_t *gbuf, uint32_t word)
{
    size_t ret = 0;
    ret += gbuffer_append_char(gbuf, (uint8_t)((word & 0xFF000000) >> 24));
    ret += gbuffer_append_char(gbuf, (uint8_t)((word & 0x00FF0000) >> 16));
    ret += gbuffer_append_char(gbuf, (uint8_t)((word & 0x0000FF00) >> 8));
    ret += gbuffer_append_char(gbuf, (uint8_t)((word & 0x000000FF)));
    return (ret==4)?0:-1;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int mqtt_write_varint(gbuffer_t *gbuf, uint32_t word)
{
    uint8_t byte;
    int count = 0;

    do {
        byte = (uint8_t)(word % 128);
        word = word / 128;
        /* If there are more digits to encode, set the top bit of this digit */
        if(word > 0) {
            byte = byte | 0x80;
        }
        if(mqtt_write_byte(gbuf, byte)<0) {
            return -1;
        }
        count++;
    } while(word > 0 && count < 5);

    if(count == 5) {
        return -1;
    }
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int mqtt_write_bytes(gbuffer_t *gbuf, const void *bytes, uint32_t count)
{
    if(count == 0) {
        // Nothing to write: an empty string or empty binary data (legal)
        return 0;
    }
    if(gbuffer_append(gbuf, (void *)bytes, count)!=count) {
        return -1;
    }
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int mqtt_write_string(gbuffer_t *gbuf, const char *str)
{
    size_t ret = 0;
    if(!str) {
        /*
         *  Written as an empty string, never skipped: the lengths of the
         *  packet already count it. A stored message (retained, queue)
         *  whose property has no value killed the broker here (strlen
         *  of NULL), again at every restart, up to 7.33.0.
         */
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt string NULL, written as an empty string",
            NULL
        );
        str = "";
    }
    uint16_t length = strlen(str);
    ret += mqtt_write_uint16(gbuf, length);
    ret += mqtt_write_bytes(gbuf, str, length);
    return (ret==(length+2))?0:-1;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int property__write(hgobj gobj, gbuffer_t *gbuf, const char *property_name, json_t *value_)
{
    json_t *value;
    int identifier = 0;
    int type = 0;
    if(mqtt_string_to_property_info(property_name, &identifier, &type) < 0) {
        // Not a standard property name; check if value has stored identifier/type (e.g. user properties)
        if(json_is_object(value_)) {
            identifier = (int)kw_get_int(gobj, value_, "identifier", 0, 0);
            type = (int)kw_get_int(gobj, value_, "type", 0, 0);
        }
        if(identifier == 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "Mqtt unknown property",
                "property",     "%s", property_name,
                NULL
            );
            return -1;
        }
    }

    if(json_is_object(value_)) {
        value = kw_get_dict_value(gobj, value_, "value", 0, KW_REQUIRED);
    } else {
        value = value_;
    }

    mqtt_write_varint(gbuf, identifier);

    switch(identifier) {
        case MQTT_PROP_PAYLOAD_FORMAT_INDICATOR:
        case MQTT_PROP_REQUEST_PROBLEM_INFORMATION:
        case MQTT_PROP_REQUEST_RESPONSE_INFORMATION:
        case MQTT_PROP_MAXIMUM_QOS:
        case MQTT_PROP_RETAIN_AVAILABLE:
        case MQTT_PROP_WILDCARD_SUB_AVAILABLE:
        case MQTT_PROP_SUBSCRIPTION_ID_AVAILABLE:
        case MQTT_PROP_SHARED_SUB_AVAILABLE:
            mqtt_write_byte(gbuf, json_integer_value(value));
            break;

        case MQTT_PROP_SERVER_KEEP_ALIVE:
        case MQTT_PROP_RECEIVE_MAXIMUM:
        case MQTT_PROP_TOPIC_ALIAS_MAXIMUM:
        case MQTT_PROP_TOPIC_ALIAS:
            mqtt_write_uint16(gbuf, json_integer_value(value));
            break;

        case MQTT_PROP_MESSAGE_EXPIRY_INTERVAL:
        case MQTT_PROP_SESSION_EXPIRY_INTERVAL:
        case MQTT_PROP_WILL_DELAY_INTERVAL:
        case MQTT_PROP_MAXIMUM_PACKET_SIZE:
            mqtt_write_uint32(gbuf, json_integer_value(value));
            break;

        case MQTT_PROP_SUBSCRIPTION_IDENTIFIER:
            if(json_is_array(value_)) {
                /* Multiple subscription identifiers: write each as a separate property */
                int ret = 0;
                size_t idx;
                json_t *item;
                json_array_foreach(value_, idx, item) {
                    if(idx > 0) {
                        ret += mqtt_write_varint(gbuf, identifier);
                    }
                    ret += mqtt_write_varint(gbuf, json_integer_value(item));
                }
                return ret;
            }
            return mqtt_write_varint(gbuf, json_integer_value(value));

        case MQTT_PROP_CONTENT_TYPE:
        case MQTT_PROP_RESPONSE_TOPIC:
        case MQTT_PROP_ASSIGNED_CLIENT_IDENTIFIER:
        case MQTT_PROP_AUTHENTICATION_METHOD:
        case MQTT_PROP_RESPONSE_INFORMATION:
        case MQTT_PROP_SERVER_REFERENCE:
        case MQTT_PROP_REASON_STRING:
            mqtt_write_string(gbuf, json_string_value(value));
            break;

        case MQTT_PROP_AUTHENTICATION_DATA:
        case MQTT_PROP_CORRELATION_DATA:
            {
                const char *b64 = json_string_value(value);
                gbuffer_t *gbuf_binary_data = NULL;
                if(b64) {
                    gbuf_binary_data = gbuffer_base64_to_binary(b64, strlen(b64));
                }
                if(!gbuf_binary_data) {
                    /*
                     *  Written as empty binary data, never skipped: the
                     *  lengths of the packet already count it
                     */
                    gobj_log_error(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_MQTT,
                        "msg",          "%s", "Mqtt binary property without its base64, written empty",
                        "identifier",   "%d", identifier,
                        NULL
                    );
                    mqtt_write_uint16(gbuf, 0);
                    break;
                }
                void *p = gbuffer_cur_rd_pointer(gbuf_binary_data);
                uint16_t len = gbuffer_leftbytes(gbuf_binary_data);
                mqtt_write_uint16(gbuf, len);
                mqtt_write_bytes(gbuf, p, len);
                GBUFFER_DECREF(gbuf_binary_data);
            }
            break;

        case MQTT_PROP_USER_PROPERTY:
            if(json_is_array(value_)) {
                /* Array of {name, value} pairs: write each as a separate property */
                int ret = 0;
                size_t idx;
                json_t *item;
                json_array_foreach(value_, idx, item) {
                    if(idx > 0) {
                        ret += mqtt_write_varint(gbuf, identifier);
                    }
                    const char *item_name  = kw_get_str(gobj, item, "name",  "", KW_REQUIRED);
                    const char *item_value = kw_get_str(gobj, item, "value", "", KW_REQUIRED);
                    ret += mqtt_write_string(gbuf, item_name);
                    ret += mqtt_write_string(gbuf, item_value);
                }
                return ret;
            }
            /* fallback: should not occur with new model */
            {
                const char *uname = kw_get_str(gobj, value_, "name", "", KW_REQUIRED);
                mqtt_write_string(gbuf, uname);
                mqtt_write_string(gbuf, json_string_value(value));
            }
            break;

        default:
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "Mqtt auth: Unsupported property",
                "identifier",   "%d", identifier,
                NULL
            );
            return -1;
    }

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int property__write_all(
    hgobj gobj,
    gbuffer_t *gbuf,
    json_t *props, // not owned
    BOOL write_len
) {
    int ret = 0;
    if(write_len) {
        ret = mqtt_write_varint(gbuf, property__get_length_all(props));
    }

    const char *property_name; json_t *value;
    json_object_foreach(props, property_name, value) {
        ret += property__write(gobj, gbuf, property_name, value);
    }

    return ret;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int mqtt_read_uint16(hgobj gobj, gbuffer_t *gbuf, uint16_t *word)
{
    uint8_t msb, lsb;

    if(!gbuf || gbuffer_leftbytes(gbuf) < 2) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt malformed packet, not enough data",
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        //log_debug_full_gbuf(0, gbuf, "Mqtt malformed packet, not enough data");
        return MQTT_ERR_MALFORMED_PACKET;
    }

    msb = gbuffer_getchar(gbuf);
    lsb = gbuffer_getchar(gbuf);

    *word = (uint16_t)((msb<<8) + lsb);

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int mqtt_read_uint32(hgobj gobj, gbuffer_t *gbuf, uint32_t *word)
{
    uint32_t val = 0;

    if(!gbuf || gbuffer_leftbytes(gbuf) < 4) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt malformed packet, not enough data",
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        //log_debug_full_gbuf(0, gbuf, "Mqtt malformed packet, not enough data");
        return MQTT_ERR_MALFORMED_PACKET;
    }

    for(int i=0; i<4; i++) {
        uint8_t c = gbuffer_getchar(gbuf);
        val = (val << 8) + c;
    }

    *word = val;

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int mqtt_read_bytes(hgobj gobj, gbuffer_t *gbuf, void *bf, int bflen)
{
    if(!gbuf || gbuffer_leftbytes(gbuf) < bflen) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt malformed packet, not enough data",
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        //log_debug_full_gbuf(0, gbuf, "Mqtt malformed packet, not enough data");
        return MQTT_ERR_MALFORMED_PACKET;
    }

    memmove(bf, gbuffer_get(gbuf, bflen), bflen);

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int mqtt_read_byte(hgobj gobj, gbuffer_t *gbuf, uint8_t *byte)
{
    if(!gbuf || gbuffer_leftbytes(gbuf) < 1) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt malformed packet, not enough data",
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        //log_debug_full_gbuf(0, gbuf, "Mqtt malformed packet, not enough data");
        return MQTT_ERR_MALFORMED_PACKET;
    }

    *byte = gbuffer_getchar(gbuf);

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int mqtt_read_binary(hgobj gobj, gbuffer_t *gbuf, uint8_t **data, uint16_t *length)
{
    uint16_t slen;

    *data = NULL;
    *length = 0;

    if(mqtt_read_uint16(gobj, gbuf, &slen)<0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt malformed packet, not enough data",
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        //log_debug_full_gbuf(0, gbuf, "Mqtt malformed packet, not enough data");
        return MQTT_ERR_MALFORMED_PACKET;
    }

    if(slen == 0) {
        *data = NULL;
        *length = 0;
        return 0;
    }

    if(gbuffer_leftbytes(gbuf) < slen) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt malformed packet, not enough data",
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        //log_debug_full_gbuf(0, gbuf, "Mqtt malformed packet, not enough data");
        return MQTT_ERR_MALFORMED_PACKET;
    }

    *data = gbuffer_get(gbuf, slen);
    *length = slen;
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int mqtt_read_string(hgobj gobj, gbuffer_t *gbuf, char **str, uint16_t *length)
{
    *length = 0;
    *str = NULL;

    if(mqtt_read_binary(gobj, gbuf, (uint8_t **)str, length)<0) {
        // Error already logged
        return -1;
    }
    if(*length == 0) {
        return 0;
    }

    if(mqtt_validate_utf8(*str, (int)(*length))<0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "malformed utf8",
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        gobj_trace_dump(gobj, *str, MIN(*length, MAX_LOG_DUMP_SIZE), "malformed utf8");
        *str = NULL;
        *length = 0;
        return -1;
    }

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int mqtt_read_varint(hgobj gobj, gbuffer_t *gbuf, uint32_t *word, uint8_t *bytes)
{
    int i;
    uint8_t byte;
    unsigned int remaining_mult = 1;
    uint32_t lword = 0;
    uint8_t lbytes = 0;

    if(!gbuf) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt malformed packet, not enough data",
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        return MQTT_ERR_MALFORMED_PACKET;
    }

    for(i=0; i<4; i++) {
        if(gbuffer_leftbytes(gbuf)>0) {
            lbytes++;
            byte = gbuffer_getchar(gbuf);
            lword += (byte & 127) * remaining_mult;
            remaining_mult *= 128;
            if((byte & 128) == 0) {
                if(lbytes > 1 && byte == 0) {
                    /* Catch overlong encodings */
                    break;
                } else {
                    *word = lword;
                    if(bytes) {
                        (*bytes) = lbytes;
                    }
                    return 0;
                }
            }
        } else {
            break;
        }
    }

    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_MQTT,
        "msg",          "%s", "Mqtt malformed packet, not enough data",
        "peername",     "%s", peer_of(gobj),
        NULL
    );
    //log_debug_full_gbuf(0, gbuf, "Mqtt malformed packet, not enough data");
    return MQTT_ERR_MALFORMED_PACKET;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int mqtt_property_check_command(hgobj gobj, int command, int identifier)
{
    switch(identifier) {
        case MQTT_PROP_PAYLOAD_FORMAT_INDICATOR:
        case MQTT_PROP_MESSAGE_EXPIRY_INTERVAL:
        case MQTT_PROP_CONTENT_TYPE:
        case MQTT_PROP_RESPONSE_TOPIC:
        case MQTT_PROP_CORRELATION_DATA:
            if(command != CMD_PUBLISH && command != CMD_WILL) {
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_MQTT,
                    "msg",          "%s", "Mqtt invalid property of command",
                    "command",      "%s", mqtt_command_string(command),
                    "identifier",   "%d", identifier,
                    "peername",     "%s", peer_of(gobj),
                    NULL
                );
                return MQTT_ERR_MALFORMED_PACKET;
            }
            break;

        case MQTT_PROP_SUBSCRIPTION_IDENTIFIER:
            if(command != CMD_PUBLISH && command != CMD_SUBSCRIBE) {
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_MQTT,
                    "msg",          "%s", "Mqtt invalid property of command",
                    "command",      "%s", mqtt_command_string(command),
                    "identifier",   "%d", identifier,
                    "peername",     "%s", peer_of(gobj),
                    NULL
                );
                return MQTT_ERR_MALFORMED_PACKET;
            }
            break;

        case MQTT_PROP_SESSION_EXPIRY_INTERVAL:
            if(command != CMD_CONNECT && command != CMD_CONNACK && command != CMD_DISCONNECT) {
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_MQTT,
                    "msg",          "%s", "Mqtt invalid property of command",
                    "command",      "%s", mqtt_command_string(command),
                    "identifier",   "%d", identifier,
                    "peername",     "%s", peer_of(gobj),
                    NULL
                );
                return MQTT_ERR_MALFORMED_PACKET;
            }
            break;

        case MQTT_PROP_AUTHENTICATION_METHOD:
        case MQTT_PROP_AUTHENTICATION_DATA:
            if(command != CMD_CONNECT && command != CMD_CONNACK && command != CMD_AUTH) {
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_MQTT,
                    "msg",          "%s", "Mqtt invalid property of command",
                    "command",      "%s", mqtt_command_string(command),
                    "identifier",   "%d", identifier,
                    "peername",     "%s", peer_of(gobj),
                    NULL
                );
                return MQTT_ERR_MALFORMED_PACKET;
            }
            break;

        case MQTT_PROP_ASSIGNED_CLIENT_IDENTIFIER:
        case MQTT_PROP_SERVER_KEEP_ALIVE:
        case MQTT_PROP_RESPONSE_INFORMATION:
        case MQTT_PROP_MAXIMUM_QOS:
        case MQTT_PROP_RETAIN_AVAILABLE:
        case MQTT_PROP_WILDCARD_SUB_AVAILABLE:
        case MQTT_PROP_SUBSCRIPTION_ID_AVAILABLE:
        case MQTT_PROP_SHARED_SUB_AVAILABLE:
            if(command != CMD_CONNACK) {
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_MQTT,
                    "msg",          "%s", "Mqtt invalid property of command",
                    "command",      "%s", mqtt_command_string(command),
                    "identifier",   "%d", identifier,
                    "peername",     "%s", peer_of(gobj),
                    NULL
                );
                return MQTT_ERR_MALFORMED_PACKET;
            }
            break;

        case MQTT_PROP_WILL_DELAY_INTERVAL:
            if(command != CMD_WILL) {
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_MQTT,
                    "msg",          "%s", "Mqtt invalid property of command",
                    "command",      "%s", mqtt_command_string(command),
                    "identifier",   "%d", identifier,
                    "peername",     "%s", peer_of(gobj),
                    NULL
                );
                return MQTT_ERR_MALFORMED_PACKET;
            }
            break;

        case MQTT_PROP_REQUEST_PROBLEM_INFORMATION:
        case MQTT_PROP_REQUEST_RESPONSE_INFORMATION:
            if(command != CMD_CONNECT) {
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_MQTT,
                    "msg",          "%s", "Mqtt invalid property of command",
                    "command",      "%s", mqtt_command_string(command),
                    "identifier",   "%d", identifier,
                    "peername",     "%s", peer_of(gobj),
                    NULL
                );
                return MQTT_ERR_MALFORMED_PACKET;
            }
            break;

        case MQTT_PROP_SERVER_REFERENCE:
            if(command != CMD_CONNACK && command != CMD_DISCONNECT) {
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_MQTT,
                    "msg",          "%s", "Mqtt invalid property of command",
                    "command",      "%s", mqtt_command_string(command),
                    "identifier",   "%d", identifier,
                    "peername",     "%s", peer_of(gobj),
                    NULL
                );
                return MQTT_ERR_MALFORMED_PACKET;
            }
            break;

        case MQTT_PROP_REASON_STRING:
            if(command == CMD_CONNECT || command == CMD_PUBLISH ||
                command == CMD_SUBSCRIBE || command == CMD_UNSUBSCRIBE) {
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_MQTT,
                    "msg",          "%s", "Mqtt invalid property of command",
                    "command",      "%s", mqtt_command_string(command),
                    "identifier",   "%d", identifier,
                    "peername",     "%s", peer_of(gobj),
                    NULL
                );
                return MQTT_ERR_MALFORMED_PACKET;
            }
            break;

        case MQTT_PROP_RECEIVE_MAXIMUM:
        case MQTT_PROP_TOPIC_ALIAS_MAXIMUM:
        case MQTT_PROP_MAXIMUM_PACKET_SIZE:
            if(command != CMD_CONNECT && command != CMD_CONNACK) {
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_MQTT,
                    "msg",          "%s", "Mqtt invalid property of command",
                    "command",      "%s", mqtt_command_string(command),
                    "identifier",   "%d", identifier,
                    "peername",     "%s", peer_of(gobj),
                    NULL
                );
                return MQTT_ERR_MALFORMED_PACKET;
            }
            break;

        case MQTT_PROP_TOPIC_ALIAS:
            if(command != CMD_PUBLISH) {
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_MQTT,
                    "msg",          "%s", "Mqtt invalid property of command",
                    "command",      "%s", mqtt_command_string(command),
                    "identifier",   "%d", identifier,
                    "peername",     "%s", peer_of(gobj),
                    NULL
                );
                return MQTT_ERR_MALFORMED_PACKET;
            }
            break;

        case MQTT_PROP_USER_PROPERTY:
            break;

        default:
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "Mqtt unknown property of command",
                "command",      "%s", mqtt_command_string(command),
                "identifier",   "%d", identifier,
                "peername",     "%s", peer_of(gobj),
                NULL
            );
            return MQTT_ERR_MALFORMED_PACKET;
    }
    return 0;
}

/***************************************************************************
 *  Structure of a property:

    "property-name": {
        "identifier": 17,
        "name": "property-name",
        "type": 3,
        "value": 4294967295     // can be integer or string or base64-string
    },

    "user-property" is stored as a JSON array to support duplicate keys (MQTT spec §2.2.2.2)

***************************************************************************/
/***************************************************************************
 *  Subtract `consumed` from the remaining property-length `*len`, rejecting
 *  the packet if it would underflow. `*len` is uint32: a string/binary whose
 *  2+slen exceeds the declared property length would wrap it to a huge value
 *  and desync the rest of the property parse. Returns -1 (malformed) on
 *  underflow, 0 otherwise. (F-002/F-003)
 ***************************************************************************/
PRIVATE int property_len_consume(hgobj gobj, uint32_t *len, uint32_t consumed, const char *property_name)
{
    if(*len < consumed) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "MQTT property length underflow",
            "property",     "%s", property_name?property_name:"",
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        return -1;
    }
    *len -= consumed;
    return 0;
}

/***************************************************************************
 *  Whether an identifier read from a peer is a property of MQTT 5
 ***************************************************************************/
PRIVATE BOOL property_identifier_is_known(uint32_t identifier)
{
    switch(identifier) {
        case MQTT_PROP_PAYLOAD_FORMAT_INDICATOR:
        case MQTT_PROP_MESSAGE_EXPIRY_INTERVAL:
        case MQTT_PROP_CONTENT_TYPE:
        case MQTT_PROP_RESPONSE_TOPIC:
        case MQTT_PROP_CORRELATION_DATA:
        case MQTT_PROP_SUBSCRIPTION_IDENTIFIER:
        case MQTT_PROP_SESSION_EXPIRY_INTERVAL:
        case MQTT_PROP_ASSIGNED_CLIENT_IDENTIFIER:
        case MQTT_PROP_SERVER_KEEP_ALIVE:
        case MQTT_PROP_AUTHENTICATION_METHOD:
        case MQTT_PROP_AUTHENTICATION_DATA:
        case MQTT_PROP_REQUEST_PROBLEM_INFORMATION:
        case MQTT_PROP_WILL_DELAY_INTERVAL:
        case MQTT_PROP_REQUEST_RESPONSE_INFORMATION:
        case MQTT_PROP_RESPONSE_INFORMATION:
        case MQTT_PROP_SERVER_REFERENCE:
        case MQTT_PROP_REASON_STRING:
        case MQTT_PROP_RECEIVE_MAXIMUM:
        case MQTT_PROP_TOPIC_ALIAS_MAXIMUM:
        case MQTT_PROP_TOPIC_ALIAS:
        case MQTT_PROP_MAXIMUM_QOS:
        case MQTT_PROP_RETAIN_AVAILABLE:
        case MQTT_PROP_USER_PROPERTY:
        case MQTT_PROP_MAXIMUM_PACKET_SIZE:
        case MQTT_PROP_WILDCARD_SUB_AVAILABLE:
        case MQTT_PROP_SUBSCRIPTION_ID_AVAILABLE:
        case MQTT_PROP_SHARED_SUB_AVAILABLE:
            return TRUE;
        default:
            return FALSE;
    }
}

/***************************************************************************
 *  Read a property of a peer's packet
 ***************************************************************************/
PRIVATE int property_read(hgobj gobj, gbuffer_t *gbuf, uint32_t *len, json_t *all_properties)
{
    uint8_t byte;
    uint8_t byte_count;
    uint16_t uint16;
    uint32_t uint32;
    uint32_t varint;
    char *str1, *str2;
    uint16_t slen1, slen2;

    uint32_t property_identifier;
    if(mqtt_read_varint(gobj, gbuf, &property_identifier, NULL)<0) {
        // Error already logged
        return MQTT_ERR_MALFORMED_PACKET;
    }
    if(!property_identifier_is_known(property_identifier)) {
        /*
         *  A peer's bad bytes: one WARNING, then the malformed packet (its
         *  capped dump, DISCONNECT 0x81). Up to 7.30.26 the names of an
         *  unknown property were asked first, which logged two ERRORs
         *  ("Mqtt unknown property", "Mqtt empty property"), with no peer,
         *  for each packet of any peer, before its authentication
         */
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt unknown property",
            "identifier",   "%u", (unsigned)property_identifier,
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        return MQTT_ERR_MALFORMED_PACKET;
    }
    const char *property_name = mqtt_property_identifier_to_string(property_identifier);

    /* Check for duplicates — user-property is explicitly allowed to repeat (MQTT spec §2.2.2.2) */
    if(property_identifier != MQTT_PROP_USER_PROPERTY && kw_has_key(all_properties, property_name)) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt duplicate property",
            "property_type","%d", (int)property_identifier,
            "property_name","%s", property_name,
            "mqtt_error",   "%d", MQTT_ERR_DUPLICATE_PROPERTY,
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        return MQTT_ERR_DUPLICATE_PROPERTY;
    }

    json_t *property = json_object();
    json_object_set_new(property, "identifier", json_integer(property_identifier));
    json_object_set_new(
        property,
        "name",
        json_string(property_name)
    );
    int identifier_, type_;
    mqtt_string_to_property_info(property_name, &identifier_, &type_);
    json_object_set_new(
        property,
        "type",
        json_integer(type_)
    );

    *len -= 1;

    switch(property_identifier) {
        case MQTT_PROP_PAYLOAD_FORMAT_INDICATOR:
        case MQTT_PROP_REQUEST_PROBLEM_INFORMATION:
        case MQTT_PROP_REQUEST_RESPONSE_INFORMATION:
        case MQTT_PROP_MAXIMUM_QOS:
        case MQTT_PROP_RETAIN_AVAILABLE:
        case MQTT_PROP_WILDCARD_SUB_AVAILABLE:
        case MQTT_PROP_SUBSCRIPTION_ID_AVAILABLE:
        case MQTT_PROP_SHARED_SUB_AVAILABLE:
            if(mqtt_read_byte(gobj, gbuf, &byte)<0) {
                // Error already logged
                JSON_DECREF(property);
                return MQTT_ERR_MALFORMED_PACKET;
            }
            if(property_len_consume(gobj, len, 1, property_name)<0) {
                // Error already logged
                JSON_DECREF(property);
                return MQTT_ERR_MALFORMED_PACKET;
            }
            json_object_set_new(property, "value", json_integer(byte));
            break;

        case MQTT_PROP_SERVER_KEEP_ALIVE:
        case MQTT_PROP_RECEIVE_MAXIMUM:
        case MQTT_PROP_TOPIC_ALIAS_MAXIMUM:
        case MQTT_PROP_TOPIC_ALIAS:
            if(mqtt_read_uint16(gobj, gbuf, &uint16)<0) {
                // Error already logged
                JSON_DECREF(property);
                return MQTT_ERR_MALFORMED_PACKET;
            }
            if(property_len_consume(gobj, len, 2, property_name)<0) {
                // Error already logged
                JSON_DECREF(property);
                return MQTT_ERR_MALFORMED_PACKET;
            }
            json_object_set_new(property, "value", json_integer(uint16));
            break;

        case MQTT_PROP_MESSAGE_EXPIRY_INTERVAL:
        case MQTT_PROP_SESSION_EXPIRY_INTERVAL:
        case MQTT_PROP_WILL_DELAY_INTERVAL:
        case MQTT_PROP_MAXIMUM_PACKET_SIZE:
            if(mqtt_read_uint32(gobj, gbuf, &uint32)<0) {
                // Error already logged
                JSON_DECREF(property);
                return MQTT_ERR_MALFORMED_PACKET;
            }
            if(property_len_consume(gobj, len, 4, property_name)<0) {
                // Error already logged
                JSON_DECREF(property);
                return MQTT_ERR_MALFORMED_PACKET;
            }
            json_object_set_new(property, "value", json_integer(uint32));
            break;

        case MQTT_PROP_SUBSCRIPTION_IDENTIFIER:
            if(mqtt_read_varint(gobj, gbuf, &varint, &byte_count)<0) {
                // Error already logged
                JSON_DECREF(property);
                return MQTT_ERR_MALFORMED_PACKET;
            }
            if(property_len_consume(gobj, len, byte_count, property_name)<0) {
                // Error already logged
                JSON_DECREF(property);
                return MQTT_ERR_MALFORMED_PACKET;
            }
            json_object_set_new(property, "value", json_integer(varint));
            break;

        case MQTT_PROP_CONTENT_TYPE:
        case MQTT_PROP_RESPONSE_TOPIC:
        case MQTT_PROP_ASSIGNED_CLIENT_IDENTIFIER:
        case MQTT_PROP_AUTHENTICATION_METHOD:
        case MQTT_PROP_RESPONSE_INFORMATION:
        case MQTT_PROP_SERVER_REFERENCE:
        case MQTT_PROP_REASON_STRING:
            if(mqtt_read_string(gobj, gbuf, &str1, &slen1)<0) {
                // Error already logged
                JSON_DECREF(property);
                return MQTT_ERR_MALFORMED_PACKET;
            }
            if(property_len_consume(gobj, len, 2 + (uint32_t)slen1, property_name)<0) {
                // Error already logged
                JSON_DECREF(property);
                return MQTT_ERR_MALFORMED_PACKET;
            }
            /*
             *  An empty string is legal and is read as NULL, 0: kept as "".
             *  Up to 7.33.0 json_stringn(NULL, 0) answered NULL, the
             *  property was kept with no value, and the broker died
             *  (strlen of NULL) when it wrote it to a subscriber.
             */
            {
                json_t *jn_str = json_stringn(str1? str1 : "", slen1);
                if(!jn_str) {
                    gobj_log_warning(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_MQTT,
                        "msg",          "%s", "Mqtt property with a string that is no json string",
                        "property",     "%s", property_name,
                        "peername",     "%s", peer_of(gobj),
                        NULL
                    );
                    JSON_DECREF(property);
                    return MQTT_ERR_MALFORMED_PACKET;
                }
                json_object_set_new(property, "value", jn_str);
            }
            break;

        case MQTT_PROP_AUTHENTICATION_DATA:
        case MQTT_PROP_CORRELATION_DATA:
            if(mqtt_read_binary(gobj, gbuf, (uint8_t **)&str1, &slen1)<0) {
                // Error already logged
                JSON_DECREF(property);
                return MQTT_ERR_MALFORMED_PACKET;
            }
            if(property_len_consume(gobj, len, 2 + (uint32_t)slen1, property_name)<0) {
                // Error already logged
                JSON_DECREF(property);
                return MQTT_ERR_MALFORMED_PACKET;
            }

            // Save binary data in base64
            gbuffer_t *gbuf_b64 = gbuffer_binary_to_base64(str1, slen1);
            json_object_set_new(property, "value", json_string(gbuffer_cur_rd_pointer(gbuf_b64)));
            GBUFFER_DECREF(gbuf_b64);
            break;

        case MQTT_PROP_USER_PROPERTY:
            if(mqtt_read_string(gobj, gbuf, &str1, &slen1)<0) {
                // Error already logged
                JSON_DECREF(property);
                return MQTT_ERR_MALFORMED_PACKET;
            }
            if(property_len_consume(gobj, len, 2 + (uint32_t)slen1, property_name)<0) {
                // Error already logged
                JSON_DECREF(property);
                return MQTT_ERR_MALFORMED_PACKET;
            }

            if(mqtt_read_string(gobj, gbuf, &str2, &slen2)<0) {
                // Error already logged
                JSON_DECREF(property);
                return MQTT_ERR_MALFORMED_PACKET;
            }
            if(property_len_consume(gobj, len, 2 + (uint32_t)slen2, property_name)<0) {
                // Error already logged
                JSON_DECREF(property);
                return MQTT_ERR_MALFORMED_PACKET;
            }

            {
                json_t *jn_name = json_stringn(str1? str1 : "", slen1);
                json_t *jn_value = json_stringn(str2? str2 : "", slen2);
                if(!jn_name || !jn_value) {
                    JSON_DECREF(jn_name);
                    JSON_DECREF(jn_value);
                    gobj_log_warning(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_MQTT,
                        "msg",          "%s", "Mqtt property with a string that is no json string",
                        "property",     "%s", property_name,
                        "peername",     "%s", peer_of(gobj),
                        NULL
                    );
                    JSON_DECREF(property);
                    return MQTT_ERR_MALFORMED_PACKET;
                }
                json_object_set_new(property, "name", jn_name);
                json_object_set_new(property, "value", jn_value);
            }
            {
                /*
                 *  Store all user-properties as an array under the fixed key
                 *  "user-property". This preserves duplicate keys and avoids
                 *  collision with standard property names.
                 */
                json_t *arr = json_object_get(all_properties, "user-property");
                if(!arr) {
                    arr = json_array();
                    json_object_set_new(all_properties, "user-property", arr);
                }
                json_array_append_new(arr, property);
            }
            return 0;  /* handled: skip the generic json_object_set_new below */

        default:
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "Mqtt Unsupported property type",
                "property_type","%d", (int)property_identifier,
                "peername",     "%s", peer_of(gobj),
                NULL
            );
            JSON_DECREF(property);
            return MQTT_ERR_MALFORMED_PACKET;
    }

    json_object_set_new(all_properties, property_name, property);
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int mqtt_property_check_all(hgobj gobj, int command, json_t *all_properties)
{
    int ret = 0;
    const char *property_name; json_t *property;
    json_object_foreach(all_properties, property_name, property) {
        /* Validity checks */
        int identifier;
        if(json_is_array(property)) {
            /* user-property array: all items are MQTT_PROP_USER_PROPERTY */
            identifier = MQTT_PROP_USER_PROPERTY;
        } else {
            identifier = (int)kw_get_int(gobj, property, "identifier", 0, KW_REQUIRED);
        }
        if(identifier == MQTT_PROP_REQUEST_PROBLEM_INFORMATION
                || identifier == MQTT_PROP_PAYLOAD_FORMAT_INDICATOR
                || identifier == MQTT_PROP_REQUEST_RESPONSE_INFORMATION
                || identifier == MQTT_PROP_MAXIMUM_QOS
                || identifier == MQTT_PROP_RETAIN_AVAILABLE
                || identifier == MQTT_PROP_WILDCARD_SUB_AVAILABLE
                || identifier == MQTT_PROP_SUBSCRIPTION_ID_AVAILABLE
                || identifier == MQTT_PROP_SHARED_SUB_AVAILABLE) {

            int value = (int)kw_get_int(gobj, property, "value", 0, KW_REQUIRED);
            if(value > 1) {
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_MQTT,
                    "msg",          "%s", "Mqtt check property failed 1",
                    "property",     "%j", property,
                    "peername",     "%s", peer_of(gobj),
                    NULL
                );
                return MQTT_ERR_MALFORMED_PACKET;
            }
        } else if(identifier == MQTT_PROP_MAXIMUM_PACKET_SIZE) {
            int value = (int)kw_get_int(gobj, property, "value", 0, KW_REQUIRED);
            if(value == 0) {
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_MQTT,
                    "msg",          "%s", "Mqtt check property failed 2",
                    "property",     "%j", property,
                    "peername",     "%s", peer_of(gobj),
                    NULL
                );
                return MQTT_ERR_MALFORMED_PACKET;
            }
        } else if(identifier == MQTT_PROP_RECEIVE_MAXIMUM
                || identifier == MQTT_PROP_TOPIC_ALIAS) {

            int value = (int)kw_get_int(gobj, property, "value", 0, KW_REQUIRED);
            if(value == 0) {
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_MQTT,
                    "msg",          "%s", "Mqtt check property failed 3",
                    "property",     "%j", property,
                    "peername",     "%s", peer_of(gobj),
                    NULL
                );
                return MQTT_ERR_MALFORMED_PACKET;
            }
        }

        /* Check for properties on incorrect commands */
        if((ret=mqtt_property_check_command(gobj, command, identifier))<0) {
            // Error already logged
            return ret;
        }
    }

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *property_read_all(hgobj gobj, gbuffer_t *gbuf, int command, int *error)
{
    uint32_t proplen;
    int ret;
    if(error) {
        *error = 0;
    }

    if((ret=mqtt_read_varint(gobj, gbuf, &proplen, NULL))<0) {
        // Error already logged
        if(error) {
            *error = ret;
        }
        return NULL;
    }

    json_t *all_properties = json_object();

    while(proplen > 0) {
        if((ret=property_read(gobj, gbuf, &proplen, all_properties))<0) {
            // Error already logged
            JSON_DECREF(all_properties);
            if(error) {
                *error = ret;
            }
            return NULL;
        }
    }

    if((ret=mqtt_property_check_all(gobj, command, all_properties))<0) {
        // Error already logged
        JSON_DECREF(all_properties);
        if(error) {
            *error = ret;
        }
        return NULL;
    }

    if(gobj_trace_level(gobj) & SHOW_DECODE) {
        gobj_trace_json(
            gobj,
            all_properties,
            "all_properties, command %s", mqtt_command_string(command)
        );
    }

    return all_properties;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *property_get_property(json_t *properties, int identifier)
{
    hgobj gobj = 0;
    const char *identifier_name = mqtt_property_identifier_to_string(identifier);
    json_t *property = kw_get_dict(gobj, properties, identifier_name, 0, 0);
    return property;
}

/***************************************************************************
 *  Return json_int_t, -1 is property not available
 *  return value is an uint8_t
 ***************************************************************************/
// PRIVATE json_int_t property_read_byte(json_t *properties, int identifier)
// {
//     hgobj gobj = 0;
//
//     if(identifier != MQTT_PROP_PAYLOAD_FORMAT_INDICATOR
//             && identifier != MQTT_PROP_REQUEST_PROBLEM_INFORMATION
//             && identifier != MQTT_PROP_REQUEST_RESPONSE_INFORMATION
//             && identifier != MQTT_PROP_MAXIMUM_QOS
//             && identifier != MQTT_PROP_RETAIN_AVAILABLE
//             && identifier != MQTT_PROP_WILDCARD_SUB_AVAILABLE
//             && identifier != MQTT_PROP_SUBSCRIPTION_ID_AVAILABLE
//             && identifier != MQTT_PROP_SHARED_SUB_AVAILABLE
//     ) {
//         gobj_log_warning(gobj, 0,
//             "function",     "%s", __FUNCTION__,
//             "msgset",       "%s", MSGSET_MQTT,
//             "msg",          "%s", "Bad byte property identifier",
//             "identifier",   "%d", identifier,
//             NULL
//         );
//     }
//
//     json_t *property = property_get_property(properties, identifier);
//     if(!property) {
//         return -1;
//     }
//     return kw_get_int(gobj, property, "value", -1, KW_REQUIRED);
// }

/***************************************************************************
 *  Return json_int_t, -1 is property not available
 *  return value is an uint16_t
 ***************************************************************************/
// PRIVATE json_int_t property_read_int16(json_t *properties, int identifier)
// {
//     hgobj gobj = 0;
//
//     if(identifier != MQTT_PROP_SERVER_KEEP_ALIVE
//             && identifier != MQTT_PROP_RECEIVE_MAXIMUM
//             && identifier != MQTT_PROP_TOPIC_ALIAS_MAXIMUM
//             && identifier != MQTT_PROP_TOPIC_ALIAS
//     ) {
//         gobj_log_warning(gobj, 0,
//             "function",     "%s", __FUNCTION__,
//             "msgset",       "%s", MSGSET_MQTT,
//             "msg",          "%s", "Bad int16 property identifier",
//             "identifier",   "%d", identifier,
//             NULL
//         );
//     }
//
//     json_t *property = property_get_property(properties, identifier);
//     if(!property) {
//         return -1;
//     }
//     return kw_get_int(gobj, property, "value", -1, KW_REQUIRED);
// }

/***************************************************************************
 *  Return json_int_t, -1 is property not available
 *  return value is an uint32_t
 ***************************************************************************/
// PRIVATE json_int_t property_read_int32(json_t *properties, int identifier)
// {
//     hgobj gobj = 0;
//
//     if(identifier != MQTT_PROP_MESSAGE_EXPIRY_INTERVAL
//             && identifier != MQTT_PROP_SESSION_EXPIRY_INTERVAL
//             && identifier != MQTT_PROP_WILL_DELAY_INTERVAL
//             && identifier != MQTT_PROP_MAXIMUM_PACKET_SIZE
//     ) {
//         gobj_log_warning(gobj, 0,
//             "function",     "%s", __FUNCTION__,
//             "msgset",       "%s", MSGSET_MQTT,
//             "msg",          "%s", "Bad int32 property identifier",
//             "identifier",   "%d", identifier,
//             NULL
//         );
//     }
//
//     json_t *property = property_get_property(properties, identifier);
//     if(!property) {
//         return -1;
//     }
//     return kw_get_int(gobj, property, "value", -1, KW_REQUIRED);
// }

/***************************************************************************
 *  Return json_int_t, -1 is property not available
 *  return value is an uint32_t
 ***************************************************************************/
PRIVATE json_int_t property_read_varint(json_t *properties, int identifier)
{
    hgobj gobj = 0;

    if(identifier != MQTT_PROP_SUBSCRIPTION_IDENTIFIER
    ) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Bad variant property identifier",
            "identifier",   "%d", identifier,
            "peername",     "%s", peer_of(gobj),
            NULL
        );
    }

    json_t *property = property_get_property(properties, identifier);
    if(!property) {
        return -1;
    }
    return kw_get_int(gobj, property, "value", -1, KW_REQUIRED);
}

/***************************************************************************
 *  Return json_int_t, -1 is property not available
 *  return value is an uint32_t
 ***************************************************************************/
// PRIVATE json_int_t property_read_binary(json_t *properties, int identifier)
// {
//     hgobj gobj = 0;
//
//     if(identifier != MQTT_PROP_CORRELATION_DATA
//             && identifier != MQTT_PROP_AUTHENTICATION_DATA
//     ) {
//         gobj_log_warning(gobj, 0,
//             "function",     "%s", __FUNCTION__,
//             "msgset",       "%s", MSGSET_MQTT,
//             "msg",          "%s", "Bad binary property identifier",
//             "identifier",   "%d", identifier,
//             NULL
//         );
//     }
//
//     json_t *property = property_get_property(properties, identifier);
//     if(!property) {
//         return -1;
//     }
//     return kw_get_int(gobj, property, "value", -1, KW_REQUIRED);
// }

/***************************************************************************
 *  Return NULL if property is not available
 ***************************************************************************/
PRIVATE const char *property_read_string(json_t *properties, int identifier)
{
    hgobj gobj = 0;

    if(identifier != MQTT_PROP_CONTENT_TYPE
            && identifier != MQTT_PROP_RESPONSE_TOPIC
            && identifier != MQTT_PROP_ASSIGNED_CLIENT_IDENTIFIER
            && identifier != MQTT_PROP_AUTHENTICATION_METHOD
            && identifier != MQTT_PROP_RESPONSE_INFORMATION
            && identifier != MQTT_PROP_SERVER_REFERENCE
            && identifier != MQTT_PROP_REASON_STRING
    ) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Bad string property identifier",
            "identifier",   "%d", identifier,
            "peername",     "%s", peer_of(gobj),
            NULL
        );
    }

    json_t *property = property_get_property(properties, identifier);
    if(!property) {
        return NULL;
    }

    return kw_get_str(gobj, property, "value", "", KW_REQUIRED);
}


/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int property_process_connect(hgobj gobj, json_t *all_properties)
{
    const char *property_name; json_t *property;
    json_object_foreach(all_properties, property_name, property) {
        json_int_t identifier;
        if(json_is_array(property)) {
            identifier = MQTT_PROP_USER_PROPERTY;
        } else {
            identifier = kw_get_int(gobj, property, "identifier", 0, KW_REQUIRED);
        }

        switch(identifier) {
            case MQTT_PROP_SESSION_EXPIRY_INTERVAL:
                {
                    json_int_t value = kw_get_int(gobj, property, "value", 0, KW_REQUIRED);
                    gobj_write_integer_attr(gobj, "session_expiry_interval", value);
                }
                break;

            case MQTT_PROP_RECEIVE_MAXIMUM:
                {
                    json_int_t value = kw_get_int(gobj, property, "value", 0, KW_REQUIRED);
                    if(value == 0) {
                        // Protocol error: receive-maximum must not be 0
                        //return -1;
                    } else {
                        gobj_write_integer_attr(gobj, "msgs_out_inflight_maximum", value);
                        gobj_write_integer_attr(gobj, "msgs_out_inflight_quota", value);
                    }
                }
                break;

            case MQTT_PROP_MAXIMUM_PACKET_SIZE:
                {
                    json_int_t value = kw_get_int(gobj, property, "value", 0, KW_REQUIRED);
                    if(value == 0) {
                        //return -1;
                    } else {
                        gobj_write_integer_attr(gobj, "maximum_packet_size", value);
                    }
                }
                break;

            case MQTT_PROP_AUTHENTICATION_METHOD:
                {
                    const char *value = kw_get_str(gobj, property, "value", "", KW_REQUIRED);
                    gobj_write_str_attr(gobj, "auth_method", value);
                }
                break;

            case MQTT_PROP_AUTHENTICATION_DATA:
                {
                    const char *value = kw_get_str(gobj, property, "value", "", KW_REQUIRED);
                    gobj_write_str_attr(gobj, "auth_data", value);
                }
                break;

            case MQTT_PROP_TOPIC_ALIAS_MAXIMUM:
                {
                    PRIVATE_DATA *priv = gobj_priv_data(gobj);
                    json_int_t value = kw_get_int(gobj, property, "value", 0, KW_REQUIRED);
                    priv->client_topic_alias_max = (int)value;
                    if(gobj_trace_level(gobj) & SHOW_DECODE) {
                        trace_msg0("         client topic-alias-maximum: %d", (int)value);
                    }
                }
                break;
        }
    }

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int property_process_will(hgobj gobj, json_t *all_properties)
{
    const char *property_name; json_t *property;
    json_object_foreach(all_properties, property_name, property) {
        json_int_t identifier;
        if(json_is_array(property)) {
            identifier = MQTT_PROP_USER_PROPERTY;
        } else {
            identifier = kw_get_int(gobj, property, "identifier", 0, KW_REQUIRED);
        }
        switch(identifier) {
            case MQTT_PROP_CONTENT_TYPE:
            case MQTT_PROP_CORRELATION_DATA:
            case MQTT_PROP_PAYLOAD_FORMAT_INDICATOR:
            case MQTT_PROP_RESPONSE_TOPIC:
            case MQTT_PROP_USER_PROPERTY:
                break;

            case MQTT_PROP_WILL_DELAY_INTERVAL:
                {
                    json_int_t value = kw_get_int(gobj, property, "value", 0, KW_REQUIRED);
                    gobj_write_integer_attr(gobj, "will_delay_interval", value);
                }
                break;

            case MQTT_PROP_MESSAGE_EXPIRY_INTERVAL:
                {
                    json_int_t value = kw_get_int(gobj, property, "value", 0, KW_REQUIRED);
                    gobj_write_integer_attr(gobj, "will_expiry_interval", value);
                }
                break;

            default:
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_MQTT,
                    "msg",          "%s", "Mqtt auth: will property unknown",
                    "identifier",   "%d", identifier,
                    "peername",     "%s", peer_of(gobj),
                    NULL
                );
                return -1;
        }
    }

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int packet__check_oversize(hgobj gobj, uint32_t remaining_length)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    uint32_t len;

    if(priv->maximum_packet_size == 0) {
        return 0;
    }

    // The whole packet: fixed header byte + Remaining Length field + remaining length
    len = 1 + remaining_length + packet__varint_bytes(remaining_length);
    if(len > priv->maximum_packet_size) {
        return -1;
    } else {
        return 0;
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int send_packet(hgobj gobj, gbuffer_t *gbuf)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->tx_pending = TRUE;    // before the send: its EV_TX_READY may come inside it
    if(priv->iamServer) {
        priv->tx_since_check++;
        priv->tx_bytes_since_empty += (json_int_t)(gbuffer_leftbytes(gbuf) + ANSWER_BUFFER_COST);
        if((*(const uint8_t *)gbuffer_cur_rd_pointer(gbuf) & 0xF0) != CMD_PUBLISH) {
            priv->answers_since_check += (json_int_t)(gbuffer_leftbytes(gbuf) + ANSWER_BUFFER_COST);
        }
    }
    if(gobj_trace_level(gobj) & TRAFFIC) {
        gobj_trace_dump_gbuf(gobj, gbuf, "%s ==> %s",
            gobj_short_name(gobj),
            gobj_short_name(gobj_bottom_gobj(gobj))
        );
    }
    json_t *kw = json_pack("{s:I}",
        "gbuffer", (json_int_t)(uintptr_t)gbuf
    );
    return gobj_send_event(gobj_bottom_gobj(gobj), EV_TX_DATA, kw, gobj);
}

/***************************************************************************
 *  For DISCONNECT, PINGREQ and PINGRESP
 ***************************************************************************/
PRIVATE int send_simple_command(hgobj gobj, uint8_t command)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gbuffer_t *gbuf = build_mqtt_packet(gobj, command, 0);
    if(!gbuf) {
        // Error already logged
        return MQTT_ERR_NOMEM;
    }

    if(gobj_trace_level(gobj) & SHOW_DECODE) {
        trace_msg0("👉👉 Sending simple command as %s %s to '%s' %s",
            priv->iamServer?"broker":"client",
            mqtt_command_string(command),
            priv->client_id,
            gobj_short_name(gobj_bottom_gobj(gobj))
        );
    }
    return send_packet(gobj, gbuf);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int send__connect(
    hgobj gobj,
    json_t *properties // owned
) {
    uint32_t payloadlen;
    uint8_t version;
    uint32_t headerlen;
    uint32_t proplen = 0;
    json_t *local_props = NULL;

    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *mqtt_client_id = gobj_read_str_attr(gobj, "mqtt_client_id");
    const char *mqtt_protocol = gobj_read_str_attr(gobj, "mqtt_protocol");
    uint32_t mqtt_session_expiry_interval = (uint32_t)atoi(
        gobj_read_str_attr(gobj, "mqtt_session_expiry_interval")
    );
    uint16_t keepalive = atoi(gobj_read_str_attr(gobj, "mqtt_keepalive"));
    BOOL clean_session = (atoi(gobj_read_str_attr(gobj, "mqtt_clean_session")))?1:0;

    const char *mqtt_will_topic = gobj_read_str_attr(gobj, "mqtt_will_topic");
    const char *mqtt_will_payload = gobj_read_str_attr(gobj, "mqtt_will_payload");
    int mqtt_will_qos = atoi(gobj_read_str_attr(gobj, "mqtt_will_qos"));
    BOOL mqtt_will_retain = (atoi(gobj_read_str_attr(gobj, "mqtt_will_retain")))?1:0;
    BOOL will = !empty_string(mqtt_will_topic);

    const char *mqtt_will_props_str = gobj_read_str_attr(gobj, "mqtt_will_properties");
    json_t *will_properties = json_object();
    if(!empty_string(mqtt_will_props_str)) {
        json_error_t jerror;
        json_t *parsed = json_loads(mqtt_will_props_str, 0, &jerror);
        if(parsed && json_is_object(parsed)) {
            JSON_DECREF(will_properties);
            will_properties = parsed;
        } else {
            char error_shown[JSON_ERROR_TEXT_LENGTH];
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "Invalid mqtt_will_properties JSON, ignoring",
                "error",        "%s", parsed? "not a json object": json_error_for_log(&jerror, error_shown, sizeof(error_shown)),
                "position",     "%d", parsed? 0: jerror.position,
                NULL
            );
            JSON_DECREF(parsed);
        }
    }

    int protocol = mqtt_p_mqtt5; // "mqttv5" default
    if(strcasecmp(mqtt_protocol, "mqttv5")==0 || strcasecmp(mqtt_protocol, "v5")==0) {
        protocol = mqtt_p_mqtt5;
    } else if(strcasecmp(mqtt_protocol, "mqttv311")==0 || strcasecmp(mqtt_protocol, "v311")==0) {
        protocol = mqtt_p_mqtt311;
    } else if(strcasecmp(mqtt_protocol, "mqttv31")==0 || strcasecmp(mqtt_protocol, "v31")==0) {
        protocol = mqtt_p_mqtt31;
    }

    gobj_write_integer_attr(gobj, "protocol_version", protocol);

    /* Only MQTT v3.1 requires a client id to be sent */
    if(protocol == mqtt_p_mqtt31 && empty_string(mqtt_client_id)) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "client id required in mqtt31 protocol",
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        JSON_DECREF(properties);
        JSON_DECREF(will_properties);
        return MQTT_ERR_PROTOCOL;
    }

    const char *username = gobj_read_str_attr(gobj, "user_id");
    const char *password = gobj_read_str_attr(gobj, "user_passw");

    if(protocol == mqtt_p_mqtt5) {
        /*
         *  RECEIVE_MAXIMUM: tell the broker how many QoS 1/2 messages it can
         *  send to this client simultaneously.
         *  Only include if explicitly provided by the caller (e.g. mqtt_tui via properties).
         *  Do NOT derive from max_inflight_messages — that is a server-side outgoing queue
         *  config, not a client-side receive-capacity advertisement.
         *  If not provided, omit the property; the broker defaults to 65535.
         */
        json_t *prop_rm = property_get_property(properties, MQTT_PROP_RECEIVE_MAXIMUM);
        if(prop_rm) {
            /*
             *  Queues are not open yet (trq_in_msgs is NULL until CONNACK is received).
             *  Persist to priv->max_inflight_messages so open_queues() picks it up.
             */
            uint16_t receive_maximum = (uint16_t) kw_get_int(gobj, prop_rm, "value", 20, 0);
            gobj_write_integer_attr(gobj, "max_inflight_messages", receive_maximum);
        }

        /*
         *  TOPIC_ALIAS_MAXIMUM: tell the broker how many topic aliases it can
         *  use when sending PUBLISH to us. Only sent if topic aliases are enabled.
         */
        if(priv->max_topic_alias > 0) {
            mqtt_property_add_int16(
                gobj, properties, MQTT_PROP_TOPIC_ALIAS_MAXIMUM,
                (uint16_t)priv->max_topic_alias
            );
        }

        /*
         *  MAXIMUM_PACKET_SIZE: the client refuses a larger packet of the
         *  broker, so it tells it, unless the caller already did
         */
        if(priv->max_packet_size > 0 &&
                !property_get_property(properties, MQTT_PROP_MAXIMUM_PACKET_SIZE)) {
            mqtt_property_add_int32(
                gobj, properties, MQTT_PROP_MAXIMUM_PACKET_SIZE,
                (uint32_t)priv->max_packet_size
            );
        }

        mqtt_property_add_int32(
            gobj,
            properties,
            MQTT_PROP_SESSION_EXPIRY_INTERVAL,
            mqtt_session_expiry_interval
        );

        version = PROTOCOL_VERSION_v5;
        headerlen = 10;
        proplen = 0;
        proplen += property__get_length_all(properties);
        proplen += property__get_length_all(local_props);
        uint32_t varbytes = packet__varint_bytes(proplen);
        headerlen += proplen + varbytes;
    } else if(protocol == mqtt_p_mqtt311) {
        version = PROTOCOL_VERSION_v311;
        headerlen = 10;
    } else if(protocol == mqtt_p_mqtt31) {
        version = PROTOCOL_VERSION_v31;
        headerlen = 12;
    } else {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Protocol unknown",
            "protocol",     "%d", protocol,
            NULL
        );
        JSON_DECREF(properties);
        JSON_DECREF(will_properties);
        return -1;
    }

    if(!empty_string(mqtt_client_id)) {
        payloadlen = (uint32_t)(2U+strlen(mqtt_client_id));
    } else {
        payloadlen = 2U;
    }

    if(will) {
        payloadlen += (uint32_t)(2+strlen(mqtt_will_topic) + 2+(uint32_t)strlen(mqtt_will_payload));
        if(protocol == mqtt_p_mqtt5) {
            uint32_t will_proplen = property__get_length_all(will_properties);
            payloadlen += will_proplen + packet__varint_bytes(will_proplen);
        }
    }

    /* After this check we can be sure that the username and password are
     * always valid for the current protocol, so there is no need to check
     * username before checking password. */
    if(protocol == mqtt_p_mqtt31 || protocol == mqtt_p_mqtt311) {
        if(!empty_string(password) && empty_string(username)) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "Invalid combination of user/passw",
                NULL
            );
            JSON_DECREF(properties);
            JSON_DECREF(will_properties);
            return -1;
        }
    }

    if(!empty_string(username)) {
        payloadlen += (uint32_t)(2+strlen(username));
    }
    if(!empty_string(password)) {
        payloadlen += (uint32_t)(2+strlen(password));
    }

    int remaining_length = (int)headerlen + (int)payloadlen;
    gbuffer_t *gbuf = build_mqtt_packet(gobj, CMD_CONNECT, remaining_length);
    if(!gbuf) {
        // Error already logged
        JSON_DECREF(properties);
        JSON_DECREF(local_props);
        JSON_DECREF(will_properties);
        return MQTT_ERR_NOMEM;
    }

    /* Variable header */
    if(version == PROTOCOL_VERSION_v31) {
        mqtt_write_string(gbuf, PROTOCOL_NAME_v31);
    } else {
        mqtt_write_string(gbuf, PROTOCOL_NAME);
    }
    mqtt_write_byte(gbuf, version);
    uint8_t byte = (uint8_t) ((clean_session & 0x1) << 1);
    if(will) {
        byte = byte | (uint8_t)(((mqtt_will_qos&0x3)<<3) | ((will&0x1)<<2));
        if(priv->retain_available) {
            byte |= (uint8_t)((mqtt_will_retain&0x1)<<5);
        }
    }
    if(!empty_string(username)) {
        byte = byte | 0x1<<7;
    }
    if(!empty_string(password)) {
        byte = byte | 0x1<<6;
    }
    mqtt_write_byte(gbuf, byte);
    mqtt_write_uint16(gbuf, keepalive);

    if(protocol == mqtt_p_mqtt5) {
        /* Write properties */
        mqtt_write_varint(gbuf, proplen);
        property__write_all(gobj, gbuf, properties, FALSE);
        property__write_all(gobj, gbuf, local_props, FALSE);
    }
    JSON_DECREF(properties);
    JSON_DECREF(local_props)

    /* Payload */
    if(!empty_string(mqtt_client_id)) {
        mqtt_write_string(gbuf, mqtt_client_id);
    } else {
        mqtt_write_uint16(gbuf, 0);
    }
    if(will) {
        if(protocol == mqtt_p_mqtt5) {
            /* Write will properties */
            property__write_all(gobj, gbuf, will_properties, TRUE);
        }
        mqtt_write_string(gbuf, mqtt_will_topic);
        mqtt_write_string(gbuf, mqtt_will_payload);
    }
    JSON_DECREF(will_properties);

    if(!empty_string(username)) {
        mqtt_write_string(gbuf, username);
    }
    if(!empty_string(password)) {
        mqtt_write_string(gbuf, password);
        gbuffer_set_secret(gbuf, TRUE);     // its dumps (here and in the transport) hide it
    }

    gobj_write_integer_attr(gobj, "keepalive", keepalive);

    const char *url = gobj_read_str_attr(gobj, "url");
    if(gobj_trace_level(gobj) & SHOW_DECODE) {
        trace_msg0(
        "👉👉 client Sending CONNECT to \n"
        "   url '%s' \n"
        "   client '%s' \n"
        "   username '%s' \n"
        "   protocol_version '%s' \n"
        "   clean_start %d, session_expiry_interval %d \n"
        "   will-topic %s, will-payload %s, will_retain %d, will_qos %d \n"
        "   keepalive %d \n",
            (char *)url,
            (char *)mqtt_client_id,
            (char *)username,
            (char *)mqtt_protocol,
            (int)clean_session,
            (int)mqtt_session_expiry_interval,
            mqtt_will_topic,
            mqtt_will_payload,
            (int)mqtt_will_retain,
            (int)mqtt_will_qos,
            (int)keepalive
        );
        if(properties) {
            gobj_trace_json(gobj, properties, "Sending CONNECT properties");
        }
    }

    return send_packet(gobj, gbuf);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int send__connack(
    hgobj gobj,
    uint8_t ack,
    uint8_t reason_code,
    json_t *connack_props // owned
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    uint32_t remaining_length = 2;

    if(gobj_trace_level(gobj) & SHOW_DECODE) {
        trace_msg0("👉👉 Sending CONNACK as %s to '%s' %s (ack %d, reason: %d '%s')",
            priv->iamServer?"broker":"client",
            priv->client_id,
            gobj_short_name(gobj_bottom_gobj(gobj)),
            ack,
            reason_code,
            mqtt_reason_string(reason_code)
        );
        if(connack_props) {
            gobj_trace_json(gobj, connack_props, "Sending CONNACK properties");
        }
    }

    if(priv->protocol_version == mqtt_p_mqtt5) {
        if(reason_code < 128 && priv->retain_available == FALSE) {
            mqtt_property_add_byte(gobj, connack_props, MQTT_PROP_RETAIN_AVAILABLE, 0);
        }
        if(reason_code < 128 && priv->max_packet_size > 0) {
            mqtt_property_add_int32(gobj, connack_props, MQTT_PROP_MAXIMUM_PACKET_SIZE, priv->max_packet_size);
        }
        if(reason_code < 128 && priv->max_inflight_messages > 0) {
            mqtt_property_add_int16(
                gobj, connack_props, MQTT_PROP_RECEIVE_MAXIMUM, priv->max_inflight_messages
            );
        }

        if(reason_code < 128 && priv->max_qos != 2) {
            /*
             *  A byte property: up to 7.30.26 the int16 adder refused it (an
             *  ERROR per CONNECT, the limit not announced), and a refusal,
             *  with no properties, logged "Mqtt proplist NULL"
             */
            mqtt_property_add_byte(
                gobj, connack_props, MQTT_PROP_MAXIMUM_QOS, (uint8_t)priv->max_qos
            );
        }

        remaining_length += property__get_remaining_length(connack_props);
    }

    if(packet__check_oversize(gobj, remaining_length)<0) {
        JSON_DECREF(connack_props);
        return -1;
    }

    gbuffer_t *gbuf = build_mqtt_packet(gobj, CMD_CONNACK, remaining_length);
    if(!gbuf) {
        // Error already logged
        JSON_DECREF(connack_props);
        return MQTT_ERR_NOMEM;
    }
    gbuffer_append_char(gbuf, ack);
    gbuffer_append_char(gbuf, reason_code);
    if(priv->protocol_version == mqtt_p_mqtt5) {
        property__write_all(gobj, gbuf, connack_props, TRUE);
    }
    JSON_DECREF(connack_props);
    return send_packet(gobj, gbuf);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int send__disconnect(
    hgobj gobj,
    uint8_t reason_code,
    json_t *properties
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_write_bool_attr(gobj, "send_disconnect", FALSE);

    if(gobj_trace_level(gobj) & SHOW_DECODE) {
        if(priv->iamServer) {
            trace_msg0("👉👉 Sending DISCONNECT as %s to '%s' (%d '%s')",
                priv->iamServer?"broker":"client",
                priv->client_id,
                reason_code,
                mqtt_reason_string(reason_code)
            );
        } else {
            trace_msg0("👉👉 Sending client DISCONNECT as %s to '%s'",
                priv->iamServer?"broker":"client",
                priv->client_id
            );
        }
    }

    uint32_t remaining_length;

    if(priv->protocol_version == mqtt_p_mqtt5 && (reason_code != 0 || properties)) {
        remaining_length = 1;
        if(properties) {
            remaining_length += property__get_remaining_length(properties);
        }
    } else {
        remaining_length = 0;
    }

    gbuffer_t *gbuf = build_mqtt_packet(gobj, CMD_DISCONNECT, remaining_length);
    if(!gbuf) {
        // Error already logged
        return MQTT_ERR_NOMEM;
    }

    if(priv->protocol_version == mqtt_p_mqtt5 && (reason_code != 0 || properties)) {
        gbuffer_append_char(gbuf, reason_code);
        if(properties) {
            property__write_all(gobj, gbuf, properties, TRUE);
        }
    }

    return send_packet(gobj, gbuf);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int handle__pingreq_s(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->iamServer) {
        return send_simple_command(gobj, CMD_PINGRESP);
    } else {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt CMD_PINGREQ and not broker",
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        return MQTT_ERR_PROTOCOL;
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int handle__pingresp_c(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->in_session) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt CMD_PINGRESP: not in session",
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        return MQTT_ERR_PROTOCOL;
    }

    if(priv->iamServer) {
        if(!priv->is_bridge) {
            // It seems the broker shouldn't receive pingresp, only if it's bridged.
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "Mqtt CMD_PINGREQ: not bridge",
                "peername",     "%s", peer_of(gobj),
                NULL
            );
            return MQTT_ERR_PROTOCOL;
        }
    } else {
        /*
         *  Client
         *  Reset ping check timer
         */
        priv->timer_check_ping = 0;
    }

    return MQTT_ERR_SUCCESS;
}

/***************************************************************************
 *  For PUBACK, PUBCOMP, PUBREC, and PUBREL
 ***************************************************************************/
PRIVATE int send_command_with_mid(
    hgobj gobj,
    uint8_t command,
    uint16_t mid,
    BOOL dup,
    uint8_t reason_code,
    json_t *properties
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int remaining_length = 2;

    if(gobj_trace_level(gobj) & SHOW_DECODE) {
        trace_msg0("👉👉 Sending as %s, %s to '%s' (mid %ld, reason: %d '%s')",
            priv->iamServer?"broker":"client",
            mqtt_command_string(command & 0xF0),
            priv->client_id,
            (long)mid,
            reason_code,
            mqtt_reason_string(reason_code)
        );
    }

    if(dup) {
        command |= 8;
    }
    if(priv->protocol_version == mqtt_p_mqtt5) {
        if(reason_code != 0 || properties) {
            remaining_length += 1; // reason code byte
            remaining_length += property__get_remaining_length(properties); // property length varint + properties
        }
    }
    gbuffer_t *gbuf = build_mqtt_packet(gobj, command, remaining_length);
    if(!gbuf) {
        // Error already logged
        return MQTT_ERR_NOMEM;
    }

    mqtt_write_uint16(gbuf, mid);

    if(priv->protocol_version == mqtt_p_mqtt5) {
        if(reason_code != 0 || properties) {
            mqtt_write_byte(gbuf, reason_code);
            if(property__write_all(gobj, gbuf, properties, TRUE)<0) {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_INTERNAL,
                    "msg",          "%s", "property__write_all() failed",
                    NULL
                );
            }
        }
    }

    JSON_DECREF(properties)

    return send_packet(gobj, gbuf);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int send__puback(hgobj gobj, uint16_t mid, uint8_t reason_code, json_t *properties)
{
    //util__increment_receive_quota(mosq);
    /* We don't use Reason String or User Property yet. */
    return send_command_with_mid(gobj, CMD_PUBACK, mid, FALSE, reason_code, properties);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int send__pubcomp(hgobj gobj, uint16_t mid, json_t *properties)
{
    //util__increment_receive_quota(mosq);
    /* We don't use Reason String or User Property yet. */
    return send_command_with_mid(gobj, CMD_PUBCOMP, mid, FALSE, 0, properties);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int send__pubrec(hgobj gobj, uint16_t mid, uint8_t reason_code, json_t *properties)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(reason_code >= 0x80 && priv->protocol_version == mqtt_p_mqtt5) {
        //util__increment_receive_quota(mosq);
    }
    /* We don't use Reason String or User Property yet. */
    return send_command_with_mid(gobj, CMD_PUBREC, mid, FALSE, reason_code, properties);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int send__pubrel(hgobj gobj, uint16_t mid, json_t *properties)
{
    /* We don't use Reason String or User Property yet. */
    return send_command_with_mid(gobj, CMD_PUBREL|2, mid, FALSE, 0, properties);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int send__publish(
    hgobj gobj,
    uint16_t mid,
    const char *topic,
    gbuffer_t *gbuf_payload, // not owned
    uint8_t qos,
    BOOL retain,
    BOOL dup,
    json_t *properties, // not owned
    uint32_t expiry_interval
) {
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->retain_available) {
        retain = FALSE;
    }

    if(gobj_trace_level(gobj) & SHOW_DECODE) {
        trace_msg0("👉👉 Sending PUBLISH as %s to '%s', topic '%s' (dup %d, qos %d, retain %d, mid %d)",
            priv->iamServer?"broker":"client",
            SAFE_PRINT(priv->client_id),
            topic,
            dup,
            qos,
            retain,
            mid
        );
    }

    if(gobj_trace_level(gobj) & MESSAGES2) {
        trace_machine2("🔶🔷🔷 ==> SEND PUBLISH, session '%s', topic '%s', qos %d, retain %d %s",
            priv->client_id,
            topic,
            qos,
            retain,
            retain?"🔀🔀":""
        ); // ♥🔵🔴💙🔷🔶🔀💾
    }

    unsigned int packetlen;
    unsigned int proplen = 0, varbytes;
    json_t *expiry_prop = 0;

    char *payload = gbuf_payload?gbuffer_cur_rd_pointer(gbuf_payload):NULL;
    int payloadlen = gbuf_payload?(int)gbuffer_leftbytes(gbuf_payload):0;

    if(topic) {
        packetlen = 2 + (unsigned int)strlen(topic) + payloadlen;
    } else {
        packetlen = 2 + payloadlen;
    }
    if(qos > 0) {
        packetlen += 2; /* For message id */
    }
    json_t *topic_alias_prop = NULL;
    int new_alias_id = 0;   // the alias this packet gives to its topic, held when the packet is built

    if(priv->protocol_version == mqtt_p_mqtt5) {
        proplen = 0;
        /*
         *  Remove message-expiry-interval from properties to avoid duplication;
         *  it's handled separately via the expiry_interval parameter,
         *  which may have been adjusted for elapsed time.
         */
        if(properties) {
            json_object_del(properties, "message-expiry-interval");
        }
        proplen += property__get_length_all(properties);
        if(expiry_interval > 0) {
            expiry_prop = json_object();

            mqtt_property_add_int32(
                gobj, expiry_prop, MQTT_PROP_MESSAGE_EXPIRY_INTERVAL, expiry_interval
            );
            // expiry_prop.client_generated = FALSE;
            proplen += property__get_length_all(expiry_prop);
        }

        /*
         *  Outgoing topic alias: assign alias when remote peer supports it.
         *  Server mode: bounded by client_topic_alias_max (from client's CONNECT).
         *  Client mode: bounded by server_topic_alias_max (from broker's CONNACK).
         */
        int outgoing_alias_max = priv->iamServer ?
            priv->client_topic_alias_max : priv->server_topic_alias_max;
        if(topic && outgoing_alias_max > 0) {
            json_t *jn_existing = json_object_get(priv->jn_outgoing_alias_map, topic);
            if(jn_existing) {
                /*
                 *  Topic already has an alias assigned, reuse it with empty topic
                 */
                int alias_id = (int)json_integer_value(jn_existing);
                topic_alias_prop = json_object();
                mqtt_property_add_int16(gobj, topic_alias_prop, MQTT_PROP_TOPIC_ALIAS, alias_id);
                proplen += property__get_length_all(topic_alias_prop);
                /* Send empty topic: subtract topic length from packetlen */
                packetlen -= (unsigned int)strlen(topic);
                topic = NULL;
            } else if(priv->next_outgoing_alias <= outgoing_alias_max) {
                /*
                 *  Assign a new alias for this topic. It is held (the map,
                 *  the next alias) only once the packet that tells it to
                 *  the peer is built: up to 7.33.0 it was held here, and
                 *  when this packet was then dropped by its size the next
                 *  PUBLISH of the topic went out with an empty topic and
                 *  an alias the peer never got (a protocol error for it).
                 */
                new_alias_id = priv->next_outgoing_alias;
                topic_alias_prop = json_object();
                mqtt_property_add_int16(gobj, topic_alias_prop, MQTT_PROP_TOPIC_ALIAS, new_alias_id);
                proplen += property__get_length_all(topic_alias_prop);
            }
        }

        if(gobj_trace_level(gobj) & SHOW_DECODE) {
            trace_msg0("         send__publish topic_alias: iamServer=%d, topic='%s', "
                "outgoing_alias_max=%d, topic_alias_prop=%p, proplen=%d",
                priv->iamServer,
                topic ? topic : "(null)",
                outgoing_alias_max,
                topic_alias_prop,
                proplen
            );
        }

        varbytes = packet__varint_bytes(proplen);
        if(varbytes > 4) {
            /*
                Protocol limit: 4 bytes for Remaining Length field (not 5)
                Maximum value: 268,435,455 bytes (~256 MB)
                Actual payload: Slightly less after subtracting headers
                According to the MQTT specification - it's strictly limited to 4 bytes maximum.
             */
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "Dropping Remaining Length > 4",
                "packetlen",    "%d", packetlen,
                NULL
            );
            JSON_DECREF(expiry_prop)
            JSON_DECREF(topic_alias_prop)
            return MQTT_ERR_OVERSIZE_PACKET;
        } else {
            packetlen += proplen + varbytes;
        }
    }
    if(packet__check_oversize(gobj, packetlen)<0) {
        /*
         *  Over the Maximum Packet Size the peer announced: not sent [MQTT-3.1.2-25].
         *  The caller drops it from the queue. The peer chose the limit,
         *  and what is published to it is not its choice: said once per
         *  connection and counted (msgs_dropped_oversize). Up to 7.33.0
         *  it was said for each one, and the two properties made above
         *  were never freed.
         */
        priv->msgs_dropped_oversize++;
        gobj_write_integer_attr(gobj, "msgs_dropped_oversize", priv->msgs_dropped_oversize);
        if(!priv->oversize_said) {
            priv->oversize_said = TRUE;
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "Dropping too large outgoing PUBLISH",
                "client_id",    "%s", SAFE_PRINT(priv->client_id),
                "peername",     "%s", peer_of(gobj),
                "topic",        "%s", SAFE_PRINT(topic),
                "packetlen",    "%d", packetlen,
                "maximum_packet_size", "%d", (int)priv->maximum_packet_size,
                NULL
            );
        }
        JSON_DECREF(expiry_prop)
        JSON_DECREF(topic_alias_prop)
        return MQTT_ERR_OVERSIZE_PACKET;
    }

    uint8_t command = (uint8_t)(CMD_PUBLISH | (uint8_t)((dup&0x1)<<3) | (uint8_t)(qos<<1) | retain);

    gbuffer_t *gbuf = build_mqtt_packet(gobj, command, packetlen);
    if(!gbuf) {
        // Error already logged
        JSON_DECREF(expiry_prop)
        JSON_DECREF(topic_alias_prop)
        return MQTT_ERR_NOMEM;
    }

    if(new_alias_id) {
        /*
         *  The packet goes: its topic has the alias from now on
         */
        priv->next_outgoing_alias = new_alias_id + 1;
        json_object_set_new(
            priv->jn_outgoing_alias_map, topic, json_integer(new_alias_id)
        );
    }

    /* Variable header (topic string) */
    if(topic) {
        mqtt_write_string(gbuf, topic);
    } else {
        mqtt_write_uint16(gbuf, 0);
    }
    if(qos > 0) {
        mqtt_write_uint16(gbuf, mid);
    }

    if(priv->protocol_version == mqtt_p_mqtt5) {
        mqtt_write_varint(gbuf, proplen);
        property__write_all(gobj, gbuf, properties, FALSE);
        if(expiry_interval > 0) {
            property__write_all(gobj, gbuf, expiry_prop, FALSE);
        }
        if(topic_alias_prop) {
            property__write_all(gobj, gbuf, topic_alias_prop, FALSE);
        }
    }
    JSON_DECREF(expiry_prop);
    JSON_DECREF(topic_alias_prop);

    /* Payload */
    if(payloadlen) {
        mqtt_write_bytes(gbuf, payload, payloadlen);
    }

    return send_packet(gobj, gbuf);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int send__subscribe(
    hgobj gobj,
    int mid,
    json_t *subs,
    int qos,
    json_t *properties // not owned
) {
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    uint32_t packetlen = 2;

    int idx; json_t *jn_sub;
    json_array_foreach(subs, idx, jn_sub) {
        const char *sub = json_string_value(jn_sub);
        size_t tlen = strlen(sub);
        if(tlen > UINT16_MAX) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "Mqtt subscribe: sub TOO LARGE",
                "subs",         "%j", subs,
                NULL
            );
            return -1;
        }
        packetlen += 2U+(uint16_t)tlen + 1U;
    }

    if(priv->protocol_version == mqtt_p_mqtt5) {
        packetlen += property__get_remaining_length(properties);
    }

    uint8_t command = CMD_SUBSCRIBE | (1<<1);
    gbuffer_t *gbuf = build_mqtt_packet(gobj, command, packetlen);
    if(!gbuf) {
        // Error already logged
        return MQTT_ERR_NOMEM;
    }

    mqtt_write_uint16(gbuf, mid);

    if(priv->protocol_version == mqtt_p_mqtt5) {
        property__write_all(gobj, gbuf, properties, TRUE);
    }

    /* Payload */
    json_array_foreach(subs, idx, jn_sub) {
        const char *sub = json_string_value(jn_sub);
        mqtt_write_string(gbuf, sub);
        mqtt_write_byte(gbuf, (uint8_t)qos);
    }

    if(gobj_trace_level(gobj) & SHOW_DECODE) {
        char *topics = json2uglystr(subs);
        trace_msg0("👉👉 Sending SUBSCRIBE as %s client id '%s', topic '%s' (qos %d, mid %d)",
            priv->iamServer?"broker":"client",
            SAFE_PRINT(priv->client_id),
            topics,
            qos,
            mid
        );
        GBMEM_FREE(topics)
    }

    return send_packet(gobj, gbuf);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int send__unsubscribe(
    hgobj gobj,
    int mid,
    json_t *subs,
    json_t *properties
) {
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    uint32_t packetlen = 2;

    int idx; json_t *jn_sub;
    json_array_foreach(subs, idx, jn_sub) {
        const char *sub = json_string_value(jn_sub);
        size_t tlen = strlen(sub);
        if(tlen > UINT16_MAX) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "Mqtt subscribe: sub TOO LARGE",
                "subs",         "%j", subs,
                NULL
            );
            return -1;
        }
        packetlen += 2U+(uint16_t)tlen;
    }

    if(priv->protocol_version == mqtt_p_mqtt5) {
        packetlen += property__get_remaining_length(properties);
    }

    uint8_t command = CMD_UNSUBSCRIBE | (1<<1);
    gbuffer_t *gbuf = build_mqtt_packet(gobj, command, packetlen);
    if(!gbuf) {
        // Error already logged
        return MQTT_ERR_NOMEM;
    }

    mqtt_write_uint16(gbuf, mid);

    if(priv->protocol_version == mqtt_p_mqtt5) {
        /* We don't use User Property yet. */
        property__write_all(gobj, gbuf, properties, TRUE);
    }

    /* Payload */
    json_array_foreach(subs, idx, jn_sub) {
        const char *sub = json_string_value(jn_sub);
        mqtt_write_string(gbuf, sub);
    }

    if(gobj_trace_level(gobj) & SHOW_DECODE) {
        char *topics = json2uglystr(subs);
        trace_msg0("👉👉 Sending UNSUBSCRIBE as %s client id '%s', topic '%s' (mid %d)",
            priv->iamServer?"broker":"client",
            SAFE_PRINT(priv->client_id),
            topics,
            mid
        );
        GBMEM_FREE(topics)
    }

    return send_packet(gobj, gbuf);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int will__read(
    hgobj gobj,
    gbuffer_t *gbuf
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int ret = 0;
    if(priv->protocol_version == PROTOCOL_VERSION_v5) {
        json_t *properties = property_read_all(gobj, gbuf, CMD_WILL, &ret);
        if(!properties) {
            return ret;
        }
        if(property_process_will(gobj, properties)<0) {
            // Error already logged
            JSON_DECREF(properties)
            return -1;
        };
        /*
         *  Save will properties for forwarding with will message
         *  (user properties, content-type, etc.)
         *  Remove will-delay-interval as it's not a valid PUBLISH property
         */
        json_object_del(properties, "will-delay-interval");
        JSON_DECREF(priv->jn_will_properties)
        priv->jn_will_properties = properties; // owned
    }
    char *will_topic; uint16_t tlen;
    if((ret=mqtt_read_string(gobj, gbuf, &will_topic, &tlen))<0) {
        // Error already logged
        return ret;
    }
    if(!tlen) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt will: not topic",
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        return MQTT_ERR_PROTOCOL;
    }
    gobj_write_strn_attr(gobj, "will_topic", will_topic, tlen);

    if((ret=mqtt_pub_topic_check2(will_topic, tlen))<0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt will: invalid topic",
            "topic",        "%s", gobj_read_str_attr(gobj, "will_topic"),
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        return ret;
    }

    uint16_t payloadlen;
    if((ret=mqtt_read_uint16(gobj, gbuf, &payloadlen))<0) {
        // Error already logged
        return ret;
    }
    if(payloadlen > 0) {
        GBUFFER_DECREF(priv->gbuf_will_payload);
        priv->gbuf_will_payload = gbuffer_create(payloadlen, payloadlen);
        if(!priv->gbuf_will_payload) {
            // Error already logged
            return MQTT_ERR_NOMEM;
        }
        uint8_t *p = gbuffer_cur_rd_pointer(priv->gbuf_will_payload);
        if((ret=mqtt_read_bytes(gobj, gbuf, p, (uint32_t)payloadlen))<0) {
            // Error already logged
            return ret;
        }
        gbuffer_set_wr(priv->gbuf_will_payload, payloadlen);
    }

    return 0;
}

/***************************************************************************
 *  Server
 ***************************************************************************/
PRIVATE int handle__connect(hgobj gobj, gbuffer_t *gbuf, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->in_session) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt CMD_CONNECT: already in session",
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        return -1;
    }

    if(!priv->iamServer) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt CMD_CONNECT: not server",
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        return -1;
    }

    /*-------------------------------------------*
     *      Protocol name and version
     *-------------------------------------------*/
    char protocol_name[7];
    mqtt_protocol_t protocol_version;
    BOOL is_bridge = FALSE;
    uint8_t version_byte;

    if(!gbuf) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt CMD_CONNECT: gbuf NULL",
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        return -1;
    }

    uint16_t slen;
    if(mqtt_read_uint16(gobj, gbuf, &slen)<0) {
        // Error already logged
        return -1;
    }
    if(slen != 4 /* MQTT */ && slen != 6 /* MQIsdp */) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt CMD_CONNECT: invalid MQTT protocol name length",
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        return -1;
    }

    if(mqtt_read_bytes(gobj, gbuf, protocol_name, slen) < 0) {
        // Error already logged
        return -1;
    }
    protocol_name[slen] = '\0';

    if(mqtt_read_byte(gobj, gbuf, &version_byte)<0) {
        // Error already logged
        return -1;
    }
    if(strcmp(protocol_name, PROTOCOL_NAME_v31)==0) {
        if((version_byte & 0x7F) != PROTOCOL_VERSION_v31) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "Mqtt Invalid protocol version",
                "version",      "%d", (int)version_byte,
                "peername",     "%s", peer_of(gobj),
                NULL
            );
            send__connack(gobj, 0, CONNACK_REFUSED_PROTOCOL_VERSION, NULL);
            return MQTT_ERR_CONN_REFUSED;    // refused by policy, not malformed
        }
        protocol_version = mqtt_p_mqtt31;
        if((version_byte & 0x80) == 0x80) {
            is_bridge = TRUE;
        }
    } else if(strcmp(protocol_name, PROTOCOL_NAME)==0) {
        if((version_byte & 0x7F) == PROTOCOL_VERSION_v311) {
            protocol_version = mqtt_p_mqtt311;

            if((version_byte & 0x80) == 0x80) {
                is_bridge = TRUE;
            }
        } else if((version_byte & 0x7F) == PROTOCOL_VERSION_v5) {
            protocol_version = mqtt_p_mqtt5;
        } else {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "Mqtt Invalid protocol version",
                "version",      "%d", (int)version_byte,
                "peername",     "%s", peer_of(gobj),
                NULL
            );
            send__connack(gobj, 0, CONNACK_REFUSED_PROTOCOL_VERSION, NULL);
            return MQTT_ERR_CONN_REFUSED;    // refused by policy, not malformed
        }
        if(priv->frame_head.flags != 0x00) {
            /* Reserved flags not set to 0, must disconnect. */
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "Mqtt Reserved flags not set to 0",
                "flags",        "%d", (int)priv->frame_head.flags,
                "peername",     "%s", peer_of(gobj),
                NULL
            );
            return -1;
        }

    } else {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt Invalid protocol",
            "protocol",     "%s", protocol_name,
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        return -1;
    }

    gobj_write_str_attr(gobj, "protocol_name", protocol_name);
    gobj_write_integer_attr(gobj, "protocol_version", protocol_version);
    gobj_write_bool_attr(gobj, "is_bridge", is_bridge);

    if(is_bridge) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt bridge not supported",
            "version",      "%d", (int)version_byte,
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        send__connack(gobj, 0, MQTT_RC_UNSPECIFIED, NULL);
        return MQTT_ERR_CONN_REFUSED;    // refused by policy, not malformed
    }

    /*-------------------------------------------*
     *      Connect flags
        ## What is the purpose of `cleanSession`?

        `cleanSession` (MQTT 3.1.1) controls whether the broker should create a **new session** or **resume a previous one** for a client.

        ### `cleanSession = 1`
        A **new, non-persistent session** is created:
        - Previous session data is **discarded**.
        - Broker does **not** store:
          - Subscriptions
          - Pending QoS 1/2 messages
          - Inflight message state
        - When the client disconnects, the session is **deleted**.

        Use this when the client does not need message history or persistent subscriptions.

        ### `cleanSession = 0`
        A **persistent session** is used:
        - Broker **keeps**:
          - Subscriptions
          - Pending QoS 1/2 messages for offline delivery
          - Inflight message state
        - If the client reconnects with the same Client ID, the broker **restores** the session.

        Use this when the client must not lose messages during disconnections.

        ### MQTT 5 equivalence
        `cleanSession` was split into:
        - `cleanStart`
        - `sessionExpiryInterval`

        Mapping:
        - `cleanSession=1` → `cleanStart=true`, `sessionExpiry=0`
        - `cleanSession=0` → `cleanStart=FALSE`, `sessionExpiry>0`

        ### Summary
        `cleanSession` determines whether MQTT sessions are **temporary** or **persistent**, controlling how subscriptions and queued messages survive client disconnections.

     *-------------------------------------------*/
    uint8_t connect_flags;
    uint32_t session_expiry_interval;
    uint8_t clean_start;
    uint8_t will, will_retain, will_qos;
    uint8_t username_flag, password_flag;

    if(mqtt_read_byte(gobj, gbuf, &connect_flags)<0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt: no connect_flags ",
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        return -1;
    }

    if(protocol_version == mqtt_p_mqtt311 || protocol_version == mqtt_p_mqtt5) {
        if((connect_flags & 0x01) != 0x00) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "Mqtt: bad connect_flags",
                "connect_flags","%d", (int)connect_flags,
                "peername",     "%s", peer_of(gobj),
                NULL
            );
            return -1;
        }
    }

    clean_start = (connect_flags & 0x02) >> 1;

    /* session_expiry_interval will be overriden if the properties are read later */
    if(clean_start == FALSE && protocol_version != mqtt_p_mqtt5) {
        /* v3* has clean_start == FALSE mean the session never expires */
        session_expiry_interval = UINT32_MAX;
    } else {
        session_expiry_interval = 0;
    }

    will = connect_flags & 0x04;
    will_qos = (connect_flags & 0x18) >> 3;
    if(will_qos == 3) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt: Invalid Will QoS in CONNECT",
            "connect_flags","%d", (int)connect_flags,
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        return -1;
    }

    will_retain = ((connect_flags & 0x20) == 0x20);
    password_flag = connect_flags & 0x40;
    username_flag = connect_flags & 0x80;

    if(will && will_retain && priv->retain_available == FALSE) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt: retain not available",
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        if(protocol_version == mqtt_p_mqtt5) {
            send__connack(gobj, 0, MQTT_RC_RETAIN_NOT_SUPPORTED, NULL);
        }
        return MQTT_ERR_CONN_REFUSED;    // refused by policy, not malformed
    }

    gobj_write_bool_attr(gobj, "clean_start", clean_start);
    gobj_write_integer_attr(gobj, "session_expiry_interval", session_expiry_interval);
    gobj_write_bool_attr(gobj, "will", will);
    gobj_write_bool_attr(gobj, "will_retain", will_retain);
    gobj_write_integer_attr(gobj, "will_qos", will_qos);

    /*-------------------------------------------*
     *      Keepalive
     *-------------------------------------------*/
    uint16_t keepalive;
    if(mqtt_read_uint16(gobj,gbuf, &keepalive)<0) {
        // Error already logged
        return -1;
    }
    gobj_write_integer_attr(gobj, "keepalive", keepalive);

    /*-------------------------------------------*
     *      Properties
     *-------------------------------------------*/
    json_t *connect_properties = NULL;
    if(protocol_version == mqtt_p_mqtt5) {
        connect_properties = property_read_all(gobj, gbuf, CMD_CONNECT, 0);
        if(!connect_properties) {
            // Error already logged
            return -1;
        }
        property_process_connect(gobj, connect_properties);
        // In properties is getting session_expiry_interval
        session_expiry_interval = priv->session_expiry_interval;
    }

    if(will && will_qos > priv->max_qos){
        if(protocol_version == mqtt_p_mqtt5){
            send__connack(gobj, 0, MQTT_RC_QOS_NOT_SUPPORTED, NULL);
        }
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt: Unsupporred Will QoS in CONNECT",
            "connect_flags","%d", (int)connect_flags,
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        JSON_DECREF(connect_properties)     // up to 7.30.26 it leaked
        return MQTT_ERR_CONN_REFUSED;    // refused by policy, not malformed
    }

    // TODO Auth method not supported by now
    //if(mosquitto_property_read_string(
    //    properties,
    //    MQTT_PROP_AUTHENTICATION_METHOD,
    //    &context->auth_method,
    //    FALSE)
    //) {
    //    mosquitto_property_read_binary(
    //        properties,
    //        MQTT_PROP_AUTHENTICATION_DATA,
    //        &auth_data,
    //        &auth_data_len,
    //        FALSE
    //    );
    //}

    /*-------------------------------------------*
     *      Client id
        ## Is the Client ID required in the MQTT protocol?

        ### MQTT 3.1.1
        Yes — the Client ID **must** be included in the CONNECT packet.
        However:
        - It **may be empty** **only if** `cleanSession = 1`.
        - If empty and the broker does not allow it, the connection is rejected.
        - Some brokers auto-generate a Client ID when it is empty.

        ### MQTT 5.0
        Yes — the Client ID field is still required, **but it may be empty**.
        If empty:
        - The broker **may assign a Server-Generated Client ID**.
        - Acceptance depends on broker configuration.

        ### Summary
        The Client ID is **always required by the protocol**, but:
        - **3.1.1:** can be empty only with `cleanSession=1`.
        - **5.0:** can be empty; broker may generate one.

        For maximum compatibility, it is recommended to **always provide a unique Client ID**.
     *
     *-------------------------------------------*/
    char uuid[70];
    char *client_id = NULL;
    BOOL assigned_id = FALSE;
    uint16_t client_id_len;

    if(mqtt_read_string(gobj, gbuf, &client_id, &client_id_len)<0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt: bad client id",
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        JSON_DECREF(connect_properties);
        return -1;
    }

    if(client_id_len == 0) {
        if(protocol_version == mqtt_p_mqtt31) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "Mqtt: no client id",
                "peername",     "%s", peer_of(gobj),
                NULL
            );
            send__connack(gobj, 0, CONNACK_REFUSED_IDENTIFIER_REJECTED, NULL);
            JSON_DECREF(connect_properties);
            return MQTT_ERR_CONN_REFUSED;    // refused by policy, not malformed

        } else { /* mqtt311/mqtt5 */
            client_id = NULL;
            if((protocol_version == mqtt_p_mqtt311 && clean_start == 0) ||
                    priv->allow_zero_length_clientid == FALSE) {
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_MQTT,
                    "msg",          "%s", "Mqtt: refuse empty client id",
                    "peername",     "%s", peer_of(gobj),
                    NULL
                );
                if(protocol_version == mqtt_p_mqtt311) {
                    send__connack(gobj, 0, CONNACK_REFUSED_IDENTIFIER_REJECTED, NULL);
                } else {
                    send__connack(gobj, 0, MQTT_RC_UNSPECIFIED, NULL);
                }
                JSON_DECREF(connect_properties);
                return MQTT_ERR_CONN_REFUSED;    // refused by policy, not malformed
            } else {
                const char *auto_prefix = "auto-";
                snprintf(uuid, sizeof(uuid), "%s", auto_prefix);
                create_random_uuid(
                    uuid + strlen(auto_prefix),
                    (int)(sizeof(uuid) - strlen(auto_prefix))
                );
                client_id = uuid;
                if(!client_id) {
                    gobj_log_warning(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_MQTT,
                        "msg",          "%s", "Mqtt: client_id_gen() FAILED",
                        "peername",     "%s", peer_of(gobj),
                        NULL
                    );
                    JSON_DECREF(connect_properties);
                    return -1;
                }
                client_id_len = strlen(client_id);
                assigned_id = TRUE;
            }
        }
    }

    gobj_write_strn_attr(gobj, "client_id", client_id, client_id_len);
    gobj_write_bool_attr(gobj, "assigned_id", assigned_id);

    /*
     *  Validate client_id: length and characters.
     *  The client_id is used as a timeranger key (directory name) and as part of
     *  queue topic names (client_id + "-OUT"), so:
     *  - Max length: NAME_MAX - 4 (reserve for queue suffix "-OUT")
     *  - Must not contain '/' (directory separator, breaks filesystem paths)
     *  - Must not contain '`' (backtick is the path delimiter in kw_find_path/kw_get_dict_value)
     *  - Must not be "." or ".." (special directory names that break rmrdir)
     */
    if(client_id_len > NAME_MAX - 4) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt: client_id too long",
            "client_id_len", "%d", (int)client_id_len,
            "max_len",      "%d", (int)(NAME_MAX - 4),
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        if(protocol_version == mqtt_p_mqtt5) {
            send__connack(gobj, 0, MQTT_RC_CLIENTID_NOT_VALID, NULL);
        } else {
            send__connack(gobj, 0, CONNACK_REFUSED_IDENTIFIER_REJECTED, NULL);
        }
        JSON_DECREF(connect_properties);
        return MQTT_ERR_CONN_REFUSED;    // refused by policy, not malformed
    }

    if(memchr(client_id, '/', client_id_len)) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt: client_id contains invalid character '/'",
            "client_id",    "%s", priv->client_id,
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        if(protocol_version == mqtt_p_mqtt5) {
            send__connack(gobj, 0, MQTT_RC_CLIENTID_NOT_VALID, NULL);
        } else {
            send__connack(gobj, 0, CONNACK_REFUSED_IDENTIFIER_REJECTED, NULL);
        }
        JSON_DECREF(connect_properties);
        return MQTT_ERR_CONN_REFUSED;    // refused by policy, not malformed
    }

    if(memchr(client_id, '`', client_id_len)) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt: client_id contains invalid character '`'",
            "client_id",    "%s", priv->client_id,
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        if(protocol_version == mqtt_p_mqtt5) {
            send__connack(gobj, 0, MQTT_RC_CLIENTID_NOT_VALID, NULL);
        } else {
            send__connack(gobj, 0, CONNACK_REFUSED_IDENTIFIER_REJECTED, NULL);
        }
        JSON_DECREF(connect_properties);
        return MQTT_ERR_CONN_REFUSED;    // refused by policy, not malformed
    }

    if((client_id_len == 1 && client_id[0] == '.') ||
       (client_id_len == 2 && client_id[0] == '.' && client_id[1] == '.')) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt: client_id cannot be '.' or '..'",
            "client_id",    "%s", priv->client_id,
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        if(protocol_version == mqtt_p_mqtt5) {
            send__connack(gobj, 0, MQTT_RC_CLIENTID_NOT_VALID, NULL);
        } else {
            send__connack(gobj, 0, CONNACK_REFUSED_IDENTIFIER_REJECTED, NULL);
        }
        JSON_DECREF(connect_properties);
        return MQTT_ERR_CONN_REFUSED;    // refused by policy, not malformed
    }

    /*-------------------------------------------*
     *      Will
     *-------------------------------------------*/
    if(will) {
        if(will__read(gobj, gbuf)<0) { // Write in gbuf_will_payload the will payload
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "Mqtt: will__read FAILED()",
                "client_id",    "%s", priv->client_id,
                "peername",     "%s", peer_of(gobj),
                NULL
            );
            JSON_DECREF(connect_properties);
            return -1;
        }
    } else {
        if(protocol_version == mqtt_p_mqtt311 || protocol_version == mqtt_p_mqtt5) {
            if(will_qos != 0 || will_retain != 0) {
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_MQTT,
                    "msg",          "%s", "Mqtt: will_qos will_retain",
                    "client_id",    "%s", priv->client_id,
                    "peername",     "%s", peer_of(gobj),
                    NULL
                );
                JSON_DECREF(connect_properties);
                return -1;
            }
        }
    }

    /*-------------------------------------------*
     *      Username and password
     *-------------------------------------------*/
    char *username = NULL, *password = NULL;
    uint16_t username_len = 0;
    uint16_t password_len = 0;
    if(username_flag) {
        if(mqtt_read_string(gobj, gbuf, &username, &username_len)<0) {
            if(protocol_version == mqtt_p_mqtt31) {
                /* Username flag given, but no username. Ignore. */
                username_flag = 0;
            } else {
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_MQTT,
                    "msg",          "%s", "Mqtt: no username",
                    "client_id",    "%s", priv->client_id,
                    "peername",     "%s", peer_of(gobj),
                    NULL
                );
                JSON_DECREF(connect_properties);
                return -1;
            }
        }
    } else {
        if(protocol_version == mqtt_p_mqtt311 || protocol_version == mqtt_p_mqtt31) {
            if(password_flag) {
                /* username_flag == 0 && password_flag == 1 is forbidden */
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_MQTT,
                    "msg",          "%s", "Mqtt: password without username",
                    "client_id",    "%s", priv->client_id,
                    "peername",     "%s", peer_of(gobj),
                    NULL
                );
                JSON_DECREF(connect_properties);
                return -1;
            }
        }
    }
    if(password_flag) {
        if(mqtt_read_binary(gobj, gbuf, (uint8_t **)&password, &password_len)<0) {
            if(protocol_version == mqtt_p_mqtt31) {
                /* Password flag given, but no password. Ignore. */
            } else {
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_MQTT,
                    "msg",          "%s", "Mqtt: Password flag given, but no password",
                    "client_id",    "%s", priv->client_id,
                    "peername",     "%s", peer_of(gobj),
                    NULL
                );
                JSON_DECREF(connect_properties);
                return -1;
            }
        }
    }

    /*-------------------------------------------*
     *      All data readn, cannot be more
     *-------------------------------------------*/
    if(gbuffer_leftbytes(gbuf)>0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt: too much data",
            "client_id",    "%s", priv->client_id,
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        JSON_DECREF(connect_properties);
        return -1;
    }

    /*-------------------------------------------*
     *      Authenticate
     *-------------------------------------------*/
    if(!empty_string(priv->auth_method)) {
        // TODO Auth implement JWT method
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt: AUTHORIZATION METHOD not supported",
            "client_id",    "%s", priv->client_id,
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        send__connack(gobj, 0, MQTT_RC_BAD_AUTHENTICATION_METHOD, NULL); // por contestar algo
        JSON_DECREF(connect_properties);
        return MQTT_ERR_CONN_REFUSED;    // refused by policy, not malformed
    }

    /*---------------------------------------------*
     *      Check user/password
     *---------------------------------------------*/
    // TODO Auth join with auth_method
    const char *jwt = "";
    const char *peername = gobj_read_str_attr(src, "peername");
    const char *dst_service = gobj_read_str_attr(gobj, "treedb_name");
    int authorization = 0;
    json_t *auth;
    if(priv->allow_anonymous) {
        auth = json_pack("{s:i, s:s, s:{}}",
            "result", 0,
            "comment", "Anonymous MQTT client, not authenticated (allow_anonymous)",
            "services_roles"
        );
    } else {
        json_t *kw_auth = json_pack("{s:s, s:s, s:s, s:s}",
            "client_id", SAFE_PRINT(priv->client_id),
            "jwt", SAFE_PRINT(jwt),
            "peername", SAFE_PRINT(peername),
            "dst_service", SAFE_PRINT(dst_service)
        );
        if(username_flag) {
            json_object_set_new(kw_auth, "username", json_stringn(username, username_len));
        }
        if(password_flag) {
            json_object_set_new(kw_auth, "password", json_stringn(password, password_len));
        }
        auth = gobj_authenticate(gobj, kw_auth, gobj);
    }
    authorization = COMMAND_RESULT(gobj, auth);

    if(authorization < 0) {
        if(priv->protocol_version == mqtt_p_mqtt5) {
            send__connack(gobj, 0, MQTT_RC_NOT_AUTHORIZED, NULL);
        } else {
            send__connack(gobj, 0, CONNACK_REFUSED_NOT_AUTHORIZED, NULL);
        }
        JSON_DECREF(auth)
        JSON_DECREF(connect_properties);
        return MQTT_ERR_CONN_REFUSED;    // refused by policy, not malformed
    }

    /*--------------------------------------------------*
     *      Here is connect__on_authorised
     *  This must be done *after* any security checks
     *--------------------------------------------------*/
    json_t *services_roles = kw_get_dict(gobj, auth, "services_roles", NULL, KW_REQUIRED);

    /*---------------------------------------------*
     *      Print new client connected
     *---------------------------------------------*/
    if(gobj_trace_level(gobj) & SHOW_DECODE) {
        trace_msg0(
        "  👈 CONNECT\n"
        "   client '%s', assigned_id %d\n"
        "   username '%.*s', password_len %d\n"
        "   protocol_name '%s', protocol_version '%s', is_bridge %d\n"
        "   clean_start %d, session_expiry_interval %d\n"
        "   will %d, will_retain %d, will_qos %d\n"
        "   username_flag %d, password_flag %d, keepalive %d\n",
            priv->client_id,
            priv->assigned_id,
            (int)username_len, SAFE_PRINT(username),  // in the packet, not NUL-terminated
            (int)password_len,                        // never the password
            protocol_name,
            protocol_version_name(protocol_version),
            is_bridge,
            (int)clean_start,
            (int)priv->session_expiry_interval,
            (int)will,
            (int)will_retain,
            (int)will_qos,
            (int)username_flag,
            (int)password_flag,
            (int)keepalive
        );
        if(connect_properties) {
            json_t *shown = json_mask_secrets(connect_properties);
            if(json_object_get(shown, "authentication-data")) {
                json_t *hidden = json_copy(shown);
                json_object_set_new(hidden, "authentication-data", json_string("********"));
                JSON_DECREF(shown)
                shown = hidden;
            }
            print_json("CONNECT_PROPERTIES", shown);
            JSON_DECREF(shown)
        }

        if(priv->gbuf_will_payload) {
            gobj_trace_dump_gbuf(gobj, priv->gbuf_will_payload, "gbuf_will_payload");
        }
    }

    priv->timer_ping = 0;
    priv->timer_check_ping = 0;

    /*---------------------------------------------*
     *      Prepare the response
     *---------------------------------------------*/
    json_t *connack_props = json_object();

    if(priv->protocol_version == mqtt_p_mqtt5) {
        if(priv->max_topic_alias > 0) {
            if(mqtt_property_add_int16 (
                gobj, connack_props, MQTT_PROP_TOPIC_ALIAS_MAXIMUM, priv->max_topic_alias)<0)
            {
                // Error already logged
                JSON_DECREF(auth)
                JSON_DECREF(connect_properties);
                JSON_DECREF(connack_props);
                return -1;
            }
        }
        if(priv->max_keepalive > 0 &&
                (priv->keepalive > priv->max_keepalive || priv->keepalive == 0)) {
            priv->keepalive = priv->max_keepalive;
            gobj_write_integer_attr(gobj, "keepalive", priv->keepalive);
            mqtt_property_add_int16(
                gobj, connack_props, MQTT_PROP_SERVER_KEEP_ALIVE, priv->keepalive
            );
        }
        if(priv->assigned_id) {
            if(mqtt_property_add_string(
                gobj, connack_props, MQTT_PROP_ASSIGNED_CLIENT_IDENTIFIER, priv->client_id)<0)
            {
                // Error already logged
                JSON_DECREF(auth)
                JSON_DECREF(connect_properties);
                JSON_DECREF(connack_props);
                return -1;
            }
        }
        if(priv->auth_method) {
            // TODO Auth No tenemos auth method
            // if(mosquitto_property_add_string(&connack_props, MQTT_PROP_AUTHENTICATION_METHOD, context->auth_method)) {
            //     rc = MQTT_ERR_NOMEM;
            //     goto error;
            // }
            //
            // if(auth_data_out && auth_data_out_len > 0) {
            //     if(mosquitto_property_add_binary(&connack_props, MQTT_PROP_AUTHENTICATION_DATA, auth_data_out, auth_data_out_len)) {
            //         rc = MQTT_ERR_NOMEM;
            //         goto error;
            //     }
            // }
        }
    }
    // free(auth_data_out);
    // auth_data_out = NULL;

    //mosquitto__set_state(context, mosq_cs_active);

    /*--------------------------------------------------------------*
     *  Open/Create a client, done in upper level.
     *  This must be done *after* any security checks.
     *  With assigned_id == TRUE the id is random!, not a persistent id
     *  (HACK client_id is really a device_id)
     *--------------------------------------------------------------*/
    json_t *client = json_pack("{s:s, s:b, s:b, s:s, s:O, s:s, s:s, s:i, s:i, s:i, s:b}",
        "id",                       priv->client_id,
        "assigned_id",              priv->assigned_id,
        "clean_start",              priv->clean_start,
        "username",                 gobj_read_str_attr(gobj, "__username__"),
        "services_roles",           services_roles,
        "session_id",               gobj_read_str_attr(gobj, "__session_id__"),
        "peername",                 peername,
        "protocol_version",         (int)priv->protocol_version,
        "session_expiry_interval",  (int)priv->session_expiry_interval,
        "keep_alive",               (int)priv->keepalive,
        "will",                     priv->will
    );

    if(priv->will) {
        json_t *jn_will = json_pack("{s:b, s:i, s:s, s:i, s:i}",
            "will_retain",          priv->will_retain,
            "will_qos",             (int)priv->will_qos,
            "will_topic",           priv->will_topic,
            "will_delay_interval",  (int)priv->will_delay_interval,
            "will_expiry_interval", (int)priv->will_expiry_interval
        );
        if(priv->gbuf_will_payload) {
            json_object_set_new(
                jn_will,
                "gbuffer",
                json_integer((json_int_t)(uintptr_t)priv->gbuf_will_payload)
            );
            priv->gbuf_will_payload = NULL;
        }
        if(priv->jn_will_properties && json_object_size(priv->jn_will_properties) > 0) {
            json_object_set_new(
                jn_will,
                "will_properties",
                priv->jn_will_properties
            );
            priv->jn_will_properties = NULL;
        }
        json_object_update_new(client, jn_will);
    }
    JSON_DECREF(auth)

    if(connect_properties) {
        json_object_set_new(client, "connect_properties", connect_properties);
        connect_properties = NULL;
    }

    /*---------------------------*
     *      Open session
     *---------------------------*/
    priv->inform_on_close = TRUE;
    int ret = gobj_publish_event( // To broker
        gobj,
        EV_ON_OPEN,
        client  // owned
    );
    if(ret < 0) {
        if(ret == -2) {
            if(priv->protocol_version == mqtt_p_mqtt5) {
                send__connack(gobj, 0, MQTT_RC_NOT_AUTHORIZED, NULL);
            } else {
                send__connack(gobj, 0, CONNACK_REFUSED_NOT_AUTHORIZED, NULL);
            }
        }

        JSON_DECREF(connack_props);
        return MQTT_ERR_CONN_REFUSED;    // refused by policy, not malformed
    }

    uint8_t connect_ack = 0;
    if(ret == 1) {
        connect_ack |= 0x01; // ack=1 Resume existing session
    }
    send__connack(
        gobj,
        connect_ack,
        CONNACK_ACCEPTED,
        connack_props // owned
    );
    if(gobj_in_this_state(gobj, ST_DISCONNECTED)) {
        return 0;   // the send closed the connection: no queues nor timers for it
    }

    gobj_write_bool_attr(gobj, "in_session", TRUE);
    gobj_write_bool_attr(gobj, "send_disconnect", TRUE);

    /*----------------*
     *  Open queues
     *----------------*/
    priv->queues_deferred = FALSE;
    if(priv->tranger_queues) {
        if(priv->session_expiry_interval == 0 && !(connect_ack & 0x01)) {
            priv->queues_deferred = TRUE;   // see open_deferred_queues()
        } else {
            open_queues(gobj);
        }
    }

    /*
     *  mosquitto would call db__expire_all_messages(), db__message_write_queued_out()
     *  and db__message_write_inflight_out_all() here.
     *  In Yuneta these are replaced by message__release_to_inflight() below,
     *  which moves queued messages to inflight using the timeranger2 persistent queues.
     *  Message expiration (MQTT-3.3.2-18) is checked at dequeue time inside
     *  message__release_to_inflight(): expired messages are discarded there,
     *  and the remaining interval is adjusted before sending.
     */

    /*
     *  Send queued messages to the reconnecting client
     */
    if(priv->tranger_queues) {
        message__release_to_inflight(gobj, mqtt_md_out, TRUE);
        if(gobj_in_this_state(gobj, ST_DISCONNECTED)) {
            return 0;   // a send closed the connection: no timers for it
        }
    }

    set_timeout_periodic(priv->gobj_timer_periodic, priv->timeout_periodic);
    if(priv->tranger_queues) {
        if(priv->timeout_backup > 0) {
            priv->t_backup = start_sectimer(priv->timeout_backup);
        } else {
            priv->t_backup = 0;
        }
    }

    /*
     *  Start timer keepalive/ping
     */
    if(priv->keepalive > 0) {
        priv->timer_ping = start_sectimer((priv->keepalive*3)/2);
    }

    return 0;
}

/***************************************************************************
 *  Only for clients, not implemented for bridge
 ***************************************************************************/
PRIVATE int handle__connack(
    hgobj gobj,
    gbuffer_t *gbuf
) {
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    uint8_t connect_flags;
    uint8_t reason_code;
    int ret = 0;
    json_t *properties = NULL;

    if(priv->in_session) {
        /*
         *  A broker sends one CONNACK per connection: a second one is a
         *  protocol error. Up to 7.30.26 each opened the queues again (the
         *  handles of the first leaked) and told the user EV_ON_OPEN again
         */
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt: CONNACK with the session already open, disconnecting",
            "client_id",    "%s", SAFE_PRINT(priv->client_id),
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        return MQTT_ERR_PROTOCOL;
    }

    if(mqtt_read_byte(gobj, gbuf, &connect_flags)<0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt malformed packet, not enough data",
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        return MQTT_ERR_PROTOCOL;
    }
    if(mqtt_read_byte(gobj, gbuf, &reason_code)<0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt malformed packet, not enough data",
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        return MQTT_ERR_PROTOCOL;
    }

    json_t *jn_data = json_object();
    json_object_set_new(jn_data, "reason_code", json_integer(reason_code));
    json_object_set_new(jn_data, "connect_flags", json_integer(connect_flags));
    json_object_set_new(jn_data, "protocol_version", json_integer(priv->protocol_version));

    if(priv->protocol_version == mqtt_p_mqtt5 && gbuffer_leftbytes(gbuf) == 0 &&
            reason_code >= CONNACK_REFUSED_PROTOCOL_VERSION &&
            reason_code <= CONNACK_REFUSED_NOT_AUTHORIZED) {
        /*
         *  A CONNACK of MQTT 3.1.1 (no properties) that refuses: a broker
         *  of 3.1.1 that does not take MQTT 5 (code 1), or that refuses
         *  this client (2 to 5). Told as the MQTT 5 refusal of the same
         *  meaning, with no DISCONNECT. Up to 7.30.26 only the code 1 was
         *  told (as "Error in properties", with a DISCONNECT 0x82 to a
         *  broker that had refused and a dump), and 2 to 5 were a protocol
         *  error the user never heard of
         */
        static const uint8_t mqtt5_of_311[] = {
            0,
            MQTT_RC_UNSUPPORTED_PROTOCOL_VERSION,   // 1
            MQTT_RC_CLIENTID_NOT_VALID,             // 2
            MQTT_RC_SERVER_UNAVAILABLE,             // 3
            MQTT_RC_BAD_USERNAME_OR_PASSWORD,       // 4
            MQTT_RC_NOT_AUTHORIZED                  // 5
        };
        uint8_t mqtt5_code = mqtt5_of_311[reason_code];
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt connection refused",
            "reason",       "%s", mqtt_reason_string(mqtt5_code),
            "connack",      "%s", "MQTT 3.1.1",
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        json_object_set_new(jn_data, "reason_code", json_integer(mqtt5_code));
        gobj_publish_event( // To client user
            gobj,
            EV_ON_CLOSE,
            jn_data
        );
        return MQTT_ERR_CONN_REFUSED;
    }

    if(priv->protocol_version == mqtt_p_mqtt5 && gbuffer_leftbytes(gbuf) == 0) {
        /*
         *  A CONNACK of MQTT 3.1.1 (no properties) with a code that is not
         *  a refusal of 3.1.1 (0, or past 5): not a CONNACK of MQTT 5, and
         *  the broker does not speak it. The user is told, with 0x81 (the
         *  properties are missing), one WARNING, and nothing is sent: the
         *  broker reads 3.1.1. Up to 7.30.26 it was "Error in properties",
         *  a dump, a DISCONNECT 0x81, and the user heard nothing
         */
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt protocol error: CONNACK of MQTT 3.1.1 to an MQTT 5 client",
            "reason_code",  "%d", (int)reason_code,
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        json_object_set_new(jn_data, "reason_code", json_integer(MQTT_RC_MALFORMED_PACKET));
        gobj_publish_event( // To client user
            gobj,
            EV_ON_CLOSE,
            jn_data
        );
        return MQTT_ERR_CONN_REFUSED;
    }

    if(priv->protocol_version == mqtt_p_mqtt5) {
        properties = property_read_all(gobj, gbuf, CMD_CONNACK, &ret);
        if(ret<0) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "Error in properties",
                "command",      "%s", mqtt_command_string(CMD_CONNACK),
                "peername",     "%s", peer_of(gobj),
                NULL
            );
            JSON_DECREF(jn_data)
            return ret;
        }
    }

    if(properties) {
        const char *clientid = property_read_string(properties, MQTT_PROP_ASSIGNED_CLIENT_IDENTIFIER);
        if(!empty_string(clientid)) {
            if(!empty_string(gobj_read_str_attr(gobj, "mqtt_client_id"))) {
                /* We've been sent a client identifier but already have one. This
                 * shouldn't happen. */
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_MQTT,
                    "msg",          "%s", "assigned client identifier",
                    "command",      "%s", mqtt_command_string(CMD_CONNACK),
                    "peername",     "%s", peer_of(gobj),
                    NULL
                );

                JSON_DECREF(properties);
                JSON_DECREF(jn_data)
                return MQTT_ERR_PROTOCOL;
            } else {
                gobj_write_str_attr(gobj, "mqtt_client_id", clientid);
                clientid = NULL;
            }
        }

        json_object_set_new(jn_data, "properties", properties);

        /*
         *  Integrate server-sent CONNACK properties into the session.
         *  These override the client's local defaults / config values.
         */
        json_t *prop;
        prop = property_get_property(properties, MQTT_PROP_RETAIN_AVAILABLE);
        if(prop) {
            priv->retain_available = (BOOL)kw_get_int(gobj, prop, "value", 1, 0);
        }

        prop = property_get_property(properties, MQTT_PROP_MAXIMUM_QOS);
        if(prop) {
            priv->max_qos = (uint32_t)kw_get_int(gobj, prop, "value", 2, 0);
        }

        prop = property_get_property(properties, MQTT_PROP_RECEIVE_MAXIMUM);
        if(prop) {
            priv->msgs_out_inflight_maximum = (uint32_t)kw_get_int(gobj, prop, "value", 20, 0);
            priv->msgs_out_inflight_quota = priv->msgs_out_inflight_maximum;
        }

        prop = property_get_property(properties, MQTT_PROP_SERVER_KEEP_ALIVE);
        if(prop) {
            priv->keepalive = (uint32_t)kw_get_int(
                gobj, prop, "value", (json_int_t)priv->keepalive, 0
            );
        }

        prop = property_get_property(properties, MQTT_PROP_MAXIMUM_PACKET_SIZE);
        if(prop) priv->maximum_packet_size = (uint32_t)kw_get_int(gobj, prop, "value", 0, 0);

        prop = property_get_property(properties, MQTT_PROP_TOPIC_ALIAS_MAXIMUM);
        if(prop) {
            priv->server_topic_alias_max = (int)kw_get_int(gobj, prop, "value", 0, 0);
        }
    }

    /*
     *  In Yuneta, inflight quota is reset above from CONNACK RECEIVE_MAXIMUM property
     *  (or keeps its configured default). message__reconnect_reset() is not needed
     *  because queue state is managed by timeranger2 persistently across reconnects.
     */

    if(gobj_trace_level(gobj) & SHOW_DECODE) {
        trace_msg0("  👈 CONNACK, as %s, client %s, reason: %d '%s'",
            priv->iamServer? "server":"client",
            SAFE_PRINT(priv->client_id),
            reason_code,
            priv->protocol_version == mqtt_p_mqtt5?
                mqtt_reason_string(reason_code) :
                mqtt_connack_string(reason_code)
        );
        if(properties) {
            print_json("CONNACK properties", properties);
        }
    }

    switch(reason_code) {
        case 0:
            /*
             *  Set in session
             */
            gobj_write_bool_attr(gobj, "in_session", TRUE);
            gobj_write_bool_attr(gobj, "send_disconnect", TRUE); // Send DISCONNECT on close (MQTT v5)

            /*
             *  Start the periodic timer and begin ping timer
             */
            set_timeout_periodic(priv->gobj_timer_periodic, priv->timeout_periodic);
            if(priv->timeout_backup > 0) {
                priv->t_backup = start_sectimer(priv->timeout_backup);
            } else {
                priv->t_backup = 0;
            }
            if(priv->keepalive > 0) {
                priv->timer_ping = start_sectimer(priv->keepalive);
            }

            /*----------------*
             *  Open queues
             *----------------*/
            /*
             *  Before EV_ON_OPEN: its subscriber may publish at once. Up to
             *  7.30.26 the queues were opened (or, without them, max_qos
             *  went to 0) after it, and a QoS 1 or 2 publish there went to
             *  the NULL queue
             */
            if(priv->tranger_queues) {
                open_queues(gobj);
                message__release_to_inflight(gobj, mqtt_md_out, TRUE);
                if(gobj_in_this_state(gobj, ST_DISCONNECTED)) {
                    JSON_DECREF(jn_data)
                    return MQTT_ERR_SUCCESS;    // a send closed the connection: it never opened
                }
            } else {
                gobj_write_integer_attr(gobj, "max_qos", 0);
            }

            priv->inform_on_close = TRUE;
            gobj_publish_event( // To client user
                gobj,
                EV_ON_OPEN,
                jn_data
            );

            return MQTT_ERR_SUCCESS;

        case 1:
        case 2:
        case 3:
        case 4:
        case 5:
            if(priv->protocol_version == mqtt_p_mqtt5) {
                /*
                 *  Codes of MQTT 3.1.1 in a CONNACK of MQTT 5: not defined
                 *  there, as 0x06 to 0x7F. Up to 7.30.26 they were taken
                 *  for a refusal, with the text of the MQTT 5 code of the
                 *  same number ("Granted QoS 2") and no DISCONNECT
                 */
                goto not_defined;
            }
        refused:
            {
                /*
                 * Connection refused — return error
                 * and let the transport layer handle reconnect
                 */
                const char *reason = priv->protocol_version != mqtt_p_mqtt5?
                    mqtt_connack_string(reason_code):mqtt_reason_string(reason_code);
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_MQTT,
                    "msg",          "%s", "Mqtt connection refused",
                    "reason",       "%s", reason,
                    "peername",     "%s", peer_of(gobj),
                    NULL
                );
                gobj_publish_event( // To client user
                    gobj,
                    EV_ON_CLOSE,
                    jn_data
                );
            }
            return MQTT_ERR_CONN_REFUSED;

        default:
            if(priv->protocol_version != mqtt_p_mqtt5 || reason_code >= 0x80) {
                /*
                 *  The refusals of MQTT 5, and a code past 5 of MQTT 3.1.1
                 *  (reserved: it accepts nothing). Up to 7.30.26 they were
                 *  taken for a protocol error: the user never heard
                 *  EV_ON_CLOSE (and, in MQTT 5, a DISCONNECT 0x82 went to
                 *  a broker that had refused)
                 */
                goto refused;
            }
        not_defined:
            /*
             *  MQTT 5 defines no CONNACK code below 0x80 but Success: a
             *  protocol error, said once, with a DISCONNECT 0x82. The user
             *  is told as for a refusal, with the code: up to 7.30.26 it
             *  heard nothing. The packet is well formed: answered here, and
             *  not dumped as malformed by frame_completed(), as it was
             *  (with a WARNING "Mqtt connection refused" and a number for
             *  reason)
             */
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "Mqtt protocol error: CONNACK reason code not defined in MQTT 5",
                "reason",       "%s", "reason code below 0x80 not Success",
                "reason_code",  "%d", (int)reason_code,
                "peername",     "%s", peer_of(gobj),
                NULL
            );
            gobj_publish_event( // To client user
                gobj,
                EV_ON_CLOSE,
                jn_data
            );
            send__disconnect(gobj, MQTT_RC_PROTOCOL_ERROR, NULL);
            return MQTT_ERR_CONN_REFUSED;   // the DISCONNECT is sent: nothing more of frame_completed()
    }
}

/***************************************************************************
 *  Server: process disconnect from client
 ***************************************************************************/
PRIVATE int handle__disconnect_s(hgobj gobj, gbuffer_t *gbuf)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    json_t *properties = 0;
    uint8_t reason_code = 0;

    if(priv->protocol_version == mqtt_p_mqtt5 && gbuf && gbuffer_leftbytes(gbuf) > 0) {
        /* FIXME - must handle reason code */
        if(mqtt_read_byte(gobj, gbuf, &reason_code)<0) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "Mqtt malformed packet, not enough data",
                "peername",     "%s", peer_of(gobj),
                NULL
            );
            return MQTT_ERR_MALFORMED_PACKET;
        }

        if(gbuffer_leftbytes(gbuf) > 0) {
            int ret;
            properties = property_read_all(gobj, gbuf, CMD_DISCONNECT, &ret);
            if(!properties) {
                return ret;
            }
        }
    }
    if(properties) {
        json_t *property = property_get_property(properties, MQTT_PROP_SESSION_EXPIRY_INTERVAL);
        int session_expiry_interval = property? (int)kw_get_int(gobj, property, "value", -1, 0) : -1;
        if(session_expiry_interval != -1) {
            if(priv->session_expiry_interval == 0 && session_expiry_interval!= 0) {
                JSON_DECREF(properties)
                return MQTT_ERR_PROTOCOL;
            }
            priv->session_expiry_interval = session_expiry_interval;
            gobj_write_integer_attr(gobj, "session_expiry_interval", session_expiry_interval);
        }
        JSON_DECREF(properties)
    }

    if(gbuf && gbuffer_leftbytes(gbuf)>0) {
        return MQTT_ERR_PROTOCOL;
    }

    if(gobj_trace_level(gobj) & SHOW_DECODE) {
        trace_msg0("  👈 DISCONNECT, as %s, client '%s' (%d '%s')",
            priv->iamServer? "server":"client",
            SAFE_PRINT(priv->client_id),
            reason_code,
            mqtt_reason_string(reason_code)
        );
        if(properties) {
            gobj_trace_json(gobj, properties, "properties");
        }
    }

    if(priv->protocol_version == mqtt_p_mqtt311 || priv->protocol_version == mqtt_p_mqtt5) {
        if(priv->frame_head.flags != 0x00) {
            /*
             *  Closed by the caller (ws_close()), after the answers already
             *  sent are written. Up to 7.30.26 it was dropped here, at once,
             *  and the C_TCP discarded them
             */
            return MQTT_ERR_PROTOCOL;
        }
    }
    if(reason_code == MQTT_RC_DISCONNECT_WITH_WILL_MSG) {
        /*
         *  Client requested disconnect but wants the will message sent:
         *  the broker publishes it at the close (EV_ON_CLOSE)
         */
    } else {
        /*
         *  Normal disconnect: the broker reads `will` at the close and
         *  discards the will of the session [MQTT-3.1.2-10]
         */
        gobj_write_bool_attr(gobj, "will", FALSE);
    }

    /*
     *  A DISCONNECT is the last packet of the client (MQTT 5 3.14.4): nothing
     *  after it is read, and the client MUST close the connection
     *  [MQTT-3.14.4-1]. The server lets it close first: every TCP socket of
     *  Yuneta closes with SO_LINGER 0, a RST, and a client that half-closes
     *  after its DISCONNECT (HiveMQ's shutdownOutput()) gets ENOTCONN when the
     *  server closed before. One that has not closed after timeout_close is
     *  closed by the server, with no DISCONNECT of its own
     *  (ac_timeout_waiting_frame_header()); the broker applies the Session
     *  Expiry and the will of this DISCONNECT at that close. Up to 7.31.1 the
     *  server waited for ever: a DISCONNECT 0x04 with the socket still open
     *  never had its will published
     */
    priv->disconnect_received = TRUE;
    set_timeout(priv->gobj_timer, priv->timeout_close);
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int handle__disconnect_c(hgobj gobj, gbuffer_t *gbuf)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int ret = 0;

    if(priv->protocol_version != mqtt_p_mqtt5) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Receiving cmd_disconnect and not mqtt v5",
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        return MQTT_ERR_PROTOCOL;
    }

    uint8_t reason_code = 0;
    if(gbuf && gbuffer_leftbytes(gbuf) > 0) {
        mqtt_read_byte(gobj, gbuf, &reason_code);
    }

    json_t *properties = NULL;
    if(gbuf && gbuffer_leftbytes(gbuf) > 0) {
        properties = property_read_all(gobj, gbuf, CMD_DISCONNECT, &ret);
        if(!properties) {
            return ret; // Error already logged
        }
    }

    if(gobj_trace_level(gobj) & SHOW_DECODE) {
        trace_msg0("  👈 DISCONNECT, as %s, client '%s' (%d '%s')",
            priv->iamServer? "server":"client",
            SAFE_PRINT(priv->client_id),
            reason_code,
            mqtt_reason_string(reason_code)
        );
        if(properties) {
            gobj_trace_json(gobj, properties, "properties");
        }
    }
    JSON_DECREF(properties)     // up to 7.30.26 they leaked

    /*
     *  The DISCONNECT is the last packet of the broker: nothing after it
     *  is read, as the server does with the client's. Up to 7.30.26 a
     *  PUBLISH behind it, in the same read, was delivered
     */
    priv->disconnect_received = TRUE;
    send_drop(gobj, reason_code);
    return 0;
}

/***************************************************************************
 *  Server: the reason code that refuses a filter of a SUBSCRIBE, or -1
 *  when it goes to the upper level. `jn_new` holds the filters of this
 *  packet already let through that this connection does not hold yet:
 *  a filter held, or repeated, replaces and is not counted again.
 ***************************************************************************/
PRIVATE int subscription_refused(
    hgobj gobj,
    const char *sub,
    uint16_t slen,
    json_t *jn_new
) {
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    BOOL mqtt5 = (priv->protocol_version == mqtt_p_mqtt5);

    if(priv->max_topic_filter_length > 0 && slen > priv->max_topic_filter_length) {
        if(!priv->filters_capped) {
            priv->filters_capped = TRUE;
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "Mqtt: topic filter longer than max_topic_filter_length, refused",
                "max_topic_filter_length", "%d", priv->max_topic_filter_length,
                "length",       "%d", (int)slen,
                "client_id",    "%.64s", SAFE_PRINT(priv->client_id),
                "peername",     "%s", peer_of(gobj),
                "sub",          "%.*s", (int)MIN(slen, 64), sub,
                NULL
            );
        }
        return mqtt5? MQTT_RC_TOPIC_FILTER_INVALID : 0x80;
    }

    if(!priv->jn_subscriptions) {
        priv->jn_subscriptions = json_object();
    }
    if(json_object_getn(priv->jn_subscriptions, sub, slen) || json_object_getn(jn_new, sub, slen)) {
        return -1;
    }

    if(priv->max_subscriptions_per_client > 0 &&
            (int)(json_object_size(priv->jn_subscriptions) + json_object_size(jn_new))
                >= priv->max_subscriptions_per_client) {
        if(!priv->subscriptions_capped) {
            priv->subscriptions_capped = TRUE;
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "Mqtt: SUBSCRIBE past max_subscriptions_per_client, filters refused",
                "max_subscriptions_per_client", "%d", priv->max_subscriptions_per_client,
                "client_id",    "%.64s", SAFE_PRINT(priv->client_id),
                "peername",     "%s", peer_of(gobj),
                "sub",          "%.*s", (int)MIN(slen, 64), sub,
                NULL
            );
        }
        return mqtt5? MQTT_RC_QUOTA_EXCEEDED : 0x80;
    }

    json_object_setn_new(jn_new, sub, slen, json_true());
    return -1;
}

/***************************************************************************
 *  Server: the SUBACK payload, one reason code per filter in the order of
 *  the SUBSCRIBE: the protocol's refusal, or the code the upper level
 *  wrote in `gbuf_upper` for the filters it was given (a filter repeated
 *  in the packet was given once: its occurrences share that code). A
 *  filter granted is held by this connection.
 ***************************************************************************/
PRIVATE gbuffer_t *build_suback_payload(
    hgobj gobj,
    const int32_t *occurrences, // the index of its filter in `gbuf_upper`, or -<refusal code>
    size_t n_occurrences,
    json_t *jn_upper,       // not owned, {<filter gone up>: <index of its code>}
    gbuffer_t *gbuf_upper,  // not owned, can be NULL
    size_t n_upper
) {
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    size_t got = gbuf_upper? gbuffer_leftbytes(gbuf_upper) : 0;
    if(got != n_upper) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "The upper level did not answer one reason code per filter",
            "client_id",    "%s", SAFE_PRINT(priv->client_id),
            "filters",      "%d", (int)n_upper,
            "codes",        "%d", (int)got,
            NULL
        );
    }

    gbuffer_t *gbuf_payload = gbuffer_create(n_occurrences, n_occurrences);
    if(!gbuf_payload) {
        // Error already logged
        return NULL;
    }

    const uint8_t *upper_codes = got? (const uint8_t *)gbuffer_cur_rd_pointer(gbuf_upper) : NULL;
    for(size_t i=0; i<n_occurrences; i++) {
        int code;
        if(occurrences[i] < 0) {
            code = -occurrences[i];
        } else if((size_t)occurrences[i] < got) {
            code = upper_codes[occurrences[i]];
        } else {
            code = 0x80;
        }
        gbuffer_append_char(gbuf_payload, (uint8_t)code);
    }

    const char *sub; size_t sub_len; json_t *jn_idx;
    json_object_keylen_foreach(jn_upper, sub, sub_len, jn_idx) {
        size_t upper_idx = (size_t)json_integer_value(jn_idx);
        if(upper_idx < got && upper_codes[upper_idx] < 0x80) {
            json_object_setn_new(priv->jn_subscriptions, sub, sub_len, json_true());
        }
    }

    return gbuf_payload;
}

/***************************************************************************
 *  Server
 ***************************************************************************/
PRIVATE int handle__subscribe(hgobj gobj, gbuffer_t *gbuf)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    uint16_t mid;
    json_int_t subscription_identifier = 0;
    json_t *properties = NULL;

    if(priv->frame_head.flags != 2) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt subscribe: flags != 2",
            "client_id",    "%s", priv->client_id,
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        return MQTT_ERR_MALFORMED_PACKET;
    }

    if(mqtt_read_uint16(gobj, gbuf, &mid)) {
        // Error already logged
        return MQTT_ERR_MALFORMED_PACKET;
    }
    if(mid == 0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt subscribe: mid == 0",
            "client_id",    "%s", priv->client_id,
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        return MQTT_ERR_MALFORMED_PACKET;
    }

    if(priv->protocol_version == mqtt_p_mqtt5) {
        int rc;
        properties = property_read_all(gobj, gbuf, CMD_SUBSCRIBE, &rc);
        if(rc<0) {
            return MQTT_ERR_MALFORMED_PACKET;
        }

        subscription_identifier = property_read_varint(properties, MQTT_PROP_SUBSCRIPTION_IDENTIFIER);
        if(subscription_identifier != -1) {
            /* If the identifier exists and was force set to 0, this is an error */
            if(subscription_identifier == 0) {
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_MQTT,
                    "msg",          "%s", "Mqtt subscribe: subscription_identifier == 0",
                    "client_id",    "%s", priv->client_id,
                    "mid",          "%d", (int)mid,
                    "peername",     "%s", peer_of(gobj),
                    NULL
                );
                JSON_DECREF(properties)
                return MQTT_ERR_MALFORMED_PACKET;
            }
        } else {
            subscription_identifier = 0; // reset to 0 if not used
        }
    }

    /*
     *  Per occurrence of a filter, in a C array and not in json: a filter
     *  repeated or refused costs a lookup, not a pack. An occurrence takes
     *  at least 4 bytes of the packet (length, one byte, options).
     *      occurrences[i]: the index in jn_list of its filter, or -<refusal code>
     *      upper_options[k]: qos | options of the k-th filter of jn_list,
     *          as its last occurrence says; bit 7 (never set by a valid
     *          SUBSCRIBE) marks a filter repeated, its options rewritten once
     */
    size_t max_occurrences = gbuffer_leftbytes(gbuf)/4 + 1;
    int32_t *occurrences = gbmem_malloc(max_occurrences * sizeof(int32_t));
    uint8_t *upper_options = gbmem_malloc(max_occurrences);
    size_t n_occurrences = 0;
    if(!occurrences || !upper_options) {
        // Error already logged
        GBMEM_FREE(occurrences)
        GBMEM_FREE(upper_options)
        JSON_DECREF(properties)
        return -1;
    }

    json_t *jn_list = json_array();
    json_t *jn_new = json_object();
    json_t *jn_upper = json_object();   // filter of this packet gone up -> its index in jn_list

    while(gbuffer_leftbytes(gbuf)>0) {
        uint16_t slen;
        char *sub = NULL;
        uint8_t qos;
        uint8_t subscription_options;
        uint8_t retain_handling = 0;

        if(mqtt_read_string(gobj, gbuf, &sub, &slen)<0) {
            // Error already logged
            JSON_DECREF(jn_list)
            JSON_DECREF(jn_new)
            JSON_DECREF(jn_upper)
            GBMEM_FREE(occurrences)
            GBMEM_FREE(upper_options)
            JSON_DECREF(properties)
            return MQTT_ERR_MALFORMED_PACKET;
        }
        if(!slen) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "Mqtt subscribe: Empty subscription string",
                "client_id",    "%s", priv->client_id,
                "mid",          "%d", (int)mid,
                "peername",     "%s", peer_of(gobj),
                NULL
            );
            JSON_DECREF(jn_list)
            JSON_DECREF(jn_new)
            JSON_DECREF(jn_upper)
            GBMEM_FREE(occurrences)
            GBMEM_FREE(upper_options)
            JSON_DECREF(properties)
            return MQTT_ERR_MALFORMED_PACKET;
        }
        if(mqtt_sub_topic_check2(sub, slen)<0) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "Mqtt subscribe: Invalid subscription string",
                "client_id",    "%s", priv->client_id,
                "mid",          "%d", (int)mid,
                "peername",     "%s", peer_of(gobj),
                NULL
            );
            JSON_DECREF(jn_list)
            JSON_DECREF(jn_new)
            JSON_DECREF(jn_upper)
            GBMEM_FREE(occurrences)
            GBMEM_FREE(upper_options)
            JSON_DECREF(properties)
            return MQTT_ERR_MALFORMED_PACKET;
        }

        if(mqtt_read_byte(gobj, gbuf, &subscription_options)) {
            // Error already logged
            JSON_DECREF(jn_list)
            JSON_DECREF(jn_new)
            JSON_DECREF(jn_upper)
            GBMEM_FREE(occurrences)
            GBMEM_FREE(upper_options)
            JSON_DECREF(properties)
            return MQTT_ERR_MALFORMED_PACKET;
        }
        if(priv->protocol_version == mqtt_p_mqtt31 ||
            priv->protocol_version == mqtt_p_mqtt311
        ) {
            qos = subscription_options;
            subscription_options = 0;
            // if(priv->is_bridge) {
            //     subscription_options = MQTT_SUB_OPT_RETAIN_AS_PUBLISHED | MQTT_SUB_OPT_NO_LOCAL;
            // }
        } else {
            qos = subscription_options & 0x03;
            subscription_options &= 0xFC;

            if((subscription_options & MQTT_SUB_OPT_NO_LOCAL) && !strncmp(sub, "$share/", 7)) {
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_MQTT,
                    "msg",          "%s", "Mqtt subscribe: Invalid subscription options 1",
                    "client_id",    "%s", priv->client_id,
                    "mid",          "%d", (int)mid,
                    "peername",     "%s", peer_of(gobj),
                    NULL
                );
                JSON_DECREF(jn_list)
                JSON_DECREF(jn_new)
                JSON_DECREF(jn_upper)
                GBMEM_FREE(occurrences)
                GBMEM_FREE(upper_options)
                JSON_DECREF(properties)
                return MQTT_ERR_PROTOCOL;
            }

            retain_handling = (subscription_options & 0x30);
            if(retain_handling == 0x30 || (subscription_options & 0xC0) != 0) {
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_MQTT,
                    "msg",          "%s", "Mqtt subscribe: Invalid subscription options 2",
                    "client_id",    "%s", priv->client_id,
                    "mid",          "%d", (int)mid,
                    "peername",     "%s", peer_of(gobj),
                    NULL
                );
                JSON_DECREF(jn_list)
                JSON_DECREF(jn_new)
                JSON_DECREF(jn_upper)
                GBMEM_FREE(occurrences)
                GBMEM_FREE(upper_options)
                JSON_DECREF(properties)
                return MQTT_ERR_MALFORMED_PACKET;
            }
        }
        if(qos > 2) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "Mqtt subscribe: Invalid QoS in subscription command",
                "client_id",    "%s", priv->client_id,
                "mid",          "%d", (int)mid,
                "peername",     "%s", peer_of(gobj),
                NULL
            );
            JSON_DECREF(jn_list)
            JSON_DECREF(jn_new)
            JSON_DECREF(jn_upper)
            GBMEM_FREE(occurrences)
            GBMEM_FREE(upper_options)
            JSON_DECREF(properties)
            return MQTT_ERR_MALFORMED_PACKET;
        }
        if(qos > priv->max_qos) {
            qos = priv->max_qos;
        }
        if(priv->iamServer && !priv->tranger_queues) {
            qos = 0;    // granted: what the server sends, and without queues it sends QoS 0
        }

        /*
         *  A filter repeated in this packet goes up once: the repetition
         *  replaces the options of the first one and takes its reason code.
         *  Up to 7.30.26 each one went up (~4 us each): a peer sending
         *  SUBSCRIBEs of repeated filters held the gate at 100 % CPU
         */
        json_t *jn_first = json_object_getn(jn_upper, sub, slen);
        if(jn_first) {
            json_int_t upper_idx = json_integer_value(jn_first);
            upper_options[upper_idx] = (uint8_t)(qos | subscription_options | 0x80);
            occurrences[n_occurrences++] = (int32_t)upper_idx;
        } else {
            int refused = subscription_refused(gobj, sub, slen, jn_new);
            if(refused < 0) {
                size_t upper_idx = json_array_size(jn_list);
                json_t *jn_sub = json_pack("{s:s#, s:i, s:i, s:i, s:i}",
                    "sub", sub, (int)slen,
                    "subscription_identifier", (int)subscription_identifier,
                    "qos", (int)qos,
                    "subscription_options", (int)subscription_options,
                    "retain_handling", retain_handling
                );
                json_array_append_new(jn_list, jn_sub);
                json_object_setn_new(jn_upper, sub, slen, json_integer((json_int_t)upper_idx));
                upper_options[upper_idx] = (uint8_t)(qos | subscription_options);
                occurrences[n_occurrences++] = (int32_t)upper_idx;
            } else {
                occurrences[n_occurrences++] = -refused;
            }
        }

        if(gobj_trace_level(gobj) & SHOW_DECODE) {
            trace_msg0("    👈 SUBSCRIBE subs, as %s, client '%s', topic '%.*s' (QoS %d, mid %d)",
                priv->iamServer? "server":"client",
                SAFE_PRINT(priv->client_id),
                (int)slen, sub,
                (int)qos,
                (int)mid
            );
        }
    }

    JSON_DECREF(jn_new)

    /*
     *  A repeated filter takes the options of its last occurrence
     */
    int k; json_t *jn_sub;
    json_array_foreach(jn_list, k, jn_sub) {
        if(upper_options[k] & 0x80) {
            uint8_t options = upper_options[k] & 0x7F;
            json_object_set_new(jn_sub, "qos", json_integer(options & 0x03));
            json_object_set_new(jn_sub, "subscription_options", json_integer(options & 0xFC));
            json_object_set_new(jn_sub, "retain_handling", json_integer(options & 0x30));
        }
    }
    GBMEM_FREE(upper_options)

    if(priv->protocol_version != mqtt_p_mqtt31) {
        if(n_occurrences == 0) {
            /* No subscriptions specified, protocol error. */
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "Mqtt subscribe: No subscriptions specified",
                "client_id",    "%s", priv->client_id,
                "mid",          "%d", (int)mid,
                "peername",     "%s", peer_of(gobj),
                NULL
            );
            JSON_DECREF(jn_list)
            JSON_DECREF(jn_upper)
            GBMEM_FREE(occurrences)
            JSON_DECREF(properties)
            return MQTT_ERR_MALFORMED_PACKET;
        }
    }

    if(gobj_trace_level(gobj) & SHOW_DECODE) {
        trace_msg0("  👈 SUBSCRIBE, as %s, client '%s'(mid %d)",
            priv->iamServer? "server":"client",
            SAFE_PRINT(priv->client_id),
            (int)mid
        );
    }

    JSON_DECREF(properties); // Free subscribe command properties

    /*
     *  The filters the protocol did not refuse go to the upper level (the
     *  broker), which writes one reason code for each in gbuf_upper: sized
     *  for them, as many as the packet carries (up to 7.30.26 it held 12 KB)
     */
    size_t n_upper = json_array_size(jn_list);
    gbuffer_t *gbuf_upper = NULL;
    if(n_upper > 0) {
        gbuf_upper = gbuffer_create(n_upper, n_upper);
        gbuffer_incref(gbuf_upper); // Avoid be destroyed, get it the response

        json_t *kw_subscribe = json_pack("{s:s, s:i, s:o, s:I, s:i, s:i}",
            "client_id", priv->client_id,
            "protocol_version", (int)priv->protocol_version,
            "subs", jn_list, // owned
            "gbuffer", (json_int_t)(uintptr_t)gbuf_upper,
            "mid", (int)mid,
            "max_subscriptions_per_client", priv->max_subscriptions_per_client  // a broker applies it to the session
        );

        json_t *kw_iev = iev_create(
            gobj,
            EV_MQTT_SUBSCRIBE,
            kw_subscribe // owned
        );

        int rc = gobj_publish_event( // To broker
            gobj,
            EV_ON_IEV_MESSAGE,
            kw_iev // owned but gbuf_upper survives
        );
        if(rc < 0) {
            gbuffer_decref(gbuf_upper);
            JSON_DECREF(jn_upper)
            GBMEM_FREE(occurrences)
            return -1;
        }
    } else {
        JSON_DECREF(jn_list)
    }

    gbuffer_t *gbuf_payload = build_suback_payload(
        gobj, occurrences, n_occurrences, jn_upper, gbuf_upper, n_upper
    );
    GBUFFER_DECREF(gbuf_upper)
    JSON_DECREF(jn_upper)
    GBMEM_FREE(occurrences)
    if(!gbuf_payload) {
        // Error already logged
        return -1;
    }

    send__suback(
        gobj,
        mid,
        gbuf_payload, // owned
        NULL // owned (properties suback not used)
    );

    /*
     *  After SUBSCRIBE, mosquitto would flush queued/inflight messages here.
     *  In the Yuneta implementation, queued messages are released via
     *  message__release_to_inflight() during CONNECT (connect_on_authorized),
     *  so there is nothing extra to do here.
     */

    return MQTT_ERR_SUCCESS;
}

/***************************************************************************
 *  Server: Send subscribe ack to client
 ***************************************************************************/
PRIVATE int send__suback(
    hgobj gobj,
    uint16_t mid,
    gbuffer_t *gbuf_payload,
    json_t *properties
) {
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    uint32_t payloadlen = gbuf_payload?gbuffer_leftbytes(gbuf_payload):0;
    uint32_t remaining_length = 2 + payloadlen;

    if(priv->protocol_version == mqtt_p_mqtt5) {
        /* We don't use Reason String or User Property yet. */
        remaining_length += property__get_remaining_length(properties);
    }

    if(gobj_trace_level(gobj) & SHOW_DECODE) {
        trace_msg0("👉👉 Sending SUBACK as %s to '%s' %s (mid %d)",
            priv->iamServer?"broker":"client",
            priv->client_id,
            gobj_short_name(gobj_bottom_gobj(gobj)),
            (int)mid
        );
        if(payloadlen > 0) {
            gobj_trace_dump_gbuf(gobj, gbuf_payload, "SUBACK payload");
        }
        if(properties) {
            gobj_trace_json(gobj, properties, "SUBACK properties");
        }
    }

    gbuffer_t *gbuf = build_mqtt_packet(gobj, CMD_SUBACK, remaining_length);
    mqtt_write_uint16(gbuf, mid);

    if(priv->protocol_version == mqtt_p_mqtt5) {
        property__write_all(gobj, gbuf, properties, TRUE);
    }

    if(payloadlen) {
        mqtt_write_bytes(
            gbuf,
            gbuffer_cur_rd_pointer(gbuf_payload),
            payloadlen
        );
    }

    GBUFFER_DECREF(gbuf_payload)
    JSON_DECREF(properties)

    return send_packet(gobj, gbuf);
}

/***************************************************************************
 *  Server
 ***************************************************************************/
PRIVATE int handle__unsubscribe(hgobj gobj, gbuffer_t *gbuf)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    uint16_t mid;
    json_t *properties = NULL;

    if(priv->frame_head.flags != 2) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt unsubscribe: flags != 2",
            "client_id",    "%s", priv->client_id,
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        return MQTT_ERR_MALFORMED_PACKET;
    }

    if(mqtt_read_uint16(gobj, gbuf, &mid)) {
        // Error already logged
        return MQTT_ERR_MALFORMED_PACKET;
    }
    if(mid == 0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt unsubscribe: mid == 0",
            "client_id",    "%s", priv->client_id,
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        return MQTT_ERR_MALFORMED_PACKET;
    }

    if(priv->protocol_version == mqtt_p_mqtt5) {
        int rc;
        properties = property_read_all(gobj, gbuf, CMD_UNSUBSCRIBE, &rc);
        if(rc<0) {
            // Error already logged
            return rc;
        }
    }

    if(priv->protocol_version == mqtt_p_mqtt311 || priv->protocol_version == mqtt_p_mqtt5) {
        if(gbuffer_leftbytes(gbuf)==0) {
            /* No topic specified, protocol error. */
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "Mqtt unsubscribe: no topic specified",
                "client_id",    "%s", priv->client_id,
                "mid",          "%d", (int)mid,
                "peername",     "%s", peer_of(gobj),
                NULL
            );
            JSON_DECREF(properties)
            return MQTT_ERR_MALFORMED_PACKET;
        }
    }

    /*
     *  Per filter of the packet, the index of its code in a C array, not
     *  in json (as in a SUBSCRIBE). An occurrence takes at least 3 bytes
     *  of the packet (length, one byte).
     */
    size_t max_occurrences = gbuffer_leftbytes(gbuf)/3 + 1;
    int32_t *occurrences = gbmem_malloc(max_occurrences * sizeof(int32_t));
    size_t n_occurrences = 0;
    if(!occurrences) {
        // Error already logged
        JSON_DECREF(properties)
        return -1;
    }

    json_t *jn_list = json_array();
    json_t *jn_upper = json_object();       // filter of this packet gone up -> its index in jn_list

    while(gbuffer_leftbytes(gbuf)>0) {
        uint16_t slen;
        char *sub = NULL;
        if(mqtt_read_string(gobj, gbuf, &sub, &slen)<0) {
            // Error already logged
            JSON_DECREF(jn_list)
            JSON_DECREF(jn_upper)
            GBMEM_FREE(occurrences)
            JSON_DECREF(properties)
            return MQTT_ERR_MALFORMED_PACKET;
        }

        if(!slen) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "Empty unsubscription string",
                "client_id",    "%s", priv->client_id,
                "mid",          "%d", (int)mid,
                "peername",     "%s", peer_of(gobj),
                NULL
            );
            JSON_DECREF(jn_list)
            JSON_DECREF(jn_upper)
            GBMEM_FREE(occurrences)
            JSON_DECREF(properties)
            return MQTT_ERR_MALFORMED_PACKET;
        }
        if(mqtt_sub_topic_check2(sub, slen)<0) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "Invalid unsubscription string",
                "client_id",    "%s", priv->client_id,
                "mid",          "%d", (int)mid,
                "peername",     "%s", peer_of(gobj),
                NULL
            );
            JSON_DECREF(jn_list)
            JSON_DECREF(jn_upper)
            GBMEM_FREE(occurrences)
            JSON_DECREF(properties)
            return MQTT_ERR_MALFORMED_PACKET;
        }

        if(gobj_trace_level(gobj) & SHOW_DECODE) {
            trace_msg0("    👈 UNSUBSCRIBE subs, as %s, client '%s', topic '%.*s' (mid %d)",
                priv->iamServer? "server":"client",
                SAFE_PRINT(priv->client_id),
                (int)slen, sub,
                (int)mid
            );
        }

        if(priv->jn_subscriptions) {
            json_object_deln(priv->jn_subscriptions, sub, slen);
        }

        /*
         *  A filter repeated in this packet goes up once, and its
         *  occurrences take its reason code (as in a SUBSCRIBE)
         */
        json_t *jn_first = json_object_getn(jn_upper, sub, slen);
        if(jn_first) {
            occurrences[n_occurrences++] = (int32_t)json_integer_value(jn_first);
        } else {
            size_t upper_idx = json_array_size(jn_list);
            json_object_setn_new(jn_upper, sub, slen, json_integer((json_int_t)upper_idx));
            occurrences[n_occurrences++] = (int32_t)upper_idx;
            json_t *jn_sub = json_pack("{s:s#}",
                "sub", sub, (int)slen
            );
            json_array_append_new(jn_list, jn_sub);
        }
    }
    JSON_DECREF(jn_upper)

    if(gobj_trace_level(gobj) & SHOW_DECODE) {
        trace_msg0("  👈 UNSUBSCRIBE, as %s, client '%s', (mid %d)",
            priv->iamServer? "server":"client",
            SAFE_PRINT(priv->client_id),
            (int)mid
        );
    }

    JSON_DECREF(properties); // Free unsubscribe command properties

    /*
     *  One reason code per filter, written by the upper level: sized for
     *  them, as many as the packet carries (up to 7.30.26 it held 12 KB)
     */
    size_t n_upper = json_array_size(jn_list);
    gbuffer_t *gbuf_upper = gbuffer_create(n_upper, n_upper);
    gbuffer_incref(gbuf_upper); // Avoid be destroyed, get it the response

    json_t *kw_unsubscribe = json_pack("{s:s, s:i, s:o, s:I, s:i}",
        "client_id", priv->client_id,
        "protocol_version", (int)priv->protocol_version,
        "subs", jn_list, // owned
        "gbuffer", (json_int_t)(uintptr_t)gbuf_upper,
        "mid", (int)mid
    );

    json_t *kw_iev = iev_create(
        gobj,
        EV_MQTT_UNSUBSCRIBE,
        kw_unsubscribe // owned
    );

    int rc = gobj_publish_event( // To broker
        gobj,
        EV_ON_IEV_MESSAGE,
        kw_iev // owned but gbuf_payload survives
    );
    if(rc < 0) {
        gbuffer_decref(gbuf_upper);
        GBMEM_FREE(occurrences)
        return -1;
    }

    size_t got = gbuffer_leftbytes(gbuf_upper);
    if(got != n_upper) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "The upper level did not answer one reason code per filter",
            "client_id",    "%s", SAFE_PRINT(priv->client_id),
            "filters",      "%d", (int)n_upper,
            "codes",        "%d", (int)got,
            NULL
        );
    }

    gbuffer_t *gbuf_payload = gbuffer_create(n_occurrences, n_occurrences);
    if(!gbuf_payload) {
        // Error already logged
        GBUFFER_DECREF(gbuf_upper)
        GBMEM_FREE(occurrences)
        return -1;
    }
    const uint8_t *upper_codes = (const uint8_t *)gbuffer_cur_rd_pointer(gbuf_upper);
    for(size_t i=0; i<n_occurrences; i++) {
        size_t upper_idx = (size_t)occurrences[i];
        gbuffer_append_char(gbuf_payload, upper_idx < got? upper_codes[upper_idx] : MQTT_RC_UNSPECIFIED);
    }
    GBUFFER_DECREF(gbuf_upper)
    GBMEM_FREE(occurrences)

    return send__unsuback(
        gobj,
        mid,
        gbuf_payload, // owned
        NULL // owned (properties unsuback not used)
    );
}

/***************************************************************************
 *  Server: Send unsubscribe ack to client
 ***************************************************************************/
PRIVATE int send__unsuback(
    hgobj gobj,
    uint16_t mid,
    gbuffer_t *gbuf_payload,  // owned
    json_t *properties  //  owned
) {
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(gobj_trace_level(gobj) & SHOW_DECODE) {
        trace_msg0("👉👉 Sending UNSUBACK as %s to '%s' %s",
            priv->iamServer?"broker":"client",
            priv->client_id,
            gobj_short_name(gobj_bottom_gobj(gobj))
        );
    }

    uint32_t remaining_length = 2;
    uint32_t reason_code_count = gbuffer_leftbytes(gbuf_payload);

    if(priv->protocol_version == mqtt_p_mqtt5) {
        remaining_length += property__get_remaining_length(properties);
        remaining_length += (uint32_t)reason_code_count;
    }

    gbuffer_t *gbuf = build_mqtt_packet(gobj, CMD_UNSUBACK, remaining_length);
    mqtt_write_uint16(gbuf, mid);

    if(priv->protocol_version == mqtt_p_mqtt5) {
        property__write_all(gobj, gbuf, properties, TRUE);
        mqtt_write_bytes(
            gbuf,
            gbuffer_cur_rd_pointer(gbuf_payload),
            (uint32_t)reason_code_count
        );
    }

    GBUFFER_DECREF(gbuf_payload)
    JSON_DECREF(properties)

    return send_packet(gobj, gbuf);
}

/***************************************************************************
 *  Only clients, bridge not implemented
 ***************************************************************************/
PRIVATE int handle__suback(hgobj gobj, gbuffer_t *gbuf)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    uint16_t mid = 0;
    int rc;
    json_t *properties = NULL;

    rc = mqtt_read_uint16(gobj, gbuf, &mid);
    if(rc<0) {
        // Error already logged
        return rc;
    }
    if(mid == 0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Suback with mid == 0",
            "client_id",    "%s", priv->client_id,
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        return MQTT_ERR_PROTOCOL;
    }

    if(priv->protocol_version == mqtt_p_mqtt5) {
        properties = property_read_all(gobj, gbuf, CMD_SUBACK, &rc);
        if(rc<0) {
            // Error already logged
            return rc;
        }
    }

    json_t *granted_qos = json_array();

    while(gbuffer_leftbytes(gbuf)>0) {
        uint8_t qos;
        rc = mqtt_read_byte(gobj, gbuf, &qos);
        if(rc<0) {
            // Error already logged
            JSON_DECREF(granted_qos)
            JSON_DECREF(properties)
            return rc;
        }
        json_array_append_new(granted_qos, json_integer(qos));
    }

    if(gobj_trace_level(gobj) & SHOW_DECODE) {
        trace_msg0("  👈 SUBACK, as %s, client '%s' (mid: %d)",
            priv->iamServer? "server":"client",
            SAFE_PRINT(priv->client_id),
            mid
        );
        gobj_trace_json(gobj, granted_qos, "granted qos");
    }

    json_t *kw_suback = json_pack("{s:i, s:o, s:o}",
        "mid", (int)mid,
        "granted_qos", granted_qos,
        "properties", properties?properties:json_object()
    );

    json_t *kw_iev = iev_create(
        gobj,
        EV_MQTT_SUBSCRIBE,
        kw_suback // owned
    );

    gobj_publish_event( // To client user
        gobj,
        EV_ON_IEV_MESSAGE,
        kw_iev
    );

    return 0;
}

/***************************************************************************
 *  Only clients, bridge not implemented
 ***************************************************************************/
PRIVATE int handle__unsuback(hgobj gobj, gbuffer_t *gbuf)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    uint16_t mid = 0;
    int rc;
    json_t *properties = NULL;

    rc = mqtt_read_uint16(gobj, gbuf, &mid);
    if(rc<0) {
        // Error already logged
        return rc;
    }
    if(mid == 0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Unsuback with mid == 0",
            "client_id",    "%s", priv->client_id,
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        return MQTT_ERR_PROTOCOL;
    }

    if(priv->protocol_version == mqtt_p_mqtt5) {
        properties = property_read_all(gobj, gbuf, CMD_UNSUBACK, &rc);
        if(rc<0) {
            // Error already logged
            return rc;
        }
    }

    json_t *reason_codes = json_array();

    while(gbuffer_leftbytes(gbuf)>0) {
        uint8_t reason_code;
        rc = mqtt_read_byte(gobj, gbuf, &reason_code);
        if(rc<0) {
            // Error already logged
            JSON_DECREF(reason_codes)
            JSON_DECREF(properties)
            return rc;
        }
        json_array_append_new(reason_codes, json_integer(reason_code));
    }

    if(gobj_trace_level(gobj) & SHOW_DECODE) {
        trace_msg0("  👈 UNSUBACK as %s, client '%s' (mid: %d)",
            priv->iamServer? "server":"client",
            SAFE_PRINT(priv->client_id),
            mid
        );
    }

    json_t *kw_suback = json_pack("{s:i, s:o, s:o}",
        "mid", (int)mid,
        "reason_codes", reason_codes,
        "properties", properties?properties:json_object()
    );

    json_t *kw_iev = iev_create(
        gobj,
        EV_MQTT_UNSUBSCRIBE,
        kw_suback // owned
    );

    gobj_publish_event( // To client user
        gobj,
        EV_ON_IEV_MESSAGE,
        kw_iev
    );

    return 0;
}

/***************************************************************************
 *  A PUBLISH of QoS 1 or 2 that was not taken: the upper level answered a
 *  negative (a gate whose queue refused it: the disk full), or, QoS 2, the
 *  input queue of the client did not save it (`msg` says which one). It is
 *  not acknowledged, so the peer keeps it and sends it
 *  again, and the connection ends [MQTT-3.3.5-2]: MQTT 3.1.1 has no other
 *  way to say it. Up to 7.34.57 it was acknowledged (QoS 1 of MQTT 3.1.1,
 *  QoS 2 with no queues) and lost; up to 7.44.5, the one that the queue did
 *  not save too.
 ***************************************************************************/
PRIVATE void refuse_message_not_taken(hgobj gobj, const char *msg, uint8_t qos, uint16_t mid)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(gobj_in_this_state(gobj, ST_DISCONNECTED)) {
        return; // the upper level closed it already
    }
    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_MQTT,
        "msg",          "%s", msg,
        "client_id",    "%s", SAFE_PRINT(priv->client_id),
        "qos",          "%d", (int)qos,
        "mid",          "%d", (int)mid,
        "peername",     "%s", peer_of(gobj),
        NULL
    );
    ws_close(gobj, MQTT_RC_IMPLEMENTATION_SPECIFIC);
}

/***************************************************************************
 *  Server without queues, ack_by_upper_level: a message that is going to
 *  the upper level, which acknowledges it later by the `ack_id` that its kw
 *  carries. What a client has waiting here, the upper level has taken: its
 *  queue is the one that says when it is too much (it refuses them).
 *
 *  Return the ack_id
 ***************************************************************************/
PRIVATE json_int_t add_waiting_ack(hgobj gobj, uint8_t qos, uint16_t mid, json_t *kw_mqtt_msg)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    waiting_ack_t *waiting = gbmem_calloc(1, sizeof(waiting_ack_t));
    if(!waiting) {
        // Error already logged: with no ack_id the message is refused, below
        return 0;
    }
    waiting->ack_id = ++last_ack_id;
    waiting->qos = qos;
    waiting->mid = mid;
    dl_add(&priv->dl_waiting_acks, waiting);

    json_object_set_new(kw_mqtt_msg, "ack_id", json_integer(waiting->ack_id));
    return waiting->ack_id;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE waiting_ack_t *find_waiting_ack(hgobj gobj, json_int_t ack_id)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    waiting_ack_t *waiting = dl_first(&priv->dl_waiting_acks);
    while(waiting) {
        if(waiting->ack_id == ack_id) {
            return waiting;
        }
        waiting = dl_next(waiting);
    }
    return NULL;
}

/***************************************************************************
 *  A message with this packet id has not been acknowledged yet
 ***************************************************************************/
PRIVATE BOOL mid_waits_its_ack(hgobj gobj, uint8_t qos, uint16_t mid)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    waiting_ack_t *waiting = dl_first(&priv->dl_waiting_acks);
    while(waiting) {
        if(waiting->qos == qos && waiting->mid == mid) {
            return TRUE;
        }
        waiting = dl_next(waiting);
    }
    return FALSE;
}

/***************************************************************************
 *  The PUBACK / PUBREC of the messages that the upper level has
 *  acknowledged. They go in the order of their PUBLISH [MQTT-4.6.0-2]
 *  [MQTT-4.6.0-3]: one that waits holds the ones after it.
 ***************************************************************************/
PRIVATE void send_waiting_acks(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    waiting_ack_t *waiting;
    while((waiting = dl_first(&priv->dl_waiting_acks)) && waiting->taken && waiting->acked) {
        waiting_ack_t ack = *waiting;
        dl_delete(&priv->dl_waiting_acks, waiting, gbmem_free);
        if(ack.qos == 2) {
            send__pubrec(gobj, ack.mid, ack.reason_code, NULL);
        } else {
            send__puback(gobj, ack.mid, ack.reason_code, NULL);
        }
    }
}

/***************************************************************************
 *  The upper level has returned from a message without refusing it. It can
 *  have acknowledged it already, or closed the connection.
 ***************************************************************************/
PRIVATE void message_taken(hgobj gobj, json_int_t ack_id, uint8_t reason_code)
{
    waiting_ack_t *waiting = find_waiting_ack(gobj, ack_id);
    if(waiting) {
        waiting->taken = TRUE;
        waiting->reason_code = reason_code;
        send_waiting_acks(gobj);
    }
}

/***************************************************************************
 *  Server without queues (a gate): a QoS 2 message is delivered at its
 *  PUBLISH, and only its packet id waits for the PUBREL (MQTT 3.1.1
 *  4.3.3, the second method). A PUBLISH with that id before the PUBREL is
 *  answered PUBREC again and not delivered again. The ids waiting are
 *  bounded by max_inflight_messages, the Receive Maximum announced: one
 *  more is a protocol error of the peer, which is disconnected. Up to
 *  7.30.25 a protocol without queues took no QoS 1 or 2 PUBLISH at all.
 ***************************************************************************/
PRIVATE int deliver_qos2_without_queue(
    hgobj gobj,
    json_t *kw_mqtt_msg, // owned
    uint16_t mid
) {
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->jn_qos2_in_mids) {
        priv->jn_qos2_in_mids = json_object();
    }
    char key[8];
    snprintf(key, sizeof(key), "%u", (unsigned)mid);

    if(json_object_get(priv->jn_qos2_in_mids, key)) {
        KW_DECREF(kw_mqtt_msg)
        if(mid_waits_its_ack(gobj, 2, mid)) {
            return 0;   // its PUBREC goes when the upper level acknowledges it
        }
        return send__pubrec(gobj, mid, 0, NULL);
    }

    if(priv->max_inflight_messages > 0 &&
            (int)json_object_size(priv->jn_qos2_in_mids) >= priv->max_inflight_messages) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt: QoS 2 PUBLISH past max_inflight_messages (Receive Maximum), disconnecting",
            "client_id",    "%s", SAFE_PRINT(priv->client_id),
            "max_inflight_messages", "%d", priv->max_inflight_messages,
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        KW_DECREF(kw_mqtt_msg)
        ws_close(gobj, MQTT_RC_RECEIVE_MAXIMUM_EXCEEDED);
        return 0; // ws_close already sent DISCONNECT, don't trigger another
    }

    json_object_set_new(priv->jn_qos2_in_mids, key, json_true());

    json_int_t ack_id = 0;
    if(priv->ack_by_upper_level && !priv->tranger_queues) {
        ack_id = add_waiting_ack(gobj, 2, mid, kw_mqtt_msg);
        if(!ack_id) {
            // Error already logged
            KW_DECREF(kw_mqtt_msg)
            refuse_message_not_taken(gobj, MSG_NOT_TAKEN, 2, mid);
            return 0; // ws_close already sent DISCONNECT, don't trigger another
        }
    }

    json_t *kw_iev = iev_create(
        gobj,
        EV_MQTT_MESSAGE,
        kw_mqtt_msg // owned
    );
    int rc = gobj_publish_event( // To the upper level
        gobj,
        EV_ON_IEV_MESSAGE,
        kw_iev
    );
    if(rc < 0) {
        refuse_message_not_taken(gobj, MSG_NOT_TAKEN, 2, mid);
        return 0; // ws_close already sent DISCONNECT, don't trigger another
    }

    if(ack_id) {
        message_taken(gobj, ack_id, 0);
    } else {
        send__pubrec(gobj, mid, 0, NULL);
    }
    return rc;
}

/***************************************************************************
 *  Server: receive publish from client
 ***************************************************************************/
PRIVATE int handle__publish_s(
    hgobj gobj,
    gbuffer_t *gbuf // not owned
) {
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    int rc = 0;
    uint8_t reason_code = 0;
    uint16_t slen;
    json_t *properties = NULL;
    uint32_t message_expiry_interval = 0;
    int topic_alias = -1;
    uint16_t mid = 0;
    gbuffer_t *payload = NULL;
    json_t *kw_mqtt_msg = NULL;

    /*-----------------------------------*
     *  Get and check the header
     *-----------------------------------*/
    uint8_t header = priv->frame_head.flags;
    BOOL dup = (header & 0x08)>>3;      // possible values of 0,1
    uint8_t qos = (header & 0x06)>>1;   // shift of two bites -> possible values of 0,1,2,3
    BOOL retain = (header & 0x01);      // possible values of 0,1

    if(dup == 1 && qos == 0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt: Invalid PUBLISH (QoS=0 and DUP=1), disconnecting",
            "client_id",    "%s", priv->client_id,
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        return MQTT_ERR_MALFORMED_PACKET;
    }
    if(qos == 3) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt: Invalid QoS in PUBLISH, disconnecting",
            "client_id",    "%s", priv->client_id,
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        return MQTT_ERR_MALFORMED_PACKET;
    }

    if(qos > priv->max_qos) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt: Too high QoS in PUBLISH, disconnecting",
            "client_id",    "%s", priv->client_id,
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        return MQTT_ERR_QOS_NOT_SUPPORTED;
    }

    if(retain && priv->retain_available == FALSE) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt: Retain not supported in PUBLISH, disconnecting",
            "client_id",    "%s", priv->client_id,
            "qos",          "%d", (int)qos,
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        return MQTT_ERR_RETAIN_NOT_SUPPORTED;
    }

    char *topic_;
    if(mqtt_read_string(gobj, gbuf, &topic_, &slen)<0) {
        // Error already logged
        return MQTT_ERR_MALFORMED_PACKET;
    }
    char *topic = (slen > 0) ? gbmem_strndup(topic_, slen) : NULL;

    if(!slen && priv->protocol_version != mqtt_p_mqtt5) {
        /* Invalid publish topic, disconnect client. */
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt: topic len 0 and not mqtt5",
            "client_id",    "%s", priv->client_id,
            "peername",     "%s", peer_of(gobj),
            NULL
        );

        GBMEM_FREE(topic)
        return MQTT_ERR_MALFORMED_PACKET;
    }

    if(qos > 0) {
        if(mqtt_read_uint16(gobj, gbuf, &mid)<0) {
            // Error already logged
            GBMEM_FREE(topic)
            return MQTT_ERR_MALFORMED_PACKET;
        }
        if(mid == 0) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "Mqtt: qos>0 and mid=0",
                "client_id",    "%s", priv->client_id,
                "topic",        "%s", topic,
                "mid",          "%d", (int)mid,
                "peername",     "%s", peer_of(gobj),
                NULL
            );
            GBMEM_FREE(topic)
            return MQTT_ERR_PROTOCOL;
        }
    }

    /* Handle properties */
    if(priv->protocol_version == mqtt_p_mqtt5) {
        properties = property_read_all(gobj, gbuf, CMD_PUBLISH, &rc);
        if(rc<0) {
            // Error already logged
            JSON_DECREF(properties)
            GBMEM_FREE(topic)
            return rc;
        }

        const char *property_name; json_t *property;
        json_object_foreach(properties, property_name, property) {
            json_int_t identifier;
            if(json_is_array(property)) {
                identifier = MQTT_PROP_USER_PROPERTY;
            } else {
                identifier = kw_get_int(gobj, property, "identifier", 0, KW_REQUIRED);
            }
            switch(identifier) {
                case MQTT_PROP_CONTENT_TYPE:
                case MQTT_PROP_CORRELATION_DATA:
                case MQTT_PROP_PAYLOAD_FORMAT_INDICATOR:
                case MQTT_PROP_RESPONSE_TOPIC:
                case MQTT_PROP_USER_PROPERTY:
                    break;

                case MQTT_PROP_TOPIC_ALIAS:
                    topic_alias = (int)kw_get_int(gobj, property, "value", 0, KW_REQUIRED);
                    break;

                case MQTT_PROP_MESSAGE_EXPIRY_INTERVAL:
                    message_expiry_interval = kw_get_int(gobj, property, "value", 0, KW_REQUIRED);
                    break;

                case MQTT_PROP_SUBSCRIPTION_IDENTIFIER:
                    break;

                default:
                    break;
            }
        }
    }

    if(topic_alias == 0 || (topic_alias > priv->max_topic_alias)) {
        gobj_log_warning(gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_MQTT,
            "msg",              "%s", "Mqtt: invalid topic alias",
            "client_id",        "%s", priv->client_id,
            "max_topic_alias",  "%d", priv->max_topic_alias,
            "topic_alias",      "%d", topic_alias,
            "topic",            "%s", topic,
            "mid",              "%d", (int)mid,
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        GBMEM_FREE(topic)
        JSON_DECREF(properties)
        return MQTT_ERR_TOPIC_ALIAS_INVALID;
    } else if(topic_alias > 0) {
        char alias_key[16];
        snprintf(alias_key, sizeof(alias_key), "%d", topic_alias);

        if(topic) {
            /*
             *  Topic present with alias: create/update the alias mapping
             */
            json_object_set_new(priv->jn_alias_list, alias_key, json_string(topic));
        } else {
            /*
             *  Empty topic with alias: look up the stored mapping
             */
            json_t *jn_alias_topic = json_object_get(priv->jn_alias_list, alias_key);
            if(!jn_alias_topic) {
                gobj_log_warning(gobj, 0,
                    "function",         "%s", __FUNCTION__,
                    "msgset",           "%s", MSGSET_MQTT,
                    "msg",              "%s", "Mqtt: topic alias NOT FOUND",
                    "client_id",        "%s", priv->client_id,
                    "max_topic_alias",  "%d", priv->max_topic_alias,
                    "topic_alias",      "%d", topic_alias,
                    "peername",     "%s", peer_of(gobj),
                    NULL
                );
                JSON_DECREF(properties)
                return MQTT_ERR_PROTOCOL;
            }
            topic = gbmem_strdup(json_string_value(jn_alias_topic));
            slen = strlen(topic);
        }

        /*
         *  Remove topic-alias from properties: it's a hop-by-hop property,
         *  must not be forwarded to subscribers.
         */
        json_object_del(properties, "topic-alias");
    }

    if(mqtt_pub_topic_check2(topic, slen)<0) {
        // A PUBLISH, not a will: up to 7.30.26 it said "Mqtt will: invalid topic"
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt: invalid topic in PUBLISH, disconnecting",
            "topic",        "%s", topic,
            "mid",          "%d", (int)mid,
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        GBMEM_FREE(topic)
        JSON_DECREF(properties)
        return MQTT_ERR_MALFORMED_PACKET;
    }

    /*-----------------------------------*
     *          Get the payload
     *-----------------------------------*/
    size_t payloadlen = gbuffer_leftbytes(gbuf);

    if(payloadlen) {
        if(priv->message_size_limit && payloadlen > priv->message_size_limit) {
            if(!priv->too_large_said) {
                // Once per connection: up to 7.30.26 once per PUBLISH, a peer could flood the log
                priv->too_large_said = TRUE;
                gobj_log_warning(gobj, 0,
                    "function",         "%s", __FUNCTION__,
                    "msgset",           "%s", MSGSET_MQTT,
                    "msg",              "%s", "Mqtt: Dropped too large PUBLISH",
                    "client_id",        "%s", priv->client_id,
                    "topic",            "%s", SAFE_PRINT(topic),
                    "mid",          "%d", (int)mid,
                    "message_size_limit", "%d", (int)priv->message_size_limit,
                    "size",         "%d", (int)payloadlen,
                    "peername",     "%s", peer_of(gobj),
                    NULL
                );
            }
            reason_code = MQTT_RC_PACKET_TOO_LARGE;
            goto process_bad_message;
        }

        payload = gbuffer_create(payloadlen, payloadlen);
        if(!payload) {
            // Error already logged
            GBMEM_FREE(topic)
            JSON_DECREF(properties)
            return MQTT_ERR_NOMEM;
        }

        if(mqtt_read_bytes(gobj, gbuf, gbuffer_cur_wr_pointer(payload), (int)payloadlen)<0) {
            GBMEM_FREE(topic)
            JSON_DECREF(properties)
            GBUFFER_DECREF(payload)
            return MQTT_ERR_MALFORMED_PACKET;
        }
        gbuffer_set_wr(payload, payloadlen);
    }

    /*-----------------------------------*
     *      Check permissions
     *-----------------------------------*/

    /*
     *  Check for topic access (publish-side ACL). Ask the broker directly via
     *  EV_MQTT_ACL_CHECK: it returns 0 = allowed, <0 = denied. (A direct
     *  gobj_send_event, not gobj_publish_event — the published path goes to the
     *  intermediate C_CHANNEL/C_IOGATE, which don't carry this event.)
     *  When the broker has `enable_acl` off (default) or the client's groups
     *  define no publish_acl patterns, it returns allowed — so existing brokers
     *  are unaffected until ACLs are authored. If no broker is found we fail
     *  open (allow) but say so, never silently block traffic.
     *  With `enable_acl` off the broker is not asked: its answer is
     *  "allowed", and up to 7.31.29 every PUBLISH paid a kw and an event
     *  for it.
     */
    if(priv->iamServer) {
        hgobj broker = gobj_find_service_by_gclass("C_MQTT_BROKER", FALSE);
        if(broker) {
            if(gobj_read_bool_attr(broker, "enable_acl")) {
                json_t *kw_acl = json_pack("{s:s, s:s, s:s, s:s}",
                    "client_id",    priv->client_id?priv->client_id:"",
                    "username",     gobj_read_str_attr(gobj, "__username__"),
                    "topic",        topic?topic:"",
                    "access",       "write"
                );
                rc = gobj_send_event(broker, EV_MQTT_ACL_CHECK, kw_acl, gobj);
            }
        } else if(!priv->allow_anonymous && !priv->acl_skipped_said) {    // anonymous: no user, no group, no ACL to ask
            // Once per connection: up to 7.31.29 once per PUBLISH, a peer could flood the log
            priv->acl_skipped_said = TRUE;
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "Mqtt: ACL skipped, C_MQTT_BROKER service not found",
                "peername",     "%s", peer_of(gobj),
                NULL
            );
        }
    }
    /*
     *  rc < 0 means the broker denied (ACL verdict). Once a broker was found,
     *  a framework error from gobj_send_event (dst tearing down, event not in
     *  state, …) also yields a negative rc and is treated the same — fail-closed
     *  for a resolved broker, which is the safe direction for an authz gate.
     */
    if(rc < 0) {
        gobj_log_warning(gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_MQTT,
            "msg",              "%s", "Mqtt: Denied PUBLISH (ACL)",
            "client_id",        "%s", priv->client_id,
            "topic",            "%s", topic?topic:"",
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        reason_code = MQTT_RC_NOT_AUTHORIZED;
        goto process_bad_message;
    }
    rc = 0; // allowed

    /*-----------------------------------*
     *      Build our json message
     *-----------------------------------*/
    /*
     *  Create the MQTT message for published message received in broker
     */
    kw_mqtt_msg = new_mqtt_message( // broker, message from client
        gobj,
        priv->client_id,
        topic,
        payload, // owned
        qos,
        mid,
        retain,
        dup,
        properties, // owned
        message_expiry_interval,
        mqtt_time()
    );
    payload = NULL;     // owned by kw_mqtt_msg
    properties = NULL;  // owned by kw_mqtt_msg

    uint16_t user_flag = mqtt_mo_client | mqtt_md_in;
    if(qos == 1) {
        user_flag |= mqtt_m_qos1;
    } else if(qos == 2) {
        user_flag |= mqtt_m_qos2;
    }
    if(retain) {
        user_flag |= mqtt_m_retain;
    }
    if(dup) {
        user_flag |= mqtt_m_dup;
    }

    if(gobj_trace_level(gobj) & SHOW_DECODE) {
        trace_msg0("  👈 PUBLISH, as %s, client '%s', topic '%s' (dup %d, qos %d, retain %d, mid %d, len %ld)",
            priv->iamServer? "server":"client",
            SAFE_PRINT(priv->client_id),
            topic,
            dup,
            (int)qos,
            (int)retain,
            (int)mid,
            (long)payloadlen
        );
    }

    if(!strncmp(topic, "$CONTROL/", 9)) {
#ifdef WITH_CONTROL
        rc = control__process(context, msg);
        db__msg_store_free(msg);
        return rc;
#else
        reason_code = MQTT_RC_IMPLEMENTATION_SPECIFIC;
        goto process_bad_message;
#endif
    }

    {
        // rc = plugin__handle_message(context, msg);
        // if(rc == MQTT_ERR_ACL_DENIED) {
        //     log__printf(NULL, MOSQ_LOG_DEBUG,
        //             "Denied PUBLISH from %s (d%d, q%d, r%d, m%d, '%s', ... (%ld bytes))",
        //             context->id, dup, msg->qos, msg->retain, msg->source_mid, msg->topic,
        //             (long)msg->payloadlen);
        //
        //     reason_code = MQTT_RC_NOT_AUTHORIZED;
        //     goto process_bad_message;
        // } else if(rc != MQTT_ERR_SUCCESS) {
        //     db__msg_store_free(msg);
        //     return rc;
        // }
    }

    GBMEM_FREE(topic)

    /*-----------------------------------*
     *      Process the message
     *-----------------------------------*/
    /*
     *  A QoS 2 PUBLISH whose packet id waits for its PUBREL is the same
     *  message, with DUP or without it [MQTT-4.3.3-10]: it takes the place of
     *  the copy that waits, as in mosquitto. Up to 7.44.5 only one with DUP
     *  was searched, and without it there were two copies of one packet id:
     *  the PUBREL delivered the first, and the second waited for the next
     *  message with that id, and was delivered in its place.
     */
    if(qos == 2) {
        open_deferred_queues(gobj);
    }
    if(qos == 2 && !priv->trq_in_msgs) {
        return deliver_qos2_without_queue(gobj, kw_mqtt_msg, mid);
    }

    if(qos == 2) {
        /*
         *  Delete possible msg with same mid. NOT_FOUND is the usual case,
         *  and trq_in_msgs holds only QoS 2 messages, so the QoS mismatch
         *  cannot happen.
         */
        if(message__remove(gobj, mid, mqtt_md_in, 2, NULL)==MQTT_ERR_SUCCESS &&
                !dup && !priv->mid_in_use_said) {
            priv->mid_in_use_said = TRUE;   // once per connection
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "QoS 2 PUBLISH without DUP and with a packet id in use: it replaces the copy waiting for its PUBREL",
                "client_id",    "%s", SAFE_PRINT(priv->client_id),
                "mid",          "%d", (int)mid,
                "peername",     "%s", peer_of(gobj),
                NULL
            );
        }

        if(!db__ready_for_flight(gobj, mqtt_md_in, qos)) {
            /*
             *  Client exceeded the server's receive-maximum, disconnect.
             *  Said as the path without queues says it: up to 7.30.26 a
             *  broker closed it with no log (MQTT 3.1.1 has no DISCONNECT
             *  of the server to tell the peer either)
             */
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "Mqtt: QoS 2 PUBLISH past max_inflight_messages (Receive Maximum), disconnecting",
                "client_id",    "%s", SAFE_PRINT(priv->client_id),
                "max_inflight_messages", "%d", priv->max_inflight_messages,
                "peername",     "%s", peer_of(gobj),
                NULL
            );
            GBUFFER_DECREF(payload)
            GBMEM_FREE(topic)
            KW_DECREF(kw_mqtt_msg)
            ws_close(gobj, MQTT_RC_RECEIVE_MAXIMUM_EXCEEDED);
            return 0; // ws_close already sent DISCONNECT, don't trigger another
        }
    }

    switch(qos) {
        case 0:
            {
                /*
                 *  Broker
                 *  Dispatch the message to the subscribers
                 */
                json_t *kw_iev = iev_create(
                    gobj,
                    EV_MQTT_MESSAGE,
                    kw_incref(kw_mqtt_msg) // owned
                );
                rc = gobj_publish_event( // To broker, sub__messages_queue, return # subscribers
                    gobj,
                    EV_ON_IEV_MESSAGE,
                    kw_iev
                );
            }
            break;

        case 1:
            // util__decrement_receive_quota(context);
            {
                json_int_t ack_id = 0;
                if(priv->ack_by_upper_level && !priv->tranger_queues) {
                    if(dup && mid_waits_its_ack(gobj, 1, mid)) {
                        break;  // sent again before its PUBACK, which goes in its turn
                    }
                    ack_id = add_waiting_ack(gobj, 1, mid, kw_mqtt_msg);
                    if(!ack_id) {
                        rc = -1;    // Error already logged. Not acknowledged, below
                        break;
                    }
                }

                /*
                 *  Broker
                 *  Dispatch the message to subscribers
                 */
                json_t *kw_iev = iev_create(
                    gobj,
                    EV_MQTT_MESSAGE,
                    kw_incref(kw_mqtt_msg) // owned
                );
                rc = gobj_publish_event( // To broker, sub__messages_queue, return # subscribers
                    gobj,
                    EV_ON_IEV_MESSAGE,
                    kw_iev
                );

                /*
                 *  Response acknowledge
                 */
                uint8_t puback_reason = 0;
                if(rc == 0 && priv->protocol_version == mqtt_p_mqtt5) {
                    puback_reason = MQTT_RC_NO_MATCHING_SUBSCRIBERS;
                }
                if(rc < 0) {
                    // Not acknowledged: refuse_message_not_taken(), below
                } else if(ack_id) {
                    message_taken(gobj, ack_id, puback_reason);
                } else {
                    send__puback(gobj, mid, puback_reason, NULL);
                }
            }
            break;

        case 2:
            {
                /*
                 *  Append the message to the input queue
                 *  wait completion of the message
                 */
                user_flag |= mqtt_ms_wait_for_pubrel;
                rc = message__queue(
                    gobj,
                    kw_incref(kw_mqtt_msg), // owned
                    mqtt_md_in,
                    user_flag
                );
                if(rc < 0) {
                    break;  // Error already logged. Not acknowledged, below
                }

                /*
                 *  Response acknowledge
                 */
                send__pubrec(gobj, mid, 0, NULL);
            }
            break;
    }

    kw_decref(kw_mqtt_msg);

    if(rc < 0 && qos > 0) {
        refuse_message_not_taken(gobj, qos == 2? MSG_NOT_SAVED : MSG_NOT_TAKEN, qos, mid);
        return 0; // ws_close already sent DISCONNECT, don't trigger another
    }
    if(rc < 0) {
        /*
         *  QoS 0: nothing to acknowledge, and the client keeps no copy. To
         *  close would lose it the same, and cost a connection per message
         */
        priv->msgs_lost_qos0++;
        gobj_write_integer_attr(gobj, "msgs_lost_qos0", priv->msgs_lost_qos0);
        if(priv->msgs_lost_qos0 == 1) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "Mqtt: QoS 0 PUBLISH not taken by the upper level: lost",
                "client_id",    "%s", SAFE_PRINT(priv->client_id),
                "peername",     "%s", peer_of(gobj),
                NULL
            );
        }
        rc = 0;
    }

    /*
     *  Pull from input queued list
     */
    db__message_write_queued_in(gobj); // Move next queued-in message to inflight
    return rc;

process_bad_message:
    rc = MQTT_ERR_UNKNOWN;
    switch(qos) {
        case 0:
            rc = MQTT_ERR_SUCCESS;
            break;
        case 1:
            rc = send__puback(gobj, mid, reason_code, NULL);
            break;
        case 2:
            rc = send__pubrec(gobj, mid, reason_code, NULL);
            break;
    }

    /*
     *  max_queued_messages quota exceeded check: handled at the server side
     *  before queuing. Not needed here (client bad-message error path).
     */

    GBUFFER_DECREF(payload)
    GBMEM_FREE(topic)
    JSON_DECREF(properties)     // not yet owned by a message: up to 7.30.26 it leaked
    KW_DECREF(kw_mqtt_msg)
    return rc;
}

/***************************************************************************
 *  Client: receive publish from broker
  ***************************************************************************/
PRIVATE int handle__publish_c(
    hgobj gobj,
    gbuffer_t *gbuf // not owned
) {
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int rc = 0;
    uint16_t mid = 0;
    uint16_t slen;
    json_t *properties = NULL;
    uint32_t expiry_interval = 0;

    /*-----------------------------------*
     *      Get and check the header
     *-----------------------------------*/
    uint8_t header = priv->frame_head.flags;
    BOOL dup = (header & 0x08)>>3;      // possible values of 0,1
    uint8_t qos = (header & 0x06)>>1;   // shift of two bites -> possible values of 0,1,2,3
    BOOL retain = (header & 0x01);      // possible values of 0,1

    if(dup == 1 && qos == 0) {
        // As the server refuses it: up to 7.30.26 the client delivered it
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt: Invalid PUBLISH (QoS=0 and DUP=1), disconnecting",
            "client_id",    "%s", SAFE_PRINT(priv->client_id),
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        return MQTT_ERR_MALFORMED_PACKET;
    }
    if(qos == 3) {
        // Up to 7.30.26 it was dropped without a word
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt: Invalid QoS in PUBLISH, disconnecting",
            "client_id",    "%s", SAFE_PRINT(priv->client_id),
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        return MQTT_ERR_MALFORMED_PACKET;
    }

    /*--------------*
     *  Get topic
     *--------------*/
    char *topic_;
    if(mqtt_read_string(gobj, gbuf, &topic_, &slen)<0) {
        // Error already logged
        return MQTT_ERR_MALFORMED_PACKET;
    }
    char *topic = (slen > 0) ? gbmem_strndup(topic_, slen) : NULL;
    if(!slen && priv->protocol_version != mqtt_p_mqtt5) {
        /* Empty topic is only valid in MQTT v5 (when a topic alias is used) */
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt: topic len 0",
            "client_id",    "%s", priv->client_id,
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        return MQTT_ERR_MALFORMED_PACKET;
    }

    /*--------------*
     *  Get mid
     *--------------*/
    if(qos > 0) {
        if((rc=mqtt_read_uint16(gobj, gbuf, &mid))<0) {
            // Error already logged
            GBMEM_FREE(topic)
            return rc;
        }

        if(mid == 0) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "Mqtt: discard message, qos>0 and mid=0",
                "client_id",    "%s", priv->client_id,
                "peername",     "%s", peer_of(gobj),
                NULL
            );
            GBMEM_FREE(topic)
            return MQTT_ERR_PROTOCOL;
        }
    }

    /*-------------------*
     *  Get properties
     *-------------------*/
    int topic_alias = -1;  /* -1 = no TOPIC_ALIAS property received */
    if(priv->protocol_version == mqtt_p_mqtt5) {
        properties = property_read_all(gobj, gbuf, CMD_PUBLISH, &rc);
        if(rc<0) {
            // Error already logged
            JSON_DECREF(properties)
            GBMEM_FREE(topic)
            return rc;
        }

        const char *property_name; json_t *property;
        json_object_foreach(properties, property_name, property) {
            json_int_t identifier;
            if(json_is_array(property)) {
                identifier = MQTT_PROP_USER_PROPERTY;
            } else {
                identifier = kw_get_int(gobj, property, "identifier", 0, KW_REQUIRED);
            }
            switch(identifier) {
                case MQTT_PROP_PAYLOAD_FORMAT_INDICATOR:
                case MQTT_PROP_CONTENT_TYPE:
                case MQTT_PROP_RESPONSE_TOPIC: //
                case MQTT_PROP_CORRELATION_DATA:
                case MQTT_PROP_USER_PROPERTY:
                    /* Allowed */
                    break;

                case MQTT_PROP_SUBSCRIPTION_IDENTIFIER:
                    /* Allowed */
                    break;

                case MQTT_PROP_TOPIC_ALIAS:
                    topic_alias = (int)kw_get_int(gobj, property, "value", 0, KW_REQUIRED);
                    break;

                case MQTT_PROP_MESSAGE_EXPIRY_INTERVAL:
                    expiry_interval = (uint32_t)kw_get_int(gobj, property, "value", 0, 0);
                    break;

                default:
                    gobj_log_warning(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_MQTT,
                        "msg",          "%s", "Mqtt: discard message, property invalid",
                        "client_id",    "%s", priv->client_id,
                        "property",     "%d", identifier,
                        "peername",     "%s", peer_of(gobj),
                        NULL
                    );
                    GBMEM_FREE(topic)
                    JSON_DECREF(properties)
                    return MQTT_ERR_PROTOCOL;
            }
        }
    }

    /*-------------------------------------------------------------------*
     *  Resolve topic alias (MQTT v5 only).
     *  Same logic as handle__publish_s: validate range, store or look up
     *  in jn_alias_list, then strip the hop-by-hop property.
     *-------------------------------------------------------------------*/
    if(priv->protocol_version == mqtt_p_mqtt5) {
        if(topic_alias == -1) {
            /* No alias property — topic string must be present */
            if(!topic) {
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_MQTT,
                    "msg",          "%s", "Mqtt: empty topic and no topic alias",
                    "client_id",    "%s", priv->client_id,
                    "peername",     "%s", peer_of(gobj),
                    NULL
                );
                JSON_DECREF(properties)
                return MQTT_ERR_MALFORMED_PACKET;
            }
        } else if(topic_alias == 0 || topic_alias > priv->max_topic_alias) {
            gobj_log_warning(gobj, 0,
                "function",         "%s", __FUNCTION__,
                "msgset",           "%s", MSGSET_MQTT,
                "msg",              "%s", "Mqtt: invalid topic alias",
                "client_id",        "%s", priv->client_id,
                "max_topic_alias",  "%d", priv->max_topic_alias,
                "topic_alias",      "%d", topic_alias,
                "topic",            "%s", topic,
                "peername",     "%s", peer_of(gobj),
                NULL
            );
            GBMEM_FREE(topic)
            JSON_DECREF(properties)
            return MQTT_ERR_TOPIC_ALIAS_INVALID;
        } else {
            char alias_key[16];
            snprintf(alias_key, sizeof(alias_key), "%d", topic_alias);
            if(topic) {
                /* Topic + alias: create/update the mapping */
                json_object_set_new(priv->jn_alias_list, alias_key, json_string(topic));
            } else {
                /* Empty topic + alias: look up stored mapping */
                json_t *jn_alias_topic = json_object_get(priv->jn_alias_list, alias_key);
                if(!jn_alias_topic) {
                    gobj_log_warning(gobj, 0,
                        "function",         "%s", __FUNCTION__,
                        "msgset",           "%s", MSGSET_MQTT,
                        "msg",              "%s", "Mqtt: topic alias NOT FOUND",
                        "client_id",        "%s", priv->client_id,
                        "max_topic_alias",  "%d", priv->max_topic_alias,
                        "topic_alias",      "%d", topic_alias,
                        "peername",     "%s", peer_of(gobj),
                        NULL
                    );
                    JSON_DECREF(properties)
                    return MQTT_ERR_PROTOCOL;
                }
                topic = gbmem_strdup(json_string_value(jn_alias_topic));
                slen = strlen(topic);
            }
            /* Remove hop-by-hop property: must not be forwarded */
            json_object_del(properties, "topic-alias");
        }
    }

    if(slen == 0 || memchr(topic, '+', slen) || memchr(topic, '#', slen)) {
        /*
         *  A wildcard [MQTT-3.3.2-2], or no topic. Not the number of
         *  levels: MQTT puts no limit on them (the server's 200 separators
         *  are its own limit), so a broker's topic of any depth is taken.
         *  Up to 7.30.26 the client delivered a wildcard
         */
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt: invalid topic in PUBLISH, disconnecting",
            "client_id",    "%s", SAFE_PRINT(priv->client_id),
            "topic",        "%.64s", SAFE_PRINT(topic),
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        GBMEM_FREE(topic)
        JSON_DECREF(properties)
        return MQTT_ERR_MALFORMED_PACKET;
    }

    /*-----------------------------------*
     *          Get the payload
     *-----------------------------------*/
    size_t payloadlen = gbuffer_leftbytes(gbuf);
    gbuffer_t *payload = NULL;
    if(payloadlen) {
        payload = gbuffer_create(payloadlen, payloadlen);
        if(!payload) {
            // Error already logged
            GBMEM_FREE(topic)
            JSON_DECREF(properties)
            return MQTT_ERR_NOMEM;
        }

        void *pwr = gbuffer_cur_wr_pointer(payload);
        if(mqtt_read_bytes(gobj, gbuf, pwr, (int)payloadlen)) {
            GBMEM_FREE(topic)
            JSON_DECREF(properties)
            GBUFFER_DECREF(payload)
            return MQTT_ERR_MALFORMED_PACKET;
        }
        gbuffer_set_wr(payload, payloadlen);
    }

    /*-----------------------------------*
     *      Build our json message
     *-----------------------------------*/
    /*
     *  Create the MQTT message for published message received in client
     */
    json_t *kw_mqtt_msg = new_mqtt_message( // client, message from broker
        gobj,
        priv->client_id,
        topic,
        payload, // owned
        qos,
        mid,
        retain,
        dup,
        properties, // owned
        expiry_interval,
        mqtt_time()
    );
    payload = NULL;     // owned by kw_mqtt_msg: up to 7.30.26 the QoS 2 refusal below released it twice

    uint16_t user_flag = mqtt_mo_broker | mqtt_md_in;
    if(qos == 1) {
        user_flag |= mqtt_m_qos1;
    } else if(qos == 2) {
        user_flag |= mqtt_m_qos2;
    }
    if(retain) {
        user_flag |= mqtt_m_retain;
    }
    if(dup) {
        user_flag |= mqtt_m_dup;
    }

    if(gobj_trace_level(gobj) & SHOW_DECODE) {
        trace_msg0("  👈 PUBLISH, as '%s', client %s, topic '%s' (dup %d, qos %d, retain %d, mid %d, len %ld)",
            priv->iamServer? "server":"client",
            SAFE_PRINT(priv->client_id),
            topic,
            dup,
            qos,
            retain,
            mid,
            (long)payloadlen
        );
    }

    GBMEM_FREE(topic)

    /*-----------------------------------*
     *      Process the message
     *-----------------------------------*/

    /*
     *  QoS 2: Discard incoming message with the same mid
     */
    if(qos == 2) {
        db__message_remove_incoming_dup(gobj, mid); // NOT_FOUND is the usual case

        if(!db__ready_for_flight(gobj, mqtt_md_in, qos)) {
            /*
             *  Past the receive maximum, or a client without queues, which
             *  cannot keep a QoS 2 message until its PUBREL
             */
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", priv->trq_in_msgs?
                    "Mqtt: QoS 2 PUBLISH past the receive maximum, disconnecting" :
                    "Mqtt: QoS 2 PUBLISH without queues, disconnecting",
                "client_id",    "%s", SAFE_PRINT(priv->client_id),
                "mid",          "%d", (int)mid,
                "peername",     "%s", peer_of(gobj),
                NULL
            );
            KW_DECREF(kw_mqtt_msg)
            ws_close(gobj, MQTT_RC_RECEIVE_MAXIMUM_EXCEEDED);
            return 0; // ws_close already sent DISCONNECT, don't trigger another
        }
    }

    if(retain) {
        /*-------------------------------------------*
         *  Incoming Retain
         *  The retain flag is already passed through
         *  to new_mqtt_message() and delivered to the
         *  user via EV_MQTT_MESSAGE. The client-side
         *  has no retained message storage; it is the
         *  broker's responsibility to store/relay them.
         *-------------------------------------------*/
    }

    switch(qos) {
        case 0:
            {
                /*
                 *  Client
                 *  Callback the message to the user
                 */
                json_t *kw_iev = iev_create(
                    gobj,
                    EV_MQTT_MESSAGE,
                    kw_incref(kw_mqtt_msg) // owned
                );

                gobj_publish_event( // To client user
                    gobj,
                    EV_ON_IEV_MESSAGE,
                    kw_iev
                );
            }
            break;

        case 1:
            // util__decrement_receive_quota(mosq);

            {
                /*
                 *  Client
                 *  Callback the message to the user
                 */
                json_t *kw_iev = iev_create(
                    gobj,
                    EV_MQTT_MESSAGE,
                    kw_incref(kw_mqtt_msg) // owned
                );

                gobj_publish_event( // To client user
                    gobj,
                    EV_ON_IEV_MESSAGE,
                    kw_iev
                );

                /*
                 *  Response acknowledge
                 */
                send__puback(gobj, mid, 0, NULL);
            }
            break;

        case 2:
            // util__decrement_receive_quota(mosq);
            {
                /*
                 *  Append the message to the input queue
                 *  wait completion of the message
                 */
                user_flag |= mqtt_ms_wait_for_pubrel;
                if(message__queue(
                    gobj,
                    kw_incref(kw_mqtt_msg), // owned
                    mqtt_md_in,
                    user_flag
                ) < 0) {
                    // Error already logged
                    KW_DECREF(kw_mqtt_msg)
                    refuse_message_not_taken(gobj, MSG_NOT_SAVED, qos, mid);
                    return 0; // ws_close already sent DISCONNECT, don't trigger another
                }

                /*
                 *  Response acknowledge
                 */
                send__pubrec(gobj, mid, 0, NULL);
            }
            break;
    }

    KW_DECREF(kw_mqtt_msg)

    /*
     *  Pull from input queued list
     */
    db__message_write_queued_in(gobj);
    return rc;
}

/***************************************************************************
 *  Handle PUBACK or PUBCOMP commands
 ***************************************************************************/
PRIVATE int handle__pubackcomp(hgobj gobj, gbuffer_t *gbuf, mqtt_message_t command)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    uint8_t reason_code = 0;
    uint16_t mid;
    int rc;
    json_t *properties = NULL;
    int qos;

    if(priv->protocol_version != mqtt_p_mqtt31) {
        if((priv->frame_head.flags) != 0x00) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "Mqtt pubackcomp: flags != 0",
                "client_id",    "%s", priv->client_id,
                "peername",     "%s", peer_of(gobj),
                NULL
            );
            return MQTT_ERR_MALFORMED_PACKET;
        }
    }

    //util__increment_send_quota(mosq);

    rc = mqtt_read_uint16(gobj, gbuf, &mid);
    if(rc<0) {
        // Error already logged
        return rc;
    }
    if(command == CMD_PUBACK) { /* pubAck or pubComp */
        qos = 1;
    } else {
        qos = 2;
    }
    if(mid == 0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt pubackcomp: mid == 0",
            "client_id",    "%s", priv->client_id,
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        return MQTT_ERR_PROTOCOL;
    }

    // What is LEFT after the mid: the reason code and the properties may each be omitted
    if(priv->protocol_version == mqtt_p_mqtt5 && gbuffer_leftbytes(gbuf) > 0) {
        rc = mqtt_read_byte(gobj, gbuf, &reason_code);
        if(rc<0) {
            // Error already logged
            return rc;
        }

        if(gbuffer_leftbytes(gbuf) > 0) {
            properties = property_read_all(gobj, gbuf, CMD_PUBACK, &rc);
            if(rc<0) {
                // Error already logged
                JSON_DECREF(properties)
                return rc;
            }
        }
        if(command == CMD_PUBACK) { /* pubAck or pubComp */
            if(reason_code != MQTT_RC_SUCCESS
                    && reason_code != MQTT_RC_NO_MATCHING_SUBSCRIBERS
                    && reason_code != MQTT_RC_UNSPECIFIED
                    && reason_code != MQTT_RC_IMPLEMENTATION_SPECIFIC
                    && reason_code != MQTT_RC_NOT_AUTHORIZED
                    && reason_code != MQTT_RC_TOPIC_NAME_INVALID
                    && reason_code != MQTT_RC_PACKET_ID_IN_USE
                    && reason_code != MQTT_RC_QUOTA_EXCEEDED
                    && reason_code != MQTT_RC_PAYLOAD_FORMAT_INVALID
            ) {
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_MQTT,
                    "msg",          "%s", "Mqtt puback: bad reason code",
                    "client_id",    "%s", priv->client_id,
                    "reason_code",  "%d", reason_code,
                    "peername",     "%s", peer_of(gobj),
                    NULL
                );
                JSON_DECREF(properties)
                return MQTT_ERR_PROTOCOL;
            }
        } else {
            if(reason_code != MQTT_RC_SUCCESS
                    && reason_code != MQTT_RC_PACKET_ID_NOT_FOUND
            ) {
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_MQTT,
                    "msg",          "%s", "Mqtt pubcomp: bad reason code",
                    "client_id",    "%s", priv->client_id,
                    "reason_code",  "%d", reason_code,
                    "peername",     "%s", peer_of(gobj),
                    NULL
                );
                JSON_DECREF(properties)
                return MQTT_ERR_PROTOCOL;
            }
        }
    }
    if(gbuffer_leftbytes(gbuf)) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt pubackcomp: packet too long",
            "client_id",    "%s", priv->client_id,
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        JSON_DECREF(properties)
        return MQTT_ERR_MALFORMED_PACKET;
    }

    if(priv->iamServer) {
        if(gobj_trace_level(gobj) & SHOW_DECODE) {
            if(command == CMD_PUBACK) {
                trace_msg0("  👈 PUBACK, as %s, client '%s' (mid: %d, reason: %d '%s')",
                    priv->iamServer? "server":"client",
                    SAFE_PRINT(priv->client_id),
                    mid,
                    reason_code,
                    mqtt_reason_string(reason_code)
                );
            } else {
                trace_msg0("  👈 PUBCOMP, as %s, client '%s' (mid: %d, reason: %d '%s')",
                    priv->iamServer? "server":"client",
                    SAFE_PRINT(priv->client_id),
                    mid,
                    reason_code,
                    mqtt_reason_string(reason_code)
                );
            }
        }

        /*
         *  Immediately free,
         *  we don't do anything with Reason String or User Property at the moment
         */
        JSON_DECREF(properties)

        return db__message_delete_outgoing(gobj, mid, mqtt_ms_wait_for_pubcomp, qos);

    } else {
        if(gobj_trace_level(gobj) & SHOW_DECODE) {
            if(command == CMD_PUBACK) {
                trace_msg0("  👈 PUBACK, as %s, client %s (mid: %d, reason: %d '%s')",
                    priv->iamServer? "server":"client",
                    SAFE_PRINT(priv->client_id),
                    mid,
                    reason_code,
                    mqtt_reason_string(reason_code)
                );
            } else {
                trace_msg0("  👈 PUBCOMP, as %s, client %s (mid: %d, reason: %d '%s')",
                    priv->iamServer? "server":"client",
                    SAFE_PRINT(priv->client_id),
                    mid,
                    reason_code,
                    mqtt_reason_string(reason_code)
                );
            }
        }

        rc = message__delete(gobj, mid, mqtt_md_out, qos);

        if(rc == MQTT_ERR_SUCCESS) {
            /*
             *  Callback to user
             *  Only inform the client the message has been sent once, qos 1/2.
             *  A reason_code of 0x80 or more: the server refused the message
             */
            json_t *kw_publish = json_pack("{s:i, s:i, s:i}",
                "mid", (int)mid,
                "qos", qos,
                "reason_code", (int)reason_code
            );
            json_t *kw_iev = iev_create(
                gobj,
                EV_MQTT_PUBLISH,
                kw_publish // owned
            );

            gobj_publish_event( // To client user
                gobj,
                EV_ON_IEV_MESSAGE,
                kw_iev
            );

        } else if(rc != MQTT_ERR_NOT_FOUND) {
            JSON_DECREF(properties)
            return rc;
        }

        message__release_to_inflight(gobj, mqtt_md_out, FALSE);

        JSON_DECREF(properties)
        return MQTT_ERR_SUCCESS;
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int handle__pubrec(hgobj gobj, gbuffer_t *gbuf)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    uint8_t reason_code = 0;
    uint16_t mid;
    int rc;
    json_t *properties = NULL;

    if(priv->frame_head.flags != 0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt pubrec: malformed packet",
            "client_id",    "%s", priv->client_id,
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        return MQTT_ERR_MALFORMED_PACKET;
    }

    rc = mqtt_read_uint16(gobj, gbuf, &mid);
    if(rc<0) {
        // Error already logged
        return rc;
    }
    if(mid == 0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt pubrec: mid == 0",
            "client_id",    "%s", priv->client_id,
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        return MQTT_ERR_PROTOCOL;
    }

    if(priv->protocol_version == mqtt_p_mqtt5 && gbuffer_leftbytes(gbuf) > 0) {
        rc = mqtt_read_byte(gobj, gbuf, &reason_code);
        if(rc<0) {
            // Error already logged
            return rc;
        }

        if(reason_code != MQTT_RC_SUCCESS
                && reason_code != MQTT_RC_NO_MATCHING_SUBSCRIBERS
                && reason_code != MQTT_RC_UNSPECIFIED
                && reason_code != MQTT_RC_IMPLEMENTATION_SPECIFIC
                && reason_code != MQTT_RC_NOT_AUTHORIZED
                && reason_code != MQTT_RC_TOPIC_NAME_INVALID
                && reason_code != MQTT_RC_PACKET_ID_IN_USE
                && reason_code != MQTT_RC_QUOTA_EXCEEDED
                && reason_code != MQTT_RC_PAYLOAD_FORMAT_INVALID) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "Mqtt pubrec: wrong reason code",
                "client_id",    "%s", priv->client_id,
                "reason_code",  "%d", (int)reason_code,
                "peername",     "%s", peer_of(gobj),
                NULL
            );
            return MQTT_ERR_PROTOCOL;
        }

        if(gbuffer_leftbytes(gbuf) > 0) {
            properties = property_read_all(gobj, gbuf, CMD_PUBREC, &rc);
            if(rc<0) {
                // Error already logged
                return rc;
            }

            /*
             *  Immediately free, we don't do anything with Reason String or
             *  User Property at the moment
             */
            JSON_DECREF(properties)
        }
    }

    if(gbuffer_leftbytes(gbuf)>0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt pubrec: too much data",
            "client_id",    "%s", priv->client_id,
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        return MQTT_ERR_MALFORMED_PACKET;
    }


    // printf("================> PUBREC OUT Client %s\n", priv->client_id);
    // print_queue("dl_msgs_out", &priv->dl_msgs_out);

    if(priv->iamServer) {
        if(gobj_trace_level(gobj) & SHOW_DECODE) {
            trace_msg0("  👈 PUBREC, as %s, client '%s' (mid: %d, reason: %d '%s')",
                priv->iamServer? "server":"client",
                SAFE_PRINT(priv->client_id),
                mid,
                reason_code,
                mqtt_reason_string(reason_code)
            );
        }

        if(reason_code < 0x80) {
            rc = db__message_update_outgoing(gobj, mid, mqtt_ms_wait_for_pubcomp, 2);
        } else {
            return db__message_delete_outgoing(gobj, mid, mqtt_ms_wait_for_pubrec, 2);
        }

    } else {
        if(gobj_trace_level(gobj) & SHOW_DECODE) {
            trace_msg0("  👈 PUBREC, as %s, client %s (mid: %d, reason: %d '%s')",
                priv->iamServer? "server":"client",
                SAFE_PRINT(priv->client_id),
                mid,
                reason_code,
                mqtt_reason_string(reason_code)
            );
        }

        if(reason_code < 0x80 || priv->protocol_version != mqtt_p_mqtt5) {
            rc = message__out_update(gobj, mid, mqtt_ms_wait_for_pubcomp, 2);
        } else {
            if(message__delete(gobj, mid, mqtt_md_out, 2) == MQTT_ERR_SUCCESS) {
                /*
                 *  Callback to user
                 *  The server refused the message: it ends here [MQTT-4.3.3],
                 *  and reason_code says why
                 */
                json_t *kw_publish = json_pack("{s:i, s:i, s:i}",
                    "mid", (int)mid,
                    "qos", 2,
                    "reason_code", (int)reason_code
                );
                json_t *kw_iev = iev_create(
                    gobj,
                    EV_MQTT_PUBLISH,
                    kw_publish // owned
                );

                gobj_publish_event( // To client user
                    gobj,
                    EV_ON_IEV_MESSAGE,
                    kw_iev
                );
            }

            message__release_to_inflight(gobj, mqtt_md_out, FALSE);

            return MQTT_ERR_SUCCESS;
        }
    }

    if(rc == MQTT_ERR_NOT_FOUND) {
        if(!priv->unknown_ack_said) {   // once per connection
            priv->unknown_ack_said = TRUE;
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "Mqtt: Received PUBREC for an unknown packet ID",
                "client_id",    "%s", priv->client_id,
                "mid",          "%d", mid,
                "peername",     "%s", peer_of(gobj),
                NULL
            );
        }
    } else if(rc != MQTT_ERR_SUCCESS) {
        return rc;
    }

    send__pubrel(gobj, mid, NULL);

    return MQTT_ERR_SUCCESS;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int handle__pubrel(hgobj gobj, gbuffer_t *gbuf)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    uint8_t reason_code;
    uint16_t mid;
    int rc;
    json_t *properties = NULL;

    if(priv->protocol_version != mqtt_p_mqtt31 && priv->frame_head.flags != 0x02) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt pubrel: malformed packet",
            "client_id",    "%s", priv->client_id,
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        return MQTT_ERR_MALFORMED_PACKET;
    }
    rc = mqtt_read_uint16(gobj, gbuf, &mid);
    if(rc) {
        // Error already logged
        return rc;
    }
    if(mid == 0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt pubrel: mid == 0",
            "client_id",    "%s", priv->client_id,
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        return MQTT_ERR_PROTOCOL;
    }

    if(priv->protocol_version == mqtt_p_mqtt5 && gbuffer_leftbytes(gbuf) > 0) {
        rc = mqtt_read_byte(gobj, gbuf, &reason_code);
        if(rc) {
            // Error already logged
            return rc;
        }

        if(reason_code != MQTT_RC_SUCCESS && reason_code != MQTT_RC_PACKET_ID_NOT_FOUND) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "Mqtt pubrel: bad reason",
                "client_id",    "%s", priv->client_id,
                "reason_code",  "%d", (int)reason_code,
                "peername",     "%s", peer_of(gobj),
                NULL
            );
            return MQTT_ERR_PROTOCOL;
        }

        if(gbuffer_leftbytes(gbuf) > 0) {
            properties = property_read_all(gobj, gbuf, CMD_PUBREL, &rc);
            if(rc<0) {
                // Error already logged
                return rc;
            }
        }
    }

    if(gbuffer_leftbytes(gbuf)>0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt pubrel: too much data",
            "client_id",    "%s", priv->client_id,
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        JSON_DECREF(properties)
        return MQTT_ERR_MALFORMED_PACKET;
    }

    if(priv->iamServer) {
        /*------------------------------------*
         *          Broker
         *------------------------------------*/
        if(gobj_trace_level(gobj) & SHOW_DECODE) {
            trace_msg0("  👈 PUBREL, as %s, client '%s' (mid: %d)",
                priv->iamServer? "server":"client",
                SAFE_PRINT(priv->client_id),
                mid
            );
        }

        // HACK Dispatch the message to the broker (subscribers), sub__messages_queue
        rc = db__message_release_incoming(gobj, mid);
        if(rc == MQTT_ERR_NOT_FOUND) {
            /* Message not found. Still send a PUBCOMP anyway because this could be
            * due to a repeated PUBREL after a client has reconnected. */
        } else if(rc != MQTT_ERR_SUCCESS) {
            // Error already logged
            JSON_DECREF(properties)
            return rc;
        }

        /*
         *  Response acknowledge
         */
        send__pubcomp(gobj, mid, NULL);

    } else {
        /*------------------------------------*
         *          Client
         *------------------------------------*/
        if(gobj_trace_level(gobj) & SHOW_DECODE) {
            trace_msg0("  👈 PUBREL, as %s, client %s (mid: %d)",
                priv->iamServer? "server":"client",
                SAFE_PRINT(priv->client_id),
                mid
            );
        }

        /*
         *  Response acknowledge
         */
        send__pubcomp(gobj, mid, NULL);

        json_t *kw_mqtt_msg;
        rc = message__remove(gobj, mid, mqtt_md_in, 2, &kw_mqtt_msg);
        if(rc == MQTT_ERR_PROTOCOL) {
            // Warning already logged: the PUBREL of a message that is not QoS 2
            JSON_DECREF(properties)
            return rc;
        }
        if(kw_mqtt_msg) {
            /* Only pass the message on if we have removed it from the queue - this
             * prevents multiple callbacks for the same message.
             */
            /*
             *  Client
             *  Callback the message to the user
             */
            json_t *kw_iev = iev_create(
                gobj,
                EV_MQTT_MESSAGE,
                kw_mqtt_msg // owned
            );

            gobj_publish_event( // To client user
                gobj,
                EV_ON_IEV_MESSAGE,
                kw_iev
            );
        }
    }

    JSON_DECREF(properties)
    return MQTT_ERR_SUCCESS;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE uint16_t mqtt_mid_generate(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    uint16_t mid = priv->last_mid + 1;
    if(mid == 0) {
        mid = 1;
    }
    gobj_write_integer_attr(gobj, "last_mid", mid);

    return priv->last_mid;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void send_drop(hgobj gobj, int reason) // old do_disconnect()
{
    gobj_send_event(gobj_bottom_gobj(gobj), EV_DROP, 0, gobj);
}

/***************************************************************************
 *  The drop of a close: the peer must get what was sent before it. Written
 *  is not sent: the kernel holds it while the window of the peer is closed,
 *  and a plain EV_DROP discards it. Up to 7.39.0 a client lost its
 *  DISCONNECT that way, and the broker published its will.
 *  timeout_close bounds it, with a plain EV_DROP
 ***************************************************************************/
PRIVATE void send_drop_after_tx(hgobj gobj)
{
    gobj_send_event(gobj_bottom_gobj(gobj), EV_DROP, json_pack("{s:b}", "after_tx", 1), gobj);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void ws_close(hgobj gobj, int reason)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!gobj_in_this_state(gobj, ST_DISCONNECTED)) {
        gobj_change_state(gobj, ST_DISCONNECTED);
        clear_timeout(priv->gobj_timer_periodic);

        /*
         *  WARNING: feedback, retroalimentación
         *  Set timer close before send drop, could be event disconnect come immediately
         */
        set_timeout(priv->gobj_timer, priv->timeout_close);

        BOOL disconnect_sent = FALSE;
        if(priv->in_session) {
            /*
             *  A server sends DISCONNECT only in MQTT 5: in 3.1.1 it is a
             *  packet of the client. Up to 7.30.25 it was sent in 3.1.1 too,
             *  and the drop waited for timeout_close
             */
            if(priv->send_disconnect &&
                    (!priv->iamServer || priv->protocol_version == mqtt_p_mqtt5)) {
                send__disconnect(gobj, reason, NULL);
                disconnect_sent = TRUE;
            }
        }

        if(!disconnect_sent) {
            if(priv->iamServer && priv->in_session && priv->tx_pending) {
                /*
                 *  No DISCONNECT (MQTT 3.1.1): the drop waits for what was
                 *  answered before it to be written (its EV_TX_READY,
                 *  ac_tx_ready()); a peer that does not read is dropped at
                 *  timeout_close. Up to 7.30.26 it was dropped at once,
                 *  and the C_TCP discarded the answers queued behind its
                 *  write in flight
                 */
                priv->drop_after_tx = TRUE;
            } else {
                // WARNING case of event's feedback (EV_DISCONNECTED)
                send_drop_after_tx(gobj);
            }
        } else if(!priv->iamServer) {
            /*
             *  A client: the sender of a DISCONNECT closes the network
             *  connection [MQTT-3.14.4-2] (3.1.1: 3.14.4), and a server
             *  waits for it (handle__disconnect_s()). The transport is
             *  dropped when the DISCONNECT is written: at its EV_TX_READY
             *  (ac_tx_ready() posts the drop, ac_drop_closing() sends it),
             *  or now if it came inside the send. A server that does not
             *  take the write is left at timeout_close, as before. Up to
             *  7.33.0 the client waited timeout_close for the server to
             *  close: with this broker each waited for the other, and
             *  every disconnection of a C client took timeout_close (3 s)
             *  and two WARNINGs
             */
            if(priv->tx_pending) {
                priv->drop_after_tx = TRUE;
            } else {
                send_drop_after_tx(gobj);
            }
        }
        // else: a server that sent its DISCONNECT (MQTT 5) lets the client close
        // first; timeout_close drops one that does not
    }
}

/***************************************************************************
 *  Start to wait handshake
 ***************************************************************************/
PRIVATE void start_wait_handshake(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!gobj_is_running(gobj)) {
        return;
    }
    gobj_change_state(gobj, ST_WAIT_HANDSHAKE);

    istream_reset_wr(priv->istream_frame);  // Reset buffer for next frame
    memset(&priv->frame_head, 0, sizeof(priv->frame_head));
    set_timeout(priv->gobj_timer, priv->timeout_handshake);
}

/***************************************************************************
 *  Start to wait frame header
 ***************************************************************************/
PRIVATE void start_wait_frame_header(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_change_state(gobj, ST_WAIT_FRAME_HEADER);

    istream_reset_wr(priv->istream_frame);  // Reset buffer for next frame
    memset(&priv->frame_head, 0, sizeof(priv->frame_head));
}

/***************************************************************************
 *  Reset variables for a new read.
 ***************************************************************************/
PRIVATE int framehead_prepare_new_frame(FRAME_HEAD *frame)
{
    /*
     *  state of frame
     */
    memset(frame, 0, sizeof(*frame));
    frame->busy = 1;    //in half of header

    return 0;
}

/***************************************************************************
 *  Decode the two bytes head.
 ***************************************************************************/
PRIVATE int decode_head(hgobj gobj, FRAME_HEAD *frame, char *data)
{
    unsigned char byte1, byte2;

    byte1 = *(data+0);
    byte2 = *(data+1);

    /*
     *  decod byte1
     */
    frame->command = byte1 & 0xF0;
    frame->flags = byte1 & 0x0F;

    /*
     *  decod byte2
     */
    frame->frame_length = byte2 & 0x7F;
    if(byte2 & 0x80) {
        frame->must_read_remaining_length_2 = 1;
    }

    return 0;
}

/***************************************************************************
 *  Consume input data to get and analyze the frame header.
 *  Return the consumed size.
 ***************************************************************************/
PRIVATE int framehead_consume(
    hgobj gobj,
    FRAME_HEAD *frame,
    istream_h istream,
    char *bf,
    size_t len
) {
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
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
        consumed = (int)istream_consume(istream, bf, len);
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
        if(decode_head(gobj, frame, data)<0) {
            // Error already logged
            return -1;
        }
        if(!priv->in_session && priv->iamServer) {
            if(frame->command != CMD_CONNECT) {
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_MQTT,
                    "msg",          "%s", "First mqtt command must be CONNECT",
                    "peername",     "%s", gobj_read_str_attr(gobj, "peername"),
                    "sockname",     "%s", gobj_read_str_attr(gobj, "sockname"),
                    NULL
                );
                gobj_trace_dump(gobj, bf, MIN(len, MAX_LOG_DUMP_SIZE),
                    "First mqtt command must be CONNECT"
                );
                return -1;
            }
        }
    }

    /*
     *  processing remaining_length
     */
    if(frame->must_read_remaining_length_2) {
        istream_read_until_num_bytes(istream, 1, 0);  // idempotent
        consumed = (int)istream_consume(istream, bf, len);
        total_consumed += consumed;
        bf += consumed;
        len -= consumed;
        if(!istream_is_completed(istream)) {
            return total_consumed;  // wait more data
        }

        /*
         *  Read 1 bytes of remaining_length
         */
        data = istream_extract_matched_data(istream, 0);
        unsigned char byte = *data;
        frame->frame_length += (byte & 0x7F) * (1*128);
        frame->must_read_remaining_length_2 = 0;    // read: up to 7.30.26 a later call read it again
        if(byte & 0x80) {
            frame->must_read_remaining_length_3 = 1;
        }
    }
    if(frame->must_read_remaining_length_3) {
        istream_read_until_num_bytes(istream, 1, 0);  // idempotent
        consumed = (int)istream_consume(istream, bf, len);
        total_consumed += consumed;
        bf += consumed;
        len -= consumed;
        if(!istream_is_completed(istream)) {
            return total_consumed;  // wait more data
        }

        /*
         *  Read 1 bytes of remaining_length
         */
        data = istream_extract_matched_data(istream, 0);
        unsigned char byte = *data;
        frame->frame_length += (byte & 0x7F) * (128*128);
        frame->must_read_remaining_length_3 = 0;
        if(byte & 0x80) {
            frame->must_read_remaining_length_4 = 1;
        }
    }
    if(frame->must_read_remaining_length_4) {
        istream_read_until_num_bytes(istream, 1, 0);  // idempotent
        consumed = (int)istream_consume(istream, bf, len);
        total_consumed += consumed;
        bf += consumed;
        len -= consumed;
        if(!istream_is_completed(istream)) {
            return total_consumed;  // wait more data
        }

        /*
         *  Read 1 bytes of remaining_length
         */
        data = istream_extract_matched_data(istream, 0);
        unsigned char byte = *data;
        frame->frame_length += (byte & 0x7F) * (128*128*128);
        frame->must_read_remaining_length_4 = 0;
        if(byte & 0x80) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "Fourth remaining_length byte MUST be without 0x80",
                "peername",     "%s", peer_of(gobj),
                NULL
            );
            return -1;
        }
    }

    frame->header_complete = TRUE;

    /*
     *  Early frame-level checks, before payload allocation.
     */

    /* Per MQTT spec §3.12/3.13: PINGREQ and PINGRESP remaining length MUST be 0 */
    if(frame->command == CMD_PINGREQ || frame->command == CMD_PINGRESP) {
        if(frame->frame_length != 0) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "PING remaining length must be 0",
                "command",      "%s", mqtt_command_string(frame->command),
                "frame_length", "%d", (int)frame->frame_length,
                "peername",     "%s", peer_of(gobj),
                NULL
            );
            return -1;
        }
    }

    /*
     *  Payload is mandatory for every command except the zero-length-allowed
     *  ones below. A zero remaining-length otherwise means frame_completed()
     *  leaves gbuf == NULL and hands it to a handler that dereferences it
     *  (remote DoS). MQTT5 permits a zero-length DISCONNECT (normal
     *  disconnection) and AUTH; PINGREQ/PINGRESP were validated to 0 above.
     */
    if(frame->frame_length == 0
        && frame->command != CMD_DISCONNECT
        && frame->command != CMD_AUTH
        && frame->command != CMD_PINGREQ
        && frame->command != CMD_PINGRESP
    ) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt malformed packet, payload required",
            "command",      "%s", mqtt_command_string(frame->command),
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        return -1;
    }

    /*
     *  Reject incoming packets that exceed the configured max_packet_size
     *  before allocating the payload buffer (early DoS protection).
     *  v3.1.x clients have not been notified of the limit, but we still enforce it.
     *  With no limit configured it is the biggest memory block of the yuno: up to
     *  7.44.5 the buffer was asked for, and the 5 bytes of a header that announced
     *  more cost three ERRORs, two with a stack.
     */
    {
        // The whole packet, as the limit is announced: fixed header + Remaining Length field + rl
        uint64_t packet_length = 1 + (uint64_t)packet__varint_bytes((uint32_t)frame->frame_length) +
            (uint64_t)frame->frame_length;
        uint64_t limit = (uint64_t)gbmem_get_maximum_block() - 1;
        if(priv->max_packet_size > 0) {     // the client's too: up to 7.30.26 only the server's
            limit = MIN(limit, (uint64_t)priv->max_packet_size);
        }
        if(packet_length > limit) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "Incoming packet exceeds max_packet_size",
                "command",      "%s", mqtt_command_string(frame->command),
                "frame_length", "%d", (int)frame->frame_length,
                "packet_length","%lu", (unsigned long)packet_length,
                "max_packet_size", "%d", priv->max_packet_size,
                "limit",        "%lu", (unsigned long)limit,
                "peername",     "%s", peer_of(gobj),
                NULL
            );
            return FRAMEHEAD_PACKET_TOO_LARGE;
        }
    }

    return total_consumed;
}

/***************************************************************************
 *  Dump a malformed frame of the peer, length-capped. The credentials are
 *  never dumped: a CONNECT carries them in its properties (Authentication
 *  Data) and in its payload (the password), so of a CONNECT only what
 *  comes before them is dumped -- the protocol name, level, flags and keep
 *  alive --, and of an AUTH (all Authentication Data) only its reason code.
 ***************************************************************************/
PRIVATE void dump_malformed_frame(hgobj gobj, mqtt_message_t command, gbuffer_t *gbuf)
{
    const uint8_t *p = gbuffer_head_pointer(gbuf);
    size_t total = gbuffer_totalbytes(gbuf);
    size_t len = total;

    if(command == CMD_CONNECT) {
        size_t head = 2 + 1 + 1 + 2;    // protocol name length, level, flags, keep alive
        if(total >= 2) {
            size_t name_len = ((size_t)p[0] << 8) | p[1];
            head += MIN(name_len, 6);   // "MQTT", "MQIsdp": a longer one is not read further
        }
        len = MIN(total, head);
    } else if(command == CMD_AUTH) {
        len = MIN(total, 1);
    }

    gobj_trace_dump(gobj, (const char *)p, MIN(len, MAX_LOG_DUMP_SIZE),
        "MQTT malformed packet: %s%s",
        mqtt_command_string(command),
        (len < total)? " (credentials not dumped)" : ""
    );
}

/***************************************************************************
 *  Server: the peer does not read its answers: dropped now, with ONE
 *  WARNING. What waits is discarded (a DISCONNECT would wait behind it),
 *  and the rest of the read is not processed. No timeout_close: its
 *  EV_TIMEOUT said the drop again ("Timeout waiting mqtt disconnected")
 *  and sent a second EV_DROP; the stop of the transport is bounded by its
 *  own timeout_stop_tx (a peer whose socket does not take the write in
 *  flight: the C_TCP says its abort), and its EV_DISCONNECTED ends the
 *  connection here.
 ***************************************************************************/
PRIVATE void drop_peer_not_reading(hgobj gobj, json_int_t unwritten)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_log_warning(gobj, 0,
        "function",             "%s", __FUNCTION__,
        "msgset",               "%s", MSGSET_MQTT,
        "msg",                  "%s", "Mqtt: the peer does not read its answers, connection dropped",
        "client_id",            "%s", SAFE_PRINT(priv->client_id),
        "peername",             "%s", peer_of(gobj),
        "unwritten_packets",    "%ld", (long)unwritten,
        "answer_bytes",         "%ld", (long)priv->answers_since_check,
        "max_unwritten_bytes",  "%ld", (long)priv->max_unwritten_bytes,
        NULL
    );

    release_held_read(gobj);
    gobj_change_state(gobj, ST_DISCONNECTED);
    clear_timeout(priv->gobj_timer_periodic);
    clear_timeout(priv->gobj_timer);
    priv->drop_after_tx = FALSE;
    send_drop(gobj, MQTT_RC_QUOTA_EXCEEDED);
}

/***************************************************************************
 *  Server: whether the peer may be read on. Each packet it sends can
 *  queue an answer in the transport (a PINGRESP of 2 bytes costs about 340
 *  of memory, a SUBACK of a SUBSCRIBE of 16000 filters 16 KB), and a read
 *  of 4 KB answers 2048 PINGREQ while the C_TCP writes one packet per turn
 *  of the loop. Up to 7.30.26 any peer (an anonymous device of a gate too)
 *  grew the process by about 400 MB per 2 MB of PINGREQ until it died,
 *  even reading.
 *
 *  send_packet() counts what is handed to the transport since the send
 *  queue was last empty (EV_TX_READY): every packet, and the memory of the
 *  answers (all but PUBLISH: what a broker forwards to a subscriber is not
 *  an answer, and its queue is not bounded here). Past max_unwritten_bytes
 *  the reading is PAUSED (answer 1): the caller keeps the rest of the read
 *  (hold_rest_of_read()), the C_TCP reads nothing more (rx_paused), and
 *  the EV_TX_READY of the queue written resumes it (ac_rx_resume()). So a
 *  peer that reads is slowed to what it takes, however much it pipelines,
 *  and never dropped; one that takes nothing during timeout_close is
 *  dropped (ac_timeout_waiting_frame_header()). The answers waiting are
 *  about the bound, plus the rest of one read held.
 *
 *  The queue (cur_tx_queue, FIFO, fed only by this protocol) holding more
 *  than what was handed since the last empty queue means that one was
 *  never said: a transport that publishes no EV_TX_READY. Then the pause
 *  could never end: the peer is dropped now (answer -1). The cost on each
 *  packet is a counter.
 ***************************************************************************/
PRIVATE int answers_check(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->max_unwritten_bytes <= 0 ||
            priv->answers_since_check <= priv->max_unwritten_bytes) {
        return 0;
    }

    hgobj bottom = gobj_bottom_gobj(gobj);
    if(!bottom || !gobj_has_attr(bottom, "cur_tx_queue") || !gobj_has_attr(bottom, "rx_paused")) {
        priv->tx_since_check = 0;       // a transport with no send queue to read: no bound
        priv->answers_since_check = 0;
        return 0;
    }
    json_int_t unwritten = gobj_read_integer_attr(bottom, "cur_tx_queue");
    if(unwritten > priv->tx_since_check) {
        drop_peer_not_reading(gobj, unwritten);
        return -1;
    }

    priv->rx_hold = TRUE;
    priv->rx_hold_queue = unwritten;
    priv->rx_hold_tx = priv->tx_since_check;
    return 1;
}

/***************************************************************************
 *  Server: the reading was paused by answers_check() after the frame just
 *  completed: keep the rest of this read, read nothing more, and wait for
 *  the answers to be written (EV_TX_READY), timeout_close at most between
 *  two looks. The rest is COPIED: the C_TCP clears its read buffer when
 *  the publication of the read returns. kw is owned, and released.
 ***************************************************************************/
PRIVATE void hold_rest_of_read(hgobj gobj, json_t *kw)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    gbuffer_t *gbuf = (gbuffer_t *)(uintptr_t)kw_get_int(gobj, kw, "gbuffer", 0, 0);

    size_t left = gbuf? gbuffer_leftbytes(gbuf) : 0;
    if(left > 0) {
        gbuffer_t *rest = gbuffer_create(left, left);
        if(!rest) {
            // Error already logged
            KW_DECREF(kw)
            drop_peer_not_reading(gobj, gobj_read_integer_attr(gobj_bottom_gobj(gobj), "cur_tx_queue"));
            return;
        }
        gbuffer_append(rest, gbuffer_cur_rd_pointer(gbuf), left);
        priv->kw_rx_held = json_pack("{s:I}", "gbuffer", (json_int_t)(uintptr_t)rest);
    }
    KW_DECREF(kw)

    gobj_write_bool_attr(gobj_bottom_gobj(gobj), "rx_paused", TRUE);
    set_timeout(priv->gobj_timer, priv->timeout_close);
}

/***************************************************************************
 *  Server: a read that comes while the reading is paused (the read in
 *  flight when it was paused; a TLS read can publish several records): it
 *  goes behind the rest held. kw is owned, and released.
 ***************************************************************************/
PRIVATE void append_to_held_read(hgobj gobj, json_t *kw)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    gbuffer_t *gbuf = (gbuffer_t *)(uintptr_t)kw_get_int(gobj, kw, "gbuffer", 0, 0);

    size_t len = gbuf? gbuffer_leftbytes(gbuf) : 0;
    if(len > 0) {
        gbuffer_t *held = priv->kw_rx_held?
            (gbuffer_t *)(uintptr_t)kw_get_int(gobj, priv->kw_rx_held, "gbuffer", 0, KW_REQUIRED) : NULL;
        size_t held_len = held? gbuffer_leftbytes(held) : 0;
        gbuffer_t *rest = gbuffer_create(held_len + len, held_len + len);
        if(!rest) {
            // Error already logged
            KW_DECREF(kw)
            drop_peer_not_reading(gobj, gobj_read_integer_attr(gobj_bottom_gobj(gobj), "cur_tx_queue"));
            return;
        }
        if(held_len > 0) {
            gbuffer_append(rest, gbuffer_cur_rd_pointer(held), held_len);
        }
        gbuffer_append(rest, gbuffer_cur_rd_pointer(gbuf), len);
        KW_DECREF(priv->kw_rx_held)
        priv->kw_rx_held = json_pack("{s:I}", "gbuffer", (json_int_t)(uintptr_t)rest);
    }
    KW_DECREF(kw)
}

/***************************************************************************
 *  Server: the end of a pause of the reading, whatever ends it (the
 *  answers written, the drop, the end of the connection): the rest held is
 *  released. The reading of the transport is resumed by the caller that
 *  goes on reading, or by the end of the connection (ac_disconnected())
 ***************************************************************************/
PRIVATE void release_held_read(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->rx_hold = FALSE;
    KW_DECREF(priv->kw_rx_held)
}

/***************************************************************************
 *  Process the completed frame
 ***************************************************************************/
PRIVATE int frame_completed(hgobj gobj, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    FRAME_HEAD *frame = &priv->frame_head;
    gbuffer_t *gbuf = 0;

    if(frame->frame_length) {
        gbuf = istream_pop_gbuffer(priv->istream_payload);
        istream_destroy(priv->istream_payload);
        priv->istream_payload = 0;
    }

    /*
     *  Server: reset keepalive timer on every received packet from client
     *  Per MQTT spec, the server must track all Control Packets, not just PINGREQ
     */
    if(priv->iamServer) {
        if(priv->keepalive > 0) {
            priv->timer_ping = start_sectimer((priv->keepalive * 3) / 2);
        }
    }

    if(gobj_trace_level(gobj) & SHOW_DECODE) {
        trace_msg0("👈👈rx COMMAND COMPLETED '%s' (%d)",
            mqtt_command_string(frame->command),
            (int)frame->command
        );
    }

    int ret = 0;

    switch(frame->command) {
        case CMD_PINGREQ:       // Only Server (bridge: _c variant needed)
            ret = handle__pingreq_s(gobj);
            break;
        case CMD_PINGRESP:      // Only Client (bridge: _s variant needed)
            ret = handle__pingresp_c(gobj);
            break;

        /*
         *  Only Server
         */
        case CMD_CONNECT:       // Only Server
            if(!priv->iamServer) {
                ret = MQTT_ERR_PROTOCOL;
                break;
            }
            ret = handle__connect(gobj, gbuf, src);
            break;

        case CMD_CONNACK:       // NOT common to server(bridge)/client
            if(priv->iamServer) {
                // Bridge not implemented
                ret = MQTT_ERR_PROTOCOL;
                break;
            } else {
                ret = handle__connack(gobj, gbuf);
            }
            break;

        case CMD_DISCONNECT:    // NOT common to server/client
            if(priv->iamServer) {
                ret = handle__disconnect_s(gobj, gbuf);
            } else {
                ret = handle__disconnect_c(gobj, gbuf);
            }
            break;

        // case CMD_AUTH:          // NOT common to server/client TODO Auth
        //     if(priv->iamServer) {
        //         ret = handle__auth_s(gobj, gbuf);
        //     } else {
        //         ret = handle__auth_c(gobj, gbuf);
        //     }
        //     break;

        case CMD_PUBLISH:       // NOT common to server/client
            if(priv->iamServer) {
                ret = handle__publish_s(gobj, gbuf);
            } else {
                ret = handle__publish_c(gobj, gbuf);
            }
            break;

        case CMD_PUBACK:        // common to server/client
            ret = handle__pubackcomp(gobj, gbuf, CMD_PUBACK);
            break;
        case CMD_PUBCOMP:       // common to server/client
            ret = handle__pubackcomp(gobj, gbuf, CMD_PUBCOMP);
            break;
        case CMD_PUBREC:        // common to server/client
            ret = handle__pubrec(gobj, gbuf);
            break;
        case CMD_PUBREL:        // common to server/client
            ret = handle__pubrel(gobj, gbuf);
            break;

        case CMD_SUBSCRIBE:     // Only Server
            if(!priv->iamServer) {
                ret = MQTT_ERR_PROTOCOL;
                break;
            }
            ret = handle__subscribe(gobj, gbuf);
            break;
        case CMD_SUBACK:        // common to server(bridge)/client
            if(priv->iamServer) {
                // Bridge not implemented
                ret = MQTT_ERR_PROTOCOL;
                break;
            }
            ret = handle__suback(gobj, gbuf);
            break;

        case CMD_UNSUBSCRIBE:   // Only Server
            if(!priv->iamServer) {
                ret = MQTT_ERR_PROTOCOL;
                break;
            }
            ret  = handle__unsubscribe(gobj, gbuf);
            break;

        case CMD_UNSUBACK:      // common to server(bridge)/client
            if(priv->iamServer) {
                // Bridge not implemented
                ret = MQTT_ERR_PROTOCOL;
                break;
            }
            ret = handle__unsuback(gobj, gbuf);
            break;

        case CMD_RESERVED:
        default:
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "Command unknown or not implemented",
                "command",      "%s", mqtt_command_string(frame->command),
                "peername",     "%s", peer_of(gobj),
                NULL
            );
            ret = MQTT_ERR_PROTOCOL;
            break;
    }

    if(ret < 0 && ret != MQTT_ERR_CONN_REFUSED && gbuf) {
        /*
         *  A CONNECT refused by policy (its CONNACK says why) is not
         *  malformed: up to 7.30.26 it was dumped as such
         */
        dump_malformed_frame(gobj, frame->command, gbuf);
    }

    GBUFFER_DECREF(gbuf);

    if(frame->command != CMD_CONNECT && priv->protocol_version == mqtt_p_mqtt5) {
        if(ret == MQTT_ERR_PROTOCOL || ret == MQTT_ERR_DUPLICATE_PROPERTY) {
            send__disconnect(gobj, MQTT_RC_PROTOCOL_ERROR, NULL);
        } else if(ret == MQTT_ERR_MALFORMED_PACKET) {
            send__disconnect(gobj, MQTT_RC_MALFORMED_PACKET, NULL);
        } else if(ret == MQTT_ERR_QOS_NOT_SUPPORTED) {
            send__disconnect(gobj, MQTT_RC_QOS_NOT_SUPPORTED, NULL);
        } else if(ret == MQTT_ERR_RETAIN_NOT_SUPPORTED) {
            send__disconnect(gobj, MQTT_RC_RETAIN_NOT_SUPPORTED, NULL);
        } else if(ret == MQTT_ERR_TOPIC_ALIAS_INVALID) {
            send__disconnect(gobj, MQTT_RC_TOPIC_ALIAS_INVALID, NULL);
        } else if(ret == MQTT_ERR_UNKNOWN || ret == MQTT_ERR_NOMEM) {
            send__disconnect(gobj, MQTT_RC_UNSPECIFIED, NULL);
        } else if(ret<0 && ret != MQTT_ERR_CONN_REFUSED) {
            // A broker that refused the CONNECT closes; the client sends it nothing
            send__disconnect(gobj, MQTT_RC_PROTOCOL_ERROR, NULL);
        }
    }

    if(ret >= 0 && priv->iamServer && !gobj_in_this_state(gobj, ST_DISCONNECTED)) {
        if(answers_check(gobj) < 0) {
            return MQTT_ERR_UNKNOWN;    // dropped, said: nothing more of the read is processed
        }
        // a pause (rx_hold): the caller keeps the rest of the read
    }

    if(gobj_is_running(gobj) && !gobj_in_this_state(gobj, ST_DISCONNECTED)) {
        start_wait_frame_header(gobj);
    }

    return ret;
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

    priv->send_disconnect = FALSE;
    priv->tx_pending = FALSE;
    priv->drop_after_tx = FALSE;
    priv->tx_since_check = 0;
    priv->answers_since_check = 0;
    priv->tx_bytes_since_empty = 0;
    release_held_read(gobj);
    GBUFFER_DECREF(priv->gbuf_will_payload);
    JSON_DECREF(priv->jn_will_properties)
    priv->jn_alias_list = json_object();
    JSON_DECREF(priv->jn_outgoing_alias_map)
    priv->jn_outgoing_alias_map = json_object();
    priv->client_topic_alias_max = 0;
    priv->server_topic_alias_max = 0;
    priv->next_outgoing_alias = 1;

    start_wait_handshake(gobj); // include the start of the timeout of handshake

    if(priv->iamServer) {
        /*
         * wait the request
         */
    } else {
        /*
         * We are client
         * send the request
         */
        json_t *outgoing_properties;
        const char *mqtt_connect_props_str = gobj_read_str_attr(gobj, "mqtt_connect_properties");
        if(!empty_string(mqtt_connect_props_str)) {
            json_error_t jerror;
            outgoing_properties = json_loads(mqtt_connect_props_str, 0, &jerror);
            if(!outgoing_properties || !json_is_object(outgoing_properties)) {
                char error_shown[JSON_ERROR_TEXT_LENGTH];
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_MQTT,
                    "msg",          "%s", "Invalid mqtt_connect_properties JSON, ignoring",
                    "error",        "%s", outgoing_properties? "not a json object":
                        json_error_for_log(&jerror, error_shown, sizeof(error_shown)),
                    "position",     "%d", outgoing_properties? 0: jerror.position,
                    NULL
                );
                JSON_DECREF(outgoing_properties);
                outgoing_properties = json_object();
            }
        } else {
            outgoing_properties = json_object();
        }
        send__connect(
            gobj,
            outgoing_properties // outgoing_properties
        );
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_disconnected(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->istream_payload) {
        istream_destroy(priv->istream_payload);
        priv->istream_payload = 0;
    }

    /*
     *  A read paused by the answers: released, and the transport not left
     *  paused for its next connection (a C_TCP of a C_TCP_S is reused)
     */
    release_held_read(gobj);
    if(src && gobj_has_attr(src, "rx_paused") && gobj_read_bool_attr(src, "rx_paused")) {
        gobj_write_bool_attr(src, "rx_paused", FALSE);
    }

    /*----------------*
     *  Close queues
     *----------------*/
    /*
     *  By the queues open, not by tranger_queues: a broker that stops takes
     *  the timeranger back (tranger_queues NULL) while a connection still
     *  closes (a peer that does not take its data). Its queues are freed
     *  then, and their topics stay in the store, as after a crash: the
     *  broker deletes those of a session not kept at its next CONNECT. Up
     *  to 7.30.26 they leaked ("system memory not free" at the end)
     */
    if(priv->trq_in_msgs || priv->trq_out_msgs) {
        close_queues(gobj, session_ends_with_connection(gobj));
    }
    priv->queues_deferred = FALSE;

    GBUFFER_DECREF(priv->gbuf_will_payload);
    JSON_DECREF(priv->jn_will_properties)

    clear_timeout(priv->gobj_timer);
    clear_timeout(priv->gobj_timer_periodic);
    priv->timer_ping = 0;
    priv->timer_check_ping = 0;

    if(priv->inform_on_close) {
        priv->inform_on_close = FALSE;

        const char *peername;
        if(gobj_has_bottom_attr(src, "peername")) {
            peername = gobj_read_str_attr(src, "peername");
        } else {
            peername = kw_get_str(gobj, kw, "peername", "", 0);
        }

        json_t *kw2 = json_pack("{s:s, s:s, s:s, s:s}",
            "username", gobj_read_str_attr(gobj, "__username__"),
            "client_id", gobj_read_str_attr(gobj, "client_id"),
            "session_id", gobj_read_str_attr(gobj, "__session_id__"),
            "peername", peername
        );

        gobj_publish_event( // To broker and client user?
            gobj,
            EV_ON_CLOSE,
            kw2
        );
    }

    if(gobj_is_volatil(src)) {
        gobj_set_bottom_gobj(gobj, 0);
    }

    JSON_DECREF(priv->jn_alias_list)
    JSON_DECREF(priv->jn_outgoing_alias_map)
    JSON_DECREF(priv->jn_subscriptions)
    JSON_DECREF(priv->jn_qos2_in_mids)
    dl_flush(&priv->dl_waiting_acks, gbmem_free);   // their client sends those messages again
    priv->subscriptions_capped = FALSE;
    priv->filters_capped = FALSE;
    priv->unknown_ack_said = FALSE;
    priv->mid_in_use_said = FALSE;
    priv->disconnect_received = FALSE;
    priv->send_closing_said = FALSE;
    priv->too_large_said = FALSE;
    priv->oversize_said = FALSE;
    priv->msgs_dropped_oversize = 0;
    priv->acl_skipped_said = FALSE;
    if(priv->msgs_lost_qos0 > 1) {
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt: connection closed, QoS 0 PUBLISH not taken by the upper level were lost",
            "client_id",    "%s", SAFE_PRINT(priv->client_id),
            "lost",         "%ld", (long)priv->msgs_lost_qos0,
            NULL
        );
    }
    priv->msgs_lost_qos0 = 0;
    priv->tx_pending = FALSE;
    priv->drop_after_tx = FALSE;
    priv->tx_since_check = 0;
    priv->answers_since_check = 0;
    if(priv->out_queue_full) {
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt: connection closed with the queue of the client full, messages were dropped",
            "client_id",    "%s", SAFE_PRINT(priv->client_id),
            "dropped",      "%ld", (long)priv->out_queue_dropped,
            NULL
        );
    }
    priv->out_queue_full = FALSE;
    priv->out_queue_dropped = 0;
    priv->msgs_dropped_queue_full = 0;
    if(priv->qos0_dropping) {
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt: connection closed with a client that did not read, QoS 0 messages were dropped",
            "client_id",    "%s", SAFE_PRINT(priv->client_id),
            "dropped",      "%ld", (long)priv->qos0_dropped,
            NULL
        );
    }
    priv->qos0_dropping = FALSE;
    priv->qos0_dropped = 0;
    priv->msgs_dropped_qos0 = 0;
    priv->tx_bytes_since_empty = 0;
    gobj_reset_volatil_attrs(gobj);
    restore_client_attributes(gobj);

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Too much time waiting disconnected
 ***************************************************************************/
PRIVATE int ac_timeout_waiting_disconnected(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    gobj_log_warning(gobj, 0,
        "msgset",       "%s", MSGSET_MQTT,
        "msg",          "%s", "Timeout waiting mqtt disconnected",
        "peername",     "%s", peer_of(gobj),
        NULL
    );

    gobj_send_event(gobj_bottom_gobj(gobj), EV_DROP, 0, gobj);
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Process the handshake.
 ***************************************************************************/
PRIVATE int ac_process_handshake(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    gbuffer_t *gbuf = (gbuffer_t *)(uintptr_t)kw_get_int(gobj, kw, "gbuffer", 0, FALSE);
    FRAME_HEAD *frame = &priv->frame_head;
    istream_h istream = priv->istream_frame;

    if(priv->iamServer) {
        gbuffer_set_secret(gbuf, TRUE);     // a CONNECT carries a password
    }

    if(gobj_trace_level(gobj) & TRAFFIC) {
        gobj_trace_dump_gbuf(gobj, gbuf, "HANDSHAKE %s <== %s",
            gobj_short_name(gobj),
            gobj_short_name(src)
        );
    }

    while(gbuffer_leftbytes(gbuf)) {
        size_t ln = gbuffer_leftbytes(gbuf);
        char *bf = gbuffer_cur_rd_pointer(gbuf);
        int n = framehead_consume(gobj, frame, istream, bf, ln);
        if (n <= 0) {
            // Error already logged
            ws_close(gobj, (n == FRAMEHEAD_PACKET_TOO_LARGE)?
                MQTT_RC_PACKET_TOO_LARGE : MQTT_RC_PROTOCOL_ERROR
            );
            break;
        } else if (n > 0) {
            gbuffer_get(gbuf, n);  // take out the bytes consumed
        }

        if(frame->header_complete) {
            if(gobj_trace_level(gobj) & SHOW_DECODE) {
                trace_msg0("👈👈rx COMMAND HANDSHAKE '%s' (%d)",
                    mqtt_command_string(frame->command),
                    (int)frame->command
                );
            }

            if(priv->iamServer) {
                if(frame->command != CMD_CONNECT) {
                    gobj_log_warning(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_MQTT,
                        "msg",          "%s", "mqtt server: first command MUST be CONNECT",
                        "command",      "%s", mqtt_command_string(frame->command),
                        "peername",     "%s", peer_of(gobj),
                        NULL
                    );
                    gbuffer_set_secret(gbuf, FALSE);    // no CONNECT in it
                    gobj_trace_dump_full_gbuf(gobj, gbuf, "HANDSHAKE %s <== %s",
                        gobj_short_name(gobj),
                        gobj_short_name(src)
                    );
                    ws_close(gobj, MQTT_RC_PROTOCOL_ERROR);
                    break;
                }
            } else {
                if(frame->command != CMD_CONNACK) {
                    gobj_log_warning(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_MQTT,
                        "msg",          "%s", "mqtt client: first command MUST be CMD_CONNACK",
                        "command",      "%s", mqtt_command_string(frame->command),
                        "peername",     "%s", peer_of(gobj),
                        NULL
                    );
                    gobj_trace_dump_full_gbuf(gobj, gbuf, "HANDSHAKE %s <== %s",
                        gobj_short_name(gobj),
                        gobj_short_name(src)
                    );
                    ws_close(gobj, MQTT_RC_PROTOCOL_ERROR);
                    break;
                }
            }

            if(frame->frame_length) {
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
                 *  A CONNECT comes from a peer not yet authenticated, and its buffer is
                 *  allocated now, at its header: bounded always, whatever max_packet_size
                 *  allows the packets of a session (a smaller max_packet_size was applied
                 *  by framehead_consume()). Up to 7.31.1 the bound was 1000 bytes, which
                 *  refused an MQTT 5 CONNECT with properties or a token as password
                 */
                if(frame->frame_length > MAX_CONNECT_SIZE) {
                    gobj_log_warning(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_MQTT,
                        "msg",          "%s", "CONNECT command too large",
                        "frame_length", "%d", (int)frame->frame_length,
                        "max_connect_size", "%d", (int)MAX_CONNECT_SIZE,
                        "peername",     "%s", peer_of(gobj),
                        NULL
                    );
                    ws_close(gobj, MQTT_RC_PROTOCOL_ERROR);
                    break;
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
                    ws_close(gobj, MQTT_RC_PROTOCOL_ERROR);
                    break;
                }
                priv->istream_payload = istream_create(
                    gobj,
                    frame_length,
                    frame_length
                );
                if(!priv->istream_payload) {
                    gobj_log_error(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_MEMORY,
                        "msg",          "%s", "no memory for istream_payload",
                        "frame_length", "%d", frame_length,
                        NULL
                    );
                    ws_close(gobj, MQTT_RC_PROTOCOL_ERROR);
                    break;
                }
                istream_read_until_num_bytes(priv->istream_payload, frame_length, 0);

                gobj_change_state(gobj, ST_WAIT_PAYLOAD);
                if(gbuffer_leftbytes(gbuf) < frame_length) {
                    /*
                     *  Armed only when the read does not hold the whole
                     *  packet. The action of the payload runs now: it
                     *  stops the timer first, and arms it itself while
                     *  bytes are missing (a C_TIMER armed and stopped
                     *  for each packet was 18% of an MQTT publication)
                     */
                    set_timeout(priv->gobj_timer, priv->timeout_payload);
                }

                return gobj_send_event(gobj, EV_RX_DATA, kw, gobj);

            } else {
                if(frame_completed(gobj, src)<0) {
                    //priv->send__disconnect = TRUE;
                    ws_close(gobj, MQTT_RC_PROTOCOL_ERROR);
                    break;
                }
                if(priv->rx_hold) {
                    hold_rest_of_read(gobj, kw);    // paused: the rest waits for the answers
                    return 0;
                }
            }
        }
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Too much time waiting handshake
 ***************************************************************************/
PRIVATE int ac_timeout_wait_handshake(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_MQTT,
        "msg",          "%s", "Timeout waiting mqtt HANDSHAKE data",
        "peername",     "%s", peer_of(gobj),
        NULL
    );
    ws_close(gobj, MQTT_RC_PROTOCOL_ERROR);

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Does a read have a packet that carries a secret, a CONNECT (its password)
 *  or an AUTH (its data)? `skip` are the bytes of the packet half read. With
 *  a header half read the answer is TRUE. Only for the traces.
 ***************************************************************************/
PRIVATE BOOL read_has_a_secret(hgobj gobj, gbuffer_t *gbuf, size_t skip)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    const uint8_t *p = (const uint8_t *)gbuffer_cur_rd_pointer(gbuf);
    size_t left = gbuffer_leftbytes(gbuf);

    if(skip == 0 && (priv->frame_head.busy || istream_length(priv->istream_frame) > 0)) {
        return TRUE;
    }
    while(skip < left) {
        p += skip;
        left -= skip;
        uint8_t command = p[0] & 0xF0;
        if(command == CMD_CONNECT || command == CMD_AUTH) {
            return TRUE;
        }
        size_t length = 0;
        size_t head = 1;
        for(int shift = 0; head < left && shift < 28; shift += 7) {
            uint8_t byte = p[head++];
            length += (size_t)(byte & 0x7F) << shift;
            if(!(byte & 0x80)) {
                break;
            }
        }
        skip = head + length;
    }
    return FALSE;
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

    if(priv->disconnect_received) {
        KW_DECREF(kw)   // bytes after the client's DISCONNECT: not read
        return 0;
    }
    if(priv->rx_hold) {
        append_to_held_read(gobj, kw);  // the reading is paused: kept, in order
        return 0;
    }

    clear_timeout(priv->gobj_timer);

    if(gobj_trace_level(gobj) & TRAFFIC) {
        if(read_has_a_secret(gobj, gbuf, 0)) {
            gbuffer_set_secret(gbuf, TRUE);
        }
        gobj_trace_dump_gbuf(gobj, gbuf, "HEADER %s <== %s",
            gobj_short_name(gobj),
            gobj_short_name(src)
        );
    }

    while(gbuffer_leftbytes(gbuf) && !priv->disconnect_received) {
        size_t ln = gbuffer_leftbytes(gbuf);
        char *bf = gbuffer_cur_rd_pointer(gbuf);
        int n = framehead_consume(gobj, frame, istream, bf, ln);
        if (n <= 0) {
            // Error already logged
            ws_close(gobj, (n == FRAMEHEAD_PACKET_TOO_LARGE)?
                MQTT_RC_PACKET_TOO_LARGE : MQTT_RC_PROTOCOL_ERROR
            );
            break;
        } else if (n > 0) {
            gbuffer_get(gbuf, n);  // take out the bytes consumed
        }

        if(frame->header_complete) {
            if(gobj_trace_level(gobj) & SHOW_DECODE) {
                trace_msg0("👈👈rx COMMAND HEADER '%s' (%d)",
                    mqtt_command_string(frame->command),
                    (int)frame->command
                );
            }
            if(frame->frame_length) {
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
                    ws_close(gobj, MQTT_RC_PROTOCOL_ERROR);
                    break;
                }
                priv->istream_payload = istream_create(
                    gobj,
                    frame_length,
                    frame_length
                );
                if(!priv->istream_payload) {
                    gobj_log_error(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_MEMORY,
                        "msg",          "%s", "no memory for istream_payload",
                        "frame_length", "%d", frame_length,
                        NULL
                    );
                    ws_close(gobj, MQTT_RC_PROTOCOL_ERROR);
                    break;
                }
                istream_read_until_num_bytes(priv->istream_payload, frame_length, 0);

                gobj_change_state(gobj, ST_WAIT_PAYLOAD);
                if(gbuffer_leftbytes(gbuf) < frame_length) {
                    /*
                     *  Armed only when the read does not hold the whole
                     *  packet. The action of the payload runs now: it
                     *  stops the timer first, and arms it itself while
                     *  bytes are missing (a C_TIMER armed and stopped
                     *  for each packet was 18% of an MQTT publication)
                     */
                    set_timeout(priv->gobj_timer, priv->timeout_payload);
                }

                return gobj_send_event(gobj, EV_RX_DATA, kw, gobj);

            } else {
                if(frame_completed(gobj, src)<0) {
                    //priv->send__disconnect = TRUE;
                    ws_close(gobj, MQTT_RC_PROTOCOL_ERROR);
                    break;
                }
                if(priv->rx_hold) {
                    hold_rest_of_read(gobj, kw);    // paused: the rest waits for the answers
                    return 0;
                }
            }
        }
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_timeout_waiting_frame_header(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->disconnect_received) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Client did not close after its DISCONNECT, closed by the server",
            "client_id",    "%s", SAFE_PRINT(priv->client_id),
            "timeout_close","%d", (int)priv->timeout_close,
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        gobj_write_bool_attr(gobj, "send_disconnect", FALSE);   // the client said goodbye
        ws_close(gobj, MQTT_RC_SUCCESS);
        KW_DECREF(kw)
        return 0;
    }

    // We wait forever, if it has done the login.
    if(priv->rx_hold) {
        /*
         *  The reading paused, for timeout_close: the queue empty (no
         *  EV_TX_READY came for it) resumes it; something written since the
         *  last look waits one more; nothing written, the peer does not
         *  read: dropped
         */
        hgobj bottom = gobj_bottom_gobj(gobj);
        json_int_t unwritten = gobj_read_integer_attr(bottom, "cur_tx_queue");
        json_int_t written = priv->rx_hold_queue + (priv->tx_since_check - priv->rx_hold_tx) - unwritten;
        if(unwritten == 0) {
            resume_reading(gobj);
        } else if(written > 0) {
            priv->rx_hold_queue = unwritten;
            priv->rx_hold_tx = priv->tx_since_check;
            set_timeout(priv->gobj_timer, priv->timeout_close);
        } else {
            drop_peer_not_reading(gobj, unwritten);
        }
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Get payload data
 ***************************************************************************/
PRIVATE int ac_process_payload_data(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    gbuffer_t *gbuf = (gbuffer_t *)(uintptr_t)kw_get_int(gobj, kw, "gbuffer", 0, FALSE);

    clear_timeout(priv->gobj_timer);

    if(priv->frame_head.command == CMD_CONNECT || priv->frame_head.command == CMD_AUTH) {
        gbuffer_set_secret(gbuf, TRUE);     // a CONNECT carries a password, an AUTH its data
    }

    if(gobj_trace_level(gobj) & TRAFFIC_PAYLOAD) {
        size_t accumulated = istream_length(priv->istream_payload);
        if(read_has_a_secret(gobj, gbuf, priv->frame_head.frame_length - accumulated)) {
            gbuffer_set_secret(gbuf, TRUE);
        }
        gobj_trace_dump_gbuf(gobj, gbuf, "PAYLOAD %s <== %s (accumulated %lu)",
            gobj_short_name(gobj),
            gobj_short_name(src),
            (unsigned long)istream_length(priv->istream_payload)
        );
    }

    size_t bf_len = gbuffer_leftbytes(gbuf);
    char *bf = gbuffer_cur_rd_pointer(gbuf);

    size_t consumed = istream_consume(priv->istream_payload, bf, bf_len);
    if(consumed > 0) {
        gbuffer_get(gbuf, consumed);  // take out the bytes consumed
    }
    if(istream_is_completed(priv->istream_payload)) {
        int ret;
        if((ret=frame_completed(gobj, src))<0) {
            if(gobj_trace_level(gobj) & SHOW_DECODE) {
                trace_msg0("❌❌ Mqtt error: disconnecting: %s", priv->client_id);
                gobj_trace_dump_full_gbuf(gobj, gbuf, "Mqtt error: disconnecting");
            }
            ws_close(gobj, MQTT_RC_PROTOCOL_ERROR);
            KW_DECREF(kw)
            return -1;
        }
        if(priv->rx_hold) {
            hold_rest_of_read(gobj, kw);    // paused: the rest waits for the answers
            return 0;
        }
    } else {
        set_timeout(priv->gobj_timer, priv->timeout_payload);
    }

    if(gbuffer_leftbytes(gbuf)) {
        return gobj_send_event(gobj, EV_RX_DATA, kw, gobj);
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Too much time waiting payload data
 ***************************************************************************/
PRIVATE int ac_timeout_waiting_payload_data(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_MQTT,
        "msg",          "%s", "Timeout waiting mqtt PAYLOAD data",
        "username",     "%s", gobj_read_str_attr(gobj, "__username__"),
        "client_id",    "%s", gobj_read_str_attr(gobj, "client_id"),
        "session_id",   "%s", gobj_read_str_attr(gobj, "__session_id__"),
        "peername",     "%s", peer_of(gobj),
        NULL
    );
    ws_close(gobj, MQTT_RC_PROTOCOL_ERROR);

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  From broker, send message (publish) to client
 ***************************************************************************/
PRIVATE int ac_send_message(hgobj gobj, gobj_event_t event, json_t *kw_mqtt_msg, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*
     *  Not a message: the upper level acknowledges one of this client
     *  (ack_by_upper_level). One that is not waiting was of a connection
     *  that ended: its client sends it again.
     */
    if(json_object_get(kw_mqtt_msg, "mqtt_ack")) {
        waiting_ack_t *waiting = find_waiting_ack(
            gobj, kw_get_int(gobj, kw_mqtt_msg, "mqtt_ack", 0, KW_REQUIRED)
        );
        if(waiting) {
            waiting->acked = TRUE;
            send_waiting_acks(gobj);
        }
        KW_DECREF(kw_mqtt_msg)
        return 0;
    }

    /*------------------------*
     *   Get info of message
     *------------------------*/
    const char *topic = kw_get_str(gobj, kw_mqtt_msg, "topic", "", KW_REQUIRED);
    size_t tlen = strlen(topic);
    BOOL topic_invalid = priv->iamServer?
        (mqtt_pub_topic_check2(topic, tlen) < 0) :
        (tlen == 0 || tlen > 65535 || strpbrk(topic, "+#"));
    if(topic_invalid) {
        /*
         *  A wildcard [MQTT-3.3.2-2] or an empty topic: not a topic a
         *  PUBLISH can carry. A server also refuses more than 200
         *  separators, its own limit (TOPIC_HIERARCHY_LIMIT, as
         *  Mosquitto's); a client does not: MQTT puts no limit on levels,
         *  and its broker decides. Up to 7.30.26 a wildcard was sent
         */
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt publish: topic invalid",
            "client_id",    "%s", SAFE_PRINT(priv->client_id),
            "topic",        "%s", topic,
            "src",          "%s", gobj_short_name(src),
            NULL
        );
        KW_DECREF(kw_mqtt_msg)
        return -1;
    }
    gbuffer_t *gbuf = (gbuffer_t *)(uintptr_t)kw_get_int(
        gobj, kw_mqtt_msg, "gbuffer", 0, KW_REQUIRED
    );
    if(gobj_trace_level(gobj) & TRAFFIC) {
        gobj_trace_dump_gbuf(gobj, gbuf, "%s, topic %s", gobj_short_name(gobj), topic);
    }
    uint8_t qos = (uint8_t)kw_get_int(gobj, kw_mqtt_msg, "qos", 0, KW_REQUIRED);
    BOOL retain = kw_get_bool(gobj, kw_mqtt_msg, "retain", 0, KW_REQUIRED);
    json_t *properties = kw_get_dict(gobj, kw_mqtt_msg, "properties", 0, 0);
    int expiry_interval = (int)kw_get_int(gobj, kw_mqtt_msg, "expiry_interval", 0, 0);

    if(qos > priv->max_qos) {
        qos = priv->max_qos;
    }
    if(qos > 0) {
        open_deferred_queues(gobj);
    }
    if(!priv->trq_out_msgs) {
        qos = 0;    // without queues a message to the client cannot wait for its ack
    }

    if(qos == 0) {
        if(priv->iamServer && !tx_ready_for_qos0(gobj, topic)) {
            // Said by tx_ready_for_qos0(): the client does not read
            KW_DECREF(kw_mqtt_msg)
            return 0;
        }
        uint16_t mid = mqtt_mid_generate(gobj);
        send__publish(
            gobj,
            mid,
            topic,
            gbuf,
            (uint8_t)qos,
            retain,
            FALSE,      // dup
            properties,
            expiry_interval
        );
    } else {
        uint16_t user_flag = mqtt_mo_broker | mqtt_md_out;
        if(qos == 1) {
            user_flag |= mqtt_m_qos1;
        } else if(qos == 2) {
            user_flag |= mqtt_m_qos2;
        }
        if(retain) {
            user_flag |= mqtt_m_retain;
        }

        if(priv->iamServer && !out_queue_ready(gobj, topic, qos)) {
            // Said by out_queue_ready(): the queue of the client is full
            KW_DECREF(kw_mqtt_msg)
            return 0;
        }

        kw_delete_metadata_keys(kw_mqtt_msg);  // don't save __temp__

        if(message__queue(
            gobj,
            kw_incref(kw_mqtt_msg), // owned
            mqtt_md_out,
            user_flag
        ) < 0) {
            // Error already logged
            KW_DECREF(kw_mqtt_msg)
            return -1;
        }
    }

    KW_DECREF(kw_mqtt_msg)
    return 0;
}

/***************************************************************************
 *  Entry of mqtt publishing for clients (mosquitto_publish_v5)
 ***************************************************************************/
PRIVATE int ac_mqtt_client_send_publish(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *topic = kw_get_str(gobj, kw, "topic", "", 0);
    int qos = (int)kw_get_int(gobj, kw, "qos", 0, 0);
    int expiry_interval = (int)kw_get_int(gobj, kw, "expiry_interval", 0, 0);
    BOOL retain = kw_get_bool(gobj, kw, "retain", 0, 0);
    json_t *properties = kw_get_dict(gobj, kw, "properties", 0, 0);
    gbuffer_t *gbuf_payload = (gbuffer_t *)(uintptr_t)kw_get_int(gobj, kw, "gbuffer", 0, 0);

    if(priv->iamServer) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt publish: not client",
            NULL
        );
        KW_DECREF(kw)
        return -1;
    }

    if(qos < 0 || qos > 2) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt publish: qos invalid",
            "qos",          "%d", qos,
            NULL
        );
        KW_DECREF(kw)
        return -1;
    }

    if(priv->protocol_version != mqtt_p_mqtt5 && json_size(properties)>0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt publish: properties not supported",
            NULL
        );
        KW_DECREF(kw)
        return -1;
    }

    if(qos > priv->max_qos) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt publish: qos not supported",
            "qos",          "%d", (int)qos,
            "max_qos",      "%d", (int)priv->max_qos,
            NULL
        );
        KW_DECREF(kw)
        return -1;
    }

    if(!priv->retain_available && retain) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt publish: retain not available",
            "peername",     "%s", peer_of(gobj),
            NULL
        );
        retain = FALSE;
    }

    if(json_size(properties)>0) {
        if(mqtt_property_check_all(gobj, CMD_PUBLISH, properties)<0) {
            // Error already logged
            KW_DECREF(kw)
            return -1;
        }
    }

    if(empty_string(topic)) {
        if(priv->protocol_version == mqtt_p_mqtt5) {
            json_t *prop_properties = kw_get_dict(gobj, kw, "properties", 0, 0);
            BOOL have_topic_alias = FALSE;
            if(prop_properties) {
                json_t *alias_prop = property_get_property(prop_properties, MQTT_PROP_TOPIC_ALIAS);
                have_topic_alias = (alias_prop != NULL);
            }
            if(have_topic_alias == FALSE) {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_MQTT,
                    "msg",          "%s", "Mqtt publish: topic name empty and no alias",
                    NULL
                );
                KW_DECREF(kw)
                return -1;
            }
        } else {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "Mqtt publish: topic name empty",
                NULL
            );
            KW_DECREF(kw)
            return -1;
        }
    } else {
        size_t tlen = strlen(topic);
        if(mqtt_validate_utf8(topic, (int)tlen)<0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "Mqtt publish: topic malformed utf8",
                NULL
            );
            KW_DECREF(kw)
            return -1;
        }
        if(tlen > 65535 || strpbrk(topic, "+#")) {
            /*
             *  A wildcard [MQTT-3.3.2-2], or too long for an MQTT string.
             *  Not the levels: a client leaves that limit to its broker
             */
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "Mqtt publish: topic invalid",
                "topic",        "%s", topic,
                NULL
            );
            KW_DECREF(kw)
            return -1;
        }
    }

    size_t payloadlen = gbuffer_leftbytes(gbuf_payload);
    if(payloadlen < 0 || payloadlen > (int)MQTT_MAX_PAYLOAD) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt publish: payload > MQTT_MAX_PAYLOAD",
            "topic",        "%s", topic,
            "payloadlen",   "%ld", (long)payloadlen,
            NULL
        );
        KW_DECREF(kw)
        return -1;
    }

    if(priv->maximum_packet_size > 0 && payloadlen > priv->maximum_packet_size) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt publish: message too large",
            "topic",        "%s", topic,
            "payloadlen",   "%d", (int)payloadlen,
            NULL
        );
        KW_DECREF(kw)
        return -1;
    }

    /*
     *  Create the MQTT message for client publishing message to broker
     */
    json_t *kw_mqtt_msg = new_mqtt_message( // client sending message to broker
        gobj,
        priv->client_id,
        topic,
        gbuffer_incref(gbuf_payload), // owned
        qos,
        0,
        retain,
        FALSE,      // dup,
        json_incref(properties), // owned: borrowed from kw
        expiry_interval,
        mqtt_time()
    );

    if(qos == 0) {
        int mid = mqtt_mid_generate(gobj);
        if(send__publish(
            gobj,
            mid,
            topic,
            gbuf_payload,
            (uint8_t)qos,
            retain,
            FALSE,          // dup
            properties,     // cmsg_props
            expiry_interval // expiry_interval
        )==0) {
            /*
             *  Callback to user
             *  Only inform the client the message has been sent once, qos 0
             */
            json_t *kw_publish = json_pack("{s:i, s:i}",
                "mid", (int)mid,
                "qos", qos
            );
            json_t *kw_iev = iev_create(
                gobj,
                EV_MQTT_PUBLISH,
                kw_publish // owned
            );

            gobj_publish_event( // To client user
                gobj,
                EV_ON_IEV_MESSAGE,
                kw_iev
            );
        }
    } else {

        uint16_t user_flag = mqtt_mo_client | mqtt_md_out;
        if(qos == 1) {
            user_flag |= mqtt_m_qos1;
        } else if(qos == 2) {
            user_flag |= mqtt_m_qos2;
        }
        if(retain) {
            user_flag |= mqtt_m_retain;
        }

        if(message__queue(
            gobj,
            kw_incref(kw_mqtt_msg),
            mqtt_md_out,
            user_flag
        ) < 0) {
            // Error already logged
            KW_DECREF(kw_mqtt_msg)
            KW_DECREF(kw)
            return -1;
        }
    }

    KW_DECREF(kw_mqtt_msg)
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Entry of mqtt subscribing for clients
 ***************************************************************************/
PRIVATE int ac_mqtt_client_send_subscribe(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    json_t *subs = kw_get_list(gobj, kw, "subs", 0, 0);
    int qos = (int)kw_get_int(gobj, kw, "qos", 0, 0);
    int options = (int)kw_get_int(gobj, kw, "options", 0, 0);
    json_t *properties = kw_get_dict(gobj, kw, "properties", 0, 0);

    if(priv->iamServer) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt publish: not client",
            NULL
        );
        KW_DECREF(kw)
        return -1;
    }

    if(!json_is_array(subs) || !json_size(subs)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt subscribe: subs must be a list of sub patterns",
            NULL
        );
        KW_DECREF(kw)
        return -1;
    }

    if(priv->protocol_version != mqtt_p_mqtt5 && json_size(properties)>0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt subscribe: properties not supported",
            NULL
        );
        KW_DECREF(kw)
        return -1;
    }
    if(qos < 0 || qos > 2) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt subscribe: qos invalid",
            "qos",          "%d", qos,
            NULL
        );
        KW_DECREF(kw)
        return -1;
    }
    if((options & 0x30) == 0x30 || (options & 0xC0) != 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt subscribe: options invalid",
            "options",      "%d", options,
            NULL
        );
        KW_DECREF(kw)
        return -1;
    }
    if(!priv->tranger_queues && qos > (int)priv->max_qos) {
        /*
         *  Without queues QoS 0 only: asked for more, a broker sends it, and
         *  a QoS 2 PUBLISH disconnects the client. Up to 7.30.26 the QoS of
         *  the user was asked
         */
        qos = (int)priv->max_qos;
    }

    if(json_size(properties)>0) {
        if(mqtt_property_check_all(gobj, CMD_SUBSCRIBE, properties)<0) {
            // Error already logged
            KW_DECREF(kw)
            return -1;
        }
    }

    uint32_t remaining_length = 0;
    int idx; json_t *jn_sub;
    json_array_foreach(subs, idx, jn_sub) {
        const char *sub = json_string_value(jn_sub);
        if(empty_string(sub)) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "Mqtt subscribe: subscription empty",
                "subs",         "%j", subs,
                NULL
            );
            KW_DECREF(kw)
            return -1;
        }
        int slen = (int)strlen(sub);
        if(mqtt_validate_utf8(sub, slen)<0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "Mqtt subscribe: bad utf8",
                "subs",         "%j", subs,
                NULL
            );
            KW_DECREF(kw)
            return -1;
        }

        remaining_length += 2+(uint32_t)slen + 1;
    }

    if(priv->maximum_packet_size > 0) {
        remaining_length += 2 + property__get_length_all(properties);
        if(packet__check_oversize(gobj, remaining_length)<0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "Mqtt subscribe: message too big",
                NULL
            );
            KW_DECREF(kw)
            return -1;
        }
    }
    if(priv->protocol_version != mqtt_p_mqtt5) {
        options = 0;
    }

    send__subscribe(
        gobj,
        mqtt_mid_generate(gobj),
        subs,
        qos|options,
        properties
    );

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Entry of mqtt unsubscribing for clients
 ***************************************************************************/
PRIVATE int ac_mqtt_client_send_unsubscribe(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    json_t *subs = kw_get_list(gobj, kw, "subs", 0, 0);
    json_t *properties = kw_get_dict(gobj, kw, "properties", 0, 0);

    if(priv->iamServer) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt publish: not client",
            NULL
        );
        KW_DECREF(kw)
        return -1;
    }

    if(!json_is_array(subs) || !json_size(subs)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt unsubscribe: subs must be a list of sub patterns",
            NULL
        );
        KW_DECREF(kw)
        return -1;
    }

    if(priv->protocol_version != mqtt_p_mqtt5 && json_size(properties)>0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt unsubscribe: properties not supported",
            NULL
        );
        KW_DECREF(kw)
        return -1;
    }

    if(json_size(properties)>0) {
        if(mqtt_property_check_all(gobj, CMD_UNSUBSCRIBE, properties)<0) {
            // Error already logged
            KW_DECREF(kw)
            return -1;
        }
    }

    uint32_t remaining_length = 0;
    int idx; json_t *jn_sub;
    json_array_foreach(subs, idx, jn_sub) {
        const char *sub = json_string_value(jn_sub);
        if(empty_string(sub)) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "Mqtt subscribe: subscription empty",
                "subs",         "%j", subs,
                NULL
            );
            KW_DECREF(kw)
            return -1;
        }
        int slen = (int)strlen(sub);
        if(mqtt_validate_utf8(sub, slen)<0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "Mqtt subscribe: bad utf8",
                "subs",         "%j", subs,
                NULL
            );
            KW_DECREF(kw)
            return -1;
        }

        remaining_length += 2U + (uint32_t)slen;
    }

    if(priv->maximum_packet_size > 0) {
        remaining_length += 2U + property__get_length_all(properties);
        if(packet__check_oversize(gobj, remaining_length)<0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "Mqtt subscribe: message too big",
                NULL
            );
            KW_DECREF(kw)
            return -1;
        }
    }

    send__unsubscribe(
        gobj,
        mqtt_mid_generate(gobj),
        subs,
        properties
    );

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_timeout_periodic(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*
     *  Check keepalive/ping timer
     */
    if(priv->timer_ping > 0 && !priv->disconnect_received) {   // after it, timeout_close closes
        if(test_sectimer(priv->timer_ping)) {
            if(priv->iamServer) {
                /*
                 *  Server: keepalive timeout, no packet received from client
                 *  within 1.5 * keepalive seconds. Close the connection.
                 */
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_MQTT,
                    "msg",          "%s", "Client keepalive timeout, closing connection",
                    "client_id",    "%s", SAFE_PRINT(priv->client_id),
                    "keepalive",    "%d", (int)priv->keepalive,
                    "peername",     "%s", peer_of(gobj),
                    NULL
                );
                priv->timer_ping = 0;
                ws_close(gobj, MQTT_RC_KEEP_ALIVE_TIMEOUT);
                KW_DECREF(kw)
                return 0;
            } else {
                /*
                 *  Client: time to send a PINGREQ
                 */
                send_simple_command(gobj, CMD_PINGREQ);

                /*
                 *  Start timer to check PINGRESP arrives
                 *  Give the client keepalive / 2 seconds to check
                 */
                time_t check_timeout = (priv->keepalive) / 2;
                if(check_timeout < 1) {
                    check_timeout = 1;
                }
                priv->timer_check_ping = start_sectimer(check_timeout);

                /*
                 *  Restart timer for next ping
                 */
                if(priv->keepalive > 0) {
                    priv->timer_ping = start_sectimer(priv->keepalive);
                }
            }
        }
    }

    /*
     *  Check ping response timer (client only)
     */
    if(priv->timer_check_ping > 0) {
        if(test_sectimer(priv->timer_check_ping)) {
            /*
             *  No PINGRESP received in time. Close the connection.
             */
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MQTT,
                "msg",          "%s", "PINGRESP timeout, closing connection",
                "peername",     "%s", peer_of(gobj),
                NULL
            );
            priv->timer_check_ping = 0;
            ws_close(gobj, MQTT_ERR_PROTOCOL);
            KW_DECREF(kw)
            return 0;
        }
    }

    if(priv->timeout_backup > 0 && test_sectimer(priv->t_backup)) {
        if(priv->trq_in_msgs) {
            if(tr2q_inflight_size(priv->trq_in_msgs)==0) { // && priv->pending_acks==0) {
                // Check and do backup only when no message
                tr2q_check_backup(priv->trq_in_msgs);
            }
        }
        if(priv->trq_out_msgs) {
            if(tr2q_inflight_size(priv->trq_out_msgs)==0) { // && priv->pending_acks==0) {
                // Check and do backup only when no message
                tr2q_check_backup(priv->trq_out_msgs);
            }
        }
        priv->t_backup = start_sectimer(priv->timeout_backup);
    }

    /*
     *  FUTURE: implement a cleaner for inflight messages whose ACK has timed out.
     *  Options: re-send with DUP flag, or drop and release quota (per MQTT spec §4.4).
     *  Also consider removing all messages with the same mid when an ACK arrives late.
     */

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_drop(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*
     *  Session taken over by another connection with the same client_id:
     *  an MQTT 5 client is told 0x8E [MQTT-3.1.4-3], and its queues are
     *  closed now, their topics left to the taker, unless the taker deletes
     *  the session ("delete_session", a clean start: the broker sends
     *  both). Up to 7.30.26 a session deleted was told 0x00, and the queues
     *  of a session kept were left open to the end of the close, which
     *  deleted their topics by its own view of the session. kw may be NULL
     *  when drop is triggered by user/iogate without session_take_over
     *  context.
     */
    BOOL session_take_over = FALSE;
    BOOL delete_session = FALSE;
    if(kw && json_is_object(kw)) {
        session_take_over = kw_get_bool(gobj, kw, "session_take_over", 0, 0);
        delete_session = kw_get_bool(gobj, kw, "delete_session", 0, 0);
    }

    int reason_code = 0;
    if(session_take_over) {
        reason_code = (priv->protocol_version == mqtt_p_mqtt5)?MQTT_RC_SESSION_TAKEN_OVER:0;
    }
    if(session_take_over || delete_session) {
        close_queues(gobj, delete_session);
    } else {
        close_queues(gobj, session_ends_with_connection(gobj));
    }

    ws_close(gobj, reason_code); // this send drop

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  A drop of a connection that is closing: its DISCONNECT sent, waiting
 *  timeout_close for the transport to go, or, in MQTT 3.1.1, waiting for
 *  its answers to be written (ac_tx_ready()). A server with something
 *  sent and not yet written drops when it is written (its EV_TX_READY
 *  posts the drop that comes here with nothing pending), or at
 *  timeout_close; else it is dropped now. Up to 7.30.26 it was dropped
 *  now in any case: an EV_DROP of the upper level that came after the
 *  close had started (a gate's cut, then a malformed byte of the same
 *  read) discarded the answers that the close was waiting to write. Out of
 *  a session there is nothing to drop: the transport was dropped when the
 *  session ended, or never connected. Up to 7.30.26 it was "Event NOT
 *  DEFINED": a gate that takes a client id over sent it to every
 *  connection of that id still closing. A take-over closes the queues now,
 *  as ac_drop() does, and deletes their topics only when the taker does
 *  not keep the session ("delete_session"): they were left to the end of
 *  this close, which decides by its own view of the session, so a new
 *  clean session reloaded the old messages, and the close deleted the
 *  topics under a taker that kept them.
 ***************************************************************************/
PRIVATE int ac_drop_closing(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(kw && json_is_object(kw)) {
        BOOL delete_session = kw_get_bool(gobj, kw, "delete_session", 0, 0);
        if(delete_session || kw_get_bool(gobj, kw, "session_take_over", 0, 0)) {
            close_queues(gobj, delete_session);   // before the taker opens them
        }
    }

    if(priv->in_session) {
        if(priv->iamServer && priv->tx_pending) {
            priv->drop_after_tx = TRUE;
        } else {
            priv->drop_after_tx = FALSE;
            send_drop_after_tx(gobj);
        }
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  A message to a connection that is closing: refused, said once per
 *  connection. Up to 7.30.26 it was "Event NOT DEFINED", once per message
 ***************************************************************************/
PRIVATE int ac_send_message_closing(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(json_object_get(kw, "mqtt_ack")) {
        KW_DECREF(kw)
        return 0;   // too late to acknowledge: the client sends the message again
    }

    if(!priv->send_closing_said) {
        priv->send_closing_said = TRUE;
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MQTT,
            "msg",          "%s", "Mqtt: the connection is closing, message not sent",
            "client_id",    "%s", SAFE_PRINT(priv->client_id),
            "topic",        "%s", kw_get_str(gobj, kw, "topic", "", 0),
            "peername",     "%s", peer_of(gobj),
            "src",          "%s", gobj_short_name(src),
            NULL
        );
    }

    KW_DECREF(kw)
    return -1;
}

/***************************************************************************
 *  What was sent is written. A drop that waits for it (ws_close()) goes
 *  now, posted: this runs inside the transport's publication
 ***************************************************************************/
PRIVATE int ac_tx_ready(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->tx_pending = FALSE;
    priv->tx_since_check = 0;       // the send queue is empty: a check
    priv->answers_since_check = 0;
    priv->tx_bytes_since_empty = 0;
    if(priv->rx_hold && !priv->rx_resume_posted) {
        priv->rx_resume_posted = TRUE;
        gobj_post_event(gobj, EV_RX_RESUME, 0, gobj);   // to ac_rx_resume()
    }
    if(priv->drop_after_tx) {
        priv->drop_after_tx = FALSE;
        gobj_post_event(gobj, EV_DROP, 0, gobj);    // to ac_drop_closing()
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Server: the end of a pause of the reading: the counts start again, the
 *  rest held is read now, and the C_TCP reads again only if all of it was
 *  read with no new pause. A pause inside the rest keeps the C_TCP paused
 *  and holds what is left of it (shorter each time), so nothing is ever
 *  appended to it but the read that was in flight at the first pause: a
 *  connection holds the bound and one read. The first pause (never
 *  released) let the C_TCP read first: the rest paused again (after about 331 PINGREQ), the
 *  read just started came while paused and went behind it, and a peer
 *  that pipelines and reads grew the rest held by about 3.4 KB on each
 *  pause, copied whole each time: the memory without bound and the CPU at
 *  100 %.
 ***************************************************************************/
PRIVATE void resume_reading(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *kw_held = priv->kw_rx_held;
    priv->kw_rx_held = NULL;
    priv->rx_hold = FALSE;
    priv->tx_since_check = 0;
    priv->answers_since_check = 0;
    clear_timeout(priv->gobj_timer);
    if(kw_held) {
        gobj_send_event(gobj, EV_RX_DATA, kw_held, gobj);
    }
    if(!priv->rx_hold) {
        gobj_write_bool_attr(gobj_bottom_gobj(gobj), "rx_paused", FALSE);
    }
}

/***************************************************************************
 *  The EV_TX_READY of the answers of a paused reading, posted by
 *  ac_tx_ready(): it ran inside the transport's publication, where the
 *  read held cannot be processed (it may drop the transport). It may come
 *  after its connection ended, whose end released the read held (and, in
 *  a C_TCP reused, after a new connection began): nothing to resume then.
 ***************************************************************************/
PRIVATE int ac_rx_resume(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->rx_resume_posted = FALSE;
    if(priv->rx_hold && gobj_in_this_state(gobj, ST_WAIT_FRAME_HEADER)) {
        resume_reading(gobj);
    }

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
 *                          FSM
 ***************************************************************************/
/*---------------------------------------------*
 *          Global methods table
 *---------------------------------------------*/
PRIVATE const GMETHODS gmt = {
    .mt_create  = mt_create,
    .mt_writing = mt_writing,
    .mt_destroy = mt_destroy,
    .mt_start   = mt_start,
    .mt_stop    = mt_stop,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_PROT_MQTT2);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/
GOBJ_DEFINE_EVENT(EV_MQTT_PUBLISH);
GOBJ_DEFINE_EVENT(EV_MQTT_SUBSCRIBE);
GOBJ_DEFINE_EVENT(EV_MQTT_UNSUBSCRIBE);
GOBJ_DEFINE_EVENT(EV_MQTT_MESSAGE);
GOBJ_DEFINE_EVENT(EV_MQTT_ACL_CHECK);
GOBJ_DEFINE_EVENT(EV_RX_RESUME);    // internal: posted to itself (ac_tx_ready())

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
        {EV_RX_DATA,            0,                                  0},
        {EV_SEND_MESSAGE,       ac_send_message_closing,            0},
        {EV_DISCONNECTED,       ac_disconnected,                    0},
        {EV_TIMEOUT,            ac_timeout_waiting_disconnected,    0},
        {EV_DROP,               ac_drop_closing,                    0},
        {EV_STOPPED,            ac_stopped,                         0},
        {EV_TX_READY,           ac_tx_ready,                        0},
        {EV_RX_RESUME,          ac_rx_resume,                       0},
        {0,0,0}
    };
    ev_action_t st_wait_handshake[] = {
        {EV_RX_DATA,            ac_process_handshake,               0},
        {EV_DISCONNECTED,       ac_disconnected,                    ST_DISCONNECTED},
        {EV_TIMEOUT,            ac_timeout_wait_handshake,          0},
        {EV_DROP,               ac_drop,                            0},
        {EV_TX_READY,           ac_tx_ready,                        0},
        {EV_RX_RESUME,          ac_rx_resume,                       0},
        {0,0,0}
    };
    ev_action_t st_wait_frame_header[] = {
        {EV_RX_DATA,            ac_process_frame_header,            0},
        {EV_SEND_MESSAGE,       ac_send_message,                    0},
        {EV_MQTT_PUBLISH,       ac_mqtt_client_send_publish,        0},
        {EV_MQTT_SUBSCRIBE,     ac_mqtt_client_send_subscribe,      0},
        {EV_MQTT_UNSUBSCRIBE,   ac_mqtt_client_send_unsubscribe,    0},

        {EV_DISCONNECTED,       ac_disconnected,                    ST_DISCONNECTED},
        {EV_TIMEOUT,            ac_timeout_waiting_frame_header,    0},
        {EV_TIMEOUT_PERIODIC,   ac_timeout_periodic,                0},
        {EV_DROP,               ac_drop,                            0},
        {EV_TX_READY,           ac_tx_ready,                        0},
        {EV_RX_RESUME,          ac_rx_resume,                       0},
        {0,0,0}
    };
    ev_action_t st_wait_payload[] = {
        {EV_RX_DATA,            ac_process_payload_data,            0},
        {EV_SEND_MESSAGE,       ac_send_message,                    0},
        {EV_MQTT_PUBLISH,       ac_mqtt_client_send_publish,        0},
        {EV_MQTT_SUBSCRIBE,     ac_mqtt_client_send_subscribe,      0},
        {EV_MQTT_UNSUBSCRIBE,   ac_mqtt_client_send_unsubscribe,    0},

        {EV_DISCONNECTED,       ac_disconnected,                    ST_DISCONNECTED},
        {EV_TIMEOUT,            ac_timeout_waiting_payload_data,    0},
        {EV_TIMEOUT_PERIODIC,   ac_timeout_periodic,                0},
        {EV_DROP,               ac_drop,                            0},
        {EV_TX_READY,           ac_tx_ready,                        0},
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
        {EV_MQTT_PUBLISH,       0},
        {EV_MQTT_SUBSCRIBE,     0},
        {EV_MQTT_UNSUBSCRIBE,   0},
        {EV_ON_IEV_MESSAGE,     EVF_OUTPUT_EVENT},
        {EV_TIMEOUT,            0},
        {EV_TIMEOUT_PERIODIC,   0},
        {EV_TX_READY,           0},
        {EV_CONNECTED,          0},
        {EV_DISCONNECTED,       0},
        {EV_STOPPED,            0},
        {EV_DROP,               0},
        {EV_RX_RESUME,          0},

        {EV_ON_OPEN,            EVF_OUTPUT_EVENT},
        {EV_ON_CLOSE,           EVF_OUTPUT_EVENT},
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
        command_table,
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
    comm_prot_register(gclass_name, "mqtt");
    comm_prot_register(gclass_name, "mqtts");

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int register_c_prot_mqtt2(void)
{
    return create_gclass(C_PROT_MQTT2);
}
