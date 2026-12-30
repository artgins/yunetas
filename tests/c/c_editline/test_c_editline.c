/****************************************************************************
 *          test_c_editline.c
 *
 *          The edit line of the consoles (C_EDITLINE), driven by its events
 *          with no terminal.
 *
 *            1. EV_EDITLINE_DEL_CHAR (the keys Del and Ctrl+D) on an empty
 *               line does nothing. It was the end-of-file of linenoise with
 *               no end: each press freed the last entry of the history, the
 *               next Enter saved the file without them, and with no entry
 *               left it freed what is before the history
 *            2. the line entered after them is the last of the history, in
 *               memory and in the file, and the older ones are there
 *            3. EV_CLEAR_HISTORY leaves an editor that takes a line: it left
 *               a history with no entry for the line in edition, and the next
 *               Enter took one away
 *            4. EV_SETTEXT with nothing that can be inserted (only non-ASCII
 *               bytes) leaves an empty line, not the one that was there
 *            5. a completion longer than the buffer is cut, with a WARNING,
 *               and the line is edited after it: its length was the one of
 *               the completion, and a backspace wrote out of the buffer
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <yunetas.h>
#include <g_ev_console.h>
#include <c_editline.h>

#define APP             "test_c_editline"
#define APP_VERSION     "1.0.0"
#define APP_SUPPORT     "<support@artgins.com>"
#define APP_DOC         "the edit line of the consoles"
#define APP_DATETIME    ""
#define HISTORY         "/tmp/test_c_editline_history.txt"

#define MEM_MAX_BLOCK           0
#define MEM_MAX_SYSTEM_MEMORY   0

#define BUFFER_SIZE     64
#define LINE_MAX_LEN    (BUFFER_SIZE - 2)   // what a completion can fill

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE int s_result = 0;   /* accumulated check result, read after entry_point */
PRIVATE int s_commands = 0; /* EV_COMMAND received: lines entered */
PRIVATE int s_cuts = 0;     /* warnings of a text that was cut */

GOBJ_DEFINE_GCLASS(C_TEST_EDITLINE);
GOBJ_DEFINE_EVENT(EV_RUN_CHECKS);

typedef struct {
    hgobj   editline;
} PRIVATE_DATA;

/***************************************************************
 *              Config (single quotes -> double at runtime)
 ***************************************************************/
PRIVATE char fixed_config[]= "\
{                                                                   \n\
    'yuno': {                                                       \n\
        'yuno_role': '" APP "',                                     \n\
        'tags': ['test', 'yunetas']                                 \n\
    }                                                               \n\
}                                                                   \n\
";
PRIVATE char variable_config[]= "\
{                                                                   \n\
    'environment': {                                                \n\
        'work_dir': '/tmp',                                         \n\
        'console_log_handlers': {},                                 \n\
        'daemon_log_handlers': {}                                   \n\
    },                                                              \n\
    'yuno': {                                                       \n\
        'autoplay': true,                                           \n\
        'required_services': [],                                    \n\
        'public_services': [],                                      \n\
        'service_descriptor': {},                                   \n\
        'realm_owner': 'test',                                      \n\
        'realm_id':    'test',                                      \n\
        'trace_levels': {}                                          \n\
    },                                                              \n\
    'services': [                                                   \n\
        {                                                           \n\
            'name': 'driver',                                       \n\
            'gclass': 'C_TEST_EDITLINE',                            \n\
            'default_service': true,                                \n\
            'autostart': true,                                      \n\
            'autoplay': true                                        \n\
        }                                                           \n\
    ]                                                               \n\
}                                                                   \n\
";

/***************************************************************
 *              Helpers
 ***************************************************************/
PRIVATE void check_int(const char *name, int got, int expected)
{
    if(got != expected) {
        printf("\nFAIL %-60s got %d expected %d\n", name, got, expected);
        s_result += -1;
    } else {
        printf("\nok   %-60s (%d)\n", name, got);
    }
}

PRIVATE void check_str(const char *name, const char *got, const char *expected)
{
    if(!got || strcmp(got, expected)!=0) {
        printf("\nFAIL %-60s got '%s' expected '%s'\n", name, got? got : "(null)", expected);
        s_result += -1;
    } else {
        printf("\nok   %-60s ('%s')\n", name, got);
    }
}

PRIVATE int count_cuts(void *h, int priority, const char *bf, size_t len)
{
    const char *cut = "Text longer than the edit line, cut";
    if(priority == LOG_WARNING && memmem(bf, len, cut, strlen(cut))) {
        s_cuts++;
    }
    return 0;
}

PRIVATE void press(hgobj gobj, gobj_event_t event, int times)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    for(int i=0; i<times; i++) {
        gobj_send_event(priv->editline, event, json_object(), gobj);
    }
}

PRIVATE void set_text(hgobj gobj, const char *text)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    gobj_send_event(priv->editline, EV_SETTEXT, json_pack("{s:s}", "text", text), gobj);
}

/*
 *  The line in edition. The caller owns the string (gbmem)
 */
PRIVATE char *get_text(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    json_t *kw = json_object();
    gobj_send_event(priv->editline, EV_GETTEXT, json_incref(kw), gobj);
    char *text = gbmem_strdup(kw_get_str(gobj, kw, "text", "", 0));
    JSON_DECREF(kw)
    return text;
}

PRIVATE void check_text(hgobj gobj, const char *name, const char *expected)
{
    char *text = get_text(gobj);
    check_str(name, text, expected);
    GBMEM_FREE(text)
}

PRIVATE int text_len(hgobj gobj)
{
    char *text = get_text(gobj);
    int len = (int)strlen(text);
    GBMEM_FREE(text)
    return len;
}

/*
 *  The lines of the history file, joined by '|'
 */
PRIVATE void check_file(const char *name, const char *expected)
{
    char bf[1024] = {0};
    FILE *file = fopen(HISTORY, "r");
    if(file) {
        size_t len = fread(bf, 1, sizeof(bf)-1, file);
        bf[len] = 0;
        fclose(file);
    }
    for(char *p = bf; *p; p++) {
        if(*p == '\n') {
            *p = '|';
        }
    }
    check_str(name, bf, expected);
}

PRIVATE void long_completion(
    hgobj gobj,
    const char *buf,
    editline_completions_t *lc,
    void *user_data
)
{
    char text[BUFFER_SIZE*4];
    memset(text, 'x', sizeof(text));
    text[sizeof(text)-1] = 0;
    editline_add_completion(lc, text, NULL);
}

PRIVATE void run_checks(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    check_int("the history is loaded", editline_history_count(priv->editline), 3);

    /*  1  */
    press(gobj, EV_EDITLINE_DEL_CHAR, 6);
    check_int("Del on an empty line leaves the history", editline_history_count(priv->editline), 3);

    /*  2  */
    set_text(gobj, "fourth");
    press(gobj, EV_EDITLINE_ENTER, 1);
    set_text(gobj, "");
    check_int("the line is entered", s_commands, 1);
    check_int("it is one more in the history", editline_history_count(priv->editline), 4);
    check_str("the last one", editline_history_get(priv->editline, 4), "fourth");
    check_file("the file has them all", "first|second|third|fourth|");
    press(gobj, EV_EDITLINE_PREV_HIST, 2);
    check_text(gobj, "the second of the history, by the arrow", "third");
    press(gobj, EV_EDITLINE_MOVE_START, 1);
    press(gobj, EV_EDITLINE_DEL_CHAR, 1);
    check_text(gobj, "Del on a line removes a char", "hird");
    set_text(gobj, "");

    /*  3  */
    press(gobj, EV_CLEAR_HISTORY, 1);
    check_int("no history", editline_history_count(priv->editline), 0);
    press(gobj, EV_EDITLINE_DEL_CHAR, 2);
    gobj_send_event(priv->editline, EV_KEYCHAR, json_pack("{s:i}", "char", 'a'), gobj);
    gobj_send_event(priv->editline, EV_KEYCHAR, json_pack("{s:i}", "char", 'b'), gobj);
    press(gobj, EV_EDITLINE_ENTER, 1);
    set_text(gobj, "");
    check_int("the line is entered", s_commands, 2);
    check_int("the first of the new history", editline_history_count(priv->editline), 1);
    check_file("the file has it", "ab|");

    /*  4  */
    set_text(gobj, "before");
    check_text(gobj, "a text", "before");
    set_text(gobj, "\xc3\xb1\xc3\xa1");
    check_text(gobj, "a text with nothing to insert", "");

    /*  5  */
    editline_set_completion_callback(priv->editline, long_completion, NULL);
    press(gobj, EV_EDITLINE_COMPLETE_LINE, 1);
    check_int("the completion is cut to the buffer", text_len(gobj), LINE_MAX_LEN);
    check_int("and it is said", s_cuts, 1);
    press(gobj, EV_EDITLINE_BACKSPACE, 1);
    check_int("a backspace takes one char", text_len(gobj), LINE_MAX_LEN - 1);
    editline_set_completion_callback(priv->editline, NULL, NULL);
}

/***************************************************************
 *              Framework Methods
 ***************************************************************/
PRIVATE void mt_create(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    priv->editline = gobj_create_pure_child(
        "editline",
        C_EDITLINE,
        json_pack("{s:s, s:s, s:b, s:i}",
            "prompt", "> ",
            "history_file", HISTORY,
            "use_ncurses", 0,
            "buffer_size", BUFFER_SIZE
        ),
        gobj
    );
}

PRIVATE int mt_start(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    gobj_start(priv->editline);
    return 0;
}

PRIVATE int mt_stop(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    gobj_stop(priv->editline);
    return 0;
}

PRIVATE int mt_play(hgobj gobj)
{
    gobj_post_event(gobj, EV_RUN_CHECKS, json_object(), gobj);  // with the loop running
    return 0;
}

/***************************************************************
 *              Actions
 ***************************************************************/
PRIVATE int ac_run_checks(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    run_checks(gobj);
    set_yuno_must_die();
    KW_DECREF(kw)
    return 0;
}

PRIVATE int ac_command(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    s_commands++;
    KW_DECREF(kw)
    return 0;
}

/***************************************************************
 *              GClass registration
 ***************************************************************/
PRIVATE sdata_desc_t attrs_table[] = {
    SDATA_END()
};

PRIVATE const GMETHODS gmt = {
    .mt_create = mt_create,
    .mt_start  = mt_start,
    .mt_stop   = mt_stop,
    .mt_play   = mt_play,
};

PRIVATE int register_c_test_editline(void)
{
    ev_action_t st_idle[] = {
        {EV_RUN_CHECKS, ac_run_checks, 0},
        {EV_COMMAND, ac_command, 0},
        {0, 0, 0}
    };
    states_t states[] = {
        {ST_IDLE, st_idle},
        {0, 0}
    };
    event_type_t event_types[] = {
        {EV_RUN_CHECKS, 0},
        {EV_COMMAND, 0},
        {0, 0}
    };
    hgclass gc = gclass_create(
        C_TEST_EDITLINE,
        event_types,
        states,
        &gmt,
        0,                          // lmt
        attrs_table,
        sizeof(PRIVATE_DATA),
        0,                          // authz_table
        0,                          // command_table
        0,                          // trace_level
        0                           // gclass_flag
    );
    return gc ? 0 : -1;
}

PRIVATE int register_yuno_and_more(void)
{
    int result = 0;
    result += register_c_editline();
    result += register_c_test_editline();
    return result;
}

/***************************************************************************
 *              Main
 ***************************************************************************/
int main(int argc, char *argv[])
{
    glog_init();
    gobj_log_add_handler("stdout", "stdout", LOG_OPT_ALL, 0);
    gobj_log_register_handler("count_cuts", 0, count_cuts, 0);
    gobj_log_add_handler("count_cuts", "count_cuts", LOG_OPT_UP_WARNING, 0);

    unsigned long memory_check_list[] = {0, 0};
    set_memory_check_list(memory_check_list);

    helper_quote2doublequote(fixed_config);
    helper_quote2doublequote(variable_config);

    FILE *file = fopen(HISTORY, "w");
    if(!file) {
        printf("FAIL cannot write %s\n", HISTORY);
        return -1;
    }
    fprintf(file, "first\nsecond\nthird\n");
    fclose(file);

    yuneta_setup(
        NULL,                   // persistent_attrs
        NULL,                   // command_parser
        NULL,                   // stats_parser
        NULL,                   // authz_checker
        NULL,                   // authentication_parser
        MEM_MAX_BLOCK,
        MEM_MAX_SYSTEM_MEMORY
    );

    int result = yuneta_entry_point(
        argc, argv,
        APP, APP_VERSION, APP_SUPPORT, APP_DOC, APP_DATETIME,
        fixed_config,
        variable_config,
        register_yuno_and_more,
        NULL                    // cleaning
    );

    unlink(HISTORY);

    size_t leaked = get_cur_system_memory();
    check_int("no memory leak", (int)leaked, 0);

    printf("\n%s: %s\n", APP, (s_result == 0 && result == 0) ? "PASS" : "FAIL");
    return (s_result != 0 || result != 0)? -1 : 0;
}
