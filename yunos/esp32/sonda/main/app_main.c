/****************************************************************************
 *          app_main.c
 *
 *          Sonda: a yuno for the ESP32, the entry point of ESP-IDF
 *
 *          In Linux yuneta_entry_point() makes this work. In the ESP32 each
 *          yuno does it here: the memory, the gobj system, the gclasses, the
 *          yuno and its services.
 *
 *          Copyright (c) 2023 Niyamaka.
 *          Copyright (c) 2027, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>

#include <esp_debug_helpers.h>

#include <gobj.h>
#include <gbmem.h>
#include <glogger.h>
#include <helpers.h>
#include <command_parser.h>
#include <stats_parser.h>
#include <log_udp_handler.h>

#include <c_timer.h>
#include <c_esp_yuno.h>
#include <c_esp_ethernet.h>
#include <c_esp_wifi.h>
#include <c_esp_transport.h>
#include <esp_persistent.h>
#include <c_prot_tcp4h.h>
#include <c_prot_http_cl.h>
#include <c_ievent_cli.h>
#include <c_ota.h>

#include "c_sonda.h"

/***************************************************************
 *              Constants
 ***************************************************************/
#define APP_NAME        "esp_sonda"
#define APP_DOC         "Read a temperature probe and send the readings to a gate"
#define APP_VERSION     "2.0.0"
#define APP_DATETIME    __DATE__ " " __TIME__

#define NODE_OWNER      "example"
#define REALM_ID        "sonda.example.esp"
#define REALM_OWNER     "example"
#define REALM_ROLE      "sonda"
#define REALM_NAME      "example"
#define REALM_ENV       "esp"
#define YUNO_ID         "1"
#define YUNO_NAME       "example"

#define MEM_MAX_BLOCK           (16*1024L)
#define MEM_MAX_SYSTEM_MEMORY   (120*1024L)

/***************************************************************
 *              Data
 ***************************************************************/
/*
 *  The persistent attributes are in the NVS, the partition `nvs`
 */
PRIVATE const persistent_attrs_t persistent_attrs = {
    .startup    = dbesp_startup_persistent_attrs,
    .end        = dbesp_end_persistent_attrs,
    .load       = dbesp_load_persistent_attrs,
    .save       = dbesp_save_persistent_attrs,
    .remove     = dbesp_remove_persistent_attrs,
    .list       = dbesp_list_persistent_attrs,
};

#ifdef CONFIG_SONDA_CA_CERT
extern const char ca_pem[] asm("_binary_ca_pem_start");     // main/ca.pem
#else
PRIVATE const char ca_pem[] = "";   // every secure connection is refused
#endif

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void show_backtrace(loghandler_fwrite_fn_t fwrite_fn, void *h)
{
    esp_backtrace_print(100);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void register_gclasses(void)
{
    register_c_timer();
    register_c_esp_yuno();
    register_c_esp_ethernet();
    register_c_esp_wifi();
    register_c_esp_transport();
    register_c_prot_tcp4h();
    register_c_prot_http_cl();
    register_c_ievent_cli();
    register_c_ota();
    register_c_sonda();
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE hgobj create_yuno(void)
{
    json_t *kw_yuno = json_pack(
        "{s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s}",
        "process",      APP_NAME,
        "hostname",     get_hostname(),
        "node_uuid",    node_uuid(),
        "node_owner",   NODE_OWNER,
        "realm_id",     REALM_ID,
        "realm_owner",  REALM_OWNER,
        "realm_role",   REALM_ROLE,
        "realm_name",   REALM_NAME,
        "realm_env",    REALM_ENV,
        "yuno_id",      YUNO_ID,
        "yuno_role",    APP_NAME,
        "yuno_name",    YUNO_NAME,
        "yuno_version", APP_VERSION,
        "appName",      APP_NAME,
        "appDesc",      APP_DOC,
        "appDate",      APP_DATETIME,
        "url_udp_log",  CONFIG_SONDA_URL_UDP_LOG
    );
    return gobj_create_yuno(YUNO_NAME, C_YUNO, kw_yuno);
}

/***************************************************************************
 *  The link with the control center, and the OTA that it orders.
 *  Who is in this link commands the yuno and changes its firmware, so it is
 *  only tcp4hs, with the server verified.
 *  Nobody starts the link here: the default service does when it is played.
 *  Return the OTA, to start it, or NULL.
 ***************************************************************************/
#ifdef CONFIG_SONDA_JWT_CONTROLCENTER
PRIVATE hgobj create_remote_management(hgobj yuno)
{
    char schema[16];
    get_url_schema(yuno, CONFIG_SONDA_URL_CONTROLCENTER, schema, sizeof(schema));
    if(strcmp(schema, "tcp4hs")!=0) {
        gobj_log_error(yuno, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "No control center: its url must be tcp4hs",
            "url",          "%s", CONFIG_SONDA_URL_CONTROLCENTER,
            NULL
        );
        return NULL;
    }

    json_t *kw_controlcenter = json_pack("{s:s, s:s, s:s, s:s, s:s}",
        "url", CONFIG_SONDA_URL_CONTROLCENTER,
        "jwt", CONFIG_SONDA_JWT_CONTROLCENTER,
        "cert_pem", ca_pem,
        "remote_yuno_role", "controlcenter",
        "remote_yuno_service", "controlcenter"
    );
    gobj_create_service("controlcenter_c", C_IEVENT_CLI, kw_controlcenter, yuno);

    return gobj_create_service("ota", C_OTA, json_pack("{s:s}", "cert_pem", ca_pem), yuno);
}
#endif

/***************************************************************************
 *  Runs in the loop of the yuno, as all the code of the gobjs.
 *  The yuno plays the default service when it has network and time.
 ***************************************************************************/
PRIVATE void start_yuno(void *arg)
{
    hgobj ota = arg;

    gobj_start(gobj_yuno());
    gobj_start(gobj_default_service());
    if(ota) {
        gobj_start(ota);
    }
    gobj_play(gobj_yuno());
}

/***************************************************************************
 *      Entry Point
 ***************************************************************************/
void app_main(void)
{
    /*
     *  Memory: every allocation goes through gbmem, the json too
     */
    sys_malloc_fn_t malloc_func;
    sys_free_fn_t free_func;

    gbmem_setup(MEM_MAX_BLOCK, MEM_MAX_SYSTEM_MEMORY);
    gbmem_get_json_allocators(&malloc_func, &free_func);
    json_set_alloc_funcs(malloc_func, free_func);

    /*
     *  gobj system
     */
    set_show_backtrace_fn(show_backtrace);
    gobj_start_up(
        0,
        NULL,
        NULL,               // jn_global_settings
        &persistent_attrs,
        command_parser,
        stats_parser,
        NULL,               // authz_checker
        NULL                // authentication_parser
    );

    /*
     *  Logs: the serial port, and by UDP when there is network
     */
    gobj_log_add_handler("stdout", "stdout", LOG_OPT_ALL, 0);
    udpc_start_up(APP_NAME, node_uuid(), 0);
    gobj_log_register_handler("udp", udpc_close, udpc_write, udpc_fwrite);

    register_gclasses();

    /*
     *  The yuno and its services
     */
    hgobj yuno = create_yuno();

    json_t *kw_sonda = json_pack("{s:s, s:s, s:s, s:i}",
        "url_gate", CONFIG_SONDA_URL_GATE,
        "jwt", CONFIG_SONDA_JWT_GATE,
        "cert_pem", ca_pem,
        "timeout_reading", CONFIG_SONDA_TIMEOUT_READING
    );
    gobj_create_default_service("sonda", C_SONDA, kw_sonda, yuno);

    hgobj ota = NULL;
#ifdef CONFIG_SONDA_JWT_CONTROLCENTER
    ota = create_remote_management(yuno);
#endif

    /*
     *  Traces. Uncomment what you need
     */
    gobj_set_gclass_trace(gclass_find_by_name(C_ESP_TRANSPORT), "connections", TRUE);
    // gobj_set_gclass_trace(gclass_find_by_name(C_SONDA), "messages", TRUE);
    // gobj_set_gclass_trace(gclass_find_by_name(C_SONDA), "readings", TRUE);
    // gobj_set_gclass_trace(gclass_find_by_name(C_IEVENT_CLI), "ievents", TRUE);
    // gobj_set_gclass_trace(gclass_find_by_name(C_ESP_TRANSPORT), "traffic", TRUE);
    // gobj_set_global_trace("machine", TRUE);

    /*
     *  The task of app_main() ends here. The yuno lives in its loop.
     */
    run_in_yuno_loop(start_yuno, ota);
}
