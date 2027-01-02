/****************************************************************************
 *          c_timer.c
 *
 *          GClass Timer
 *          Low level esp-idf
 *
 *          Copyright (c) 2023 Niyamaka.
 *          Copyright (c) 2024-2027, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <time.h>

#ifdef ESP_PLATFORM
  #include <esp_timer.h>
  #include <esp_event.h>
#endif
#include <g_ev_kernel.h>
#include <g_st_kernel.h>
#include <kwid.h>
#include "c_esp_yuno.h"
#include "c_timer.h"

/***************************************************************
 *              Constants
 ***************************************************************/

/***************************************************************
 *              Prototypes
 ***************************************************************/
PRIVATE void arm_timer(hgobj gobj);
#ifdef ESP_PLATFORM
static void timer_callback(void* arg);
#endif

/***************************************************************
 *              Data
 ***************************************************************/
/*---------------------------------------------*
 *          Attributes
 *---------------------------------------------*/
PRIVATE const sdata_desc_t tattr_desc[] = {
/*-ATTR-type--------name----------------flag------------default-----description---------- */
SDATA (DTP_INTEGER, "subscriber",       0,              0,          "subscriber of output-events. Default if null is parent."),
SDATA (DTP_BOOLEAN, "periodic",         SDF_RD,         "0",        "True for periodic timeouts"),
SDATA (DTP_INTEGER, "msec",             SDF_RD,         "0",        "Timeout in miliseconds"),
SDATA_END()
};

/*---------------------------------------------*
 *              Private data
 *---------------------------------------------*/
typedef struct _PRIVATE_DATA {
    BOOL periodic;
    json_int_t msec;
    json_int_t arm;     // changes each time the timer is armed or stopped
#ifdef ESP_PLATFORM
    esp_timer_handle_t esp_timer_handle;
#endif
} PRIVATE_DATA;




                    /******************************
                     *      Framework Methods
                     ******************************/




/***************************************************************************
 *      Framework Method
 ***************************************************************************/
PRIVATE void mt_create(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*
     *  SERVICE subscription model
     */
    hgobj subscriber = (hgobj)gobj_read_pointer_attr(gobj, "subscriber");
    if(subscriber) {
        gobj_subscribe_event(gobj, NULL, NULL, subscriber);
    } else if(gobj_is_pure_child(gobj)) {
        subscriber = gobj_parent(gobj);
        gobj_subscribe_event(gobj, NULL, NULL, subscriber);
    }

    SET_PRIV(periodic,          gobj_read_bool_attr)
    SET_PRIV(msec,              gobj_read_integer_attr)
}

/***************************************************************************
 *      Framework Method writing
 ***************************************************************************/
PRIVATE void mt_writing(hgobj gobj, const char *path)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    IF_EQ_SET_PRIV(periodic,    gobj_read_bool_attr)
    ELIF_EQ_SET_PRIV(msec,      gobj_read_integer_attr)
        /*
         *  The running state follows the timeout, as in the C_TIMER of
         *  Linux: the gclasses shared with it count on that.
         */
        if(priv->msec > 0) {
            if(gobj_is_running(gobj)) {
                arm_timer(gobj);
            } else {
                gobj_start(gobj); // this arms the timer
            }
        } else if(gobj_is_running(gobj)) {
            gobj_stop(gobj);
        }
    END_EQ_SET_PRIV()
}

/***************************************************************************
 *      Framework Method
 ***************************************************************************/
PRIVATE int mt_start(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

#ifdef ESP_PLATFORM
    esp_timer_create_args_t esp_timer_create_args = {
        .callback = &timer_callback,
        .arg = gobj,
        .skip_unhandled_events = true
    };
    ESP_ERROR_CHECK(esp_timer_create(&esp_timer_create_args, &priv->esp_timer_handle));
#endif

    if(priv->msec > 0) {
        arm_timer(gobj);
    }
    return 0;
}

/***************************************************************************
 *      Framework Method
 ***************************************************************************/
PRIVATE int mt_stop(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->arm++;

#ifdef ESP_PLATFORM
    if(esp_timer_is_active(priv->esp_timer_handle)) {
        esp_timer_stop(priv->esp_timer_handle);
    }
    esp_err_t err = esp_timer_delete(priv->esp_timer_handle);
    if(err) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "esp_timer_delete() FAILED",
            "esp_error",    "%s", esp_err_to_name(err),
            NULL
        );
    }
    priv->esp_timer_handle = NULL;
#endif
    return 0;
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
}




                    /***************************
                     *      Local methods
                     ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void arm_timer(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->arm++;

#ifdef ESP_PLATFORM
    if(esp_timer_is_active(priv->esp_timer_handle)) {
        esp_timer_stop(priv->esp_timer_handle);
    }

    uint64_t usec = (uint64_t)priv->msec * 1000;
    esp_err_t err;
    if(priv->periodic) {
        err = esp_timer_start_periodic(priv->esp_timer_handle, usec);
    } else {
        err = esp_timer_start_once(priv->esp_timer_handle, usec);
    }
    if(err != ESP_OK) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "the esp_timer does not start",
            "periodic",     "%d", priv->periodic,
            "msec",         "%d", (int)priv->msec,
            "esp_error",    "%s", esp_err_to_name(err),
            NULL
        );
    }
#endif
}

/***************************************************************************
 *  Runs in the task of esp_timer, when the time lapses.
 *  Posts the event to the loop of the yuno, with the arm it belongs to: it
 *  waits there in a queue, and the timer can be stopped or armed again
 *  before it is delivered.
 ***************************************************************************/
#ifdef ESP_PLATFORM
static void timer_callback(void* arg)
{
    hgobj gobj = arg;
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_post_event(
        gobj,
        priv->periodic? EV_TIMEOUT_PERIODIC : EV_TIMEOUT,
        json_pack("{s:I}", "arm", priv->arm),
        gobj
    );
}
#endif




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  Resend to the parent
 ***************************************************************************/
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_int_t arm = kw_get_int(gobj, kw, "arm", 0, KW_REQUIRED);
    KW_DECREF(kw)

    if(arm != priv->arm) {
        return 0;   // Of a timeout that was stopped, or armed again
    }

    gobj_publish_event(gobj, event, json_object());

    if(!priv->periodic && arm == priv->arm) {
        gobj_stop(gobj);
    }
    return 0;
}




                    /***************************
                     *          FSM
                     ***************************/




/*---------------------------------------------*
 *          Global methods table
 *---------------------------------------------*/
PRIVATE const GMETHODS gmt = {
    .mt_create = mt_create,
    .mt_writing = mt_writing,
    .mt_destroy = mt_destroy,
    .mt_start = mt_start,
    .mt_stop = mt_stop,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_TIMER);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/
// HACK: Systems events: defined in gobj.h
//GOBJ_DEFINE_EVENT(EV_TIMEOUT);
//GOBJ_DEFINE_EVENT(EV_TIMEOUT_PERIODIC);

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int create_gclass(gclass_name_t gclass_name)
{
    static hgclass __gclass__ = 0;
    if(__gclass__) {
        gobj_log_error(0, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "GClass ALREADY created",
            "gclass",       "%s", gclass_name,
            NULL
       );
        return -1;
    }

    /*----------------------------------------*
     *          Define States
     *----------------------------------------*/
    ev_action_t st_idle[] = {
        {EV_TIMEOUT,              ac_timeout,         0},
        {EV_TIMEOUT_PERIODIC,     ac_timeout,         0},
        {0,0,0}
    };
    states_t states[] = {
        {ST_IDLE,       st_idle},
        {0, 0}
    };

    event_type_t event_types[] = {
        {EV_TIMEOUT,            EVF_OUTPUT_EVENT},
        {EV_TIMEOUT_PERIODIC,   EVF_OUTPUT_EVENT},
        {0, 0}
    };

    /*----------------------------------------*
     *          Create the gclass
     *----------------------------------------*/
    __gclass__ = gclass_create(
        gclass_name,
        event_types,
        states,
        &gmt,
        0,  // lmt,
        tattr_desc,
        sizeof(PRIVATE_DATA),
        0,  // authz_table,
        0,  // command_table,
        0,  // s_user_trace_level
        gcflag_manual_start // gclass_flag
    );
    if(!__gclass__) {
        // Error already logged
        return -1;
    }

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int register_c_timer(void)
{
    return create_gclass(C_TIMER);
}




                    /***************************
                     *      Helpers
                     ***************************/




/***************************************************************************
 *  Set timeout
 ***************************************************************************/
PUBLIC void set_timeout(hgobj gobj, json_int_t msec)
{
    uint32_t level = TRACE_TIMER_PERIODIC|TRACE_TIMER;
    BOOL tracea = gobj_is_level_tracing(gobj, level) && !gobj_is_level_not_tracing(gobj, level);

    if(tracea) {
        trace_machine("⏲ ✅ set_timeout %ld: %s",
            (long)msec,
            gobj_full_name(gobj)
        );
    }

    gobj_write_bool_attr(gobj, "periodic", FALSE);
    gobj_write_integer_attr(gobj, "msec", msec);    // This write arms the timer
}

/***************************************************************************
 *  Set periodic timeout
 ***************************************************************************/
PUBLIC void set_timeout_periodic(hgobj gobj, json_int_t msec)
{
    uint32_t level = TRACE_TIMER_PERIODIC|TRACE_TIMER;
    BOOL tracea = gobj_is_level_tracing(gobj, level) && !gobj_is_level_not_tracing(gobj, level);

    if(tracea) {
        trace_machine("⏲ ⏲ ✅ set_timeout_periodic %ld: %s",
            (long)msec,
            gobj_full_name(gobj)
        );
    }

    gobj_write_bool_attr(gobj, "periodic", TRUE);
    gobj_write_integer_attr(gobj, "msec", msec);    // This write arms the timer
}

/***************************************************************************
 *  Clear timeout
 ***************************************************************************/
PUBLIC void IRAM_ATTR clear_timeout(hgobj gobj)
{
    if(gobj_get_deep_tracing()>1) {
        trace_machine("⏲ ❎ clear_timeout: %s",
            gobj_full_name(gobj)
        );
    }

    gobj_write_integer_attr(gobj, "msec", 0);       // This write disarms the timer
}
