/****************************************************************************
 *          test_tr_treedb_replica.c
 *
 *          A treedb opened over a tranger that is not the master (a replica)
 *          follows its master: every record appended and every key deleted
 *          is applied to its memory.
 *
 *          A master and a replica of one store, two trangers of this
 *          process. After each step the loop runs until the memory of both
 *          is the same: the nodes, their columns and rowids, the links in
 *          both halves, and the instances of the pkey2 indexes.
 *
 *          Up to 7.34.56 a replica heard the records and dropped them: every
 *          step below but the first one failed.
 *
 *            1. Steps with names: a link and an unlink, an update, a node
 *               created and deleted, a child that arrives before its parent,
 *               a parent that goes before its children say it, a key deleted
 *               and created again before the replica hears of it, a new
 *               instance (pkey2), a volatile column that stays
 *            2. 1500 writes chosen by a generator with a fixed seed, the
 *               loop running a random bit between them
 *            3. The replica opened again: the same memory
 *            4. A snap activated: not followed, and said with a warning
 *            5. The replica opened while the master writes: the topics are
 *               read, the master creates, updates, links and deletes, and
 *               then the treedb is loaded. Up to 7.44.5 the replica missed
 *               it all, until each key was written again
 *          The events of the replica are applied to a second copy of its
 *          nodes and links, which must be the same as its memory; no error
 *          is logged; and no memory is left.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <unistd.h>

#include <gobj.h>
#include <timeranger2.h>
#include <helpers.h>
#include <yev_loop.h>
#include <kwid.h>
#include <testing.h>
#include <tr_treedb.h>

#define APP         "test_tr_treedb_replica"
#define DATABASE    "tr_treedb_replica"
#define DB          "treedb_replica"
#define RANDOM_WRITES   1500

/***************************************************************************
 *      Schema
 ***************************************************************************/
PRIVATE const char *schema = "\
{                                                                   \n\
    'id': 'treedb_replica',                                         \n\
    'schema_version': 1,                                            \n\
    'topics': [                                                     \n\
        {                                                           \n\
            'id': 'departments',                                    \n\
            'topic_name': 'departments',                            \n\
            'pkey': 'id',                                           \n\
            'system_flag': 'sf_string_key',                         \n\
            'topic_version': 1,                                     \n\
            'cols': {                                               \n\
                'id': {'header': 'Id', 'type': 'string', 'flag': ['persistent', 'required']}, \n\
                'name': {'header': 'Name', 'type': 'string', 'flag': ['persistent']}, \n\
                'parent': {'header': 'Parent', 'type': 'string', 'flag': ['fkey']}, \n\
                'departments': {'header': 'Departments', 'type': 'dict', 'flag': ['hook'], \n\
                    'hook': {'departments': 'parent'}},             \n\
                'users': {'header': 'Users', 'type': 'array', 'flag': ['hook'], \n\
                    'hook': {'users': 'department'}}                \n\
            }                                                       \n\
        },                                                          \n\
        {                                                           \n\
            'id': 'roles',                                          \n\
            'topic_name': 'roles',                                  \n\
            'pkey': 'id',                                           \n\
            'system_flag': 'sf_string_key',                         \n\
            'topic_version': 1,                                     \n\
            'cols': {                                               \n\
                'id': {'header': 'Id', 'type': 'string', 'flag': ['persistent', 'required']}, \n\
                'name': {'header': 'Name', 'type': 'string', 'flag': ['persistent']}, \n\
                'users': {'header': 'Users', 'type': 'dict', 'flag': ['hook'], \n\
                    'hook': {'users': 'roles'}},                    \n\
                'yunos': {'header': 'Yunos', 'type': 'array', 'flag': ['hook'], \n\
                    'hook': {'yunos': 'roles'}}                     \n\
            }                                                       \n\
        },                                                          \n\
        {                                                           \n\
            'id': 'users',                                          \n\
            'topic_name': 'users',                                  \n\
            'pkey': 'id',                                           \n\
            'system_flag': 'sf_string_key',                         \n\
            'topic_version': 1,                                     \n\
            'cols': {                                               \n\
                'id': {'header': 'Id', 'type': 'string', 'flag': ['persistent', 'required']}, \n\
                'name': {'header': 'Name', 'type': 'string', 'flag': ['persistent']}, \n\
                'properties': {'header': 'Properties', 'type': 'dict', 'flag': ['persistent']}, \n\
                'sessions': {'header': 'Sessions', 'type': 'dict', 'flag': []}, \n\
                'roles': {'header': 'Roles', 'type': 'array', 'flag': ['fkey']}, \n\
                'department': {'header': 'Department', 'type': 'string', 'flag': ['fkey']} \n\
            }                                                       \n\
        },                                                          \n\
        {                                                           \n\
            'id': 'yunos',                                          \n\
            'topic_name': 'yunos',                                  \n\
            'pkey': 'id',                                           \n\
            'pkey2s': 'release',                                    \n\
            'system_flag': 'sf_string_key',                         \n\
            'topic_version': 1,                                     \n\
            'cols': {                                               \n\
                'id': {'header': 'Id', 'type': 'string', 'flag': ['persistent', 'required']}, \n\
                'release': {'header': 'Release', 'type': 'string', 'flag': ['persistent', 'required']}, \n\
                'name': {'header': 'Name', 'type': 'string', 'flag': ['persistent']}, \n\
                'roles': {'header': 'Roles', 'type': 'dict', 'flag': ['fkey']} \n\
            }                                                       \n\
        }                                                           \n\
    ]                                                               \n\
}                                                                   \n\
";

/*
 *  The topics and their links, as the comparison reads them
 */
typedef struct {
    const char *topic_name;
    const char *data[3];    // persistent columns
    const char *fkeys[3];
    const char *hooks[3];
    const char *pkey2;
} topic_shape_t;

PRIVATE const topic_shape_t shapes[] = {
    {"departments", {"name"},                   {"parent"},                 {"departments", "users"}, 0},
    {"roles",       {"name"},                   {0},                        {"users", "yunos"},       0},
    {"users",       {"name", "properties"},     {"roles", "department"},    {0},                      0},
    {"yunos",       {"release", "name"},        {"roles"},                  {0},                      "release"},
    {0}
};

/***************************************************************************
 *      Data
 ***************************************************************************/
PRIVATE yev_loop_h yev_loop;
PRIVATE json_t *M = NULL;       // the tranger of the master
PRIVATE json_t *R = NULL;       // the tranger of the replica
PRIVATE int global_result = 0;
PRIVATE int s_warnings = 0;     // logs of WARNING and up
PRIVATE char s_last_warning[1024];
PRIVATE BOOL s_quiet = FALSE;   // the master's own warnings of a random write

/*  What the events of the replica say, applied one after another  */
PRIVATE json_t *seen_nodes = NULL;  // {"topic^id": events "updated" told}
PRIVATE json_t *seen_links = NULL;  // {"parent topic^parent id^hook>child topic^child id": true}
PRIVATE int event_faults = 0;       // an event that does not follow the ones before it
PRIVATE int n_created, n_updated, n_deleted, n_linked, n_unlinked;

/***************************************************************************
 *      Helpers
 ***************************************************************************/
PRIVATE void check(const char *name, BOOL ok)
{
    if(!ok) {
        printf("%sERROR --> %s%s\n", On_Red BWhite, name, Color_Off);
        global_result += -1;
    } else {
        printf("ok   %s\n", name);
    }
}

PRIVATE void check_int(const char *name, int got, int expected)
{
    if(got != expected) {
        printf("%sERROR --> %s: got %d, expected %d%s\n", On_Red BWhite, name, got, expected, Color_Off);
        global_result += -1;
    } else {
        printf("ok   %s (%d)\n", name, got);
    }
}

PRIVATE int count_logs(void *h, int priority, const char *bf, size_t len)
{
    if(!s_quiet) {
        s_warnings++;
        snprintf(s_last_warning, sizeof(s_last_warning), "%.*s", (int)len, bf);
        printf("%.*s\n", (int)len, bf);
    }
    return 0;
}

PRIVATE json_t *link_key(json_t *kw)
{
    return json_sprintf("%s^%s^%s>%s^%s",
        kw_get_str(0, kw, "parent_topic_name", "", KW_REQUIRED),
        kw_get_str(0, kw, "parent_id", "", KW_REQUIRED),
        kw_get_str(0, kw, "hook_name", "", KW_REQUIRED),
        kw_get_str(0, kw, "child_topic_name", "", KW_REQUIRED),
        kw_get_str(0, kw, "child_id", "", KW_REQUIRED)
    );
}

/***************************************************************************
 *  The events of the replica: each one must follow the ones before it
 ***************************************************************************/
PRIVATE void event_fault(const char *what, const char *of)
{
    if(event_faults++ < 10) {
        printf("%sERROR --> event out of place: %s %s%s\n", On_Red BWhite, what, of, Color_Off);
    }
}

PRIVATE int replica_callback(
    void *user_data,
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name,
    const char *operation,
    json_t *node    // owned
)
{
    if(topic_name[0] == '_') {
        JSON_DECREF(node)
        return 0;   // __snaps__, __graphs__
    }
    if(operation == EV_TREEDB_NODE_LINKED || operation == EV_TREEDB_NODE_UNLINKED) {
        json_t *jn_key = link_key(node);
        const char *key = json_string_value(jn_key);
        BOOL there = json_object_get(seen_links, key)? TRUE : FALSE;
        if(operation == EV_TREEDB_NODE_LINKED) {
            n_linked++;
            if(there) {
                event_fault("linked twice", key);
            }
            json_object_set_new(seen_links, key, json_true());
        } else {
            n_unlinked++;
            if(!there) {
                event_fault("unlinked, and it was not linked", key);
            }
            json_object_del(seen_links, key);
        }
        JSON_DECREF(jn_key)
        JSON_DECREF(node)
        return 0;
    }

    json_t *jn_key = json_sprintf("%s^%s", topic_name, kw_get_str(0, node, "id", "", KW_REQUIRED));
    const char *key = json_string_value(jn_key);
    BOOL there = json_object_get(seen_nodes, key)? TRUE : FALSE;
    if(operation == EV_TREEDB_NODE_CREATED) {
        n_created++;
        if(there && strcmp(topic_name, "yunos") != 0) {     // an instance is created too
            event_fault("created twice", key);
        }
        json_object_set_new(seen_nodes, key, json_true());
    } else if(operation == EV_TREEDB_NODE_UPDATED) {
        n_updated++;
        if(!there) {
            event_fault("updated, and it was not created", key);
        }
    } else if(operation == EV_TREEDB_NODE_DELETED) {
        n_deleted++;
        if(!there) {
            event_fault("deleted, and it was not created", key);
        }
        if(treedb_get_node(tranger, treedb_name, topic_name, kw_get_str(0, node, "id", "", 0))) {
            event_fault("deleted, and still in the index", key);
        }
        json_object_del(seen_nodes, key);
    }
    JSON_DECREF(jn_key)
    JSON_DECREF(node)
    return 0;
}

PRIVATE void reset_counts(void)
{
    n_created = n_updated = n_deleted = n_linked = n_unlinked = 0;
}

/***************************************************************************
 *  The children of a hook, by name: {"topic^id": true}
 ***************************************************************************/
PRIVATE json_t *children_names(json_t *hook_data)
{
    json_t *names = json_object();
    json_t *children = get_hook_list(0, hook_data);
    int idx; json_t *child;
    json_array_foreach(children, idx, child) {
        json_t *jn_key = json_sprintf("%s^%s",
            kw_get_str(0, child, "__md_treedb__`topic_name", "", KW_REQUIRED),
            kw_get_str(0, child, "id", "", KW_REQUIRED)
        );
        json_object_set_new(names, json_string_value(jn_key), json_true());
        JSON_DECREF(jn_key)
    }
    JSON_DECREF(children)
    return names;
}

PRIVATE json_t *node_image(const topic_shape_t *shape, json_t *node, BOOL with_hooks)
{
    json_t *image = json_object();
    for(int i=0; i<3 && shape->data[i]; i++) {
        json_object_set(image, shape->data[i], json_object_get(node, shape->data[i]));
    }
    for(int i=0; i<3 && shape->fkeys[i]; i++) {
        json_object_set_new(image, shape->fkeys[i],
            json_deep_copy(json_object_get(node, shape->fkeys[i]))
        );
    }
    for(int i=0; with_hooks && i<3 && shape->hooks[i]; i++) {
        json_object_set_new(image, shape->hooks[i],
            children_names(json_object_get(node, shape->hooks[i]))
        );
    }
    json_t *md = json_object_get(node, "__md_treedb__");
    json_object_set(image, "g_rowid", json_object_get(md, "g_rowid"));
    json_object_set(image, "i_rowid", json_object_get(md, "i_rowid"));
    return image;
}

/***************************************************************************
 *  The whole memory of a treedb: {topic: {id: node}, "topic/pkey2": {id:
 *  {value: instance}}}. The hooks of an instance that is not the primary
 *  are of the memory of the master alone (a link that fills a hook writes
 *  nothing): not compared.
 ***************************************************************************/
PRIVATE json_t *memory_image(json_t *tranger)
{
    json_t *image = json_object();
    for(const topic_shape_t *shape = shapes; shape->topic_name; shape++) {
        json_t *nodes = json_object();
        json_t *indexx = treedb_get_id_index(tranger, DB, shape->topic_name);
        const char *id; json_t *node;
        json_object_foreach(indexx, id, node) {
            json_object_set_new(nodes, id, node_image(shape, node, TRUE));
        }
        json_object_set_new(image, shape->topic_name, nodes);

        if(shape->pkey2) {
            json_t *all = json_object();
            json_t *indexy = json_object_get(
                json_object_get(
                    json_object_get(json_object_get(tranger, "treedbs"), DB), shape->topic_name
                ),
                shape->pkey2
            );
            json_t *instances;
            json_object_foreach(indexy, id, instances) {
                json_t *by_value = json_object();
                const char *value; json_t *instance;
                json_object_foreach(instances, value, instance) {
                    json_t *one = node_image(shape, instance, FALSE);
                    json_object_set_new(one, "primary",
                        json_object_get(indexx, id) == instance? json_true() : json_false()
                    );
                    json_object_set_new(by_value, value, one);
                }
                json_object_set_new(all, id, by_value);
            }
            json_object_set_new(image, "instances", all);
        }
    }
    return image;
}

/***************************************************************************
 *  The links of the replica, as its events name them
 ***************************************************************************/
PRIVATE json_t *memory_links(json_t *tranger)
{
    json_t *links = json_object();
    for(const topic_shape_t *shape = shapes; shape->topic_name; shape++) {
        json_t *indexx = treedb_get_id_index(tranger, DB, shape->topic_name);
        const char *id; json_t *node;
        json_object_foreach(indexx, id, node) {
            for(int i=0; i<3 && shape->hooks[i]; i++) {
                json_t *names = children_names(json_object_get(node, shape->hooks[i]));
                const char *name; json_t *v;
                json_object_foreach(names, name, v) {
                    json_t *jn_key = json_sprintf("%s^%s^%s>%s",
                        shape->topic_name, id, shape->hooks[i], name
                    );
                    json_object_set_new(links, json_string_value(jn_key), json_true());
                    JSON_DECREF(jn_key)
                }
                JSON_DECREF(names)
            }
        }
    }
    return links;
}

PRIVATE json_t *memory_nodes(json_t *tranger)
{
    json_t *nodes = json_object();
    for(const topic_shape_t *shape = shapes; shape->topic_name; shape++) {
        const char *id; json_t *node;
        json_object_foreach(treedb_get_id_index(tranger, DB, shape->topic_name), id, node) {
            json_t *jn_key = json_sprintf("%s^%s", shape->topic_name, id);
            json_object_set_new(nodes, json_string_value(jn_key), json_true());
            JSON_DECREF(jn_key)
        }
    }
    return nodes;
}

PRIVATE void pump(int times)
{
    for(int i=0; i<times; i++) {
        yev_loop_run_once(yev_loop);
        usleep(200);
    }
}

/***************************************************************************
 *  Run the loop until the replica has the memory of the master (5 s, and
 *  half a second once something failed)
 ***************************************************************************/
PRIVATE BOOL converge(void)
{
    BOOL same = FALSE;
    int turns = global_result? 50 : 500;
    for(int i=0; i<turns && !same; i++) {
        pump(5);
        json_t *m = memory_image(M);
        json_t *r = memory_image(R);
        same = json_equal(m, r)? TRUE : FALSE;
        if(!same) {
            usleep(i<10? 0 : 9000);
        }
        if(i == turns-1 && !same) {
            json_t *fm = json2flat(m);
            json_t *fr = json2flat(r);
            json_t *diff = flat_diff(fm, fr);
            char *s = json2uglystr(diff);
            printf("     from the master to the replica: %.3000s\n", s? s : "");
            GBMEM_FREE(s)
            JSON_DECREF(diff)
            JSON_DECREF(fm)
            JSON_DECREF(fr)
        }
        JSON_DECREF(m)
        JSON_DECREF(r)
    }
    return same;
}

PRIVATE void same_memory(const char *step)
{
    char name[256];
    snprintf(name, sizeof(name), "%s: the replica has the memory of the master", step);
    check(name, converge());

    json_t *links = memory_links(R);
    json_t *nodes = memory_nodes(R);
    if(!json_equal(links, seen_links) || !json_equal(nodes, seen_nodes)) {
        snprintf(name, sizeof(name), "%s: the events of the replica say its memory", step);
        check(name, FALSE);
    }
    JSON_DECREF(links)
    JSON_DECREF(nodes)
}

PRIVATE void (*s_while_opening)(void) = NULL;   // called with the topics read and the treedb not loaded

PRIVATE json_t *open_one(const char *root, BOOL master)
{
    json_t *tranger = tranger2_startup(
        0,
        json_pack("{s:s, s:s, s:b, s:i}",
            "path", root,
            "database", DATABASE,
            "master", master,
            "on_critical_error", 0
        ),
        yev_loop
    );
    char *copy = gbmem_strdup(schema);
    helper_quote2doublequote(copy);
    json_t *jn_schema = legalstring2json(copy, TRUE);
    gbmem_free(copy);
    if(s_while_opening) {
        for(const topic_shape_t *shape = shapes; shape->topic_name; shape++) {
            tranger2_open_topic(tranger, shape->topic_name, TRUE);
        }
        s_while_opening();
    }
    if(!tranger || !treedb_open_db(tranger, DB, jn_schema, 0)) {
        printf("%sERROR --> cannot open the %s%s\n", On_Red BWhite, master? "master" : "replica", Color_Off);
        exit(-1);
    }
    return tranger;
}

PRIVATE void open_replica(const char *root)
{
    R = open_one(root, FALSE);
    treedb_set_callback(R, DB, replica_callback, NULL, TREEDB_CALLBACK_LINK_EVENTS);
    JSON_DECREF(seen_nodes)
    JSON_DECREF(seen_links)
    seen_nodes = memory_nodes(R);
    seen_links = memory_links(R);
    pump(100);  // the master hears of the feeds of the replica
}

PRIVATE json_t *node_of(json_t *tranger, const char *topic_name, const char *id)
{
    return treedb_get_node(tranger, DB, topic_name, id);
}

PRIVATE json_t *create(const char *topic_name, const char *id)
{
    return treedb_create_node(M, DB, topic_name, json_pack("{s:s, s:s}", "id", id, "name", id));
}

PRIVATE int delete(const char *topic_name, const char *id)
{
    return treedb_delete_node(M, node_of(M, topic_name, id), json_pack("{s:b}", "force", 1));
}

/***************************************************************************
 *  1. Steps with names
 ***************************************************************************/
PRIVATE void test_steps(void)
{
    same_memory("1.1 opened");

    /*-------------------------------*
     *  A role given and removed
     *-------------------------------*/
    reset_counts();
    treedb_link_nodes(M, "users", node_of(M, "roles", "set-leaf"), node_of(M, "users", "ana"));
    same_memory("1.2 a role given");
    check_int("1.2 linked events", n_linked, 1);
    check_int("1.2 updated events (the child, saved)", n_updated, 1);

    json_t *ana = node_of(R, "users", "ana");   // the hooks hold it: it must stay the same object
    reset_counts();
    treedb_unlink_nodes(M, "users", node_of(M, "roles", "open-console"), node_of(M, "users", "ana"));
    same_memory("1.3 a role removed");
    check_int("1.3 unlinked events", n_unlinked, 1);

    /*-------------------------------*
     *  An update. The volatile
     *  columns are of each process
     *-------------------------------*/
    json_t *kw_sessions = json_pack("{s:{s:i}}", "sessions", "one", 1);
    set_volatil_values(R, "users", ana, kw_sessions, FALSE);
    JSON_DECREF(kw_sessions)
    reset_counts();
    treedb_update_node(M, node_of(M, "users", "ana"),
        json_pack("{s:s, s:{s:i, s:[i,i]}}", "name", "Ana", "properties", "a", 1, "b", 1, 2), TRUE);
    same_memory("1.4 an update");
    check_int("1.4 updated events", n_updated, 1);
    check("1.4 the node of the replica is the same object", node_of(R, "users", "ana") == ana);
    check_int("1.4 a volatile column stays",
        (int)json_integer_value(json_object_get(json_object_get(ana, "sessions"), "one")), 1);
    check_int("1.4 and is not of the master",
        (int)json_object_size(json_object_get(node_of(M, "users", "ana"), "sessions")), 0);

    /*-------------------------------*
     *  A string fkey moves
     *-------------------------------*/
    create("departments", "sales");
    create("departments", "support");
    treedb_link_nodes(M, "users", node_of(M, "departments", "sales"), node_of(M, "users", "ana"));
    same_memory("1.5 a department given");
    reset_counts();
    treedb_link_nodes(M, "users", node_of(M, "departments", "support"), node_of(M, "users", "ana"));
    same_memory("1.6 the department moved");
    check_int("1.6 unlinked events", n_unlinked, 1);
    check_int("1.6 linked events", n_linked, 1);

    /*-------------------------------*
     *  Parent and child created at
     *  once: their topics have a feed
     *  each, in any order
     *-------------------------------*/
    create("users", "bea");
    create("roles", "late");
    treedb_link_nodes(M, "users", node_of(M, "roles", "late"), node_of(M, "users", "bea"));
    treedb_link_nodes(M, "users", node_of(M, "departments", "sales"), node_of(M, "users", "bea"));
    create("departments", "abroad");
    treedb_link_nodes(M, "departments", node_of(M, "departments", "abroad"), node_of(M, "departments", "sales"));
    same_memory("1.7 a parent and its child, at once");

    /*-------------------------------*
     *  A parent deleted, and created
     *  again with one of its children
     *-------------------------------*/
    delete("roles", "late");
    same_memory("1.8 a parent deleted");
    treedb_link_nodes(M, "users", node_of(M, "roles", "set-leaf"), node_of(M, "users", "bea"));
    delete("roles", "set-leaf");
    create("roles", "set-leaf");
    treedb_link_nodes(M, "users", node_of(M, "roles", "set-leaf"), node_of(M, "users", "bea"));
    same_memory("1.9 a parent deleted and created again");
    check("1.9 a child that lost it", !kw_has_key(json_object_get(node_of(R, "roles", "set-leaf"), "users"), "ana"));
    check("1.9 a child that has it", kw_has_key(json_object_get(node_of(R, "roles", "set-leaf"), "users"), "bea"));

    /*-------------------------------*
     *  A child deleted, and created
     *  again with no links
     *-------------------------------*/
    reset_counts();
    delete("users", "bea");
    same_memory("1.10 a child deleted");
    check_int("1.10 deleted events", n_deleted, 1);
    check_int("1.10 unlinked events (its role, its department)", n_unlinked, 2);
    create("users", "bea");
    delete("users", "bea");
    create("users", "bea");
    same_memory("1.11 created, deleted and created");

    /*-------------------------------*
     *  Instances
     *-------------------------------*/
    treedb_create_node(M, DB, "yunos", json_pack("{s:s, s:s, s:s}", "id", "y1", "release", "1", "name", "a"));
    treedb_link_nodes(M, "yunos", node_of(M, "roles", "set-leaf"), node_of(M, "yunos", "y1"));
    same_memory("1.12 a node with a pkey2");
    treedb_create_node(M, DB, "yunos", json_pack("{s:s, s:s, s:s}", "id", "y1", "release", "2", "name", "b"));
    same_memory("1.13 a new instance");
    treedb_update_node(M, treedb_get_instance(M, DB, "yunos", "release", "y1", "2"),
        json_pack("{s:s}", "name", "b2"), TRUE);
    treedb_update_node(M, treedb_get_instance(M, DB, "yunos", "release", "y1", "1"),
        json_pack("{s:s}", "name", "a2"), TRUE);
    same_memory("1.14 both instances saved");
    delete("yunos", "y1");
    same_memory("1.15 the key deleted, with its instances");

    /*-------------------------------*
     *  Ids with the characters of a
     *  path and of a ref
     *-------------------------------*/
    create("users", "k`b");
    create("users", "k");
    treedb_link_nodes(M, "users", node_of(M, "roles", "set-leaf"), node_of(M, "users", "k`b"));
    treedb_create_node(M, DB, "yunos", json_pack("{s:s, s:s}", "id", "q`b", "release", "1`2"));
    same_memory("1.16 a backtick in an id and in a pkey2");
    delete("users", "k`b");
    delete("yunos", "q`b");
    same_memory("1.17 and deleted");

    check_int("1. warnings and errors", s_warnings, 0);
}

/***************************************************************************
 *  2. Writes chosen by a generator (a fixed seed: the same ones each run)
 ***************************************************************************/
PRIVATE uint32_t s_seed = 20261222;
PRIVATE int rnd(int n)
{
    s_seed = s_seed*1103515245u + 12345u;
    return (int)((s_seed >> 16) % (uint32_t)n);
}

PRIVATE void random_write(void)
{
    const char *topics[] = {"departments", "roles", "users"};
    char id[32];
    char id2[32];

    switch(rnd(10)) {
        case 0:
        case 1:
            {
                const char *topic_name = topics[rnd(3)];
                snprintf(id, sizeof(id), "n%d", rnd(8));
                if(!node_of(M, topic_name, id)) {
                    create(topic_name, id);
                }
            }
            break;
        case 2:
            {
                const char *topic_name = topics[rnd(3)];
                snprintf(id, sizeof(id), "n%d", rnd(8));
                json_t *node = node_of(M, topic_name, id);
                if(node) {
                    treedb_update_node(M, node, json_pack("{s:o}", "name", json_sprintf("name %d", rnd(1000))), TRUE);
                }
            }
            break;
        case 3:
        case 4:
        case 5:
            {
                snprintf(id, sizeof(id), "n%d", rnd(8));
                snprintf(id2, sizeof(id2), "n%d", rnd(8));
                json_t *role = node_of(M, "roles", id);
                json_t *user = node_of(M, "users", id2);
                if(role && user) {
                    if(json_object_get(json_object_get(role, "users"), id2)) {
                        treedb_unlink_nodes(M, "users", role, user);
                    } else {
                        treedb_link_nodes(M, "users", role, user);
                    }
                }
            }
            break;
        case 6:
            {
                snprintf(id, sizeof(id), "n%d", rnd(8));
                snprintf(id2, sizeof(id2), "n%d", rnd(8));
                json_t *department = node_of(M, "departments", id);
                json_t *user = node_of(M, "users", id2);
                char ref[80];
                snprintf(ref, sizeof(ref), "departments^%s^users", id);
                if(department && user && strcmp(ref, kw_get_str(0, user, "department", "", 0)) != 0) {
                    treedb_link_nodes(M, "users", department, user);
                }
            }
            break;
        case 7:
            {
                /*  A tree: the parent has the lower number, so there is no cycle  */
                int a = rnd(8);
                int b = rnd(8);
                snprintf(id, sizeof(id), "n%d", a<b? a : b);
                snprintf(id2, sizeof(id2), "n%d", a<b? b : a);
                json_t *parent = node_of(M, "departments", id);
                json_t *child = node_of(M, "departments", id2);
                char ref[80];
                snprintf(ref, sizeof(ref), "departments^%s^departments", id);
                if(a != b && parent && child && strcmp(ref, kw_get_str(0, child, "parent", "", 0)) != 0) {
                    treedb_link_nodes(M, "departments", parent, child);
                }
            }
            break;
        case 8:
            {
                const char *topic_name = topics[rnd(3)];
                snprintf(id, sizeof(id), "n%d", rnd(8));
                if(node_of(M, topic_name, id)) {
                    delete(topic_name, id);
                    if(rnd(2)) {
                        create(topic_name, id);
                    }
                }
            }
            break;
        case 9:
            {
                char release[32];
                snprintf(id, sizeof(id), "y%d", rnd(3));
                snprintf(release, sizeof(release), "%d", rnd(4));
                json_t *instance = node_of(M, "yunos", id)?
                    treedb_get_instance(M, DB, "yunos", "release", id, release) : NULL;
                if(node_of(M, "yunos", id) && rnd(6) == 0) {
                    delete("yunos", id);
                } else if(instance) {
                    treedb_update_node(M, instance, json_pack("{s:o}", "name", json_sprintf("name %d", rnd(1000))), TRUE);
                } else {
                    treedb_create_node(M, DB, "yunos", json_pack("{s:s, s:s}", "id", id, "release", release));
                }
            }
            break;
    }
}

PRIVATE void test_random(void)
{
    int different = 0;
    int warnings = s_warnings;
    for(int i=1; i<=RANDOM_WRITES; i++) {
        s_quiet = TRUE;     // what the master says of its own write
        random_write();
        s_quiet = FALSE;
        if(rnd(4) == 0) {
            pump(1 + rnd(3));
        }
        if(i % 50 == 0) {
            if(!converge()) {
                printf("     after %d writes\n", i);
                different++;
                break;
            }
        }
    }
    check_int("2. comparisons that differ", different, 0);
    same_memory("2. after the writes");
    check_int("2. warnings and errors of the replica", s_warnings - warnings, 0);
}

/***************************************************************************
 *  4. A snap activated: which records are the nodes changes, and a replica
 *  says that it must be opened again
 ***************************************************************************/
PRIVATE void test_snap(void)
{
    int warnings = s_warnings;
    treedb_shoot_snap(M, DB, "photo", "");
    pump(200);
    json_t *snaps = treedb_list_snaps(R, DB, 0);
    check_int("4. the replica has the snap", (int)json_array_size(snaps), 1);
    JSON_DECREF(snaps)
    check_int("4. a snap shot is nothing to say", s_warnings - warnings, 0);

    treedb_activate_snap(M, DB, "photo");
    pump(200);
    check_int("4. a snap activated: warnings", s_warnings - warnings, 1);
    check("4. and what it says", strstr(s_last_warning, "The master activated a snap")? TRUE : FALSE);
    treedb_activate_snap(M, DB, "__clear__");
    pump(200);
    check_int("4. deactivated, as at the open: no warning more", s_warnings - warnings, 1);
}

/***************************************************************************
 *  5. Writes of the master while the replica opens
 ***************************************************************************/
PRIVATE void write_while_opening(void)
{
    usleep(20*1000);    // a key deleted and created again is told by the time of its birth
    create("users", "new");
    create("roles", "new");
    treedb_link_nodes(M, "users", node_of(M, "roles", "new"), node_of(M, "users", "new"));
    treedb_update_node(M, node_of(M, "users", "stays"), json_pack("{s:s}", "name", "updated"), TRUE);
    delete("users", "goes");
    delete("roles", "parent");      // its children stay, unlinked
    delete("users", "again");
    create("users", "again");
    treedb_create_node(M, DB, "yunos", json_pack("{s:s, s:s}", "id", "y9", "release", "2"));
    delete("yunos", "y8");
}

PRIVATE void test_open_while_written(const char *root)
{
    int warnings = s_warnings;
    treedb_close_db(R, DB);
    tranger2_shutdown(R);
    pump(50);

    create("roles", "parent");
    create("users", "stays");
    create("users", "goes");
    create("users", "again");
    treedb_link_nodes(M, "users", node_of(M, "roles", "parent"), node_of(M, "users", "stays"));
    treedb_link_nodes(M, "users", node_of(M, "roles", "parent"), node_of(M, "users", "goes"));
    treedb_link_nodes(M, "users", node_of(M, "roles", "parent"), node_of(M, "users", "again"));
    treedb_create_node(M, DB, "yunos", json_pack("{s:s, s:s}", "id", "y9", "release", "1"));
    treedb_create_node(M, DB, "yunos", json_pack("{s:s, s:s}", "id", "y8", "release", "1"));
    pump(50);

    s_while_opening = write_while_opening;
    s_quiet = TRUE;     // the load says the files that went under it
    open_replica(root);
    s_quiet = FALSE;
    s_while_opening = NULL;
    check("5. a node created while it opened", node_of(R, "users", "new")? TRUE : FALSE);
    check("5. a node deleted while it opened", node_of(R, "users", "goes")? FALSE : TRUE);
    same_memory("5. the replica opened while the master wrote");
    delete("yunos", "y9");
    delete("users", "again");
    same_memory("5. and it goes on");
    check_int("5. warnings and errors", s_warnings - warnings, 0);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void do_test(void)
{
    char root[PATH_MAX];
    char database[PATH_MAX];
    build_path(root, sizeof(root), getenv("HOME"), "tests_yuneta", NULL);
    mkrdir(root, 02770);
    build_path(database, sizeof(database), root, DATABASE, NULL);
    rmrdir(database);

    yev_loop_create(0, 2024, 10, NULL, &yev_loop);

    M = open_one(root, TRUE);
    create("roles", "set-leaf");
    create("roles", "open-console");
    create("users", "ana");
    treedb_link_nodes(M, "users", node_of(M, "roles", "open-console"), node_of(M, "users", "ana"));

    open_replica(root);

    test_steps();
    test_random();
    check_int("2. events out of place", event_faults, 0);

    /*
     *  The primary of a key with instances is the last one written for who
     *  opens the store, and the first one loaded or created in the memory of
     *  the master: they go, before the replica is opened again
     */
    const char *yunos[] = {"y0", "y1", "y2"};
    for(size_t i=0; i<ARRAY_SIZE(yunos); i++) {
        if(node_of(M, "yunos", yunos[i])) {
            delete("yunos", yunos[i]);
        }
    }
    treedb_close_db(R, DB);
    tranger2_shutdown(R);
    open_replica(root);
    same_memory("3. the replica opened again");

    test_snap();
    test_open_while_written(root);

    treedb_close_db(R, DB);
    tranger2_shutdown(R);
    treedb_close_db(M, DB);
    tranger2_shutdown(M);
    JSON_DECREF(seen_nodes)
    JSON_DECREF(seen_links)
    pump(100);  // the watchers of the feeds are freed by the loop

    yev_loop_stop(yev_loop);
    yev_loop_destroy(yev_loop);
    rmrdir(database);
}

/***************************************************************************
 *              Main
 ***************************************************************************/
int main(int argc, char *argv[])
{
    sys_malloc_fn_t malloc_func;
    sys_free_fn_t free_func;
    gbmem_get_json_allocators(&malloc_func, &free_func);
    json_set_alloc_funcs(malloc_func, free_func);

    unsigned long memory_check_list[] = {0};
    set_memory_check_list(memory_check_list);

    gobj_start_up(argc, argv, NULL, NULL, NULL, NULL, NULL, NULL);
    gobj_log_register_handler("testing", 0, count_logs, 0);
    gobj_log_add_handler(APP, "testing", LOG_OPT_UP_WARNING, 0);

    do_test();

    gobj_end();     // before the check of the memory

    if(get_cur_system_memory() != 0) {
        printf("%sERROR --> system memory not free: %d%s\n",
            On_Red BWhite, (int)get_cur_system_memory(), Color_Off);
        print_track_mem();
        global_result += -1;
    }
    if(global_result == 0) {
        printf("<-- %sOK%s %s\n", On_Green BWhite, Color_Off, APP);
    } else {
        printf("<-- %sTEST FAILED%s %s\n", On_Red BWhite, Color_Off, APP);
    }
    return test_exit_code(global_result);
}
