/****************************************************************************
 *          MAIN.C
 *
 *          Main of test_c_agent_node_alerts
 *          Tests the table of alerts of a node and the text of its email
 *          (node_alerts.c). The agent that feeds it: tests/c/c_agent_alerts.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#define APP "test_c_agent_node_alerts"

#include <stdio.h>
#include <string.h>

#include <yunetas.h>
#include "node_alerts.h"

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE int global_result = 0;

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void ok_or_fail(int cond, const char *name)
{
    if(cond) {
        printf("ok   %s\n", name);
    } else {
        printf("FAIL %s\n", name);
        global_result += -1;
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void start(json_t *alerts, const char *yuno, const char *detail)
{
    node_alert_on(alerts, yuno, json_pack("{s:s, s:s, s:s, s:s, s:s, s:s}",
        "yuno_id", yuno,
        "yuno", yuno,
        "kind", "alert",
        "why", "disk_low",
        "id", "",
        "detail", detail
    ));
}

PRIVATE json_int_t field(json_t *alerts, const char *key, const char *name)
{
    json_t *jn = json_object_get(json_object_get(alerts, key), name);
    return json_is_boolean(jn)? json_is_true(jn) : json_integer_value(jn);
}

/***************************************************************************
 *  An email goes
 ***************************************************************************/
PRIVATE void mail(json_t *alerts)
{
    json_t *jn_email = node_alerts_email(alerts, "node1");
    node_alerts_mailed(alerts, json_object_get(jn_email, "said"));
    JSON_DECREF(jn_email)
}

/***************************************************************************
 *  The email of the table has every text of `texts`, in their order
 ***************************************************************************/
PRIVATE void check_email(json_t *alerts, const char *subject, const char **texts, const char *name)
{
    json_t *jn_email = node_alerts_email(alerts, "node1");
    const char *body = json_string_value(json_object_get(jn_email, "body"));
    const char *p = body;
    for(int i = 0; p && texts[i]; i++) {
        p = strstr(p, texts[i]);
        if(p) {
            p += strlen(texts[i]);
        }
    }
    BOOL ok = p && strcmp(json_string_value(json_object_get(jn_email, "subject")), subject)==0;
    if(!ok) {
        printf("%s\n%s\n", json_string_value(json_object_get(jn_email, "subject")), body? body : "no body");
    }
    ok_or_fail(ok, name);
    JSON_DECREF(jn_email)
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void test_table(void)
{
    json_t *alerts = json_object();

    ok_or_fail(!node_alerts_to_mail(alerts), "empty: nothing to mail");
    node_alert_off(alerts, "a");
    ok_or_fail(json_object_size(alerts)==0, "the end of an alert that is not there is nothing");

    start(alerts, "a", "one");
    json_object_set_new(json_object_get(alerts, "a"), "since", json_integer(1000));
    start(alerts, "a", "two");
    ok_or_fail(field(alerts, "a", "since")==1000 && field(alerts, "a", "times")==1,
        "an alert said again keeps its start, and is one");
    ok_or_fail(node_alerts_to_mail(alerts), "a start to mail");

    mail(alerts);
    ok_or_fail(!node_alerts_to_mail(alerts) && field(alerts, "a", "mailed")==1, "mailed, and it lasts");
    start(alerts, "a", "three");
    ok_or_fail(!node_alerts_to_mail(alerts), "said again after its email: nothing to mail");

    node_alert_off(alerts, "a");
    ok_or_fail(node_alerts_to_mail(alerts), "an end to mail");
    mail(alerts);
    ok_or_fail(json_object_size(alerts)==0, "its end mailed, it leaves the table");

    /*
     *  An email that did not go: "p" ended before it, "q" started, "r" was
     *  mailed before and ended, "s" was mailed before and lasts. After it "p"
     *  starts again, "q" ends and "t" is new. "u" lasted, and it left the table
     *  because it ended with nobody to mail.
     */
    json_t *others = json_object();
    start(others, "r", "one");
    start(others, "s", "one");
    mail(others);
    start(others, "p", "one");
    node_alert_off(others, "p");
    start(others, "q", "one");
    start(others, "u", "one");
    node_alert_off(others, "r");
    json_t *jn_email = node_alerts_email(others, "node1");
    json_t *said = json_object_get(jn_email, "said");
    ok_or_fail(json_object_size(said)==4 && !json_object_get(said, "s"),
        "an email says what no email said, and nothing else");
    node_alerts_mailed(others, said);
    ok_or_fail(!node_alerts_to_mail(others), "all said by the email");
    start(others, "p", "one");
    node_alert_off(others, "q");
    start(others, "t", "one");
    json_object_del(others, "u");
    node_alerts_not_mailed(others, said);
    ok_or_fail(field(others, "p", "mailed")==0 && field(others, "p", "times")==2 && field(others, "p", "until")==0,
        "not sent: an alert that started again has its 2 starts to mail");
    ok_or_fail(field(others, "q", "mailed")==0 && field(others, "q", "times")==1 && field(others, "q", "until")>0,
        "not sent: one that ended after it has its start and its end to mail");
    ok_or_fail(field(others, "r", "mailed")==1 && field(others, "r", "until")>0,
        "not sent: an end that it said is to mail again");
    ok_or_fail(field(others, "s", "mailed")==1 && field(others, "s", "until")==0,
        "not sent: one that lasts and an email said, as it was");
    ok_or_fail(field(others, "t", "mailed")==0 && field(others, "t", "times")==1,
        "not sent: one that started after it, as it was");
    ok_or_fail(!json_object_get(others, "u"),
        "not sent: one that lasted and left the table meanwhile does not come back");
    JSON_DECREF(jn_email)
    JSON_DECREF(others)

    start(alerts, "b", "one");
    node_alert_off(alerts, "b");
    start(alerts, "b", "one");
    node_alert_off(alerts, "b");
    ok_or_fail(field(alerts, "b", "times")==2 && node_alerts_to_mail(alerts),
        "two starts before the email: one row, 2 times");
    start(alerts, "c", "one");
    node_alerts_drop_ended(alerts);
    ok_or_fail(json_object_size(alerts)==1 && json_object_get(alerts, "c"), "with nobody to mail, the ended ones leave");

    char name[32];
    for(int i = 1; i <= 5; i++) {
        snprintf(name, sizeof(name), "e%d", i);
        start(alerts, name, "one");
        node_alert_off(alerts, name);
    }
    ok_or_fail(node_alerts_limit_ended(alerts, 5)==0 && json_object_size(alerts)==6, "5 that ended, and 5 can wait");
    ok_or_fail(node_alerts_limit_ended(alerts, 3)==2 && json_object_size(alerts)==4 &&
        json_object_get(alerts, "c") && !json_object_get(alerts, "e2") && json_object_get(alerts, "e3"),
        "3 can wait: the 2 oldest of the ones that ended leave, not the one that lasts");

    json_object_set_new(json_object_get(alerts, "e3"), "until", json_integer(3000));
    json_object_set_new(json_object_get(alerts, "e4"), "until", json_integer(1000));
    json_object_set_new(json_object_get(alerts, "e5"), "until", json_integer(2000));
    ok_or_fail(node_alerts_limit_ended(alerts, 1)==2 && json_object_get(alerts, "e3") &&
        !json_object_get(alerts, "e4") && !json_object_get(alerts, "e5"),
        "1 can wait: the last one that ended stays, although it started first");

    JSON_DECREF(alerts)
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void test_email(void)
{
    json_t *alerts = json_object();

    char name[32];
    for(int i = 1; i <= 12; i++) {
        snprintf(name, sizeof(name), "gate^%d", i);
        start(alerts, name, "less than 10% free");
    }
    start(alerts, "db^x", "other");
    check_email(alerts, "node1: 13 alerts started, 0 over",
        (const char *[]){
            "Node node1\n\nStarted:\n",
            "- gate^1, gate^2, gate^3, gate^4, gate^5, gate^6, gate^7, gate^8, gate^9, gate^10 and 2 more: "
            "alert (disk_low): less than 10% free\n  since ",
            "\n- db^x: alert (disk_low): other\n",
            "Alerts now: 13.",
            NULL
        },
        "the yunos with the same alert share a line, up to 10 named"
    );

    mail(alerts);
    for(int i = 1; i <= 12; i++) {
        snprintf(name, sizeof(name), "gate^%d", i);
        node_alert_off(alerts, name);
    }
    start(alerts, "x^1", "short");
    node_alert_off(alerts, "x^1");
    start(alerts, "x^1", "short");
    node_alert_off(alerts, "x^1");
    check_email(alerts, "node1: 1 alerts started, 13 over",
        (const char *[]){
            "Node node1\n\nStarted, and over now:\n- x^1: alert (disk_low): short\n  since ",
            ", over ",
            ", 2 times\n",
            "\nOver:\n- gate^1, gate^2, ",
            "Alerts now: 1.",
            NULL
        },
        "what started and ended before the email, and what ended"
    );
    JSON_DECREF(alerts)

    /*
     *  More lines than the email takes
     */
    alerts = json_object();
    for(int i = 1; i <= 130; i++) {
        snprintf(name, sizeof(name), "y^%d", i);
        start(alerts, name, name);
    }
    check_email(alerts, "node1: 100 alerts started, 0 over",
        (const char *[]){"- y^100: ", "- ... and 30 more, in the next email\n", "Alerts now: 130.", NULL},
        "100 lines, and how many are left out"
    );
    mail(alerts);
    ok_or_fail(node_alerts_to_mail(alerts) && field(alerts, "y^100", "mailed")==1 && field(alerts, "y^101", "mailed")==0,
        "the ones left out are not mailed");
    node_alert_off(alerts, "y^1");
    node_alert_off(alerts, "y^130");
    check_email(alerts, "node1: 30 alerts started, 2 over",
        (const char *[]){"Started:\n- y^101: ", "- y^129: ", "Started, and over now:\n- y^130: ", "Over:\n- y^1: ",
            "Alerts now: 128.", NULL},
        "and the next email says them"
    );
    mail(alerts);
    ok_or_fail(!node_alerts_to_mail(alerts) && json_object_size(alerts)==128, "all of them said");
    JSON_DECREF(alerts)

    /*
     *  The alerts of other nodes, that a control center says, are the ones that do not fit
     */
    alerts = json_object();
    for(int i = 1; i <= 110; i++) {
        snprintf(name, sizeof(name), "n^%d", i);
        start(alerts, name, name);
        json_object_set_new(json_object_get(alerts, name), "why", json_string("node_alert"));
    }
    start(alerts, "db^x", "of this node");
    check_email(alerts, "node1: 100 alerts started, 0 over",
        (const char *[]){"Started:\n- db^x: ", "- n^1: ", "- n^99: ", "- ... and 11 more, in the next email\n", NULL},
        "the alerts of this node go before the ones of other nodes"
    );
    JSON_DECREF(alerts)
}

/***************************************************************************
 *
 ***************************************************************************/
int main(int argc, char *argv[])
{
    gbmem_setup(
        0,          // mem_max_block, the default
        0           // mem_max_system_memory, the default
    );

    sys_malloc_fn_t malloc_func;
    sys_free_fn_t free_func;

    gbmem_get_json_allocators(&malloc_func, &free_func);
    json_set_alloc_funcs(malloc_func, free_func);

    gobj_start_up(
        argc,
        argv,
        NULL,   // jn_global_settings
        NULL,   // persistent_attrs
        NULL,   // global_command_parser
        NULL,   // global_stats_parser
        NULL,   // global_authz_checker
        NULL    // global_authentication_parser
    );

    gobj_log_add_handler("stdout", "stdout", LOG_OPT_ALL, 0);

    test_table();
    test_email();

    gobj_end();

    if(get_cur_system_memory() != 0) {
        printf("FAIL system memory not free: %lu\n", (unsigned long)get_cur_system_memory());
        print_track_mem();
        global_result += -1;
    }

    printf("\n%s: %s\n", APP, global_result == 0 ? "PASS" : "FAIL");
    return global_result == 0 ? 0 : -1;
}
