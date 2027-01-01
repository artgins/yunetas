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
 *          3) The reader of a symbolic link, of a fifo and of a directory,
 *             also with `missing_ok`: EV_LOG_ERROR and a WARNING. The user of
 *             the web server owns the directory of the logs. Up to 7.46.0 a
 *             link there gave another file to the report, and a fifo stopped
 *             the yuno (this test, at its deadline).
 *
 *          Copyright (c) 2026-2027, ArtGins.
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

#define NGINX_TREE      "/yuneta/bin/nginx/"
#define TREE_FILES      4       // access, error, and the '.1' of each

/***************************************************************************
 *              Structures
 ***************************************************************************/

/*
 *  The files that the reader must not read. What it logs is checked by the
 *  expected log of the test.
 */
typedef struct {
    const char *name;
    const char *path;
    BOOL missing_ok;
    const char *done;
} reader_case_t;

PRIVATE const reader_case_t reader_cases[] = {
    {"reader_missing_ok",   BASE "/logs/missing.log",   TRUE,
        "missing_ok: the missing file is published, not logged"},
    {"reader",              BASE "/logs/missing.log",   FALSE,
        "no missing_ok: the missing file is published and logged"},
    {"reader_link",         BASE "/logs/link.log",      TRUE,
        "a symbolic link is not followed: published and logged"},
    {"reader_fifo",         BASE "/logs/fifo.log",      TRUE,
        "a fifo is not waited for: published and logged"},
    {"reader_directory",    BASE "/logs/directory.log", TRUE,
        "a directory is not read: published and logged"},
    {0}
};

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE int check_default_files(hgobj gobj, const char *what);
PRIVATE int start_reader(hgobj gobj, int reader_case);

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
    int reader_case;    // index of reader_cases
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
 *  A reader of a file that it must not read
 ***************************************************************************/
PRIVATE int start_reader(hgobj gobj, int reader_case)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->reader_case = reader_case;
    priv->reader = gobj_create(
        reader_cases[reader_case].name,
        C_LOG_READER,
        json_pack("{s:s, s:b}",
            "path", reader_cases[reader_case].path,
            "missing_ok", reader_cases[reader_case].missing_ok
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
     *  2) and 3) The reader of a file that it must not read
     */
    start_reader(gobj, 0);

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The reader published its failure. What it logged is checked by the
 *  expected log of the test.
 ***************************************************************************/
PRIVATE int ac_log_error(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_log_info(gobj, 0,
        "msgset",       "%s", MSGSET_INFO,
        "msg",          "%s", reader_cases[priv->reader_case].done,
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
 *  The reader of these files publishes EV_LOG_ERROR, nothing else
 ***************************************************************************/
PRIVATE int ac_log_unexpected(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INTERNAL,
        "msg",          "%s", "The reader of a file that it must not read published something else",
        "case",         "%s", reader_cases[((PRIVATE_DATA *)gobj_priv_data(gobj))->reader_case].name,
        "event",        "%s", event,
        NULL
    );

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Destroy the reader: start the one of the next case, or end the test
 ***************************************************************************/
PRIVATE int ac_next_reader(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->reader) {
        gobj_stop(priv->reader);
        gobj_destroy(priv->reader);
        priv->reader = 0;
    }

    if(reader_cases[priv->reader_case + 1].name) {
        start_reader(gobj, priv->reader_case + 1);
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
