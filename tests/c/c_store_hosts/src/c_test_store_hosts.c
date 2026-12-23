/***********************************************************************
 *          C_TEST_STORE_HOSTS.C
 *
 *          GClass to test the gclasses that create a C_TRANGER of their own
 *
 *          A C_TREEDB and a C_QIOGATE create the C_TRANGER of their stores,
 *          so the attributes of C_TRANGER for the encryption at rest and
 *          for the power cut must be attributes of theirs too.
 *
 *          Tasks
 *          - A C_TREEDB with a `keys_file`: a node of a treedb is not in
 *            clear in its store, `cipher-info` of its tranger says that it
 *            encrypts, and so does the one of `__system__`. The file is
 *            rotated: `reload-keys` of the C_TREEDB gives the new version
 *            to both stores. The treedb is closed and opened: the nodes of
 *            both versions are read.
 *          - `sync_ms` of the two gclasses reaches their C_TRANGER.
 *          - A C_TREEDB with no `keys_file`: its `reload-keys` is refused,
 *            and its stores are plain, as they always were.
 *          - A C_QIOGATE with a `keys_file` and the group of its topic: a
 *            message is not in clear in the queue, the file of keys of the
 *            group is made, and the queue, stopped and started, loads the
 *            message and sends it.
 *          - A C_QIOGATE whose file of keys is not there: its queue is not
 *            open (`queue_ready` false) and it refuses messages. The file is
 *            made: the next try opens the queue, and it takes them.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>
#include <limits.h>
#include <fcntl.h>
#include <unistd.h>

#include "c_test_store_hosts.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define MARK    "PLAINTEXT-MARK"

/***************************************************************************
 *              Structures
 ***************************************************************************/

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE void check(hgobj gobj, const char *what, BOOL ok);
PRIVATE void make_keys(hgobj gobj, const char *path);
PRIVATE int count_marks(hgobj gobj, const char *directory);
PRIVATE json_int_t command_int(hgobj gobj, hgobj dst, const char *command, const char *path);
PRIVATE void test_treedb_with_keys(hgobj gobj);
PRIVATE void test_treedb_without_keys(hgobj gobj);
PRIVATE void test_queue_with_keys(hgobj gobj);

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
int test_store_hosts_failed = 0;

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
    int phase;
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
 ***************************************************************************/
PRIVATE int mt_play(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    mkrdir(GROUPS_DIR, 0700);
    make_keys(gobj, KEYS_FILE);
    gobj_set_bottom_gobj(gobj_find_service("output-keys", TRUE), gobj);
    gobj_set_bottom_gobj(gobj_find_service("output-late", TRUE), gobj);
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
PRIVATE void check(hgobj gobj, const char *what, BOOL ok)
{
    if(!ok) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST FAIL",
            "what",         "%s", what,
            NULL
        );
        test_store_hosts_failed++;
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void make_keys(hgobj gobj, const char *path)
{
    json_t *jn_info = tranger2_keys_file_create(gobj, path);
    check(gobj, "a file of keys is made", jn_info != NULL);
    JSON_DECREF(jn_info)
}

/***************************************************************************
 *  How many times the mark is in the content files under `directory`
 ***************************************************************************/
PRIVATE BOOL count_marks_cb(
    hgobj gobj,
    void *user_data,
    wd_found_type type,
    char *fullpath,
    const char *directory,
    char *name,
    int level,
    wd_option opt
)
{
    int *count = user_data;
    size_t mark_len = strlen(MARK);
    off_t size = filesize(fullpath);
    int fd = open(fullpath, O_RDONLY|O_CLOEXEC);
    char *p = gbmem_malloc(size + 1);
    if(fd >= 0 && p && read(fd, p, size) == size) {
        for(off_t i = 0; i + (off_t)mark_len <= size; i++) {
            if(memcmp(p + i, MARK, mark_len) == 0) {
                (*count)++;
            }
        }
    }
    if(fd >= 0) {
        close(fd);
    }
    GBMEM_FREE(p)
    return TRUE;
}

PRIVATE int count_marks(hgobj gobj, const char *directory)
{
    int count = 0;
    walk_dir_tree(
        gobj,
        directory,
        ".*\\.json",
        WD_RECURSIVE|WD_MATCH_REGULAR_FILE,
        count_marks_cb,
        &count
    );
    return count;
}

/***************************************************************************
 *  A command with no parameters, of the user alice, and an integer of its
 *  answer
 ***************************************************************************/
PRIVATE json_int_t command_int(hgobj gobj, hgobj dst, const char *command, const char *path)
{
    json_t *r = gobj_command(dst, command, json_pack("{s:s}", "__username__", "alice"), gobj);
    json_int_t value = kw_get_int(gobj, r, path, -999, KW_WILD_NUMBER);
    JSON_DECREF(r)
    return value;
}

/***************************************************************************
 *  A C_TREEDB on its own directory, and the treedb of the test on it
 ***************************************************************************/
PRIVATE hgobj create_treedbs(hgobj gobj, const char *name, const char *path, const char *keys_file)
{
    hgobj gobj_treedbs = gobj_create_service(
        name,
        C_TREEDB,
        json_pack("{s:s, s:s, s:b, s:i, s:s, s:i}",
            "path", path,
            "filename_mask", "%Y",
            "master", 1,
            "exit_on_error", 0,
            "keys_file", keys_file,
            "sync_ms", 1000
        ),
        gobj
    );
    gobj_start_tree(gobj_treedbs);
    return gobj_treedbs;
}

PRIVATE int open_treedb(hgobj gobj, hgobj gobj_treedbs, const char *treedb_name)
{
    json_t *r = gobj_command(gobj_treedbs, "open-treedb",
        json_pack("{s:s, s:i, s:s, s:{s:s, s:i, s:[{s:s, s:s, s:s, s:i, s:{s:{s:s, s:i, s:s, s:[s,s]}, s:{s:s, s:i, s:s, s:[s]}}}]}}",
            "filename_mask", "%Y",
            "exit_on_error", 0,
            "treedb_name", treedb_name,
            "treedb_schema",
                "id", treedb_name,
                "schema_version", 1,
                "topics",
                    "id", "notes",
                    "pkey", "id",
                    "system_flag", "sf_string_key",
                    "topic_version", 1,
                    "cols",
                        "id",
                            "header", "Id", "fillspace", 10, "type", "string",
                            "flag", "persistent", "required",
                        "text",
                            "header", "Text", "fillspace", 10, "type", "string",
                            "flag", "persistent"
        ),
        gobj
    );
    int result = (int)kw_get_int(gobj, r, "result", -1, 0);
    JSON_DECREF(r)
    return result;
}

PRIVATE void create_note(hgobj gobj, const char *treedb_name, const char *id)
{
    json_t *node = gobj_create_node(
        gobj_find_service(treedb_name, TRUE),
        "notes",
        json_pack("{s:s, s:s}", "id", id, "text", MARK),
        0,
        gobj
    );
    check(gobj, "a node is created", node != NULL);
    JSON_DECREF(node)
}

PRIVATE size_t count_notes(hgobj gobj, const char *treedb_name)
{
    size_t found = 0;
    json_t *nodes = gobj_list_nodes(gobj_find_service(treedb_name, TRUE), "notes", 0, 0, gobj);
    int idx; json_t *node;
    json_array_foreach(nodes, idx, node) {
        if(strcmp(kw_get_str(gobj, node, "text", "", 0), MARK) == 0) {
            found++;
        }
    }
    JSON_DECREF(nodes)
    return found;
}

/***************************************************************************
 *  A C_TREEDB with a keys_file
 ***************************************************************************/
PRIVATE void test_treedb_with_keys(hgobj gobj)
{
    const char *path = STORES_PATH "/treedbs";
    hgobj gobj_treedbs = create_treedbs(gobj, "treedbs", path, KEYS_FILE);
    check(gobj, "open-treedb", open_treedb(gobj, gobj_treedbs, "treedb_notes") == 0);
    create_note(gobj, "treedb_notes", "n1");

    hgobj gobj_tranger = gobj_find_service("tranger_treedb_notes", TRUE);
    hgobj gobj_system = gobj_find_service("tranger_system_schema", TRUE);
    check(gobj, "the treedb encrypts with the version 1",
        command_int(gobj, gobj_tranger, "cipher-info", "data`current") == 1);
    check(gobj, "__system__ encrypts with the version 1",
        command_int(gobj, gobj_system, "cipher-info", "data`current") == 1);
    check(gobj, "the node is not in clear", count_marks(gobj, path) == 0);
    check(gobj, "sync_ms reaches the store of the treedb",
        gobj_read_integer_attr(gobj_tranger, "sync_ms") == 1000);
    check(gobj, "sync_ms reaches the store of __system__",
        gobj_read_integer_attr(gobj_system, "sync_ms") == 1000);

    /*
     *  A rotation: one command for every store of the service
     */
    json_t *jn_rotated = tranger2_keys_file_rotate(gobj, KEYS_FILE);
    check(gobj, "the file is rotated", kw_get_int(gobj, jn_rotated, "current", 0, 0) == 2);
    JSON_DECREF(jn_rotated)
    json_t *r_nobody = gobj_command(gobj_treedbs, "reload-keys", json_object(), gobj);
    check(gobj, "reload-keys of nobody: refused",
        kw_get_int(gobj, r_nobody, "result", 0, 0) == -403);
    JSON_DECREF(r_nobody)
    json_t *r = gobj_command(gobj_treedbs, "reload-keys",
        json_pack("{s:s}", "__username__", "alice"), gobj);
    check(gobj, "reload-keys of the C_TREEDB", kw_get_int(gobj, r, "result", -1, 0) == 0);
    check(gobj, "reload-keys: its two stores", json_array_size(json_object_get(r, "data")) == 2);
    JSON_DECREF(r)
    check(gobj, "the treedb encrypts with the version 2",
        command_int(gobj, gobj_tranger, "cipher-info", "data`current") == 2);
    check(gobj, "__system__ encrypts with the version 2",
        command_int(gobj, gobj_system, "cipher-info", "data`current") == 2);
    create_note(gobj, "treedb_notes", "n2");
    check(gobj, "no node is in clear", count_marks(gobj, path) == 0);

    /*
     *  Closed and opened: the nodes of both versions
     */
    r = gobj_command(gobj_treedbs, "close-treedb",
        json_pack("{s:s, s:b}", "treedb_name", "treedb_notes", "force", 1), gobj);
    check(gobj, "close-treedb", kw_get_int(gobj, r, "result", -1, 0) == 0);
    JSON_DECREF(r)
    check(gobj, "open-treedb again", open_treedb(gobj, gobj_treedbs, "treedb_notes") == 0);
    check(gobj, "the two nodes are read", count_notes(gobj, "treedb_notes") == 2);

    gobj_stop_tree(gobj_treedbs);
    gobj_destroy(gobj_treedbs);
}

/***************************************************************************
 *  A C_TREEDB with no keys_file: as it always was
 ***************************************************************************/
PRIVATE void test_treedb_without_keys(hgobj gobj)
{
    const char *path = STORES_PATH "/plain";
    hgobj gobj_treedbs = create_treedbs(gobj, "treedbs", path, "");
    check(gobj, "open-treedb with no keys", open_treedb(gobj, gobj_treedbs, "treedb_plain") == 0);
    create_note(gobj, "treedb_plain", "n1");
    check(gobj, "with no keys_file the node is in clear", count_marks(gobj, path) == 1);
    check(gobj, "with no keys_file reload-keys is refused",
        command_int(gobj, gobj_treedbs, "reload-keys", "result") == -1);

    gobj_stop_tree(gobj_treedbs);
    gobj_destroy(gobj_treedbs);
}

/***************************************************************************
 *  A C_QIOGATE with a keys_file, and the group of its topic
 ***************************************************************************/
PRIVATE void test_queue_with_keys(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    hgobj q = gobj_find_service("output-keys", TRUE);
    gobj_start_tree(q);
    check(gobj, "the queue is open", gobj_read_bool_attr(q, "queue_ready"));
    json_t *jn_trangers = gobj_match_children(
        q, json_pack("{s:s, s:i}", "__gclass_name__", C_TRANGER, "sync_ms", 1000)
    );
    check(gobj, "sync_ms reaches the store of the queue", json_array_size(jn_trangers) == 1);
    gobj_free_iter(jn_trangers);
    check(gobj, "the queue takes a message",
        gobj_send_event(q, EV_SEND_MESSAGE, json_pack("{s:s}", "text", MARK), gobj) == 0);
    check(gobj, "the message is not in clear", count_marks(gobj, STORES_PATH "/queues") == 0);
    check(gobj, "the keys of its group are made",
        is_regular_file(GROUPS_DIR "/tenant1.keys"));

    gobj_stop_tree(q);
    gobj_start_tree(q);
    check(gobj, "started again, the queue has its message",
        gobj_read_integer_attr(q, "msgs_in_queue") == 1);
    json_array_clear(priv->frames);
    gobj_send_event(q, EV_ON_OPEN, 0, gobj);
    const char *frame = json_string_value(json_array_get(priv->frames, 0));
    check(gobj, "and sends it", frame && strstr(frame, MARK) != NULL);
    gobj_send_event(q, EV_ON_CLOSE, 0, gobj);
    gobj_stop_tree(q);
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  The tests, one phase per timeout
 ***************************************************************************/
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    hgobj late = gobj_find_service("output-late", TRUE);

    switch(priv->phase++) {
        case 0:
            test_treedb_with_keys(gobj);
            test_treedb_without_keys(gobj);
            test_queue_with_keys(gobj);

            /*
             *  A queue whose file of keys comes later
             */
            gobj_start_tree(late);
            check(gobj, "with no file of keys the queue is not open",
                !gobj_read_bool_attr(late, "queue_ready"));
            check(gobj, "and it refuses a message",
                gobj_send_event(late, EV_SEND_MESSAGE, json_pack("{s:s}", "text", MARK), gobj) < 0);
            make_keys(gobj, LATE_KEYS_FILE);
            set_timeout(priv->timer, 3000);     // the next try of the gate is at 1 second
            break;

        default:
            check(gobj, "with the file made, the queue is open",
                gobj_read_bool_attr(late, "queue_ready"));
            check(gobj, "and it takes a message",
                gobj_send_event(late, EV_SEND_MESSAGE, json_pack("{s:s}", "text", MARK), gobj) == 0);
            check(gobj, "not in clear", count_marks(gobj, STORES_PATH "/queues") == 0);
            gobj_stop_tree(late);
            set_yuno_must_die();
            break;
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
GOBJ_DEFINE_GCLASS(C_TEST_STORE_HOSTS);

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
PUBLIC int register_c_test_store_hosts(void)
{
    return create_gclass(C_TEST_STORE_HOSTS);
}
