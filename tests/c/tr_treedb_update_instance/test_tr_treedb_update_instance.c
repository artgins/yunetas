/****************************************************************************
 *          test_tr_treedb_update_instance.c
 *
 *          Regression coverage for the pkey2 secondary-index staleness bug.
 *
 *          treedb_update_node() mutates the primary node object in place and
 *          appends a new tranger row, but the secondary `pkey2` index used to
 *          keep a SEPARATE object that was only populated while loading from
 *          disk. So at runtime an update was invisible through the secondary
 *          index: treedb_get_instance() / treedb_list_instances() returned the
 *          previous content (the symptom: the agent's `list-binaries` showing
 *          the old binary right after a successful `update-binary`).
 *
 *          This test creates a node, updates a field, and asserts the change
 *          is visible BOTH by the secondary-index lookups. It fails against
 *          the pre-fix treedb (secondary index keeps the old value).
 *
 *          Then an update that CHANGES the pkey2 value (to another value,
 *          and to "") must be refused and leave the node, the instances
 *          and the disk as they were.
 *
 *          And a NUL in the id or in a pkey2 value (a json decoded with
 *          JSON_ALLOW_NUL) is refused by a create and by an update, from C
 *          too, with an ERROR: C reads it up to the NUL, so the node was
 *          indexed under one name and saved with another.
 *          And a NUL in a reference of an fkey column: refused by every
 *          write that reads one, a create, an update (its 'file' columns),
 *          an update with its links, an autolink and a replace of links
 *          (7.27.0).
 *
 *          And which instance is the primary of a key: a create or a save
 *          of an instance does not move it at run time, and a reload makes
 *          the newest record of the key the primary, whatever its version.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <signal.h>
#include <limits.h>

#include <gobj.h>
#include <timeranger2.h>
#include <tr_treedb.h>
#include <yev_loop.h>
#include <testing.h>
#include <helpers.h>

#include "schema_sample.c"

#define APP "test_tr_treedb_update_instance"

/***************************************************************
 *              Constants
 ***************************************************************/
#define DATABASE    "tr_update_instance"
#define TOPIC_NAME  "items"
#define PKEY2_NAME  "version"

/***************************************************************
 *              Prototypes
 ***************************************************************/
PRIVATE void yuno_catch_signals(void);

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE yev_loop_h yev_loop;

/***************************************************************************
 *  A runtime update must surface through the pkey2 secondary index:
 *      - treedb_get_instance() returns the new value
 *      - treedb_list_instances() returns the new value
 *      - primary and pkey2 lookups still return the SAME node pointer
 ***************************************************************************/
PRIVATE int test_update_refreshes_secondary_index(
    json_t *tranger,
    const char *treedb_name
)
{
    int result = 0;
    const char *test = "update refreshes pkey2 secondary index";
    time_measure_t time_measure;
    set_expected_results(test, NULL, NULL, NULL, 1);
    MT_START_TIME(time_measure)

    /*------------------------------------*
     *  The node was created and the treedb
     *  was reloaded from disk by the caller,
     *  so the primary and pkey2 indexes now
     *  hold SEPARATE objects (the condition
     *  that triggered the staleness bug).
     *------------------------------------*
     *  Sanity: visible as "old" by pkey2
     *------------------------------------*/
    json_t *inst = treedb_get_instance(
        tranger, treedb_name, TOPIC_NAME, PKEY2_NAME, "item-1", "v1"
    );
    if(!inst || strcmp(kw_get_str(0, inst, "payload", "", 0), "old") != 0) {
        printf("%s  FAIL: pkey2 instance not 'old' before update%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }

    /*------------------------------------*
     *  Update the node to payload "new"
     *------------------------------------*/
    json_t *node = treedb_get_node(tranger, treedb_name, TOPIC_NAME, "item-1");
    treedb_update_node(
        tranger,
        node,
        json_pack("{s:s}", "payload", "new"),
        TRUE  // save
    );

    /*------------------------------------*
     *  THE regression check:
     *  the pkey2 secondary index must now
     *  reflect "new", not the stale "old"
     *------------------------------------*/
    json_t *inst2 = treedb_get_instance(
        tranger, treedb_name, TOPIC_NAME, PKEY2_NAME, "item-1", "v1"
    );
    const char *payload2 = inst2? kw_get_str(0, inst2, "payload", "", 0) : "";
    if(strcmp(payload2, "new") != 0) {
        printf("%s  FAIL: pkey2 instance shows '%s' after update, expected 'new'%s\n",
            On_Red BWhite, payload2, Color_Off);
        result += -1;
    }

    /*  Same node object shared by both indexes  */
    if(inst2 != node) {
        printf("%s  FAIL: primary and pkey2 lookups return different pointers%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }

    /*------------------------------------*
     *  Same through treedb_list_instances
     *  (the path the agent's list-binaries
     *  uses via gobj_list_instances)
     *------------------------------------*/
    json_t *list = treedb_list_instances(
        tranger, treedb_name, TOPIC_NAME, PKEY2_NAME,
        json_pack("{s:s}", "id", "item-1"),
        NULL
    );
    BOOL found_new = FALSE;
    int idx; json_t *row;
    json_array_foreach(list, idx, row) {
        if(strcmp(kw_get_str(0, row, "version", "", 0), "v1") == 0 &&
           strcmp(kw_get_str(0, row, "payload", "", 0), "new") == 0) {
            found_new = TRUE;
        }
    }
    JSON_DECREF(list)
    if(!found_new) {
        printf("%s  FAIL: list_instances did not surface the updated payload%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }

    MT_INCREMENT_COUNT(time_measure, 1)
    MT_PRINT_TIME(time_measure, test)
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  A NEW INSTANCE of a parent, linked to a child that already names it,
 *  writes nothing: the hook of the instance is what fills, and a hook
 *  lives in memory. The child's fkey already carries "items^item-1^parts"
 *  -- the ref names the parent's ID, which both instances share -- so
 *  saving the child would append a record identical to the one on disk.
 *
 *  This is the agent's `create-yuno` of a second instance of a yuno: it
 *  used to append one record to `binaries` and one to `configurations`
 *  every time.
 ***************************************************************************/
PRIVATE int test_link_from_a_new_instance_writes_nothing(
    json_t *tranger,
    const char *treedb_name
)
{
    int result = 0;
    const char *test = "a link from a new instance of the parent writes nothing";
    time_measure_t time_measure;
    set_expected_results(test, NULL, NULL, NULL, 1);
    MT_START_TIME(time_measure)

    /*  The child, hanging from the v1 instance  */
    json_t *part = treedb_create_node(
        tranger, treedb_name, "parts", json_pack("{s:s}", "id", "part-1")
    );
    json_t *item_v1 = treedb_get_node(tranger, treedb_name, TOPIC_NAME, "item-1");
    if(treedb_link_nodes(tranger, "parts", item_v1, part)<0) {
        printf("%s  FAIL: cannot link the part to the v1 instance%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    json_int_t rowid_before = kw_get_int(0, part, "__md_treedb__`g_rowid", 0, 0);

    /*  A NEW instance of the same item: its `parts` hook is empty  */
    treedb_create_node(
        tranger, treedb_name, TOPIC_NAME,
        json_pack("{s:s, s:s, s:s}", "id", "item-1", "version", "v9", "payload", "new")
    );
    json_t *item_v9 = treedb_get_instance(
        tranger, treedb_name, TOPIC_NAME, PKEY2_NAME, "item-1", "v9"
    );
    if(!item_v9) {
        printf("%s  FAIL: no v9 instance%s\n", On_Red BWhite, Color_Off);
        result += -1;
        MT_INCREMENT_COUNT(time_measure, 1)
        MT_PRINT_TIME(time_measure, test)
        result += test_json(NULL);
        return result;
    }

    if(treedb_link_nodes(tranger, "parts", item_v9, part)<0) {
        printf("%s  FAIL: cannot link the part to the v9 instance%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }

    json_int_t rowid_after = kw_get_int(0, part, "__md_treedb__`g_rowid", 0, 0);
    if(rowid_after != rowid_before) {
        printf("%s  FAIL: the link saved the child (g_rowid %d -> %d)%s\n",
            On_Red BWhite, (int)rowid_before, (int)rowid_after, Color_Off);
        result += -1;
    }
    /*  ...and the hook of the new instance DID take the child  */
    json_t *hook = kw_get_list(0, item_v9, "parts", 0, 0);
    if(json_array_size(hook) != 1) {
        printf("%s  FAIL: the hook of the v9 instance holds %d children%s\n",
            On_Red BWhite, (int)json_array_size(hook), Color_Off);
        result += -1;
    }

    MT_INCREMENT_COUNT(time_measure, 1)
    MT_PRINT_TIME(time_measure, test)
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  A pkey2 value names an instance, so an update cannot change it.
 *  It used to be applied in place: on disk the new value became a second
 *  instance, while in memory BOTH slots held the live node (listed twice
 *  with the new content), and a delete of the old instance tombstoned the
 *  rows of the new one. An empty value is the way in from the wire:
 *  `required` only asks for the key, and C_NODE's lookup skips an empty
 *  pkey2, so `update-node id=X version=""` reached the primary.
 ***************************************************************************/
PRIVATE int test_update_cannot_change_pkey2(
    json_t *tranger,
    const char *treedb_name
)
{
    int result = 0;
    const char *test = "update cannot change a pkey2 value";
    time_measure_t time_measure;
    set_expected_results(
        test,
        json_pack("[{s:s}, {s:s}]",
            "msg", "An update cannot change a pkey2 value, create the instance",
            "msg", "An update cannot change a pkey2 value, create the instance"
        ),
        NULL, NULL, 1
    );
    MT_START_TIME(time_measure)

    json_t *node = treedb_get_node(tranger, treedb_name, TOPIC_NAME, "item-1");
    json_int_t g_rowid = kw_get_int(0, node, "__md_treedb__`g_rowid", 0, 0);

    const char *new_values[] = {"v2", ""};
    for(size_t i=0; i<sizeof(new_values)/sizeof(new_values[0]); i++) {
        json_t *ret = treedb_update_node(
            tranger,
            node,
            json_pack("{s:s, s:s}", "version", new_values[i], "payload", "moved"),
            TRUE  // save
        );
        if(ret) {
            printf("%s  FAIL: update to version '%s' was accepted%s\n",
                On_Red BWhite, new_values[i], Color_Off);
            result += -1;
        }
    }

    if(strcmp(kw_get_str(0, node, "version", "", 0), "v1") != 0 ||
       strcmp(kw_get_str(0, node, "payload", "", 0), "new") != 0) {
        printf("%s  FAIL: a refused update touched the node: version '%s', payload '%s'%s\n",
            On_Red BWhite,
            kw_get_str(0, node, "version", "", 0),
            kw_get_str(0, node, "payload", "", 0),
            Color_Off);
        result += -1;
    }
    if(kw_get_int(0, node, "__md_treedb__`g_rowid", 0, 0) != g_rowid) {
        printf("%s  FAIL: a refused update appended a record%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }

    json_t *list = treedb_list_instances(
        tranger, treedb_name, TOPIC_NAME, PKEY2_NAME,
        json_pack("{s:s}", "id", "item-1"),
        NULL
    );
    if(json_array_size(list) != 1) {
        printf("%s  FAIL: %d instances after the refused updates, expected 1%s\n",
            On_Red BWhite, (int)json_array_size(list), Color_Off);
        result += -1;
    }
    JSON_DECREF(list)

    /*  Carrying the SAME value is an ordinary update (C_NODE sends it)  */
    if(!treedb_update_node(
        tranger,
        node,
        json_pack("{s:s, s:s}", "version", "v1", "payload", "same-version"),
        TRUE
    )) {
        printf("%s  FAIL: an update carrying the same pkey2 value was refused%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }

    MT_INCREMENT_COUNT(time_measure, 1)
    MT_PRINT_TIME(time_measure, test)
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  A NUL in the id or in a pkey2 value, from C: refused by a create and by
 *  an update, with an ERROR, and nothing written. A create of "nul\0evil"
 *  took the key "nul"; an update of item-nul with the id "item-nul\0x"
 *  saved that id under "item-nul", kept after a reload.
 ***************************************************************************/
PRIVATE int test_nul_in_a_name_of_the_node(
    json_t *tranger,
    const char *treedb_name
)
{
    int result = 0;
    const char *test = "a NUL in the id or a pkey2 value is refused";
    time_measure_t time_measure;
    set_expected_results(
        test,
        json_pack("[{s:s}, {s:s}, {s:s}, {s:s}]",
            "msg", "Invalid id or pkey2 value: it holds a NUL",
            "msg", "Invalid id or pkey2 value: it holds a NUL",
            "msg", "Invalid id or pkey2 value: it holds a NUL",
            "msg", "Invalid id or pkey2 value: it holds a NUL"
        ),
        NULL, NULL, 1
    );
    MT_START_TIME(time_measure)

    json_t *created = treedb_create_node(
        tranger, treedb_name, TOPIC_NAME,
        json_pack("{s:s%, s:s, s:s}", "id", "nul\0evil", (size_t)8, "version", "v1", "payload", "x")
    );
    if(created || treedb_get_node(tranger, treedb_name, TOPIC_NAME, "nul")) {
        printf("%s  FAIL: a create of an id with a NUL was taken%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    created = treedb_create_node(
        tranger, treedb_name, TOPIC_NAME,
        json_pack("{s:s, s:s%, s:s}", "id", "nul-version", "version", "v1\0x", (size_t)4, "payload", "x")
    );
    if(created || treedb_get_node(tranger, treedb_name, TOPIC_NAME, "nul-version")) {
        printf("%s  FAIL: a create of a pkey2 value with a NUL was taken%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }

    json_t *node = treedb_create_node(
        tranger, treedb_name, TOPIC_NAME,
        json_pack("{s:s, s:s, s:s}", "id", "item-nul", "version", "v1", "payload", "kept")
    );
    if(!node) {
        printf("%s  FAIL: the node of the update cannot be created%s\n", On_Red BWhite, Color_Off);
        result += -1;
        result += test_json(NULL);
        return result;
    }
    json_int_t g_rowid = kw_get_int(0, node, "__md_treedb__`g_rowid", 0, 0);
    json_t *updated = treedb_update_node(   // the same version: no pkey2 change
        tranger,
        node,
        json_pack("{s:s%, s:s, s:s}", "id", "item-nul\0x", (size_t)10, "version", "v1", "payload", "nul"),
        TRUE  // save
    );
    if(updated) {
        printf("%s  FAIL: an update with an id with a NUL was taken%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    updated = treedb_update_node(
        tranger,
        node,
        json_pack("{s:s, s:s%, s:s}", "id", "item-nul", "version", "v1\0x", (size_t)4, "payload", "nul"),
        TRUE  // save
    );
    if(updated) {
        printf("%s  FAIL: an update with a pkey2 value with a NUL was taken%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    json_t *jn_id = json_object_get(node, "id");
    if(json_string_length(jn_id) != strlen("item-nul") ||
            strcmp(kw_get_str(0, node, "payload", "", 0), "nul")==0 ||
            kw_get_int(0, node, "__md_treedb__`g_rowid", 0, 0) != g_rowid) {
        printf("%s  FAIL: a refused update touched the node%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }

    MT_INCREMENT_COUNT(time_measure, 1)
    MT_PRINT_TIME(time_measure, test)
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  A NUL in a reference of an fkey column, from C: refused by a create, an
 *  update, an update with its links, an autolink and a replace of links,
 *  with an ERROR, and nothing written. C
 *  reads a ref up to the NUL: "\0items^item-1^parts" was the empty ref,
 *  left out, and the create saved the part with no parent and no log; a
 *  ref with the NUL after its three parts linked the part to item-1.
 ***************************************************************************/
PRIVATE int test_nul_in_an_fkey_ref(
    json_t *tranger,
    const char *treedb_name
)
{
    int result = 0;
    const char *test = "a NUL in an fkey reference is refused";
    time_measure_t time_measure;
    set_expected_results(
        test,
        json_pack("[{s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}]",
            "msg", "Invalid fkey reference: it holds a NUL",
            "msg", "Invalid fkey reference: it holds a NUL",
            "msg", "Invalid fkey reference: it holds a NUL",
            "msg", "Invalid fkey reference: it holds a NUL",
            "msg", "Invalid fkey reference: it holds a NUL",
            "msg", "Invalid fkey reference: it holds a NUL"
        ),
        NULL, NULL, 1
    );
    MT_START_TIME(time_measure)

    json_t *created = treedb_create_node(
        tranger, treedb_name, "parts",
        json_pack("{s:s, s:s%}", "id", "part-nul", "item", "\0items^item-1^parts", (size_t)19)
    );
    if(created || treedb_get_node(tranger, treedb_name, "parts", "part-nul")) {
        printf("%s  FAIL: a create with an fkey ref that begins with a NUL was taken%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    created = treedb_create_node(
        tranger, treedb_name, "parts",
        json_pack("{s:s, s:s%}", "id", "part-nul2", "item", "items^item-1^parts\0evil", (size_t)23)
    );
    if(created || treedb_get_node(tranger, treedb_name, "parts", "part-nul2")) {
        printf("%s  FAIL: a create with an fkey ref with a NUL after it was taken%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }

    json_t *part = treedb_create_node(
        tranger, treedb_name, "parts",
        json_pack("{s:s}", "id", "part-nul3")
    );
    if(!part) {
        printf("%s  FAIL: the part of the update cannot be created%s\n", On_Red BWhite, Color_Off);
        result += -1;
        result += test_json(NULL);
        return result;
    }
    json_int_t g_rowid = kw_get_int(0, part, "__md_treedb__`g_rowid", 0, 0);
    json_t *updated = treedb_update_node_and_links(
        tranger,
        part,
        json_pack("{s:s, s:s%}", "id", "part-nul3", "item", "items^item-1^parts\0evil", (size_t)23),
        TRUE,   // with fields
        NULL
    );
    if(updated) {
        printf("%s  FAIL: an update with links with an fkey ref with a NUL was taken%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    if(kw_get_int(0, part, "__md_treedb__`g_rowid", 0, 0) != g_rowid ||
            !empty_string(kw_get_str(0, part, "item", "", 0))) {
        printf("%s  FAIL: a refused update with links touched the part%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }

    /*
     *  The other writes that read an fkey ref of a kw: a parent that
     *  exists (item-nul, left by the test above), so a ref read up to its
     *  NUL links the part to it
     */
    if(!treedb_get_node(tranger, treedb_name, TOPIC_NAME, "item-nul")) {
        printf("%s  FAIL: the parent of the links is missing%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    if(treedb_update_node(
            tranger,
            part,
            json_pack("{s:s, s:s%}", "id", "part-nul3", "item", "items^item-nul^parts\0evil", (size_t)25),
            TRUE
        )) {
        printf("%s  FAIL: an update with an fkey ref with a NUL was taken%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    if(treedb_autolink(
            tranger,
            part,
            json_pack("{s:s%}", "item", "items^item-nul^parts\0evil", (size_t)25),
            TRUE
        ) == 0) {
        printf("%s  FAIL: an autolink with an fkey ref with a NUL was taken%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    if(treedb_replace_links(
            tranger,
            part,
            json_pack("{s:s%}", "item", "items^item-nul^parts\0evil", (size_t)25),
            TRUE
        ) == 0) {
        printf("%s  FAIL: a replace of links with an fkey ref with a NUL was taken%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    if(kw_get_int(0, part, "__md_treedb__`g_rowid", 0, 0) != g_rowid ||
            !empty_string(kw_get_str(0, part, "item", "", 0))) {
        printf("%s  FAIL: a refused write of an fkey ref with a NUL linked the part: '%s'%s\n",
            On_Red BWhite, kw_get_str(0, part, "item", "", 0), Color_Off);
        result += -1;
    }

    MT_INCREMENT_COUNT(time_measure, 1)
    MT_PRINT_TIME(time_measure, test)
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  A child hooked by two instances of one parent (item-1 v1 and v9, left
 *  by the test above) and unlinked from ONE of them is gone from the hook
 *  of both: the child's fkey names the parent's id, not an instance.
 *
 *  Up to 7.24.1 it stayed in the other instance's hook,
 *  and the refusal of an unlink from a parent the child does not name then
 *  made that parent impossible to delete, even with force, until a reload.
 ***************************************************************************/
PRIVATE int test_unlink_from_one_instance_frees_every_instance(
    json_t *tranger,
    const char *treedb_name
)
{
    int result = 0;
    const char *test = "unlink from one instance of the parent frees every instance";
    time_measure_t time_measure;
    set_expected_results(test, NULL, NULL, NULL, 1);
    MT_START_TIME(time_measure)

    json_t *part = treedb_get_node(tranger, treedb_name, "parts", "part-1");
    json_t *item_v1 = treedb_get_instance(
        tranger, treedb_name, TOPIC_NAME, PKEY2_NAME, "item-1", "v1"
    );
    json_t *item_v9 = treedb_get_instance(
        tranger, treedb_name, TOPIC_NAME, PKEY2_NAME, "item-1", "v9"
    );
    if(!part || !item_v1 || !item_v9) {
        printf("%s  FAIL: the part or an instance is missing%s\n", On_Red BWhite, Color_Off);
        result += -1;
        result += test_json(NULL);
        return result;
    }

    if(treedb_unlink_nodes(tranger, "parts", item_v9, part)<0) {
        printf("%s  FAIL: cannot unlink the part from the v9 instance%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    if(json_array_size(kw_get_list(0, item_v1, "parts", 0, 0)) != 0) {
        printf("%s  FAIL: the v1 instance still hooks the unlinked part%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    if(json_array_size(kw_get_list(0, item_v9, "parts", 0, 0)) != 0) {
        printf("%s  FAIL: the v9 instance still hooks the unlinked part%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }

    json_t *item = treedb_get_node(tranger, treedb_name, TOPIC_NAME, "item-1");
    if(treedb_delete_node(tranger, item, json_pack("{s:b}", "force", 1))<0) {
        printf("%s  FAIL: the parent cannot be deleted after the unlink%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }

    MT_INCREMENT_COUNT(time_measure, 1)
    MT_PRINT_TIME(time_measure, test)
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  A DICT hook keeps the PRIMARY instance of a child, like an array hook
 *  keeps the one it has. It took the newest: a second instance of the
 *  child replaced the entry, a delete_instance of it left it there, and a
 *  forced delete of the parent unlinked -- and so SAVED -- the deleted
 *  instance: it came back on disk, as the primary after a reload (up to
 *  7.24.1; the agent's binaries and configurations).
 ***************************************************************************/
PRIVATE int test_dict_hook_keeps_the_primary_instance(
    json_t *tranger,
    const char *treedb_name
)
{
    int result = 0;
    const char *test = "a dict hook keeps the primary instance of a child";
    time_measure_t time_measure;
    set_expected_results(test, NULL, NULL, NULL, 1);
    MT_START_TIME(time_measure)

    json_t *item = treedb_create_node(
        tranger, treedb_name, TOPIC_NAME,
        json_pack("{s:s, s:s}", "id", "item-2", "version", "v1")
    );
    /*  'a' linked to the parent; 'b', a new instance, inherits the link  */
    json_t *gadget_a = treedb_create_node(
        tranger, treedb_name, "gadgets",
        json_pack("{s:s, s:s}", "id", "g-1", "version", "a")
    );
    if(treedb_link_nodes(tranger, "gadgets", item, gadget_a)<0) {
        printf("%s  FAIL: cannot link the instance 'a'%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    treedb_create_node(
        tranger, treedb_name, "gadgets",
        json_pack("{s:s, s:s}", "id", "g-1", "version", "b")
    );
    json_t *primary = treedb_get_node(tranger, treedb_name, "gadgets", "g-1");
    json_t *gadget_b = treedb_get_instance(
        tranger, treedb_name, "gadgets", PKEY2_NAME, "g-1", "b"
    );
    if(!item || !primary || !gadget_b || gadget_b == primary) {
        printf("%s  FAIL: expected a primary instance and a second one 'b'%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
        result += test_json(NULL);
        return result;
    }
    json_t *hooked = json_object_get(kw_get_dict(0, item, "gadgets", 0, 0), "g-1");
    if(hooked != primary) {
        printf("%s  FAIL: the dict hook holds a non-primary instance of the child%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }

    if(treedb_delete_instance(tranger, gadget_b, PKEY2_NAME, NULL)<0) {
        printf("%s  FAIL: cannot delete the instance 'b'%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    if(treedb_delete_node(tranger, item, json_pack("{s:b}", "force", 1))<0) {
        printf("%s  FAIL: cannot delete the parent with force%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }

    /*  What is on disk says it: a reload must not bring 'b' back  */
    treedb_close_db(tranger, treedb_name);
    json_t *jn_schema = legalstring2json(schema_sample, TRUE);
    if(!treedb_open_db(tranger, treedb_name, jn_schema, 0)) {
        result += -1;
    }
    if(treedb_get_instance(tranger, treedb_name, "gadgets", PKEY2_NAME, "g-1", "b")) {
        printf("%s  FAIL: the deleted instance 'b' came back after a reload%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }

    MT_INCREMENT_COUNT(time_measure, 1)
    MT_PRINT_TIME(time_measure, test)
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  Which instance is the primary of a key with pkey2s.
 *
 *  At run time a create of a new instance does not move the primary, and
 *  a save of an instance does not either. A reload makes the newest
 *  RECORD of the key the primary, whatever its version: here the update
 *  of the oldest version. A create of a key loaded from disk does not
 *  move it either. It is the design (the pre-v7 treedb did the same):
 *  the agent's install-binary and find-new-yunos create=1 leave the
 *  primary where it is until deactivate-snap reloads.
 ***************************************************************************/
PRIVATE const char *version_of_the_primary(
    json_t *tranger,
    const char *treedb_name,
    const char *id
)
{
    json_t *primary = treedb_get_node(tranger, treedb_name, TOPIC_NAME, id);
    return primary? kw_get_str(0, primary, PKEY2_NAME, "", 0) : "";
}

PRIVATE int test_which_instance_is_the_primary(
    json_t *tranger,
    const char *treedb_name
)
{
    int result = 0;
    const char *test = "which instance is the primary of a key with pkey2s";
    time_measure_t time_measure;
    set_expected_results(test, NULL, NULL, NULL, 1);
    MT_START_TIME(time_measure)

    const char *versions[] = {"7.34.3", "7.34.0", "7.34.5"};
    for(size_t i = 0; i < sizeof(versions)/sizeof(versions[0]); i++) {
        if(!treedb_create_node(
                tranger, treedb_name, TOPIC_NAME,
                json_pack("{s:s, s:s}", "id", "item-p", "version", versions[i]))) {
            printf("%s  FAIL: cannot create the instance %s%s\n",
                On_Red BWhite, versions[i], Color_Off);
            result += -1;
        }
    }
    const char *v = version_of_the_primary(tranger, treedb_name, "item-p");
    if(strcmp(v, "7.34.3") != 0) {
        printf("%s  FAIL: after the creates the primary is '%s', expected the first one, 7.34.3%s\n",
            On_Red BWhite, v, Color_Off);
        result += -1;
    }

    json_t *oldest = treedb_get_instance(
        tranger, treedb_name, TOPIC_NAME, PKEY2_NAME, "item-p", "7.34.0"
    );
    if(!oldest || !treedb_update_node(
            tranger, oldest, json_pack("{s:s}", "payload", "saved last"), TRUE)) {
        printf("%s  FAIL: cannot update the instance 7.34.0%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    v = version_of_the_primary(tranger, treedb_name, "item-p");
    if(strcmp(v, "7.34.3") != 0) {
        printf("%s  FAIL: after the update the primary is '%s', expected 7.34.3%s\n",
            On_Red BWhite, v, Color_Off);
        result += -1;
    }

    treedb_close_db(tranger, treedb_name);
    json_t *jn_schema = legalstring2json(schema_sample, TRUE);
    if(!treedb_open_db(tranger, treedb_name, jn_schema, 0)) {
        result += -1;
    }
    v = version_of_the_primary(tranger, treedb_name, "item-p");
    if(strcmp(v, "7.34.0") != 0) {
        printf("%s  FAIL: after the reload the primary is '%s', expected 7.34.0 (its record is the newest)%s\n",
            On_Red BWhite, v, Color_Off);
        result += -1;
    }

    if(!treedb_create_node(
            tranger, treedb_name, TOPIC_NAME,
            json_pack("{s:s, s:s}", "id", "item-p", "version", "7.34.6"))) {
        printf("%s  FAIL: cannot create the instance 7.34.6%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    v = version_of_the_primary(tranger, treedb_name, "item-p");
    if(strcmp(v, "7.34.0") != 0) {
        printf("%s  FAIL: a create moved the primary of a key loaded from disk to '%s'%s\n",
            On_Red BWhite, v, Color_Off);
        result += -1;
    }

    MT_INCREMENT_COUNT(time_measure, 1)
    MT_PRINT_TIME(time_measure, test)
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  EV_TREEDB_NODE_CREATED comes once for each create, with the node in the
 *  index of its pkey2: the first instance of a key too. Up to 7.44.5 that one
 *  came before the index had it
 ***************************************************************************/
PRIVATE int created_events = 0;
PRIVATE int created_out_of_the_index = 0;

PRIVATE int created_callback(
    void *user_data,
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name,
    const char *operation,
    json_t *node    // owned
)
{
    if(strcmp(operation, EV_TREEDB_NODE_CREATED) == 0) {
        created_events++;
        if(treedb_get_instance(tranger, treedb_name, topic_name, PKEY2_NAME,
                kw_get_str(0, node, "id", "", 0), kw_get_str(0, node, PKEY2_NAME, "", 0)) != node) {
            created_out_of_the_index++;
        }
    }
    JSON_DECREF(node)
    return 0;
}

PRIVATE int test_created_with_every_index(
    json_t *tranger,
    const char *treedb_name
)
{
    int result = 0;
    const char *test = "the created event comes with the node in every index";
    set_expected_results(test, NULL, NULL, NULL, 1);

    treedb_set_callback(tranger, treedb_name, created_callback, 0, 0);
    treedb_create_node(tranger, treedb_name, TOPIC_NAME,
        json_pack("{s:s, s:s}", "id", "item-ev", "version", "1"));
    treedb_create_node(tranger, treedb_name, TOPIC_NAME,
        json_pack("{s:s, s:s}", "id", "item-ev", "version", "2"));
    treedb_set_callback(tranger, treedb_name, 0, 0, 0);

    if(created_events != 2 || created_out_of_the_index != 0) {
        printf("%s  FAIL: %d created events (expected 2), %d with the node out of its index%s\n",
            On_Red BWhite, created_events, created_out_of_the_index, Color_Off);
        result += -1;
    }

    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *              do_test
 ***************************************************************************/
PRIVATE int do_test(void)
{
    int result = 0;
    const char *home = getenv("HOME");
    char path_root[PATH_MAX];
    char path_database[PATH_MAX];

    build_path(path_root, sizeof(path_root), home, "tests_yuneta", NULL);
    mkrdir(path_root, 02770);

    build_path(path_database, sizeof(path_database), path_root, DATABASE, NULL);
    rmrdir(path_database);

    /*------------------------------------*
     *  Open tranger as master
     *------------------------------------*/
    json_t *tranger;
    {
        const char *test = "open tranger";
        set_expected_results(
            test,
            json_pack("[{s:s}]", "msg", "Creating __timeranger2__.json"),
            NULL, NULL, 1
        );

        json_t *jn_tranger = json_pack("{s:s, s:s, s:b, s:i}",
            "path", path_root,
            "database", DATABASE,
            "master", 1,
            "on_critical_error", LOG_OPT_TRACE_STACK
        );
        tranger = tranger2_startup(0, jn_tranger, 0);
        result += test_json(NULL);
    }

    /*------------------------------------*
     *  Open treedb with the schema
     *------------------------------------*/
    const char *treedb_name = "treedb_update_instance";
    {
        const char *test = "open treedb";
        /*  treedb_open_db creates __snaps__ + __graphs__ + items + gadgets + parts + __assets__ + __icons__  */
        set_expected_results(
            test,
            json_pack("[{s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}]",
                "msg", "Creating topic",
                "msg", "Creating topic",
                "msg", "Creating topic",
                "msg", "Creating topic",
                "msg", "Creating topic",
                "msg", "Creating topic",
                "msg", "Creating topic"
            ),
            NULL, NULL, 1
        );

        helper_quote2doublequote(schema_sample);
        json_t *jn_schema = legalstring2json(schema_sample, TRUE);
        if(!jn_schema) {
            printf("Can't decode schema_sample json\n");
            exit(-1);
        }

        if(!treedb_open_db(tranger, treedb_name, jn_schema, 0)) {
            result += -1;
        }
        result += test_json(NULL);
    }

    /*------------------------------------*
     *  Seed a node and persist it
     *------------------------------------*/
    {
        const char *test = "seed node";
        set_expected_results(test, NULL, NULL, NULL, 1);
        treedb_create_node(
            tranger, treedb_name, TOPIC_NAME,
            json_pack("{s:s, s:s, s:s}",
                "id", "item-1",
                "version", "v1",
                "payload", "old"
            )
        );
        result += test_json(NULL);
    }

    /*------------------------------------*
     *  Reload the treedb from disk so the
     *  primary and pkey2 indexes are rebuilt
     *  as SEPARATE objects (the load callbacks
     *  run), reproducing the agent's startup
     *  state where the staleness bug appears.
     *------------------------------------*/
    {
        const char *test = "reload treedb";
        set_expected_results(test, NULL, NULL, NULL, 1);
        treedb_close_db(tranger, treedb_name);
        json_t *jn_schema2 = legalstring2json(schema_sample, TRUE);
        if(!treedb_open_db(tranger, treedb_name, jn_schema2, 0)) {
            result += -1;
        }
        result += test_json(NULL);
    }

    /*------------------------------------*
     *  Execute scenario
     *------------------------------------*/
    result += test_update_refreshes_secondary_index(tranger, treedb_name);
    result += test_update_cannot_change_pkey2(tranger, treedb_name);
    result += test_link_from_a_new_instance_writes_nothing(tranger, treedb_name);
    result += test_unlink_from_one_instance_frees_every_instance(tranger, treedb_name);
    result += test_dict_hook_keeps_the_primary_instance(tranger, treedb_name);
    result += test_which_instance_is_the_primary(tranger, treedb_name);
    result += test_created_with_every_index(tranger, treedb_name);
    result += test_nul_in_a_name_of_the_node(tranger, treedb_name);
    result += test_nul_in_an_fkey_ref(tranger, treedb_name);

    /*------------------------------------*
     *  Shutdown
     *------------------------------------*/
    {
        const char *test = "close and shutdown";
        set_expected_results(test, NULL, NULL, NULL, 1);
        treedb_close_db(tranger, treedb_name);
        tranger2_shutdown(tranger);
        result += test_json(NULL);
    }

    return result;
}

/***************************************************************************
 *              Main
 ***************************************************************************/
int main(int argc, char *argv[])
{
    sys_malloc_fn_t malloc_func;
    sys_free_fn_t free_func;

    gbmem_get_json_allocators(
        &malloc_func,
        &free_func
    );

    json_set_alloc_funcs(
        malloc_func,
        free_func
    );

    unsigned long memory_check_list[] = {0, 0};
    set_memory_check_list(memory_check_list);

    init_backtrace_with_backtrace(argv[0]);
    set_show_backtrace_fn(show_backtrace_with_backtrace);

    gobj_start_up(
        argc,
        argv,
        NULL, NULL, NULL, NULL, NULL, NULL
    );

    yuno_catch_signals();

    /*--------------------------------*
     *      Log handlers
     *--------------------------------*/
    gobj_log_add_handler("stdout", "stdout", LOG_OPT_ALL, 0);

    gobj_log_register_handler(
        "testing",
        0,
        capture_log_write,
        0
    );
    gobj_log_add_handler("test_capture", "testing", LOG_OPT_UP_INFO, 0);

    /*--------------------------------*
     *      Event loop
     *--------------------------------*/
    yev_loop_create(
        0,
        2024,
        10,
        NULL,
        &yev_loop
    );

    /*--------------------------------*
     *      Test
     *--------------------------------*/
    int result = do_test();

    yev_loop_stop(yev_loop);
    yev_loop_destroy(yev_loop);

    gobj_end();

    if(get_cur_system_memory() != 0) {
        printf("%sERROR --> %s%s\n", On_Red BWhite, "system memory not free", Color_Off);
        print_track_mem();
        result += -1;
    }

    if(result < 0) {
        printf("<-- %sTEST FAILED%s: %s\n", On_Red BWhite, Color_Off, APP);
    }
    return test_exit_code(result);
}

/***************************************************************************
 *              Signal handlers
 ***************************************************************************/
PRIVATE void quit_sighandler(int sig)
{
    static int xtimes_once = 0;
    xtimes_once++;
    yev_loop_reset_running(yev_loop);
    if(xtimes_once > 1) {
        exit(-1);
    }
}

PUBLIC void yuno_catch_signals(void)
{
    struct sigaction sigIntHandler;

    signal(SIGPIPE, SIG_IGN);
    signal(SIGTERM, SIG_IGN);

    memset(&sigIntHandler, 0, sizeof(sigIntHandler));
    sigIntHandler.sa_handler = quit_sighandler;
    sigemptyset(&sigIntHandler.sa_mask);
    sigIntHandler.sa_flags = SA_NODEFER|SA_RESTART;
    sigaction(SIGALRM, &sigIntHandler, NULL);
    sigaction(SIGQUIT, &sigIntHandler, NULL);
    sigaction(SIGINT, &sigIntHandler, NULL);
}
