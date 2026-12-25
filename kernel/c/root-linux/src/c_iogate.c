/***********************************************************************
 *          C_IOGATE.C
 *          Iogate GClass.
 *          Copyright (c) 2016 Niyamaka.
 *          Copyright (c) 2024-2026, ArtGins.
 *          All Rights Reserved.
***********************************************************************/
#include <string.h>
#include <inttypes.h>

#include <gobj.h>
#include <g_ev_kernel.h>
#include <g_st_kernel.h>
#include <stats_parser.h>
#include <helpers.h>
#include <command_parser.h>
#include "msg_ievent.h"
#include "c_channel.h"
#include "c_tcp_s.h"
#include "c_iogate.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define NO_CHANNEL_LOG_EVERY    1000    // sends in a row with no channel, one said (refuse_without_channel())
#define REFUSED_LOG_INTERVAL_MS (10*1000)   // per channel, see refuse_peer_event()

/***************************************************************************
 *              Structures
 ***************************************************************************/
/*
 *  Can be used too in kw with "__send_type__" in EV_SEND_MESSAGE/EV_SEND_IEV
 *  events: a key of this yuno, like __temp__. The kw of a send is built by
 *  the yuno's own code, never a peer's json, so the inter-event frontier
 *  does not delete it (msg_ievent.md).
 */
typedef enum {
    TYPE_SEND_ONE_ROTATED = 0,  // send only one destination and rotated
    TYPE_SEND_ALL,              // send to all destinations
} send_type_t;

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE json_t *channels_opened(hgobj gobj, const char *lmethod, json_t *kw, hgobj src);
PRIVATE json_t *kw_for_one_channel(hgobj gobj, json_t *kw);
PRIVATE int write_channel_in_temp(hgobj gobj, gobj_event_t event, json_t *kw, hgobj channel);
PRIVATE void refuse_without_channel(
    hgobj gobj,
    uint32_t *run,
    gobj_event_t event,
    const char *channel,
    const char *msg
);
PRIVATE void end_without_channel(hgobj gobj, uint32_t *run, const char *msg, const char *why);
PRIVATE void refuse_peer_event(
    hgobj gobj,
    gobj_event_t event,
    json_t *kw,
    hgobj channel,
    hgobj subscriber
);
PRIVATE void end_refused_peer_events(hgobj gobj, const char *channel, const char *why);

/***************************************************************************
 *              Resources
 ***************************************************************************/

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/

PRIVATE json_t *cmd_help(hgobj gobj, const char *cmd, json_t *kw, hgobj src);

PRIVATE json_t *cmd_view_channels(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_enable_channels(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_disable_channels(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_trace_on_channels(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_trace_off_channels(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_reset_stats_channels(hgobj gobj, const char *cmd, json_t *kw, hgobj src);

PRIVATE sdata_desc_t pm_help[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "cmd",          0,              0,          "command about you want help."),
SDATAPM (DTP_INTEGER,   "level",        0,              0,          "level=1: search in bottoms, level=2: search in all childs"),
SDATA_END()
};

PRIVATE const char *a_help[] = {"h", "?", 0};

PRIVATE sdata_desc_t pm_channel[] = {
/*-PM----type-----------name------------flag----------------default-----description---------- */
SDATAPM (DTP_STRING,    "channel_name", 0,                  0,          "Channel name."),
SDATAPM (DTP_BOOLEAN,   "opened",    0,                     0,          "Channel opened"),
SDATA_END()
};

PRIVATE sdata_desc_t command_table[] = {
/*-CMD---type-----------name------------------------alias---items-----------json_fn-----------------description---------- */
SDATACM (DTP_SCHEMA,    "help",                     a_help, pm_help,        cmd_help,               "Available commands or help about a command."),
SDATACM (DTP_SCHEMA,    "",                         0,      0,              0,                      "\nDeploy\n-----------"),
SDATACM (DTP_SCHEMA,    "",                         0,      0,              0,                      "\nOperation\n-----------"),
/*-CMD2---type----------name--------------------flag------------ali-items---------------json_fn-------------description--*/
SDATACM2(DTP_SCHEMA,    "view-channels",        SDF_AUTHZ_X,    0,  pm_channel,     cmd_view_channels,      "View channels."),
SDATACM2(DTP_SCHEMA,    "enable-channel",       SDF_AUTHZ_X,    0,  pm_channel,     cmd_enable_channels,    "Enable channel."),
SDATACM2(DTP_SCHEMA,    "disable-channel",      SDF_AUTHZ_X,    0,  pm_channel,     cmd_disable_channels,   "Disable channel."),
SDATACM2(DTP_SCHEMA,    "trace-on-channel",     SDF_AUTHZ_X,    0,  pm_channel,     cmd_trace_on_channels, "Trace on channel."),
SDATACM2(DTP_SCHEMA,    "trace-off-channel",    SDF_AUTHZ_X,    0,  pm_channel,     cmd_trace_off_channels,"Trace off channel."),
SDATACM2(DTP_SCHEMA,    "reset-stats-channel",  SDF_AUTHZ_X,    0,  pm_channel,     cmd_reset_stats_channels,"Reset stats of channel."),
SDATA_END()
};

/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type------------name----------------flag----------------default-----description---------- */
SDATA (DTP_BOOLEAN,     "persistent_channels",SDF_RD,           0,          "legacy, TODO remove"),
SDATA (DTP_INTEGER,     "send_type",        SDF_RD,             0,          "Send type: 0 one dst, 1 all destinations"),
SDATA (DTP_POINTER,     "user_data",        0,                  0,          "user data"),
SDATA (DTP_POINTER,     "user_data2",       0,                  0,          "more user data"),
SDATA (DTP_POINTER,     "subscriber",       0,                  0,          "subscriber of output-events. Not a child gobj."),
SDATA_END()
};

/*---------------------------------------------*
 *      GClass trace levels
 *---------------------------------------------*/
enum {
    TRACE_CONNECTION    = 0x0001,
    TRACE_MESSAGES      = 0x0002,
};
PRIVATE const trace_level_t s_user_trace_level[16] = {
{"connection",      "Trace connections of iogates"},
{"messages",        "Trace messages of iogates"},
{0, 0},
};

/*---------------------------------------------*
 *              Private data
 *---------------------------------------------*/
typedef struct _PRIVATE_DATA {
    hgobj cur_channel;

    send_type_t send_type;

    json_int_t txMsgs;
    json_int_t rxMsgs;
    json_int_t last_txMsgs;
    json_int_t last_rxMsgs;

    json_int_t txMsgsec;
    json_int_t rxMsgsec;
    json_int_t maxtxMsgsec;
    json_int_t maxrxMsgsec;

    uint64_t last_ms;

    json_t *jn_destination_filter;  // the channels a message can go to, see get_next_destination()
    uint32_t no_channel_sends;      // sends in a row with no channel to go to, see refuse_without_channel()
    uint32_t no_channel_drops;      // drops in a row of a channel not found: a run of their own
    json_int_t txMsgsNoChannel;     // messages not sent: no channel to go to
    json_t *jn_refused;             // per channel, the brake of refuse_peer_event()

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

    /*
     *  SERVICE subscription model
     */
    hgobj subscriber = (hgobj)gobj_read_pointer_attr(gobj, "subscriber");
    if(subscriber) {
        gobj_subscribe_event(gobj, NULL, NULL, subscriber);
    } else if(gobj_is_pure_child(gobj)) {
        subscriber = gobj_parent(gobj);
        gobj_subscribe_event(gobj, NULL, NULL, subscriber);
    }

    /*
     *  Do copy of heavy-used parameters, for quick access.
     *  HACK The writable attributes must be repeated in mt_writing method.
     */
    SET_PRIV(send_type,                 gobj_read_integer_attr)

    /*
     *  Built once: get_next_destination() matched every channel with a
     *  filter packed again for every message sent. gobj_match_gobj() does
     *  not modify it.
     */
    priv->jn_destination_filter = json_pack("{s:s, s:b, s:b}",
        "__gclass_name__", C_CHANNEL,
        "opened", 1,
        "__disabled__", 0
    );
    priv->jn_refused = json_object();
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    JSON_DECREF(priv->jn_destination_filter)
    JSON_DECREF(priv->jn_refused)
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

    end_without_channel(gobj, &priv->no_channel_sends, "Sends with no channel ended", "the gate stops");
    end_without_channel(gobj, &priv->no_channel_drops, "Drops of a channel not found ended", "the gate stops");
    end_refused_peer_events(gobj, NULL, "the gate stops");
    gobj_stop_children(gobj);
    return 0;
}

/***************************************************************************
 *      Framework Method stats
 ***************************************************************************/
PRIVATE json_t *mt_stats(hgobj gobj, const char *stats, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(stats && strcmp(stats, "__reset__")==0) {
        priv->txMsgs = 0;
        priv->rxMsgs = 0;
        priv->last_txMsgs = 0;
        priv->last_rxMsgs = 0;

        priv->txMsgsec = 0;
        priv->rxMsgsec = 0;
        priv->maxtxMsgsec = 0;
        priv->maxrxMsgsec = 0;
        priv->txMsgsNoChannel = 0;

        priv->last_ms = 0;
    }

    json_t *jn_data = json_object();

    /*
     *  Local stats. Rates over a window of 1 s at least, in ms; a sooner
     *  read answers the last rates and leaves the window where it is.
     */
    uint64_t ms = time_in_milliseconds_monotonic();
    if(!priv->last_ms) {
        priv->last_ms = ms;
        priv->last_txMsgs = priv->txMsgs;
        priv->last_rxMsgs = priv->rxMsgs;
    }
    uint64_t elapsed_ms = ms - priv->last_ms;
    if(elapsed_ms >= 1000) {
        json_int_t txMsgsec = (priv->txMsgs - priv->last_txMsgs) * 1000 / (json_int_t)elapsed_ms;
        json_int_t rxMsgsec = (priv->rxMsgs - priv->last_rxMsgs) * 1000 / (json_int_t)elapsed_ms;

        if(txMsgsec > priv->maxtxMsgsec) {
            priv->maxtxMsgsec = txMsgsec;
        }
        if(rxMsgsec > priv->maxrxMsgsec) {
            priv->maxrxMsgsec = rxMsgsec;
        }

        priv->txMsgsec = txMsgsec;
        priv->rxMsgsec = rxMsgsec;

        priv->last_ms = ms;
        priv->last_txMsgs = priv->txMsgs;
        priv->last_rxMsgs = priv->rxMsgs;
    }

    json_object_set_new(jn_data, "txMsgs", json_integer(priv->txMsgs));
    json_object_set_new(jn_data, "rxMsgs", json_integer(priv->rxMsgs));
    json_object_set_new(jn_data, "txMsgsec", json_integer(priv->txMsgsec));
    json_object_set_new(jn_data, "rxMsgsec", json_integer(priv->rxMsgsec));
    json_object_set_new(jn_data, "maxtxMsgsec", json_integer(priv->maxtxMsgsec));
    json_object_set_new(jn_data, "maxrxMsgsec", json_integer(priv->maxrxMsgsec));
    json_object_set_new(jn_data, "txMsgsNoChannel", json_integer(priv->txMsgsNoChannel));

    /*
     *  The response envelope, as every mt_stats (gobj.h): up to 7.25.21 the
     *  bare data, and `stats-yuno` on this service answered -1
     */
    KW_DECREF(kw)
    return build_stats_response(
        gobj,
        0,          // result
        0,          // jn_comment
        0,          // jn_schema
        jn_data     // jn_data, owned
    );
}

/***************************************************************************
 *      Framework Method
 ***************************************************************************/
PRIVATE int mt_child_added(hgobj gobj, hgobj child)
{
    if(gobj_gclass_name(child) != C_CHANNEL &&
            gobj_gclass_name(child) != C_TCP_S
    ) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "IOGate child must be a C_CHANNEL gclass",
            "child gclass", "%s", gobj_gclass_name(child),
            NULL
        );
    }
    return 0;
}




            /***************************
             *      Commands
             ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_help(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    KW_INCREF(kw)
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

/***************************************************************************
 *  CLI usage
 ***************************************************************************/
#define FORMATT_VIEW_CHANNELS "%-22s %-6s %-12s %-12s %-8s %-8s %-8s %-8s %-20s %-20s"
#define FORMATD_VIEW_CHANNELS "%-22s %6d %12" JSON_INTEGER_FORMAT " %12" JSON_INTEGER_FORMAT " %8" JSON_INTEGER_FORMAT " %8" JSON_INTEGER_FORMAT " %8d %8d %20s %20s"
PRIVATE int add_child_to_data(hgobj gobj, json_t *jn_data, hgobj child)
{
    const char *channel_name = gobj_name(child);
    BOOL disabled = gobj_read_bool_attr(child, "__disabled__");
    BOOL opened = gobj_read_bool_attr(child, "opened");
    BOOL traced = gobj_read_integer_attr(child, "__trace_level__");
    const char *sockname = "";
    const char *peername = "";
    json_int_t txMsgs = 0;
    json_int_t rxMsgs = 0;
    json_int_t txMsgsec = 0;
    json_int_t rxMsgsec = 0;
    if(gobj_has_bottom_attr(child, "sockname")) {
        // Only when connected has this attrs.
        sockname = gobj_read_str_attr(child, "sockname");
        if(!sockname) {
            sockname = "";
        }
        peername = gobj_read_str_attr(child, "peername");
        if(!peername) {
            peername = "";
        }
        json_t *jn_stats = gobj_stats(child, 0, 0, gobj);
        txMsgs = kw_get_int(gobj, jn_stats, "txMsgs", 0, 0);
        rxMsgs = kw_get_int(gobj, jn_stats, "rxMsgs", 0, 0);
        txMsgsec = kw_get_int(gobj, jn_stats, "txMsgsec", 0, 0);
        rxMsgsec = kw_get_int(gobj, jn_stats, "rxMsgsec", 0, 0);
        JSON_DECREF(jn_stats)
    }
    return json_array_append_new(
        jn_data,
        json_sprintf(FORMATD_VIEW_CHANNELS,
            channel_name,
            opened,
            txMsgs,
            rxMsgs,
            txMsgsec,
            rxMsgsec,
            traced,
            disabled,
            sockname,
            peername
        )
    );
}
PRIVATE json_t *cmd_view_channels(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    json_t *jn_data = json_array();
    json_array_append_new(
        jn_data,
        json_sprintf(FORMATT_VIEW_CHANNELS,
            "  Channel name",
            "Opened",
            "Tx Msgs",
            "Rx Msgs",
            "Tx m/s",
            "Rx m/s",
            "Traced",
            "Disabled",
            "Sockname",
            "Peername"
        )
    );
    json_array_append_new(
        jn_data,
        json_sprintf(FORMATT_VIEW_CHANNELS,
            " =====================",
            "======",
            "============",
            "============",
            "========",
            "========",
            "========",
            "========",
            "====================",
            "===================="
        )
    );

    const char *channel = kw_get_str(gobj, kw, "channel_name", 0, 0);
    BOOL opened = kw_get_bool(gobj, kw, "opened", 0, KW_WILD_NUMBER);
    if(empty_string(channel)) {
        hgobj child = gobj_first_child(gobj);
        while(child) {
            if(gobj_gclass_name(child) == C_CHANNEL) {
                if(opened) {
                    if(gobj_read_bool_attr(child, "opened")) {
                        add_child_to_data(gobj, jn_data, child);
                    }
                } else {
                    add_child_to_data(gobj, jn_data, child);
                }
            }
            child = gobj_next_child(child);
        }

    } else {
        regex_t _re_name;
        if(regcomp(&_re_name, channel, REG_EXTENDED | REG_NOSUB)!=0) {
            return msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("%s: channel_name is not a valid regular expression: '%s'",
                    gobj_yuno_role_plus_name(), channel
                ),
                0,
                jn_data, // owned
                kw  // owned
            );
        }

        hgobj child = gobj_first_child(gobj);
        while(child) {
            if(gobj_gclass_name(child) == C_CHANNEL) {
                const char *name = gobj_name(child);
                if(regexec(&_re_name, name, 0, 0, 0)!=0) {
                    child = gobj_next_child(child);
                    continue;
                }
                if(opened) {
                    if(gobj_read_bool_attr(child, "opened")) {
                        add_child_to_data(gobj, jn_data, child);
                    }
                } else {
                    add_child_to_data(gobj, jn_data, child);
                }
            }
            child = gobj_next_child(child);
        }
        regfree(&_re_name);
    }

    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: %d channels",
            gobj_yuno_role_plus_name(),
            (int)json_array_size(jn_data) - 2
        ),
        0,
        jn_data, // owned
        kw  // owned
    );
}

/***************************************************************************
 *  command
 ***************************************************************************/
PRIVATE json_t *cmd_enable_channels(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *channel = kw_get_str(gobj, kw, "channel_name", 0, 0);
    if(empty_string(channel)) {
        json_t *jn_filter = json_pack("{s:s}",
            "__gclass_name__", C_CHANNEL
        );
        hgobj child = gobj_first_child(gobj);
        while(child) {
            if(gobj_match_gobj(child, json_incref(jn_filter))) {
                if(gobj_is_disabled(child)) {
                    gobj_enable(child);
                }
            }
            child = gobj_next_child(child);
        }
        JSON_DECREF(jn_filter)

    } else {
        regex_t _re_name;
        if(regcomp(&_re_name, channel, REG_EXTENDED | REG_NOSUB)!=0) {
            return msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("%s: channel_name is not a valid regular expression: '%s'",
                    gobj_yuno_role_plus_name(), channel
                ),
                0,
                0, // owned
                kw  // owned
            );
        }

        json_t *jn_filter = json_pack("{s:s}",
            "__gclass_name__", C_CHANNEL
        );
        hgobj child = gobj_first_child(gobj);
        while(child) {
            if(gobj_match_gobj(child, json_incref(jn_filter))) {
                const char *name = gobj_name(child);
                if(regexec(&_re_name, name, 0, 0, 0)!=0) {
                    child = gobj_next_child(child);
                    continue;
                }
                if(gobj_is_disabled(child)) {
                    gobj_enable(child);
                }
            }
            child = gobj_next_child(child);
        }
        JSON_DECREF(jn_filter)
        regfree(&_re_name);
    }

    return cmd_view_channels(gobj, cmd, kw, src);
}

/***************************************************************************
 *  command
 ***************************************************************************/
PRIVATE json_t *cmd_disable_channels(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *channel = kw_get_str(gobj, kw, "channel_name", 0, 0);
    if(empty_string(channel)) {
        json_t *jn_filter = json_pack("{s:s}",
            "__gclass_name__", C_CHANNEL
        );
        hgobj child = gobj_first_child(gobj);
        while(child) {
            if(gobj_match_gobj(child, json_incref(jn_filter))) {
                if(!gobj_is_disabled(child)) {
                    gobj_disable(child);
                }
            }
            child = gobj_next_child(child);
        }
        JSON_DECREF(jn_filter)

    } else {
        regex_t _re_name;
        if(regcomp(&_re_name, channel, REG_EXTENDED | REG_NOSUB)!=0) {
            return msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("%s: channel_name is not a valid regular expression: '%s'",
                    gobj_yuno_role_plus_name(), channel
                ),
                0,
                0, // owned
                kw  // owned
            );
        }

        json_t *jn_filter = json_pack("{s:s}",
            "__gclass_name__", C_CHANNEL
        );
        hgobj child = gobj_first_child(gobj);
        while(child) {
            if(gobj_match_gobj(child, json_incref(jn_filter))) {
                const char *name = gobj_name(child);
                if(regexec(&_re_name, name, 0, 0, 0)!=0) {
                    child = gobj_next_child(child);
                    continue;
                }
                if(!gobj_is_disabled(child)) {
                    gobj_disable(child);
                }
            }
            child = gobj_next_child(child);
        }
        JSON_DECREF(jn_filter)
        regfree(&_re_name);
    }

    return cmd_view_channels(gobj, cmd, kw, src);
}

/***************************************************************************
 *  command
 ***************************************************************************/
PRIVATE json_t *cmd_trace_on_channels(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *channel = kw_get_str(gobj, kw, "channel_name", 0, 0);
    if(empty_string(channel)) {
        json_t *jn_filter = json_pack("{s:s}",
            "__gclass_name__", C_CHANNEL
        );
        hgobj child = gobj_first_child(gobj);
        while(child) {
            if(gobj_match_gobj(child, json_incref(jn_filter))) {
                gobj_set_gobj_trace(child, "", TRUE, 0);
            }
            child = gobj_next_child(child);
        }
        JSON_DECREF(jn_filter)

    } else {
        regex_t _re_name;
        if(regcomp(&_re_name, channel, REG_EXTENDED | REG_NOSUB)!=0) {
            return msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("%s: channel_name is not a valid regular expression: '%s'",
                    gobj_yuno_role_plus_name(), channel
                ),
                0,
                0, // owned
                kw  // owned
            );
        }

        json_t *jn_filter = json_pack("{s:s}",
            "__gclass_name__", C_CHANNEL
        );
        hgobj child = gobj_first_child(gobj);
        while(child) {
            if(gobj_match_gobj(child, json_incref(jn_filter))) {
                const char *name = gobj_name(child);
                if(regexec(&_re_name, name, 0, 0, 0)!=0) {
                    child = gobj_next_child(child);
                    continue;
                }
                gobj_set_gobj_trace(child, "", TRUE, 0);
            }
            child = gobj_next_child(child);
        }
        JSON_DECREF(jn_filter)
        regfree(&_re_name);
    }

    return cmd_view_channels(gobj, cmd, kw, src);
}

/***************************************************************************
 *  command
 ***************************************************************************/
PRIVATE json_t *cmd_trace_off_channels(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *channel = kw_get_str(gobj, kw, "channel_name", 0, 0);
    if(empty_string(channel)) {
        json_t *jn_filter = json_pack("{s:s}",
            "__gclass_name__", C_CHANNEL
        );
        hgobj child = gobj_first_child(gobj);
        while(child) {
            if(gobj_match_gobj(child, json_incref(jn_filter))) {
                gobj_set_gobj_trace(child, "", FALSE, 0);
            }
            child = gobj_next_child(child);
        }
        JSON_DECREF(jn_filter)

    } else {
        regex_t _re_name;
        if(regcomp(&_re_name, channel, REG_EXTENDED | REG_NOSUB)!=0) {
            return msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("%s: channel_name is not a valid regular expression: '%s'",
                    gobj_yuno_role_plus_name(), channel
                ),
                0,
                0, // owned
                kw  // owned
            );
        }

        json_t *jn_filter = json_pack("{s:s}",
            "__gclass_name__", C_CHANNEL
        );
        hgobj child = gobj_first_child(gobj);
        while(child) {
            if(gobj_match_gobj(child, json_incref(jn_filter))) {
                const char *name = gobj_name(child);
                if(regexec(&_re_name, name, 0, 0, 0)!=0) {
                    child = gobj_next_child(child);
                    continue;
                }
                gobj_set_gobj_trace(child, "", FALSE, 0);
            }
            child = gobj_next_child(child);
        }
        JSON_DECREF(jn_filter)
        regfree(&_re_name);
    }

    return cmd_view_channels(gobj, cmd, kw, src);
}

/***************************************************************************
 *  command
 ***************************************************************************/
PRIVATE json_t *cmd_reset_stats_channels(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *channel = kw_get_str(gobj, kw, "channel_name", 0, 0);
    if(empty_string(channel)) {
        json_t *jn_filter = json_pack("{s:s}",
            "__gclass_name__", C_CHANNEL
        );
        hgobj child = gobj_first_child(gobj);
        while(child) {
            if(gobj_match_gobj(child, json_incref(jn_filter))) {
                json_t *jn_stats = gobj_stats(child, "__reset__", 0, gobj);
                JSON_DECREF(jn_stats)
            }
            child = gobj_next_child(child);
        }
        JSON_DECREF(jn_filter)

    } else {
        regex_t _re_name;
        if(regcomp(&_re_name, channel, REG_EXTENDED | REG_NOSUB)!=0) {
            return msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("%s: channel_name is not a valid regular expression: '%s'",
                    gobj_yuno_role_plus_name(), channel
                ),
                0,
                0, // owned
                kw  // owned
            );
        }

        json_t *jn_filter = json_pack("{s:s}",
            "__gclass_name__", C_CHANNEL
        );
        hgobj child = gobj_first_child(gobj);
        while(child) {
            if(gobj_match_gobj(child, json_incref(jn_filter))) {
                const char *name = gobj_name(child);
                if(regexec(&_re_name, name, 0, 0, 0)!=0) {
                    child = gobj_next_child(child);
                    continue;
                }
                json_t *jn_stats = gobj_stats(child, "__reset__", 0, gobj);
                JSON_DECREF(jn_stats)
            }
            child = gobj_next_child(child);
        }
        JSON_DECREF(jn_filter)
        regfree(&_re_name);
    }

    return cmd_view_channels(gobj, cmd, kw, src);
}




                    /***************************
                     *      Local Methods
                     ***************************/




/***************************************************************************
 *  Write in the __temp__ of kw the channel a message came in by, for the
 *  subscribers. __temp__ is local (a peer's is dropped when its frame is
 *  decoded, iev_create_from_gbuffer()), so one that is not a dict was put
 *  by code of this yuno: said, and replaced, so the channel the
 *  subscribers read is this one. Up to 7.30.26 it was two ERRORs, and the
 *  other value was left in place.
 ***************************************************************************/
PRIVATE int write_channel_in_temp(hgobj gobj, gobj_event_t event, json_t *kw, hgobj channel)
{
    if(!json_is_object(kw)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "kw of a message is not a dict, no channel written",
            "event",        "%s", event,
            NULL
        );
        return -1;
    }
    json_t *jn_temp = json_object_get(kw, "__temp__");
    if(!json_is_object(jn_temp)) {
        if(jn_temp) {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "__temp__ of a message is not a dict, replaced",
                "event",        "%s", event,
                "channel",      "%s", gobj_short_name(channel),
                NULL
            );
        }
        jn_temp = json_object();
        json_object_set_new(kw, "__temp__", jn_temp);
    }
    json_object_set_new(jn_temp, "channel", json_string(gobj_name(channel)));
    json_object_set_new(jn_temp, "channel_gobj", json_integer((json_int_t)(uintptr_t)channel));
    return 0;
}

/***************************************************************************
 *  A send (or a drop) with no channel to go to. Said once every
 *  NO_CHANNEL_LOG_EVERY in a row of its `run`, per gate: `repeated` is how
 *  many were not said since the last one. Sends and drops count in runs of
 *  their own: a drop of a channel that is not there must not hide the first
 *  send of an outage, nor be counted as one. Up to 7.30.26 the count never
 *  moved, and every send said it (send_all() and a drop with a stack).
 ***************************************************************************/
PRIVATE void refuse_without_channel(
    hgobj gobj,
    uint32_t *run,
    gobj_event_t event,
    const char *channel,
    const char *msg
)
{
    if(*run % NO_CHANNEL_LOG_EVERY == 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", msg,
            "channel",      "%s", channel?channel:"???",
            "event",        "%s", event,
            "repeated",     "%u", *run? (unsigned)(NO_CHANNEL_LOG_EVERY-1) : 0u,
            NULL
        );
    }
    (*run)++;
}

/***************************************************************************
 *  The end of a run of sends with no channel (a send found one, or the
 *  gate stops): said once, with the ones the brake did not say, and the
 *  count starts again, so a new outage is said at once. Up to 7.30.26
 *  the last ones (up to NO_CHANNEL_LOG_EVERY-1) were said nowhere.
 ***************************************************************************/
PRIVATE void end_without_channel(hgobj gobj, uint32_t *run, const char *msg, const char *why)
{
    if(!*run) {
        return;
    }
    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_OPERATIONAL,
        "msg",          "%s", msg,
        "why",          "%s", why,
        "without_channel", "%u", (unsigned)*run,
        "not_said",     "%u", (unsigned)((*run - 1) % NO_CHANNEL_LOG_EVERY),
        NULL
    );
    *run = 0;
}

/***************************************************************************
 *  An event of a peer that a subscriber of the gate does not take in its
 *  current state: the frame is dropped, the channel stays. Said at most
 *  once per REFUSED_LOG_INTERVAL_MS per channel, `suppressed` the ones not
 *  said since; the rest are said when the channel closes or the gate stops
 *  (end_refused_peer_events()). Up to 7.30.26 each frame was an "Event NOT
 *  DEFINED in state", an ERROR with a stack, in the subscriber: the fault
 *  of a peer read as a bug of the yuno, and a flood of logs.
 ***************************************************************************/
PRIVATE void refuse_peer_event(
    hgobj gobj,
    gobj_event_t event,
    json_t *kw,
    hgobj channel,
    hgobj subscriber
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *channel_name = gobj_name(channel);
    json_t *jn_brake = json_object_get(priv->jn_refused, channel_name);
    if(!jn_brake) {
        jn_brake = json_pack("{s:I, s:I}", "t_next", (json_int_t)0, "suppressed", (json_int_t)0);
        json_object_set_new(priv->jn_refused, channel_name, jn_brake);
    }
    uint64_t t_next = (uint64_t)json_integer_value(json_object_get(jn_brake, "t_next"));
    json_int_t suppressed = json_integer_value(json_object_get(jn_brake, "suppressed"));
    if(t_next && !test_msectimer(t_next)) {
        json_object_set_new(jn_brake, "suppressed", json_integer(suppressed + 1));
        return;
    }

    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PROTOCOL,
        "msg",          "%s", "event of a peer the yuno does not take now, refused",
        "event",        "%s", event,
        "subscriber",   "%s", gobj_short_name(subscriber),
        "state",        "%s", gobj_current_state(subscriber),
        "channel",      "%s", channel_name,
        "peername",     "%s", gobj_has_bottom_attr(channel, "peername")?gobj_read_str_attr(channel, "peername"):"",
        "username",     "%s", kw_get_str(gobj, kw, "__username__", "", 0),
        "suppressed",   "%ld", (long)suppressed,
        NULL
    );
    json_object_set_new(jn_brake, "t_next",
        json_integer((json_int_t)start_msectimer(REFUSED_LOG_INTERVAL_MS)));
    json_object_set_new(jn_brake, "suppressed", json_integer(0));
}

/***************************************************************************
 *  The end of the refusals of a channel (it closed: the next session on
 *  it starts again), or of every channel (`channel` NULL, the gate stops):
 *  the ones the brake did not say are said, once.
 ***************************************************************************/
PRIVATE void end_refused_peer_events(hgobj gobj, const char *channel, const char *why)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *key;
    json_t *jn_brake;
    void *tmp;
    json_object_foreach_safe(priv->jn_refused, tmp, key, jn_brake) {
        if(channel && strcmp(key, channel)!=0) {
            continue;
        }
        json_int_t suppressed = json_integer_value(json_object_get(jn_brake, "suppressed"));
        if(suppressed > 0) {
            gobj_log_info(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PROTOCOL,
                "msg",          "%s", "Events of a peer refused, not said",
                "why",          "%s", why,
                "channel",      "%s", key,
                "not_said",     "%ld", (long)suppressed,
                NULL
            );
        }
        json_object_del(priv->jn_refused, key);
    }
}

/***************************************************************************
 *  Filter channels
 ***************************************************************************/
PRIVATE hgobj get_next_destination(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    size_t count = gobj_child_size(gobj);

    json_t *jn_filter = priv->jn_destination_filter;

    hgobj child = priv->cur_channel;
    if(!child) {
        child = gobj_first_child(gobj);
    }

    size_t i = 0;
    while(i<count) {
        if(gobj_match_gobj(child, json_incref(jn_filter))) {
            priv->cur_channel = child;
            return priv->cur_channel;
        }
        child = gobj_next_child(child);
        if(!child) {
            child = gobj_first_child(gobj);
        }
        i++;
    }

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int send_one_rotate(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *channel = kw_get_str(gobj, kw, "__temp__`channel", "", 0);
    hgobj channel_gobj = (hgobj)(size_t)kw_get_int(gobj, kw, "__temp__`channel_gobj", 0, 0);
    if(!channel_gobj) {
        if(!empty_string(channel)) {
            channel_gobj = gobj_child_by_name(gobj, channel);
        } else {
            channel_gobj = get_next_destination(gobj);
        }
        if(!channel_gobj) {
            priv->txMsgsNoChannel++;
            refuse_without_channel(gobj, &priv->no_channel_sends, event, channel, "No channel FOUND to send");
            KW_DECREF(kw)
            return -1;
        }
    }
    end_without_channel(gobj, &priv->no_channel_sends, "Sends with no channel ended", "a channel found to send");

    if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
        gbuffer_t *gbuf = (gbuffer_t *)(uintptr_t)kw_get_int(gobj, kw, "gbuffer", 0, 0);
        if(gbuf) {
            gobj_trace_dump_gbuf(
                gobj,
                gbuf, // not own
                "gbuffer_t %s ==> %s",
                gobj_short_name(gobj),
                gobj_short_name(channel_gobj)
            );
        } else {
            gobj_trace_json(
                gobj,
                kw, // not own,
                "KW %s ==> %s",
                gobj_short_name(gobj),
                gobj_short_name(channel_gobj)
            );
        }
    }

    int ret = gobj_send_event(channel_gobj, event, kw, gobj); // reuse kw
    if(ret == 0) {
        priv->txMsgs++;
    }

    return ret;
}

/***************************************************************************
 *  The kw a channel of send_all() takes. A gbuffer is read out by the one
 *  that sends it (C_PROT_TCP4H appends it to its frame, consuming it), so
 *  each channel gets its own: a copy of what is left to read, with the
 *  secret flag (set before the bytes come in), the label and the address.
 *  A kw without gbuffer is shared, kw_incref()'d (see the note in
 *  send_all()). Return is yours, NULL on error (logged).
 ***************************************************************************/
PRIVATE json_t *kw_for_one_channel(hgobj gobj, json_t *kw)
{
    gbuffer_t *gbuf = (gbuffer_t *)(uintptr_t)kw_get_int(gobj, kw, "gbuffer", 0, 0);
    if(!gbuf) {
        return kw_incref(kw);
    }

    size_t len = gbuffer_leftbytes(gbuf);
    gbuffer_t *copy = gbuffer_create(len? len : 1, len? len : 1);
    if(!copy) {
        // Error already logged
        return NULL;
    }
    gbuffer_set_secret(copy, gbuffer_is_secret(gbuf));
    if(len > 0 && gbuffer_append(copy, gbuffer_cur_rd_pointer(gbuf), len) != len) {
        // Error already logged
        GBUFFER_DECREF(copy)
        return NULL;
    }
    if(gbuffer_getlabel(gbuf)) {
        gbuffer_setlabel(copy, gbuffer_getlabel(gbuf));
    }
    if(gbuffer_getaddrlen(gbuf) > 0) {
        gbuffer_setaddr(copy, gbuffer_getaddr(gbuf), gbuffer_getaddrlen(gbuf));
    }

    /*
     *  A new kw: the copy of the gbuffer is its own, released with it, and
     *  the other keys are the same json (json_copy() is shallow)
     */
    json_t *kw_channel = json_copy(kw);
    json_object_set_new(kw_channel, "gbuffer", json_integer((json_int_t)(uintptr_t)copy));
    return kw_channel;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int send_all(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    BOOL found = FALSE;     // an open channel, that can refuse the message

    json_t *jn_filter = json_pack("{s:s}",
        "__gclass_name__", C_CHANNEL
    );

    /*
     *  The last open channel takes the gate's own kw: one copy fewer
     */
    hgobj last = 0;
    hgobj child = gobj_first_child(gobj);
    while(child) {
        if(gobj_match_gobj(child, json_incref(jn_filter)) && gobj_read_bool_attr(child, "opened")) {
            last = child;
        }
        child = gobj_next_child(child);
    }

    BOOL kw_handed = FALSE;
    child = gobj_first_child(gobj);
    while(child && !kw_handed) {
        if(gobj_match_gobj(child, json_incref(jn_filter))) {
            if(gobj_read_bool_attr(child, "opened")) {
                if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
                    gbuffer_t *gbuf = (gbuffer_t *)(uintptr_t)kw_get_int(gobj, kw, "gbuffer", 0, 0);
                    if(gbuf) {
                        gobj_trace_dump_gbuf(
                            gobj,
                            gbuf, // not own
                            "gbuffer_t %s ==> %s",
                            gobj_short_name(gobj),
                            gobj_short_name(child)
                        );
                    } else {
                        gobj_trace_json(
                            gobj,
                            kw, // not own,
                            "KW %s ==> %s",
                            gobj_short_name(gobj),
                            gobj_short_name(child)
                        );
                    }
                }

                /*
                 *  kw_incref(), not json_incref(): each child KW_DECREF()s the
                 *  kw, and kw_decref() drops the serialized binary fields
                 *  (gbuffer) on EVERY call. With a json_incref() the gbuffer
                 *  would take one decref per child against no incref at all:
                 *  from the second open channel on, a double free.
                 *  And a gbuffer is not shared at all: the first channel read
                 *  it out, and up to 7.25.20 the others sent an empty frame
                 *  (a C_PROT_TCP4H peer dropped the connection on it).
                 */
                json_t *kw_channel;
                if(child == last) {
                    kw_channel = kw;    // owned: handed, not released below
                    kw_handed = TRUE;
                } else {
                    kw_channel = kw_for_one_channel(gobj, kw);
                }
                found = TRUE;
                if(!kw_channel) {
                    // Error already logged
                    child = gobj_next_child(child);
                    continue;
                }
                int ret = gobj_send_event(child, event, kw_channel, gobj);
                if(ret == 0) {
                    priv->txMsgs++;
                }
            }
        }
        child = gobj_next_child(child);
    }
    JSON_DECREF(jn_filter)

    if(!found) {
        priv->txMsgsNoChannel++;
        refuse_without_channel(gobj, &priv->no_channel_sends, event, "", "No channel FOUND to send");
    } else {
        end_without_channel(gobj, &priv->no_channel_sends, "Sends with no channel ended", "a channel found to send");
    }

    if(!kw_handed) {
        KW_DECREF(kw)
    }
    return 0;
}

/***************************************************************************
 *  How many channel opened?
 ***************************************************************************/
PRIVATE json_t *channels_opened(hgobj gobj, const char *lmethod, json_t *kw, hgobj src)
{
    int opened = 0;

    json_t *jn_filter = json_pack("{s:s}",
        "__gclass_name__", C_CHANNEL
    );
    hgobj child = gobj_first_child(gobj);
    while(child) {
        if(gobj_match_gobj(child, json_incref(jn_filter))) {
            if(gobj_read_bool_attr(child, "opened")) {
                opened++;
            }
        }
        child = gobj_next_child(child);
    }
    JSON_DECREF(jn_filter)

    KW_DECREF(kw)
    return json_pack("{s:i}",
        "channels_opened", opened
    );
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_on_open(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    if(gobj_trace_level(gobj) & TRACE_CONNECTION) {
        gobj_log_info(gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_OPEN_CLOSE,
            "msg",              "%s", "ON_OPEN",
            "channel",          "%s", gobj_short_name(src),
            NULL
        );
    }

    if(!kw) {
        kw = json_object();
    }
    write_channel_in_temp(gobj, event, kw, src);

    return gobj_publish_event(gobj, event, kw); // reuse kw
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_on_close(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    if(gobj_trace_level(gobj) & TRACE_CONNECTION) {
        gobj_log_info(gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_OPEN_CLOSE,
            "msg",              "%s", "ON_CLOSE",
            "channel",          "%s", gobj_short_name(src),
            NULL
        );
    }

    end_refused_peer_events(gobj, gobj_name(src), "the channel closed");

    if(!kw) {
        kw = json_object();
    }
    write_channel_in_temp(gobj, event, kw, src);

    return gobj_publish_event(gobj, event, kw); // reuse kw
}

/***************************************************************************
 *  Client/Server, receiving a message to publish.
 ***************************************************************************/
PRIVATE int ac_on_message(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
        gbuffer_t *gbuf = (gbuffer_t *)(uintptr_t)kw_get_int(gobj, kw, "gbuffer", 0, 0);
        if(gbuf) {
            gobj_trace_dump_gbuf(
                gobj,
                gbuf, // not own
                "gbuffer_t %s <== %s",
                gobj_short_name(gobj),
                gobj_short_name(src)
            );
        } else {
            gobj_trace_json(
                gobj,
                kw, // not own
                "KW %s <== %s",
                gobj_short_name(gobj),
                gobj_short_name(src)
            );
        }
    }

    priv->rxMsgs++;

    if(!kw) {
        kw = json_object();
    }
    write_channel_in_temp(gobj, event, kw, src);

    return gobj_publish_event(gobj, event, kw); // reuse kw
}

/***************************************************************************
 *  Server, receiving a IEvent inter-event to publish.
 ***************************************************************************/
PRIVATE int ac_on_iev_message(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    // const char *iev_event_ = kw_get_str(gobj, kw, "event", 0, KW_REQUIRED); int x;
    // /*
    //  *  Need to recover the good pointer, it lost at pass as json string
    //  *  (pass as integer is a solution, but by now, repeat
    //  */
    // gobj_event_t iev_event = gclass_find_public_event(iev_event_, TRUE);

    gobj_event_t iev_event = (gobj_event_t)(uintptr_t)kw_get_int(
        gobj, kw, "__iev_event__", 0, KW_REQUIRED|KW_EXTRACT
    );

    if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
        gbuffer_t *gbuf = (gbuffer_t *)(uintptr_t)kw_get_int(gobj, kw, "gbuffer", 0, 0);
        if(gbuf) {
            gobj_trace_dump_gbuf(
                gobj,
                gbuf, // not own
                "gbuffer_t %s %s <== %s",
                iev_event,
                gobj_short_name(gobj),
                gobj_short_name(src)
            );
        } else {
            gobj_trace_json(
                gobj,
                kw, // not own
                "KW %s %s <== %s",
                iev_event,
                gobj_short_name(gobj),
                gobj_short_name(src)
            );
        }
    }

    priv->rxMsgs++;

    /*
     *  The event is the peer's: one a subscriber does not take now is the
     *  peer's fault, not the yuno's (the subscriber is often the yuno's
     *  main gclass, subscribed to every event of the gate)
     */
    hgobj subscriber = gobj_find_subscriber_refusing_event(gobj, iev_event);
    if(subscriber) {
        refuse_peer_event(gobj, iev_event, kw, src, subscriber);
        KW_DECREF(kw)
        return 0;   // the frame dropped, the channel stays
    }

    write_channel_in_temp(gobj, iev_event, kw, src);

    return gobj_publish_event(gobj, iev_event, kw);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_send_message(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    int send_type = (int)kw_get_int(gobj, kw, "__send_type__", priv->send_type, 0);

    switch(send_type) {
        case TYPE_SEND_ALL:
            send_all(gobj, event, kw_incref(kw), src);
            break;

        case TYPE_SEND_ONE_ROTATED:
        default:
            send_one_rotate(gobj, event, kw_incref(kw), src);
            break;
    }
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_send_iev(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    int send_type = (int)kw_get_int(gobj, kw, "__send_type__", priv->send_type, 0);

    switch(send_type) {
        case TYPE_SEND_ALL:
            send_all(gobj, event, kw_incref(kw), src);
            break;

        case TYPE_SEND_ONE_ROTATED:
        default:
            send_one_rotate(gobj, event, kw_incref(kw), src);
            break;
    }
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_drop(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    hgobj channel_gobj = gobj_bottom_gobj(gobj); // See firstly if it's a tube
    if(!channel_gobj && kw) {
        channel_gobj = (hgobj)(size_t)kw_get_int(gobj, kw, "__temp__`channel_gobj", 0, 0);
    }
    if(!channel_gobj && kw) {
        const char *channel = kw_get_str(gobj, kw, "__temp__`channel", "", 0);
        if(!empty_string(channel)) {
            channel_gobj = gobj_child_by_name(gobj, channel);
            if(!channel_gobj) {
                refuse_without_channel(gobj, &priv->no_channel_drops, event, channel, "channel NOT FOUND");
                KW_DECREF(kw)
                return -1;
            }
        }
    }

    BOOL after_tx = kw? kw_get_bool(gobj, kw, "after_tx", 0, 0) : FALSE;   // of the transport, goes down

    /*
     *  Only drop one
     */
    if(channel_gobj) {
        end_without_channel(gobj, &priv->no_channel_drops,
            "Drops of a channel not found ended", "a channel found to drop");
        if(gobj_read_bool_attr(channel_gobj, "opened")) {
            gobj_send_event(channel_gobj, EV_DROP, json_pack("{s:b}", "after_tx", after_tx), gobj);
        }
        KW_DECREF(kw)
        return 0;
    }

    /*
     *  Drop all
     */
    gobj_log_debug(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INFO,
        "msg",          "%s", "Dropping all channels",
        NULL
    );

    json_t *jn_filter = json_pack("{s:s}",
        "__gclass_name__", C_CHANNEL
    );
    hgobj child = gobj_first_child(gobj);
    while(child) {
        if(gobj_match_gobj(child, json_incref(jn_filter))) {
            if(gobj_read_bool_attr(child, "opened")) {
                gobj_send_event(child, EV_DROP, json_pack("{s:b}", "after_tx", after_tx), gobj);
            }
        }
        child = gobj_next_child(child);
    }
    JSON_DECREF(jn_filter)

    JSON_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  This event comes from clisrv TCP gobjs
 *  that haven't found a free server link.
 ***************************************************************************/
PRIVATE int ac_stopped(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    JSON_DECREF(kw)

    if(gobj_is_volatil(src)) {
        gobj_destroy(src);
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
    .mt_destroy = mt_destroy,
    .mt_start = mt_start,
    .mt_stop = mt_stop,
    .mt_stats = mt_stats,
    .mt_child_added = mt_child_added,
};

/*---------------------------------------------*
 *              Local methods table
 *---------------------------------------------*/
PRIVATE LMETHOD lmt[] = {
    {"channels_opened",         channels_opened,   0},
    {0, 0, 0}
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_IOGATE);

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
        {EV_ON_MESSAGE,         ac_on_message,      0},
        {EV_SEND_MESSAGE,       ac_send_message,    0},
        {EV_ON_IEV_MESSAGE,     ac_on_iev_message,  0},
        {EV_SEND_IEV,           ac_send_iev,        0},
        {EV_ON_COMMAND,         ac_on_message,      0},
        {EV_ON_ID,              ac_on_message,      0},
        {EV_ON_ID_NAK,          ac_on_message,      0},
        {EV_DROP,               ac_drop,            0},
        {EV_ON_OPEN,            ac_on_open,         0},
        {EV_ON_CLOSE,           ac_on_close,        0},
        {EV_STOPPED,            ac_stopped,         0},
        {0,0,0}
    };

    states_t states[] = {
        {ST_IDLE,               st_idle},
        {0, 0}
    };

    event_type_t event_types[] = {
        {EV_ON_MESSAGE,             EVF_OUTPUT_EVENT},
        {EV_SEND_MESSAGE,           0},
        {EV_SEND_IEV,               0},
        {EV_ON_IEV_MESSAGE,         0},
        {EV_ON_COMMAND,             0},
        {EV_DROP,                   0},

        {EV_ON_ID,                  EVF_OUTPUT_EVENT},
        {EV_ON_ID_NAK,              EVF_OUTPUT_EVENT},
        {EV_ON_OPEN,                EVF_OUTPUT_EVENT},
        {EV_ON_CLOSE,               EVF_OUTPUT_EVENT},


        // internal
        {EV_STOPPED,                0},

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
        lmt,
        attrs_table,
        sizeof(PRIVATE_DATA),
        0,  // authz_table,
        command_table,  // command_table,
        s_user_trace_level,
        gcflag_no_check_output_events   // gcflag_t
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
PUBLIC int register_c_iogate(void)
{
    return create_gclass(C_IOGATE);
}
