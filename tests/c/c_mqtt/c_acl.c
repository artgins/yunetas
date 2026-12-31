/****************************************************************************
 *          C_ACL.C
 *
 *          Self-contained MQTT broker publish/subscribe ACL enforcement test.
 *
 *          Drives the exact enforcement path a wire PUBLISH/SUBSCRIBE takes:
 *          c_prot_mqtt2 asks the broker over EV_MQTT_ACL_CHECK (0=allow,
 *          -1=deny). This test authors the ACL data model in the broker's
 *          treedb (a group with publish_acl/subscribe_acl patterns + a client
 *          linked to it) and fires EV_MQTT_ACL_CHECK directly at the broker,
 *          asserting the verdict for matching / non-matching topics, the
 *          allow-all fallbacks (enforcement off, group with no patterns),
 *          and the unknown-client deny.
 *
 *          No sockets: the ACL decision is a direct broker event, so the test
 *          is deterministic.
 *
 *          And, with the same broker, `list-queues queue=<name>` of a queue
 *          that cannot be opened answers -1 (up to 7.25.4: 0 and an empty
 *          list); and `list-queues` / `clean-queues` of a store whose topics
 *          cannot be listed answer -1 with a cause of their own.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <unistd.h>
#include <sys/stat.h>
#include <yunetas.h>
#include <c_mqtt_broker.h>
#include <c_prot_mqtt2.h>
#include "c_acl.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define BROKER_SERVICE  "mqtt_broker"
#define TREEDB_SERVICE  "treedb_mqtt_broker"

/*---------------------------------------------*
 *      Attributes (none needed)
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
SDATA_END()
};

/*---------------------------------------------*
 *              Private data
 *---------------------------------------------*/
typedef struct _PRIVATE_DATA {
    hgobj timer;
} PRIVATE_DATA;




                    /***************************
                     *      Helpers
                     ***************************/




/***************************************************************************
 *  Fire EV_MQTT_ACL_CHECK at the broker and compare the verdict.
 *  Returns 0 if the verdict matches `expected` (0=allow / -1=deny),
 *  -1 (and logs an error → fails the test) otherwise.
 ***************************************************************************/
PRIVATE int check_acl(
    hgobj gobj,
    hgobj broker,
    const char *client_id,
    const char *topic,
    const char *access,     // "write" (publish) or "read" (subscribe)
    int expected,
    const char *casename
)
{
    int verdict = gobj_send_event(
        broker,
        EV_MQTT_ACL_CHECK,
        json_pack("{s:s, s:s, s:s}",
            "client_id",    client_id,
            "topic",        topic,
            "access",       access
        ),
        gobj
    );

    if(verdict != expected) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_APP,
            "msg",          "%s", "MQTT ACL enforcement FAILED",
            "case",         "%s", casename,
            "client_id",    "%s", client_id,
            "topic",        "%s", topic,
            "access",       "%s", access,
            "expected",     "%d", expected,
            "got",          "%d", verdict,
            NULL
        );
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  list-queues queue=<name> of a queue that exists and cannot be OPENED
 *  (its keys/ cannot be listed) answers -1. Up to 7.25.4 it ignored the
 *  NULL of tranger2_open_list() and answered 0 with an empty list: an empty
 *  queue. Skipped as root, who lists every directory.
 *  Returns 0 if the answer is -1, -1 (and logs an error: the test fails)
 *  otherwise.
 ***************************************************************************/
PRIVATE int check_list_queues_unopenable(hgobj gobj, hgobj broker)
{
    if(geteuid() == 0) {
        return 0;
    }
    const char *queue = "q_unlistable";
    hgobj gobj_tranger = gobj_find_service("tranger_queues", FALSE);
    json_t *tranger = gobj_tranger? gobj_read_pointer_attr(gobj_tranger, "tranger"): NULL;
    if(!tranger) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_APP,
            "msg",          "%s", "TEST: no tranger of the queues",
            NULL
        );
        return -1;
    }

    /*
     *  A queue with one message, closed, and its keys/ made unlistable
     */
    tranger2_create_topic(tranger, queue, "id", "tm", NULL, sf_string_key,
        json_pack("{s:s, s:I}", "id", "", "tm", (json_int_t)0),
        0
    );
    md2_record_ex_t md = {0};
    tranger2_append_record(tranger, queue, 0, 0, &md,
        json_pack("{s:s, s:I}", "id", "k1", "tm", (json_int_t)1)
    );
    tranger2_close_topic(tranger, queue);
    char keys_dir[PATH_MAX];
    build_path(keys_dir, sizeof(keys_dir),
        kw_get_str(gobj, tranger, "directory", "", KW_REQUIRED), queue, "keys", NULL);

    set_expected_results_unordered(
        "list-queues of a queue that cannot be opened",
        json_pack("[{s:s},{s:s},{s:s},{s:s}]",
            "msg", "Cannot list the keys of the topic",
            "msg", "Cannot open topic: its keys cannot be listed",
            "msg", "Cannot open topic",
            "msg", "topic not found"
        ),
        NULL, NULL, 1
    );
    chmod(keys_dir, 0);
    json_t *response = gobj_command(broker, "list-queues",
        json_pack("{s:s}", "queue", queue), gobj
    );
    chmod(keys_dir, 02770);
    int logs = test_json(NULL);
    set_expected_results(
        "test_mqtt_acl",
        json_array(),   // empty — we expect no errors
        NULL,
        NULL,
        TRUE
    );

    int ret = 0;
    int result = (int)kw_get_int(gobj, response, "result", 0, 0);
    if(result != -1 || logs < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_APP,
            "msg",          "%s", "TEST: list-queues of a queue that cannot be opened did not answer -1",
            "result",       "%d", result,
            "comment",      "%s", kw_get_str(gobj, response, "comment", "", 0),
            "logs",         "%d", logs,
            NULL
        );
        ret = -1;
    }
    JSON_DECREF(response)
    return ret;
}

/***************************************************************************
 *  list-queues (no queue) and clean-queues of a store whose topics cannot
 *  be listed (its directory of mode 0) answer -1 with a cause of their
 *  own, never the last ERROR of the process read back after the listing
 *  returned. Skipped as root, who lists every directory.
 *  Returns 0 if both answers are right, -1 (and logs an error: the test
 *  fails) otherwise.
 ***************************************************************************/
PRIVATE int check_queues_of_unlistable_store(hgobj gobj, hgobj broker)
{
    if(geteuid() == 0) {
        return 0;
    }
    hgobj gobj_tranger = gobj_find_service("tranger_queues", FALSE);
    json_t *tranger = gobj_tranger? gobj_read_pointer_attr(gobj_tranger, "tranger"): NULL;
    if(!tranger) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_APP,
            "msg",          "%s", "TEST: no tranger of the queues",
            NULL
        );
        return -1;
    }
    const char *directory = kw_get_str(gobj, tranger, "directory", "", KW_REQUIRED);
    struct stat st;
    if(stat(directory, &st) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_APP,
            "msg",          "%s", "TEST: cannot stat the store of the queues",
            "path",         "%s", directory,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return -1;
    }

    char expected_comment[256];
    snprintf(expected_comment, sizeof(expected_comment),
        "%s: cannot list the topics of the store, see the log",
        gobj_yuno_role_plus_name());
    char expected_clean[256];
    snprintf(expected_clean, sizeof(expected_clean),
        "%s: cannot list the topics of the store, nothing cleaned, see the log",
        gobj_yuno_role_plus_name());

    const char *commands[2] = {"list-queues", "clean-queues"};
    const char *expected[2] = {expected_comment, expected_clean};
    int ret = 0;
    for(int i=0; i<2; i++) {
        set_expected_results(
            commands[i],
            json_pack("[{s:s}]",
                "msg", "Cannot list the topics of the store"
            ),
            NULL, NULL, 1
        );
        chmod(directory, 0);
        json_t *response = gobj_command(broker, commands[i], json_object(), gobj);
        chmod(directory, st.st_mode & 07777);
        int logs = test_json(NULL);
        set_expected_results(
            "test_mqtt_acl",
            json_array(),   // empty — we expect no errors
            NULL,
            NULL,
            TRUE
        );

        int result = (int)kw_get_int(gobj, response, "result", 0, 0);
        const char *comment = kw_get_str(gobj, response, "comment", "", 0);
        if(result != -1 || logs < 0 || strcmp(comment, expected[i]) != 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_APP,
                "msg",          "%s", "TEST: a store that cannot be listed: wrong answer",
                "command",      "%s", commands[i],
                "result",       "%d", result,
                "comment",      "%s", comment,
                "expected",     "%s", expected[i],
                "logs",         "%d", logs,
                NULL
            );
            ret = -1;
        }
        JSON_DECREF(response)
    }
    return ret;
}

/***************************************************************************
 *  Author the ACL data model in the broker's treedb.
 *
 *    client_groups:
 *      g_limited  publish_acl=["allowed/#"]  subscribe_acl=["sub/+/ok"]
 *      g_open     (no patterns → allow-all)
 *    clients:
 *      c_limited  → g_limited
 *      c_open     → g_open
 *      c_lost     → a group that is not there
 *      c_lost_too → a group that is not there, and g_limited
 *      (c_unknown is intentionally NOT created)
 ***************************************************************************/
PRIVATE int author_acl_model(hgobj gobj, hgobj treedb)
{
    int ret = 0;

    /*
     *  Groups
     */
    json_t *g_limited = gobj_create_node(
        treedb,
        "client_groups",
        json_pack("{s:s, s:s, s:[s], s:[s]}",
            "id",               "g_limited",
            "language",         "en",
            "publish_acl",      "allowed/#",
            "subscribe_acl",    "sub/+/ok"
        ),
        NULL,
        gobj
    );
    json_t *g_open = gobj_create_node(
        treedb,
        "client_groups",
        json_pack("{s:s, s:s, s:[], s:[]}",
            "id",               "g_open",
            "language",         "en",
            "publish_acl",
            "subscribe_acl"
        ),
        NULL,
        gobj
    );

    /*
     *  Clients
     */
    json_t *c_limited = gobj_create_node(
        treedb,
        "clients",
        json_pack("{s:s}", "id", "c_limited"),
        NULL,
        gobj
    );
    json_t *c_open = gobj_create_node(
        treedb,
        "clients",
        json_pack("{s:s}", "id", "c_open"),
        NULL,
        gobj
    );

    if(!g_limited || !g_open || !c_limited || !c_open) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_APP,
            "msg",          "%s", "MQTT ACL test: cannot author treedb nodes",
            NULL
        );
        JSON_DECREF(g_limited)
        JSON_DECREF(g_open)
        JSON_DECREF(c_limited)
        JSON_DECREF(c_open)
        return -1;
    }

    /*
     *  Link each client to its group (hook "clients" on client_groups →
     *  sets the child clients.client_groups fkey, which mqtt_acl_check reads).
     *  link_nodes owns the parent/child records.
     */
    ret += gobj_link_nodes(
        treedb,
        "clients",          // hook (on parent client_groups)
        "client_groups",    // parent topic
        g_limited,          // owned
        "clients",          // child topic
        c_limited,          // owned
        gobj
    );
    ret += gobj_link_nodes(
        treedb,
        "clients",
        "client_groups",
        g_open,             // owned
        "clients",
        c_open,             // owned
        gobj
    );

    if(ret < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_APP,
            "msg",          "%s", "MQTT ACL test: cannot link client to group",
            NULL
        );
    }

    /*
     *  The group of a client was not read (its keys lack a version, a
     *  damaged record): the ref of the client stays, and its group is not
     *  in memory
     */
    json_t *tranger = gobj_read_pointer_attr(treedb, "tranger");
    const char *lost[] = {"c_lost", "c_lost_too", 0};
    for(int i = 0; lost[i]; i++) {
        json_decref(gobj_create_node(treedb, "clients", json_pack("{s:s}", "id", lost[i]), NULL, gobj));
        if(i == 1) {
            ret += gobj_link_nodes(
                treedb,
                "clients",
                "client_groups",
                json_pack("{s:s}", "id", "g_limited"),
                "clients",
                json_pack("{s:s}", "id", lost[i]),
                gobj
            );
        }
        json_t *client = treedb_get_node(tranger, TREEDB_SERVICE, "clients", lost[i]);     // not owned
        ret += json_array_append_new(json_object_get(client, "client_groups"),
            json_string("client_groups^g_lost^clients")
        );
    }
    if(ret < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_APP,
            "msg",          "%s", "MQTT ACL test: cannot make the clients of a lost group",
            NULL
        );
    }
    return ret;
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  Timer fired: broker + treedb are up. Author the model and run the matrix.
 ***************************************************************************/
PRIVATE int ac_run(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    hgobj broker = gobj_find_service(BROKER_SERVICE, TRUE);
    hgobj treedb = gobj_find_service(TREEDB_SERVICE, TRUE);

    if(!broker || !treedb) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_APP,
            "msg",          "%s", "MQTT ACL test: broker/treedb service not found",
            NULL
        );
        set_yuno_must_die();
        JSON_DECREF(kw)
        return -1;
    }

    if(author_acl_model(gobj, treedb) < 0) {
        set_yuno_must_die();
        JSON_DECREF(kw)
        return -1;
    }

    /*-----------------------------------------------------------------*
     *  Enforcement ON (the broker was created with enable_acl=true)
     *-----------------------------------------------------------------*/
    /* publish-side (write) */
    check_acl(gobj, broker, "c_limited", "allowed/data",     "write",  0, "limited: matching publish topic allowed");
    check_acl(gobj, broker, "c_limited", "allowed/a/b/c",    "write",  0, "limited: '#' wildcard publish allowed");
    check_acl(gobj, broker, "c_limited", "allowed",          "write",  0, "limited: '#' matches the parent level too (MQTT spec)");
    check_acl(gobj, broker, "c_limited", "forbidden/data",   "write", -1, "limited: non-matching publish topic DENIED");
    check_acl(gobj, broker, "c_limited", "other",            "write", -1, "limited: unrelated publish topic DENIED");

    /* subscribe-side (read) */
    check_acl(gobj, broker, "c_limited", "sub/x/ok",         "read",   0, "limited: matching subscribe filter allowed");
    check_acl(gobj, broker, "c_limited", "sub/x/bad",        "read",  -1, "limited: non-matching subscribe filter DENIED");

    /* group with no patterns → allow-all (backward compat) */
    check_acl(gobj, broker, "c_open",    "anything/at/all",  "write",  0, "open group (no patterns): publish allow-all");
    check_acl(gobj, broker, "c_open",    "anything/at/all",  "read",   0, "open group (no patterns): subscribe allow-all");

    /* a group that is not there: what it granted is not known, so it is nothing */
    check_acl(gobj, broker, "c_lost",     "anything/at/all", "write", -1, "lost group, no other: publish DENIED");
    check_acl(gobj, broker, "c_lost",     "anything/at/all", "read",  -1, "lost group, no other: subscribe DENIED");
    check_acl(gobj, broker, "c_lost_too", "allowed/data",    "write",  0, "lost group: a pattern of another group allows");
    check_acl(gobj, broker, "c_lost_too", "other",           "write", -1, "lost group: what no other group allows is DENIED");

    /* unknown client with ACL on → deny */
    check_acl(gobj, broker, "c_unknown", "allowed/data",     "write", -1, "unknown client with ACL on DENIED");

    /*-----------------------------------------------------------------*
     *  Enforcement OFF → everything allowed (historical behaviour)
     *-----------------------------------------------------------------*/
    gobj_write_bool_attr(broker, "enable_acl", FALSE);
    check_acl(gobj, broker, "c_limited", "forbidden/data",   "write",  0, "enable_acl off: previously-denied publish now allowed");
    check_acl(gobj, broker, "c_unknown", "forbidden/data",   "write",  0, "enable_acl off: unknown client allowed");
    gobj_write_bool_attr(broker, "enable_acl", TRUE);

    /*-----------------------------------------------------------------*
     *  list-queues of a queue that cannot be opened
     *-----------------------------------------------------------------*/
    check_list_queues_unopenable(gobj, broker);

    /*-----------------------------------------------------------------*
     *  list-queues / clean-queues of a store that cannot be listed
     *-----------------------------------------------------------------*/
    check_queues_of_unlistable_store(gobj, broker);

    set_yuno_must_die();
    JSON_DECREF(kw)
    return 0;
}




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

    /* Give the broker + treedb a moment to finish starting/playing */
    set_timeout(priv->timer, 500);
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
                     *      FSM
                     ***************************/




PRIVATE const GMETHODS gmt = {
    .mt_create  = mt_create,
    .mt_start   = mt_start,
    .mt_stop    = mt_stop,
    .mt_play    = mt_play,
    .mt_pause   = mt_pause,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_ACL);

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

    ev_action_t st_idle[] = {
        {EV_TIMEOUT,    ac_run,     0},
        {0, 0, 0}
    };

    states_t states[] = {
        {ST_IDLE,       st_idle},
        {0, 0}
    };

    event_type_t event_types[] = {
        {EV_TIMEOUT,    0},
        {0, 0}
    };

    __gclass__ = gclass_create(
        gclass_name,
        event_types,
        states,
        &gmt,
        0,              // lmt
        attrs_table,
        sizeof(PRIVATE_DATA),
        0,              // authz_table
        0,              // command_table
        0,              // s_user_trace_level
        0               // gcflag_t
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
PUBLIC int register_c_acl(void)
{
    return create_gclass(C_ACL);
}
