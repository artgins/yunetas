/***********************************************************************
 *          C_MQIOGATE.C
 *          Mqiogate GClass.
 *
 *          Multiple Persistent Queue IOGate
 *
 *   WARNING no puede tener hijos distintos a clase C_QIOGATE
 *
 *          Copyright (c) 2019 Niyamaka.
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>

#include <gobj.h>
#include <g_ev_kernel.h>
#include <g_st_kernel.h>
#include <helpers.h>
#include <command_parser.h>
#include <stats_parser.h>
#include "msg_ievent.h"
#include "c_iogate.h"
#include "c_qiogate.h"
#include "c_mqiogate.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/

/***************************************************************************
 *              Structures
 ***************************************************************************/

/***************************************************************************
 *              Prototypes
 ***************************************************************************/


/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
PRIVATE json_t *cmd_help(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_view_channels(hgobj gobj, const char *cmd, json_t *kw, hgobj src);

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
SDATAPM (DTP_BOOLEAN,   "opened",       0,                  0,          "Channel opened"),
SDATA_END()
};


PRIVATE sdata_desc_t command_table[] = {
/*-CMD---type-----------name----------------alias-------items-----------json_fn---------description---------- */
SDATACM (DTP_SCHEMA,    "help",             a_help,     pm_help,        cmd_help,       "Command's help"),
SDATACM2(DTP_SCHEMA,    "view-channels",    SDF_AUTHZ_X,0,pm_channel,   cmd_view_channels,"View channels."),
SDATA_END()
};


/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type------------name----------------flag------------------------default---------description---------- */
SDATA (DTP_STRING,      "method",           SDF_RD,                     "lastdigits", "Method to select the child to send the message ('lastdigits' | 'broadcast'). Default 'lastdigits': partition by 'digits' last digits of kw[key] (decimal or hex, auto). 'broadcast': fan out the message to every C_QIOGATE child (independent persistent queues, each survives the others' outages)."),
SDATA (DTP_INTEGER,     "digits",           SDF_RD|SDF_STATS,           "1",              "Digits to calculate output"),

SDATA (DTP_STRING,      "key",              SDF_RD,                     "id",           "field of kw to obtain the index to child to send message. It must be a numeric value, and the last digit is used to index the child, so you can have until 10 children with the default method."),
SDATA (DTP_POINTER,     "user_data",        0,                          0,              "user data"),
SDATA (DTP_POINTER,     "user_data2",       0,                          0,              "more user data"),
SDATA (DTP_POINTER,     "subscriber",       0,                          0,              "subscriber of output-events. Not a child gobj."),
SDATA_END()
};

/*---------------------------------------------*
 *      GClass trace levels
 *---------------------------------------------*/
enum {
    TRACE_MESSAGES = 0x0001,
};
PRIVATE const trace_level_t s_user_trace_level[16] = {
{"messages",                "Trace messages"},
{0, 0},
};


/*---------------------------------------------*
 *              Private data
 *---------------------------------------------*/
typedef struct _PRIVATE_DATA {
    const char *method;
    const char *key;
    unsigned digits;
    int n_children;
    json_t *broadcasts;     // {"<n>": {"left", "result", "ack"}}: broadcasts whose sender waits for the disk
    json_int_t last_broadcast;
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
    // WARNING no puede tener hijos distintos a clase C_QIOGATE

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
    SET_PRIV(key,           gobj_read_str_attr)
    SET_PRIV(method,        gobj_read_str_attr)
    SET_PRIV(digits,        gobj_read_integer_attr)

    priv->broadcasts = json_object();
}

/***************************************************************************
 *      Framework Method writing
 ***************************************************************************/
PRIVATE void mt_writing(hgobj gobj, const char *path)
{
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    JSON_DECREF(priv->broadcasts)
}

/***************************************************************************
 *      Framework Method start
 ***************************************************************************/
PRIVATE int mt_start(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_filter = json_pack("{s:s}",
        "__gclass_name__", C_QIOGATE
    );
    json_t *dl_children = gobj_match_children(gobj, jn_filter);
    priv->n_children = json_array_size(dl_children);
    gobj_free_iter(dl_children);

    if(!priv->n_children) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_CONFIGURATION,
            "msg",          "%s", "NO CHILDS of C_QIOGATE gclass",
            NULL
        );
    }

    if(empty_string(priv->key)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_CONFIGURATION,
            "msg",          "%s", "key EMPTY",
            "method",       "%s", priv->method,
            "key",          "%s", priv->key,
            NULL
        );
    }

    return 0;
}

/***************************************************************************
 *      Framework Method stop
 ***************************************************************************/
PRIVATE int mt_stop(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_object_clear(priv->broadcasts);    // never answered: their senders send them again

    return 0;
}

/***************************************************************************
 *      Framework Method stats
 ***************************************************************************/
PRIVATE json_t *mt_stats(hgobj gobj, const char *stats, json_t *kw, hgobj src)
{
    json_t *jn_stats = json_object();

    json_t *jn_filter = json_pack("{s:s}",
        "__gclass_name__", C_QIOGATE
    );
    json_t *dl_children = gobj_match_children(gobj, jn_filter);

    int idx; json_t *jn_child;
    json_array_foreach(dl_children, idx, jn_child) {
        hgobj child = (hgobj)(size_t)json_integer_value(jn_child);
        KW_INCREF(kw)
        json_t *jn_stats_child = build_stats(
            child,
            stats,
            kw,     // owned
            src
        );
        json_object_set_new(jn_stats, gobj_name(child), jn_stats_child);
    }

    gobj_free_iter(dl_children);
    KW_DECREF(kw)

    return build_command_response(
        gobj,
        0,          // result
        0,          // jn_comment
        0,          // jn_schema
        jn_stats     // jn_data, owned
    );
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
 *
 ***************************************************************************/
PRIVATE json_t *cmd_view_channels(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    json_t *jn_resp = json_array();
    /*
     *  Guarda lista de hijos con queue para las estadísticas
     */
    json_t *jn_filter = json_pack("{s:s}",
        "__gclass_name__", C_IOGATE
    );
    json_t *dl_children = gobj_match_children_tree(gobj, jn_filter);

    int idx; json_t *jn_child;
    json_array_foreach(dl_children, idx, jn_child) {
        hgobj child = (hgobj)(size_t)json_integer_value(jn_child);
        json_t *r = gobj_command(child, "view-channels", kw_incref(kw), gobj);
        json_t *data = kw_get_dict_value(gobj, r, "data", 0, 0);
        if(data) {
            json_array_append(jn_resp, data);
        }
        json_decref(r);
    }
    gobj_free_iter(dl_children);

    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: %d channels",
            gobj_yuno_role_plus_name(),
            (int)json_array_size(jn_resp)
        ),
        0,
        jn_resp,
        kw  // owned
    );
}




            /***************************
             *      Local Methods
             ***************************/




            /***************************
             *      Actions
             ***************************/




/***************************************************************************
 *  A broadcast whose sender waits for the disk (`__temp__`ack`, see
 *  c_qiogate.h): it is in the disk when ALL its queues have it there. Each
 *  child gets an `ack` of this gate, the number of the broadcast, in a kw of
 *  its own: the sender's is not changed.
 *
 *  Return the kw for the children, YOURS. `key` is empty if nobody waits.
 ***************************************************************************/
PRIVATE json_t *new_broadcast(
    hgobj gobj,
    json_t *kw, // owned
    char *key,
    size_t key_size
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    key[0] = 0;

    json_t *jn_ack = kw_get_dict_value(gobj, kw, "__temp__`ack", 0, 0);
    if(json_absent(jn_ack)) {
        return kw;
    }

    snprintf(key, key_size, "%"JSON_INTEGER_FORMAT, ++priv->last_broadcast);
    json_object_set_new(priv->broadcasts, key,
        json_pack("{s:i, s:i, s:O}", "left", priv->n_children, "result", 0, "ack", jn_ack)
    );

    json_t *kw_children = kw_twin(gobj, kw);
    json_t *jn_temp = json_copy(json_object_get(kw_children, "__temp__"));
    json_object_set_new(jn_temp, "ack", json_string(key));
    json_object_set_new(kw_children, "__temp__", jn_temp);
    KW_DECREF(kw)
    return kw_children;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_send_message(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->n_children <= 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "C_QIOGATE WITHOUT destine",
            NULL
        );
        KW_DECREF(kw)
        return -1;
    }

    SWITCHS(priv->method) {
        CASES("broadcast")
            /*
             *  Fan out the event to every C_QIOGATE child.  Each child
             *  owns its own persistent queue, so a downstream outage on
             *  one branch does not back-pressure the others.  Returns
             *  the last non-zero rc from gobj_send_event, or 0 if all
             *  succeeded.
             */
            {
                int rc = 0;
                int n = priv->n_children;
                char broadcast[32];
                kw = new_broadcast(gobj, kw, broadcast, sizeof(broadcast));
                for(int i = 1; i <= n; i++) {
                    hgobj child = gobj_child_by_index(gobj, i);
                    if(!child) {
                        continue;
                    }
                    if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
                        gobj_trace_msg(gobj,
                            "MQIOGATE broadcast ==> %s",
                            gobj_short_name(child)
                        );
                    }
                    KW_INCREF(kw)
                    int r = gobj_send_event(child, event, kw, gobj);
                    if(r < 0) {
                        rc = r;
                    }
                }
                if(rc < 0 && !empty_string(broadcast)) {
                    json_object_del(priv->broadcasts, broadcast);   // the sender hears it here
                }
                KW_DECREF(kw)
                return rc;
            }
        CASES("lastdigits")
        DEFAULTS
            /*
             *  Partition: select ONE child by hashing the last 'digits'
             *  of kw[key] modulo n_children.  Used for sharding /
             *  load distribution.
             */
            {
                hgobj gobj_dst = 0;
                const char *id = "";
                int idx = 0;
                int digits = priv->digits;
                id = kw_get_str(gobj, kw, priv->key, "", KW_REQUIRED);
                int len = strlen(id);
                if(len > 0) {
                    if(digits > len) {
                        digits = len;
                    }
                    char *s = (char *)id + len - digits;
                    if(all_numbers(s)) {
                        idx = atoi(s);
                    } else {
                        idx = (int)strtol(s, NULL, 16);
                    }
                } else {
                    gobj_log_error(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_CONFIGURATION,
                        "msg",          "%s", "key value WITHOUT LENGTH",
                        "method",       "%s", priv->method,
                        "key",          "%s", priv->key,
                        NULL
                    );
                }
                idx = idx % priv->n_children;
                if(idx < 0) {
                    idx = 0;
                }

                gobj_dst = gobj_child_by_index(gobj, idx+1);
                if(!gobj_dst) {
                    gobj_log_error(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_INTERNAL,
                        "msg",          "%s", "C_QIOGATE destine NOT FOUND",
                        NULL
                    );
                    KW_DECREF(kw)
                    return -1;
                }

                if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
                    gobj_trace_msg(gobj,
                        "MQIOGATE %s (idx %d, value '%s') ==> %s",
                        priv->key, idx, id, gobj_short_name(gobj_dst)
                    );
                }

                return gobj_send_event(gobj_dst, event, kw, gobj);
            }
    } SWITCHS_END

    /*  Every CASES returns explicitly above; this fallback only
     *  exists to keep the compiler happy if SWITCHS ever lets a
     *  path through without matching a branch. */
    KW_DECREF(kw)
    return -1;
}

/***************************************************************************
 *  Messages of a queue are in its disk, or not (see c_qiogate.h): to the
 *  subscriber, as from one queue. A broadcast waits for all its queues.
 ***************************************************************************/
PRIVATE int ac_queue_synced(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(strcmp(priv->method, "broadcast") != 0) {
        return gobj_publish_event(gobj, EV_QUEUE_SYNCED, kw);   // reuse kw
    }

    json_int_t result = kw_get_int(gobj, kw, "result", -1, KW_REQUIRED);
    json_t *jn_saved = json_array();
    json_t *jn_lost = json_array();
    int idx; json_t *jn_key;
    json_array_foreach(json_object_get(kw, "acks"), idx, jn_key) {
        const char *key = json_string_value(jn_key);
        json_t *jn_broadcast = key? json_object_get(priv->broadcasts, key) : NULL;
        if(!jn_broadcast) {
            continue;   // a queue refused it: its sender heard it from EV_SEND_MESSAGE
        }
        if(result < 0) {
            json_object_set_new(jn_broadcast, "result", json_integer(result));
        }
        json_int_t left = json_integer_value(json_object_get(jn_broadcast, "left")) - 1;
        json_object_set_new(jn_broadcast, "left", json_integer(left));
        if(left <= 0) {
            BOOL lost = json_integer_value(json_object_get(jn_broadcast, "result")) < 0;
            json_array_append(lost? jn_lost : jn_saved, json_object_get(jn_broadcast, "ack"));
            json_object_del(priv->broadcasts, key);
        }
    }

    if(json_array_size(jn_saved) > 0) {
        gobj_publish_event(gobj, EV_QUEUE_SYNCED,
            json_pack("{s:i, s:O}", "result", 0, "acks", jn_saved)
        );
    }
    if(json_array_size(jn_lost) > 0) {
        gobj_publish_event(gobj, EV_QUEUE_SYNCED,
            json_pack("{s:i, s:O}", "result", -1, "acks", jn_lost)
        );
    }
    JSON_DECREF(jn_saved)
    JSON_DECREF(jn_lost)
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
    .mt_writing = mt_writing,
    .mt_start = mt_start,
    .mt_stop = mt_stop,
    .mt_stats = mt_stats,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_MQIOGATE);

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
        {EV_SEND_MESSAGE,       ac_send_message,        0},
        {EV_QUEUE_SYNCED,       ac_queue_synced,        0},
        {0,0,0}
    };

    states_t states[] = {
        {ST_IDLE,               st_idle},
        {0, 0}
    };

    event_type_t event_types[] = {
        {EV_SEND_MESSAGE,           0},
        {EV_QUEUE_SYNCED,           EVF_OUTPUT_EVENT},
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
        command_table,  // command_table,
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
PUBLIC int register_c_mqiogate(void)
{
    return create_gclass(C_MQIOGATE);
}
