/****************************************************************************
 *              glogger.c
 *
 *              Logger for Objects G for Yuneta Simplified
 *
 *              Copyright (c) 1996-2015 Niyamaka.
 *              Copyright (c) 2024-2026, ArtGins.
 *              All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <errno.h>
#include <stdio.h>
#include <stddef.h>
#include <wchar.h>
#include <ctype.h>
#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <sys/types.h>

#ifdef __linux__
    #include <syslog.h>
#endif

#ifdef ESP_PLATFORM
    #include <esp_system.h>
#endif

#include "rotatory.h"
#include "log_udp_handler.h"
#include "gobj.h"

extern void jsonp_free(void *ptr);

/***************************************************************
 *              Constants
 ***************************************************************/
#define MAX_LOG_HANDLER_TYPES 8

/***************************************************************
 *              Log Structures
 ***************************************************************/
/*
 *  Syslog priority definitions
 */
#define LOG_EMERG       0       /* system is unusable */
#define LOG_ALERT       1       /* action must be taken immediately */
#define LOG_CRIT        2       /* critical conditions */
#define LOG_ERR         3       /* error conditions */
#define LOG_WARNING     4       /* warning conditions */
#define LOG_NOTICE      5       /* normal but significant condition */
#define LOG_INFO        6       /* informational */
#define LOG_DEBUG       7       /* debug-level messages */
/*
 *  Extra mine priority definitions
 */
#define LOG_AUDIT       8       // written without header
#define LOG_MONITOR     9

PRIVATE const char *priority_names[]={
    "EMERG",
    "ALERT",
    "CRITICAL",
    "ERROR",
    "WARNING",
    "NOTICE",
    "INFO",
    "DEBUG",
    "AUDIT",
    "MONITOR",
};

PRIVATE const char *log_handler_opt_names[]={
    "LOG_HND_OPT_ALERT",
    "LOG_HND_OPT_CRITICAL",
    "LOG_HND_OPT_ERROR",
    "LOG_HND_OPT_WARNING",
    "LOG_HND_OPT_INFO",
    "LOG_HND_OPT_DEBUG",
    "LOG_HND_OPT_AUDIT",
    "LOG_HND_OPT_MONITOR",
    "LOG_HND_OPT_NODISCOVER",
    "LOG_HND_OPT_NOTIME",
    "LOG_HND_OPT_TRACE_STACK",
    "LOG_HND_OPT_BEAUTIFUL_JSON",
    0
};

typedef struct {
    char handler_type[16+1];
    loghandler_close_fn_t close_fn;
    loghandler_write_fn_t write_fn;
    loghandler_fwrite_fn_t fwrite_fn;
} log_reg_t;

typedef struct {
    DL_ITEM_FIELDS

    char *handler_name;
    log_handler_opt_t handler_options;
    log_reg_t *hr;
    void *h;
} log_handler_t;

typedef struct {
    size_t alloc;
    size_t len;
    char *msg;
    char indented;
    int items;
} ul_buffer_t;

typedef int hgen_t;

/***************************************************************
 *              Prototypes
 ***************************************************************/
PRIVATE void _log_jnbf(hgobj gobj, int priority, log_opt_t opt, va_list ap);
PRIVATE void write_json_log(hgobj gobj, int priority, log_opt_t opt, va_list ap);
PRIVATE void write_log_bf(int priority, log_opt_t opt, const char *bf, size_t len);
PRIVATE void discover(hgobj gobj, hgen_t hgen);
PRIVATE int udp_handler_write(void *h, int priority, const char *bf, size_t len);

/*****************************************************************
 *          Json Data
 *  Auto-growing string buffers: the ul_buffer_* functions and
 *  _ul_str_escape() below (under "json buffer functions") are adapted
 *  from lib/buffer.c of libumberlog, under the BSD 2-Clause License:
 *
 *  Copyright (c) 2012 BalaBit IT Security Ltd.
 *  All rights reserved.
 *
 *  Redistribution and use in source and binary forms, with or without
 *  modification, are permitted provided that the following conditions
 *  are met:
 *  1. Redistributions of source code must retain the above copyright
 *     notice, this list of conditions and the following disclaimer.
 *  2. Redistributions in binary form must reproduce the above copyright
 *     notice, this list of conditions and the following disclaimer in the
 *     documentation and/or other materials provided with the distribution.
 *
 *  THIS SOFTWARE IS PROVIDED BY BALABIT AND CONTRIBUTORS ``AS IS'' AND
 *  ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 *  IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 *  ARE DISCLAIMED.  IN NO EVENT SHALL BALABIT OR CONTRIBUTORS BE LIABLE
 *  FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 *  DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 *  OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 *  HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 *  LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 *  OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 *  SUCH DAMAGE.
 *****************************************************************/
PRIVATE ul_buffer_t *ul_buffer_reset(hgen_t hgen, int indented);
PRIVATE ul_buffer_t *ul_buffer_append(
    hgen_t hgen,
    const char *key,
    const char *value,
    int with_comillas
);
PRIVATE char *ul_buffer_finalize(hgen_t hgen);
PRIVATE void ul_buffer_finish(void);
PRIVATE void xjson_add_string(hgen_t hgen, const char *key, const char *str);
PRIVATE void xjson_add_null(hgen_t hgen, const char *key);
PRIVATE void xjson_add_double(hgen_t hgen, const char *key, double number);
PRIVATE void xjson_add_integer(hgen_t hgen, const char *key, long long int number);
PRIVATE char *xjson_get_buf(hgen_t hgen);
PRIVATE void json_vappend(hgen_t hgen, int priority, va_list ap);

/*
 *  Máximum # of json buffer.
 */
PRIVATE ul_buffer_t escape_buffer[2];
PRIVATE ul_buffer_t ul_buffer[2];
PRIVATE volatile char __initialized__ = 0;
PRIVATE volatile char __inside_log__ = 0;

/*
 *  __inside_log__ stops the log of a log. In the ESP32 several tasks log: a
 *  task waits for the log of another one (it was lost, or mixed with it),
 *  and the mutex is recursive for the log of a log.
 */
#ifdef ESP_PLATFORM
    #include <freertos/FreeRTOS.h>
    #include <freertos/semphr.h>
    PRIVATE SemaphoreHandle_t log_mutex = NULL;
    #define LOCK_LOG()      xSemaphoreTakeRecursive(log_mutex, portMAX_DELAY)
    #define UNLOCK_LOG()    xSemaphoreGiveRecursive(log_mutex)
#else
    #define LOCK_LOG()
    #define UNLOCK_LOG()
#endif

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE BOOL trace_with_short_name = FALSE;
PRIVATE BOOL trace_with_full_name = TRUE;

PRIVATE show_backtrace_fn_t show_backtrace_fn = 0;
PRIVATE dl_list_t dl_log_handlers = {0};
PRIVATE int max_log_register = 0;
PRIVATE log_reg_t log_register[MAX_LOG_HANDLER_TYPES+1] = {0};

PRIVATE char last_message[256];
PRIVATE uint32_t __alert_count__ = 0;
PRIVATE uint32_t __critical_count__ = 0;
PRIVATE uint32_t __error_count__ = 0;
PRIVATE uint32_t __warning_count__ = 0;
PRIVATE uint32_t __info_count__ = 0;
PRIVATE uint32_t __debug_count__ = 0;

PRIVATE log_handler_opt_t global_handler_option = 0;

/****************************************************************************
 *
 ****************************************************************************/
PUBLIC void glog_init(void)
{
    if(__initialized__) {
        return;
    }
#ifdef ESP_PLATFORM
    if(!log_mutex) {
        log_mutex = xSemaphoreCreateRecursiveMutex();
    }
#endif
    __initialized__ = TRUE;

    dl_init(&dl_log_handlers, 0);

    /*--------------------------------*
     *  Register included handlers
     *--------------------------------*/
    gobj_log_register_handler(
        "stdout",           // handler_name
        0,                  // close_fn
        stdout_write,       // write_fn
        stdout_fwrite       // fwrite_fn
    );
    gobj_log_register_handler(
        "file",             // handler_name
        rotatory_close,     // close_fn
        rotatory_write,     // write_fn
        rotatory_fwrite     // fwrite_fn
    );
    gobj_log_register_handler(
        "udp",              // handler_name
        udpc_close,         // close_fn
        udp_handler_write,  // write_fn
        udpc_fwrite         // fwrite_fn
    );

}

/****************************************************************************
 *  Better you don't call. It's few memory and you will have log all time
 ****************************************************************************/
PUBLIC void glog_end(void)
{
    /*
     *  WARNING Free log handler at the end! to let log the last errors
     */
    if(!__initialized__) {
        return;
    }

    log_handler_t *lh;
    while((lh=dl_first(&dl_log_handlers))) {
        gobj_log_del_handler(lh->handler_name);
    }
    max_log_register = 0;

    ul_buffer_finish();

    __initialized__ = FALSE;
}

/*****************************************************************
 *
 *****************************************************************/
PUBLIC int gobj_log_register_handler(
    const char* handler_type,
    loghandler_close_fn_t close_fn,
    loghandler_write_fn_t write_fn,     // for log
    loghandler_fwrite_fn_t fwrite_fn    // for backtrace
) {
    if(max_log_register >= MAX_LOG_HANDLER_TYPES) {
        print_error(0, "gobj_log_register_handler(): no room for the type '%s', %d types already",
            handler_type, max_log_register
        );
        return -1;
    }
    if(empty_string(handler_type) || strlen(handler_type) >= sizeof(log_register[0].handler_type)) {
        /*
         *  Cut, no gobj_log_add_handler() would find it by its name
         */
        print_error(0, "gobj_log_register_handler(): type '%s' without name or longer than %d",
            handler_type? handler_type : "", (int)sizeof(log_register[0].handler_type) - 1
        );
        return -1;
    }
    strncpy(
        log_register[max_log_register].handler_type,
        handler_type,
        sizeof(log_register[0].handler_type) - 1
    );
    log_register[max_log_register].close_fn = close_fn;
    log_register[max_log_register].write_fn = write_fn;
    log_register[max_log_register].fwrite_fn = fwrite_fn;

    max_log_register++;
    return 0;
}

/*****************************************************************
 *  Return if handler exists
 *****************************************************************/
PUBLIC BOOL gobj_log_exist_handler(const char *handler_name)
{
    if(!__initialized__) {
        glog_init();
    }
    if(empty_string(handler_name)) {
        return FALSE;
    }
    log_handler_t *lh = dl_first(&dl_log_handlers);
    while(lh) {
        log_handler_t *next = dl_next(lh);
        if(strcmp(lh->handler_name, handler_name)==0) {
            return TRUE;
        }
        /*
         *  Next
         */
        lh = next;
    }
    return FALSE;
}

/*****************************************************************
 *
 *****************************************************************/
PUBLIC int gobj_log_add_handler(
    const char *handler_name,
    const char *handler_type,
    log_handler_opt_t handler_options,
    void *h
) {
    if(!__initialized__) {
        glog_init();
    }
    if(empty_string(handler_name)) {
        print_error(0, "gobj_log_add_handler(): no handler name");
        return -1;
    }

    if(gobj_log_exist_handler(handler_name)) {
        print_error(0, "gobj_log_add_handler(): handler name already exists, name '%s' type '%s'",
            handler_name, handler_type
        );
        return -1;
    }

    /*-------------------------------------*
     *          Find type
     *-------------------------------------*/
    int type;
    for(type = 0; type < max_log_register; type++) {
        if(strcmp(log_register[type].handler_type, handler_type)==0) {
            break;
        }
    }
    if(type == max_log_register) {
        print_error(0, "gobj_log_add_handler(): handler type not found, name '%s' type '%s'",
            handler_name, handler_type
        );
        return -1;
    }

    /*-------------------------------------*
     *      Alloc memory
     *  HACK use system memory,
     *  need log handler until the end
     *-------------------------------------*/
    log_handler_t *lh = malloc(sizeof(log_handler_t));
    if(!lh) {
        print_error(0, "gobj_log_add_handler(): no memory");
        return -1;
    }
    memset(lh, 0, sizeof(log_handler_t));
    lh->handler_name = strdup(handler_name);
    lh->handler_options = handler_options?handler_options:LOG_OPT_ALL;
    lh->hr = &log_register[type];
    lh->h = h;

    /*----------------*
     *  Add to list
     *----------------*/
    return dl_add(&dl_log_handlers, lh);
}

/*****************************************************************
 *  Return handlers deleted.
 *  Delete all handlers is handle_name is empty
 *****************************************************************/
PUBLIC int gobj_log_del_handler(const char *handler_name)
{
    if(!__initialized__) {
        glog_init();
    }
    /*-------------------------------------*
     *      Free memory
     *  HACK use system memory,
     *  need log handler until the end
     *-------------------------------------*/
    BOOL found = FALSE;

    log_handler_t *lh = dl_first(&dl_log_handlers);
    while(lh) {
        log_handler_t *next = dl_next(lh);
        if(empty_string(handler_name) || strcmp(lh->handler_name, handler_name)==0) {
            found = TRUE;
            dl_delete(&dl_log_handlers, lh, 0);
            if(lh->h && lh->hr->close_fn) {
                lh->hr->close_fn(lh->h);
            }
            if(lh->handler_name) {
                free(lh->handler_name);
            }
            free(lh);
        }
        /*
         *  Next
         */
        lh = next;
    }

    if(!found) {
        print_error(0, "Handler not found");
        return -1;
    }
    return 0;
}

/*****************************************************************
 *  Return list of handlers
 *****************************************************************/
PUBLIC json_t *gobj_log_list_handlers(void)
{
    if(!__initialized__) {
        glog_init();
    }
    json_t *jn_array = json_array();
    log_handler_t *lh = dl_first(&dl_log_handlers);
    while(lh) {
        json_t *jn_dict = json_object();
        json_array_append_new(jn_array, jn_dict);
        json_object_set_new(jn_dict, "handler_name", json_string(lh->handler_name));
        json_object_set_new(jn_dict, "handler_type", json_string(lh->hr->handler_type));
        json_object_set_new(
            jn_dict,
            "handler_options",
            bits2jn_strlist(log_handler_opt_names, lh->handler_options)
        );

        /*
         *  Next
         */
        lh = dl_next(lh);
    }
    return jn_array;
}

/*****************************************************************
 *  udpc_write() as a log handler. A record that it cannot send (said in
 *  syslog) answers 0: with a negative value the next handlers would not
 *  get the record. As rotatory_write() does.
 *****************************************************************/
PRIVATE int udp_handler_write(void *h, int priority, const char *bf, size_t len)
{
    udpc_write(h, priority, bf, len);
    return 0;
}

/*****************************************************************
 *  Only for LOG_HND_OPT_BEAUTIFUL_JSON
 *****************************************************************/
PUBLIC int gobj_log_set_global_handler_option(
    log_handler_opt_t log_handler_opt,
    BOOL set
)
{
    if(set) {
        global_handler_option |= log_handler_opt;

    } else {
        global_handler_option &= ~log_handler_opt;
    }

    return 0;
}

/*****************************************************************
 *
 *****************************************************************/
PRIVATE BOOL must_ignore(log_handler_t *lh, int priority)
{
    BOOL ignore = TRUE;
    log_handler_opt_t handler_options = lh->handler_options;

    switch(priority) {
    case LOG_ALERT:
        if(handler_options & LOG_HND_OPT_ALERT)
            ignore = FALSE;
        break;
    case LOG_CRIT:
        if(handler_options & LOG_HND_OPT_CRITICAL)
            ignore = FALSE;
        break;
    case LOG_ERR:
        if(handler_options & LOG_HND_OPT_ERROR)
            ignore = FALSE;
        break;
    case LOG_WARNING:
        if(handler_options & LOG_HND_OPT_WARNING)
            ignore = FALSE;
        break;
    case LOG_INFO:
        if(handler_options & LOG_HND_OPT_INFO)
            ignore = FALSE;
        break;
    case LOG_DEBUG:
        if(handler_options & LOG_HND_OPT_DEBUG)
            ignore = FALSE;
        break;

    case LOG_AUDIT:
        if(handler_options & LOG_HND_OPT_AUDIT)
            ignore = FALSE;
        break;
    case LOG_MONITOR:
        if(handler_options & LOG_HND_OPT_MONITOR)
            ignore = FALSE;
        break;

    default:
        break;
}
return ignore;
}

/*****************************************************************
 *      Log alert
 *****************************************************************/
PUBLIC void gobj_log_alert(hgobj gobj, log_opt_t opt, ...)
{
    int priority = LOG_ALERT;

    __alert_count__++;

    va_list ap;
    va_start(ap, opt);
    _log_jnbf(gobj, priority, opt, ap);
    va_end(ap);
}

/*****************************************************************
 *      Log critical
 *****************************************************************/
PUBLIC void gobj_log_critical(hgobj gobj, log_opt_t opt, ...)
{
    int priority = LOG_CRIT;

    __critical_count__++;

    va_list ap;
    va_start(ap, opt);
    _log_jnbf(gobj, priority, opt, ap);
    va_end(ap);
}

/*****************************************************************
 *      Log error
 *****************************************************************/
PUBLIC void gobj_log_error(hgobj gobj, log_opt_t opt, ...)
{
    int priority = LOG_ERR;

    __error_count__++;

    va_list ap;
    va_start(ap, opt);
    _log_jnbf(gobj, priority, opt, ap);
    va_end(ap);
}

/*****************************************************************
 *      Log warning
 *****************************************************************/
PUBLIC void gobj_log_warning(hgobj gobj, log_opt_t opt, ...)
{
    int priority = LOG_WARNING;

    __warning_count__++;

    va_list ap;
    va_start(ap, opt);
    _log_jnbf(gobj, priority, opt, ap);
    va_end(ap);
}

/*****************************************************************
 *      Log info
 *****************************************************************/
PUBLIC void gobj_log_info(hgobj gobj, log_opt_t opt, ...)
{
    int priority = LOG_INFO;

    __info_count__++;

    va_list ap;
    va_start(ap, opt);
    _log_jnbf(gobj, priority, opt, ap);
    va_end(ap);
}

/*****************************************************************
 *      Log debug
 *****************************************************************/
PUBLIC void gobj_log_debug(hgobj gobj, log_opt_t opt, ...)
{
    int priority = LOG_DEBUG;

    __debug_count__++;

    va_list ap;
    va_start(ap, opt);
    _log_jnbf(gobj, priority, opt, ap);
    va_end(ap);
}

/*****************************************************************
 *
 *****************************************************************/
PUBLIC const char *gobj_get_log_priority_name(int priority)
{
    if(priority >= (int)ARRAY_SIZE(priority_names)) {
        return "";
    }
    return priority_names[priority];
}

/*****************************************************************
 *      Clear counters
 *****************************************************************/
PUBLIC json_t *gobj_get_log_data(void)
{
    json_t *jn_logs = json_object();
    json_object_set_new(jn_logs, "debug", json_integer(__debug_count__));
    json_object_set_new(jn_logs, "info", json_integer(__info_count__));
    json_object_set_new(jn_logs, "warning", json_integer(__warning_count__));
    json_object_set_new(jn_logs, "error", json_integer(__error_count__));
    json_object_set_new(jn_logs, "critical", json_integer(__critical_count__));
    json_object_set_new(jn_logs, "alert", json_integer(__alert_count__));
    return jn_logs;
}

/*****************************************************************
 *      Clear counters
 *****************************************************************/
PUBLIC void gobj_log_clear_counters(void)
{
    __debug_count__ = 0;
    __info_count__ = 0;
    __warning_count__ = 0;
    __error_count__ = 0;
    __critical_count__ = 0;
    __alert_count__ = 0;
}

/*****************************************************************
 *      Clear current log file
 *****************************************************************/
PUBLIC void gobj_log_clear_log_file(void)
{
    log_handler_t *lh = dl_first(&dl_log_handlers);
    while(lh) {
        if(strcmp(lh->hr->handler_type, "file")==0) {
            rotatory_truncate(lh->hr);
        }

        /*
         *  Next
         */
        lh = dl_next(lh);
    }
}

/*****************************************************************
 *
 *****************************************************************/
PUBLIC const char *gobj_log_last_message(void)
{
    return last_message;
}

/*****************************************************************
 *      Log alert
 *****************************************************************/
PUBLIC void gobj_log_set_last_message(const char *msg, ...)
{
    va_list ap;
    va_start(ap, msg);
    vsnprintf(last_message, sizeof(last_message), msg, ap);
    va_end(ap);
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int stdout_write(void* v, int priority, const char* bf, size_t len)
{
    if(!bf) {
        // silence
        return -1;
    }
    if(len<=0) {
        // silence
        return -1;
    }
    if(priority >= (int)ARRAY_SIZE(priority_names)) {
        priority = LOG_DEBUG;
    }

    if(priority <= LOG_ERR) {
        fwrite(On_Red, strlen(On_Red), 1, stdout);
        fwrite(BWhite, strlen(BWhite), 1, stdout);
        fwrite(priority_names[priority], strlen(priority_names[priority]), 1, stdout);
        fwrite(Color_Off, strlen(Color_Off), 1, stdout);

    } else if(priority <= LOG_WARNING) {
        fwrite(On_Black, strlen(On_Black), 1, stdout);
        fwrite(BYellow, strlen(BYellow), 1, stdout);
        fwrite(priority_names[priority], strlen(priority_names[priority]), 1, stdout);
        fwrite(Color_Off, strlen(Color_Off), 1, stdout);
    } else {
        fwrite(priority_names[priority], strlen(priority_names[priority]), 1, stdout);
    }

    fwrite(": ", strlen(": "), 1, stdout);
    fwrite(bf, len, 1, stdout);

    #define END_LOG "\n"
    fwrite(END_LOG, strlen(END_LOG), 1, stdout);
    fflush(stdout);

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int stdout_fwrite(void *v, int priority, const char *fmt, ...)
{
    va_list ap;
    va_list aq;
    int length;
    char *buf;

    if(!fmt) {
        fmt = "";
    }

    va_start(ap, fmt);
    va_copy(aq, ap);

    length = vsnprintf(NULL, 0, fmt, ap);
    if(length>0) {
        buf = malloc((size_t)length + 1);
        if(buf) {
            vsnprintf(buf, (size_t)length + 1, fmt, aq);
            stdout_write(v, priority, buf, strlen(buf));
            free(buf);
        }
    }

    va_end(ap);
    va_end(aq);

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC void set_show_backtrace_fn(show_backtrace_fn_t show_backtrace_)
{
    show_backtrace_fn = show_backtrace_;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC BOOL set_trace_with_short_name(BOOL trace_with_short_name_) // return previous value
{
    char old_value = trace_with_short_name;
    trace_with_short_name = trace_with_short_name_;
    return old_value;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC BOOL set_trace_with_full_name(BOOL trace_with_full_name_) // return previous value
{
    char old_value = trace_with_full_name;
    trace_with_full_name = trace_with_full_name_;
    return old_value;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC void print_backtrace(void)
{
    if(show_backtrace_fn) {
        show_backtrace_fn(stdout_fwrite, stdout);
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC void gobj_trace_msg(hgobj gobj, const char *fmt, ... )
{
    va_list ap;
    int priority = LOG_DEBUG;

    if(!fmt) {
        fmt = "";
    }
    va_start(ap, fmt);
    trace_vjson(gobj, priority, 0, "trace_msg", fmt, ap);
    va_end(ap);
}

/*****************************************************************
 *      Debug printf
 *****************************************************************/
PUBLIC int trace_msg0(const char *fmt, ...)
{
    int priority = LOG_DEBUG;
    log_opt_t opt = 0;
    va_list ap;
    char temp[BUFSIZ];

    va_start(ap, fmt);
    vsnprintf(temp, sizeof(temp), fmt, ap);
    _log_bf(priority, opt, temp, strlen(temp));
    va_end(ap);
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC void gobj_info_msg(hgobj gobj, const char *fmt, ... )
{
    va_list ap;
    int priority = LOG_INFO;

    if(!fmt) {
        fmt = "";
    }
    va_start(ap, fmt);
    trace_vjson(gobj, priority, 0, "info_msg", fmt, ap);
    va_end(ap);
}

/***************************************************************************
 *  With TRACE_GBUFFERS, the gbuffer of a kw: as json if it is json, else
 *  as bytes -- the credentials masked either way (json_mask_secrets(),
 *  the dumps' mask_secrets_in_text()), and a secret one hidden
 ***************************************************************************/
PRIVATE void trace_kw_gbuffer(hgobj gobj, json_t *jn)
{
    if(!(gobj_trace_level(gobj) & TRACE_GBUFFERS)) {
        return;
    }
    gbuffer_t *gbuf = (gbuffer_t *)(uintptr_t)json_integer_value(json_object_get(jn, "gbuffer"));
    if(!gbuf) {
        return;
    }
    char *p = gbuffer_cur_rd_pointer(gbuf);
    if(gbuffer_is_secret(gbuf) || !(p && (*p == '{' || *p == '['))) {
        gobj_trace_dump_gbuf(gobj, gbuf, "gbuffer");    // hidden, or masked bytes
        return;
    }
    json_t *j = string2json(p, FALSE); // not verbose: hex dump fallback covers it
    if(!j) {
        gobj_trace_dump_gbuf(gobj, gbuf, "gbuffer");
        return;
    }
    json_t *j_shown = json_mask_secrets(j);
    char *s = json_dumps(j_shown, JSON_INDENT(4)|JSON_ENCODE_ANY);
    if(s) {
        _log_bf(LOG_DEBUG, 0, s, strlen(s));
        jsonp_free(s);
    }
    JSON_DECREF(j_shown)
    JSON_DECREF(j)
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC void gobj_trace_json(
    hgobj gobj,
    json_t *jn, // now owned
    const char *fmt, ...
) {
    va_list ap;
    int priority = LOG_DEBUG;

    if(!jn) {
        print_error(0, "gobj_trace_json(): jn NULL");
        return;
    }

    if(!fmt) {
        fmt = "";
    }
    va_start(ap, fmt);
    trace_vjson(gobj, priority, jn, "trace_json", fmt, ap);
    va_end(ap);

    trace_kw_gbuffer(gobj, jn);
}

/***************************************************************************
 *  gobj_trace_json() of a json that can hold secrets (a kw from a peer, a
 *  command, an event): what json_mask_secrets() masks is shown masked
 ***************************************************************************/
PUBLIC void gobj_trace_json_masked(
    hgobj gobj,
    json_t *jn, // not owned
    const char *fmt, ...
) {
    va_list ap;

    if(!jn) {
        print_error(0, "gobj_trace_json_masked(): jn NULL");
        return;
    }
    if(!fmt) {
        fmt = "";
    }
    json_t *jn_shown = json_mask_secrets(jn);
    va_start(ap, fmt);
    trace_vjson(gobj, LOG_DEBUG, jn_shown, "trace_json", fmt, ap);
    va_end(ap);
    JSON_DECREF(jn_shown)

    trace_kw_gbuffer(gobj, jn);     // EV_RX_DATA/EV_TX_DATA payloads, as up to 7.25.20
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC void gobj_trace_dump(
    hgobj gobj,
    const char *bf,
    size_t len,
    const char *fmt,
    ...
) {
    va_list ap;
    int priority = LOG_DEBUG;

    if(!bf) {
        print_error(0, "gobj_trace_dump(): bf NULL");
        bf = "?"; len = 1;
    }

    /*
     *  The credentials that can be told, as '*' (mask_secrets_in_text())
     */
    json_t *jn_data = json_object();    // as the gbuffer dumps: len, masked, data
    json_object_set_new(jn_data, "len", json_integer((json_int_t)len));
    char *copy = len? gbmem_malloc(len) : NULL;
    if(copy) {
        memcpy(copy, bf, len);
        size_t masked = mask_secrets_in_text(copy, len);
        if(masked) {
            json_object_set_new(jn_data, "masked", json_integer((json_int_t)masked));
        }
        json_object_set_new(jn_data, "data", tdump2json((uint8_t *)copy, len));
        GBMEM_FREE(copy)
    } else if(len) {
        // Error already logged
        json_object_set_new(jn_data, "data",
            json_sprintf("<%lu bytes not shown: no memory to mask them>", (unsigned long)len)
        );
    } else {
        json_object_set_new(jn_data, "data", tdump2json((uint8_t *)bf, len));
    }

    if(!fmt) {
        fmt = "";
    }

    va_start(ap, fmt);
    trace_vjson(gobj, priority, jn_data, "trace_dump", fmt, ap);
    va_end(ap);

    json_decref(jn_data);
}

/***************************************************************************
 *  Print ERROR message to stdout and syslog if quit != 0
 ***************************************************************************/
PUBLIC void print_error(
    pe_flag_t quit,
    const char *fmt,
    ...
)
{
    va_list ap;

    if(!fmt) {
        fmt = "";
    }

    va_start(ap, fmt);
    int length = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if(length>0) {
        char *buf = malloc((size_t)length + 1);
        if(buf) {
            va_start(ap, fmt);
            vsnprintf(buf, (size_t)length + 1, fmt, ap);
            fwrite(On_Red, strlen(On_Red), 1, stdout);
            fwrite(BWhite, strlen(BWhite), 1, stdout);
            fwrite(buf, strlen(buf), 1, stdout);
            fwrite(Color_Off, strlen(Color_Off), 1, stdout);
            fflush(stdout);
            fprintf(stdout, "\n");

#ifdef __linux__
            syslog(LOG_ERR, "ERROR YUNETAS: %s", buf);
#endif
            if(quit != PEF_CONTINUE) {
                if(quit == PEF_ABORT) {
                    if(show_backtrace_fn) {
                        show_backtrace_fn(stdout_fwrite, stdout);
                    }
                    abort();
                } else if(quit == PEF_EXIT) {
                    if(show_backtrace_fn) {
                        show_backtrace_fn(stdout_fwrite, stdout);
                    }
                    exit(-1);
                }
            }
            free(buf);
            va_end(ap);
        }
    }
    fprintf(stdout, "\n");
}

/*****************************************************************
 *      Log data in transparent format
 *      Used in trace_machine and trace_vjson
 *
 *  A log leaves errno as it found it, as _log_jnbf() does.
 *****************************************************************/
PUBLIC void _log_bf(int priority, log_opt_t opt, const char *bf, size_t len)
{
    int saved_errno = errno;
    write_log_bf(priority, opt, bf, len);
    errno = saved_errno;
}

/*****************************************************************
 *      The body of _log_bf()
 *****************************************************************/
PRIVATE void write_log_bf(int priority, log_opt_t opt, const char *bf, size_t len)
{
    if(len <= 0) {
        return;
    }

    if(dl_size(&dl_log_handlers)==0) {
        print_error(0, "%s", bf);
    }

    log_handler_t *lh = dl_first(&dl_log_handlers);
    while(lh) {
        if(must_ignore(lh, priority)) {
            /*
             *  Next
             */
            lh = dl_next(lh);
            continue;
        }

        if(lh->hr->write_fn) {
            int ret = (lh->hr->write_fn)(lh->h, priority, bf, len);
            if(ret < 0) { // Handler owns the message
                break;
            }
        }
        if((opt & (LOG_OPT_TRACE_STACK|LOG_OPT_EXIT_NEGATIVE|LOG_OPT_ABORT)) ||
                ((lh->handler_options & LOG_HND_OPT_TRACE_STACK) && priority <=LOG_ERR)) {
            if(show_backtrace_fn && lh->hr->fwrite_fn) {
                show_backtrace_fn(lh->hr->fwrite_fn, lh->h);
            }
        }

        /*
         *  Next
         */
        lh = dl_next(lh);
    }

    if(opt & LOG_OPT_EXIT_NEGATIVE) {
        exit(-1);
    }
    if(opt & LOG_OPT_EXIT_ZERO) {
        exit(0);
    }
    if(opt & LOG_OPT_ABORT) {
        abort();
    }
}

/*****************************************************************
 *      Log data in json format
 *      Used in gobj_log_*()
 *
 *  A log leaves errno as it found it. A caller that logs a failure
 *  and then answers -1 leaves the cause in errno for ITS caller,
 *  which logs strerror(errno) in turn: up to 7.25.4 the handlers
 *  (a write(), a json dump) had changed it by then, and that log named
 *  another cause, or "Success" (a failed mkrdir() said errno 0).
 *****************************************************************/
PRIVATE void _log_jnbf(hgobj gobj, int priority, log_opt_t opt, va_list ap)
{
    int saved_errno = errno;
    write_json_log(gobj, priority, opt, ap);
    errno = saved_errno;
}

/*****************************************************************
 *      The body of _log_jnbf()
 *****************************************************************/
PRIVATE void write_json_log(hgobj gobj, int priority, log_opt_t opt, va_list ap)
{
    if(!__initialized__) {
        return;
    }

    LOCK_LOG();
    if(__inside_log__) {
        UNLOCK_LOG();
        return;
    }
    __inside_log__ = 1;

    int errno_ = errno;     // the caller's, for "%m": each handler below can change it

    log_handler_t *lh = dl_first(&dl_log_handlers);
    while(lh) {
        if(must_ignore(lh, priority)) {
            /*
             *  Next
             */
            lh = dl_next(lh);
            continue;
        }

        if(lh->hr->write_fn) {
            BOOL json_beautiful = (lh->handler_options & LOG_HND_OPT_BEAUTIFUL_JSON)?TRUE:FALSE;
            if(global_handler_option & LOG_HND_OPT_BEAUTIFUL_JSON) {
                json_beautiful = TRUE;
            }
            ul_buffer_reset(0, json_beautiful);

            if(!(lh->handler_options & LOG_HND_OPT_NOTIME)) {
                char timestamp[90];
                current_timestamp(timestamp, sizeof(timestamp));
                xjson_add_string(0, "timestamp", timestamp);
            }
            if(priority <= LOG_CRIT || !(lh->handler_options & LOG_HND_OPT_NODISCOVER)) {
                // LOG_EMERG LOG_ALERT LOG_CRIT always use discover()
                discover(gobj, 0);
            }
            va_list ap_;
            va_copy(ap_, ap);
            // with this json the keys can be repeated!!!
            errno = errno_;
            json_vappend(0, priority, ap_);
            va_end(ap_);
            if(opt & LOG_OPT_EXIT_NEGATIVE) {
                xjson_add_string(0, "exiting", "-1");
            }
            if(opt & LOG_OPT_EXIT_ZERO) {
                xjson_add_string(0, "exiting", "0");
            }
            if(opt & LOG_OPT_ABORT) {
                xjson_add_string(0, "exiting", "abort");
            }
            char *bf = xjson_get_buf(0);
            if(bf) {    // NULL: no memory for the record, see ul_buffer_reset()
                int ret = (lh->hr->write_fn)(lh->h, priority, bf, strlen(bf));
                if(ret < 0) { // Handler owns the message
                    break;
                }
            }
        }
        if(lh->hr->fwrite_fn) {
            if((opt & (LOG_OPT_TRACE_STACK|LOG_OPT_EXIT_NEGATIVE|LOG_OPT_ABORT)) ||
                    ((lh->handler_options & LOG_HND_OPT_TRACE_STACK) && priority <=LOG_ERR)
                ) {
                if(show_backtrace_fn && lh->hr->fwrite_fn) {
                    show_backtrace_fn(lh->hr->fwrite_fn, lh->h);
                }
            }
        }

        /*
         *  Next
         */
        lh = dl_next(lh);
    }

    __inside_log__ = 0;
    UNLOCK_LOG();

    if(opt & LOG_OPT_EXIT_NEGATIVE) {
        exit(-1);
    }
    if(opt & LOG_OPT_EXIT_ZERO) {
        exit(0);
    }
    if(opt & LOG_OPT_ABORT) {
        abort();
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC void trace_vjson(
    hgobj gobj,
    int priority,
    json_t *jn_data,    // not owned
    const char *msgset,
    const char *fmt,
    va_list ap
) {
    log_opt_t opt = 0;
    char timestamp[90];
    char msg[256];

    if(!__initialized__) {
        return;
    }
    LOCK_LOG();
    if(__inside_log__) {
        UNLOCK_LOG();
        return;
    }
    if(!priority) {
        priority = LOG_DEBUG;
    }
    __inside_log__ = 1;

    if(!fmt) {
        fmt = "";
    }

    json_t *jn_log = json_object();

    current_timestamp(timestamp, sizeof(timestamp));
    json_object_set_new(jn_log, "timestamp", json_string(timestamp));

    json_object_set(jn_log, "node_uuid", gobj_read_attr(gobj_yuno(), "node_uuid", gobj));
    json_object_set(jn_log, "process", gobj_read_attr(gobj_yuno(), "process", gobj));
    json_object_set(jn_log, "hostname", gobj_read_attr(gobj_yuno(), "hostname", gobj));

    if(gobj) {
        if(gobj_has_attr(gobj, "id")) {
            const char *value = gobj_read_str_attr(gobj, "id");
            if(!empty_string(value)) {
                json_object_set_new(jn_log, "id", json_string(value));
            }
        }

        json_object_set_new(jn_log,
            "gobj_full_name",
            json_string(gobj_full_name(gobj))
        );
    }

    vsnprintf(msg, sizeof(msg), fmt, ap);
    json_object_set_new(jn_log, "msgset", json_string(msgset));
    json_object_set_new(jn_log, "msg", json_string(msg));

    if(jn_data) {
        json_object_set(jn_log, "data", jn_data);
    }
    char *s = json_dumps(jn_log, JSON_INDENT(4)|JSON_ENCODE_ANY);
    if(s) {
        _log_bf(priority, opt, s, strlen(s));
        jsonp_free(s);
    } else {
        print_json(On_Red BWhite "ERROR json_dumps()" Color_Off, jn_log);
        if(show_backtrace_fn) {
            show_backtrace_fn(stdout_fwrite, stdout);
        }
    }
    json_decref(jn_log);

    __inside_log__ = 0;
    UNLOCK_LOG();
}

/****************************************************************************
 *  Trace machine function
 ****************************************************************************/
PUBLIC void trace_machine(const char *fmt, ...)
{
    va_list ap;
    char temp[512];

    if(!__initialized__) {
        return;
    }
    LOCK_LOG();
    if(__inside_log__) {
        UNLOCK_LOG();
        return;
    }
    __inside_log__ = 1;

    if(!fmt) {
        fmt = "";
    }

    // In place: a buffer of its own capped the indentation, and copying it cost a third of the line
    current_timestamp(temp, sizeof(temp));
    size_t len = strlen(temp);
    memcpy(temp + len, " -", 3);    // a timestamp is ~35 bytes of 512
    len += 2;
    tab(temp + len, (int)(sizeof(temp) - len));
    len += strlen(temp + len);

    va_start(ap, fmt);
    vsnprintf(temp+len, sizeof(temp)-len, fmt, ap);
    va_end(ap);

    _log_bf(LOG_DEBUG, 0, temp, strlen(temp));

    __inside_log__ = 0;
    UNLOCK_LOG();
}

/****************************************************************************
 *  Trace machine function with no date, only tabs
 ****************************************************************************/
PUBLIC void trace_machine2(const char *fmt, ...)
{
    va_list ap;
    char temp[512];

    if(!__initialized__) {
        return;
    }
    LOCK_LOG();
    if(__inside_log__) {
        UNLOCK_LOG();
        return;
    }
    __inside_log__ = 1;

    if(!fmt) {
        fmt = "";
    }

    tab(temp, sizeof(temp));

    va_start(ap, fmt);
    size_t len = strlen(temp);
    vsnprintf(temp+len, sizeof(temp)-len, fmt, ap);
    va_end(ap);

    _log_bf(LOG_DEBUG, 0, temp, strlen(temp));

    __inside_log__ = 0;
    UNLOCK_LOG();
}

/*****************************************************************
 *      Discover extra data
 *****************************************************************/
PRIVATE void discover(hgobj gobj, hgen_t hgen)
{
    const char *yuno_attrs[] = {
        "node_uuid",
        "process",
        "hostname",
        "pid"
    };

    if(gobj_is_shutdowning()) {
        // NO discover in shutdown
        return;
    }
    for(size_t i=0; i<ARRAY_SIZE(yuno_attrs); i++) {
        const char *attr = yuno_attrs[i];
        hgobj yuno = gobj_yuno();
        if(yuno && gobj_has_attr(yuno, attr)) { // WARNING Check that attr exists: avoid recursive loop
            json_t *value = gobj_read_attr(yuno, attr, 0);
            if(value) {
                if(json_is_integer(value)) {
                    xjson_add_integer(hgen, attr, json_integer_value(value));
                } else if(json_is_string(value)) {
                    xjson_add_string(hgen, attr, json_string_value(value));

                } else if(json_is_null(value)) {
                    xjson_add_null(hgen, attr);
                }
            }
        }
    }

#ifdef ESP_PLATFORM
    size_t size = esp_get_free_heap_size();
    xjson_add_integer(hgen, "HEAP free", size);
#endif

    xjson_add_integer(hgen, "max_system_memory", get_max_system_memory());
    xjson_add_integer(hgen, "cur_system_memory", get_cur_system_memory());

    if(!gobj) {
        return;
    }
    xjson_add_string(hgen, "gclass", gobj_gclass_name(gobj));
    xjson_add_string(hgen, "gobj_name", gobj_name(gobj));
    xjson_add_string(hgen, "state", gobj_current_state(gobj));
    if(trace_with_full_name) {
        xjson_add_string(hgen,
            "gobj_full_name",
            gobj_full_name(gobj)
        );
    }
    if(trace_with_short_name) {
        xjson_add_string(hgen,
            "gobj_short_name",
            gobj_short_name(gobj)
        );
    }

    const char *gobj_attrs[] = {
        "id"
    };
    for(size_t i=0; i<ARRAY_SIZE(gobj_attrs); i++) {
        const char *attr = gobj_attrs[i];
        if(gobj_has_attr(gobj, attr)) { // WARNING Check that attr exists:  avoid recursive loop
            const char *value = gobj_read_str_attr(gobj, attr);
            if(!empty_string(value)) {
                xjson_add_string(hgen, attr, value);
            }
        }
    }
}

/*****************************************************************
 *  Add key/values from va_list argument
 *****************************************************************/
PRIVATE void json_vappend(hgen_t hgen, int priority, va_list ap)
{
    char *key;
    char *fmt;
    char value[4*1024];
    int errno_ = errno;     // for "%m", before anything below can change it

    /*
     *  Each value is "key", "format", args...: the format is read for its
     *  CONVERSIONS only, and a value is meant to be ONE conversion ("%s",
     *  "%.64s", "%zu", "%j"). Text around it is not logged; with several,
     *  every argument is still consumed (the next key must stay aligned) and
     *  the last one is the value. A format with no conversion ("100%",
     *  "%%") logs its text and consumes nothing -- but "50% done" HAS one:
     *  "% d", a ' ' flag and a 'd', as for printf. A conversion this logger
     *  does not know ("%C", "%b", "%n", "%1$s") consumes one argument, as it
     *  always did, so the keys after it stay aligned. "%m" is glibc's: no
     *  argument, the value is strerror(errno).
     */
    while((key = (char *)va_arg(ap, char *)) != NULL) {
        fmt = (char *)va_arg(ap, char *);
        if(fmt == NULL) {
            break;
        }
        BOOL converted = FALSE;
        size_t fmt_len = strlen(fmt);
        for(size_t i = 0; i < fmt_len; i++) {
            if(fmt[i] != '%') {
                continue;
            }
            i++;
            if(i < fmt_len && fmt[i] == '%') {
                continue;   // "%%" is a literal '%': no argument
            }

            /*
             *  Flags, width and precision. The precision of "%.64s" caps what
             *  is logged (a peer's value, a dump). A '*' takes its int from the
             *  va_list, or every argument after it is read shifted.
             */
            int precision = -1;
            while(i < fmt_len && strchr("-+ #0'", fmt[i])) {
                i++;
            }
            if(i < fmt_len && fmt[i] == '*') {
                (void)va_arg(ap, int);
                i++;
            } else {
                while(i < fmt_len && isdigit((unsigned char)fmt[i])) {
                    i++;
                }
            }
            if(i < fmt_len && fmt[i] == '.') {
                i++;
                precision = 0;
                if(i < fmt_len && fmt[i] == '*') {
                    int p_ = va_arg(ap, int);
                    precision = p_ < 0? -1 : p_;
                    i++;
                } else {
                    while(i < fmt_len && isdigit((unsigned char)fmt[i])) {
                        if(precision < (int)sizeof(value)) {
                            precision = precision*10 + (fmt[i] - '0');
                        }
                        i++;
                    }
                }
            }
            if(precision < 0 || precision > (int)sizeof(value)) {
                precision = (int)sizeof(value);
            }

            /*
             *  Length modifier: the size of the argument. Read as an int, a
             *  "%zu" of 5000000000 logged 705032704 and a "%llu" of ULLONG_MAX
             *  logged -1. A 'j' is the size of "%jd" only before an integer
             *  conversion: alone, "%j" is the json conversion of this logger.
             */
            enum {LM_NONE, LM_HH, LM_H, LM_L, LM_LL, LM_J, LM_Z, LM_T, LM_BIG_L} lm = LM_NONE;
            if(i < fmt_len) {
                switch(fmt[i]) {
                    case 'h':
                        if(i+1 < fmt_len && fmt[i+1] == 'h') {
                            lm = LM_HH;
                            i += 2;
                        } else {
                            lm = LM_H;
                            i++;
                        }
                        break;
                    case 'l':
                        if(i+1 < fmt_len && fmt[i+1] == 'l') {
                            lm = LM_LL;
                            i += 2;
                        } else {
                            lm = LM_L;
                            i++;
                        }
                        break;
                    case 'j':
                        if(i+1 < fmt_len && strchr("diouxX", fmt[i+1])) {
                            lm = LM_J;
                            i++;
                        }
                        break;
                    case 'z':
                        lm = LM_Z;
                        i++;
                        break;
                    case 't':
                        lm = LM_T;
                        i++;
                        break;
                    case 'L':
                        lm = LM_BIG_L;
                        i++;
                        break;
                    default:
                        break;
                }
            }
            if(i >= fmt_len) {
                break;  // a '%' with no conversion: no argument is consumed
            }

            switch(fmt[i]) {
                case 'd':
                case 'i':
                    {
                        long long v;
                        switch(lm) {
                            case LM_L:  v = va_arg(ap, long); break;
                            case LM_LL: v = va_arg(ap, long long); break;
                            case LM_J:  v = (long long)va_arg(ap, intmax_t); break;
                            case LM_Z:  v = (long long)va_arg(ap, ssize_t); break;
                            case LM_T:  v = (long long)va_arg(ap, ptrdiff_t); break;
                            case LM_HH: v = (signed char)va_arg(ap, int); break;
                            case LM_H:  v = (short)va_arg(ap, int); break;
                            default:    v = va_arg(ap, int); break;
                        }
                        xjson_add_integer(hgen, key, v);
                        converted = TRUE;
                    }
                    break;
                case 'o':
                case 'u':
                case 'x':
                case 'X':
                    {
                        unsigned long long v;
                        switch(lm) {
                            case LM_L:  v = va_arg(ap, unsigned long); break;
                            case LM_LL: v = va_arg(ap, unsigned long long); break;
                            case LM_J:  v = (unsigned long long)va_arg(ap, uintmax_t); break;
                            case LM_Z:  v = (unsigned long long)va_arg(ap, size_t); break;
                            case LM_T:  v = (unsigned long long)va_arg(ap, ptrdiff_t); break;
                            case LM_HH: v = (unsigned char)va_arg(ap, unsigned int); break;
                            case LM_H:  v = (unsigned short)va_arg(ap, unsigned int); break;
                            default:    v = va_arg(ap, unsigned int); break;
                        }
                        if(v > (unsigned long long)LLONG_MAX) {
                            /*  json integers are signed 64 bits: said as text  */
                            snprintf(value, sizeof(value), "%llu", v);
                            xjson_add_string(hgen, key, value);
                        } else {
                            xjson_add_integer(hgen, key, (long long)v);
                        }
                        converted = TRUE;
                    }
                    break;
                case 'e':
                case 'E':
                case 'f':
                case 'F':
                case 'g':
                case 'G':
                case 'a':
                case 'A':
                    if(lm == LM_BIG_L) {
                        long double v = va_arg(ap, long double);
                        xjson_add_double(hgen, key, (double)v);
                    } else {
                        double v = va_arg(ap, double);
                        xjson_add_double(hgen, key, v);
                    }
                    converted = TRUE;
                    break;
                case 'c':
                    if(lm == LM_L) {
                        wint_t v = va_arg(ap, wint_t);
                        xjson_add_integer(hgen, key, v);
                    } else {
                        int v = va_arg(ap, int);
                        xjson_add_integer(hgen, key, v);
                    }
                    converted = TRUE;
                    break;
                case 's':
                    if(lm == LM_L) {
                        wchar_t *p = va_arg(ap, wchar_t *);
                        if(p && snprintf(value, sizeof(value), "%.*ls", precision, p) >= 0) {
                            if(strcmp(key, "msg")==0 && priority <= LOG_ERR) {
                                gobj_log_set_last_message("%s", value);
                            }
                            xjson_add_string(hgen, key, value);
                        } else {
                            xjson_add_null(hgen, key);
                        }
                    } else {
                        char *p = va_arg(ap, char *);
                        /*  A cap that ends in the middle of a UTF-8
                         *  character goes back to its start  */
                        int cap = utf8_prefix_len(p,
                            precision < (int)sizeof(value) - 1? precision : (int)sizeof(value) - 1);
                        if(p && snprintf(value, sizeof(value), "%.*s", cap, p) >= 0) {
                            if(strcmp(key, "msg")==0 && priority <= LOG_ERR) {
                                gobj_log_set_last_message("%s", value);
                            }
                            xjson_add_string(hgen, key, value);
                        } else {
                            xjson_add_null(hgen, key);
                        }
                    }
                    converted = TRUE;
                    break;
                case 'p':
                    {
                        void *p = va_arg(ap, void *);
                        if(p && snprintf(value, sizeof(value), "%p", p) > 0) {
                            xjson_add_string(hgen, key, value);
                        } else {
                            xjson_add_null(hgen, key);
                        }
                        converted = TRUE;
                    }
                    break;
                case 'j':
                    {
                        json_t *jn = va_arg(ap, void *);
                        if(jn) {
                            size_t flags = JSON_ENCODE_ANY | JSON_COMPACT |
                                           JSON_INDENT(0) |
                                           JSON_REAL_PRECISION(12);
                            char *bf = json_dumps(jn, flags);
                            if(bf) {
                                helper_doublequote2quote(bf);
                                xjson_add_string(0, key, bf);
                                jsonp_free(bf) ;
                            } else {
                                xjson_add_null(hgen, key);
                            }
                        } else {
                            xjson_add_null(hgen, key);
                        }
                        converted = TRUE;
                    }
                    break;
                case 'm':
                    /*  glibc's "%m" takes NO argument: consuming one shifted
                     *  every key after it  */
                    xjson_add_string(hgen, key, strerror(errno_));
                    converted = TRUE;
                    break;
                default:
                    /*  Not a conversion this logger knows: its argument is
                     *  consumed (a pointer-sized slot), or every key after it
                     *  is read shifted -- and a string read from an int is a
                     *  crash. The value is the format's text.  */
                    (void)va_arg(ap, void *);
                    xjson_add_string(hgen, key, fmt);
                    converted = TRUE;
                    break;
            }
        }

        if(!converted) {
            /*  A format with no conversion is its own value: its text, "%%" as '%'  */
            size_t o = 0;
            for(size_t k = 0; k < fmt_len && o < sizeof(value) - 1; k++) {
                if(fmt[k] == '%' && k+1 < fmt_len && fmt[k+1] == '%') {
                    k++;
                }
                value[o++] = fmt[k];
            }
            value[o] = 0;
            if(strcmp(key, "msg")==0 && priority <= LOG_ERR) {
                gobj_log_set_last_message("%s", value);
            }
            xjson_add_string(hgen, key, value);
        }
    }
}




                    /*---------------------------------*
                     *      json buffer functions
                     *---------------------------------*/




/*****************************************************************
 *  The json buffers of the logger are freed with free(), not
 *  gbmem_free(): they are allocated with realloc() on purpose, see
 *  _ul_buffer_ensure_size()
 *****************************************************************/
PRIVATE void ul_buffer_finish(void)
{
    for(size_t i=0; i<ARRAY_SIZE(escape_buffer); i++) {
        if(escape_buffer[i].msg) {
            free(escape_buffer[i].msg);
            escape_buffer[i].msg = 0;
        }
        if(ul_buffer[i].msg) {
            free(ul_buffer[i].msg);
            ul_buffer[i].msg = 0;
        }
    }
}

/*****************************************************************
 *  Return the length (1..4) of the valid UTF-8 sequence starting
 *  at p, or 0 if p does not start a valid UTF-8 sequence.
 *  Rejects overlong encodings, UTF-16 surrogates (U+D800..U+DFFF)
 *  and codepoints above U+10FFFF. The string is NUL-terminated, so
 *  a missing continuation byte is seen as 0x00 and rejected here
 *  without reading past the terminator.
 *****************************************************************/
PRIVATE int utf8_valid_seq_len(const unsigned char *p)
{
    unsigned char c = p[0];

    if (c < 0x80) {
        return 1;
    }
    if (c >= 0xc2 && c <= 0xdf) {
        if ((p[1] & 0xc0) == 0x80) {
            return 2;
        }
        return 0;
    }
    if (c == 0xe0) {
        if (p[1] >= 0xa0 && p[1] <= 0xbf && (p[2] & 0xc0) == 0x80) {
            return 3;
        }
        return 0;
    }
    if ((c >= 0xe1 && c <= 0xec) || c == 0xee || c == 0xef) {
        if ((p[1] & 0xc0) == 0x80 && (p[2] & 0xc0) == 0x80) {
            return 3;
        }
        return 0;
    }
    if (c == 0xed) {
        if (p[1] >= 0x80 && p[1] <= 0x9f && (p[2] & 0xc0) == 0x80) {
            return 3;
        }
        return 0;
    }
    if (c == 0xf0) {
        if (p[1] >= 0x90 && p[1] <= 0xbf && (p[2] & 0xc0) == 0x80 && (p[3] & 0xc0) == 0x80) {
            return 4;
        }
        return 0;
    }
    if (c >= 0xf1 && c <= 0xf3) {
        if ((p[1] & 0xc0) == 0x80 && (p[2] & 0xc0) == 0x80 && (p[3] & 0xc0) == 0x80) {
            return 4;
        }
        return 0;
    }
    if (c == 0xf4) {
        if (p[1] >= 0x80 && p[1] <= 0x8f && (p[2] & 0xc0) == 0x80 && (p[3] & 0xc0) == 0x80) {
            return 4;
        }
        return 0;
    }

    return 0;
}

/*****************************************************************
 *  Escape a string into JSON-safe text.
 *  Valid UTF-8 multibyte sequences are copied verbatim to keep
 *  logs readable; invalid bytes (e.g. corrupted device payloads)
 *  are escaped as \u00XX so the produced record stays valid
 *  UTF-8/JSON and never breaks a strict downstream parser like the
 *  logcenter.
 *****************************************************************/
PRIVATE char *_ul_str_escape(
    const char *str,
    char *dest,
    size_t * length)
{
    static const char json_hex_chars[] = "0123456789abcdef";
    const unsigned char *p;
    char *q;

    if (!str)
        return NULL;

    p = (unsigned char *) str;
    q = dest;

    while (*p) {
        if (*p >= 0x80) {
            int n = utf8_valid_seq_len(p);
            if (n > 0) {
                int k;
                for (k = 0; k < n; k++) {
                    *q++ = (char)*p++;
                }
                continue;
            }
            /*
             *  Invalid UTF-8 byte: escape it instead of passing it raw.
             */
            *q++ = '\\';
            *q++ = 'u';
            *q++ = '0';
            *q++ = '0';
            *q++ = json_hex_chars[(*p) >> 4];
            *q++ = json_hex_chars[(*p) & 0xf];
            p++;
            continue;
        }

        switch (*p) {
        case '\b':
            *q++ = '\\';
            *q++ = 'b';
            break;
        case '\f':
            *q++ = '\\';
            *q++ = 'f';
            break;
        case '\n':
            *q++ = '\\';
            *q++ = 'n';
            break;
        case '\r':
            *q++ = '\\';
            *q++ = 'r';
            break;
        case '\t':
            *q++ = '\\';
            *q++ = 't';
            break;
        case '\\':
            *q++ = '\\';
            *q++ = '\\';
            break;
        case '"':
            *q++ = '\\';
            *q++ = '"';
            break;
        default:
            if (*p < ' ') {
                *q++ = '\\';
                *q++ = 'u';
                *q++ = '0';
                *q++ = '0';
                *q++ = json_hex_chars[(*p) >> 4];
                *q++ = json_hex_chars[(*p) & 0xf];
            } else {
                *q++ = *p;
            }
            break;
        }
        p++;
    }

    *q = 0;
    if (length)
        *length = q - dest;
    return dest;
}

/*****************************************************************
 *  The json buffers of the logger grow with libc's realloc(), NOT with
 *  gbmem, on purpose:
 *  - gbmem reports its own failures with gobj_log_error(): a buffer that
 *    grew through gbmem would ask the allocator that just failed for the
 *    memory to say that it failed;
 *  - the logger lives as long as the process: it is started on demand,
 *    before gbmem_setup() may have run, and glog_end() is not called, so
 *    its buffers are alive after gobj_end() and would be reported as a
 *    leak by the gbmem audit (CONFIG_DEBUG_TRACK_MEMORY).
 *  ul_buffer_finish() frees them with free() for the same reason.
 *****************************************************************/
PRIVATE inline ul_buffer_t *_ul_buffer_ensure_size(
    ul_buffer_t * buffer, size_t size)
{
    if (buffer->alloc < size) {
        /*
         *  alloc is the size of the block that msg HAS: it grows only when
         *  the block did (up to 7.33.0 it grew first, and after a failed
         *  realloc() the next record was written past the old block)
         */
        size_t alloc = buffer->alloc + size * 2;
        char *msg = realloc(buffer->msg, alloc);
        if (!msg) {
            return NULL;
        }
        buffer->msg = msg;
        buffer->alloc = alloc;
    }
    return buffer;
}

/*****************************************************************
 *
 *****************************************************************/
PRIVATE ul_buffer_t *ul_buffer_reset(hgen_t hgen, int indented)
{
    ul_buffer_t *buffer = &ul_buffer[hgen];
    if(!_ul_buffer_ensure_size(buffer, 512)) {
        /*
         *  No memory for the first record of the process: no record (it
         *  is the logger: nothing to say it with). See ul_buffer_append()
         *  and write_json_log().
         */
        buffer->len = 0;
        buffer->items = 0;
        return NULL;
    }
    _ul_buffer_ensure_size(&escape_buffer[hgen], 256);  // ul_buffer_append() asks again
    if(indented) {
        memcpy(buffer->msg, "{\n", 2);
        buffer->len = 2;
    } else {
        memcpy(buffer->msg, "{", 1);
        buffer->len = 1;
    }
    buffer->indented = (char)indented;
    buffer->items = 0;
    return buffer;
}

/*****************************************************************
 *
 *****************************************************************/
PRIVATE ul_buffer_t *ul_buffer_append(hgen_t hgen,
    const char *key,
    const char *value,
    int with_comillas)
{
    char *k, *v;
    size_t lk, lv;
    ul_buffer_t * buffer = &ul_buffer[hgen];
    size_t orig_len = buffer->len;

    /* Append the key to the buffer */
    if(!buffer->msg) {
        return NULL;    // No memory at ul_buffer_reset()
    }
    escape_buffer[hgen].len = 0;
    if(!_ul_buffer_ensure_size(&escape_buffer[hgen], strlen(key) * 6 + 1)) {
        return NULL;    // No memory: the record goes without this key
    }
    k = _ul_str_escape(key, escape_buffer[hgen].msg, &lk);
    if (!k) {
        return NULL;
    }

    buffer = _ul_buffer_ensure_size(buffer, buffer->len + lk + 10);
    if (!buffer)
        return NULL;

    if(buffer->items > 0) {
        memcpy(buffer->msg + buffer->len, ",", 1);
        buffer->len += 1;
        if(buffer->indented) {
            memcpy(buffer->msg + buffer->len, "\n", 1);
            buffer->len += 1;
        } else {
            memcpy(buffer->msg + buffer->len, " ", 1);
            buffer->len += 1;
        }
    }
    if(buffer->indented) {
        memcpy(buffer->msg + buffer->len, "    \"", 5);
        buffer->len += 5;
    } else {
        memcpy(buffer->msg + buffer->len, "\"", 1);
        buffer->len += 1;
    }

    memcpy(buffer->msg + buffer->len, k, lk);
    buffer->len += lk;
    if(with_comillas) {
        memcpy(buffer->msg + buffer->len, "\": \"", 4);
        buffer->len += 4;
    } else {
        memcpy(buffer->msg + buffer->len, "\": ", 3);
        buffer->len += 3;
    }

    /* Append the value to the buffer */
    escape_buffer[hgen].len = 0;
    if(!_ul_buffer_ensure_size(&escape_buffer[hgen], strlen(value) * 6 + 1)) {
        buffer->len = orig_len;
        return NULL;    // No memory: the record goes without this key
    }
    v = _ul_str_escape(value, escape_buffer[hgen].msg, &lv);
    if (!v) {
        buffer->len = orig_len;
        return NULL;
    }

    buffer = _ul_buffer_ensure_size(buffer, buffer->len + lv + 6);
    if (!buffer) {
        ul_buffer[hgen].len = orig_len;     // not a key without its value
        return NULL;
    }

    memcpy(buffer->msg + buffer->len, v, lv);
    buffer->len += lv;
    if(with_comillas) {
        memcpy(buffer->msg + buffer->len, "\"", 1);
        buffer->len += 1;
    }
    buffer->items++;
    return buffer;
}

/*****************************************************************
 *
 *****************************************************************/
PRIVATE char *ul_buffer_finalize(hgen_t hgen)
{
    ul_buffer_t *buffer = &ul_buffer[hgen];
    if (!_ul_buffer_ensure_size(buffer, buffer->len + 3)) {
        return NULL;
    }
    if(buffer->indented)
        buffer->msg[buffer->len++] = '\n';
    else
        buffer->msg[buffer->len++] = ' ';
    buffer->msg[buffer->len++] = '}';
    buffer->msg[buffer->len++] = '\n';
    buffer->msg[buffer->len] = '\0';
    return buffer->msg;
}

/*****************************************************************
 *
 *****************************************************************/
PRIVATE char *xjson_get_buf(hgen_t hgen)
{
    return ul_buffer_finalize(hgen);
}

/*****************************************************************
 *
 *****************************************************************/
PRIVATE void xjson_add_string(hgen_t hgen, const char *key, const char *str)
{
    if(empty_string(key) || !str) {
        return;
    }
    ul_buffer_append(hgen, key, str, 1);
}

/*****************************************************************
 *
 *****************************************************************/
PRIVATE void xjson_add_null(hgen_t hgen, const char *key)
{
    if(empty_string(key)) {
        return;
    }
    ul_buffer_append(hgen, key, "null", 0);
}

/*****************************************************************
 *
 *****************************************************************/
PRIVATE void xjson_add_double(hgen_t hgen, const char *key, double number)
{
    char temp[64];

    if(empty_string(key)) {
        return;
    }
    snprintf(temp, sizeof(temp), "%.20g", number);
    if(!isfinite(number)) {
        /*
         *  "nan" and "inf" are not json: said as text, or the record is
         *  one that no json parser reads (the logcenter refuses it whole)
         */
        ul_buffer_append(hgen, key, temp, 1);
        return;
    }
    if (strspn(temp, "0123456789-") == strlen(temp)) {
        strcat(temp, ".0");
    }
    ul_buffer_append(hgen, key, temp, 0);
}

/*****************************************************************
 *
 *****************************************************************/
PRIVATE void xjson_add_integer(hgen_t hgen, const char *key, json_int_t number)
{
    char temp[64];

    if(empty_string(key)) {
        return;
    }
    snprintf(temp, sizeof(temp), "%"JSON_INTEGER_FORMAT, number);
    ul_buffer_append(hgen, key, temp, 0);
}
