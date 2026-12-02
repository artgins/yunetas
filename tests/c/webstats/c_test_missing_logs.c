/***********************************************************************
 *          c_test_missing_logs.c
 *
 *          Which missing log files webstats reports.
 *
 *          1) The tree that the web server choice requires. With no paths
 *             configured, `list-sources` says of each file of the two
 *             standard trees whether it may be missing (`missing_ok`). The
 *             tree of the server that the choice file names must be there,
 *             the other may be missing, and with no choice file neither is
 *             required. The file is read as the yuneta-webserver wrapper
 *             reads it: a word that is not "openresty" is nginx.
 *          2) The reader. A C_LOG_READER of a file that does not exist
 *             publishes EV_LOG_ERROR. With `missing_ok` it logs nothing,
 *             without it the WARNING "Cannot open log file". Up to 7.32.12
 *             every missing file was that WARNING, so a node that runs one
 *             web server had it every day for the tree of the other one.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <c_log_reader.h>
#include <c_webstats.h>
#include "c_test_missing_logs.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define BASE            "/tmp/test_webstats_missing_logs"
#define CHOICE_FILE     BASE "/webserver"
#define MISSING_LOG     BASE "/logs/missing.log"

#define NGINX_TREE      "/yuneta/bin/nginx/"
#define OPENRESTY_TREE  "/yuneta/bin/openresty/"
#define TREE_FILES      8       // access, error, and the '.1' of each, in two trees

/***************************************************************************
 *              Structures
 ***************************************************************************/

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE int write_choice(hgobj gobj, const char *content);
PRIVATE int check_required_tree(hgobj gobj, const char *required, const char *what);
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
 *  Write the web server choice of the test
 ***************************************************************************/
PRIVATE int write_choice(hgobj gobj, const char *content)
{
    FILE *file = fopen(CHOICE_FILE, "w");
    if(!file) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot write the web server choice of the test",
            "path",         "%s", CHOICE_FILE,
            NULL
        );
        return -1;
    }
    fputs(content, file);
    fclose(file);
    return 0;
}

/***************************************************************************
 *  list-sources says that the files of the `required` tree must be there
 *  and those of the other tree may be missing. NULL: neither is required.
 ***************************************************************************/
PRIVATE int check_required_tree(hgobj gobj, const char *required, const char *what)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_resp = gobj_command(priv->webstats, "list-sources", 0, gobj);

    int files = 0;
    int wrong = 0;
    size_t idx;
    json_t *jn_row;
    json_array_foreach(kw_get_list(gobj, jn_resp, "data", 0, KW_REQUIRED), idx, jn_row) {
        const char *path = kw_get_str(gobj, jn_row, "path", "", KW_REQUIRED);
        const char *tree;
        if(strncmp(path, NGINX_TREE, strlen(NGINX_TREE))==0) {
            tree = "nginx";
        } else if(strncmp(path, OPENRESTY_TREE, strlen(OPENRESTY_TREE))==0) {
            tree = "openresty";
        } else {
            continue;   // not a file of the standard trees
        }
        files++;
        BOOL must_be_there = (required && strcmp(tree, required)==0)? TRUE:FALSE;
        BOOL missing_ok = kw_get_bool(gobj, jn_row, "missing_ok", 0, KW_REQUIRED);
        if(missing_ok == must_be_there) {
            wrong++;
        }
    }
    JSON_DECREF(jn_resp)

    if(files != TREE_FILES || wrong != 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "list-sources: wrong missing_ok of the standard trees",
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
     *  1) The tree that the web server choice requires
     */
    write_choice(gobj, "openresty\n");
    check_required_tree(gobj, "openresty",
        "openresty named: its tree must be there, the nginx tree may be missing"
    );

    write_choice(gobj, "  NGINX \n");
    check_required_tree(gobj, "nginx",
        "nginx named: its tree must be there, the openresty tree may be missing"
    );

    write_choice(gobj, "apache\n");
    check_required_tree(gobj, "nginx",
        "a word that is not openresty is nginx, as yuneta-webserver reads it"
    );

    unlink(CHOICE_FILE);
    check_required_tree(gobj, NULL,
        "no choice file: neither tree is required"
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
