/****************************************************************************
 *          test_encrypted_attrs.c
 *
 *          The secrets that a service saves (its persistent attributes
 *          flagged SDF_SECRET), encrypted in their file when the yuno has
 *          persistent_attrs_keys_file (dbsimple.c). In one process: a load
 *          of the attributes is what a start of the yuno does.
 *
 *            1. With no file of keys: the secret goes in clear, as always.
 *            2. With one: the load encrypts what is in clear, the attribute
 *               has its value, and what is no secret stays in clear.
 *            3. A save encrypts, and the next load gives the value back. A
 *               secret with no value stays as it is.
 *            4. After a rotation of the keys, the load encrypts again with
 *               the new key, once.
 *            5. The value of another attribute does not open in this one.
 *            6. The keys are not there: the secret is not loaded and stays in
 *               the file. A save of every attribute does not replace it. A
 *               save of the secret is refused, and nothing is in clear. The
 *               keys come back: it loads.
 *            7. The yuno has no file of keys any more: the same, and the way
 *               back to clear is remove-persistent-attrs.
 *            8. The keys are lost for ever and there are others: the secret
 *               is given again, and it is saved.
 *            9. A file in clear while the keys are not there: it loads, and
 *               the next save encrypts it when they are.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include <limits.h>
#include <sys/stat.h>

#include <yunetas.h>
#include <timeranger2.h>

#define APP             "test_encrypted_attrs"
#define APP_VERSION     "1.0.0"
#define APP_SUPPORT     "<support@artgins.com>"
#define APP_DOC         "The secret persistent attributes, encrypted in their file"
#define APP_DATETIME    ""

#define MEM_MAX_BLOCK           0
#define MEM_MAX_SYSTEM_MEMORY   0

#define WORK_DIR        "/tmp/test_encrypted_attrs"
#define KEYS_FILE       WORK_DIR "/secrets.keys"
#define KEYS_AWAY       WORK_DIR "/secrets.keys.away"
#define HOLDER          "secrets-holder"

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE int s_result = 0;       // read after entry_point
PRIVATE char s_path[PATH_MAX];  // the file of the attributes
PRIVATE const char *s_watch = NULL;
PRIVATE int s_watch_seen = 0;
PRIVATE int s_errors = 0;       // of the step

GOBJ_DEFINE_GCLASS(C_TEST_DRIVER);
GOBJ_DEFINE_GCLASS(C_TEST_HOLDER);

typedef struct {
    hgobj timer;
} PRIVATE_DATA;

/***************************************************************
 *              Config (single quotes -> double at runtime)
 ***************************************************************/
PRIVATE char fixed_config[]= "\
{                                                                   \n\
    'yuno': {                                                       \n\
        'yuno_role': 'test_encrypted_attrs',                        \n\
        'tags': ['test', 'yunetas']                                 \n\
    }                                                               \n\
}                                                                   \n\
";
PRIVATE char variable_config[]= "\
{                                                                   \n\
    'environment': {                                                \n\
        'work_dir': '/tmp',                                         \n\
        'domain_dir': 'test_encrypted_attrs',                       \n\
        'console_log_handlers': {},                                 \n\
        'daemon_log_handlers': {}                                   \n\
    },                                                              \n\
    'yuno': {                                                       \n\
        'autoplay': true,                                           \n\
        'required_services': [],                                    \n\
        'public_services': [],                                      \n\
        'service_descriptor': {},                                   \n\
        'realm_owner': 'test',                                      \n\
        'realm_id':    'test_encrypted_attrs',                      \n\
        'trace_levels': {}                                          \n\
    },                                                              \n\
    'services': [                                                   \n\
        {                                                           \n\
            'name': 'driver',                                       \n\
            'gclass': 'C_TEST_DRIVER',                              \n\
            'default_service': true,                                \n\
            'autostart': true,                                      \n\
            'autoplay': true                                        \n\
        },                                                          \n\
        {                                                           \n\
            'name': 'secrets-holder',                               \n\
            'gclass': 'C_TEST_HOLDER',                              \n\
            'autostart': false                                      \n\
        }                                                           \n\
    ]                                                               \n\
}                                                                   \n\
";

/***************************************************************
 *              Helpers
 ***************************************************************/
PRIVATE void check(const char *what, BOOL ok)
{
    printf("%s %s\n", ok? "ok  " : "FAIL", what);
    if(!ok) {
        s_result = -1;
    }
}

PRIVATE int capture_logs(void *v, int priority, const char *bf, size_t len)
{
    if(priority <= LOG_ERR) {
        s_errors++;
    }
    if(s_watch && strstr(bf, s_watch)) {
        s_watch_seen++;
    }
    return 0;
}

/*
 *  A step: the message that it must log, once (NULL: none), and how many
 *  ERRORs in all
 */
PRIVATE void expect(const char *msg)
{
    s_watch = msg;
    s_watch_seen = 0;
    s_errors = 0;
}

PRIVATE void check_logs(const char *what, int errors)
{
    char text[256];
    if(s_watch) {
        snprintf(text, sizeof(text), "%s: it says '%.80s'", what, s_watch);
        check(text, s_watch_seen == 1);
    }
    snprintf(text, sizeof(text), "%s: %d errors (%d)", what, errors, s_errors);
    check(text, s_errors == errors);
    expect(NULL);
}

PRIVATE json_t *saved_attrs(void)
{
    json_t *jn = json_load_file(s_path, 0, 0);
    return jn? jn : json_object();
}

PRIVATE BOOL file_has(const char *text)
{
    char bf[4096];
    FILE *file = fopen(s_path, "r");
    if(!file) {
        return FALSE;
    }
    size_t len = fread(bf, 1, sizeof(bf) - 1, file);
    fclose(file);
    bf[len] = 0;
    return strstr(bf, text)? TRUE : FALSE;
}

PRIVATE BOOL is_sealed(const char *attr)
{
    json_t *jn = saved_attrs();
    BOOL sealed = tranger2_is_sealed_value(json_object_get(jn, attr));
    JSON_DECREF(jn)
    return sealed;
}

PRIVATE size_t sealed_size(const char *attr)
{
    json_t *jn = saved_attrs();
    size_t size = json_string_length(json_object_get(json_object_get(jn, attr), "__sealed__"));
    JSON_DECREF(jn)
    return size;
}

/*
 *  The version of the key of a saved secret: the bytes 2 and 3 of its frame
 */
PRIVATE int key_version_of(const char *attr)
{
    json_t *jn = saved_attrs();
    json_t *jn_text = json_object_get(json_object_get(jn, attr), "__sealed__");
    int version = 0;
    gbuffer_t *gbuf = jn_text?
        gbuffer_base64_to_binary(json_string_value(jn_text), json_string_length(jn_text)) : NULL;
    if(gbuf && gbuffer_leftbytes(gbuf) > 4) {
        const uint8_t *p = gbuffer_cur_rd_pointer(gbuf);
        version = (p[2] << 8) | p[3];
    }
    GBUFFER_DECREF(gbuf)
    JSON_DECREF(jn)
    return version;
}

PRIVATE void write_attrs_file(const char *text)
{
    unlink(s_path);
    FILE *file = fopen(s_path, "w");
    if(file) {
        fputs(text, file);
        fclose(file);
        chmod(s_path, 0600);
    }
}

/*
 *  What the yuno says of a saved secret (EV_YUNO_SECRETS), "" when it says
 *  nothing: the agent shows it
 */
PRIVATE BOOL state_is(const char *attr, const char *state)
{
    json_t *jn_states = json_object_get(gobj_read_json_attr(gobj_yuno(), "saved_secrets"), HOLDER);
    const char *said = json_string_value(json_object_get(jn_states, attr));
    return strcmp(said? said : "", state) == 0;
}

PRIVATE hgobj holder(void)
{
    return gobj_find_service(HOLDER, TRUE);
}

PRIVATE void use_keys(const char *path)
{
    gobj_write_str_attr(gobj_yuno(), "persistent_attrs_keys_file", path);
}

/*
 *  What a start of the yuno does: the attributes of the configuration, and
 *  over them the saved ones
 */
PRIVATE void start_again(const char *of_config)
{
    gobj_write_str_attr(holder(), "password", of_config);
    gobj_write_str_attr(holder(), "admin_token", "");
    gobj_write_str_attr(holder(), "note", "");
    gobj_load_persistent_attrs(holder(), 0);
}

PRIVATE BOOL password_is(const char *text)
{
    return strcmp(gobj_read_str_attr(holder(), "password"), text) == 0;
}

/***************************************************************
 *              The steps
 ***************************************************************/
PRIVATE void run_steps(hgobj gobj)
{
    yuneta_realm_file(s_path, sizeof(s_path), "data",
        "C_TEST_HOLDER-" HOLDER "-persistent-attrs.json", TRUE
    );
    json_t *jn_info = tranger2_keys_file_create(gobj, KEYS_FILE);
    check("a file of keys", jn_info != NULL);
    JSON_DECREF(jn_info)

    /*-------------------------------*
     *  1. No file of keys
     *-------------------------------*/
    expect(NULL);
    gobj_write_str_attr(holder(), "password", "clear-1");
    gobj_write_str_attr(holder(), "note", "a note");
    check("1. no keys: saved", gobj_save_persistent_attrs(holder(), json_pack("[s,s]", "password", "note")) == 0);
    check("1. no keys: in clear", file_has("clear-1"));
    start_again("");
    check("1. no keys: loaded", password_is("clear-1"));
    check("1. no keys: in clear after the load", file_has("clear-1"));
    check_logs("1. no keys", 0);

    /*-------------------------------*
     *  2. The load encrypts
     *-------------------------------*/
    use_keys(KEYS_FILE);
    expect("Secrets of the persistent attrs encrypted in their file");
    start_again("");
    check("2. the first load with keys: the attribute has its value", password_is("clear-1"));
    check("2. the first load with keys: encrypted", is_sealed("password") && !file_has("clear-1"));
    check("2. what is no secret stays in clear", file_has("a note"));
    check_logs("2. the first load with keys", 0);
    struct stat st = {0};
    check("2. the file is 0600", stat(s_path, &st) == 0 && (st.st_mode & 07777) == 0600);
    ino_t ino = st.st_ino;
    start_again("");
    check("2. the second load: the value", password_is("clear-1"));
    check("2. the second load writes nothing", stat(s_path, &st) == 0 && st.st_ino == ino);
    check_logs("2. the second load", 0);

    json_t *jn_list = gobj_list_persistent_attrs(holder(), 0);
    char *shown = json_dumps(jn_list, 0);
    check("2. list-persistent-attrs shows a mask", shown && strstr(shown, "********") && !strstr(shown, "__sealed__"));
    GBMEM_FREE(shown)
    JSON_DECREF(jn_list)

    /*-------------------------------*
     *  3. The save encrypts
     *-------------------------------*/
    gobj_write_str_attr(holder(), "password", "second-2");
    check("3. a save: done", gobj_save_persistent_attrs(holder(), json_string("password")) == 0);
    check("3. a save: encrypted", is_sealed("password") && !file_has("second-2"));
    check("3. a save of one keeps the others", file_has("a note"));
    start_again("");
    check("3. a save: the next load gives it back", password_is("second-2"));
    size_t size_of_short = sealed_size("password");
    gobj_write_str_attr(holder(), "password", "second-2 and longer");
    gobj_save_persistent_attrs(holder(), json_string("password"));
    check("3. a save: its size does not say the length of the password",
        size_of_short > 0 && sealed_size("password") == size_of_short);
    gobj_write_str_attr(holder(), "password", "second-2");
    check("3. a save of every attribute", gobj_save_persistent_attrs(holder(), 0) == 0);
    check("3. a save of every attribute: encrypted", is_sealed("password"));
    check("3. a secret with no value is not encrypted", !is_sealed("admin_token"));
    start_again("");
    check("3. and the load after it", password_is("second-2"));
    check_logs("3. a save", 0);

    /*-------------------------------*
     *  4. A rotation
     *-------------------------------*/
    check("4. encrypted with the key 1", key_version_of("password") == 1);
    jn_info = tranger2_keys_file_rotate(gobj, KEYS_FILE);
    check("4. a rotation", jn_info != NULL);
    JSON_DECREF(jn_info)
    expect("Secrets of the persistent attrs encrypted in their file");
    start_again("");
    check("4. after the rotation: the value", password_is("second-2"));
    check("4. after the rotation: encrypted with the key 2", key_version_of("password") == 2);
    check_logs("4. after the rotation", 0);
    stat(s_path, &st);
    ino = st.st_ino;
    start_again("");
    check("4. only once", password_is("second-2") && stat(s_path, &st) == 0 && st.st_ino == ino);
    check_logs("4. only once", 0);

    /*-------------------------------*
     *  5. Moved to another name
     *-------------------------------*/
    json_t *jn_saved = saved_attrs();
    json_t *jn_moved = json_deep_copy(jn_saved);
    json_object_set(jn_moved, "admin_token", json_object_get(jn_saved, "password"));
    char *text = json_dumps(jn_moved, 0);
    write_attrs_file(text);
    GBMEM_FREE(text)
    expect("Encrypted secret of the persistent attrs NOT loaded");
    start_again("");
    check("5. a value of another attribute does not open", empty_string(gobj_read_str_attr(holder(), "admin_token")));
    check("5. and the one that is in its place does", password_is("second-2"));
    check_logs("5. moved", 1);
    text = json_dumps(jn_saved, 0);
    write_attrs_file(text);
    GBMEM_FREE(text)
    JSON_DECREF(jn_moved)
    JSON_DECREF(jn_saved)

    /*-------------------------------*
     *  6. The keys are not there
     *-------------------------------*/
    rename(KEYS_FILE, KEYS_AWAY);
    expect("Encrypted secret of the persistent attrs NOT loaded");
    start_again("of the configuration");
    check("6. no file: not loaded", password_is("of the configuration"));
    check("6. no file: it stays in the file", is_sealed("password"));
    check("6. no file: the yuno says it", state_is("password", "locked"));
    check_logs("6. no file", 2);        // the file of keys too

    expect("left as it is by a save of every attr");
    gobj_write_str_attr(holder(), "note", "another note");
    check("6. a save of every attribute: done", gobj_save_persistent_attrs(holder(), 0) == 0);
    check("6. a save of every attribute: the secret stays", key_version_of("password") == 2);
    check("6. a save of every attribute: the rest is saved", file_has("another note"));
    check_logs("6. a save of every attribute", 0);

    gobj_write_str_attr(holder(), "note", "a third note");
    check("6. a save of another attribute: done",
        gobj_save_persistent_attrs(holder(), json_string("note")) == 0 && file_has("a third note"));
    check("6. a save of another attribute: the secret stays", key_version_of("password") == 2);
    check("6. another attribute removed: done",
        gobj_remove_persistent_attrs(holder(), json_string("note")) == 0 && !file_has("a third note"));
    check("6. another attribute removed: the secret stays", key_version_of("password") == 2);
    check("6. and it is locked yet", state_is("password", "locked"));
    check_logs("6. another attribute", 0);

    expect("never written in clear while the yuno has persistent_attrs_keys_file");
    gobj_write_str_attr(holder(), "password", "third-3");
    check("6. a save of the secret: refused", gobj_save_persistent_attrs(holder(), json_string("password")) < 0);
    check("6. a save of the secret: nothing in clear", !file_has("third-3") && key_version_of("password") == 2);
    check_logs("6. a save of the secret", 2);

    /*
     *  The keys are back and the yuno did not start again: its attribute is
     *  not the secret of the file
     */
    rename(KEYS_AWAY, KEYS_FILE);
    const char *in_memory[] = {"", "of the configuration", 0};
    for(int i = 0; in_memory[i]; i++) {
        expect("left as it is by a save of every attr");
        gobj_write_str_attr(holder(), "password", in_memory[i]);
        check("6. the keys come back, a save of every attribute: done", gobj_save_persistent_attrs(holder(), 0) == 0);
        check("6. the keys come back, a save of every attribute: the secret stays", key_version_of("password") == 2);
        check("6. the keys come back, a save of every attribute: locked yet", state_is("password", "locked"));
        check_logs("6. the keys come back, a save of every attribute", 0);
    }
    start_again("of the configuration");
    check("6. the keys come back: loaded", password_is("second-2") && state_is("password", "encrypted"));
    check("6. the keys come back: and a save of every attribute saves it",
        gobj_save_persistent_attrs(holder(), 0) == 0 && is_sealed("password"));
    start_again("");
    check("6. the keys come back: loaded again", password_is("second-2"));
    check_logs("6. the keys come back", 0);

    /*-------------------------------*
     *  7. No file of keys configured
     *-------------------------------*/
    use_keys("");
    expect("set its persistent_attrs_keys_file again and start the yuno");
    start_again("");
    check("7. keys taken away: not loaded", password_is("") && state_is("password", "locked"));
    check_logs("7. keys taken away", 1);
    expect("To save it in clear, remove-persistent-attrs of it first");
    gobj_write_str_attr(holder(), "password", "fourth-4");
    check("7. a save of the secret: refused", gobj_save_persistent_attrs(holder(), json_string("password")) < 0);
    check("7. a save of the secret: not in clear", !file_has("fourth-4") && is_sealed("password"));
    check_logs("7. a save of the secret", 1);
    check("7. remove-persistent-attrs", gobj_remove_persistent_attrs(holder(), json_string("password")) == 0);
    check("7. and nothing is said of it", state_is("password", ""));
    check("7. and the save is in clear",
        gobj_save_persistent_attrs(holder(), json_string("password")) == 0 && file_has("fourth-4") &&
        state_is("password", "plain"));
    check_logs("7. the way back", 0);

    /*-------------------------------*
     *  8. The keys are lost
     *-------------------------------*/
    use_keys(KEYS_FILE);
    start_again("");
    check("8. encrypted again", password_is("fourth-4") && key_version_of("password") == 2);
    unlink(KEYS_FILE);
    jn_info = tranger2_keys_file_create(gobj, KEYS_FILE);
    check("8. other keys", jn_info != NULL);
    JSON_DECREF(jn_info)
    expect("Encrypted secret of the persistent attrs NOT loaded");
    start_again("");
    check("8. other keys: not loaded", password_is("") && state_is("password", "locked"));
    check_logs("8. other keys", 1);
    gobj_write_str_attr(holder(), "password", "fifth-5");
    check("8. the secret given again: saved",
        gobj_save_persistent_attrs(holder(), json_string("password")) == 0 && state_is("password", "encrypted"));
    start_again("");
    check("8. the secret given again: loaded", password_is("fifth-5") && key_version_of("password") == 1);
    check_logs("8. the secret given again", 0);

    /*-------------------------------*
     *  9. In clear, and no keys yet
     *-------------------------------*/
    write_attrs_file("{\"password\": \"clear-6\", \"note\": \"n\"}");
    rename(KEYS_FILE, KEYS_AWAY);
    expect("loaded, and NOT encrypted: its file is left as it was");
    start_again("");
    check("9. in clear and no keys: loaded", password_is("clear-6"));
    check("9. in clear and no keys: the file is left", file_has("clear-6"));
    check_logs("9. in clear and no keys", 2);
    rename(KEYS_AWAY, KEYS_FILE);
    check("9. the next save, of another attribute", gobj_save_persistent_attrs(holder(), json_string("note")) == 0);
    check("9. encrypts it", is_sealed("password") && !file_has("clear-6"));
    start_again("");
    check("9. and it loads", password_is("clear-6"));
    check_logs("9. the next save", 0);

    /*-------------------------------*
     *  10. A file of keys that is not one
     *-------------------------------*/
    rename(KEYS_FILE, KEYS_AWAY);
    FILE *file = fopen(KEYS_FILE, "w");
    if(file) {
        fputs("{\"keys\": 1}", file);
        fclose(file);
        chmod(KEYS_FILE, 0600);
    }
    expect("Encrypted secret of the persistent attrs NOT loaded");
    start_again("");
    check("10. not a file of keys: not loaded", password_is("") && state_is("password", "locked"));
    check_logs("10. not a file of keys", 2);
    rename(KEYS_AWAY, KEYS_FILE);

    /*-------------------------------*
     *  11. An encrypted value in an attribute that is no secret
     *-------------------------------*/
    write_attrs_file("{\"note\": {\"__sealed__\": \"AAAA\"}}");
    expect("Encrypted value of a persistent attr that is not a secret, NOT loaded");
    start_again("");
    check("11. not loaded as a text", empty_string(gobj_read_str_attr(holder(), "note")));
    check("11. a save of every attribute: done", gobj_save_persistent_attrs(holder(), 0) == 0);
    check("11. a save of every attribute: it stays", is_sealed("note"));
    check_logs("11. an encrypted value that is no secret", 1);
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
    set_timeout(priv->timer, 100);
    return 0;
}

PRIVATE int mt_stop(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    clear_timeout(priv->timer);
    return 0;
}

/***************************************************************
 *              Actions
 ***************************************************************/
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    run_steps(gobj);
    set_yuno_must_die();
    KW_DECREF(kw)
    return 0;
}

/***************************************************************
 *              GClass
 ***************************************************************/
PRIVATE sdata_desc_t driver_attrs_table[] = {
SDATA_END()
};

PRIVATE sdata_desc_t holder_attrs_table[] = {
/*-ATTR-type------------name----------------flag------------------------------default-description---------- */
SDATA (DTP_STRING,      "password",         SDF_WR|SDF_PERSIST|SDF_SECRET,    "",     "A secret"),
SDATA (DTP_STRING,      "admin_token",      SDF_WR|SDF_PERSIST|SDF_SECRET,    "",     "Another secret"),
SDATA (DTP_STRING,      "note",             SDF_WR|SDF_PERSIST,               "",     "Not a secret"),
SDATA_END()
};

PRIVATE int register_gclasses(void)
{
    static const GMETHODS gmt = {
        .mt_create = mt_create,
        .mt_start = mt_start,
        .mt_stop = mt_stop,
    };
    static const GMETHODS gmt_holder = {
        0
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
    event_type_t holder_event_types[] = {
        {0, 0}
    };
    ev_action_t holder_st_idle[] = {
        {0, 0, 0}
    };
    states_t holder_states[] = {
        {ST_IDLE,   holder_st_idle},
        {0, 0}
    };

    if(!gclass_create(C_TEST_DRIVER, event_types, states, &gmt, 0, driver_attrs_table,
            sizeof(PRIVATE_DATA), 0, 0, 0, 0)) {
        return -1;
    }
    if(!gclass_create(C_TEST_HOLDER, holder_event_types, holder_states, &gmt_holder, 0, holder_attrs_table,
            0, 0, 0, 0, 0)) {
        return -1;
    }
    return 0;
}

/***************************************************************************
 *              Main
 ***************************************************************************/
int main(int argc, char *argv[])
{
    glog_init();
    gobj_log_register_handler("capture_logs", 0, capture_logs, 0);
    gobj_log_add_handler("capture_logs", "capture_logs", LOG_OPT_ALL, 0);
    gobj_log_add_handler("stdout", "stdout", LOG_OPT_ALL, 0);

    unsigned long memory_check_list[] = {0, 0};
    set_memory_check_list(memory_check_list);

    if(access(WORK_DIR, F_OK) == 0) {
        rmrdir(WORK_DIR);
    }

    helper_quote2doublequote(fixed_config);
    helper_quote2doublequote(variable_config);

    yuneta_setup(
        NULL,                   // persistent_attrs, default internal dbsimple
        command_parser,         // command_parser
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
        register_gclasses,
        NULL                    // cleaning
    );

    check("no memory leak", get_cur_system_memory() == 0);
    if(s_result == 0 && result == 0) {
        rmrdir(WORK_DIR);   // a failed run leaves its files to look at
    }
    printf("\n%s: %s\n", APP, (s_result == 0 && result == 0) ? "PASS" : "FAIL");
    return (s_result != 0 || result != 0)? -1 : 0;
}
