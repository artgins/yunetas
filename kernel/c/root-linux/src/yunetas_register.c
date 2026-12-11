/****************************************************************************
 *              YUNETA_REGISTER.C
 *              Yuneta
 *
 *              Copyright (c) 2014-2015 Niyamaka.
 *              Copyright (c) 2026, ArtGins.
 *              All Rights Reserved.
 ****************************************************************************/
#include <ytls.h>           // TLS_LIBRARY_NAME / TLS_LIBRARIES_NAME
#include "c_yuno.h"         // the grandmother
#include "c_tcp.h"
#include "c_tcp_s.h"
#include "c_udp_s.h"
#include "c_gss_udp_s.h"
#include "c_uart.h"
#include "c_timer0.h"
#include "c_timer.h"
#include "c_assets.h"
#include "c_authz.h"
#include "c_auth_bff.h"
#include "c_idp_keycloak.h"
#include "c_ievent_cli.h"
#include "c_ievent_srv.h"
#include "c_node.h"
#include "c_prot_http_cl.h"
#include "c_prot_http_sr.h"
#include "c_prot_raw.h"
#include "c_prot_tcp4h.h"
#include "c_task.h"
#include "c_task_authenticate.h"
#include "c_task_manager.h"
#include "c_tranger.h"
#include "c_treedb.h"
#include "c_fs.h"
#include "c_counter.h"
#include "c_pty.h"
#include "c_iogate.h"
#include "c_channel.h"
#include "c_websocket.h"
#include "c_qiogate.h"
#include "c_mqiogate.h"
#include "c_resource2.h"
#include "yunetas_register.h"

/***************************************************************************
 *  Data
 ***************************************************************************/

/***************************************************************************
 *  Register internal yuno gclasses and services
 ***************************************************************************/
PUBLIC int yunetas_register_c_core(void)
{
    static BOOL initialized = FALSE;
    if(initialized) {
        gobj_log_error(0, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "yunetas_register_c_core() called twice: yuneta_entry_point() already registers the core gclasses, do not call it from register_yuno_and_more()",
            NULL
        );
        return -1;
    }
    int result = 0;

    /*
     *  Publish TLS backend names into gobj's global variables pool
     *  so kw configs can substitute (^^__tls_library__^^) and
     *  (^^__tls_libraries__^^).  Defined in ytls.h, the only place
     *  that owns the CONFIG_HAVE_OPENSSL/MBEDTLS translation.
     */
    gobj_add_global_variable("__tls_library__",   json_string(TLS_LIBRARY_NAME));
    gobj_add_global_variable("__tls_libraries__", json_string(TLS_LIBRARIES_NAME));

    result += register_c_assets();
    result += register_c_authz();
    result += register_c_auth_bff();
    result += register_c_idp_keycloak();
    result += register_c_ievent_cli();
    result += register_c_ievent_srv();
    result += register_c_tcp();
    result += register_c_tcp_s();
    result += register_c_udp_s();
    result += register_c_gss_udp_s();
    result += register_c_uart();
    result += register_c_yuno();
    result += register_c_node();
    result += register_c_prot_http_cl();
    result += register_c_prot_http_sr();
    result += register_c_prot_raw();
    result += register_c_prot_tcp4h();
    result += register_c_task();
    result += register_c_task_authenticate();
    result += register_c_task_manager();
    result += register_c_timer0();
    result += register_c_timer();
    result += register_c_tranger();
    result += register_c_treedb();
    result += register_c_fs();
    result += register_c_counter();
    result += register_c_pty();

    result += register_c_iogate();
    result += register_c_qiogate();
    result += register_c_mqiogate();
    result += register_c_channel();
    result += register_c_resource2();
    result += register_c_websocket();

    initialized = TRUE;

    return result;
}
