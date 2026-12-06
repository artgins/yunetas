/***********************************************************************
 *          c_test_missing_logs.c
 *
 *          Which missing log files webstats reports.
 *
 *          1) The default files. With no paths configured, `list-sources`
 *             gives the four files of the nginx tree (access, error, and
 *             the '.1' of each), and each one must be there (`missing_ok`
 *             false). Up to 7.34.0 webstats took the openresty tree too,
 *             and a file of the tree that /etc/yuneta/webserver did not
 *             name could be missing.
 *          2) The reader. A C_LOG_READER of a file that does not exist
 *             publishes EV_LOG_ERROR. With `missing_ok` it logs nothing,
 *             without it the WARNING "Cannot open log file".
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>

#include <c_log_reader.h>
#include <c_webstats.h>
#include "c_test_missing_logs.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define BASE            "/tmp/test_webstats_missing_logs"
#define MISSING_LOG     BASE "/logs/missing.log"

#define NGINX_TREE      "/yuneta/bin/nginx/"
#define TREE_FILES      4       // access, error, and the '.1' of each

/***************************************************************************
 *              Structures
 ***************************************************************************/

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE int check_default_files(hgobj gobj, const char *what);
PRIVATE int start_reader(hgobj gobj, BOOL missing_ok);

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
GOBJ_DEFINE_EVENT(EV_START_CHECKS);
GOBJ_DEFINE_EVENT(EV_NEXT_READER);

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
    hgobj webstats;
    hgobj reader;
    BOOL reader_missing_ok;
} PRIVATE_DATA;




                    /******************************
                     *      Framework Methods
                     ******************************/




/***************************************************************************
 *      Framework Method create
 ***************************************************************************/
PRIVATE void mt_create(hgobj gobj)
{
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
    return 0;
}

/***************************************************************************
 *      Framework Method play
 ***************************************************************************/
PRIVATE int mt_play(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->webstats = gobj_find_service("webstats", TRUE);

    /*
     *  The default service plays before webstats: the checks run on the
     *  next cycle, when every service is playing
     */
    gobj_post_event(gobj, EV_START_CHECKS, 0, gobj);

    return 0;
}

/***************************************************************************
 *      Framework Method pause
 ***************************************************************************/
PRIVATE int mt_pause(hgobj gobj)
{
    return 0;
}




                    /***************************
                     *      Local Methods
                     ***************************/




/***************************************************************************
 *  list-sources gives the four files of the nginx tree, each one required,
 *  and no file of another web server
 ***************************************************************************/
PRIVATE int check_default_files(hgobj gobj, const char *what)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_resp = gobj_command(priv->webstats, "list-sources", 0, gobj);

    int files = 0;
    int wrong = 0;
    size_t idx;
    json_t *jn_row;
    json_array_foreach(kw_get_list(gobj, jn_resp, "data", 0, KW_REQUIRED), idx, jn_row) {
        const char *kind = kw_get_str(gobj, jn_row, "kind", "", KW_REQUIRED);
        if(strcmp(kind, "access")!=0 && strcmp(kind, "error")!=0) {
            continue;   // not a log of the web server
        }
        const char *path = kw_get_str(gobj, jn_row, "path", "", KW_REQUIRED);
        files++;
        if(strncmp(path, NGINX_TREE, strlen(NGINX_TREE))!=0) {
            wrong++;
            continue;
        }
        if(kw_get_bool(gobj, jn_row, "missing_ok", 0, KW_REQUIRED)) {
            wrong++;
        }
    }
    JSON_DECREF(jn_resp)

    if(files != TREE_FILES || wrong != 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "list-sources: wrong default files",
            "case",         "%s", what,
            "files",        "%d", files,
            "wrong",        "%d", wrong,
            NULL
        );
        return -1;
    }

    gobj_log_info(gobj, 0,
        "msgset",       "%s", MSGSET_INFO,
        "msg",          "%s", what,
        NULL
    );
    return 0;
}

/***************************************************************************
 *  A reader of a file that does not exist
 ***************************************************************************/
PRIVATE int start_reader(hgobj gobj, BOOL missing_ok)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->reader_missing_ok = missing_ok;
    priv->reader = gobj_create(
        missing_ok? "reader_missing_ok" : "reader",
        C_LOG_READER,
        json_pack("{s:s, s:b}",
            "path", MISSING_LOG,
            "missing_ok", missing_ok
        ),
        gobj
    );
    if(!priv->reader) {
        // Error already logged
        set_yuno_must_die();
        return -1;
    }
    gobj_start(priv->reader);

    return 0;
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  Every service is playing: the checks
 ***************************************************************************/
PRIVATE int ac_start_checks(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    /*
     *  1) The default files: the nginx tree, each file required
     */
    check_default_files(gobj,
        "no path configured: the four files of the nginx tree, each one required"
    );

    /*
     *  2) The reader of a missing file, with missing_ok first
     */
    start_reader(gobj, TRUE);

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The reader of the missing file published its failure. What it logged
 *  is checked by the expected log of the test: nothing with missing_ok,
 *  the WARNING without it.
 ***************************************************************************/
PRIVATE int ac_log_error(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_log_info(gobj, 0,
        "msgset",       "%s", MSGSET_INFO,
        "msg",          "%s", priv->reader_missing_ok?
            "missing_ok: the missing file is published, not logged" :
            "no missing_ok: the missing file is published and logged",
        NULL
    );

    /*
     *  This runs inside the reader's publish: it is destroyed on the next
     *  cycle
     */
    gobj_post_event(gobj, EV_NEXT_READER, 0, gobj);

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The reader of a missing file publishes EV_LOG_ERROR, nothing else
 ***************************************************************************/
PRIVATE int ac_log_unexpected(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INTERNAL,
        "msg",          "%s", "The reader of a missing file published something else",
        "event",        "%s", event,
        NULL
    );

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Destroy the reader: start the one without missing_ok, or end the test
 ***************************************************************************/
PRIVATE int ac_next_reader(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->reader) {
        gobj_stop(priv->reader);
        gobj_destroy(priv->reader);
        priv->reader = 0;
    }

    if(priv->reader_missing_ok) {
        start_reader(gobj, FALSE);
    } else {
        set_yuno_must_die();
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
    .mt_start = mt_start,
    .mt_stop = mt_stop,
    .mt_play = mt_play,
    .mt_pause = mt_pause,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_TEST_MISSING_LOGS);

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
        {EV_START_CHECKS,           ac_start_checks,            0},
        {EV_LOG_ERROR,              ac_log_error,               0},
        {EV_LOG_LINES,              ac_log_unexpected,          0},
        {EV_LOG_EOF,                ac_log_unexpected,          0},
        {EV_NEXT_READER,            ac_next_reader,             0},
        {0,0,0}
    };

    states_t states[] = {
        {ST_IDLE,                   st_idle},
        {0, 0}
    };

    event_type_t event_types[] = {
        {EV_START_CHECKS,   0},
        {EV_LOG_ERROR,      0},
        {EV_LOG_LINES,      0},
        {EV_LOG_EOF,        0},
        {EV_NEXT_READER,    0},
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
PUBLIC int register_c_test_missing_logs(void)
{
    return create_gclass(C_TEST_MISSING_LOGS);
}
