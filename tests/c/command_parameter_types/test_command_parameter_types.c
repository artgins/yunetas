/****************************************************************************
 *          test_command_parameter_types.c
 *
 *          What a command parameter takes, whatever gives it: the command
 *          line (text), kw (json) or its declared default.
 *
 *          A value of another shape is refused before the handler runs: an
 *          ERROR with a stack when C code calls the command, a WARNING when
 *          a peer does (kw carries `__username__`), and the answer -1 that
 *          names the parameter. Up to 7.26.9 the value went to the handler
 *          as it came, and its kw_get_*() logged the caller's mistake as an
 *          ERROR -- or read it as something else: `"treedb_name": 5` saved
 *          every treedb, and `dry_run=yes` was atoi()'d to FALSE.
 *
 *          The rules checked, one case each:
 *            - a string, an object, an array: that shape, or refused;
 *            - an integer, a real, a boolean: a number or a boolean, never
 *              an object or an array; text read as one (a boolean as
 *              true/false, yes/no, on/off or an integer), or refused;
 *            - and the handler gets the EXACT type: a
 *              number given to a boolean is true or false, a boolean given
 *              to an integer 1 or 0, a real given to an integer that
 *              integer -- and one with decimals, or out of range, refused
 *              as the text "2.7" is; an integer given to a real a real;
 *            - a number written as text: nothing before or after it, and
 *              in its range ("nan", "inf", an overflow refused: strtoll()
 *              saturated in silence); the text of a real a
 *              decimal number (no hex) whose underflow is a number, that
 *              of an integer or a boolean an integer; of the
 *              JSON grammar, ".5", "5.", "+5" and "007" refused, and read
 *              in the "C" locale whatever LC_NUMERIC is;
 *            - a text of kw with a NUL inside refused, but for a DTP_JSON;
 *            - a parameter given in another case on the line reaches the
 *              handler under its declared name;
 *            - a REQUIRED parameter can be given as key=value on the line,
 *              as any other (up to 7.30.26 "required parameter not found",
 *              unless positional or in kw);
 *            - a DTP_JSON: anything; text that is not json is a string,
 *              unless it starts as json and breaks;
 *            - a null, or an empty text for a number, is no value: the
 *              default, or absent -- the kw's "" reached the handler
 *              before --, or "is required";
 *            - the line has the last word over a refused kw value (of a
 *              required parameter too), and the refused value does not
 *              reach the handler under the name;
 *            - extra text is not echoed when the command has a secret
 *              parameter (by SDF_SECRET or by its name only), required
 *              or optional, or is a SDF_WILD_CMD command (it can be a
 *              secret given without its key), in the answer nor in the
 *              ev_kw trace: up to 7.30.26 `login user=bob <pin>`, `opt
 *              user=bob <password>` and `wild x=login bob <password>`
 *              answered it; a command without secrets still echoes it;
 *            - an unknown option is not named (answer, traces, mask of the
 *              line) when the command has a secret parameter: a word left
 *              over that ends in '=' (base64) is read as a key, and
 *              `opt user=bob <base64>` answered "has no option '<it>'"
 *              up to 7.30.26; a command without secrets still names it;
 *              a SDF_WILD_CMD command does not name the key of a value
 *              with no closing quote;
 *            - the line of a SDF_WILD_CMD command never gives a key of the
 *              framework (`__username__`, `__operator_assertion__`,
 *              `__md_iev__`, `__md_command__`, `__temp__`, `gbuffer`): up
 *              to 7.33.0 `wild x=1 __username__=root` reached the handler
 *              with root in the place of the user c_ievent_srv stamped;
 *              any other free key with underscores (`__t__`) still passes;
 *            - a word with a '=' in the place of a required positional,
 *              which the parser refuses, is <...> in the mask of the line
 *              and the `commands` trace when the command has a secret
 *              parameter (7.30.26 showed it); with no table, a word that
 *              ends in '=' or "==", or begins with '=', is <...>;
 *            - a first word with a blank, a quote or a backslash in it is
 *              <...> in the mask (with and without a table) and the
 *              `commands` trace: `'login bob <pin>' note=x` was shown
 *              whole up to 7.30.26; `'typed'` stays `typed`;
 *            - the first word is read once (one level of quotes off), by
 *              the parser and by every lookup: `"'typed'"` is no command
 *              (7.30.26 ran typed), and an unknown word that is no name is
 *              answered '<...>', by the parser and by help;
 *            - the `cmd` of help is a command line: the `commands` trace
 *              and the mask show it masked (7.30.26 showed `help
 *              cmd=login bob <pin>`), with the table of the gobj where the
 *              help finds the command (a child's, with `level=2`);
 *            - a `cmd` that help does not find is answered by its first
 *              word only, as the parser does (7.30.26 echoed it whole);
 *            - blanks at the end of the line are no parameter (two or more
 *              answered "extra parameters: ' '");
 *            - command_parameter_from_text() reads a text as the parser
 *              does (write-attr reads its value as the attribute's type).
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <stdio.h>
#include <string.h>
#include <locale.h>
#include <yunetas.h>

#define APP "test_command_parameter_types"

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE int global_result = 0;
PRIVATE json_t *g_seen = 0;     /* a copy of the kw the handler got */
PRIVATE int g_errors = 0;       /* logs of the case, by priority */
PRIVATE int g_warnings = 0;
PRIVATE const char *g_watch = 0; /* a text no log nor trace may carry */
PRIVATE int g_watch_hits = 0;

GOBJ_DEFINE_GCLASS(C_PARAMTYPESTEST);

/***************************************************************
 *              Command handler
 ***************************************************************/
PRIVATE json_t *cmd_probe(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    JSON_DECREF(g_seen)
    g_seen = json_deep_copy(kw);

    KW_DECREF(kw)
    return build_command_response(gobj, 0, json_sprintf("ok"), 0, 0);
}

PRIVATE json_t *cmd_help(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    json_t *jn_resp = gobj_build_cmds_doc(gobj, kw);    // owns kw
    return build_command_response(gobj, 0, jn_resp, 0, 0);
}

/***************************************************************
 *              GClass scaffolding
 ***************************************************************/
PRIVATE sdata_desc_t pm_help[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "cmd",          0,              0,          "The command"),
SDATAPM (DTP_INTEGER,   "level",        0,              0,          "Search level"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_typed[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "s",            0,              "dflt",     "A string"),
SDATAPM (DTP_INTEGER,   "n",            0,              "7",        "An integer"),
SDATAPM (DTP_BOOLEAN,   "b",            0,              0,          "A boolean"),
SDATAPM (DTP_REAL,      "r",            0,              0,          "A real"),
SDATAPM (DTP_DICT,      "d",            0,              0,          "A dict"),
SDATAPM (DTP_LIST,      "l",            0,              0,          "A list"),
SDATAPM (DTP_JSON,      "j",            0,              0,          "Any json"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_required[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_BOOLEAN,   "rb",           SDF_REQUIRED,   0,          "A required boolean"),
SDATAPM (DTP_STRING,    "rs",           SDF_REQUIRED,   0,          "A required string"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_unlock[] = {
/*-PM----type-----------name------------flag------------------------default-----description---------- */
SDATAPM (DTP_STRING,    "pin",          SDF_REQUIRED|SDF_SECRET,    0,          "The pin"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_login[] = {
/*-PM----type-----------name------------flag------------------------default-----description---------- */
SDATAPM (DTP_STRING,    "user",         SDF_REQUIRED,               0,          "The user"),
SDATAPM (DTP_STRING,    "pin",          SDF_REQUIRED|SDF_SECRET,    0,          "The pin"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_opt[] = {
/*-PM----type-----------name------------flag------------------------default-----description---------- */
SDATAPM (DTP_STRING,    "user",         SDF_REQUIRED,               0,          "The user"),
SDATAPM (DTP_STRING,    "password",     SDF_SECRET,                 0,          "An optional password"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_named[] = {
/*-PM----type-----------name------------flag------------------------default-----description---------- */
SDATAPM (DTP_STRING,    "user",         SDF_REQUIRED,               0,          "The user"),
SDATAPM (DTP_STRING,    "password",     0,                          0,          "A secret by its name only, no SDF_SECRET"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_wild[] = {
/*-PM----type-----------name------------flag------------------------default-----description---------- */
SDATAPM (DTP_STRING,    "x",            0,                          0,          "Not a secret"),
SDATA_END()
};

PRIVATE const char *a_required[] = {"must", 0};

PRIVATE sdata_desc_t command_table[] = {
/*-CMD---type-----------name------------flag----------alias---items-------json_fn-----description--*/
SDATACM2(DTP_SCHEMA,    "typed",        0,            0,      pm_typed,   cmd_probe,  "A parameter of each type"),
SDATACM2(DTP_SCHEMA,    "required",     0,            a_required, pm_required,cmd_probe,  "Required parameters"),
SDATACM2(DTP_SCHEMA,    "unlock",       0,            0,      pm_unlock,  cmd_probe,  "Unlock with a pin"),
SDATACM2(DTP_SCHEMA,    "login",        0,            0,      pm_login,   cmd_probe,  "Log in with a user and a pin"),
SDATACM2(DTP_SCHEMA,    "opt",          0,            0,      pm_opt,     cmd_probe,  "A user and an optional password"),
SDATACM2(DTP_SCHEMA,    "named",        0,            0,      pm_named,   cmd_probe,  "A user and a password known by its name"),
SDATACM2(DTP_SCHEMA,    "wild",         SDF_WILD_CMD, 0,      pm_wild,    cmd_probe,  "Free keys"),
SDATACM2(DTP_SCHEMA,    "help",         0,            0,      pm_help,    cmd_help,   "Help of the commands"),
SDATA_END()
};

PRIVATE sdata_desc_t attrs_table[] = {
SDATA_END()
};

PRIVATE const GMETHODS gmt = {0};

/*
 *  A child of the yuno with a secret of its own: `help ... level=2` finds
 *  its command there, and masks it with its table
 */
PRIVATE sdata_desc_t pm_store[] = {
/*-PM----type-----------name------------flag------------------------default-----description---------- */
SDATAPM (DTP_STRING,    "id",           0,                          0,          "Id"),
SDATAPM (DTP_STRING,    "content64",    SDF_SECRET,                 0,          "A secret with no secret's name"),
SDATA_END()
};

PRIVATE sdata_desc_t child_command_table[] = {
/*-CMD---type-----------name------------flag----------alias---items-------json_fn-----description--*/
SDATACM2(DTP_SCHEMA,    "store",        0,            0,      pm_store,   cmd_probe,  "Store a content"),
SDATA_END()
};

GOBJ_DEFINE_GCLASS(C_PARAMTYPESCHILD);

PRIVATE int register_paramtypeschild(void)
{
    ev_action_t st_idle[] = {
        {0, 0, 0}
    };
    states_t states[] = {
        {ST_IDLE, st_idle},
        {0, 0}
    };
    event_type_t event_types[] = {
        {0, 0}
    };
    hgclass gc = gclass_create(
        C_PARAMTYPESCHILD,
        event_types,
        states,
        &gmt,
        0,              // lmt
        attrs_table,
        0,              // priv_size
        0,              // authz_table
        child_command_table,
        0,              // trace_level
        0               // gclass_flag
    );
    return gc ? 0 : -1;
}

PRIVATE int register_paramtypestest(void)
{
    ev_action_t st_idle[] = {
        {0, 0, 0}
    };
    states_t states[] = {
        {ST_IDLE, st_idle},
        {0, 0}
    };
    event_type_t event_types[] = {
        {0, 0}
    };
    hgclass gc = gclass_create(
        C_PARAMTYPESTEST,
        event_types,
        states,
        &gmt,
        0,              // lmt
        attrs_table,
        0,              // priv_size
        0,              // authz_table
        command_table,
        0,              // trace_level
        0               // gclass_flag
    );
    return gc ? 0 : -1;
}

/***************************************************************
 *              Helpers
 ***************************************************************/
PRIVATE int capture_logs(void *h, int priority, const char *bf, size_t len)
{
    if(g_watch && memmem(bf, len, g_watch, strlen(g_watch))) {
        g_watch_hits++;
    }
    if(priority <= LOG_ERR) {
        g_errors++;
    } else if(priority == LOG_WARNING) {
        g_warnings++;
    }
    return 0;
}

PRIVATE void check(const char *case_name, const char *what, BOOL ok)
{
    if(!ok) {
        printf("FAIL %-40s %s\n", case_name, what);
        global_result += -1;
    } else {
        printf("ok   %-40s %s\n", case_name, what);
    }
}

/***************************************************************************
 *  Run `command` with `kw` (owned) and say what came of it: the answer's
 *  result, its comment, and the logs it left
 ***************************************************************************/
PRIVATE int run(hgobj yuno, const char *command, json_t *kw, char *comment, size_t comment_size)
{
    JSON_DECREF(g_seen)
    g_errors = 0;
    g_warnings = 0;
    json_t *r = gobj_command(yuno, command, kw, yuno);
    int result = (int)kw_get_int(0, r, "result", -999, 0);
    snprintf(comment, comment_size, "%s", kw_get_str(0, r, "comment", "", 0));
    JSON_DECREF(r)
    return result;
}

/***************************************************************************
 *  A refusal: -1, an answer that says `needle`, the handler not run, and
 *  one log of the expected priority
 ***************************************************************************/
PRIVATE void expect_refused(hgobj yuno, const char *case_name, const char *command,
    json_t *kw, const char *needle, BOOL by_peer)
{
    char comment[512];
    int result = run(yuno, command, kw, comment, sizeof(comment));
    check(case_name, "answers -1", result == -1);
    check(case_name, "names the parameter and the shape", strstr(comment, needle) != NULL);
    if(!strstr(comment, needle)) {
        printf("     comment: %s\n", comment);
    }
    check(case_name, "the handler did not run", g_seen == NULL);
    if(by_peer) {
        check(case_name, "a peer's mistake: one WARNING, no ERROR", g_warnings == 1 && g_errors == 0);
    } else {
        check(case_name, "a C caller's mistake: one ERROR, no WARNING", g_errors == 1 && g_warnings == 0);
    }
}

/***************************************************************************
 *  Accepted, the handler run, nothing logged, and the parameter `name`
 *  reaching it as `expected` (NULL: absent)
 ***************************************************************************/
PRIVATE void expect_value(hgobj yuno, const char *case_name, const char *command,
    json_t *kw, const char *name, json_t *expected)
{
    char comment[512];
    int result = run(yuno, command, kw, comment, sizeof(comment));
    check(case_name, "answers 0", result == 0);
    if(result != 0) {
        printf("     comment: %s\n", comment);
    }
    check(case_name, "nothing logged", g_errors == 0 && g_warnings == 0);
    json_t *got = json_object_get(g_seen, name);
    BOOL same = expected? (got && json_equal(got, expected)) : (got == NULL);
    check(case_name, "the handler gets the value", same);
    if(!same) {
        char *s = got? json_dumps(got, JSON_ENCODE_ANY) : NULL;
        printf("     got: %s\n", s? s : "(absent)");
        if(s) {
            gbmem_free(s);
        }
    }
    JSON_DECREF(expected)
}

/***************************************************************************
 *              Main
 ***************************************************************************/
/***************************************************************
 *  help: what gobj_build_cmds_doc() answers to a `cmd`
 ***************************************************************/
PRIVATE void expect_help(hgobj yuno, const char *cmd, const char *has, const char *has_not)
{
    json_t *jn_doc = gobj_build_cmds_doc(yuno, json_pack("{s:s}", "cmd", cmd));
    const char *doc = json_string_value(jn_doc);
    check(cmd, has, doc && strstr(doc, has));
    if(has_not) {
        check(cmd, has_not, doc && !strstr(doc, has_not));
    }
    JSON_DECREF(jn_doc)
}

int main(int argc, char *argv[])
{
    sys_malloc_fn_t malloc_func;
    sys_free_fn_t free_func;
    gbmem_get_json_allocators(&malloc_func, &free_func);
    json_set_alloc_funcs(malloc_func, free_func);

    unsigned long memory_check_list[] = {0};
    set_memory_check_list(memory_check_list);

    gobj_start_up(
        argc, argv,
        NULL,                   // jn_global_settings
        NULL,                   // persistent_attrs
        command_parser,         // global_command_parser  <-- function under test
        NULL,                   // global_stats_parser
        NULL,                   // global_authz_checker
        NULL                    // global_authentication_parser
    );
    gobj_log_register_handler("capture_logs", 0, capture_logs, 0);
    gobj_log_add_handler("capture_logs", "capture_logs", LOG_OPT_ALL, 0);
    gobj_log_add_handler("stdout", "stdout", LOG_OPT_ALL, 0);

    if(register_paramtypestest() != 0 || register_paramtypeschild() != 0) {
        printf("%s: FAIL (gclass_create)\n", APP);
        gobj_end();
        return -1;
    }

    hgobj yuno = gobj_create_yuno("paramtypestest_yuno", C_PARAMTYPESTEST, 0);
    if(!yuno) {
        printf("%s: FAIL (gobj_create_yuno)\n", APP);
        gobj_end();
        return -1;
    }
    if(!gobj_create("paramtypes_child", C_PARAMTYPESCHILD, 0, yuno)) {
        printf("%s: FAIL (gobj_create child)\n", APP);
        gobj_end();
        return -1;
    }

    /*
     *  The shape of a string, an object, an array; who made the mistake
     */
    expect_refused(yuno, "string given a number, by C", "typed",
        json_pack("{s:i}", "s", 5), "parameter 's' must be a string, not an integer", FALSE);
    expect_refused(yuno, "string given a number, by a peer", "typed",
        json_pack("{s:i, s:s}", "s", 5, "__username__", "someone"),
        "parameter 's' must be a string, not an integer", TRUE);
    expect_refused(yuno, "dict given a list", "typed",
        json_pack("{s:[i]}", "d", 1), "parameter 'd' must be a json object, not an array", FALSE);
    expect_refused(yuno, "dict given a list, on the line", "typed d=[1]",
        0, "parameter 'd' must be a json object", FALSE);
    expect_value(yuno, "dict given its json as text", "typed",
        json_pack("{s:s}", "d", "{\"a\": 1}"), "d", json_pack("{s:i}", "a", 1));
    expect_refused(yuno, "list given an object", "typed",
        json_pack("{s:{}}", "l"), "parameter 'l' must be a json array, not an object", FALSE);

    /*
     *  Numbers and booleans
     */
    expect_refused(yuno, "integer given an object", "typed",
        json_pack("{s:{}}", "n"), "parameter 'n' must be an integer, not an object", FALSE);
    expect_value(yuno, "integer given its text", "typed",
        json_pack("{s:s}", "n", "12"), "n", json_integer(12));
    expect_refused(yuno, "integer given other text, on the line", "typed n=12abc",
        0, "parameter 'n' must be an integer", FALSE);
    expect_value(yuno, "integer empty on the line is 0", "typed n=",
        0, "n", json_integer(0));
    expect_value(yuno, "integer empty in kw is no value: the default", "typed",
        json_pack("{s:s}", "n", ""), "n", json_integer(7));
    expect_value(yuno, "real given its text", "typed",
        json_pack("{s:s}", "r", "-3.67"), "r", json_real(-3.67));
    expect_refused(yuno, "real given other text", "typed",
        json_pack("{s:s}", "r", "west"), "parameter 'r' must be a number", FALSE);
    expect_value(yuno, "boolean yes in kw", "typed",
        json_pack("{s:s}", "b", "yes"), "b", json_true());
    expect_value(yuno, "boolean yes on the line", "typed b=yes",
        0, "b", json_true());
    expect_value(yuno, "boolean off on the line", "typed b=off",
        0, "b", json_false());
    expect_value(yuno, "boolean a number on the line", "typed b=1",
        0, "b", json_true());
    expect_refused(yuno, "boolean other text on the line", "typed b=maybe",
        0, "parameter 'b' must be a boolean", FALSE);
    expect_refused(yuno, "boolean other text in kw", "typed",
        json_pack("{s:s}", "b", "maybe"), "parameter 'b' must be a boolean", FALSE);

    /*
     *  DTP_JSON: anything, and text that is not json is a string
     */
    expect_value(yuno, "json given a bare word on the line", "typed j=UPDATE_PASSWORD",
        0, "j", json_string("UPDATE_PASSWORD"));
    expect_value(yuno, "json given its text on the line", "typed j=[1]",
        0, "j", json_pack("[i]", 1));
    expect_value(yuno, "json given a number", "typed",
        json_pack("{s:i}", "j", 5), "j", json_integer(5));
    expect_refused(yuno, "json written wrong on the line", "typed j={\"a\":1",
        0, "parameter 'j' must be a valid json", FALSE);
    expect_value(yuno, "json given a string in kw that is no json", "typed",
        json_pack("{s:s}", "j", "{not json"), "j", json_string("{not json"));

    /*
     *  A null is no value; the line has the last word
     */
    expect_value(yuno, "string given null: the default", "typed",
        json_pack("{s:n}", "s"), "s", json_string("dflt"));
    expect_value(yuno, "boolean given null, no default: absent", "typed",
        json_pack("{s:n}", "b"), "b", NULL);
    expect_value(yuno, "a refused kw value the line gives right", "typed s=five",
        json_pack("{s:i}", "s", 5), "s", json_string("five"));

    /*
     *  Required parameters, given in kw
     */
    expect_value(yuno, "required boolean given its text", "required",
        json_pack("{s:s, s:s}", "rb", "1", "rs", "x"), "rb", json_true());
    {
        char comment[512];
        int result = run(yuno, "required",
            json_pack("{s:n, s:s}", "rb", "rs", "x"), comment, sizeof(comment));
        check("required given null", "answers -1, is required",
            result == -1 && strstr(comment, "parameter 'rb' is required") != NULL);
    }
    expect_refused(yuno, "required string given a list", "required",
        json_pack("{s:b, s:[]}", "rb", 1, "rs"), "parameter 'rs' must be a string, not an array", FALSE);

    /*
     *  Required parameters, given on the line as key=value: what a command
     *  sent straight to a service (`ycommand -S <service> -c '<line>'`)
     *  carries. Up to 7.30.26 "required parameter 'rb' not found".
     */
    expect_value(yuno, "required as key=value", "required rb=1 rs=x",
        json_object(), "rs", json_string("x"));
    expect_value(yuno, "required as key=value: its type", "required rb=yes rs=x",
        json_object(), "rb", json_true());
    expect_value(yuno, "required as key=value, by a peer", "required rs=x rb=on",
        json_pack("{s:s}", "__username__", "someone"), "rs", json_string("x"));
    expect_value(yuno, "required: positional, then key=value", "required 1 rs=x",
        json_object(), "rs", json_string("x"));
    expect_value(yuno, "required: one as key=value, one in kw", "required rs=x",
        json_pack("{s:b}", "rb", 1), "rb", json_true());
    {
        char comment[512];
        int result = run(yuno, "required rs=x", json_object(), comment, sizeof(comment));
        check("required as key=value, one missing", "answers -1, is required",
            result == -1 && strstr(comment, "parameter 'rb' is required") != NULL);
        if(!strstr(comment, "parameter 'rb' is required")) {
            printf("     comment: %s\n", comment);
        }
    }

    /*
     *  In key=value mode the line has the last word over a refused kw
     *  value of a REQUIRED parameter too, as of an optional one. Up to
     *  7.30.26 the kw's value was refused before the line was read.
     */
    expect_value(yuno, "required: the line wins over a refused kw", "required rb=1 rs=x",
        json_pack("{s:s}", "rb", "notabool"), "rb", json_true());
    expect_refused(yuno, "required: a refused kw the line does not give", "required rs=x",
        json_pack("{s:s}", "rb", "notabool"), "parameter 'rb' must be a boolean", FALSE);

    /*
     *  A secret given positionally after a key=value is extra text: the
     *  answer does not echo it (the mask of the line shows <...>). Up to
     *  7.30.26 it answered "with extra parameters: 'hunter2'".
     */
    {
        char comment[512];
        int result = run(yuno, "login user=bob hunter2-pin", 0, comment, sizeof(comment));
        check("secret positional after key=value", "answers -1, extra parameters",
            result == -1 && strstr(comment, "extra parameters") != NULL);
        check("secret positional after key=value", "the secret not echoed",
            strstr(comment, "hunter2-pin") == NULL);
        if(strstr(comment, "hunter2-pin")) {
            printf("     comment: %s\n", comment);
        }
        char *masked = command_mask_secret_line(yuno, "login user=bob hunter2-pin");
        check("secret positional after key=value", "the mask hides it too",
            masked && strstr(masked, "hunter2-pin") == NULL);
        GBMEM_FREE(masked)
    }

    /*
     *  A word left over is not echoed when the command has ANY secret
     *  parameter (an optional one too: it can be given without its key)
     *  or is a SDF_WILD_CMD command (its free keys are forwarded to a
     *  table not known here), in the answer nor in the ev_kw trace. Up to
     *  7.30.26 these answered "with extra parameters: '<the word>'".
     *  A command without secrets still echoes it.
     */
    {
        static const struct {
            const char *command;
            const char *secret;
        } hidden[] = {
            {"opt user=bob hunter2-opt",        "hunter2-opt"},
            {"opt bob hunter2-pos",             "hunter2-pos"},
            {"wild x=login bob hunter2-wild",   "hunter2-wild"},
            // a secret known by its NAME only (no SDF_SECRET) hides the word too
            {"named user=bob hunter2-named",    "hunter2-named"},
            {"named bob hunter2-npos",          "hunter2-npos"},
        };
        gobj_set_global_trace("ev_kw", TRUE);
        for(size_t i=0; i<sizeof(hidden)/sizeof(hidden[0]); i++) {
            char comment[512];
            g_watch = hidden[i].secret;
            g_watch_hits = 0;
            int result = run(yuno, hidden[i].command, 0, comment, sizeof(comment));
            g_watch = 0;
            check(hidden[i].command, "answers -1, extra parameters",
                result == -1 && strstr(comment, "extra parameters") != NULL);
            check(hidden[i].command, "the word not echoed",
                strstr(comment, hidden[i].secret) == NULL);
            check(hidden[i].command, "the word in no log nor trace", g_watch_hits == 0);
            char *masked = command_mask_secret_line(yuno, hidden[i].command);
            check(hidden[i].command, "the mask of the line hides it",
                masked && strstr(masked, hidden[i].secret) == NULL);
            if(masked && strstr(masked, hidden[i].secret)) {
                printf("     masked: %s\n", masked);
            }
            GBMEM_FREE(masked)
            if(strstr(comment, hidden[i].secret)) {
                printf("     comment: %s\n", comment);
            }
        }
        gobj_set_global_trace("ev_kw", FALSE);

        char comment[512];
        int result = run(yuno, "typed s=a stray-word", 0, comment, sizeof(comment));
        check("typed s=a stray-word", "a command without secrets echoes the word",
            result == -1 && strstr(comment, "extra parameters: 'stray-word'") != NULL);
        if(!strstr(comment, "stray-word")) {
            printf("     comment: %s\n", comment);
        }
    }

    /*
     *  A word left over that ends in '=' (a password in base64 ends so) is
     *  read as a key: an unknown option. When the command has ANY secret
     *  parameter (by SDF_SECRET or by its name) the unknown option is not
     *  named, in the answer, the traces nor the mask of the line. Up to
     *  7.30.26 `opt user=bob aHVudGVyMg==` answered "has no option
     *  'aHVudGVyMg'". A command without secrets still names it.
     */
    {
        static const struct {
            const char *command;
            const char *secret;
        } unknown[] = {
            {"opt user=bob b64sec-aHVudGVyMg==",    "b64sec-aHVudGVyMg"},
            {"opt user=bob eqsec-hunter2=",         "eqsec-hunter2"},
            {"named user=bob b64nam-aHVudGVyMg==",  "b64nam-aHVudGVyMg"},
            {"opt user=bob quosec-hunter2='x",      "quosec-hunter2"},
        };
        gobj_set_global_trace("ev_kw", TRUE);
        gobj_set_global_trace("commands", TRUE);
        for(size_t i=0; i<sizeof(unknown)/sizeof(unknown[0]); i++) {
            char comment[512];
            g_watch = unknown[i].secret;
            g_watch_hits = 0;
            int result = run(yuno, unknown[i].command, 0, comment, sizeof(comment));
            g_watch = 0;
            check(unknown[i].command, "answers -1", result == -1);
            check(unknown[i].command, "the option not named",
                strstr(comment, unknown[i].secret) == NULL && strstr(comment, "'<...>'") != NULL);
            if(strstr(comment, unknown[i].secret) || !strstr(comment, "'<...>'")) {
                printf("     comment: %s\n", comment);
            }
            check(unknown[i].command, "the option in no log nor trace", g_watch_hits == 0);
            char *masked = command_mask_secret_line(yuno, unknown[i].command);
            check(unknown[i].command, "the mask of the line hides it",
                masked && strstr(masked, unknown[i].secret) == NULL);
            check(unknown[i].command, "the mask of the line keeps user=bob",
                masked && strstr(masked, "user=bob") != NULL);
            if(masked && (strstr(masked, unknown[i].secret) || !strstr(masked, "user=bob"))) {
                printf("     masked: %s\n", masked);
            }
            GBMEM_FREE(masked)
        }
        gobj_set_global_trace("commands", FALSE);
        gobj_set_global_trace("ev_kw", FALSE);

        char comment[512];
        int result = run(yuno, "typed s=a zzz=1", 0, comment, sizeof(comment));
        check("typed s=a zzz=1", "a command without secrets names the option",
            result == -1 && strstr(comment, "has no option 'zzz'") != NULL);
        if(!strstr(comment, "has no option 'zzz'")) {
            printf("     comment: %s\n", comment);
        }
        char *masked = command_mask_secret_line(yuno, "typed s=a zzz=1");
        check("typed s=a zzz=1", "its mask shows the option",
            masked && strstr(masked, "zzz=1") != NULL);
        GBMEM_FREE(masked)
        result = run(yuno, "typed s=a zzq='x", 0, comment, sizeof(comment));
        check("typed s=a zzq='x", "a command without secrets names it",
            result == -1 && strstr(comment, "parameter 'zzq': value with no closing quote") != NULL);
        if(!strstr(comment, "'zzq'")) {
            printf("     comment: %s\n", comment);
        }

        /*
         *  A SDF_WILD_CMD command (no secret parameter of its own: its free
         *  keys go on to a table not known here) does not name the key of
         *  a value with no closing quote either
         */
        result = run(yuno, "wild x=1 wqsec-hunter2='x", 0, comment, sizeof(comment));
        check("wild x=1 wqsec-hunter2='x", "a SDF_WILD_CMD command does not name it",
            result == -1 &&
            strstr(comment, "parameter '<...>': value with no closing quote") != NULL &&
            strstr(comment, "wqsec-hunter2") == NULL);
        if(!strstr(comment, "'<...>'") || strstr(comment, "wqsec-hunter2")) {
            printf("     comment: %s\n", comment);
        }
    }

    /*
     *  The line of a SDF_WILD_CMD command never gives a key of the
     *  framework: the keys of the line are written before those of kw, so
     *  `__username__=root` on the line took the place of the user that
     *  c_ievent_srv stamped in kw, up to 7.33.0. Refused, from a peer (a
     *  WARNING) and from C code (an ERROR). Any other free key passes.
     */
    {
        static const char *keys[] = {
            "__username__", "__operator_assertion__", "__md_iev__",
            "__md_command__", "__temp__", "gbuffer",
        };
        for(size_t i=0; i<sizeof(keys)/sizeof(keys[0]); i++) {
            char command[128];
            char needle[128];
            snprintf(command, sizeof(command), "wild x=1 %s=root", keys[i]);
            snprintf(needle, sizeof(needle), "'%s' is a key of the framework", keys[i]);
            expect_refused(yuno, command, command,
                json_pack("{s:s}", "__username__", "someone"), needle, TRUE);
            expect_refused(yuno, command, command, 0, needle, FALSE);
        }
        expect_value(yuno, "wild x=1, kw __username__", "wild x=1",
            json_pack("{s:s}", "__username__", "someone"),
            "__username__", json_string("someone"));
        expect_value(yuno, "wild x=1 __t__=5", "wild x=1 __t__=5",
            json_pack("{s:s}", "__username__", "someone"),
            "__t__", json_string("5"));
        expect_value(yuno, "wild x=1 username=root", "wild x=1 username=root",
            json_pack("{s:s}", "__username__", "someone"),
            "__username__", json_string("someone"));
    }

    /*
     *  A word with a '=' in the place of a required positional, and no key
     *  of the command: the parser refuses it ("required parameter 'user'
     *  not found") without naming it. When the command has a secret
     *  parameter the mask of the line (the `commands` trace) does not show
     *  it either: `<...>`. Up to 7.30.26 the mask showed it as the value of
     *  the positional. A command without secrets still shows it.
     */
    {
        static const struct {
            const char *command;
            const char *secret;
            const char *keep;
        } refused[] = {
            {"opt mpos-hunter2=",               "mpos-hunter2",     "opt <...>"},
            {"opt mb64-aHVudGVyMg== user=bob",  "mb64-aHVudGVyMg",  "opt <...> user=bob"},
            {"opt 'mquo-hunter2='",             "mquo-hunter2",     "opt <...>"},
            {"named mnam-hunter2=x",            "mnam-hunter2",     "named <...>"},
        };
        gobj_set_global_trace("ev_kw", TRUE);
        gobj_set_global_trace("commands", TRUE);
        for(size_t i=0; i<sizeof(refused)/sizeof(refused[0]); i++) {
            char comment[512];
            g_watch = refused[i].secret;
            g_watch_hits = 0;
            int result = run(yuno, refused[i].command, 0, comment, sizeof(comment));
            g_watch = 0;
            check(refused[i].command, "answers -1, required parameter not found",
                result == -1 && strstr(comment, "required parameter") != NULL &&
                strstr(comment, refused[i].secret) == NULL);
            if(!strstr(comment, "required parameter") || strstr(comment, refused[i].secret)) {
                printf("     comment: %s\n", comment);
            }
            check(refused[i].command, "the word in no log nor trace", g_watch_hits == 0);
            char *masked = command_mask_secret_line(yuno, refused[i].command);
            check(refused[i].command, "the mask of the line is <...> in its place",
                masked && strstr(masked, refused[i].secret) == NULL &&
                strcmp(masked, refused[i].keep) == 0);
            if(!masked || strcmp(masked, refused[i].keep) != 0) {
                printf("     masked: %s\n", masked? masked : "(null)");
            }
            GBMEM_FREE(masked)
        }
        gobj_set_global_trace("commands", FALSE);
        gobj_set_global_trace("ev_kw", FALSE);

        char *masked = command_mask_secret_line(yuno, "required stray=x");
        check("required stray=x", "a command without secrets shows the word",
            masked && strcmp(masked, "required stray=x") == 0);
        if(!masked || strcmp(masked, "required stray=x") != 0) {
            printf("     masked: %s\n", masked? masked : "(null)");
        }
        GBMEM_FREE(masked)
    }

    /*
     *  With no command table (the ievents trace of a command to a remote
     *  service, masked by names only): a word that ends in '=' or "==" (a
     *  password in base64), or begins with '=', is no key=value -- `<...>`,
     *  the rule of the agent's audit file. Up to 7.30.26 it was shown
     *  whole. A key=value stays, an empty quoted value too.
     */
    {
        static const struct {
            const char *command;
            const char *secret;
            const char *expected;
        } by_names[] = {
            {"set-user-pwd username=bob nb64-aHVudGVyMg==", "nb64-aHVudGVyMg",
                "set-user-pwd username=bob <...>"},
            {"set-user-pwd username=bob neq-hunter2=",      "neq-hunter2",
                "set-user-pwd username=bob <...>"},
            {"set-user-pwd username=bob =nlead-hunter2",    "nlead-hunter2",
                "set-user-pwd username=bob <...>"},
            {"set-user-pwd username=bob ndbl-hunter2==x",   "ndbl-hunter2",
                "set-user-pwd username=bob <...>"},
            {"set-user-pwd nfirst-aHVudGVyMg== username=bob", "nfirst-aHVudGVyMg",
                "set-user-pwd <...> username=bob"},
        };
        for(size_t i=0; i<sizeof(by_names)/sizeof(by_names[0]); i++) {
            char *masked = command_mask_secret_line(NULL, by_names[i].command);
            check(by_names[i].command, "no table: the word is <...>",
                masked && strstr(masked, by_names[i].secret) == NULL &&
                strcmp(masked, by_names[i].expected) == 0);
            if(!masked || strcmp(masked, by_names[i].expected) != 0) {
                printf("     masked: %s\n", masked? masked : "(null)");
            }
            GBMEM_FREE(masked)
        }
        char *masked = command_mask_secret_line(NULL, "set-x id=X note='' n=1");
        check("set-x id=X note='' n=1", "no table: key=value and an empty quoted value stay",
            masked && strcmp(masked, "set-x id=X note= n=1") == 0);
        if(!masked || strcmp(masked, "set-x id=X note= n=1") != 0) {
            printf("     masked: %s\n", masked? masked : "(null)");
        }
        GBMEM_FREE(masked)
    }

    /*
     *  A first word with a blank, a quote or a backslash in it is no
     *  command name: `<...>`, the rule of the agent's audit file. In its
     *  own quotes a whole line is one word, which is no command (up to
     *  7.30.26 the parser ran `login` for `'login bob <pin>' note=x`, with
     *  `note=x`, refused).
     *  Up to 7.30.26 the mask (the `commands` trace, the ievents trace,
     *  `help cmd=`) wrote that word whole, the pin in it. A command name
     *  alone in its quotes stays.
     */
    {
        static const struct {
            const char *command;
            const char *secret;
            const char *expected;
        } first_word[] = {
            {"'login bob fq1-hunter2' note=x",  "fq1-hunter2",  "<...> note=x"},
            {"\"login bob fq2-hunter2\"",       "fq2-hunter2",  "<...>"},
        };
        gobj_set_global_trace("commands", TRUE);
        for(size_t i=0; i<sizeof(first_word)/sizeof(first_word[0]); i++) {
            char comment[512];
            g_watch = first_word[i].secret;
            g_watch_hits = 0;
            int result = run(yuno, first_word[i].command, 0, comment, sizeof(comment));
            g_watch = 0;
            check(first_word[i].command, "refused, the word not in the answer",
                result == -1 && strstr(comment, first_word[i].secret) == NULL);
            if(result != -1 || strstr(comment, first_word[i].secret)) {
                printf("     comment: %s\n", comment);
            }
            check(first_word[i].command, "the word in no log nor trace", g_watch_hits == 0);

            for(int with_table=1; with_table>=0; with_table--) {
                const char *expected = first_word[i].expected;
                char *masked = command_mask_secret_line(
                    with_table? yuno : NULL, first_word[i].command
                );
                check(first_word[i].command,
                    with_table? "the mask: the first word is <...>" :
                        "no table: the first word is <...>",
                    masked && strstr(masked, first_word[i].secret) == NULL &&
                    strcmp(masked, expected) == 0);
                if(!masked || strcmp(masked, expected) != 0) {
                    printf("     masked: %s\n", masked? masked : "(null)");
                }
                GBMEM_FREE(masked)
            }
        }
        gobj_set_global_trace("commands", FALSE);

        for(int with_table=1; with_table>=0; with_table--) {
            char *masked = command_mask_secret_line(with_table? yuno : NULL, "log\\in s=a");
            check("log\\in s=a", "a backslash in the first word: <...>",
                masked && strcmp(masked, "<...> s=a") == 0);
            if(!masked || strcmp(masked, "<...> s=a") != 0) {
                printf("     masked: %s\n", masked? masked : "(null)");
            }
            GBMEM_FREE(masked)

            masked = command_mask_secret_line(with_table? yuno : NULL, "'typed' s=a");
            check("'typed' s=a", "a command name alone in its quotes stays",
                masked && strcmp(masked, "typed s=a") == 0);
            if(!masked || strcmp(masked, "typed s=a") != 0) {
                printf("     masked: %s\n", masked? masked : "(null)");
            }
            GBMEM_FREE(masked)
        }
    }

    /*
     *  The first word is read ONCE, by the parser and by every lookup of a
     *  command (command_get_cmd_desc(), help, the mask): one level of quotes
     *  comes off. Up to 7.30.26 the parser read it twice, so `"'typed'"`
     *  ran typed, and a caller that looked the command up the documented
     *  way (command-agent's guard against calling itself) saw no command.
     *  Now it is no command, and the answer does not echo a word that is
     *  no name.
     */
    {
        char comment[512];
        int result = run(yuno, "\"'typed'\" s=a", 0, comment, sizeof(comment));
        check("\"'typed'\" s=a", "two levels of quotes: no command",
            result == -1 && strstr(comment, "command not available: '<...>'") != NULL &&
            g_seen == NULL);
        if(result != -1 || !strstr(comment, "command not available: '<...>'")) {
            printf("     comment: %s\n", comment);
        }
        check("\"'typed'\" s=a", "command_get_cmd_desc() finds no command",
            command_get_cmd_desc(command_table, "\"'typed'\" s=a") == NULL);
        expect_value(yuno, "'typed' s=a", "'typed' s=a", 0, "s", json_string("a"));
        check("'typed' s=a", "command_get_cmd_desc() finds typed",
            command_get_cmd_desc(command_table, "'typed' s=a") == &command_table[0]);

        g_watch = "fq5-hunter2";
        g_watch_hits = 0;
        result = run(yuno, "'login bob fq5-hunter2' note=x", 0, comment, sizeof(comment));
        g_watch = 0;
        check("'login bob <s>' note=x", "refused, the word not echoed",
            result == -1 && strstr(comment, "fq5-hunter2") == NULL &&
            strstr(comment, "command not available: '<...>'") != NULL);
        if(result != -1 || strstr(comment, "fq5-hunter2")) {
            printf("     comment: %s\n", comment);
        }
        check("'login bob <s>' note=x", "the word in no log", g_watch_hits == 0);
    }

    /*
     *  The `cmd` of help is a command line: the `commands` trace shows it
     *  masked as the header of the help shows it (its first word judged,
     *  its secrets masked). Up to 7.30.26 `help cmd="login bob <pin>"` was
     *  traced `help cmd=login bob <pin>`.
     */
    {
        static const struct {
            const char *command;
            const char *secret;
            const char *with_table;
            const char *no_table;
        } helps[] = {
            {"help cmd=\"login bob hl1-hunter2\"", "hl1-hunter2",
                "help cmd='login bob ********'", "help cmd='login <...>'"},
            {"help cmd='login bob hl2-hunter2' level=1", "hl2-hunter2",
                "help cmd='login bob ********' level=1", "help cmd='login <...>' level=1"},
            {"help cmd=\"'login bob hl3-hunter2' x\"", "hl3-hunter2",
                "help cmd='<...> <...>'", "help cmd='<...> <...>'"},
            {"help cmd=\"opt bob password=hl4-hunter2\"", "hl4-hunter2",
                "help cmd='opt bob password=********'", "help cmd='opt <...>'"},
            {"help cmd='help cmd=\"login bob hl5-hunter2\"'", "hl5-hunter2",
                "help cmd='help cmd='login bob ********''", "help cmd='help cmd='login <...>''"},
        };
        gobj_set_global_trace("commands", TRUE);
        for(size_t i=0; i<sizeof(helps)/sizeof(helps[0]); i++) {
            char comment[2048];
            g_watch = helps[i].secret;
            g_watch_hits = 0;
            int result = run(yuno, helps[i].command, 0, comment, sizeof(comment));
            g_watch = 0;
            check(helps[i].command, "help answers, the secret not in it",
                result == 0 && strstr(comment, helps[i].secret) == NULL);
            if(result != 0 || strstr(comment, helps[i].secret)) {
                printf("     comment: %s\n", comment);
            }
            check(helps[i].command, "the secret in no log nor trace", g_watch_hits == 0);

            for(int with_table=1; with_table>=0; with_table--) {
                const char *expected = with_table? helps[i].with_table : helps[i].no_table;
                char *masked = command_mask_secret_line(with_table? yuno : NULL, helps[i].command);
                check(helps[i].command,
                    with_table? "the mask: cmd as a command line" : "no table: cmd as a command line",
                    masked && strcmp(masked, expected) == 0);
                if(!masked || strcmp(masked, expected) != 0) {
                    printf("     masked: %s\n", masked? masked : "(null)");
                }
                GBMEM_FREE(masked)
            }
        }
        gobj_set_global_trace("commands", FALSE);

        for(int with_table=1; with_table>=0; with_table--) {
            char *masked = command_mask_secret_line(with_table? yuno : NULL, "help cmd=typed level=2");
            check("help cmd=typed level=2", "a command name alone stays",
                masked && strcmp(masked, "help cmd=typed level=2") == 0);
            if(!masked || strcmp(masked, "help cmd=typed level=2") != 0) {
                printf("     masked: %s\n", masked? masked : "(null)");
            }
            GBMEM_FREE(masked)
        }
    }

    /*
     *  The `cmd` of help masked with the table of the gobj where the help
     *  finds that command: a child's, with `level=2` (on the line, before
     *  or after `cmd`, or in the kw), and at any level when the help does
     *  not find it at its own (`level=1`: no bottom gobj here). With the
     *  table of the gobj running the help, a secret of the child's command
     *  was traced whole.
     */
    {
        static const struct {
            const char *command;
            const char *secret;
            const char *with_table;
            BOOL level_in_kw;
        } child_helps[] = {
            {"help cmd='store id=x content64=hc1-QUJDREVG' level=2", "hc1-QUJDREVG",
                "help cmd='store id=x content64=********' level=2", FALSE},
            {"help level=2 cmd='store id=x content64=hc2-QUJDREVG'", "hc2-QUJDREVG",
                "help level=2 cmd='store id=x content64=********'", FALSE},
            {"help cmd='store id=x content64=hc3-QUJDREVG'", "hc3-QUJDREVG",
                "help cmd='store id=x content64=********'", TRUE},
            // a level where help does not find it: still a line of the child
            {"help cmd='store id=x content64=hc4-QUJDREVG' level=1", "hc4-QUJDREVG",
                "help cmd='store id=x content64=********' level=1", FALSE},
        };
        gobj_set_global_trace("commands", TRUE);
        for(size_t i=0; i<sizeof(child_helps)/sizeof(child_helps[0]); i++) {
            char comment[2048];
            g_watch = child_helps[i].secret;
            g_watch_hits = 0;
            json_t *kw = child_helps[i].level_in_kw? json_pack("{s:i}", "level", 2) : 0;
            int result = run(yuno, child_helps[i].command, kw, comment, sizeof(comment));
            g_watch = 0;
            BOOL found = strstr(child_helps[i].command, "level=1")? FALSE : TRUE;
            check(child_helps[i].command, "help answers, the secret not in it",
                result == 0 && (!found || strstr(comment, "Store a content")) &&
                strstr(comment, child_helps[i].secret) == NULL);
            if(result != 0 || (found && !strstr(comment, "Store a content")) ||
                    strstr(comment, child_helps[i].secret)) {
                printf("     comment: %s\n", comment);
            }
            check(child_helps[i].command, "the child's secret in no log nor trace", g_watch_hits == 0);

            char *masked = command_mask_secret_line(yuno, child_helps[i].command);
            check(child_helps[i].command, "the mask: cmd with the child's table",
                masked && strcmp(masked, child_helps[i].with_table) == 0);
            if(!masked || strcmp(masked, child_helps[i].with_table) != 0) {
                printf("     masked: %s\n", masked? masked : "(null)");
            }
            GBMEM_FREE(masked)
        }
        gobj_set_global_trace("commands", FALSE);
    }

    /*
     *  A help of a `cmd` a peer writes as long as it wants: no ERROR. Up to
     *  7.31.29 a cmd of a command whose masked line passed 4 KB (values of
     *  1 KB or less are shown whole) overflowed the gbuffer of its header:
     *  an ERROR with a stack for the header and one for each '=' under it
     *  (thousands); and a search word over 64 KB, one for its header.
     */
    {
        gbuffer_t *gbuf = gbuffer_create(8*1024, 128*1024);
        gbuffer_printf(gbuf, "typed");
        for(int i = 0; i < 6; i++) {
            gbuffer_printf(gbuf, " k%d=", i);
            for(int j = 0; j < 900; j++) {
                gbuffer_append_char(gbuf, 'v');
            }
        }
        char comment[16*1024];
        int result = run(yuno, "help",
            json_pack("{s:s}", "cmd", gbuffer_cur_rd_pointer(gbuf)), comment, sizeof(comment));
        check("help cmd=<a command, 5 KB masked>", "answered, its header whole, no ERROR",
            result == 0 && g_errors == 0 && strncmp(comment, "typed k0=vvv", 12) == 0);
        if(result != 0 || g_errors != 0) {
            printf("     result %d, errors %d\n", result, g_errors);
        }

        gbuffer_clear(gbuf);
        for(int j = 0; j < 70*1024; j++) {
            gbuffer_append_char(gbuf, 'z');
        }
        result = run(yuno, "help",
            json_pack("{s:s}", "cmd", gbuffer_cur_rd_pointer(gbuf)), comment, sizeof(comment));
        check("help cmd=<a word of 70 KB>", "answered not available, no ERROR",
            result == 0 && g_errors == 0 && strstr(comment, "command 'zzz") != NULL);
        if(result != 0 || g_errors != 0) {
            printf("     result %d, errors %d\n", result, g_errors);
        }
        gbuffer_decref(gbuf);
    }

    /*
     *  A help whose `cmd` is a help line with N `cmd=`: linear in N. Up to
     *  7.31.29 each `cmd=` copied and parsed the whole line again to read its
     *  `level`, and the masking went on after its output was full: 37 s for
     *  N = 40000 (a 240 KB line, a frame any peer can send: help asks for no
     *  permission).
     */
    {
        double ms[2] = {0, 0};
        int ns[2] = {5000, 40000};
        for(int i = 0; i < 2; i++) {
            gbuffer_t *gbuf = gbuffer_create(8*ns[i] + 64, 8*ns[i] + 64);
            gbuffer_printf(gbuf, "help");
            for(int k = 0; k < ns[i]; k++) {
                gbuffer_append_string(gbuf, " cmd=a");
            }
            uint64_t t0 = time_in_milliseconds_monotonic();
            json_t *jn_doc = gobj_build_cmds_doc(yuno,
                json_pack("{s:s}", "cmd", gbuffer_cur_rd_pointer(gbuf)));
            ms[i] = (double)(time_in_milliseconds_monotonic() - t0);
            JSON_DECREF(jn_doc)
            gbuffer_decref(gbuf);
        }
        char what[128];
        snprintf(what, sizeof(what), "linear: 8 times the line in %.0f ms, %.0f ms for the first",
            ms[1], ms[0]);
        check("help cmd=<help cmd=a x N>", what, ms[1] < 16*ms[0] + 50 && ms[1] < 2000);
    }

    /*
     *  Blanks at the end of the line are no parameter. Up to 7.30.26 two
     *  or more answered "extra parameters: ' '"
     */
    expect_value(yuno, "two blanks at the end", "typed s=a  ",
        0, "s", json_string("a"));
    expect_value(yuno, "a blank and a tab at the end", "required 1 x \t",
        0, "rs", json_string("x"));

    /*
     *  The EXACT type: a number to a boolean, a boolean to a number, a real
     *  to an integer. As it came, a `1` reached a
     *  kw_get_bool() that logged an ERROR with a stack and took its default.
     */
    expect_value(yuno, "boolean given the integer 1: true", "typed",
        json_pack("{s:i}", "b", 1), "b", json_true());
    expect_value(yuno, "boolean given the integer 0: false", "typed",
        json_pack("{s:i}", "b", 0), "b", json_false());
    expect_value(yuno, "boolean given a real: true", "typed",
        json_pack("{s:f}", "b", 2.5), "b", json_true());
    expect_value(yuno, "integer given true: 1", "typed",
        json_pack("{s:b}", "n", 1), "n", json_integer(1));
    expect_value(yuno, "integer given a real of no decimals", "typed",
        json_pack("{s:f}", "n", 2.0), "n", json_integer(2));
    expect_refused(yuno, "integer given a real with decimals", "typed",
        json_pack("{s:f}", "n", 2.7), "parameter 'n' must be an integer, not a real with decimals", FALSE);
    expect_refused(yuno, "integer given a real out of its range, by a peer", "typed",
        json_pack("{s:f, s:s}", "n", 1e30, "__username__", "someone"),
        "parameter 'n' must be an integer, not a number out of its range", TRUE);
    expect_value(yuno, "real given an integer: a real", "typed",
        json_pack("{s:i}", "r", 3), "r", json_real(3.0));
    expect_value(yuno, "real given true: 1.0", "typed",
        json_pack("{s:b}", "r", 1), "r", json_real(1.0));

    /*
     *  A number written as text: nothing before or after it, in its range
     */
    expect_refused(yuno, "integer text past 64 bits", "typed",
        json_pack("{s:s}", "n", "99999999999999999999"),
        "parameter 'n' must be an integer, not a number out of its range", FALSE);
    expect_refused(yuno, "integer text past 64 bits, on the line", "typed n=99999999999999999999",
        0, "parameter 'n' must be an integer, not a number out of its range", FALSE);
    expect_refused(yuno, "integer text with a blank before", "typed",
        json_pack("{s:s}", "n", " 5"), "parameter 'n' must be an integer, not a text", FALSE);
    expect_refused(yuno, "integer text with a blank after", "typed",
        json_pack("{s:s}", "n", "5 "), "parameter 'n' must be an integer, not a text", FALSE);
    expect_refused(yuno, "real text nan", "typed",
        json_pack("{s:s}", "r", "nan"), "parameter 'r' must be a number, not a text", FALSE);
    expect_refused(yuno, "real text inf", "typed",      // no JSON number: it was "out of its range"
        json_pack("{s:s}", "r", "inf"), "parameter 'r' must be a number, not a text", FALSE);
    expect_refused(yuno, "real text past a double", "typed",
        json_pack("{s:s}", "r", "1e999"), "parameter 'r' must be a number, not a number out of its range", FALSE);

    /*
     *  An empty text for a number with no default is no value, absent: kw
     *  passed the "" on to the handler
     */
    expect_value(yuno, "real empty in kw, no default: absent", "typed",
        json_pack("{s:s}", "r", ""), "r", NULL);
    expect_value(yuno, "boolean empty in kw, no default: absent", "typed",
        json_pack("{s:s}", "b", ""), "b", NULL);
    expect_value(yuno, "a refused kw value the line gives in another case", "typed S=five",
        json_pack("{s:i}", "s", 5), "s", json_string("five"));

    /*
     *  A parameter reaches the handler under its DECLARED name: `N=5` was
     *  stored as "N", the handler read `n` and took its default, and a kw
     *  `n` beat the line
     */
    expect_value(yuno, "a key in another case is the declared parameter", "typed N=5",
        0, "n", json_integer(5));
    expect_value(yuno, "the line in another case beats kw", "typed N=5",
        json_pack("{s:i}", "n", 3), "n", json_integer(5));

    /*
     *  A NUL inside a text of kw (an ievent frame is decoded with
     *  JSON_ALLOW_NUL): C read it up to the NUL
     */
    expect_refused(yuno, "integer given a text with a NUL", "typed",
        json_pack("{s:s%}", "n", "5\0junk", (size_t)6),
        "parameter 'n' must be an integer, not a text with a NUL in it", FALSE);
    expect_refused(yuno, "boolean given a text with a NUL, by a peer", "typed",
        json_pack("{s:s%, s:s}", "b", "yes\0no", (size_t)6, "__username__", "someone"),
        "parameter 'b' must be a boolean", TRUE);
    expect_refused(yuno, "string given a text with a NUL", "typed",
        json_pack("{s:s%}", "s", "ab\0cd", (size_t)5),
        "parameter 's' must be a string, not a text with a NUL in it", FALSE);
    expect_value(yuno, "json given a text with a NUL: as it came", "typed",
        json_pack("{s:s%}", "j", "5\0junk", (size_t)6), "j", json_stringn("5\0junk", 6));

    /*
     *  The text of a real is a decimal number, as jansson reads one; that
     *  of an integer or a boolean an integer
     */
    expect_refused(yuno, "real text in hex", "typed",
        json_pack("{s:s}", "r", "0x10"), "parameter 'r' must be a number, not a text", FALSE);
    expect_refused(yuno, "real text in hex, on the line", "typed r=0x1p3",
        0, "parameter 'r' must be a number, not a text", FALSE);
    expect_value(yuno, "real text that underflows is a number", "typed",
        json_pack("{s:s}", "r", "1e-400"), "r", json_real(0.0));
    expect_refused(yuno, "integer text of a real of no decimals", "typed n=2.0",
        0, "parameter 'n' must be an integer, not a text", FALSE);
    expect_refused(yuno, "boolean text of a real", "typed b=1.0",
        0, "parameter 'b' must be a boolean", FALSE);

    /*
     *  A number written as text is one of the JSON grammar, the whole
     *  text: strtod() and strtoll() took ".5", "5.", "+5" and "007" (as 7)
     */
    expect_refused(yuno, "real text .5", "typed r=.5",
        0, "parameter 'r' must be a number, not a text", FALSE);
    expect_refused(yuno, "real text 5.", "typed r=5.",
        0, "parameter 'r' must be a number, not a text", FALSE);
    expect_refused(yuno, "real text +5", "typed",
        json_pack("{s:s}", "r", "+5"), "parameter 'r' must be a number, not a text", FALSE);
    expect_refused(yuno, "real text 007", "typed r=007",
        0, "parameter 'r' must be a number, not a text", FALSE);
    expect_refused(yuno, "real text 1e", "typed r=1e",
        0, "parameter 'r' must be a number, not a text", FALSE);
    expect_refused(yuno, "integer text +5", "typed n=+5",
        0, "parameter 'n' must be an integer, not a text", FALSE);
    expect_refused(yuno, "integer text 007, by a peer", "typed",
        json_pack("{s:s, s:s}", "n", "007", "__username__", "someone"),
        "parameter 'n' must be an integer, not a text", TRUE);
    expect_refused(yuno, "boolean text 007", "typed b=007",
        0, "parameter 'b' must be a boolean", FALSE);
    expect_refused(yuno, "boolean text +1", "typed b=+1",
        0, "parameter 'b' must be a boolean", FALSE);
    expect_value(yuno, "integer text -0", "typed n=-0",
        0, "n", json_integer(0));
    expect_value(yuno, "boolean text -1", "typed b=-1",
        0, "b", json_true());
    expect_value(yuno, "real text 1E5", "typed r=1E5",
        0, "r", json_real(100000.0));
    expect_value(yuno, "real text -0.5e-1", "typed",
        json_pack("{s:s}", "r", "-0.5e-1"), "r", json_real(-0.05));
    expect_value(yuno, "real text 0", "typed r=0",
        0, "r", json_real(0.0));

    /*
     *  ... read in the "C" locale: with the LC_NUMERIC of es_ES, strtod()
     *  read "2.5" as 2 and stopped at the '.', and took "2,5"
     */
    if(setlocale(LC_NUMERIC, "es_ES.UTF-8") || setlocale(LC_NUMERIC, "es_ES.utf8")) {
        expect_value(yuno, "real text 2.5, LC_NUMERIC es_ES", "typed r=2.5",
            0, "r", json_real(2.5));
        expect_refused(yuno, "real text 2,5, LC_NUMERIC es_ES", "typed",
            json_pack("{s:s}", "r", "2,5"), "parameter 'r' must be a number, not a text", FALSE);
        setlocale(LC_NUMERIC, "C");
    } else {
        printf("skip %-40s %s\n", "LC_NUMERIC es_ES", "the locale is not installed here");
    }

    /*
     *  command_parameter_from_text(): the parser's reader of a text
     */
    {
        const char *why = NULL;
        json_t *jn = command_parameter_from_text(DTP_BOOLEAN, "yes", &why);
        check("from_text boolean yes", "true", json_is_true(jn) && why == NULL);
        JSON_DECREF(jn)
        jn = command_parameter_from_text(DTP_INTEGER, "12abc", &why);
        check("from_text integer 12abc", "refused, and why",
            jn == NULL && why && strcmp(why, "a text that does not read as one")==0);
        jn = command_parameter_from_text(DTP_REAL, "-3.5", &why);
        check("from_text real -3.5", "-3.5", json_is_real(jn) && json_real_value(jn) == -3.5);
        JSON_DECREF(jn)
        jn = command_parameter_from_text(DTP_INTEGER, "", &why);
        check("from_text integer empty", "0, as on the line",
            json_is_integer(jn) && json_integer_value(jn) == 0);
        JSON_DECREF(jn)
        jn = command_parameter_from_text(DTP_REAL, "0x10", &why);
        check("from_text real 0x10", "refused: no hex",
            jn == NULL && why && strcmp(why, "a text that does not read as one")==0);
        jn = command_parameter_from_text(DTP_JSON, "word", &why);
        check("from_text json word", "the text itself",
            json_is_string(jn) && strcmp(json_string_value(jn), "word")==0);
        JSON_DECREF(jn)
        jn = command_parameter_from_text(DTP_DICT, "[1]", &why);
        check("from_text dict [1]", "refused: not its shape", jn == NULL && why != NULL);
        jn = command_parameter_from_text(DTP_REAL, ".5", &why);
        check("from_text real .5", "refused: no JSON number",
            jn == NULL && why && strcmp(why, "a text that does not read as one")==0);
        jn = command_parameter_from_text(DTP_INTEGER, "007", &why);
        check("from_text integer 007", "refused: no JSON integer",
            jn == NULL && why && strcmp(why, "a text that does not read as one")==0);
        jn = command_parameter_from_text(DTP_REAL, "1e999", &why);
        check("from_text real 1e999", "refused: out of its range",
            jn == NULL && why && strcmp(why, "a number out of its range")==0);

        /*
         *  A json text carries no binary field: its "gbuffer" keys (the
         *  name of a kw's binary field) are dropped, at any depth, with one
         *  warning. Up to 7.30.16 they reached the handler, and a dict of
         *  it promoted to a kw had its integer taken for a pointer.
         */
        int warnings = g_warnings;
        jn = command_parameter_from_text(DTP_DICT, "{\"gbuffer\": 4096, \"a\": {\"gbuffer\": 1}}", &why);
        check("from_text dict with gbuffer keys", "dropped, one warning",
            json_is_object(jn) && !json_object_get(jn, "gbuffer") &&
            json_object_size(json_object_get(jn, "a")) == 0 && g_warnings == warnings + 1);
        JSON_DECREF(jn)
        warnings = g_warnings;
        jn = command_parameter_from_text(DTP_JSON, "[{\"gbuffer\": 4096}]", &why);
        check("from_text json with a gbuffer key", "dropped, one warning",
            json_is_array(jn) && json_object_size(json_array_get(jn, 0)) == 0 &&
            g_warnings == warnings + 1);
        JSON_DECREF(jn)
    }

    /*
     *  help: a `cmd` that is no command is searched
     */
    expect_help(yuno, "typed", "A parameter of each type", "Commands that mention");
    expect_help(yuno, "TYP", "- typed", "- required");
    expect_help(yuno, "parameters", "- required", "- typed");
    expect_help(yuno, "must", "- required", "- typed");
    expect_help(yuno, "nosuch", "not available", "Commands that mention");
    expect_help(yuno, "typed password=hunter2-help", "A parameter of each type", "hunter2-help");
    /*
     *  A secret of the command given without its key, as the command line
     *  takes it: masked by the command's table (up to 7.30.14 only a secret's
     *  name was masked, and the pin came back in clear)
     */
    expect_help(yuno, "unlock 4711-pin-help", "Unlock with a pin", "4711-pin-help");
    expect_help(yuno, "unlock 4711-pin-help", "unlock ********", NULL);
    // the first word read once: in two levels of quotes it is no command (7.30.26: typed)
    expect_help(yuno, "\"'typed'\"", "command '<...>' not available", "A parameter of each type");
    expect_help(yuno, "'login bob hl6-hunter2' x", "command '<...>' not available", "hl6-hunter2");
    /*
     *  Nothing found: its first word only, as the parser answers it (up to
     *  7.30.26 the whole cmd was echoed, a secret given without its key too)
     */
    expect_help(yuno, "nosuch bob hl7-hunter23", "command 'nosuch' not available.", "hl7-hunter23");
    expect_help(yuno, "nosuch id=x content64=hl8-QUJD", "command 'nosuch' not available.", "hl8-QUJD");
    expect_help(yuno, "password=hl9-hunter2 x", "command 'password=********' not available.", "hl9-hunter2");

    JSON_DECREF(g_seen)
    gobj_end();

    size_t leaked = get_cur_system_memory();
    check("memory", "no leak", leaked == 0);

    printf("\n%s: %s\n", APP, global_result == 0 ? "PASS" : "FAIL");
    return global_result;
}
