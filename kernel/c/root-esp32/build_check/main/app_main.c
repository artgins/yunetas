/****************************************************************************
 *          app_main.c
 *
 *          Build check of the ESP32 port: a firmware that registers every
 *          gclass of the port and starts a yuno, so the linker needs them all.
 *
 *          Copyright (c) 2027, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <gobj.h>
#include <gbmem.h>
#include <glogger.h>
#include <helpers.h>
#include <command_parser.h>
#include <stats_parser.h>
#include <log_udp_handler.h>
#include <yuneta_version.h>

#include <c_timer.h>
#include <c_esp_yuno.h>
#include <c_esp_ethernet.h>
#include <c_esp_transport.h>
#include <c_esp_wifi.h>
#include <c_esp_uart.h>
#include <esp_persistent.h>

#include <c_prot_tcp4h.h>
#include <c_prot_http_cl.h>
#include <c_ievent_cli.h>
#include <c_ota.h>
#ifdef CONFIG_YUNETA_MODBUS_MASTER
#include <c_prot_modbus_m.h>
#endif

#include <esp_debug_helpers.h>

/***************************************************************
 *              Constants
 ***************************************************************/
#define YUNO_ROLE               "esp_build_check"
#define MEM_MAX_BLOCK           (16*1024L)
#define MEM_MAX_SYSTEM_MEMORY   (120*1024L)

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE const persistent_attrs_t persistent_attrs = {
    .startup    = dbesp_startup_persistent_attrs,
    .end        = dbesp_end_persistent_attrs,
    .load       = dbesp_load_persistent_attrs,
    .save       = dbesp_save_persistent_attrs,
    .remove     = dbesp_remove_persistent_attrs,
    .list       = dbesp_list_persistent_attrs,
};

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
PRIVATE void start_yuno(void *arg)
{
    gobj_start(gobj_yuno());
}

/***************************************************************************
 *      Entry Point
 ***************************************************************************/
void app_main(void)
{
    /*
     *  Memory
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
        NULL,
        &persistent_attrs,
        command_parser,
        stats_parser,
        NULL,
        NULL
    );

    gobj_log_add_handler("stdout", "stdout", LOG_OPT_ALL, 0);

    /*
     *  Every gclass of the port
     */
    register_c_timer();
    register_c_esp_yuno();
    register_c_esp_ethernet();
    register_c_esp_wifi();
    register_c_esp_transport();
    register_c_esp_uart();
    register_c_prot_tcp4h();
    register_c_prot_http_cl();
    register_c_ievent_cli();
    register_c_ota();
#ifdef CONFIG_YUNETA_MODBUS_MASTER
    register_c_prot_modbus_m();
#endif

    udpc_start_up(YUNO_ROLE, node_uuid(), 0);
    gobj_log_register_handler("udp", udpc_close, udpc_write, udpc_fwrite);

    json_t *kw_yuno = json_pack("{s:s, s:s, s:s, s:s}",
        "yuno_role", YUNO_ROLE,
        "yuno_name", "",
        "yuno_version", YUNETA_VERSION,
        "node_uuid", node_uuid()
    );
    hgobj yuno = gobj_create_yuno("__yuno__", C_YUNO, kw_yuno);

    gobj_create_service("controlcenter_c", C_IEVENT_CLI, json_object(), yuno);
    gobj_create_service("ota", C_OTA, json_pack("{s:s}", "url_ota", "http://localhost"), yuno);

    run_in_yuno_loop(start_yuno, NULL);
}
