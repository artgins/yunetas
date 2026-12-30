/****************************************************************************
 *          test_attr_types.c
 *
 *          A value written to an attribute of a gclass (gobj_create() from
 *          the config, gobj_write_attr()) is read as its declared type by
 *          the grammar of the command parser (command_parameter_from_json()):
 *          - a json STRING given to a DTP_BOOLEAN, DTP_INTEGER, DTP_REAL,
 *            DTP_LIST or DTP_DICT is read from its text: true/false,
 *            yes/no, on/off or an integer for a boolean, a JSON integer, a
 *            JSON number, the json of a list or of a dict;
 *          - a number or a boolean as the exact type: an integer to a real
 *            is its real, a boolean to an integer 1 or 0, 2.0 to an integer
 *            2;
 *          - what does not read as the type (12abc, 2.7 to an integer, an
 *            object to an integer, nan, maybe, a dict to a list, an empty
 *            text, a null) is refused with an ERROR that names the
 *            attribute, its type and why, the value masked and capped (a
 *            SDF_SECRET one never shown), and the attribute keeps its value.
 *          And the table of what a value given as json becomes, which
 *          gobj-js reads too (kernel/js/gobj-js/tests/fixtures/
 *          attr_types_parity.json): C and JS read an attribute value the
 *          same way. The table is read from the source tree this test was
 *          built from (ATTR_TYPES_PARITY_TABLE, set by its CMakeLists.txt),
 *          not from wherever YUNETAS_BASE points. A tree without the
 *          gobj-js submodule (a tarball of yunetas alone) has no table: the
 *          other checks run, and then the test exits SKIP_RETURN_CODE (77),
 *          which ctest reports as Skipped, not as Passed.
 *          A null given to a DTP_STRING is "", the convention of the
 *          default of a string attr and of empty_string() (and of gobj-js):
 *          it was the text "null", which empty_string() reads as a value.
 *          A DEFAULT is read by the same grammar (set_default()): one that
 *          does not read ("1e999" or "nan" to a real, "5 " or "0660" to an
 *          integer, " 1" to a boolean) is the zero of its type, with an
 *          ERROR, and "yes" is true.
 *          Up to 7.26.9 a string was read from its JSON dump, quotes
 *          included: "42" was 0, "true" false, "2.5" 0.0, and a list or a
 *          dict given as text was always refused; an integer to a real, a
 *          boolean to an integer, were refused.
 *          Last, WHO holds an attribute read or written by name
 *          (check_owner_of_attr()): the first gobj of the chain of bottoms
 *          whose gclass declares it, so the attribute of a gobj hides the
 *          one its bottom has under the same name, one only the bottom
 *          declares is read and written there, a name nobody declares is 0
 *          with a WARNING, and mt_reading() answers before the stored
 *          value, also when it writes the attribute it is asked for. The
 *          command view-attrs answers what mt_reading() says, for one
 *          attribute as for all of them: up to 7.44.5, with `attribute` it
 *          answered the stored value (a counter kept in priv was always 0).
 *          What mt_reading() answers is read as the type of the attribute:
 *          an integer read with gobj_read_str_attr() is NULL (up to 7.44.5
 *          the number, as an address). And a filter of the traces of a
 *          gclass takes only an attribute of type string, added or loaded
 *          (check_trace_filter()): a counter of mt_reading() in a filter was
 *          a SIGSEGV of the yuno, at each start.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <yunetas.h>

#define APP_NAME        "test_attr_types"
#define APP_DOC         "A value written to an attribute, read as its type"

#define APP_VERSION     "1.0.0"
#define APP_SUPPORT     "<support@artgins.com>"
#define APP_DATETIME    __DATE__ " " __TIME__

#define MEM_MAX_BLOCK           0       // use default
#define MEM_MAX_SYSTEM_MEMORY   0       // use default

#define REFUSED "Attribute value of the wrong type, not written"
#define BAD_DEFAULT "default_value of the attribute does not read as its type, its zero used"
#define NOT_FOUND "GClass Attribute NOT FOUND"
#define NOT_A_FILTER "only an attribute of type string can filter the traces"

#define SKIP_RETURN_CODE        77      // the same in CMakeLists.txt

#ifndef ATTR_TYPES_PARITY_TABLE
    #error "ATTR_TYPES_PARITY_TABLE must be defined by CMakeLists.txt"
#endif

/***************************************************************
 *              Data
 ***************************************************************/
GOBJ_DEFINE_GCLASS(C_TEST_ATTR_TYPES);
GOBJ_DEFINE_GCLASS(C_TEST_BAD_DEFAULTS);
GOBJ_DEFINE_GCLASS(C_TEST_ATTR_TOP);
GOBJ_DEFINE_GCLASS(C_TEST_ATTR_BOTTOM);

typedef struct {
    hgobj   timer;
} PRIVATE_DATA;

PRIVATE int result = 0;
PRIVATE BOOL parity_skipped = FALSE;
PRIVATE int checks_failed = 0;
PRIVATE int secret_seen = 0;    // "hunter2" in any log line

/***************************************************************
 *              Config (single quotes -> double at runtime)
 ***************************************************************/
PRIVATE char fixed_config[]= "\
{                                                                   \n\
    'yuno': {                                                       \n\
        'yuno_role': '"APP_NAME"',                                  \n\
        'tags': ['test', 'yunetas']                                 \n\
    }                                                               \n\
}                                                                   \n\
";
PRIVATE char variable_config[]= "\
{                                                                   \n\
    'environment': {                                                \n\
        'console_log_handlers': {},                                 \n\
        'daemon_log_handlers': {}                                   \n\
    },                                                              \n\
    'yuno': {                                                       \n\
        'autoplay': true,                                           \n\
        'required_services': [],                                    \n\
        'public_services': [],                                      \n\
        'service_descriptor': {},                                   \n\
        'trace_levels': {}                                          \n\
    },                                                              \n\
    'services': [                                                   \n\
        {                                                           \n\
            'name': 'attr_types',                                   \n\
            'gclass': 'C_TEST_ATTR_TYPES',                          \n\
            'default_service': true,                                \n\
            'autostart': true,                                      \n\
            'autoplay': true,                                       \n\
            'kw': {                                                 \n\
                'cfg_flag': 'yes',                                  \n\
                'cfg_count': '42',                                  \n\
                'cfg_ratio': '2.5',                                 \n\
                'cfg_items': '[1, 2]',                              \n\
                'cfg_settings': '{\\'a\\': 1}',                     \n\
                'cfg_bad': '12abc',                                 \n\
                'cfg_name': null                                    \n\
            }                                                       \n\
        }                                                           \n\
    ]                                                               \n\
}                                                                   \n\
";

/***************************************************************
 *              Checks
 ***************************************************************/
PRIVATE void check(BOOL ok, const char *name)
{
    if(ok) {
        printf("ok   %s\n", name);
    } else {
        printf("FAIL %s\n", name);
        checks_failed++;
    }
}

PRIVATE void check_json(hgobj gobj, const char *attr, const char *expected, const char *name)
{
    json_t *jn_expected = anystring2json(expected, strlen(expected), TRUE);
    json_t *jn_got = gobj_read_attr(gobj, attr, 0);
    BOOL ok = jn_expected && jn_got && json_equal(jn_got, jn_expected) &&
        json_typeof(jn_got) == json_typeof(jn_expected);
    check(ok, name);
    if(!ok) {
        char *s = json2uglystr(jn_got);
        printf("     %s is %s, expected %s\n", attr, s? s : "NULL", expected);
        GBMEM_FREE(s)
    }
    JSON_DECREF(jn_expected)
}

/*
 *  A write that must be refused: -1, and the attribute as it was
 */
PRIVATE void check_refused(hgobj gobj, const char *attr, json_t *value, const char *name)
{
    json_t *jn_before = json_deep_copy(gobj_read_attr(gobj, attr, 0));
    int ret = gobj_write_attr(gobj, attr, value, gobj);
    json_t *jn_after = gobj_read_attr(gobj, attr, 0);
    check(ret < 0 && json_equal(jn_before, jn_after), name);
    JSON_DECREF(jn_before)
}

PRIVATE void check_written(hgobj gobj, const char *attr, json_t *value, const char *expected, const char *name)
{
    int ret = gobj_write_attr(gobj, attr, value, gobj);
    if(ret < 0) {
        check(FALSE, name);
        printf("     gobj_write_attr() answered %d\n", ret);
        return;
    }
    check_json(gobj, attr, expected, name);
}

/*
 *  The table of what a value given as json becomes for each type, the
 *  same in C and in JS: gobj-js reads it in tests/attr_types.test.js
 */
PRIVATE void check_parity_table(void)
{
    const char *path = ATTR_TYPES_PARITY_TABLE;
    if(access(path, F_OK) != 0 && errno == ENOENT) {
        /*
         *  The table lives in the gobj-js submodule: a source tree without
         *  it (a tarball of yunetas alone) cannot compare C with JS
         */
        printf("SKIP the parity table of gobj-js: %s not found (the kernel/js/gobj-js submodule is not checked out)\n", path);
        parity_skipped = TRUE;
        return;
    }
    json_error_t error;
    json_t *jn_table = json_load_file(path, JSON_ALLOW_NUL, &error);
    json_t *jn_cases = json_object_get(jn_table, "cases");
    if(!json_is_array(jn_cases) || json_array_size(jn_cases) == 0) {
        check(FALSE, "the parity table of gobj-js is read");
        printf("     %s: %s\n", path, error.text);
        JSON_DECREF(jn_table)
        return;
    }

    static const struct {
        const char *name;
        data_type_t type;
    } types[] = {
        {"boolean", DTP_BOOLEAN},
        {"integer", DTP_INTEGER},
        {"real",    DTP_REAL},
        {"list",    DTP_LIST},
        {"dict",    DTP_DICT},
        {"json",    DTP_JSON},
        {0, 0}
    };

    int failed = 0;
    size_t idx;
    json_t *jn_case;
    json_array_foreach(jn_cases, idx, jn_case) {
        const char *type_name = json_string_value(json_object_get(jn_case, "type"));
        data_type_t type = 0;
        for(int i=0; types[i].name; i++) {
            if(type_name && strcmp(types[i].name, type_name)==0) {
                type = types[i].type;
            }
        }
        json_t *jn_value = json_object_get(jn_case, "value");
        json_t *jn_expect = json_object_get(jn_case, "expect");
        json_t *jn_refused = json_object_get(jn_case, "refused");

        const char *why = NULL;
        json_t *jn_got = type? command_parameter_from_json(type, jn_value, &why) : NULL;
        BOOL ok;
        if(jn_expect) {
            ok = jn_got && json_equal(jn_got, jn_expect) && json_typeof(jn_got) == json_typeof(jn_expect);
        } else if(json_is_null(jn_refused)) {
            ok = !jn_got && !why;
        } else {
            ok = !jn_got && why && strcmp(why, json_string_value(jn_refused))==0;
        }
        if(!ok) {
            char *v = json2uglystr(jn_value);
            char *g = jn_got? json2uglystr(jn_got) : NULL;
            printf("FAIL parity case %zu: %s given %s: got %s, refused '%s'\n",
                idx, type_name? type_name : "?", v? v : "?", g? g : "nothing", why? why : "");
            GBMEM_FREE(v)
            GBMEM_FREE(g)
            failed++;
        }
        JSON_DECREF(jn_got)
    }
    char name[128];
    snprintf(name, sizeof(name), "the parity table of gobj-js: %zu cases, %d differ",
        json_array_size(jn_cases), failed);
    check(failed == 0, name);
    JSON_DECREF(jn_table)
}

/*
 *  Defaults that do not read as their type: the zero of the type, with an
 *  ERROR each, at every instance. Up to 7.26.9 atof() made "1e999" an inf
 *  and "nan" a nan, strtoll() read "5 " as 5 and "0660" as 432, atoi() made
 *  " 1" true; "yes" was false
 */
PRIVATE void check_bad_defaults(hgobj gobj)
{
    hgobj bad = gobj_create_pure_child("bad_defaults", C_TEST_BAD_DEFAULTS, 0, gobj);
    if(!bad) {
        check(FALSE, "a gobj with bad defaults is created");
        return;
    }
    check_json(bad, "huge", "0.0", "default '1e999' to a real: 0.0, not inf");
    check_json(bad, "not_a_number", "0.0", "default 'nan' to a real: 0.0, not nan");
    check_json(bad, "trailing", "0", "default '5 ' to an integer: 0, not 5");
    check_json(bad, "octal", "0", "default '0660' to an integer: 0, not 432");
    check_json(bad, "said_yes", "true", "default 'yes' to a boolean: true");
    check_json(bad, "spaced_one", "false", "default ' 1' to a boolean: false");
    gobj_destroy(bad);
}

/*
 *  An integer attribute of `g`, read with the command view-attrs of the
 *  yuno: `one` asks for it alone, else for all the attributes
 */
PRIVATE json_int_t viewed_integer(hgobj gobj, hgobj g, const char *attr, BOOL one)
{
    json_t *kw = json_pack("{s:s}", "gobj_name", gobj_full_name(g));
    if(one) {
        json_object_set_new(kw, "attribute", json_string(attr));
    }
    json_t *resp = gobj_command(gobj_yuno(), "view-attrs", kw, gobj);
    json_t *jn_shown = json_object_get(
        kw_get_dict(gobj, resp, "data", 0, KW_REQUIRED),
        gobj_short_name(g)
    );
    json_int_t value = json_integer_value(one? jn_shown : json_object_get(jn_shown, attr));
    JSON_DECREF(resp)
    return value;
}

/*
 *  Who holds an attribute: the first gobj of the chain of bottoms whose
 *  gclass declares it
 */
/*
 *  A filter of the traces of a gclass compares an attribute as a string:
 *  one of another type is refused when it is added (an ERROR) and dropped
 *  when it is loaded (an ERROR each; a filter saved by an earlier version)
 */
PRIVATE void check_trace_filter(hgobj top)
{
    hgclass gclass = gclass_find_by_name(C_TEST_ATTR_TOP);

    check(gobj_add_trace_filter(gclass, "live", "99") < 0 &&
        gobj_get_trace_filter(gclass) == NULL,
        "trace filter: an attribute that is not a string is refused");
    check(gobj_load_trace_filter(gclass, json_pack("{s:[s], s:[s], s:s}",
            "live", "99", "nobody", "x", "renewed", "no list")) < 0 &&
        gobj_get_trace_filter(gclass) == NULL,
        "trace filter: a saved one with nothing good in it is no filter");
    check(gobj_load_trace_filter(gclass, json_pack("{s:[s], s:[s]}",
            "live", "99", "renewed", "new text")) < 0 &&
        json_object_size(gobj_get_trace_filter(gclass)) == 1,
        "trace filter: a saved one keeps what can filter");

    gobj_set_gclass_trace(gclass, "machine", TRUE);
    check((gobj_trace_level(top) & TRACE_MACHINE) != 0,
        "trace filter: a gobj whose attribute has the value is traced");
    gobj_remove_trace_filter(gclass, "renewed", NULL);
    gobj_add_trace_filter(gclass, "renewed", "another text");
    check((gobj_trace_level(top) & TRACE_MACHINE) == 0,
        "trace filter: one whose attribute has another value is not");
    gobj_remove_trace_filter(gclass, NULL, NULL);
    gobj_set_gclass_trace(gclass, "machine", FALSE);
}

PRIVATE void check_owner_of_attr(hgobj gobj)
{
    hgobj top = gobj_create_pure_child("top", C_TEST_ATTR_TOP, 0, gobj);
    hgobj bottom = gobj_create_pure_child("bottom", C_TEST_ATTR_BOTTOM, 0, gobj);
    if(!top || !bottom) {
        check(FALSE, "a gobj and its bottom are created");
        return;
    }
    gobj_set_bottom_gobj(top, bottom);

    check(gobj_read_integer_attr(top, "count") == 5, "its own attribute hides the bottom's");
    check(gobj_read_integer_attr(bottom, "count") == 9, "the bottom's of that name is another");
    check(gobj_read_integer_attr(top, "deep") == 3, "an attribute of the bottom is read through");
    check(strcmp(gobj_read_str_attr(top, "label"), "bottom") == 0, "a string of the bottom too");
    check(json_integer_value(gobj_read_attr(top, "deep", 0)) == 3, "and with gobj_read_attr()");
    check(!gobj_has_attr(top, "deep") && gobj_has_bottom_attr(top, "deep"),
        "it is the bottom's, not its own");

    check(gobj_write_integer_attr(top, "deep", 4) == 0 &&
        gobj_read_integer_attr(bottom, "deep") == 4 &&
        gobj_read_integer_attr(top, "deep") == 4,
        "written through, it is written in the bottom");
    check(gobj_write_integer_attr(top, "count", 6) == 0 &&
        gobj_read_integer_attr(top, "count") == 6 &&
        gobj_read_integer_attr(bottom, "count") == 9,
        "its own attribute written, the bottom's of that name stays");

    check(gobj_read_integer_attr(top, "live") == 99 &&
        json_integer_value(gobj_read_attr(top, "live", 0)) == 0,
        "mt_reading() answers before the stored value");
    check(gobj_read_integer_attr(top, "refreshed") == 7 &&
        gobj_read_integer_attr(top, "refreshed") == 7,
        "mt_reading() writes the attribute it is asked for: the new value is read");
    check(strcmp(gobj_read_str_attr(top, "renewed"), "new text") == 0,
        "and so a string, the old one freed");
    check(viewed_integer(gobj, top, "live", TRUE) == 99,
        "view-attrs of one attribute answers what mt_reading() says");
    check(viewed_integer(gobj, top, "live", FALSE) == 99,
        "and view-attrs of all of them too");
    check(viewed_integer(gobj, bottom, "count", TRUE) == 9,
        "view-attrs of one attribute with no mt_reading() answers the stored value");

    /*
     *  What mt_reading() answers is read as the type of the attribute: a
     *  counter read as a string was an address
     */
    check(gobj_read_str_attr(top, "live") == NULL,
        "an integer answered by mt_reading() read as a string is NULL");
    check(json_is_integer(gobj_read_attr(top, "live", 0)) &&
        gobj_read_json_attr(top, "live") == gobj_read_attr(top, "live", 0),
        "and read as a json it is the stored value, as with no mt_reading()");
    check_trace_filter(top);

    /*
     *  One WARNING (the FIFO of set_expected_results())
     */
    check(gobj_read_integer_attr(top, "nobody") == 0, "an attribute nobody declares is 0");

    gobj_set_bottom_gobj(top, 0);
    gobj_destroy(top);
    gobj_destroy(bottom);
}

PRIVATE void run_checks(hgobj gobj)
{
    check_parity_table();

    /*
     *  From the config, every value given as text
     */
    check_json(gobj, "cfg_flag", "true", "config: 'yes' to a boolean is true");
    check_json(gobj, "cfg_count", "42", "config: '42' to an integer is 42");
    check_json(gobj, "cfg_ratio", "2.5", "config: '2.5' to a real is 2.5");
    check_json(gobj, "cfg_items", "[1, 2]", "config: '[1, 2]' to a list is the list");
    check_json(gobj, "cfg_settings", "{\"a\": 1}", "config: '{\"a\": 1}' to a dict is the dict");
    check_json(gobj, "cfg_bad", "3", "config: '12abc' to an integer is refused, the default stays");
    check_json(gobj, "cfg_name", "\"\"", "config: a null to a string is the empty string, not the text 'null'");

    /*
     *  Text, written
     */
    check_written(gobj, "flag", json_string("on"), "true", "'on' to a boolean is true");
    check_written(gobj, "flag", json_string("0"), "false", "'0' to a boolean is false");
    check_written(gobj, "flag", json_string("TRUE"), "true", "'TRUE' to a boolean is true");
    check_written(gobj, "count", json_string("-5"), "-5", "'-5' to an integer is -5");
    check_written(gobj, "ratio", json_string("1E3"), "1000.0", "'1E3' to a real is 1000.0");
    check_written(gobj, "items", json_string("[\"a\"]"), "[\"a\"]", "'[\"a\"]' to a list");
    check_written(gobj, "settings", json_string("{\"b\": 2}"), "{\"b\": 2}", "'{\"b\": 2}' to a dict");

    /*
     *  A number or a boolean, as the exact type
     */
    check_written(gobj, "ratio", json_integer(3), "3.0", "an integer to a real is its real");
    check_written(gobj, "count", json_true(), "1", "true to an integer is 1");
    check_written(gobj, "count", json_real(2.0), "2", "2.0 to an integer is 2");
    check_written(gobj, "flag", json_integer(0), "false", "0 to a boolean is false");
    check_written(gobj, "name", json_null(), "\"\"", "a null to a string is the empty string, as in JS");
    check_written(gobj, "name", json_integer(8080), "\"8080\"", "a number to a string is its text");

    /*
     *  Refused, the attribute as it was. Each one is an ERROR (the FIFO of
     *  set_expected_results())
     */
    check_refused(gobj, "count", json_string("12abc"), "'12abc' to an integer: refused");
    check_refused(gobj, "count", json_real(2.7), "2.7 to an integer: refused");
    check_refused(gobj, "count", json_object(), "an object to an integer: refused");
    check_refused(gobj, "ratio", json_string("nan"), "'nan' to a real: refused");
    check_refused(gobj, "flag", json_string("maybe"), "'maybe' to a boolean: refused");
    check_refused(gobj, "items", json_string("{\"a\": 1}"), "a dict as text to a list: refused");
    check_refused(gobj, "settings", json_string("[1]"), "a list as text to a dict: refused");
    check_refused(gobj, "settings", json_integer(5), "an integer to a dict: refused");
    check_refused(gobj, "count", json_string(""), "an empty text to an integer: refused");
    check_refused(gobj, "count", json_null(), "a null to an integer: refused");
    check_refused(gobj, "pin", json_string("pin-hunter2"), "a text to a secret integer: refused");
    check_refused(gobj, "settings", json_string("{\"password\": \"cut-hunter2"),
        "a dict cut short: refused");

    check_bad_defaults(gobj);
    check_owner_of_attr(gobj);

    check(secret_seen == 0, "no value of a secret in the log");
}

/***************************************************************
 *              Framework Methods
 ***************************************************************/
PRIVATE void mt_create(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->timer = gobj_create_pure_child(gobj_name(gobj), C_TIMER, 0, gobj);
}

PRIVATE int mt_start(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_start(priv->timer);
    return 0;
}

PRIVATE int mt_stop(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    clear_timeout(priv->timer);
    gobj_stop(priv->timer);
    return 0;
}

PRIVATE int mt_play(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    set_timeout(priv->timer, 10);   // the yuno dies once it is playing, not inside its play
    return 0;
}

/***************************************************************
 *              Actions
 ***************************************************************/
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    run_checks(gobj);
    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INFO,
        "msg",          "%s", checks_failed? "attr types: checks FAILED" : "attr types: checks ok",
        "failed",       "%d", checks_failed,
        NULL
    );
    set_yuno_must_die();
    KW_DECREF(kw)
    return 0;
}

/***************************************************************
 *              GClass
 ***************************************************************/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type------------name----------------flag--------------------default-description---------- */
SDATA (DTP_BOOLEAN,     "flag",             SDF_WR,                 "false", "A boolean"),
SDATA (DTP_INTEGER,     "count",            SDF_WR,                 "7",    "An integer"),
SDATA (DTP_REAL,        "ratio",            SDF_WR,                 "0.5",  "A real"),
SDATA (DTP_LIST,        "items",            SDF_WR,                 "[]",   "A list"),
SDATA (DTP_DICT,        "settings",         SDF_WR,                 "{}",   "A dict"),
SDATA (DTP_INTEGER,     "pin",              SDF_WR|SDF_SECRET,      "0",    "A secret that is a number"),
SDATA (DTP_BOOLEAN,     "cfg_flag",         SDF_RD,                 "false", "Given as text by the config"),
SDATA (DTP_INTEGER,     "cfg_count",        SDF_RD,                 "0",    "Given as text by the config"),
SDATA (DTP_REAL,        "cfg_ratio",        SDF_RD,                 "0",    "Given as text by the config"),
SDATA (DTP_LIST,        "cfg_items",        SDF_RD,                 "[]",   "Given as text by the config"),
SDATA (DTP_DICT,        "cfg_settings",     SDF_RD,                 "{}",   "Given as text by the config"),
SDATA (DTP_INTEGER,     "cfg_bad",          SDF_RD,                 "3",    "Given by the config a text that is no integer"),
SDATA (DTP_STRING,      "cfg_name",         SDF_RD,                 "x",    "Given a null by the config"),
SDATA (DTP_STRING,      "name",             SDF_WR,                 "x",    "A string"),
SDATA_END()
};

PRIVATE sdata_desc_t bad_defaults_table[] = {
/*-ATTR-type------------name----------------flag--------------------default-description---------- */
SDATA (DTP_REAL,        "huge",             SDF_RD,                 "1e999", "Out of the range of a double"),
SDATA (DTP_REAL,        "not_a_number",     SDF_RD,                 "nan",  "No JSON number"),
SDATA (DTP_INTEGER,     "trailing",         SDF_RD,                 "5 ",   "Not the whole text"),
SDATA (DTP_INTEGER,     "octal",            SDF_RD,                 "0660", "No JSON integer"),
SDATA (DTP_BOOLEAN,     "said_yes",         SDF_RD,                 "yes",  "A boolean word"),
SDATA (DTP_BOOLEAN,     "spaced_one",       SDF_RD,                 " 1",   "Not the whole text"),
SDATA_END()
};

PRIVATE int register_c_test_bad_defaults(void)
{
    static const GMETHODS gmt = {
        .mt_create = 0,
    };

    event_type_t event_types[] = {
        {0, 0}
    };

    ev_action_t st_idle[] = {
        {0, 0, 0}
    };

    states_t states[] = {
        {ST_IDLE,   st_idle},
        {0, 0}
    };

    hgclass gc = gclass_create(
        C_TEST_BAD_DEFAULTS,
        event_types,
        states,
        &gmt,
        0,                          // lmt
        bad_defaults_table,
        0,                          // priv_size
        0,                          // authz_table
        0,                          // command_table
        0,                          // s_user_trace_level
        0                           // gclass_flag
    );
    return gc ? 0 : -1;     // Error already logged
}

PRIVATE sdata_desc_t top_table[] = {
/*-ATTR-type------------name----------------flag--------------------default-description---------- */
SDATA (DTP_INTEGER,     "count",            SDF_WR,                 "5",    "Declared by the bottom too"),
SDATA (DTP_INTEGER,     "live",             SDF_RD,                 "0",    "Answered by mt_reading()"),
SDATA (DTP_INTEGER,     "refreshed",        SDF_RD,                 "1",    "Written by mt_reading()"),
SDATA (DTP_STRING,      "renewed",          SDF_RD,                 "old",  "Written by mt_reading()"),
SDATA_END()
};

PRIVATE sdata_desc_t bottom_table[] = {
/*-ATTR-type------------name----------------flag--------------------default-description---------- */
SDATA (DTP_STRING,      "label",            SDF_RD,                 "bottom", "Only the bottom's"),
SDATA (DTP_INTEGER,     "count",            SDF_WR,                 "9",    "Declared by the top too"),
SDATA (DTP_INTEGER,     "deep",             SDF_WR,                 "3",    "Only the bottom's"),
SDATA_END()
};

PRIVATE SData_Value_t mt_reading_top(hgobj gobj, const char *name)
{
    SData_Value_t v = {0,{0}};
    if(strcmp(name, "live")==0) {
        v.found = 1;
        v.v.i = 99;
    } else if(strcmp(name, "refreshed")==0) {
        gobj_write_integer_attr(gobj, "refreshed", 7);
    } else if(strcmp(name, "renewed")==0) {
        gobj_write_str_attr(gobj, "renewed", "new text");
    }
    return v;
}

PRIVATE int register_c_test_attr_owner(void)
{
    static const GMETHODS gmt_top = {
        .mt_reading = mt_reading_top,
    };
    static const GMETHODS gmt_bottom = {
        .mt_create = 0,
    };

    event_type_t event_types[] = {
        {0, 0}
    };

    ev_action_t st_idle[] = {
        {0, 0, 0}
    };

    states_t states[] = {
        {ST_IDLE,   st_idle},
        {0, 0}
    };

    hgclass gc_top = gclass_create(
        C_TEST_ATTR_TOP,
        event_types,
        states,
        &gmt_top,
        0,                          // lmt
        top_table,
        0,                          // priv_size
        0,                          // authz_table
        0,                          // command_table
        0,                          // s_user_trace_level
        0                           // gclass_flag
    );
    hgclass gc_bottom = gclass_create(
        C_TEST_ATTR_BOTTOM,
        event_types,
        states,
        &gmt_bottom,
        0,                          // lmt
        bottom_table,
        0,                          // priv_size
        0,                          // authz_table
        0,                          // command_table
        0,                          // s_user_trace_level
        0                           // gclass_flag
    );
    return (gc_top && gc_bottom) ? 0 : -1;     // Error already logged
}

PRIVATE int register_c_test_attr_types(void)
{
    static const GMETHODS gmt = {
        .mt_create = mt_create,
        .mt_start = mt_start,
        .mt_stop = mt_stop,
        .mt_play = mt_play,
    };

    event_type_t event_types[] = {
        {EV_TIMEOUT,    0},
        {0, 0}
    };

    ev_action_t st_idle[] = {
        {EV_TIMEOUT,    ac_timeout,     0},
        {0, 0, 0}
    };

    states_t states[] = {
        {ST_IDLE,   st_idle},
        {0, 0}
    };

    hgclass gc = gclass_create(
        C_TEST_ATTR_TYPES,
        event_types,
        states,
        &gmt,
        0,                          // lmt
        attrs_table,
        sizeof(PRIVATE_DATA),
        0,                          // authz_table
        0,                          // command_table
        0,                          // s_user_trace_level
        0                           // gclass_flag
    );
    return gc ? 0 : -1;     // Error already logged
}

/***************************************************************************
 *  A log handler that only looks for the secret
 ***************************************************************************/
PRIVATE int watch_secret(void *h, int priority, const char *bf, size_t len)
{
    if(strstr(bf, "hunter2")) {
        secret_seen++;
    }
    return 0;
}

PRIVATE int register_yuno_and_more(void)
{
    int ret = register_c_test_attr_types();
    ret += register_c_test_bad_defaults();
    ret += register_c_test_attr_owner();

    /*
     *  Each refusal is an ERROR naming the attribute; the value as a log
     *  may show it: a secret's never, any other masked
     */
    set_expected_results(
        APP_NAME,
        json_pack("[{s:s}, {s:s, s:s, s:s, s:s}, {s:s}, "
            "{s:s, s:s, s:s, s:s}, {s:s, s:s, s:s, s:s}, {s:s, s:s, s:s, s:s}, {s:s, s:s, s:s, s:s}, "
            "{s:s, s:s, s:s, s:s}, {s:s, s:s, s:s, s:s}, {s:s, s:s, s:s, s:s}, {s:s, s:s, s:s, s:s}, "
            "{s:s, s:s, s:s, s:s}, {s:s, s:s, s:s, s:s}, {s:s, s:s, s:s, s:s}, {s:s, s:s, s:s}, "
            "{s:s, s:s, s:s, s:s}, {s:s, s:s, s:s, s:s}, {s:s, s:s, s:s, s:s}, "
            "{s:s, s:s, s:s, s:s}, {s:s, s:s, s:s, s:s}, "
            "{s:s, s:s, s:s}, {s:s, s:s, s:s}, {s:s, s:s, s:s}, {s:s, s:s, s:s}, {s:s, s:s, s:s}, "
            "{s:s, s:s, s:s}, "
            "{s:s}, {s:s}, {s:s}, {s:s}]",
            "msg", "Starting yuno",
            "msg", REFUSED, "attr", "cfg_bad", "value", "12abc", "__priority__", "ERROR",
            "msg", "Playing yuno",
            "msg", REFUSED, "attr", "count", "value", "12abc", "__priority__", "ERROR",
            "msg", REFUSED, "attr", "count", "value", "2.7", "__priority__", "ERROR",
            "msg", REFUSED, "attr", "count", "value", "{}", "__priority__", "ERROR",
            "msg", REFUSED, "attr", "ratio", "value", "nan", "__priority__", "ERROR",
            "msg", REFUSED, "attr", "flag", "value", "maybe", "__priority__", "ERROR",
            "msg", REFUSED, "attr", "items", "value", "{\"a\": 1}", "__priority__", "ERROR",
            "msg", REFUSED, "attr", "settings", "value", "[1]", "__priority__", "ERROR",
            "msg", REFUSED, "attr", "settings", "value", "5", "__priority__", "ERROR",
            "msg", REFUSED, "attr", "count", "value", "", "__priority__", "ERROR",
            "msg", REFUSED, "attr", "count", "value", "null", "__priority__", "ERROR",
            "msg", REFUSED, "attr", "pin", "value", "********", "__priority__", "ERROR",
            "msg", REFUSED, "attr", "settings", "__priority__", "ERROR",
            "msg", BAD_DEFAULT, "attr", "huge", "value", "1e999", "__priority__", "ERROR",
            "msg", BAD_DEFAULT, "attr", "not_a_number", "value", "nan", "__priority__", "ERROR",
            "msg", BAD_DEFAULT, "attr", "trailing", "value", "5 ", "__priority__", "ERROR",
            "msg", BAD_DEFAULT, "attr", "octal", "value", "0660", "__priority__", "ERROR",
            "msg", BAD_DEFAULT, "attr", "spaced_one", "value", " 1", "__priority__", "ERROR",
            "msg", NOT_A_FILTER, "attr", "live", "__priority__", "ERROR",       // added
            "msg", NOT_A_FILTER, "attr", "live", "__priority__", "ERROR",       // loaded
            "msg", "gclass has not this attribute", "attr", "nobody", "__priority__", "ERROR",
            "msg", "the values of a trace filter must be a list", "attr", "renewed", "__priority__", "ERROR",
            "msg", NOT_A_FILTER, "attr", "live", "__priority__", "ERROR",       // loaded with a good one
            "msg", NOT_FOUND, "attr", "nobody", "__priority__", "WARNING",
            "msg", "attr types: checks ok",
            "msg", "Exit to die",
            "msg", "Pausing yuno",
            "msg", "Yuno stopped, gobj end"
        ),
        NULL,   // expected: only the logs
        NULL,   // ignore_keys
        1       // verbose
    );

    return ret;
}

PRIVATE void cleaning(void)
{
    result += test_json(NULL);
}

/***************************************************************************
 *                      Main
 ***************************************************************************/
int main(int argc, char *argv[])
{
    glog_init();
    gobj_log_add_handler("stdout", "stdout", LOG_OPT_ALL, 0);
    gobj_log_register_handler("testing", 0, capture_log_write, 0);
    gobj_log_add_handler("test_capture", "testing", LOG_OPT_UP_INFO, 0);
    gobj_log_register_handler("watch_secret", 0, watch_secret, 0);
    gobj_log_add_handler("watch_secret", "watch_secret", LOG_OPT_ALL, 0);

    unsigned long memory_check_list[] = {0, 0}; // WARNING: the list ended with 0
    set_memory_check_list(memory_check_list);

    helper_quote2doublequote(fixed_config);
    helper_quote2doublequote(variable_config);
    yuneta_setup(
        NULL,       // persistent_attrs
        NULL,       // command_parser
        NULL,       // stats_parser
        NULL,       // authz_checker
        NULL,       // authentication_parser
        MEM_MAX_BLOCK,
        MEM_MAX_SYSTEM_MEMORY
    );

    result += yuneta_entry_point(
        argc, argv,
        APP_NAME, APP_VERSION, APP_SUPPORT, APP_DOC, APP_DATETIME,
        fixed_config,
        variable_config,
        register_yuno_and_more,
        cleaning
    );

    if(get_cur_system_memory()!=0) {
        printf("%sERROR --> %s%s\n", On_Red BWhite, "system memory not free", Color_Off);
        print_track_mem();
        result += -1;
    }

    if(test_exit_code(result)<0) {
        printf("<-- %sTEST FAILED%s: %s\n", On_Red BWhite, Color_Off, APP_NAME);
        return -1;
    }
    if(parity_skipped) {
        printf("<-- SKIPPED (the parity table with gobj-js): %s\n", APP_NAME);
        return SKIP_RETURN_CODE;
    }
    return 0;
}
