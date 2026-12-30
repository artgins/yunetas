/***********************************************************************
 *          c_perf_replica.c
 *          Perf_replica GClass.
 *
 *          Benchmark of a live replica (DESIGN-live-replica.md of
 *          timeranger2): what follows a store costs, and how far behind it
 *          is. perf_replica.py runs three processes of this program, as in a
 *          real node and in its keeper:
 *            role `store`    a C_TRANGER with a journal, and this gclass
 *                            writes `rate` records each second in `keys`
 *                            keys: as many devices that say where they are
 *            role `sender`   a C_REPLICA_SENDER
 *            role `keeper`   a C_ARCHIVE_KEEPER with replicas
 *          Each process says a line of JSON each second:
 *            all         now_ms, cpu_s (since its start), rss_mb, late_ms (the
 *                        most that a tick came late in that second)
 *            `store`     records, done (it does not write any more),
 *                        round_ms and round_files (the last round of the
 *                        journal, and the time that it stopped the yuno)
 *            `sender`    acks (instants that the keeper said to have in its
 *                        disk), ack_ms (the sum of their ages when it said
 *                        it), behind_ms (the most that the replica lacked),
 *                        even (the keeper has all)
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>
#include <stdio.h>
#include <sys/resource.h>
#include "c_perf_replica.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define TICK_MS         50
#define TOPIC_NAME      "tracks"
#define KEYS_IN_A_TICK  500     // of the first record of each key

/***************************************************************************
 *              Structures
 ***************************************************************************/

/***************************************************************************
 *              Prototypes
 ***************************************************************************/

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
PRIVATE json_int_t answered_t = 0;      // the last instant that the keeper has, 0 none
PRIVATE json_int_t answers = 0;
PRIVATE json_int_t answers_ms = 0;
PRIVATE json_int_t behind_ms = 0;
PRIVATE BOOL answered_even = FALSE;

PRIVATE json_t *cmd_help(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_authzs(hgobj gobj, const char *cmd, json_t *kw, hgobj src);

PRIVATE sdata_desc_t pm_help[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "cmd",          0,              0,          "command about you want help."),
SDATAPM (DTP_INTEGER,   "level",        0,              0,          "command search level in childs"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_authzs[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "authz",        0,              0,          "permission to search"),
SDATAPM (DTP_STRING,    "service",      0,              0,          "Service where to search the permission. If empty print all service's permissions"),
SDATA_END()
};

PRIVATE const char *a_help[] = {"h", "?", 0};

PRIVATE sdata_desc_t command_table[] = {
/*-CMD---type-----------name----------------alias---------------items-----------json_fn---------description---------- */
SDATACM (DTP_SCHEMA,    "help",             a_help,             pm_help,        cmd_help,       "Command's help"),
SDATACM2 (DTP_SCHEMA,   "authzs",           0,                  0,              pm_authzs,      cmd_authzs,     "Authorization's help"),
SDATA_END()
};

/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type--------name----------------flag----------------default-----description---------- */
SDATA (DTP_POINTER, "subscriber",       0,                  0,          "Subscriber of output-events"),
SDATA (DTP_STRING,  "role",             SDF_RD,             "",         "store, sender or keeper"),
SDATA (DTP_STRING,  "path",             SDF_RD,             "",         "Of the store: its directory"),
SDATA (DTP_STRING,  "journal_directory",SDF_RD,             "",         "Of the store: its journal. Empty: none, to know what the journal costs"),
SDATA (DTP_INTEGER, "keys",             SDF_RD,             "10000",    "Of the store: how many keys"),
SDATA (DTP_INTEGER, "rate",             SDF_RD,             "10000",    "Of the store: records in each second, one key after another"),
SDATA (DTP_INTEGER, "seconds",          SDF_RD,             "75",       "Of the store: how long it writes"),
SDATA_END()
};

/*---------------------------------------------*
 *      GClass trace levels
 *---------------------------------------------*/
enum {
    TRACE_USER = 0x0001,
};
PRIVATE const trace_level_t s_user_trace_level[16] = {
{"trace_user",      "Trace user description"},
{0, 0},
};

/*---------------------------------------------*
 *      GClass authz levels
 *---------------------------------------------*/
PRIVATE sdata_desc_t authz_table[] = {
/*-AUTHZ-- type---------name----------------flag----alias---items---description--*/
SDATA_END()
};

/*---------------------------------------------*
 *              Private data
 *---------------------------------------------*/
typedef struct _PRIVATE_DATA {
    hgobj timer;
    hgobj gobj_store;
    const char *role;
    json_int_t keys;
    json_int_t rate;
    json_int_t seconds;
    json_int_t records;
    json_int_t begin_ms;        // monotonic: it writes at `rate` since then
    json_int_t tick_ms;         // monotonic, of the last tick
    json_int_t late_ms;
    uint64_t t_say;
    BOOL done;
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

    priv->timer = gobj_create_pure_child(gobj_name(gobj), C_TIMER0, 0, gobj);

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
     *  Do copy of heavy used parameters, for quick access.
     *  HACK The writable attributes must be repeated in mt_writing method.
     */
    SET_PRIV(role,      gobj_read_str_attr)
    SET_PRIV(keys,      gobj_read_integer_attr)
    SET_PRIV(rate,      gobj_read_integer_attr)
    SET_PRIV(seconds,   gobj_read_integer_attr)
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

    if(strcmp(priv->role, "store") == 0) {
        priv->gobj_store = gobj_create_service("store", C_TRANGER, json_pack("{s:s, s:b, s:s}",
            "path", gobj_read_str_attr(gobj, "path"),
            "master", 1,
            "journal_directory", gobj_read_str_attr(gobj, "journal_directory")
        ), gobj_yuno());
        gobj_start(priv->gobj_store);
        tranger2_create_topic(gobj_read_pointer_attr(priv->gobj_store, "tranger"), TOPIC_NAME, "id", "tm",
            json_pack("{s:s}", "filename_mask", "%Y-%m-%d"), sf_string_key, json_object(), 0);
    }
    priv->tick_ms = (json_int_t)time_in_milliseconds_monotonic();
    priv->t_say = start_msectimer(1000);
    set_timeout_periodic0(priv->timer, TICK_MS);
    return 0;
}

/***************************************************************************
 *      Framework Method pause
 ***************************************************************************/
PRIVATE int mt_pause(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    clear_timeout0(priv->timer);
    if(priv->gobj_store) {
        gobj_stop(priv->gobj_store);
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

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_authzs(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    KW_INCREF(kw)
    json_t *jn_resp = gobj_build_authzs_doc(gobj, cmd, kw);
    return msg_iev_build_response(
        gobj,
        0,
        0,
        0,
        jn_resp,
        kw  // owned
    );
}




                    /***************************
                     *      Local Methods
                     ***************************/




/***************************************************************************
 *  A record as a device sends it: 13 fields, about 230 bytes of json
 ***************************************************************************/
PRIVATE int write_record(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char id[32];
    json_int_t n = priv->records++;
    snprintf(id, sizeof(id), "8600000%08d", (int)(n % priv->keys));
    json_t *jn_record = json_pack(
        "{s:s, s:I, s:I, s:f, s:f, s:i, s:i, s:i, s:b, s:s, s:{s:i, s:i, s:s}}",
        "id", id,
        "n", n,
        "tm", (json_int_t)time_in_seconds(),
        "latitude", 40.416775 + (double)(n % 1000000)/1000000,
        "longitude", -3.703790,
        "speed", 87,
        "heading", 270,
        "altitude", 655,
        "gps_fixed", 1,
        "event", "TRACKING",
        "io",
            "battery", 4100,
            "odometer", 123456,
            "status", "moving"
    );
    md2_record_ex_t md = {0};
    return tranger2_append_record(
        gobj_read_pointer_attr(priv->gobj_store, "tranger"), TOPIC_NAME, 0, 0, &md, jn_record
    );
}

/***************************************************************************
 *  The first record of each key, and then `rate` in each second
 ***************************************************************************/
PRIVATE void write_records(hgobj gobj, json_int_t now_ms)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_int_t due = KEYS_IN_A_TICK;
    if(priv->begin_ms > 0) {
        due = (now_ms - priv->begin_ms)*priv->rate/1000 - (priv->records - priv->keys);
        if(now_ms - priv->begin_ms >= priv->seconds*1000) {
            priv->done = TRUE;
        }
    } else if(priv->records + due > priv->keys) {
        due = priv->keys - priv->records;
        priv->begin_ms = now_ms;
    }
    while(due-- > 0) {
        if(write_record(gobj) < 0) {
            priv->done = TRUE;
            break;  // Error already logged
        }
    }
}

/***************************************************************************
 *  See main.c: with each message of the keeper
 ***************************************************************************/
PUBLIC void perf_replica_answered(json_int_t stored_t, BOOL even)
{
    answered_even = even;
    if(stored_t <= answered_t) {
        return;
    }
    json_int_t now = (json_int_t)time_in_milliseconds();
    if(answered_t > 0) {
        behind_ms = MAX(behind_ms, now - answered_t);
    }
    answers++;
    answers_ms += now - stored_t;
    answered_t = stored_t;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_int_t rss_mb(void)
{
    long pages = 0;
    FILE *file = fopen("/proc/self/statm", "r");
    if(!file) {
        return 0;
    }
    if(fscanf(file, "%*d %ld", &pages) != 1) {
        pages = 0;
    }
    fclose(file);
    return (json_int_t)pages*sysconf(_SC_PAGESIZE)/(1024*1024);
}

/***************************************************************************
 *  The line of a second
 ***************************************************************************/
PRIVATE void say_second(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    struct rusage usage;
    getrusage(RUSAGE_SELF, &usage);
    double cpu_s = (double)(usage.ru_utime.tv_sec + usage.ru_stime.tv_sec) +
        (double)(usage.ru_utime.tv_usec + usage.ru_stime.tv_usec)/1000000;
    json_t *jn_line = json_pack("{s:s, s:I, s:f, s:I, s:I}",
        "role", priv->role,
        "now_ms", (json_int_t)time_in_milliseconds(),
        "cpu_s", cpu_s,
        "rss_mb", rss_mb(),
        "late_ms", priv->late_ms
    );
    priv->late_ms = 0;

    if(priv->gobj_store) {
        json_t *jn_resp = gobj_command(priv->gobj_store, "journal-info", json_object(), gobj);
        json_t *jn_journal = json_object_get(json_object_get(jn_resp, "data"), "journal");
        json_object_update_new(jn_line, json_pack("{s:I, s:b, s:f, s:I}",
            "records", priv->records,
            "done", priv->done,
            "round_ms", (double)json_integer_value(json_object_get(jn_journal, "round_us"))/1000,
            "round_files", json_integer_value(json_object_get(jn_journal, "round_files"))
        ));
        JSON_DECREF(jn_resp)
    } else if(strcmp(priv->role, "sender") == 0) {
        json_object_update_new(jn_line, json_pack("{s:I, s:I, s:I, s:b}",
            "acks", answers,
            "ack_ms", answers_ms,
            "behind_ms", behind_ms,
            "even", answered_even
        ));
        answers = 0;
        answers_ms = 0;
        behind_ms = 0;
    }
    char *line = json_dumps(jn_line, JSON_COMPACT|JSON_REAL_PRECISION(9));
    if(line) {
        printf("%s\n", line);
        fflush(stdout);
        GBMEM_FREE(line)
    }
    JSON_DECREF(jn_line)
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

    json_int_t now_ms = (json_int_t)time_in_milliseconds_monotonic();
    priv->late_ms = MAX(priv->late_ms, now_ms - priv->tick_ms - TICK_MS);
    if(priv->gobj_store && !priv->done) {
        write_records(gobj, now_ms);
    }
    if(test_msectimer(priv->t_say)) {
        priv->t_say = start_msectimer(1000);
        say_second(gobj);
    }
    priv->tick_ms = now_ms;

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
    .mt_play    = mt_play,
    .mt_pause   = mt_pause,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_PERF_REPLICA);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/

/***************************************************************************
 *          Create the GClass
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
        {EV_TIMEOUT_PERIODIC,       ac_timeout,             0},
        {EV_STOPPED,                0,                      0},     // the timer
        {0,0,0}
    };

    states_t states[] = {
        {ST_IDLE,       st_idle},
        {0, 0}
    };

    /*------------------------*
     *      Events
     *------------------------*/
    event_type_t event_types[] = {
        {EV_TIMEOUT_PERIODIC,       0},
        {EV_STOPPED,                0},
        {NULL, 0}
    };

    /*----------------------------------------*
     *          Register GClass
     *----------------------------------------*/
    __gclass__ = gclass_create(
        gclass_name,
        event_types,
        states,
        &gmt,
        0, // local methods
        attrs_table,
        sizeof(PRIVATE_DATA),
        authz_table,
        command_table,
        s_user_trace_level,
        0 // gcflags
    );
    if(!__gclass__) {
        return -1;
    }

    return 0;
}

/***************************************************************************
 *              Public access
 ***************************************************************************/
PUBLIC int register_c_perf_replica(void)
{
    return create_gclass(C_PERF_REPLICA);
}
