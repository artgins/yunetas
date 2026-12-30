/****************************************************************************
 *          test_tr_treedb_files.c
 *
 *          Regression coverage for the 'file' column and __assets__:
 *          the bytes of a node live on disk under the treedb, the index
 *          in memory, and the column holds an fkey into __assets__.
 *
 *          Each case nails a claim of DESIGN-treedb-files.md that, if it
 *          broke, would break QUIETLY:
 *            1. the bytes are not in the record
 *            2. the id is the hash of the BYTES (a lying client is refused)
 *            3. the ceiling is applied before decoding
 *            4. the type is read from the bytes
 *            5. the derived hooks persist nothing
 *            6. the gc, three ways (unlinked / live link / snapshot link)
 *            7. one kw, two files (a gbuffer and a manifest of slices)
 *            8. no leak
 *            9. one asset, ONE blob, and a snapshot refuses the delete
 *           9b. a row that came without its bytes does not say their type
 *           10. the hooks follow the schema at RUN TIME, both ways
 *           11. the write path links a file column itself, autolink or not
 *           12. two treedbs on one tranger share __assets__: the gc and the
 *               delete read every treedb's links, and a delete empties
 *               every treedb's index
 *          12b. a treedb of the tranger that is closed: nothing is taken
 *           13. the gc holds what an activation would LOAD; a deleted snap
 *               holds nothing
 *           14. a `file` column names its OWN asset hook, or it is refused
 *          14b. a NUL in the reference of a `file` column is refused by an
 *               update, as by a create
 *           15. a second arrival with no name keeps the stored one
 *           16. the gc takes the bytes that no row names
 *           17. a second arrival under the SAME name appends nothing
 *           18. a create of an existing id stores no file
 *           19. `now` is stamped by every write, `writable` or not
 *           20. a replica writes no file and moves no link
 *           21-24. the guards of the gc fail closed on what did not load
 *           25, 26. the same after a restart, with the store damaged while down
 *           27. the gc, and the delete of an asset, refuse while a snap is active
 *           28. and while a topic with files is not open
 *           28. treedb_gc_files2() reports what a refused gc still swept
 *           29. a failed autolink still tells the asset write it caused
 *           30. a manifest whose keys have another type is refused: a
 *               warning (it comes from a peer), no stack, nothing stored
 *           31. a create whose id is too long for a directory stores no file
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <signal.h>
#include <limits.h>
#include <unistd.h>
#include <sys/stat.h>

#include <gobj.h>
#include <timeranger2.h>
#include <tr_treedb.h>
#include <yev_loop.h>
#include <testing.h>
#include <helpers.h>

#include "schema_sample.c"

#define APP "test_tr_treedb_files"

/***************************************************************
 *              Constants
 ***************************************************************/
#define DATABASE    "tr_files"
#define TREEDB_NAME "treedb_files"

/*
 *  Fixtures: the first bytes are what the sniffer reads, the rest is
 *  filler that makes each one a different asset.
 */
#define PNG_A   "\x89PNG\r\n\x1a\n" "IHDR fixture A, not a real image but it starts like one"
#define PNG_B   "\x89PNG\r\n\x1a\n" "IHDR fixture B, a different photograph"
#define PNG_C   "\x89PNG\r\n\x1a\n" "IHDR fixture C, held only by a snapshot"
#define PNG_D   "\x89PNG\r\n\x1a\n" "IHDR fixture D, shared by two treedbs of one tranger"
#define PNG_E   "\x89PNG\r\n\x1a\n" "IHDR fixture E, named by an instance no activation would load"
#define JPG_A   "\xff\xd8\xff\xe0" "JFIF fixture, a label code"
#define PDF_A   "%PDF-1.4\n%fixture plan\n"
#define PDF_B   "%PDF-1.4\n%fixture plan of a run-time topic\n"
#define PNG_F   "\x89PNG\r\n\x1a\n" "IHDR fixture F, the same bytes arriving twice"
#define PNG_G   "\x89PNG\r\n\x1a\n" "IHDR fixture G, handed to a create that is refused"
#define PNG_H   "\x89PNG\r\n\x1a\n" "IHDR fixture H, an asset that gets renamed"
#define PNG_I   "\x89PNG\r\n\x1a\n" "IHDR fixture I, the image of the replica case"
#define PNG_J   "\x89PNG\r\n\x1a\n" "IHDR fixture J, handed to a replica"
#define PNG_K   "\x89PNG\r\n\x1a\n" "IHDR fixture K, renamed by an autolink that fails"
#define PNG_L   "\x89PNG\r\n\x1a\n" "IHDR fixture L, its row came before its bytes"
#define PNG_M   "\x89PNG\r\n\x1a\n" "IHDR fixture M, of a treedb that is closed"
#define PNG_N   "\x89PNG\r\n\x1a\n" "IHDR fixture N, of a manifest or a node that is refused"
#define SVG_A   "<svg xmlns='http://www.w3.org/2000/svg'><script>alert(1)</script></svg>"
#define GZ_A    "\x1f\x8b\x08\x00" "fixture, a tarball of the files of a program"
#define XZ_A    "\xfd" "7zXZ\x00" "fixture, the tarball of a runtime"

/*  One CONTAINER, two legal names for it: isobmff is 'video/mp4' by its
 *  bytes and 'audio/mp4' just as compatibly.  */
#define MP4_A   "\x00\x00\x00\x18" "ftypisom" "fixture, one container two names"
#define MP4_B   "\x00\x00\x00\x18" "ftypisom" "fixture, its row came before its bytes"

/***************************************************************
 *              Prototypes
 ***************************************************************/
PRIVATE void yuno_catch_signals(void);

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE yev_loop_h yev_loop;
PRIVATE char path_database[PATH_MAX];

/***************************************************************************
 *  base64 of a fixture, as a new json string
 ***************************************************************************/
PRIVATE json_t *b64(const char *data, size_t len)
{
    gbuffer_t *gbuf = gbuffer_binary_to_base64(data, len);
    json_t *jn = json_string(gbuffer_cur_rd_pointer(gbuf));
    GBUFFER_DECREF(gbuf)
    return jn;
}

/***************************************************************************
 *  sha256 of a fixture, static buffer
 ***************************************************************************/
PRIVATE const char *sha(const char *data, size_t len)
{
    static char bf[SHA256_HEX_LEN + 1];
    sha256_hex(data, len, bf, sizeof(bf));
    return bf;
}

/***************************************************************************
 *  The id part of a 'file' column value (full fkey reference)
 ***************************************************************************/
PRIVATE const char *fkey_id(json_t *node, const char *col)
{
    static char id[NAME_MAX];
    char topic[NAME_MAX];
    char hook[NAME_MAX];
    id[0] = 0;
    const char *ref = kw_get_str(0, node, col, "", 0);
    decode_parent_ref(ref, topic, sizeof(topic), id, sizeof(id), hook, sizeof(hook));
    return id;
}

/***************************************************************************
 *  Is the blob of an asset on disk?
 ***************************************************************************/
PRIVATE BOOL blob_exists(json_t *tranger, const char *id, const char *content_type)
{
    char path[PATH_MAX];
    if(treedb_blob_path(tranger, id, content_type, path, sizeof(path))<0) {
        return FALSE;
    }
    return is_regular_file(path);
}

/***************************************************************************
 *  Create an item whose 'image' arrives as content64, and link it.
 *  This is the json door: the browser's shape.
 ***************************************************************************/
PRIVATE json_t *create_item_with_image(
    json_t *tranger,
    const char *id,
    const char *data,
    size_t len,
    const char *content_type,
    const char *claimed_id
)
{
    json_t *kw = json_pack("{s:s, s:s, s:s, s:s, s:{s:{s:o, s:s, s:s}}}",
        "id", id,
        "name", id,
        "image", claimed_id? claimed_id: "",
        "label_code", "",
        "__files__",
            "image",
                "content64", b64(data, len),
                "original_name", "image.png",
                "content_type", content_type
    );
    /*  No autolink: the write path links a `file` column ITSELF  */
    return treedb_create_node(tranger, TREEDB_NAME, "items", kw);
}

/***************************************************************************
 *  1. The bytes are not in the record
 ***************************************************************************/
PRIVATE int test_bytes_not_in_record(json_t *tranger)
{
    int result = 0;
    const char *test = "1. the bytes are not in the record";
    set_expected_results(test, NULL, NULL, NULL, 1);

    json_t *node = create_item_with_image(tranger, "item-1", PNG_A, sizeof(PNG_A)-1, "image/png", 0);
    if(!node) {
        printf("%s  FAIL: create with a file refused%s\n", On_Red BWhite, Color_Off);
        return -1;
    }
    const char *id = sha(PNG_A, sizeof(PNG_A)-1);

    if(json_object_get(node, "__files__") || json_object_get(node, "content64")) {
        printf("%s  FAIL: the record carries the transport keys%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    if(strcmp(fkey_id(node, "image"), id)!=0) {
        printf("%s  FAIL: image is not an fkey to the asset: %s%s\n",
            On_Red BWhite, kw_get_str(0, node, "image", "", 0), Color_Off);
        result += -1;
    }
    json_t *asset = treedb_get_node(tranger, TREEDB_NAME, TREEDB_ASSETS_TOPIC, id);
    if(!asset) {
        printf("%s  FAIL: no index node in __assets__%s\n", On_Red BWhite, Color_Off);
        result += -1;
    } else {
        if(kw_get_int(0, asset, "size", 0, 0) != (json_int_t)(sizeof(PNG_A)-1)) {
            printf("%s  FAIL: asset size wrong%s\n", On_Red BWhite, Color_Off);
            result += -1;
        }
        if(strcmp(kw_get_str(0, asset, "content_type", "", 0), "image/png")!=0) {
            printf("%s  FAIL: asset content_type wrong%s\n", On_Red BWhite, Color_Off);
            result += -1;
        }
        json_t *hook = json_object_get(asset, "as_items_image");
        if(!json_is_object(hook) || !json_object_get(hook, "item-1")) {
            printf("%s  FAIL: the derived hook does not hold the item%s\n", On_Red BWhite, Color_Off);
            result += -1;
        }
    }
    if(!blob_exists(tranger, id, "image/png")) {
        printf("%s  FAIL: the blob is not on disk%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }

    /*
     *  A bare id and no bytes links an asset that exists
     */
    json_t *kw = json_pack("{s:s, s:s, s:s}", "id", "item-1b", "image", id, "label_code", "");
    json_t *node2 = treedb_create_node(tranger, TREEDB_NAME, "items", kw);
    if(!node2 || strcmp(fkey_id(node2, "image"), id)!=0) {
        printf("%s  FAIL: a bare id of an existing asset did not link%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }

    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  2. The id is the hash of the BYTES
 ***************************************************************************/
PRIVATE int test_id_is_the_hash(json_t *tranger)
{
    int result = 0;
    const char *test = "2. the id is the hash of the bytes";
    set_expected_results(
        test,
        json_pack("[{s:s},{s:s}]",
            "msg", "File REFUSED: the id does not match the bytes",
            "msg", "File REFUSED: asset not found and no bytes sent"
        ),
        NULL, NULL, 1
    );

    /*  good bytes, wrong id  */
    json_t *node = create_item_with_image(
        tranger, "item-liar", PNG_B, sizeof(PNG_B)-1, "image/png",
        sha(PNG_A, sizeof(PNG_A)-1)
    );
    if(node) {
        printf("%s  FAIL: a wrong id with good bytes was accepted%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    if(treedb_get_node(tranger, TREEDB_NAME, "items", "item-liar")) {
        printf("%s  FAIL: the lying record was created%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    if(blob_exists(tranger, sha(PNG_B, sizeof(PNG_B)-1), "image/png")) {
        printf("%s  FAIL: the refused bytes were written%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }

    /*  a bare id nobody stored, and no bytes  */
    json_t *kw = json_pack("{s:s, s:s}", "id", "item-ghost", "image", sha(PNG_B, sizeof(PNG_B)-1));
    node = treedb_create_node(tranger, TREEDB_NAME, "items", kw);
    if(node) {
        printf("%s  FAIL: a bare id of a missing asset was accepted%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }

    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  3. The ceiling is applied before decoding
 ***************************************************************************/
PRIVATE int test_ceiling_before_decode(json_t *tranger)
{
    int result = 0;
    const char *test = "3. the ceiling is applied before decoding";
    set_expected_results(
        test,
        json_pack("[{s:s},{s:s}]",
            "msg", "File REFUSED: over max_size",
            "msg", "File REFUSED: over max_size"
        ),
        NULL, NULL, 1
    );

    /*  the treedb ceiling  */
    treedb_set_files_limits(tranger, TREEDB_NAME, 40, NULL);
    json_t *node = create_item_with_image(tranger, "item-big", PNG_B, sizeof(PNG_B)-1, "image/png", 0);
    if(node) {
        printf("%s  FAIL: a file over the treedb ceiling was accepted%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    treedb_set_files_limits(tranger, TREEDB_NAME, 128*1024*1024, NULL);

    /*  the column's own limit (sites.map: 4096) under a generous ceiling  */
    char big_pdf[6000];
    memset(big_pdf, 'x', sizeof(big_pdf));
    memcpy(big_pdf, "%PDF-1.4\n", 9);
    json_t *kw = json_pack("{s:s, s:{s:{s:o, s:s}}}",
        "id", "site-big",
        "__files__", "map",
            "content64", b64(big_pdf, sizeof(big_pdf)),
            "original_name", "big.pdf"
    );
    node = treedb_create_node(tranger, TREEDB_NAME, "sites", kw);
    if(node) {
        printf("%s  FAIL: a file over the column limit was accepted%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }

    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  30. A manifest whose keys have another type. Up to 7.44.5 each one was an
 *  ERROR with a stack, and the answer said "no bytes sent"
 ***************************************************************************/
PRIVATE int test_manifest_of_wrong_types(json_t *tranger)
{
    int result = 0;
    const char *test = "30. a manifest whose keys have another type is refused";
    set_expected_results(
        test,
        json_pack("[{s:s, s:s, s:s},{s:s, s:s, s:s},{s:s, s:s, s:s}]",
            "msg", "File REFUSED: a key of its manifest has another type",
                "key", "content64", "__priority__", "WARNING",
            "msg", "File REFUSED: a key of its manifest has another type",
                "key", "original_name", "__priority__", "WARNING",
            "msg", "File REFUSED: a key of its manifest has another type",
                "key", "size", "__priority__", "WARNING"
        ),
        NULL, NULL, 1
    );

    json_t *manifests = json_pack("[{s:i}, {s:o, s:{}}, {s:o, s:[]}]",
        "content64", 5,
        "content64", b64(PNG_N, sizeof(PNG_N)-1), "original_name",
        "content64", b64(PNG_N, sizeof(PNG_N)-1), "size"
    );
    int idx; json_t *manifest;
    json_array_foreach(manifests, idx, manifest) {
        json_t *kw = json_pack("{s:s, s:{s:O}}", "id", "item-types", "__files__", "image", manifest);
        if(treedb_create_node(tranger, TREEDB_NAME, "items", kw)) {
            printf("%s  FAIL: the manifest %d was accepted%s\n", On_Red BWhite, idx, Color_Off);
            result += -1;
        }
        if(!strstr(gobj_log_last_message(), "has another type")) {
            printf("%s  FAIL: the manifest %d: last message '%s'%s\n",
                On_Red BWhite, idx, gobj_log_last_message(), Color_Off);
            result += -1;
        }
    }
    JSON_DECREF(manifests)
    if(blob_exists(tranger, sha(PNG_N, sizeof(PNG_N)-1), "image/png")) {
        printf("%s  FAIL: the refused bytes were written%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }

    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  31. An id too long to be the name of a directory: the node was refused by
 *  the append, once its file was stored and its row was in __assets__
 ***************************************************************************/
PRIVATE int test_id_too_long_stores_nothing(json_t *tranger)
{
    int result = 0;
    const char *test = "31. a create whose id is too long stores no file";
    set_expected_results(
        test,
        json_pack("[{s:s}]",
            "msg", "Invalid 'id': too long to be the name of a directory"
        ),
        NULL, NULL, 1
    );

    char id[NAME_MAX + 2];
    memset(id, 'i', sizeof(id) - 1);
    id[sizeof(id) - 1] = 0;
    if(create_item_with_image(tranger, id, PNG_N, sizeof(PNG_N)-1, "image/png", 0)) {
        printf("%s  FAIL: an id of 256 bytes was accepted%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    const char *id_n = sha(PNG_N, sizeof(PNG_N)-1);
    if(blob_exists(tranger, id_n, "image/png")) {
        printf("%s  FAIL: the file of the refused node was stored%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    if(treedb_get_node(tranger, TREEDB_NAME, TREEDB_ASSETS_TOPIC, id_n)) {
        printf("%s  FAIL: the file of the refused node has its row%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }

    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  4. The type is read from the bytes
 ***************************************************************************/
PRIVATE int test_type_from_bytes(json_t *tranger)
{
    int result = 0;
    const char *test = "4. the type is read from the bytes";
    set_expected_results(
        test,
        json_pack("[{s:s},{s:s},{s:s}]",
            "msg", "File REFUSED: content_type does not match the bytes",
            "msg", "File REFUSED: content_type does not match the bytes",
            "msg", "File REFUSED: content_type not allowed"
        ),
        NULL, NULL, 1
    );

    /*  a png called jpeg  */
    json_t *node = create_item_with_image(tranger, "item-lie-type", PNG_B, sizeof(PNG_B)-1, "image/jpeg", 0);
    if(node) {
        printf("%s  FAIL: a png called image/jpeg was accepted%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    /*  an svg called png: the case the allowlist exists for  */
    node = create_item_with_image(tranger, "item-svg", SVG_A, sizeof(SVG_A)-1, "image/png", 0);
    if(node) {
        printf("%s  FAIL: an svg called image/png was accepted%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    /*  a real png where the column takes only pdf  */
    json_t *kw = json_pack("{s:s, s:{s:{s:o, s:s}}}",
        "id", "site-png",
        "__files__", "map",
            "content64", b64(PNG_B, sizeof(PNG_B)-1),
            "original_name", "plan.png"
    );
    node = treedb_create_node(tranger, TREEDB_NAME, "sites", kw);
    if(node) {
        printf("%s  FAIL: a png was accepted by a pdf-only column%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    /*  and a real pdf, declared by nothing but its bytes, is taken  */
    kw = json_pack("{s:s, s:{s:{s:o}}}",
        "id", "site-1",
        "__files__", "map",
            "content64", b64(PDF_A, sizeof(PDF_A)-1)
    );
    node = treedb_create_node(tranger, TREEDB_NAME, "sites", kw);
    if(!node || strcmp(fkey_id(node, "map"), sha(PDF_A, sizeof(PDF_A)-1))!=0) {
        printf("%s  FAIL: a pdf typed by its bytes alone was refused%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    json_t *asset = treedb_get_node(tranger, TREEDB_NAME, TREEDB_ASSETS_TOPIC, sha(PDF_A, sizeof(PDF_A)-1));
    if(!asset || strcmp(kw_get_str(0, asset, "content_type", "", 0), "application/pdf")!=0) {
        printf("%s  FAIL: the sniffed type was not stored%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }

    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  The archives (gzip, xz) are known by their bytes, and taken only by a
 *  treedb that names them: the default list of types leaves them out.
 ***************************************************************************/
PRIVATE int test_archives_only_where_named(json_t *tranger)
{
    int result = 0;
    const char *test = "the archives are known, and taken only where named";
    set_expected_results(
        test,
        json_pack("[{s:s},{s:s}]",
            "msg", "File REFUSED: content_type not allowed",
            "msg", "File REFUSED: content_type not allowed"
        ),
        NULL, NULL, 1
    );

    /*  What the bytes and the names say  */
    if(strcmp(treedb_sniff_content_type(GZ_A, sizeof(GZ_A)-1), "application/gzip")!=0 ||
            strcmp(treedb_sniff_content_type(XZ_A, sizeof(XZ_A)-1), "application/x-xz")!=0) {
        printf("%s  FAIL: a gzip or an xz is not known by its bytes%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    if(strcmp(treedb_content_type_of_name("generator.tar.gz"), "application/gzip")!=0 ||
            strcmp(treedb_content_type_of_name("generator.tgz"), "application/gzip")!=0 ||
            strcmp(treedb_content_type_of_name("node-v24.12.0-linux-x64.tar.xz"), "application/x-xz")!=0) {
        printf("%s  FAIL: the name of an archive does not give its type%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    if(strcmp(treedb_file_ext("application/gzip"), "gz")!=0 ||
            strcmp(treedb_file_ext("application/x-gzip"), "gz")!=0 ||
            strcmp(treedb_file_ext("application/x-xz"), "xz")!=0) {
        printf("%s  FAIL: the extension of an archive is not gz or xz%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }

    /*  The default list of the treedb does not take them  */
    json_t *node = create_item_with_image(tranger, "item-gz", GZ_A, sizeof(GZ_A)-1, "application/gzip", 0);
    if(node) {
        printf("%s  FAIL: a gzip was taken by the default list of types%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    node = create_item_with_image(tranger, "item-xz", XZ_A, sizeof(XZ_A)-1, "application/x-xz", 0);
    if(node) {
        printf("%s  FAIL: an xz was taken by the default list of types%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }

    /*  A treedb that names them takes them, the gzip of a browser too  */
    treedb_set_files_limits(tranger, TREEDB_NAME, 0, json_pack("[s,s,s,s]",
        "image/png", "application/gzip", "application/x-gzip", "application/x-xz"
    ));
    node = create_item_with_image(tranger, "item-gz", GZ_A, sizeof(GZ_A)-1, "application/x-gzip", 0);
    json_t *asset = node?
        treedb_get_node(tranger, TREEDB_NAME, TREEDB_ASSETS_TOPIC, sha(GZ_A, sizeof(GZ_A)-1)) : NULL;
    if(!asset || strcmp(kw_get_str(0, asset, "content_type", "", 0), "application/x-gzip")!=0 ||
            !blob_exists(tranger, sha(GZ_A, sizeof(GZ_A)-1), "application/x-gzip")) {
        printf("%s  FAIL: a gzip called application/x-gzip was not stored%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    json_t *kw = json_pack("{s:s, s:s, s:s, s:{s:{s:o, s:s}}}",
        "id", "item-xz",
        "name", "item-xz",
        "label_code", "",
        "__files__", "image",
            "content64", b64(XZ_A, sizeof(XZ_A)-1),
            "original_name", "node-v24.12.0-linux-x64.tar.xz"
    );
    node = treedb_create_node(tranger, TREEDB_NAME, "items", kw);
    asset = node?
        treedb_get_node(tranger, TREEDB_NAME, TREEDB_ASSETS_TOPIC, sha(XZ_A, sizeof(XZ_A)-1)) : NULL;
    if(!asset || strcmp(kw_get_str(0, asset, "content_type", "", 0), "application/x-xz")!=0 ||
            !blob_exists(tranger, sha(XZ_A, sizeof(XZ_A)-1), "application/x-xz")) {
        printf("%s  FAIL: an xz typed by its name was not stored%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }

    /*  Back to the default list  */
    treedb_set_files_limits(tranger, TREEDB_NAME, 0, json_pack(
        "[s,s,s,s,s, s,s,s,s,s, s,s,s,s,s,s]",
        "image/jpeg", "image/png", "image/webp", "image/gif", "application/pdf",
        "video/mp4", "video/webm", "video/quicktime", "video/ogg", "video/x-matroska",
        "audio/mpeg", "audio/mp4", "audio/ogg", "audio/wav", "audio/webm", "audio/flac"
    ));

    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  5. The derived hooks persist nothing
 ***************************************************************************/
PRIVATE int check_derived_hooks(json_t *tranger, const char *when)
{
    int result = 0;
    static const char *hooks[] = {"as_items_image", "as_items_label_code", "as_sites_map", 0};

    json_t *cols = tranger2_dict_topic_desc_cols(tranger, TREEDB_ASSETS_TOPIC);
    for(int i = 0; hooks[i]; i++) {
        json_t *col = json_object_get(cols, hooks[i]);
        if(!col || !kw_has_word(0, json_object_get(col, "flag"), "hook", 0)) {
            printf("%s  FAIL: %s: derived hook %s missing in memory%s\n",
                On_Red BWhite, when, hooks[i], Color_Off);
            result += -1;
        }
    }
    JSON_DECREF(cols)

    char path[PATH_MAX];
    build_path(path, sizeof(path), path_database, TREEDB_ASSETS_TOPIC, "topic_cols.json", NULL);
    json_t *stored = load_json_from_file(0, path, "", 0);
    if(!stored) {
        printf("%s  FAIL: %s: cannot read %s%s\n", On_Red BWhite, when, path, Color_Off);
        result += -1;
    } else {
        for(int i = 0; hooks[i]; i++) {
            if(json_object_get(stored, hooks[i])) {
                printf("%s  FAIL: %s: derived hook %s was PERSISTED%s\n",
                    On_Red BWhite, when, hooks[i], Color_Off);
                result += -1;
            }
        }
        JSON_DECREF(stored)
    }
    return result;
}

PRIVATE int test_derived_hooks_persist_nothing(json_t *tranger)
{
    int result = 0;
    const char *test = "5. the derived hooks persist nothing";
    set_expected_results(test, NULL, NULL, NULL, 1);

    result += check_derived_hooks(tranger, "before reopen");

    treedb_close_db(tranger, TREEDB_NAME);
    helper_quote2doublequote(schema_sample);
    json_t *jn_schema = legalstring2json(schema_sample, TRUE);
    if(!treedb_open_db(tranger, TREEDB_NAME, jn_schema, 0)) {
        printf("%s  FAIL: cannot reopen%s\n", On_Red BWhite, Color_Off);
        return -1;
    }
    result += check_derived_hooks(tranger, "after reopen");

    /*  and the links came back from the fkeys  */
    json_t *dev = treedb_get_node(tranger, TREEDB_NAME, "items", "item-1");
    json_t *asset = treedb_get_node(tranger, TREEDB_NAME, TREEDB_ASSETS_TOPIC, sha(PNG_A, sizeof(PNG_A)-1));
    if(!dev || !asset) {
        printf("%s  FAIL: nodes lost on reopen%s\n", On_Red BWhite, Color_Off);
        result += -1;
    } else {
        json_t *hook = json_object_get(asset, "as_items_image");
        if(!json_is_object(hook) || !json_object_get(hook, "item-1")) {
            printf("%s  FAIL: the link was not rebuilt on reopen%s\n", On_Red BWhite, Color_Off);
            result += -1;
        }
    }

    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  9b. A row of __assets__ that came without its bytes (import-db carries
 *  the rows and not the blobs; a create-node of the topic): the bytes that
 *  arrive are checked against the row, not the reverse. A content_type
 *  that is not theirs is corrected, with its size; one that is stays. Up
 *  to 7.44.5 the row's won with no check, and the blob was written with
 *  its extension.
 ***************************************************************************/
PRIVATE int test_row_without_its_bytes(json_t *tranger)
{
    int result = 0;
    const char *test = "9b. a row of an asset without its bytes";
    set_expected_results(
        test,
        json_pack("[{s:s},{s:s}]",
            "msg", "asset row without its bytes says a content_type that is not theirs, corrected",
            "msg", "asset already stored under another content_type, keeping the stored one"
        ),
        NULL, NULL, 1
    );

    /*  a png whose row says it is a page  */
    size_t len = sizeof(PNG_L)-1;
    char id[SHA256_HEX_LEN + 1];
    snprintf(id, sizeof(id), "%s", sha(PNG_L, len));
    json_t *row = treedb_create_node(tranger, TREEDB_NAME, TREEDB_ASSETS_TOPIC,
        json_pack("{s:s, s:s, s:i, s:s}",
            "id", id, "content_type", "text/html", "size", 1, "original_name", "page.html"));
    if(!row) {
        printf("%s  FAIL: the row was not made%s\n", On_Red BWhite, Color_Off);
        return -1;
    }
    if(!create_item_with_image(tranger, "item-row1", PNG_L, len, "image/png", 0)) {
        printf("%s  FAIL: the png was refused%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    if(!blob_exists(tranger, id, "image/png") || blob_exists(tranger, id, "text/html")) {
        printf("%s  FAIL: the bytes took the type of the row%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    json_t *asset = treedb_get_node(tranger, TREEDB_NAME, TREEDB_ASSETS_TOPIC, id);
    if(strcmp(kw_get_str(0, asset, "content_type", "", 0), "image/png")!=0 ||
            kw_get_int(0, asset, "size", 0, 0) != (json_int_t)len) {
        printf("%s  FAIL: the row does not say what the bytes are%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }

    /*  an mp4 whose row says another name of the same container: it stays  */
    len = sizeof(MP4_B)-1;
    char id2[SHA256_HEX_LEN + 1];
    snprintf(id2, sizeof(id2), "%s", sha(MP4_B, len));
    treedb_create_node(tranger, TREEDB_NAME, TREEDB_ASSETS_TOPIC,
        json_pack("{s:s, s:s, s:i, s:s}",
            "id", id2, "content_type", "audio/mp4", "size", (int)len, "original_name", "a.m4a"));
    if(!create_item_with_image(tranger, "item-row2", MP4_B, len, "video/mp4", 0)) {
        printf("%s  FAIL: the mp4 was refused%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    if(!blob_exists(tranger, id2, "audio/mp4") || blob_exists(tranger, id2, "video/mp4")) {
        printf("%s  FAIL: the bytes did not take the good type of the row%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }

    /*  They go, and their items: the cases of the gc count  */
    result += treedb_delete_node(tranger,
        treedb_get_node(tranger, TREEDB_NAME, "items", "item-row1"), json_pack("{s:b}", "force", 1));
    result += treedb_delete_node(tranger,
        treedb_get_node(tranger, TREEDB_NAME, "items", "item-row2"), json_pack("{s:b}", "force", 1));
    result += treedb_delete_node(tranger,
        treedb_get_node(tranger, TREEDB_NAME, TREEDB_ASSETS_TOPIC, id), json_object());
    result += treedb_delete_node(tranger,
        treedb_get_node(tranger, TREEDB_NAME, TREEDB_ASSETS_TOPIC, id2), json_object());

    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  9. One asset, ONE blob: the first arrival names the file
 *
 *  A container that more than one mime type can claim used to be written
 *  twice, once per extension, and the row named only one of them: the
 *  other could never be served, never be seen by the gc and never be
 *  removed by the delete.
 ***************************************************************************/
PRIVATE int test_one_asset_one_blob(json_t *tranger)
{
    int result = 0;
    const char *test = "9. one asset, one blob";
    set_expected_results(
        test,
        json_pack("[{s:s}]",
            "msg", "asset already stored under another content_type, keeping the stored one"
        ),
        NULL, NULL, 1
    );

    size_t len = sizeof(MP4_A)-1;
    const char *id = sha(MP4_A, len);

    json_t *first = create_item_with_image(tranger, "item-mp4a", MP4_A, len, "video/mp4", 0);
    if(!first) {
        printf("%s  FAIL: the mp4 was refused%s\n", On_Red BWhite, Color_Off);
        return -1;
    }
    /*  the same bytes, the other name of the same container  */
    json_t *second = create_item_with_image(tranger, "item-mp4b", MP4_A, len, "audio/mp4", 0);
    if(!second) {
        printf("%s  FAIL: the second arrival was refused%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }

    if(!blob_exists(tranger, id, "video/mp4")) {
        printf("%s  FAIL: the blob of the first arrival is gone%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    if(blob_exists(tranger, id, "audio/mp4")) {
        printf("%s  FAIL: the second arrival wrote a SECOND blob for one asset%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    json_t *asset = treedb_get_node(tranger, TREEDB_NAME, TREEDB_ASSETS_TOPIC, id);
    if(!asset || strcmp(kw_get_str(0, asset, "content_type", "", 0), "video/mp4")!=0) {
        printf("%s  FAIL: the stored content_type changed under the served url%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    /*  and both items name the one asset  */
    if(strcmp(fkey_id(first, "image"), id)!=0 ||
            (second && strcmp(fkey_id(second, "image"), id)!=0)) {
        printf("%s  FAIL: the two items do not share the asset%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }

    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  10. The hooks follow the schema at RUN TIME
 *
 *  `create-topic` and `delete-topic` are live commands. Derived only at
 *  open, a topic added while the yuno runs had a `file` column whose hook
 *  did not exist, and a topic deleted at runtime left its hook behind
 *  holding children that are gone -- which the gc reads as "linked". A
 *  `file` column that is not `fkey`, or whose id holds a '^' (it is in the
 *  hook it derives), is refused before the topic exists.
 ***************************************************************************/
PRIVATE int test_hooks_follow_the_schema(json_t *tranger)
{
    int result = 0;
    const char *test = "10. the hooks follow the schema at run time";
    set_expected_results(
        test,
        json_pack("[{s:s},{s:s},{s:s},{s:s},{s:s},{s:s}]",
            "msg", "Creating topic",
            /*  `works.drawing` has no `writable` either: the warning fires
             *  when the hook is CREATED, once per topic and not per pass.  */
            "msg", "a 'file' column without 'writable' cannot be filled by a person",
            "msg", "a 'file' column must be flagged 'fkey' too",
            "msg", "Topic refused: bad 'file' column",
            "msg", "Topic refused: a name of its references or of its keys",
            "msg", "Deleting topic"
        ),
        NULL, NULL, 1
    );

    /*  A topic with a 'file' column, created with the yuno running  */
    json_t *cols = json_pack("{s:{s:s, s:s, s:i, s:s, s:[s,s]}, s:{s:s, s:s, s:i, s:s, s:[s,s]}}",
        "id",
            "id", "id", "header", "Id", "fillspace", 20, "type", "string",
            "flag", "persistent", "required",
        "drawing",
            "id", "drawing", "header", "Drawing", "fillspace", 20, "type", "string",
            "flag", "fkey", "file"
    );
    if(!treedb_create_topic(
        tranger, TREEDB_NAME, "works", 1, "", 0, cols, 0, FALSE, FALSE
    )) {
        printf("%s  FAIL: cannot create the topic at run time%s\n", On_Red BWhite, Color_Off);
        return -1;
    }

    json_t *assets_cols = tranger2_dict_topic_desc_cols(tranger, TREEDB_ASSETS_TOPIC);
    BOOL derived = json_object_get(assets_cols, "as_works_drawing")? TRUE: FALSE;
    JSON_DECREF(assets_cols)
    if(!derived) {
        printf("%s  FAIL: the hook of a topic created at run time was not derived%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }

    /*  and it LINKS: the whole point of the hook existing  */
    json_t *kw = json_pack("{s:s, s:{s:{s:o, s:s}}}",
        "id", "work-1",
        "__files__", "drawing",
            "content64", b64(PDF_B, sizeof(PDF_B)-1),
            "original_name", "work-1.pdf"
    );
    json_t *node = treedb_create_node(tranger, TREEDB_NAME, "works", kw);
    const char *pdf_id = sha(PDF_B, sizeof(PDF_B)-1);
    json_t *asset = treedb_get_node(tranger, TREEDB_NAME, TREEDB_ASSETS_TOPIC, pdf_id);
    json_t *hook = asset? json_object_get(asset, "as_works_drawing"): 0;
    if(!node || !json_is_object(hook) || !json_object_get(hook, "work-1")) {
        printf("%s  FAIL: a file column of a run-time topic did not link%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }

    /*  A topic whose `file` column is not `fkey`: refused BEFORE it exists.
     *  At open that is fatal; with the yuno running it used to be a log
     *  line and a topic that stored bytes into a column nothing links.  */
    json_t *bad_cols = json_pack("{s:{s:s, s:s, s:i, s:s, s:[s,s]}, s:{s:s, s:s, s:i, s:s, s:[s]}}",
        "id",
            "id", "id", "header", "Id", "fillspace", 20, "type", "string",
            "flag", "persistent", "required",
        "scan",
            "id", "scan", "header", "Scan", "fillspace", 20, "type", "string",
            "flag", "file"
    );
    if(treedb_create_topic(
        tranger, TREEDB_NAME, "badworks", 1, "", 0, bad_cols, 0, FALSE, FALSE
    )) {
        printf("%s  FAIL: a topic with a 'file' column that is not 'fkey' was created at run time%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    json_t *topics = treedb_topics(tranger, TREEDB_NAME, 0);
    if(json_str_in_list(0, topics, "badworks", 0)) {
        printf("%s  FAIL: the refused topic is in the treedb%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    JSON_DECREF(topics)

    /*  A '^' in the id of a `file` column: it is in the hook the column
     *  derives, as_<topic>_<col>, and every link of a file failed with
     *  "Cannot build the reference of a node"  */
    json_t *caret_cols = json_pack("{s:{s:s, s:s, s:i, s:s, s:[s,s]}, s:{s:s, s:s, s:i, s:s, s:[s,s,s]}}",
        "id",
            "id", "id", "header", "Id", "fillspace", 20, "type", "string",
            "flag", "persistent", "required",
        "scan^x",
            "id", "scan^x", "header", "Scan", "fillspace", 20, "type", "string",
            "flag", "fkey", "file", "writable"
    );
    if(treedb_create_topic(
        tranger, TREEDB_NAME, "caretworks", 1, "", 0, caret_cols, 0, FALSE, FALSE
    )) {
        printf("%s  FAIL: a topic with a '^' in the id of a 'file' column was created%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }

    /*  Delete the topic: the hook goes, and with it the children it held  */
    if(treedb_delete_topic(tranger, TREEDB_NAME, "works")<0) {
        printf("%s  FAIL: cannot delete the topic%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    assets_cols = tranger2_dict_topic_desc_cols(tranger, TREEDB_ASSETS_TOPIC);
    BOOL left_behind = json_object_get(assets_cols, "as_works_drawing")? TRUE: FALSE;
    JSON_DECREF(assets_cols)
    if(left_behind) {
        printf("%s  FAIL: the hook of a deleted topic was left behind%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    asset = treedb_get_node(tranger, TREEDB_NAME, TREEDB_ASSETS_TOPIC, pdf_id);
    if(asset && json_object_get(asset, "as_works_drawing")) {
        printf("%s  FAIL: the asset still answers a hook nothing declares%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    /*  and now the gc can see it: nothing links it any more  */
    json_t *would = treedb_gc_files(tranger, TREEDB_NAME, TRUE);
    if(!json_str_in_list(0, would, pdf_id, 0)) {
        printf("%s  FAIL: the gc cannot see the asset of the deleted topic%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    JSON_DECREF(would)

    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  11. The write path links a `file` column ITSELF, autolink or not
 *
 *  treedb_update_node() skips every fkey in its field loop, which is right
 *  for a link a person edits by linking. Left there, an update WITHOUT
 *  autolink stored the bytes and the index node, answered success, and
 *  left the column as it was: an orphan asset and an item with no image.
 *  And treedb_create_node() linked nothing at all, so a plain create-node
 *  did the same. Both link now; "" unlinks; a column the kw does not carry
 *  is left alone.
 ***************************************************************************/
PRIVATE int test_write_path_links(json_t *tranger)
{
    int result = 0;
    const char *test = "11. the write path links a file column itself";
    set_expected_results(test, NULL, NULL, NULL, 1);

    /*  sha() answers in ONE static buffer: copy what is kept  */
    char id_a[SHA256_HEX_LEN + 1];
    char id_b[SHA256_HEX_LEN + 1];
    char id_label[SHA256_HEX_LEN + 1];
    snprintf(id_a, sizeof(id_a), "%s", sha(PNG_A, sizeof(PNG_A)-1));
    snprintf(id_b, sizeof(id_b), "%s", sha(PNG_B, sizeof(PNG_B)-1));
    snprintf(id_label, sizeof(id_label), "%s", sha(JPG_A, sizeof(JPG_A)-1));

    /*  a plain create, image AND label_code, no autolink anywhere  */
    json_t *kw = json_pack("{s:s, s:s, s:s, s:{s:{s:o, s:s}}}",
        "id", "item-11",
        "image", id_a,
        "label_code", "",
        "__files__", "label_code",
            "content64", b64(JPG_A, sizeof(JPG_A)-1),
            "original_name", "item-11.jpg"
    );
    json_t *node = treedb_create_node(tranger, TREEDB_NAME, "items", kw);
    if(!node) {
        printf("%s  FAIL: plain create refused%s\n", On_Red BWhite, Color_Off);
        return -1;
    }
    json_t *asset_a = treedb_get_node(tranger, TREEDB_NAME, TREEDB_ASSETS_TOPIC, id_a);
    json_t *hook = asset_a? json_object_get(asset_a, "as_items_image"): 0;
    if(!json_is_object(hook) || !json_object_get(hook, "item-11")) {
        printf("%s  FAIL: create did not link image (the asset's hook does not hold item-11)%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    json_t *asset_label = treedb_get_node(tranger, TREEDB_NAME, TREEDB_ASSETS_TOPIC, id_label);
    hook = asset_label? json_object_get(asset_label, "as_items_label_code"): 0;
    if(!json_is_object(hook) || !json_object_get(hook, "item-11")) {
        printf("%s  FAIL: create did not link label_code%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }

    /*  a plain update moves image to B: A lets go, B takes it, label_code untouched  */
    kw = json_pack("{s:s, s:s, s:{s:{s:o, s:s, s:s}}}",
        "id", "item-11",
        "image", "",
        "__files__", "image",
            "content64", b64(PNG_B, sizeof(PNG_B)-1),
            "original_name", "item-11.png",
            "content_type", "image/png"
    );
    if(!treedb_update_node(tranger, node, kw, TRUE)) {
        printf("%s  FAIL: plain update with a file refused%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    if(strcmp(fkey_id(node, "image"), id_b)!=0) {
        printf("%s  FAIL: update did not move image to B: %s%s\n",
            On_Red BWhite, kw_get_str(0, node, "image", "", 0), Color_Off);
        result += -1;
    }
    hook = json_object_get(asset_a, "as_items_image");
    if(json_is_object(hook) && json_object_get(hook, "item-11")) {
        printf("%s  FAIL: A still holds item-11 after the move%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    json_t *asset_b = treedb_get_node(tranger, TREEDB_NAME, TREEDB_ASSETS_TOPIC, id_b);
    hook = asset_b? json_object_get(asset_b, "as_items_image"): 0;
    if(!json_is_object(hook) || !json_object_get(hook, "item-11")) {
        printf("%s  FAIL: B does not hold item-11 after the move%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    hook = json_object_get(asset_label, "as_items_label_code");
    if(!json_is_object(hook) || !json_object_get(hook, "item-11")) {
        printf("%s  FAIL: a column the kw did not carry was touched (label_code unlinked)%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }

    /*  "" unlinks, and the record says so  */
    kw = json_pack("{s:s, s:s}", "id", "item-11", "image", "");
    if(!treedb_update_node(tranger, node, kw, TRUE)) {
        printf("%s  FAIL: clearing update refused%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    if(!empty_string(kw_get_str(0, node, "image", "", 0))) {
        printf("%s  FAIL: image not cleared: %s%s\n",
            On_Red BWhite, kw_get_str(0, node, "image", "", 0), Color_Off);
        result += -1;
    }
    hook = json_object_get(asset_b, "as_items_image");
    if(json_is_object(hook) && json_object_get(hook, "item-11")) {
        printf("%s  FAIL: B still holds item-11 after the clear%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }

    /*  and it is on DISK, not only in memory: reopen and ask again  */
    treedb_close_db(tranger, TREEDB_NAME);
    helper_quote2doublequote(schema_sample);
    json_t *jn_schema = legalstring2json(schema_sample, TRUE);
    if(!treedb_open_db(tranger, TREEDB_NAME, jn_schema, 0)) {
        printf("%s  FAIL: cannot reopen%s\n", On_Red BWhite, Color_Off);
        return -1;
    }
    node = treedb_get_node(tranger, TREEDB_NAME, "items", "item-11");
    asset_label = treedb_get_node(tranger, TREEDB_NAME, TREEDB_ASSETS_TOPIC, id_label);
    hook = asset_label? json_object_get(asset_label, "as_items_label_code"): 0;
    if(!node || !empty_string(kw_get_str(0, node, "image", "", 0)) ||
            !json_is_object(hook) || !json_object_get(hook, "item-11")) {
        printf("%s  FAIL: the links of the plain writes did not survive a reopen%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }

    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  7. One kw, two files: a gbuffer and a manifest of two slices
 ***************************************************************************/
PRIVATE int test_one_kw_two_files(json_t *tranger)
{
    int result = 0;
    const char *test = "7. one kw, two files";
    set_expected_results(test, NULL, NULL, NULL, 1);

    size_t len_png = sizeof(PNG_B)-1;
    size_t len_jpg = sizeof(JPG_A)-1;
    gbuffer_t *gbuf = gbuffer_create(len_png + len_jpg, len_png + len_jpg);
    gbuffer_append(gbuf, PNG_B, len_png);
    gbuffer_append(gbuf, JPG_A, len_jpg);

    json_t *kw = json_pack("{s:s, s:I, s:{s:{s:I, s:I, s:s}, s:{s:I, s:I, s:s}}}",
        "id", "item-2",
        "gbuffer", (json_int_t)(uintptr_t)gbuf,
        "__files__",
            "image",
                "offset", (json_int_t)0,
                "size", (json_int_t)len_png,
                "original_name", "item-2.png",
            "label_code",
                "offset", (json_int_t)len_png,
                "size", (json_int_t)len_jpg,
                "original_name", "item-2.jpg"
    );
    json_t *node = treedb_create_node(tranger, TREEDB_NAME, "items", kw);
    if(!node) {
        printf("%s  FAIL: create with two slices refused%s\n", On_Red BWhite, Color_Off);
        return -1;
    }
    if(strcmp(fkey_id(node, "image"), sha(PNG_B, len_png))!=0) {
        printf("%s  FAIL: image slice not stored%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    if(strcmp(fkey_id(node, "label_code"), sha(JPG_A, len_jpg))!=0) {
        printf("%s  FAIL: label_code slice not stored%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    if(!blob_exists(tranger, sha(PNG_B, len_png), "image/png") ||
            !blob_exists(tranger, sha(JPG_A, len_jpg), "image/jpeg")) {
        printf("%s  FAIL: a slice is not on disk%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    json_t *label_code = treedb_get_node(tranger, TREEDB_NAME, TREEDB_ASSETS_TOPIC, sha(JPG_A, len_jpg));
    if(!label_code || strcmp(kw_get_str(0, label_code, "content_type", "", 0), "image/jpeg")!=0) {
        printf("%s  FAIL: the jpeg slice was not typed from its bytes%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }

    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  6. The gc, three ways
 ***************************************************************************/
PRIVATE int test_gc_three_ways(json_t *tranger)
{
    int result = 0;
    const char *test = "6. the gc, three ways";
    set_expected_results(
        test,
        json_pack("[{s:s},{s:s},{s:s}]",
            "msg", "cannot delete asset, a snapshot still links it",
            "msg", "cannot delete asset, a snapshot still links it",
            "msg", "cannot delete asset, a snapshot still links it"
        ),
        NULL, NULL, 1
    );

    /*
     *  C: linked by item-3, then TWO snapshots, then item-3 moves to A.
     *  The second snap clones item-3 under its own tag (the first tag
     *  stays on the original), and the move appends an instance under no
     *  tag. So what an activation of either snap would load still names
     *  C, while nothing LIVE does: only the snapshots remember it.
     */
    json_t *node = create_item_with_image(tranger, "item-3", PNG_C, sizeof(PNG_C)-1, "image/png", 0);
    if(!node) {
        printf("%s  FAIL: cannot create item-3%s\n", On_Red BWhite, Color_Off);
        return -1;
    }
    if(treedb_shoot_snap(tranger, TREEDB_NAME, "snap_c", "item-3 holds C")<0 ||
            treedb_shoot_snap(tranger, TREEDB_NAME, "snap_c2", "item-3 still holds C")<0) {
        printf("%s  FAIL: cannot shoot the snaps%s\n", On_Red BWhite, Color_Off);
        return -1;
    }
    json_t *kw = json_pack("{s:s, s:s}", "id", "item-3", "image", sha(PNG_A, sizeof(PNG_A)-1));
    if(!treedb_update_node(tranger, node, kw, TRUE)) {
        printf("%s  FAIL: plain update of item-3 refused%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    if(strcmp(fkey_id(node, "image"), sha(PNG_A, sizeof(PNG_A)-1))!=0) {
        printf("%s  FAIL: item-3 did not move to A%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }

    /*
     *  An orphan nothing ever linked: imported bytes
     */
    char dir[PATH_MAX];
    build_path(dir, sizeof(dir), path_database, "incoming", "site", NULL);
    mkrdir(dir, 02770);
    char path[PATH_MAX];
    build_path(path, sizeof(path), dir, "orphan.pdf", NULL);
    const char *orphan = "%PDF-1.4\n%an orphan\n";
    FILE *f = fopen(path, "w");
    fwrite(orphan, 1, strlen(orphan), f);
    fclose(f);
    char import_root[PATH_MAX];
    build_path(import_root, sizeof(import_root), path_database, "incoming", NULL);
    json_t *imported = treedb_import_files(tranger, TREEDB_NAME, import_root, "site", FALSE, "tester");
    if(!imported || kw_get_int(0, imported, "imported", 0, 0) != 1) {
        printf("%s  FAIL: import did not bring the orphan%s\n", On_Red BWhite, Color_Off);
        result += -1;
    } else {
        const char *mapped = kw_get_str(0, imported, "files`site/orphan.pdf", "", 0);
        if(strcmp(mapped, sha(orphan, strlen(orphan)))!=0) {
            printf("%s  FAIL: import did not answer path -> id: '%s'%s\n", On_Red BWhite, mapped, Color_Off);
            result += -1;
        }
    }
    JSON_DECREF(imported)

    /*
     *  Dry run: the orphan yes, A (live) no, C (snapshot) no
     */
    json_t *would = treedb_gc_files(tranger, TREEDB_NAME, TRUE);
    if(!json_str_in_list(0, would, sha(orphan, strlen(orphan)), 0)) {
        printf("%s  FAIL: gc does not see the orphan%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    if(json_str_in_list(0, would, sha(PNG_A, sizeof(PNG_A)-1), 0)) {
        printf("%s  FAIL: gc would take an asset a live node links%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    if(json_str_in_list(0, would, sha(PNG_C, sizeof(PNG_C)-1), 0)) {
        printf("%s  FAIL: gc would take an asset only a SNAPSHOT links%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    if(json_array_size(would) != 1) {
        printf("%s  FAIL: gc dry run: expected 1 orphan, got %d%s\n",
            On_Red BWhite, (int)json_array_size(would), Color_Off);
        result += -1;
    }
    JSON_DECREF(would)
    if(!treedb_get_node(tranger, TREEDB_NAME, TREEDB_ASSETS_TOPIC, sha(orphan, strlen(orphan)))) {
        printf("%s  FAIL: the dry run deleted%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }

    /*
     *  For real: row and bytes of the orphan gone, the others intact
     */
    json_t *taken = treedb_gc_files(tranger, TREEDB_NAME, FALSE);
    if(json_array_size(taken) != 1) {
        printf("%s  FAIL: gc took %d%s\n", On_Red BWhite, (int)json_array_size(taken), Color_Off);
        result += -1;
    }
    JSON_DECREF(taken)
    if(treedb_get_node(tranger, TREEDB_NAME, TREEDB_ASSETS_TOPIC, sha(orphan, strlen(orphan)))) {
        printf("%s  FAIL: the orphan row survived the gc%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    if(blob_exists(tranger, sha(orphan, strlen(orphan)), "application/pdf")) {
        printf("%s  FAIL: the orphan blob survived the gc%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    if(!blob_exists(tranger, sha(PNG_C, sizeof(PNG_C)-1), "image/png") ||
            !treedb_get_node(tranger, TREEDB_NAME, TREEDB_ASSETS_TOPIC, sha(PNG_C, sizeof(PNG_C)-1))) {
        printf("%s  FAIL: the snapshot-held asset was taken%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }

    /*
     *  And a DELETE by hand is refused for the same reason the gc left it,
     *  with force too: the tag guard is inert for an asset (shoot_snap
     *  skips the __ topics), so the snapshot walk is the guard in its
     *  place, and force means "unlink the children", never "ignore what a
     *  snapshot needs".
     */
    json_t *held_asset = treedb_get_node(
        tranger, TREEDB_NAME, TREEDB_ASSETS_TOPIC, sha(PNG_C, sizeof(PNG_C)-1)
    );
    if(treedb_delete_node(tranger, held_asset, 0)==0) {
        printf("%s  FAIL: delete-node took an asset a SNAPSHOT still links%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    if(treedb_delete_node(tranger, held_asset, json_pack("{s:b}", "force", 1))==0) {
        printf("%s  FAIL: force took an asset a SNAPSHOT still links%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    if(!blob_exists(tranger, sha(PNG_C, sizeof(PNG_C)-1), "image/png")) {
        printf("%s  FAIL: the refused delete took the bytes anyway%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    /*
     *  And the gc's own "I walked the snapshots already" is not a word a
     *  caller can spell: it used to be a key of the options, which is what
     *  `delete-node` forwards from the wire as it is.
     */
    if(treedb_delete_node(tranger, held_asset, json_pack("{s:b}", "__snaps_walked__", 1))==0) {
        printf("%s  FAIL: an option of the kw bypassed the snapshot guard%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }

    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  12. Two treedbs on one tranger
 *
 *  __assets__ is the tranger's, so a second treedb shares the topic and the
 *  blobs -- but loads its own COPY of every node, and a link made from it
 *  lands in that copy. Read from one copy alone, "nothing links it" was
 *  true of one treedb and false of the other, and the row and the bytes
 *  are the tranger's: gc-assets from the first took what the second linked.
 ***************************************************************************/
PRIVATE int test_two_treedbs_one_tranger(json_t *tranger)
{
    int result = 0;
    const char *test = "12. two treedbs on one tranger";
    set_expected_results(
        test,
        json_pack("[{s:s},{s:s}]",
            "msg", "Creating topic",
            "msg", "cannot delete asset, another treedb of this tranger links it"
        ),
        NULL, NULL, 1
    );

    char id_d[SHA256_HEX_LEN + 1];
    snprintf(id_d, sizeof(id_d), "%s", sha(PNG_D, sizeof(PNG_D)-1));

    /*  D arrives through the FIRST treedb, linked by item-12  */
    json_t *dev = create_item_with_image(tranger, "item-12", PNG_D, sizeof(PNG_D)-1, "image/png", 0);
    if(!dev) {
        printf("%s  FAIL: cannot create item-12%s\n", On_Red BWhite, Color_Off);
        return -1;
    }

    /*  A second treedb opens on the same tranger  */
    helper_quote2doublequote(schema_sample2);
    json_t *jn_schema2 = legalstring2json(schema_sample2, TRUE);
    if(!treedb_open_db(tranger, "treedb_files2", jn_schema2, 0)) {
        printf("%s  FAIL: cannot open the second treedb%s\n", On_Red BWhite, Color_Off);
        return -1;
    }

    /*  and links the same bytes from a ticket: its own copy of D  */
    json_t *kw = json_pack("{s:s, s:s, s:{s:{s:o, s:s, s:s}}}",
        "id", "ticket-1",
        "scan", "",
        "__files__", "scan",
            "content64", b64(PNG_D, sizeof(PNG_D)-1),
            "original_name", "ticket-1.png",
            "content_type", "image/png"
    );
    json_t *ticket = treedb_create_node(tranger, "treedb_files2", "tickets", kw);
    if(!ticket || strcmp(fkey_id(ticket, "scan"), id_d)!=0) {
        printf("%s  FAIL: the second treedb could not link D%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }

    /*  item-12 lets go: in the FIRST treedb nothing links D any more  */
    kw = json_pack("{s:s, s:s}", "id", "item-12", "image", "");
    if(!treedb_update_node(tranger, dev, kw, TRUE)) {
        printf("%s  FAIL: cannot unlink item-12%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }

    /*  the gc of the first treedb must NOT take what the second links  */
    json_t *would = treedb_gc_files(tranger, TREEDB_NAME, TRUE);
    if(json_str_in_list(0, would, id_d, 0)) {
        printf("%s  FAIL: gc of treedb 1 would take an asset treedb 2 links%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    JSON_DECREF(would)

    /*  nor may a delete from the first, force or not  */
    json_t *copy1 = treedb_get_node(tranger, TREEDB_NAME, TREEDB_ASSETS_TOPIC, id_d);
    if(!copy1) {
        printf("%s  FAIL: treedb 1 lost its copy of D%s\n", On_Red BWhite, Color_Off);
        result += -1;
    } else if(treedb_delete_node(tranger, copy1, json_pack("{s:b}", "force", 1))==0) {
        printf("%s  FAIL: treedb 1 deleted an asset treedb 2 links%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    if(!blob_exists(tranger, id_d, "image/png")) {
        printf("%s  FAIL: the refused delete took the bytes%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }

    /*  the ticket lets go too: now the gc of the first takes it, and the
     *  second treedb's index no longer answers a row that is gone  */
    kw = json_pack("{s:s, s:s}", "id", "ticket-1", "scan", "");
    if(!treedb_update_node(tranger, ticket, kw, TRUE)) {
        printf("%s  FAIL: cannot unlink ticket-1%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    json_t *taken = treedb_gc_files(tranger, TREEDB_NAME, FALSE);
    if(!json_str_in_list(0, taken, id_d, 0)) {
        printf("%s  FAIL: gc did not take D once nobody linked it%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    JSON_DECREF(taken)
    if(treedb_get_node(tranger, "treedb_files2", TREEDB_ASSETS_TOPIC, id_d)) {
        printf("%s  FAIL: treedb 2 still answers the deleted asset%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    if(blob_exists(tranger, id_d, "image/png")) {
        printf("%s  FAIL: the blob of D survived the gc%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }

    treedb_close_db(tranger, "treedb_files2");

    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  12b. A treedb of the tranger that is closed
 *
 *  What its nodes link is not in memory. The gc of the other treedb read
 *  "nothing links it", and took the bytes: the closed one opened again with
 *  a link to nothing. Its topics are in the store, and their columns say
 *  that they have files. A treedb is gone when its topics are.
 ***************************************************************************/
#define NOT_OPEN "a topic of this store with files is not open, its links are unknown: " \
                 "open its treedb, or delete the topic if it is gone (see the log)"

PRIVATE int test_closed_treedb_of_the_tranger(json_t *tranger)
{
    int result = 0;
    const char *test = "12b. a treedb of the tranger is closed";
    set_expected_results(
        test,
        json_pack("[{s:s},{s:s},{s:s},{s:s},{s:s},{s:s},{s:s},{s:s},{s:s},{s:s}]",
            "msg", "a topic with files is open in no treedb: the assets that its records link are unknown",
            "msg", "gc refused: " NOT_OPEN,
            "msg", "a topic with files is open in no treedb: the assets that its records link are unknown",
            "msg", "gc refused: " NOT_OPEN,
            "msg", "a topic with files is open in no treedb: the assets that its records link are unknown",
            "msg", "cannot delete asset, " NOT_OPEN,
            "msg", "a topic with files is open in no treedb: the assets that its records link are unknown",
            "msg", "gc refused: " NOT_OPEN,
            "msg", "Cannot load json file, bad json",
            "msg", "gc refused: " NOT_OPEN
        ),
        NULL, NULL, 1
    );

    char id_m[SHA256_HEX_LEN + 1];
    snprintf(id_m, sizeof(id_m), "%s", sha(PNG_M, sizeof(PNG_M)-1));

    if(!treedb_open_db(tranger, "treedb_files3", legalstring2json(schema_sample2, TRUE), 0)) {
        printf("%s  FAIL: cannot open the treedb%s\n", On_Red BWhite, Color_Off);
        return -1;
    }
    json_t *kw = json_pack("{s:s, s:s, s:{s:{s:o, s:s, s:s}}}",
        "id", "ticket-12b",
        "scan", "",
        "__files__", "scan",
            "content64", b64(PNG_M, sizeof(PNG_M)-1),
            "original_name", "ticket-12b.png",
            "content_type", "image/png"
    );
    if(!treedb_create_node(tranger, "treedb_files3", "tickets", kw)) {
        printf("%s  FAIL: cannot create the ticket%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    treedb_close_db(tranger, "treedb_files3");

    /*  The first treedb was open before the row was written: it is not in
     *  its index. A refused gc sweeps the bytes no row names, and a row
     *  names these  */
    json_t *report = treedb_gc_files2(tranger, TREEDB_NAME, FALSE);
    if(!kw_get_str(0, report, "refused", 0, 0) ||
            json_array_size(json_object_get(report, "blobs")) != 0 ||
            !blob_exists(tranger, id_m, "image/png")) {
        printf("%s  FAIL: a refused gc took the bytes of the closed treedb%s\n", On_Red BWhite, Color_Off);
        print_json("report", report);
        result += -1;
    }
    JSON_DECREF(report)

    /*  The row is in the topic, and the first treedb reads it at its open  */
    treedb_close_db(tranger, TREEDB_NAME);
    if(!treedb_open_db(tranger, TREEDB_NAME, legalstring2json(schema_sample, TRUE), 0)) {
        printf("%s  FAIL: cannot open the first treedb again%s\n", On_Red BWhite, Color_Off);
        return -1;
    }

    json_t *taken = treedb_gc_files(tranger, TREEDB_NAME, FALSE);
    if(taken) {
        printf("%s  FAIL: the gc was not refused%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    JSON_DECREF(taken)
    json_t *row = treedb_get_node(tranger, TREEDB_NAME, TREEDB_ASSETS_TOPIC, id_m);
    if(row && treedb_delete_node(tranger, row, json_pack("{s:b}", "force", 1))==0) {
        printf("%s  FAIL: the asset was deleted%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    if(!row || !blob_exists(tranger, id_m, "image/png")) {
        printf("%s  FAIL: the asset of the closed treedb is gone%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }

    /*  The columns of a topic can be a list, and a file of them that
     *  cannot be read is not a topic with no files  */
    char topic_dir[PATH_MAX];
    build_path(topic_dir, sizeof(topic_dir),
        kw_get_str(0, tranger, "directory", "", KW_REQUIRED), "tickets", NULL
    );
    json_t *by_dict = load_json_from_file(0, topic_dir, "topic_cols.json", 0);
    json_t *by_list = json_array();
    const char *col_name; json_t *col;
    json_object_foreach(by_dict, col_name, col) {
        json_array_append(by_list, col);
    }
    JSON_DECREF(by_dict)
    save_json_to_file(0, topic_dir, "topic_cols.json", 02770, 0660, 0, TRUE, FALSE, by_list);
    for(int i = 0; i < 2; i++) {
        if(i == 1) {
            char cols_file[PATH_MAX];
            build_path(cols_file, sizeof(cols_file), topic_dir, "topic_cols.json", NULL);
            if(truncate(cols_file, 0) < 0) {
                printf("%s  FAIL: cannot cut the file of the columns%s\n", On_Red BWhite, Color_Off);
                result += -1;
            }
        }
        json_t *taken2 = treedb_gc_files(tranger, TREEDB_NAME, FALSE);
        if(taken2 || !blob_exists(tranger, id_m, "image/png")) {
            printf("%s  FAIL: the gc was not refused with the columns %d%s\n", On_Red BWhite, i, Color_Off);
            result += -1;
        }
        JSON_DECREF(taken2)
    }

    /*  The treedb is gone for good: its topic is deleted. The backup of a
     *  topic is not a topic of anybody  */
    char backup_dir[PATH_MAX];
    snprintf(backup_dir, sizeof(backup_dir), "%.*s.bak", (int)(sizeof(backup_dir) - 5), topic_dir);
    if(rename(topic_dir, backup_dir) < 0) {
        printf("%s  FAIL: cannot take away the topic%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    taken = treedb_gc_files(tranger, TREEDB_NAME, FALSE);
    rmrdir(backup_dir);
    if(!json_str_in_list(0, taken, id_m, 0) || blob_exists(tranger, id_m, "image/png")) {
        printf("%s  FAIL: the gc did not take the asset of a treedb that is gone%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    JSON_DECREF(taken)

    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  13. The gc holds what an activation would LOAD, and a deleted snap
 *      holds nothing
 *
 *  A save carries the tag of the ACTIVATED snap (none here), so the
 *  record a snap froze is the newest one under its tag for ever: what a
 *  node named when the snap was shot is held while that snap exists, and
 *  a snap whose row is gone can be activated by nobody, so it holds
 *  nothing. Deleting the snap is what frees the asset.
 ***************************************************************************/
PRIVATE int test_gc_holds_what_a_snap_would_load(json_t *tranger)
{
    int result = 0;
    const char *test = "13. the gc holds what a snapshot would load";
    set_expected_results(test, NULL, NULL, NULL, 1);

    char id_e[SHA256_HEX_LEN + 1];
    char id_c[SHA256_HEX_LEN + 1];
    char id_a[SHA256_HEX_LEN + 1];
    snprintf(id_e, sizeof(id_e), "%s", sha(PNG_E, sizeof(PNG_E)-1));
    snprintf(id_c, sizeof(id_c), "%s", sha(PNG_C, sizeof(PNG_C)-1));
    snprintf(id_a, sizeof(id_a), "%s", sha(PNG_A, sizeof(PNG_A)-1));

    /*  item-13 holds E, a snap, then item-13 moves to A: the record snap_e
     *  froze names E, so snap_e holds E although nothing live does  */
    json_t *dev = create_item_with_image(tranger, "item-13", PNG_E, sizeof(PNG_E)-1, "image/png", 0);
    if(!dev) {
        printf("%s  FAIL: cannot create item-13%s\n", On_Red BWhite, Color_Off);
        return -1;
    }
    if(treedb_shoot_snap(tranger, TREEDB_NAME, "snap_e", "item-13 holds E")<0) {
        printf("%s  FAIL: cannot shoot snap_e%s\n", On_Red BWhite, Color_Off);
        return -1;
    }
    json_t *kw = json_pack("{s:s, s:s}", "id", "item-13", "image", id_a);
    if(!treedb_update_node(tranger, dev, kw, TRUE)) {
        printf("%s  FAIL: cannot move item-13 to A%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    json_t *would = treedb_gc_files(tranger, TREEDB_NAME, TRUE);
    if(json_str_in_list(0, would, id_e, 0)) {
        printf("%s  FAIL: E let go while snap_e, which froze item-13 holding it, exists%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    if(json_str_in_list(0, would, id_c, 0)) {
        printf("%s  FAIL: C let go while snap_c and snap_c2 exist%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    JSON_DECREF(would)

    /*  the rows of snap_e and snap_c go: E is free (nobody can activate
     *  snap_e), C is not yet -- snap_c2's clone still names it  */
    const char *gone[] = {"snap_e", "snap_c", NULL};
    for(int i = 0; gone[i]; i++) {
        json_t *snaps = treedb_list_nodes(tranger, TREEDB_NAME, "__snaps__",
            json_pack("{s:s}", "name", gone[i]), 0
        );
        if(json_array_size(snaps)!=1) {
            printf("%s  FAIL: %s not found%s\n", On_Red BWhite, gone[i], Color_Off);
            result += -1;
        } else if(treedb_delete_node(tranger, json_array_get(snaps, 0), 0)<0) {
            printf("%s  FAIL: cannot delete the row of %s%s\n", On_Red BWhite, gone[i], Color_Off);
            result += -1;
        }
        JSON_DECREF(snaps)
    }
    would = treedb_gc_files(tranger, TREEDB_NAME, TRUE);
    if(!json_str_in_list(0, would, id_e, 0)) {
        printf("%s  FAIL: E still held after snap_e was deleted%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    if(json_str_in_list(0, would, id_c, 0)) {
        printf("%s  FAIL: C let go while snap_c2's clone still names it%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    JSON_DECREF(would)

    /*  and snap_c2 goes: C is free  */
    json_t *snaps = treedb_list_nodes(tranger, TREEDB_NAME, "__snaps__",
        json_pack("{s:s}", "name", "snap_c2"), 0
    );
    if(json_array_size(snaps)!=1) {
        printf("%s  FAIL: snap_c2 not found%s\n", On_Red BWhite, Color_Off);
        result += -1;
    } else if(treedb_delete_node(tranger, json_array_get(snaps, 0), 0)<0) {
        printf("%s  FAIL: cannot delete the row of snap_c2%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    JSON_DECREF(snaps)
    would = treedb_gc_files(tranger, TREEDB_NAME, TRUE);
    if(!json_str_in_list(0, would, id_c, 0)) {
        printf("%s  FAIL: C still held after both its snaps were deleted%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    JSON_DECREF(would)

    /*  and the gc takes both, bytes included  */
    json_t *taken = treedb_gc_files(tranger, TREEDB_NAME, FALSE);
    if(!json_str_in_list(0, taken, id_c, 0) || !json_str_in_list(0, taken, id_e, 0)) {
        printf("%s  FAIL: the gc did not take C and E%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    JSON_DECREF(taken)
    if(blob_exists(tranger, id_c, "image/png") || blob_exists(tranger, id_e, "image/png")) {
        printf("%s  FAIL: a freed blob survived%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }

    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  14. A `file` column names its OWN asset hook, or the write is refused
 *
 *  The column may arrive holding the full reference, and it was taken as
 *  it came: link_file_columns() links by the hook the VALUE names, so a
 *  value naming another `file` column's hook stored the file into that
 *  other column, left this one empty and answered success.
 ***************************************************************************/
PRIVATE int test_file_col_names_its_own_hook(json_t *tranger)
{
    int result = 0;
    const char *test = "14. a file column names its own asset hook";
    set_expected_results(
        test,
        json_pack("[{s:s},{s:s},{s:s},{s:s}]",
            "msg", "File REFUSED: a 'file' column must name its own asset hook",
            "msg", "File REFUSED: a 'file' column must name its own asset hook",
            "msg", "Wrong fkey (parent) reference: must be \"parent_topic_name^parent_id^hook_name\"",
            "msg", "File REFUSED: a 'file' column must name its own asset hook"
        ),
        NULL, NULL, 1
    );

    json_t *node = create_item_with_image(
        tranger, "item-own", PNG_F, sizeof(PNG_F)-1, "image/png", 0
    );
    if(!node) {
        printf("%s  FAIL: cannot create item-own%s\n", On_Red BWhite, Color_Off);
        return -1;
    }
    const char *id_f = sha(PNG_F, sizeof(PNG_F)-1);

    /*  the hook of the OTHER `file` column of the same topic  */
    char other[NAME_MAX*3];
    snprintf(other, sizeof(other), "%s^%s^as_items_label_code", TREEDB_ASSETS_TOPIC, id_f);
    json_t *kw = json_pack("{s:s, s:s, s:s}", "id", "item-thief", "name", "item-thief", "image", other);
    if(treedb_create_node(tranger, TREEDB_NAME, "items", kw)) {
        printf("%s  FAIL: a 'file' column naming another column's hook was accepted%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    if(treedb_get_node(tranger, TREEDB_NAME, "items", "item-thief")) {
        printf("%s  FAIL: the refused record was created%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    json_t *asset = treedb_get_node(tranger, TREEDB_NAME, TREEDB_ASSETS_TOPIC, id_f);
    if(json_object_size(json_object_get(asset, "as_items_label_code")) != 0) {
        printf("%s  FAIL: the link landed on the other column's hook%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }

    /*  a reference to another TOPIC, and a malformed one  */
    kw = json_pack("{s:s, s:s}", "id", "item-own", "image", "sites^nowhere^map");
    if(treedb_update_node(tranger, node, kw, TRUE)) {
        printf("%s  FAIL: a 'file' column naming another topic was accepted%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    kw = json_pack("{s:s, s:s}", "id", "item-own", "image", "not^a^reference^at^all");
    if(treedb_update_node(tranger, node, kw, TRUE)) {
        printf("%s  FAIL: a malformed reference was accepted%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    if(strcmp(fkey_id(node, "image"), id_f)!=0) {
        printf("%s  FAIL: a refused update moved the column%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }

    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  14b. A NUL in the reference of a 'file' column is refused by an update
 *
 *  C reads the reference up to the NUL: "\0junk" was "" and unlinked the
 *  file, "<id>\0evil" linked the asset <id>, and the update answered
 *  success. Up to 7.26.9 a create refused it and an update did not.
 ***************************************************************************/
PRIVATE int test_nul_in_a_file_ref(json_t *tranger)
{
    int result = 0;
    const char *test = "14b. a NUL in a file reference is refused by an update";
    set_expected_results(
        test,
        json_pack("[{s:s},{s:s}]",
            "msg", "Invalid fkey reference: it holds a NUL",
            "msg", "Invalid fkey reference: it holds a NUL"
        ),
        NULL, NULL, 1
    );

    char id_f[SHA256_HEX_LEN + 1];
    char id_a[SHA256_HEX_LEN + 1];
    snprintf(id_f, sizeof(id_f), "%s", sha(PNG_F, sizeof(PNG_F)-1));
    snprintf(id_a, sizeof(id_a), "%s", sha(PNG_A, sizeof(PNG_A)-1));

    json_t *node = treedb_get_node(tranger, TREEDB_NAME, "items", "item-own");
    if(!node || strcmp(fkey_id(node, "image"), id_f)!=0) {
        printf("%s  FAIL: item-own with the image F is missing%s\n", On_Red BWhite, Color_Off);
        result += -1;
        result += test_json(NULL);
        return result;
    }

    json_t *kw = json_pack("{s:s, s:s%}", "id", "item-own", "image", "\0junk", (size_t)5);
    if(treedb_update_node(tranger, node, kw, TRUE)) {
        printf("%s  FAIL: an update with a file ref that begins with a NUL was taken%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }

    char ref[SHA256_HEX_LEN + 8];
    snprintf(ref, sizeof(ref), "%s", id_a);
    size_t ref_len = strlen(ref);
    memcpy(ref + ref_len, "\0evil", 5);
    kw = json_pack("{s:s, s:s%}", "id", "item-own", "image", ref, ref_len + 5);
    if(treedb_update_node(tranger, node, kw, TRUE)) {
        printf("%s  FAIL: an update with a file ref with a NUL after the id was taken%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }

    if(strcmp(fkey_id(node, "image"), id_f)!=0) {
        printf("%s  FAIL: a refused update moved the file column: '%s'%s\n",
            On_Red BWhite, kw_get_str(0, node, "image", "", 0), Color_Off);
        result += -1;
    }

    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  15. A second arrival with no name keeps the stored one
 *
 *  `original_name` is the only writable column of an asset, and a second
 *  arrival is an update of its node. A manifest that carries NO name says
 *  nothing about the file: written through, it wiped the name the asset
 *  first arrived under and appended an instance saying it arrived again,
 *  nameless.
 ***************************************************************************/
PRIVATE int test_second_arrival_keeps_the_name(json_t *tranger)
{
    int result = 0;
    const char *test = "15. a second arrival with no name keeps the stored one";
    set_expected_results(test, NULL, NULL, NULL, 1);

    const char *id_f = sha(PNG_F, sizeof(PNG_F)-1);
    json_t *asset = treedb_get_node(tranger, TREEDB_NAME, TREEDB_ASSETS_TOPIC, id_f);
    if(strcmp(kw_get_str(0, asset, "original_name", "", 0), "image.png")!=0) {
        printf("%s  FAIL: the asset did not arrive named%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }

    /*  the same bytes, a manifest with no name  */
    json_t *kw = json_pack("{s:s, s:s, s:s, s:{s:{s:o, s:s}}}",
        "id", "item-noname", "name", "item-noname", "label_code", "",
        "__files__",
            "image",
                "content64", b64(PNG_F, sizeof(PNG_F)-1),
                "content_type", "image/png"
    );
    json_t *node = treedb_create_node(tranger, TREEDB_NAME, "items", kw);
    if(!node) {
        printf("%s  FAIL: the second arrival was refused%s\n", On_Red BWhite, Color_Off);
        return -1;
    }
    if(strcmp(fkey_id(node, "image"), id_f)!=0) {
        printf("%s  FAIL: the second arrival did not link the asset%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    asset = treedb_get_node(tranger, TREEDB_NAME, TREEDB_ASSETS_TOPIC, id_f);
    if(strcmp(kw_get_str(0, asset, "original_name", "", 0), "image.png")!=0) {
        printf("%s  FAIL: a nameless arrival wiped the stored name ('%s')%s\n",
            On_Red BWhite, kw_get_str(0, asset, "original_name", "", 0), Color_Off);
        result += -1;
    }

    /*  and a named one is still recorded  */
    kw = json_pack("{s:s, s:s, s:s, s:{s:{s:o, s:s, s:s}}}",
        "id", "item-noname", "name", "item-noname", "label_code", "",
        "__files__",
            "image",
                "content64", b64(PNG_F, sizeof(PNG_F)-1),
                "original_name", "again.png",
                "content_type", "image/png"
    );
    if(!treedb_update_node(tranger, node, kw, TRUE)) {
        printf("%s  FAIL: the named arrival was refused%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    asset = treedb_get_node(tranger, TREEDB_NAME, TREEDB_ASSETS_TOPIC, id_f);
    if(strcmp(kw_get_str(0, asset, "original_name", "", 0), "again.png")!=0) {
        printf("%s  FAIL: a named arrival did not record the name%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }

    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  17. A second arrival under the SAME name appends nothing
 *
 *  A second arrival is an update of the asset node, and the history of
 *  names is worth an instance -- when the name is NEW. Written through
 *  whatever the name, a repeated `import-assets` over the same directory
 *  appended one instance per asset that said exactly what the previous
 *  one said: about 12,000 rows of nothing on a real store.
 ***************************************************************************/
PRIVATE int test_same_name_appends_nothing(json_t *tranger)
{
    int result = 0;
    const char *test = "17. a second arrival under the same name appends nothing";
    set_expected_results(test, NULL, NULL, NULL, 1);

    const char *id_f = sha(PNG_F, sizeof(PNG_F)-1);
    json_t *asset = treedb_get_node(tranger, TREEDB_NAME, TREEDB_ASSETS_TOPIC, id_f);
    if(!asset) {
        printf("%s  FAIL: the fixture asset is not there%s\n", On_Red BWhite, Color_Off);
        return -1;
    }
    char stored_name[NAME_MAX];
    snprintf(stored_name, sizeof(stored_name), "%s",
        kw_get_str(0, asset, "original_name", "", 0)
    );
    json_int_t rowid_before = kw_get_int(0, asset, "__md_treedb__`g_rowid", 0, KW_REQUIRED);

    /*  the same bytes, under the name already stored  */
    json_t *kw = json_pack("{s:s, s:s, s:s, s:{s:{s:o, s:s, s:s}}}",
        "id", "item-samename", "name", "item-samename", "label_code", "",
        "__files__",
            "image",
                "content64", b64(PNG_F, sizeof(PNG_F)-1),
                "original_name", stored_name,
                "content_type", "image/png"
    );
    json_t *node = treedb_create_node(tranger, TREEDB_NAME, "items", kw);
    if(!node) {
        printf("%s  FAIL: the arrival was refused%s\n", On_Red BWhite, Color_Off);
        return -1;
    }
    if(strcmp(fkey_id(node, "image"), id_f)!=0) {
        printf("%s  FAIL: the arrival did not link the asset%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    asset = treedb_get_node(tranger, TREEDB_NAME, TREEDB_ASSETS_TOPIC, id_f);
    json_int_t rowid_same = kw_get_int(0, asset, "__md_treedb__`g_rowid", 0, KW_REQUIRED);
    if(rowid_same != rowid_before) {
        printf("%s  FAIL: an arrival that said nothing new appended an instance (%d -> %d)%s\n",
            On_Red BWhite, (int)rowid_before, (int)rowid_same, Color_Off);
        result += -1;
    }

    /*  and a NEW name is still history  */
    kw = json_pack("{s:s, s:s, s:s, s:{s:{s:o, s:s, s:s}}}",
        "id", "item-samename", "name", "item-samename", "label_code", "",
        "__files__",
            "image",
                "content64", b64(PNG_F, sizeof(PNG_F)-1),
                "original_name", "renamed.png",
                "content_type", "image/png"
    );
    if(!treedb_update_node(tranger, node, kw, TRUE)) {
        printf("%s  FAIL: the renamed arrival was refused%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    asset = treedb_get_node(tranger, TREEDB_NAME, TREEDB_ASSETS_TOPIC, id_f);
    json_int_t rowid_renamed = kw_get_int(0, asset, "__md_treedb__`g_rowid", 0, KW_REQUIRED);
    if(rowid_renamed != rowid_before + 1) {
        printf("%s  FAIL: a new name did not append ONE instance (%d -> %d)%s\n",
            On_Red BWhite, (int)rowid_before, (int)rowid_renamed, Color_Off);
        result += -1;
    }
    if(strcmp(kw_get_str(0, asset, "original_name", "", 0), "renamed.png")!=0) {
        printf("%s  FAIL: the new name was not recorded%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }

    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  18. A create of an existing id stores no file
 *
 *  The bytes of the `file` columns were taken BEFORE the create looked
 *  the id up, so a create refused as "Node already exists" had already
 *  written the blob and the __assets__ row, and left both for the gc. A
 *  refusal writes nothing.
 ***************************************************************************/
PRIVATE int test_refused_create_stores_nothing(json_t *tranger)
{
    int result = 0;
    const char *test = "18. a create of an existing id stores no file";
    set_expected_results(
        test,
        json_pack("[{s:s}]", "msg", "Node already exists"),
        NULL, NULL, 1
    );

    const char *id_g = sha(PNG_G, sizeof(PNG_G)-1);
    if(treedb_get_node(tranger, TREEDB_NAME, TREEDB_ASSETS_TOPIC, id_g)) {
        printf("%s  FAIL: the fixture is already stored%s\n", On_Red BWhite, Color_Off);
        return -1;
    }

    /*  an id that exists (test 17 made it), with bytes nobody has  */
    json_t *kw = json_pack("{s:s, s:s, s:s, s:s, s:{s:{s:o, s:s, s:s}}}",
        "id", "item-samename", "name", "item-samename", "image", "", "label_code", "",
        "__files__",
            "image",
                "content64", b64(PNG_G, sizeof(PNG_G)-1),
                "original_name", "refused.png",
                "content_type", "image/png"
    );
    json_t *node = treedb_create_node(tranger, TREEDB_NAME, "items", kw);
    if(node) {
        printf("%s  FAIL: a create of an existing id was accepted%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    if(treedb_get_node(tranger, TREEDB_NAME, TREEDB_ASSETS_TOPIC, id_g)) {
        printf("%s  FAIL: the refused create indexed the file%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    if(blob_exists(tranger, id_g, "image/png")) {
        printf("%s  FAIL: the refused create wrote the blob%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }

    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  16. The gc takes the bytes that no row names
 *
 *  The blob goes down BEFORE the index node (a node pointing at nothing
 *  repairs itself never), so a write that died in between leaves bytes
 *  nothing names -- and so does a `.tmp` of a write that never reached
 *  its rename. Nothing else reads the store by its files.
 ***************************************************************************/
PRIVATE int test_gc_takes_orphan_blobs(json_t *tranger)
{
    int result = 0;
    const char *test = "16. the gc takes the bytes no row names";
    set_expected_results(test, NULL, NULL, NULL, 1);

    /*  bytes with no row: an id nobody stored  */
    const char *ghost = "abcdef0123456789abcdef0123456789abcdef0123456789abcdef0123456789";
    char ghost_path[PATH_MAX];
    if(treedb_blob_path(tranger, ghost, "image/png", ghost_path, sizeof(ghost_path))<0) {
        printf("%s  FAIL: cannot build the ghost blob path%s\n", On_Red BWhite, Color_Off);
        return -1;
    }
    char dir[PATH_MAX];
    snprintf(dir, sizeof(dir), "%s", ghost_path);
    char *p = strrchr(dir, '/');
    if(p) {
        *p = 0;
        mkrdir(dir, 02770);
    }
    FILE *f = fopen(ghost_path, "w");
    if(!f) {
        printf("%s  FAIL: cannot write the ghost blob%s\n", On_Red BWhite, Color_Off);
        return -1;
    }
    fwrite(PNG_A, 1, sizeof(PNG_A)-1, f);
    fclose(f);

    /*  and a leftover of a write that never renamed, of a LIVE asset  */
    const char *id_f = sha(PNG_F, sizeof(PNG_F)-1);
    char live_path[PATH_MAX];
    char tmp_path[PATH_MAX + 8];
    treedb_blob_path(tranger, id_f, "image/png", live_path, sizeof(live_path));
    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", live_path);
    f = fopen(tmp_path, "w");
    if(f) {
        fwrite(PNG_A, 1, sizeof(PNG_A)-1, f);
        fclose(f);
    }

    /*  the dry run says it, and takes nothing  */
    json_t *would = treedb_gc_files(tranger, TREEDB_NAME, TRUE);
    if(!json_str_in_list(0, would, ghost, 0)) {
        printf("%s  FAIL: the gc does not see the bytes no row names%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    if(json_str_in_list(0, would, id_f, 0)) {
        printf("%s  FAIL: a leftover made the gc claim a live asset%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    JSON_DECREF(would)
    if(!is_regular_file(ghost_path)) {
        printf("%s  FAIL: the dry run deleted%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }

    /*  and then it takes them  */
    json_t *taken = treedb_gc_files(tranger, TREEDB_NAME, FALSE);
    if(!json_str_in_list(0, taken, ghost, 0)) {
        printf("%s  FAIL: the gc did not answer the orphan blob%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    JSON_DECREF(taken)
    if(is_regular_file(ghost_path)) {
        printf("%s  FAIL: the bytes no row names survived the gc%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    if(is_regular_file(tmp_path)) {
        printf("%s  FAIL: the leftover of an interrupted write survived%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    if(!blob_exists(tranger, id_f, "image/png") ||
            !treedb_get_node(tranger, TREEDB_NAME, TREEDB_ASSETS_TOPIC, id_f)) {
        printf("%s  FAIL: the gc took the live asset of the leftover%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }

    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *
 ***************************************************************************/
/***************************************************************************
 *  29. A failed autolink still tells the asset write it caused
 *
 *  The bytes of a `file` column are stored before the write of the node
 *  opens. A NEW name of an asset is an update of the asset node, on disk
 *  whatever the write of the node does after: its event is told. Stored
 *  inside the write, the event waited for it, and was dropped with an
 *  autolink that failed.
 ***************************************************************************/
PRIVATE int asset_updates = 0;

PRIVATE int count_asset_updates(
    void *user_data,
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name,
    const char *operation,
    json_t *node    // owned
)
{
    if(strcmp(topic_name, TREEDB_ASSETS_TOPIC)==0 && operation == EV_TREEDB_NODE_UPDATED) {
        asset_updates++;
    }
    json_decref(node);
    return 0;
}

PRIVATE int test_failed_autolink_tells_the_asset_write(json_t *tranger)
{
    int result = 0;
    const char *test = "29. a failed autolink still tells the asset write it caused";
    set_expected_results(test, json_pack("[{s:s}]",
        "msg", "Wrong fkey reference: must be \"topic_name^id^hook_name\""
    ), NULL, NULL, 1);

    json_t *node = create_item_with_image(tranger, "item-29", PNG_K, sizeof(PNG_K)-1, "image/png", 0);
    if(!node) {
        printf("%s  FAIL: the item was not created%s\n", On_Red BWhite, Color_Off);
        return -1;
    }

    treedb_set_callback(tranger, TREEDB_NAME, count_asset_updates, NULL, TREEDB_CALLBACK_LINK_EVENTS);
    asset_updates = 0;

    /*  the same bytes under a new name, and a label_code that is not a ref  */
    json_t *kw = json_pack("{s:s, s:s, s:[s], s:{s:{s:o, s:s, s:s}}}",
        "id", "item-29",
        "image", "",
        "label_code", "not a ref",
        "__files__",
            "image",
                "content64", b64(PNG_K, sizeof(PNG_K)-1),
                "original_name", "renamed.png",
                "content_type", "image/png"
    );
    if(treedb_autolink(tranger, node, kw, TRUE) >= 0) {
        printf("%s  FAIL: the autolink answered success%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    json_t *asset = treedb_get_node(tranger, TREEDB_NAME, TREEDB_ASSETS_TOPIC, sha(PNG_K, sizeof(PNG_K)-1));
    if(strcmp(kw_get_str(0, asset, "original_name", "", 0), "renamed.png")!=0) {
        printf("%s  FAIL: the new name was not stored%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    if(asset_updates != 1) {
        printf("%s  FAIL: the asset write was told %d times, not once%s\n",
            On_Red BWhite, asset_updates, Color_Off);
        result += -1;
    }

    treedb_set_callback(tranger, TREEDB_NAME, NULL, NULL, 0);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  19. `now` is stamped by every write, `writable` or not
 *
 *  The flag says the CLOCK writes the column, and only the create wrote
 *  it: a `__graphs__` layout saved four times said, four times, that it
 *  was saved the first time. 7.24.0 stamped it on an update only for a
 *  `writable` column, and every "Update Time" of the projects -- declared
 *  ['persistent','time','now'] -- stayed frozen at the create.
 *  `now` is stamped by every write, volatile or not.
 *  The instant a thing was BORN is a `time` column without `now`:
 *  `__assets__.t`, which a rename of the asset must not move.
 ***************************************************************************/
PRIVATE int test_now_is_stamped_on_update(json_t *tranger)
{
    int result = 0;
    const char *test = "19. `now` is stamped by every write, writable or not";
    set_expected_results(test, NULL, NULL, NULL, 1);

    /*
     *  `now` ignores the value a create is handed, so the column is aged
     *  by hand: the clock has one-second steps, and every other way of
     *  seeing an update stamp it sleeps for one.
     */

    /*-------------------------------------------*
     *  __graphs__.time is writable: it moves
     *-------------------------------------------*/
    json_t *graph = treedb_create_node(tranger, TREEDB_NAME, "__graphs__",
        json_pack("{s:s, s:s, s:b, s:{s:{s:i, s:i}}}",
            "id", "items",
            "topic", "items",
            "active", 1,
            "properties",
                "item-a",
                    "x", 10,
                    "y", 20
        )
    );
    if(!graph) {
        printf("%s  FAIL: the layout was refused%s\n", On_Red BWhite, Color_Off);
        return -1;
    }
    json_object_set_new(graph, "time", json_integer(1));

    graph = treedb_update_node(tranger, graph,
        json_pack("{s:{s:{s:i, s:i}}}",
            "properties",
                "item-a",
                    "x", 30,
                    "y", 40
        ),
        TRUE
    );
    if(!graph) {
        printf("%s  FAIL: the layout update was refused%s\n", On_Red BWhite, Color_Off);
        return -1;
    }
    if(kw_get_int(0, graph, "time", 0, 0) <= 1) {
        printf("%s  FAIL: an update left `time` where the create put it%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }

    /*-------------------------------------------*
     *  __assets__.t is not writable: it stays
     *-------------------------------------------*/
    json_t *kw = json_pack("{s:s, s:s, s:s, s:{s:{s:o, s:s, s:s}}}",
        "id", "item-stamp", "name", "item-stamp", "label_code", "",
        "__files__",
            "image",
                "content64", b64(PNG_H, sizeof(PNG_H)-1),
                "original_name", "stamp.png",
                "content_type", "image/png"
    );
    json_t *node = treedb_create_node(tranger, TREEDB_NAME, "items", kw);
    if(!node) {
        printf("%s  FAIL: the item was refused%s\n", On_Red BWhite, Color_Off);
        return -1;
    }
    json_object_set_new(node, "updated", json_integer(1));
    json_object_set_new(node, "seen", json_integer(1));

    const char *id_h = sha(PNG_H, sizeof(PNG_H)-1);
    json_t *asset = treedb_get_node(tranger, TREEDB_NAME, TREEDB_ASSETS_TOPIC, id_h);
    if(!asset) {
        printf("%s  FAIL: the asset was not indexed%s\n", On_Red BWhite, Color_Off);
        return -1;
    }
    json_object_set_new(asset, "t", json_integer(1));

    kw = json_pack("{s:{s:{s:o, s:s, s:s}}}",
        "__files__",
            "image",
                "content64", b64(PNG_H, sizeof(PNG_H)-1),
                "original_name", "renamed.png",
                "content_type", "image/png"
    );
    if(!treedb_update_node(tranger, node, kw, TRUE)) {
        printf("%s  FAIL: the rename was refused%s\n", On_Red BWhite, Color_Off);
        return -1;
    }
    asset = treedb_get_node(tranger, TREEDB_NAME, TREEDB_ASSETS_TOPIC, id_h);
    if(strcmp(kw_get_str(0, asset, "original_name", "", 0), "renamed.png")!=0) {
        printf("%s  FAIL: the rename did not record the name%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    if(kw_get_int(0, asset, "t", 0, 0) != 1) {
        printf("%s  FAIL: a rename moved the instant the bytes arrived%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }

    /*-------------------------------------------*
     *  items.updated / .seen, no `writable`:
     *  the item was written, they move
     *-------------------------------------------*/
    node = treedb_get_node(tranger, TREEDB_NAME, "items", "item-stamp");
    if(kw_get_int(0, node, "updated", 0, 0) <= 1) {
        printf("%s  FAIL: a write left a non-writable `now` where the create put it%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    if(kw_get_int(0, node, "seen", 0, 0) <= 1) {
        printf("%s  FAIL: a write left a volatile `now` where the create put it%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }

    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  20. A replica writes no file and moves no link
 *
 *  Every write of a replica is refused, and it used to be refused LATE:
 *  treedb_update_node() checked `master` after the bytes of a `file`
 *  column were in the master's store and the links of the column had
 *  moved in memory, so a refused update left a blob nothing names and a
 *  node whose image was gone until the next reload. A create did the same
 *  through the append that refused it.
 ***************************************************************************/
PRIVATE int test_replica_writes_nothing(const char *path_root)
{
    int result = 0;
    const char *test = "20. a replica writes no file and moves no link";
    set_expected_results(
        test,
        json_pack("[{s:s},{s:s},{s:s},{s:s},{s:s},{s:s}]",
            "msg", "a 'file' column without 'writable' cannot be filled by a person",
            "msg", "a 'file' column without 'writable' cannot be filled by a person",
            "msg", "Cannot update node, NO master",
            "msg", "Cannot update node, NO master",
            "msg", "Cannot store a file, NO master",
            "msg", "Cannot create node, NO master"
        ),
        NULL, NULL, 1
    );

    /*-------------------------------------------*
     *  The master leaves one item with an image
     *-------------------------------------------*/
    json_t *tranger = tranger2_startup(0, json_pack("{s:s, s:s, s:b}",
        "path", path_root, "database", DATABASE, "master", 1), 0);
    helper_quote2doublequote(schema_sample);
    treedb_open_db(tranger, TREEDB_NAME, legalstring2json(schema_sample, TRUE), 0);
    json_t *node = create_item_with_image(
        tranger, "item-replica", PNG_I, sizeof(PNG_I)-1, "image/png", NULL
    );
    if(!node) {
        printf("%s  FAIL: the master could not create the item%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    treedb_close_db(tranger, TREEDB_NAME);
    tranger2_shutdown(tranger);

    /*-------------------------------------------*
     *  The replica
     *-------------------------------------------*/
    tranger = tranger2_startup(0, json_pack("{s:s, s:s, s:b}",
        "path", path_root, "database", DATABASE, "master", 0), 0);
    treedb_open_db(tranger, TREEDB_NAME, legalstring2json(schema_sample, TRUE), 0);

    node = treedb_get_node(tranger, TREEDB_NAME, "items", "item-replica");
    const char *id_i = sha(PNG_I, sizeof(PNG_I)-1);
    json_t *asset = treedb_get_node(tranger, TREEDB_NAME, TREEDB_ASSETS_TOPIC, id_i);
    if(!node || !asset) {
        printf("%s  FAIL: the replica does not see the item and its asset%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    } else {
        /*  a refused update that empties the file column  */
        if(treedb_update_node(tranger, node, json_pack("{s:s}", "image", ""), TRUE)) {
            printf("%s  FAIL: a replica updated a node%s\n", On_Red BWhite, Color_Off);
            result += -1;
        }
        if(strcmp(fkey_id(node, "image"), id_i)!=0) {
            printf("%s  FAIL: a refused update emptied the column in memory%s\n",
                On_Red BWhite, Color_Off);
            result += -1;
        }
        if(!json_object_get(json_object_get(asset, "as_items_image"), "item-replica")) {
            printf("%s  FAIL: a refused update unlinked the asset in memory%s\n",
                On_Red BWhite, Color_Off);
            result += -1;
        }

        /*  a refused update that hands new bytes, saved or not  */
        const char *id_j = sha(PNG_J, sizeof(PNG_J)-1);
        for(int save=1; save>=0; save--) {
            json_t *kw = json_pack("{s:s, s:{s:{s:o, s:s, s:s}}}",
                "label_code", "",
                "__files__",
                    "label_code",
                        "content64", b64(PNG_J, sizeof(PNG_J)-1),
                        "original_name", "label_code.png",
                        "content_type", "image/png"
            );
            if(treedb_update_node(tranger, node, kw, save?TRUE:FALSE)) {
                printf("%s  FAIL: a replica took the bytes of a file (save %d)%s\n",
                    On_Red BWhite, save, Color_Off);
                result += -1;
            }
            if(blob_exists(tranger, id_j, "image/png")) {
                printf("%s  FAIL: a replica wrote a blob (save %d)%s\n",
                    On_Red BWhite, save, Color_Off);
                result += -1;
            }
        }

        /*  a refused create that hands bytes  */
        json_t *kw = json_pack("{s:s, s:s, s:s, s:s, s:{s:{s:o, s:s, s:s}}}",
            "id", "item-replica-2", "name", "item-replica-2", "image", "", "label_code", "",
            "__files__",
                "image",
                    "content64", b64(PNG_J, sizeof(PNG_J)-1),
                    "original_name", "image.png",
                    "content_type", "image/png"
        );
        if(treedb_create_node(tranger, TREEDB_NAME, "items", kw)) {
            printf("%s  FAIL: a replica created a node%s\n", On_Red BWhite, Color_Off);
            result += -1;
        }
        if(blob_exists(tranger, id_j, "image/png")) {
            printf("%s  FAIL: a refused create wrote a blob%s\n", On_Red BWhite, Color_Off);
            result += -1;
        }
    }

    treedb_close_db(tranger, TREEDB_NAME);
    tranger2_shutdown(tranger);

    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  20b. A replica opens a store whose master has not created __icons__
 *
 *  A replica cannot create a topic, and its master can be older than
 *  __icons__ (7.26.7): a node upgraded follower first, or a follower that
 *  starts before its master. The replica used to fail its open with
 *  "Cannot create __icons__ topic" (critical) and the yuno never started;
 *  it now opens without the topic, says so, and finds it on its next open
 *  once the master has created it.
 ***************************************************************************/
PRIVATE BOOL treedb_has_topic(json_t *tranger, const char *topic_name)
{
    json_t *topics = treedb_topics(tranger, TREEDB_NAME, 0);
    BOOL has = json_str_in_list(0, topics, topic_name, 0);
    JSON_DECREF(topics)
    return has;
}

PRIVATE int test_replica_before_its_master_has_icons(const char *path_root)
{
    int result = 0;
    const char *test = "20b. a replica opens a store without __icons__";
    set_expected_results(
        test,
        json_pack("[{s:s},{s:s},{s:s},{s:s, s:s},{s:s}]",
            "msg", "a 'file' column without 'writable' cannot be filled by a person",
            "msg", "__icons__ not created by the master yet, the replica opens without it",
            "msg", "a 'file' column without 'writable' cannot be filled by a person",
            "msg", "Creating topic", "topic", TREEDB_ICONS_TOPIC,
            "msg", "a 'file' column without 'writable' cannot be filled by a person"
        ),
        NULL, NULL, 1
    );

    /*  The store as an older master left it: no __icons__ on disk  */
    char path_icons[PATH_MAX];
    build_path(path_icons, sizeof(path_icons), path_root, DATABASE, TREEDB_ICONS_TOPIC, NULL);
    rmrdir(path_icons);

    /*-------------------------------------------*
     *  The replica opens, without the topic
     *-------------------------------------------*/
    /*  A critical error must not end the test (it exits with 0, which
     *  ctest reads as a pass): it has to show as an unexpected log.  */
    json_t *tranger = tranger2_startup(0, json_pack("{s:s, s:s, s:b, s:i}",
        "path", path_root, "database", DATABASE, "master", 0,
        "on_critical_error", LOG_OPT_TRACE_STACK), 0);
    helper_quote2doublequote(schema_sample);
    json_t *treedb = treedb_open_db(tranger, TREEDB_NAME, legalstring2json(schema_sample, TRUE), 0);
    if(!treedb) {
        printf("%s  FAIL: the replica did not open the treedb%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    if(!treedb_get_node(tranger, TREEDB_NAME, "items", "item-replica")) {
        printf("%s  FAIL: the replica does not see the records of the store%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    if(treedb_has_topic(tranger, TREEDB_ICONS_TOPIC)) {
        printf("%s  FAIL: the replica has a __icons__ topic nobody created%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    if(is_directory(path_icons)) {
        printf("%s  FAIL: a replica created __icons__ on disk%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    treedb_close_db(tranger, TREEDB_NAME);
    tranger2_shutdown(tranger);

    /*-------------------------------------------*
     *  The master creates it
     *-------------------------------------------*/
    tranger = tranger2_startup(0, json_pack("{s:s, s:s, s:b}",
        "path", path_root, "database", DATABASE, "master", 1), 0);
    treedb_open_db(tranger, TREEDB_NAME, legalstring2json(schema_sample, TRUE), 0);
    treedb_close_db(tranger, TREEDB_NAME);
    tranger2_shutdown(tranger);

    /*-------------------------------------------*
     *  The next open of the replica has it
     *-------------------------------------------*/
    tranger = tranger2_startup(0, json_pack("{s:s, s:s, s:b, s:i}",
        "path", path_root, "database", DATABASE, "master", 0,
        "on_critical_error", LOG_OPT_TRACE_STACK), 0);
    treedb_open_db(tranger, TREEDB_NAME, legalstring2json(schema_sample, TRUE), 0);
    if(!treedb_has_topic(tranger, TREEDB_ICONS_TOPIC)) {
        printf("%s  FAIL: the replica does not open __icons__ once the master made it%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    treedb_close_db(tranger, TREEDB_NAME);
    tranger2_shutdown(tranger);

    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  21. The snapshot guard of the assets fails CLOSED
 *
 *  assets_held_by_snaps() walks the tagged instances of every topic with a
 *  file column. A tagged record whose content could not be read "held
 *  nothing", and a topic whose walk did not load was skipped: the gc took
 *  the blob a snapshot needs, and so did a delete of the asset -- the
 *  bytes are gone for good (7.25.4). The node and instance guards were made to fail closed for the
 *  same case in b5625fdeb; this one was not.
 *
 *  Self-contained (own database): the content of the item is cut
 *  behind treedb's back.
 ***************************************************************************/
PRIVATE int test_gc_guard_that_cannot_read_refuses(const char *path_root)
{
    int result = 0;
    const char *test = "21. the snapshot guard of the assets fails closed";
    const char *DB = "tr_files_gc_unreadable";
    char path_db[PATH_MAX];
    build_path(path_db, sizeof(path_db), path_root, DB, NULL);
    rmrdir(path_db);

    set_expected_results(test, NULL, NULL, NULL, 0);
    json_t *tranger = tranger2_startup(0, json_pack("{s:s, s:s, s:b, s:i}",
        "path", path_root, "database", DB, "master", 1,
        "on_critical_error", LOG_OPT_TRACE_STACK), 0);
    helper_quote2doublequote(schema_sample);
    treedb_open_db(tranger, TREEDB_NAME, legalstring2json(schema_sample, TRUE), 0);
    discard_expected_results();    // the setup logs are the other cases'

    set_expected_results(test, NULL, NULL, NULL, 1);
    char id_e[SHA256_HEX_LEN + 1];
    char id_a[SHA256_HEX_LEN + 1];
    snprintf(id_e, sizeof(id_e), "%s", sha(PNG_E, sizeof(PNG_E)-1));
    snprintf(id_a, sizeof(id_a), "%s", sha(PNG_A, sizeof(PNG_A)-1));

    /*  item-21 holds E, a snap, then item-21 moves to A: only snap_e holds E  */
    json_t *dev = create_item_with_image(tranger, "item-21", PNG_E, sizeof(PNG_E)-1, "image/png", 0);
    if(!dev || treedb_shoot_snap(tranger, TREEDB_NAME, "snap_e", "item-21 holds E")<0) {
        printf("%s  FAIL: cannot set up item-21 and snap_e%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    json_t *kw = create_item_with_image(tranger, "item-21b", PNG_A, sizeof(PNG_A)-1, "image/png", 0)?
        json_pack("{s:s, s:s}", "id", "item-21", "image", id_a) : NULL;
    if(!dev || !kw || !treedb_update_node(tranger, dev, kw, TRUE)) {
        printf("%s  FAIL: cannot move item-21 to A%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    json_t *would = treedb_gc_files(tranger, TREEDB_NAME, TRUE);
    if(!would || json_str_in_list(0, would, id_e, 0)) {
        printf("%s  FAIL: E let go while snap_e holds it%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    JSON_DECREF(would)
    result += test_json(NULL);

    /*
     *  The records of item-21 cannot be read any more: the walk of the
     *  instances of `items` fails at the first (a content that cannot be
     *  read ends a load, it is not handed to the callback as NULL)
     */
    set_expected_results_unordered(test,
        json_pack("[{s:s},{s:s},{s:s},{s:s},{s:s}]",
            "msg", "Bad on-disk record: __offset__/__size__ out of range",
            "msg", "Cannot load the whole history of a key of the list: the records read before the failure "
                   "were handed, the list goes on with the next key",
            "msg", "cannot read every instance of a topic: the assets a snapshot holds are unknown",
            "msg", "gc refused: cannot tell which assets a snapshot links (see the log)",
            "msg", "cannot delete asset, cannot tell which assets a snapshot links (see the log)"
        ),
        NULL, NULL, 1
    );
    char key_dir[PATH_MAX];
    build_path(key_dir, sizeof(key_dir), path_db, "items", "keys", "item-21", NULL);
    dir_array_t da;
    get_ordered_filename_array(0, key_dir, ".*\\.json", WD_MATCH_REGULAR_FILE, &da);
    for(int i = 0; i < da.count; i++) {
        if(truncate(da.items[i], 0) < 0) {
            printf("%s  FAIL: cannot cut %s%s\n", On_Red BWhite, da.items[i], Color_Off);
            result += -1;
        }
    }
    if(da.count == 0) {
        printf("%s  FAIL: no content file under %s%s\n", On_Red BWhite, key_dir, Color_Off);
        result += -1;
    }
    dir_array_free(&da);

    would = treedb_gc_files(tranger, TREEDB_NAME, TRUE);
    if(would) {
        printf("%s  FAIL: the gc answered a list (%s E) with a snapshot it could not read%s\n",
            On_Red BWhite, json_str_in_list(0, would, id_e, 0)? "WITH": "without", Color_Off);
        result += -1;
    }
    JSON_DECREF(would)
    json_t *taken = treedb_gc_files(tranger, TREEDB_NAME, FALSE);
    if(taken) {
        printf("%s  FAIL: the gc took something with a snapshot it could not read%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    JSON_DECREF(taken)

    json_t *asset_e = treedb_get_node(tranger, TREEDB_NAME, TREEDB_ASSETS_TOPIC, id_e);
    if(!asset_e || treedb_delete_node(tranger, asset_e, 0) == 0) {
        printf("%s  FAIL: the asset E was deleted with a snapshot it could not read%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    if(!blob_exists(tranger, id_e, "image/png")) {
        printf("%s  FAIL: the bytes of E are gone%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    result += test_json(NULL);

    set_expected_results(test, NULL, NULL, NULL, 0);
    treedb_close_db(tranger, TREEDB_NAME);
    tranger2_shutdown(tranger);
    result += test_json(NULL);    // a close and a shutdown log nothing

    return result;
}

/***************************************************************************
 *  22. The snapshot guard of the assets reads a walk that did not load
 *
 *  The walk of assets_held_by_snaps() is a keyless tranger2_open_list().
 *  The list is handed over with every readable key loaded (see
 *  tranger2_open_list), so the guard must read what the list says it lacks
 *  (`load_failed`): a tagged instance in the key that did not load may be
 *  the one a snapshot needs.
 *
 *  Self-contained (own database): the md2 of the item a snap froze is
 *  cut behind treedb's back.
 ***************************************************************************/
PRIVATE int test_gc_guard_reads_a_partial_walk(const char *path_root)
{
    int result = 0;
    const char *test = "22. the snapshot guard of the assets reads a walk that did not load";
    const char *DB = "tr_files_gc_partial_walk";
    char path_db[PATH_MAX];
    build_path(path_db, sizeof(path_db), path_root, DB, NULL);
    rmrdir(path_db);

    set_expected_results(test, NULL, NULL, NULL, 0);
    json_t *tranger = tranger2_startup(0, json_pack("{s:s, s:s, s:b, s:i}",
        "path", path_root, "database", DB, "master", 1,
        "on_critical_error", LOG_OPT_TRACE_STACK), 0);
    helper_quote2doublequote(schema_sample);
    treedb_open_db(tranger, TREEDB_NAME, legalstring2json(schema_sample, TRUE), 0);
    discard_expected_results();    // the setup logs are the other cases'

    set_expected_results(test, NULL, NULL, NULL, 1);
    char id_e[SHA256_HEX_LEN + 1];
    char id_a[SHA256_HEX_LEN + 1];
    snprintf(id_e, sizeof(id_e), "%s", sha(PNG_E, sizeof(PNG_E)-1));
    snprintf(id_a, sizeof(id_a), "%s", sha(PNG_A, sizeof(PNG_A)-1));

    /*  item-22 holds E, a snap, then item-22 moves to A: only snap_e holds E  */
    json_t *dev = create_item_with_image(tranger, "item-22", PNG_E, sizeof(PNG_E)-1, "image/png", 0);
    if(!dev || treedb_shoot_snap(tranger, TREEDB_NAME, "snap_e", "item-22 holds E")<0) {
        printf("%s  FAIL: cannot set up item-22 and snap_e%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    json_t *kw = create_item_with_image(tranger, "item-22b", PNG_A, sizeof(PNG_A)-1, "image/png", 0)?
        json_pack("{s:s, s:s}", "id", "item-22", "image", id_a) : NULL;
    if(!dev || !kw || !treedb_update_node(tranger, dev, kw, TRUE)) {
        printf("%s  FAIL: cannot move item-22 to A%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    result += test_json(NULL);

    /*
     *  The md2 of item-22 cannot be read any more. Every call walks the two
     *  `file` columns of items (image, label_code), each walk says it did not load
     *  (a whitelist: each message may repeat).
     */
    set_expected_results_unordered(test,
        json_pack("[{s:s},{s:s},{s:s},{s:s},{s:s},{s:s},{s:s}]",
            "msg", "Cannot read record metadata, short read",
            "msg", "Cannot load the whole history of a key of the list: the records read before the failure "
                   "were handed, the list goes on with the next key",
            "msg", "cannot read every instance of a topic: the assets a snapshot holds are unknown",
            "msg", "gc refused: cannot tell which assets a snapshot links (see the log)",
            "msg", "cannot delete asset, cannot tell which assets a snapshot links (see the log)",
            "msg", "gc: the asset rows were refused; blobs no row names would be taken",
            "msg", "gc: the asset rows were refused; blobs no row names were taken"
        ),
        NULL, NULL, 1
    );
    char key_dir[PATH_MAX];
    build_path(key_dir, sizeof(key_dir), path_db, "items", "keys", "item-22", NULL);
    dir_array_t da;
    get_ordered_filename_array(0, key_dir, ".*\\.md2", WD_MATCH_REGULAR_FILE, &da);
    for(int i = 0; i < da.count; i++) {
        if(truncate(da.items[i], 0) < 0) {
            printf("%s  FAIL: cannot cut %s%s\n", On_Red BWhite, da.items[i], Color_Off);
            result += -1;
        }
    }
    if(da.count == 0) {
        printf("%s  FAIL: no md2 file under %s%s\n", On_Red BWhite, key_dir, Color_Off);
        result += -1;
    }
    dir_array_free(&da);

    /*
     *  And bytes no row names. treedb_gc_files() answers a refusal with
     *  NULL, and a NULL takes NOTHING: a caller that can only say "refused"
     *  cannot say what was swept. treedb_gc_files2() sweeps them and says
     *  so (case 28).
     */
    const char *ghost = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
    char ghost_path[PATH_MAX];
    treedb_blob_path(tranger, ghost, "image/png", ghost_path, sizeof(ghost_path));
    char ghost_dir[PATH_MAX];
    snprintf(ghost_dir, sizeof(ghost_dir), "%s", ghost_path);
    char *slash = strrchr(ghost_dir, '/');
    if(slash) {
        *slash = 0;
        mkrdir(ghost_dir, 02770);
    }
    FILE *fg = fopen(ghost_path, "w");
    if(fg) {
        fwrite(PNG_A, 1, sizeof(PNG_A)-1, fg);
        fclose(fg);
    }

    json_t *would = treedb_gc_files(tranger, TREEDB_NAME, TRUE);
    if(!is_regular_file(ghost_path)) {
        printf("%s  FAIL: the dry run took the bytes no row names%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    if(would) {
        printf("%s  FAIL: the gc answered a list (%s E) with a walk that did not load%s\n",
            On_Red BWhite, json_str_in_list(0, would, id_e, 0)? "WITH": "without", Color_Off);
        result += -1;
    }
    JSON_DECREF(would)
    json_t *taken = treedb_gc_files(tranger, TREEDB_NAME, FALSE);
    if(taken) {
        printf("%s  FAIL: the gc took something with a walk that did not load%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    JSON_DECREF(taken)
    if(!is_regular_file(ghost_path)) {
        printf("%s  FAIL: a refused gc took the bytes no row names, and answered only NULL%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }

    /*
     *  28. treedb_gc_files2(): the refusal, AND the bytes no row names it
     *  swept (dry run: would sweep), in the report
     */
    for(int dry = 1; dry >= 0; dry--) {
        json_t *report = treedb_gc_files2(tranger, TREEDB_NAME, dry? TRUE: FALSE);
        char *s_report = report? json2uglystr(report): NULL;
        if(!report ||
                !strstr(kw_get_str(0, report, "refused", "", 0), "gc refused: cannot tell which assets") ||
                json_array_size(kw_get_list(0, report, "assets", 0, 0)) != 0 ||
                json_array_size(kw_get_list(0, report, "blobs", 0, 0)) != 1 ||
                !json_str_in_list(0, kw_get_list(0, report, "blobs", 0, 0), ghost, 0)) {
            printf("%s  FAIL: 28. gc_files2 %s, report %s%s\n", On_Red BWhite,
                dry? "dry run": "real", s_report? s_report: "NULL", Color_Off);
            result += -1;
        }
        GBMEM_FREE(s_report)
        JSON_DECREF(report)
        if(dry && !is_regular_file(ghost_path)) {
            printf("%s  FAIL: 28. the dry run of gc_files2 took the bytes no row names%s\n",
                On_Red BWhite, Color_Off);
            result += -1;
        }
    }
    if(is_regular_file(ghost_path)) {
        printf("%s  FAIL: 28. gc_files2 kept the bytes no row names%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }

    json_t *asset_e = treedb_get_node(tranger, TREEDB_NAME, TREEDB_ASSETS_TOPIC, id_e);
    if(!asset_e || treedb_delete_node(tranger, asset_e, 0) == 0) {
        printf("%s  FAIL: the asset E was deleted with a walk that did not load%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    if(!blob_exists(tranger, id_e, "image/png")) {
        printf("%s  FAIL: the bytes of E are gone%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    result += test_json(NULL);

    set_expected_results(test, NULL, NULL, NULL, 0);
    treedb_close_db(tranger, TREEDB_NAME);
    tranger2_shutdown(tranger);
    result += test_json(NULL);    // a close and a shutdown log nothing

    return result;
}

/***************************************************************************
 *  A self-contained treedb of this file's schema, with item-<n> linking
 *  the bytes `png`, closed, a key cut behind its back, and opened again.
 *  With `restart`, the tranger is shut down before the damage and started
 *  again after it: the cache of the topic is built from the damaged store.
 *  The damage is then a md2 that cannot be read (mode 000): a md2 cut to
 *  0 rows with its content left is the shape of an append never
 *  acknowledged, which the cache build ignores, and a md2 that ends in a
 *  part of a row is an append never acknowledged too, which a master cuts
 *  back (timeranger2/test_uncommitted_append.c, test_torn_md2_tail.c).
 *  Neither is damage.
 ***************************************************************************/
PRIVATE json_t *reopen_with_a_key_cut2(
    const char *path_root,
    const char *db,
    const char *item,
    const char *png,
    size_t png_len,
    const char *cut_topic,
    const char *cut_key,
    BOOL restart
)
{
    char path_db[PATH_MAX];
    build_path(path_db, sizeof(path_db), path_root, db, NULL);
    rmrdir(path_db);

    json_t *tranger = tranger2_startup(0, json_pack("{s:s, s:s, s:b, s:i}",
        "path", path_root, "database", db, "master", 1,
        "on_critical_error", LOG_OPT_TRACE_STACK), 0);
    helper_quote2doublequote(schema_sample);
    treedb_open_db(tranger, TREEDB_NAME, legalstring2json(schema_sample, TRUE), 0);
    if(!create_item_with_image(tranger, item, png, png_len, "image/png", 0)) {
        printf("%s  FAIL: cannot create %s%s\n", On_Red BWhite, item, Color_Off);
    }
    treedb_close_db(tranger, TREEDB_NAME);
    if(restart) {
        tranger2_shutdown(tranger);
    }

    char key_dir[PATH_MAX];
    build_path(key_dir, sizeof(key_dir), path_db, cut_topic, "keys", cut_key, NULL);
    dir_array_t da;
    get_ordered_filename_array(0, key_dir, ".*\\.md2", WD_MATCH_REGULAR_FILE, &da);
    for(int i = 0; i < da.count; i++) {
        if(restart) {
            if(chmod(da.items[i], 0) < 0) {
                printf("%s  FAIL: cannot damage %s%s\n", On_Red BWhite, da.items[i], Color_Off);
            }
        } else if(truncate(da.items[i], 0) < 0) {
            printf("%s  FAIL: cannot cut %s%s\n", On_Red BWhite, da.items[i], Color_Off);
        }
    }
    if(da.count == 0) {
        printf("%s  FAIL: no md2 under %s%s\n", On_Red BWhite, key_dir, Color_Off);
    }
    dir_array_free(&da);

    if(restart) {
        tranger = tranger2_startup(0, json_pack("{s:s, s:s, s:b, s:i}",
            "path", path_root, "database", db, "master", 1,
            "on_critical_error", LOG_OPT_TRACE_STACK), 0);
    }
    treedb_open_db(tranger, TREEDB_NAME, legalstring2json(schema_sample, TRUE), 0);
    return tranger;
}

PRIVATE json_t *reopen_with_a_key_cut(
    const char *path_root,
    const char *db,
    const char *item,
    const char *png,
    size_t png_len,
    const char *cut_topic,
    const char *cut_key
)
{
    return reopen_with_a_key_cut2(path_root, db, item, png, png_len, cut_topic, cut_key, FALSE);
}

/***************************************************************************
 *  23. The gc does not take an asset linked by a node that did not load
 *
 *  The live links are the hooks in memory, and a node whose key did not
 *  load links its asset from disk all the same: the asset read as linked
 *  by nobody, and the gc took it.
 ***************************************************************************/
PRIVATE int test_gc_with_a_node_that_did_not_load(const char *path_root)
{
    int result = 0;
    const char *test = "23. the gc does not take an asset linked by a node that did not load";

    set_expected_results(test, NULL, NULL, NULL, 0);
    json_t *tranger = reopen_with_a_key_cut(
        path_root, "tr_files_gc_node_not_loaded", "item-23", PNG_B, sizeof(PNG_B)-1, "items", "item-23"
    );
    discard_expected_results();    // the setup logs, and the load of item-23, are case 1 of tr_treedb_load_failed

    char id_b[SHA256_HEX_LEN + 1];
    snprintf(id_b, sizeof(id_b), "%s", sha(PNG_B, sizeof(PNG_B)-1));

    set_expected_results_unordered(test,
        json_pack("[{s:s},{s:s}]",
            "msg", "a topic that links assets did not load whole",
            "msg", "gc refused: a topic that links assets did not load whole, the live links are unknown (see the log)"
        ),
        NULL, NULL, 1
    );
    json_t *would = treedb_gc_files(tranger, TREEDB_NAME, TRUE);
    if(would) {
        printf("%s  FAIL: the gc answered a list (%s B) with a node that did not load%s\n",
            On_Red BWhite, json_str_in_list(0, would, id_b, 0)? "WITH": "without", Color_Off);
        result += -1;
    }
    JSON_DECREF(would)
    json_t *taken = treedb_gc_files(tranger, TREEDB_NAME, FALSE);
    if(taken) {
        printf("%s  FAIL: the gc took something with a node that did not load%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    JSON_DECREF(taken)
    if(!treedb_get_node(tranger, TREEDB_NAME, TREEDB_ASSETS_TOPIC, id_b) ||
            !blob_exists(tranger, id_b, "image/png")) {
        printf("%s  FAIL: the asset B of item-23 is gone%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    result += test_json(NULL);

    set_expected_results(test, NULL, NULL, NULL, 0);
    treedb_close_db(tranger, TREEDB_NAME);
    tranger2_shutdown(tranger);
    result += test_json(NULL);    // a close and a shutdown log nothing
    return result;
}

/***************************************************************************
 *  24. The sweep does not take the bytes of an asset row that did not load
 *
 *  sweep_orphan_blobs() counts as named what the __assets__ rows in memory
 *  name: the bytes of a row that did not load read as bytes no row names.
 ***************************************************************************/
PRIVATE int test_sweep_with_a_row_that_did_not_load(const char *path_root)
{
    int result = 0;
    const char *test = "24. the sweep does not take the bytes of an asset row that did not load";

    char id_c[SHA256_HEX_LEN + 1];
    snprintf(id_c, sizeof(id_c), "%s", sha(PNG_C, sizeof(PNG_C)-1));

    set_expected_results(test, NULL, NULL, NULL, 0);
    json_t *tranger = reopen_with_a_key_cut(
        path_root, "tr_files_sweep_row_not_loaded", "item-24", PNG_C, sizeof(PNG_C)-1,
        TREEDB_ASSETS_TOPIC, id_c
    );
    discard_expected_results();    // the setup logs, and the load of the row, are case 1 of tr_treedb_load_failed

    set_expected_results_unordered(test,
        json_pack("[{s:s},{s:s},{s:s}]",
            "msg", "a topic that links assets did not load whole",
            "msg", "gc refused: a topic that links assets did not load whole, the live links are unknown (see the log)",
            "msg", "gc: the blobs are not swept, __assets__ did not load whole"
        ),
        NULL, NULL, 1
    );
    json_t *taken = treedb_gc_files(tranger, TREEDB_NAME, FALSE);
    if(taken) {
        printf("%s  FAIL: the gc answered a list (%s C) with a row that did not load%s\n",
            On_Red BWhite, json_str_in_list(0, taken, id_c, 0)? "WITH": "without", Color_Off);
        result += -1;
    }
    JSON_DECREF(taken)
    json_t *report = treedb_gc_files2(tranger, TREEDB_NAME, FALSE);
    if(!report || !kw_get_str(0, report, "blobs_refused", 0, 0) ||
            json_array_size(kw_get_list(0, report, "blobs", 0, 0)) != 0) {
        printf("%s  FAIL: gc_files2 does not report the sweep refused%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    JSON_DECREF(report)
    if(!blob_exists(tranger, id_c, "image/png")) {
        printf("%s  FAIL: the bytes of C are gone: their row did not load%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    result += test_json(NULL);

    set_expected_results(test, NULL, NULL, NULL, 0);
    treedb_close_db(tranger, TREEDB_NAME);
    tranger2_shutdown(tranger);
    result += test_json(NULL);    // a close and a shutdown log nothing
    return result;
}

/***************************************************************************
 *  25, 26. The same two, with the key damaged while the tranger is DOWN
 *
 *  The cache build of 7.25.4 dropped a md2 it could not count: the key read
 *  as empty, nothing failed, and the gc took the asset of a node that
 *  exists on disk.
 ***************************************************************************/
PRIVATE int test_gc_after_a_restart(const char *path_root)
{
    int result = 0;
    const char *test = "25. after a restart: the gc does not take an asset linked by a node that did not load";
    if(geteuid() == 0) {
        printf("25, 26: SKIPPED, running as root: a file of mode 000 is still read\n");
        return 0;
    }

    char id_b[SHA256_HEX_LEN + 1];
    snprintf(id_b, sizeof(id_b), "%s", sha(PNG_B, sizeof(PNG_B)-1));

    set_expected_results(test, NULL, NULL, NULL, 0);
    json_t *tranger = reopen_with_a_key_cut2(
        path_root, "tr_files_gc_restart_node", "item-25", PNG_B, sizeof(PNG_B)-1,
        "items", "item-25", TRUE
    );
    discard_expected_results();    // the load of item-25 is case 5 of tr_treedb_load_failed

    set_expected_results_unordered(test,
        json_pack("[{s:s},{s:s}]",
            "msg", "a topic that links assets did not load whole",
            "msg", "gc refused: a topic that links assets did not load whole, the live links are unknown (see the log)"
        ),
        NULL, NULL, 1
    );
    json_t *would = treedb_gc_files(tranger, TREEDB_NAME, TRUE);
    if(would) {
        printf("%s  FAIL: the gc answered a list (%s B) with a node that did not load%s\n",
            On_Red BWhite, json_str_in_list(0, would, id_b, 0)? "WITH": "without", Color_Off);
        result += -1;
    }
    JSON_DECREF(would)
    json_t *taken = treedb_gc_files(tranger, TREEDB_NAME, FALSE);
    if(taken) {
        printf("%s  FAIL: the gc took something with a node that did not load%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    JSON_DECREF(taken)
    if(!treedb_get_node(tranger, TREEDB_NAME, TREEDB_ASSETS_TOPIC, id_b) ||
            !blob_exists(tranger, id_b, "image/png")) {
        printf("%s  FAIL: the asset B of item-25 is gone%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    result += test_json(NULL);

    set_expected_results(test, NULL, NULL, NULL, 0);
    treedb_close_db(tranger, TREEDB_NAME);
    tranger2_shutdown(tranger);
    result += test_json(NULL);    // a close and a shutdown log nothing

    test = "26. after a restart: the sweep does not take the bytes of an asset row that did not load";
    char id_c[SHA256_HEX_LEN + 1];
    snprintf(id_c, sizeof(id_c), "%s", sha(PNG_C, sizeof(PNG_C)-1));

    set_expected_results(test, NULL, NULL, NULL, 0);
    tranger = reopen_with_a_key_cut2(
        path_root, "tr_files_gc_restart_row", "item-26", PNG_C, sizeof(PNG_C)-1,
        TREEDB_ASSETS_TOPIC, id_c, TRUE
    );
    discard_expected_results();    // the setup logs, and the load of the cut row, are not what is tested

    set_expected_results_unordered(test,
        json_pack("[{s:s},{s:s},{s:s}]",
            "msg", "a topic that links assets did not load whole",
            "msg", "gc refused: a topic that links assets did not load whole, the live links are unknown (see the log)",
            "msg", "gc: the blobs are not swept, __assets__ did not load whole"
        ),
        NULL, NULL, 1
    );
    taken = treedb_gc_files(tranger, TREEDB_NAME, FALSE);
    if(taken) {
        printf("%s  FAIL: the gc answered a list (%s C) with a row that did not load%s\n",
            On_Red BWhite, json_str_in_list(0, taken, id_c, 0)? "WITH": "without", Color_Off);
        result += -1;
    }
    JSON_DECREF(taken)
    json_t *report = treedb_gc_files2(tranger, TREEDB_NAME, FALSE);
    if(!report || !kw_get_str(0, report, "blobs_refused", 0, 0) ||
            json_array_size(kw_get_list(0, report, "blobs", 0, 0)) != 0) {
        printf("%s  FAIL: gc_files2 does not report the sweep refused%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    JSON_DECREF(report)
    if(!blob_exists(tranger, id_c, "image/png")) {
        printf("%s  FAIL: the bytes of C are gone: their row did not load%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    result += test_json(NULL);

    set_expected_results(test, NULL, NULL, NULL, 0);
    treedb_close_db(tranger, TREEDB_NAME);
    tranger2_shutdown(tranger);
    result += test_json(NULL);    // a close and a shutdown log nothing
    return result;
}

/***************************************************************************
 *  27. The gc refuses while a snap is ACTIVE
 *
 *  With a snap active the nodes in memory are the snap's photo: a node
 *  written after the snap is not there, and the asset it links read as
 *  linked by nobody. The gc took it -- the row and the bytes of a live
 *  node on disk (7.18.1 to 7.25.4). So did the delete of the asset.
 ***************************************************************************/
PRIVATE int test_gc_refuses_with_a_snap_active(const char *path_root)
{
    int result = 0;
    const char *test = "27. the gc refuses while a snap is active";
    const char *DB = "tr_files_gc_snap_active";
    char path_db[PATH_MAX];
    build_path(path_db, sizeof(path_db), path_root, DB, NULL);
    rmrdir(path_db);

    set_expected_results(test, NULL, NULL, NULL, 0);
    json_t *tranger = tranger2_startup(0, json_pack("{s:s, s:s, s:b, s:i}",
        "path", path_root, "database", DB, "master", 1,
        "on_critical_error", LOG_OPT_TRACE_STACK), 0);
    helper_quote2doublequote(schema_sample);
    treedb_open_db(tranger, TREEDB_NAME, legalstring2json(schema_sample, TRUE), 0);

    char id_b[SHA256_HEX_LEN + 1];
    snprintf(id_b, sizeof(id_b), "%s", sha(PNG_B, sizeof(PNG_B)-1));

    /*  item-27a links A, snap s1, item-27b links B AFTER it; s1 activated  */
    int ret = create_item_with_image(tranger, "item-27a", PNG_A, sizeof(PNG_A)-1, "image/png", 0)? 0: -1;
    ret += treedb_shoot_snap(tranger, TREEDB_NAME, "s1", "A only");
    ret += create_item_with_image(tranger, "item-27b", PNG_B, sizeof(PNG_B)-1, "image/png", 0)? 0: -1;
    ret += treedb_activate_snap(tranger, TREEDB_NAME, "s1") > 0? 0: -1;
    treedb_close_db(tranger, TREEDB_NAME);
    treedb_open_db(tranger, TREEDB_NAME, legalstring2json(schema_sample, TRUE), 0);
    if(ret < 0 || current_snap_tag(tranger, TREEDB_NAME) == 0) {
        printf("%s  FAIL: cannot set up the active snap%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    discard_expected_results();    // the setup logs are the other cases'

    set_expected_results_unordered(test,
        json_pack("[{s:s},{s:s}]",
            "msg", "gc refused: a snap is active, the nodes in memory are its photo and not the live links "
                   "(deactivate it first)",
            "msg", "cannot delete asset, a snap is active, the nodes in memory are its photo and not the live links "
                   "(deactivate it first)"
        ),
        NULL, NULL, 1
    );
    json_t *would = treedb_gc_files(tranger, TREEDB_NAME, TRUE);
    if(would) {
        printf("%s  FAIL: the dry run answered a list (%s B) with a snap active%s\n",
            On_Red BWhite, json_str_in_list(0, would, id_b, 0)? "WITH": "without", Color_Off);
        result += -1;
    }
    JSON_DECREF(would)
    json_t *taken = treedb_gc_files(tranger, TREEDB_NAME, FALSE);
    if(taken) {
        printf("%s  FAIL: the gc took %s with a snap active%s\n",
            On_Red BWhite, json_str_in_list(0, taken, id_b, 0)? "B": "something", Color_Off);
        result += -1;
    }
    JSON_DECREF(taken)
    json_t *report = treedb_gc_files2(tranger, TREEDB_NAME, FALSE);
    if(!report || !strstr(kw_get_str(0, report, "refused", "", 0), "a snap is active") ||
            json_array_size(kw_get_list(0, report, "assets", 0, 0)) != 0 ||
            json_array_size(kw_get_list(0, report, "blobs", 0, 0)) != 0) {
        printf("%s  FAIL: gc_files2 with a snap active does not report the refusal alone%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    JSON_DECREF(report)
    /*  and so does the delete of ONE asset: item-27b, that links B, is not
     *  in memory (up to 7.44.5 it went, row and bytes)  */
    json_t *asset_b = treedb_get_node(tranger, TREEDB_NAME, TREEDB_ASSETS_TOPIC, id_b);
    if(!asset_b || treedb_delete_node(tranger, asset_b, json_pack("{s:b, s:b}",
            "force", 1, "ignore_snaps", 1))==0) {
        printf("%s  FAIL: the asset B was deleted with a snap active%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    if(!treedb_get_node(tranger, TREEDB_NAME, TREEDB_ASSETS_TOPIC, id_b) ||
            !blob_exists(tranger, id_b, "image/png")) {
        printf("%s  FAIL: the asset B of the live item-27b is gone%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    result += test_json(NULL);

    /*  Deactivated: item-27b is back, and its asset with it  */
    set_expected_results(test, NULL, NULL, NULL, 0);
    treedb_activate_snap(tranger, TREEDB_NAME, "__clear__");
    treedb_close_db(tranger, TREEDB_NAME);
    treedb_open_db(tranger, TREEDB_NAME, legalstring2json(schema_sample, TRUE), 0);
    result += test_json(NULL);    // the deactivation and the open log nothing
    set_expected_results(test, NULL, NULL, NULL, 1);
    json_t *dev_b = treedb_get_node(tranger, TREEDB_NAME, "items", "item-27b");
    if(!dev_b || strcmp(fkey_id(dev_b, "image"), id_b) != 0 ||
            !treedb_get_node(tranger, TREEDB_NAME, TREEDB_ASSETS_TOPIC, id_b)) {
        printf("%s  FAIL: after the deactivation item-27b does not link its asset B%s\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    result += test_json(NULL);

    set_expected_results(test, NULL, NULL, NULL, 0);
    treedb_close_db(tranger, TREEDB_NAME);
    tranger2_shutdown(tranger);
    result += test_json(NULL);    // a close and a shutdown log nothing
    return result;
}

/***************************************************************************
 *  28. A topic with files that is not open
 *
 *  A topic made at run time (treedb_create_topic()) is in no schema: after
 *  a restart nobody opens it. Its record is in the store and links its
 *  asset, but not in memory. The gc took the bytes, and so did a delete.
 ***************************************************************************/
PRIVATE int test_topic_with_files_not_open(const char *path_root)
{
    int result = 0;
    const char *test = "28. a topic with files that is not open";
    const char *DB = "tr_files_topic_not_open";
    char path_db[PATH_MAX];
    build_path(path_db, sizeof(path_db), path_root, DB, NULL);
    rmrdir(path_db);

    set_expected_results(test, NULL, NULL, NULL, 0);
    json_t *tranger = tranger2_startup(0, json_pack("{s:s, s:s, s:b, s:i}",
        "path", path_root, "database", DB, "master", 1,
        "on_critical_error", LOG_OPT_TRACE_STACK), 0);
    helper_quote2doublequote(schema_sample);
    treedb_open_db(tranger, TREEDB_NAME, legalstring2json(schema_sample, TRUE), 0);

    char id_b[SHA256_HEX_LEN + 1];
    snprintf(id_b, sizeof(id_b), "%s", sha(PNG_B, sizeof(PNG_B)-1));

    json_t *cols = json_pack("{s:{s:s, s:s, s:s, s:[s,s]}, s:{s:s, s:s, s:s, s:[s,s,s]}}",
        "id", "id", "id", "header", "Id", "type", "string", "flag", "persistent", "required",
        "scan", "id", "scan", "header", "Scan", "type", "string", "flag", "fkey", "file", "writable"
    );
    const char *col_name; json_t *col;
    json_object_foreach(cols, col_name, col) {
        json_object_set_new(col, "fillspace", json_integer(10));
    }
    int ret = treedb_create_topic(tranger, TREEDB_NAME, "scans", 1, "", 0, cols, 0, FALSE, FALSE)? 0: -1;
    json_t *scan = ret<0? 0: treedb_create_node(tranger, TREEDB_NAME, "scans",
        json_pack("{s:s, s:s, s:{s:{s:o, s:s, s:s}}}",
            "id", "scan-28",
            "scan", "",
            "__files__", "scan",
                "content64", b64(PNG_B, sizeof(PNG_B)-1),
                "original_name", "scan-28.png",
                "content_type", "image/png"
        )
    );
    if(!scan) {
        printf("%s  FAIL: cannot make the topic at run time%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    treedb_close_db(tranger, TREEDB_NAME);
    treedb_open_db(tranger, TREEDB_NAME, legalstring2json(schema_sample, TRUE), 0);
    discard_expected_results();    // the setup logs are the other cases'

    set_expected_results(test,
        json_pack("[{s:s},{s:s},{s:s},{s:s}]",
            "msg", "a topic with files is open in no treedb: the assets that its records link are unknown",
            "msg", "gc refused: " NOT_OPEN,
            "msg", "a topic with files is open in no treedb: the assets that its records link are unknown",
            "msg", "cannot delete asset, " NOT_OPEN
        ),
        NULL, NULL, 1
    );
    json_t *taken = treedb_gc_files(tranger, TREEDB_NAME, FALSE);
    if(taken) {
        printf("%s  FAIL: the gc went on with a topic of files not open%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    JSON_DECREF(taken)
    json_t *asset_b = treedb_get_node(tranger, TREEDB_NAME, TREEDB_ASSETS_TOPIC, id_b);
    if(!asset_b || treedb_delete_node(tranger, asset_b, 0)==0) {
        printf("%s  FAIL: the asset of a topic that is not open was deleted%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    if(!blob_exists(tranger, id_b, "image/png")) {
        printf("%s  FAIL: the bytes that scan-28 links are gone%s\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    result += test_json(NULL);

    set_expected_results(test, NULL, NULL, NULL, 0);
    treedb_close_db(tranger, TREEDB_NAME);
    tranger2_shutdown(tranger);
    result += test_json(NULL);    // a close and a shutdown log nothing
    return result;
}

PRIVATE int do_test(void)
{
    int result = 0;

    char path_root[PATH_MAX];
    const char *home = getenv("HOME");
    build_path(path_root, sizeof(path_root), home, "tests_yuneta", NULL);
    mkrdir(path_root, 02770);

    build_path(path_database, sizeof(path_database), path_root, DATABASE, NULL);
    rmrdir(path_database);

    json_t *tranger = 0;
    {
        const char *test = "create tranger";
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

    {
        const char *test = "open treedb";
        /*  __snaps__ + __graphs__ + items + sites + __assets__ + __icons__ = 6 topics */
        /*  `sites.map` is left WITHOUT `writable` on purpose: a `file`
         *  column nobody can fill is drawn like a full one and cannot be
         *  used, so the open says so. The two of `items` do carry it,
         *  which is the ordinary case.  */
        set_expected_results(
            test,
            json_pack("[{s:s},{s:s},{s:s},{s:s},{s:s},{s:s},{s:s}]",
                "msg", "Creating topic",
                "msg", "Creating topic",
                "msg", "Creating topic",
                "msg", "Creating topic",
                "msg", "Creating topic",
                /*  Fired by the hook pass that closes the creation of
                 *  __assets__, so it comes before __icons__  */
                "msg", "a 'file' column without 'writable' cannot be filled by a person",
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
        if(!treedb_open_db(tranger, TREEDB_NAME, jn_schema, 0)) {
            result += -1;
        }
        result += test_json(NULL);
    }

    result += test_bytes_not_in_record(tranger);
    result += test_id_is_the_hash(tranger);
    result += test_ceiling_before_decode(tranger);
    result += test_manifest_of_wrong_types(tranger);
    result += test_id_too_long_stores_nothing(tranger);
    result += test_type_from_bytes(tranger);
    result += test_derived_hooks_persist_nothing(tranger);
    result += test_one_kw_two_files(tranger);
    result += test_write_path_links(tranger);
    result += test_one_asset_one_blob(tranger);
    result += test_row_without_its_bytes(tranger);
    result += test_gc_three_ways(tranger);
    /*  after the gc: it leaves an orphan of its own, and case 6 counts  */
    result += test_hooks_follow_the_schema(tranger);
    result += test_two_treedbs_one_tranger(tranger);
    result += test_closed_treedb_of_the_tranger(tranger);
    result += test_gc_holds_what_a_snap_would_load(tranger);
    result += test_file_col_names_its_own_hook(tranger);
    result += test_nul_in_a_file_ref(tranger);
    result += test_second_arrival_keeps_the_name(tranger);
    result += test_same_name_appends_nothing(tranger);
    result += test_refused_create_stores_nothing(tranger);
    result += test_gc_takes_orphan_blobs(tranger);
    result += test_now_is_stamped_on_update(tranger);
    result += test_failed_autolink_tells_the_asset_write(tranger);
    /*  last: it leaves nodes and blobs that the gc cases would count  */
    result += test_archives_only_where_named(tranger);

    {
        const char *test = "close and shutdown";
        set_expected_results(test, NULL, NULL, NULL, 1);
        treedb_close_db(tranger, TREEDB_NAME);
        tranger2_shutdown(tranger);
        result += test_json(NULL);
    }

    result += test_replica_writes_nothing(path_root);
    result += test_replica_before_its_master_has_icons(path_root);
    result += test_gc_guard_that_cannot_read_refuses(path_root);
    result += test_gc_guard_reads_a_partial_walk(path_root);
    result += test_gc_with_a_node_that_did_not_load(path_root);
    result += test_sweep_with_a_row_that_did_not_load(path_root);
    result += test_gc_after_a_restart(path_root);
    result += test_gc_refuses_with_a_snap_active(path_root);
    result += test_topic_with_files_not_open(path_root);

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
        printf("%sTEST FAILED%s\n", On_Red BWhite, Color_Off);
    } else {
        printf("%sTEST PASSED%s\n", On_Green BWhite, Color_Off);
    }
    return test_exit_code(result);
}

/***************************************************************************
 *      Signal handlers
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

PRIVATE void yuno_catch_signals(void)
{
    struct sigaction sigIntHandler;

    signal(SIGPIPE, SIG_IGN);

    sigIntHandler.sa_handler = quit_sighandler;
    sigemptyset(&sigIntHandler.sa_mask);
    sigIntHandler.sa_flags = SA_RESTART;
    sigaction(SIGTERM, &sigIntHandler, NULL);
    sigaction(SIGINT, &sigIntHandler, NULL);
    sigaction(SIGQUIT, &sigIntHandler, NULL);
}
