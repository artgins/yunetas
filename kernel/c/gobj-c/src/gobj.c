/****************************************************************************
 *          gobj.c
 *
 *          Objects G for Yuneta Simplified
 *
 *          Copyright (c) 2023 Niyamaka.
 *          Copyright (c) 2024-2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <ctype.h>
#include <stdio.h>
#include <stddef.h>

#ifdef __linux__
    #include <pwd.h>
    #include <strings.h>
    #include <sys/utsname.h>
    #include <unistd.h>
    #include <openssl/x509.h>
#endif

#include "command_parser.h"
#include "stats_parser.h"
#include "testing.h"

#include "g_ev_kernel.h"
#include "g_st_kernel.h"
#include "gobj.h"

extern void jsonp_free(void *ptr);

/***************************************************************
 *              Constants
 ***************************************************************/
#ifdef ESP_PLATFORM
    #define GOBJ_NAME_MAX 15
#else
    #define GOBJ_NAME_MAX 255
#endif

/***************************************************************
 *              GClass/GObj Structures
 ***************************************************************/
/*
 *  trace_level_t is used to describe trace levels
 */
typedef struct event_action_s {
    DL_ITEM_FIELDS

    gobj_event_t event_name;
    gobj_action_fn action;
    gobj_state_t next_state;
} event_action_t;

typedef struct state_s {
    DL_ITEM_FIELDS

    gobj_state_t state_name;
    dl_list_t dl_actions;
} state_t;

typedef struct event_s {
    DL_ITEM_FIELDS

    event_type_t event_type;
} event_t;

typedef enum { // WARNING add new values to opt2json()
    obflag_destroying       = 0x0001,
    obflag_destroyed        = 0x0002,
    obflag_created          = 0x0004,
} obflag_t;

typedef struct gclass_s {
    DL_ITEM_FIELDS

    gclass_name_t gclass_name;
    dl_list_t dl_states;            // FSM list states and their ev/action/next
    dl_list_t dl_events;            // FSM list of events (gobj_event_t, event_flag_t)
    const GMETHODS *gmt;            // Global methods
    const LMETHOD *lmt;

    const sdata_desc_t *attrs_table;
    size_t priv_size;
    const sdata_desc_t *authz_table; // acl
    /*
     *  16 levels of user trace, with name and description,
     *  applicable to gobj or gclass (all his instances)
     *  Plus until 16 global levels.
     */
    const sdata_desc_t *command_table; // if it exits then mt_command is not used. Both must return a webix json.

    const trace_level_t *s_user_trace_level;    // up to 16
    gclass_flag_t gclass_flag;

    int32_t instances;              // instances of this gclass
    uint32_t trace_level;
    uint32_t no_trace_level;
    json_t *jn_trace_filter;
    BOOL fsm_checked;
} gclass_t;

/*
 *  What the framework reads of a subscription on every publication, and on
 *  every search of one, read once when it is made. The subscription is
 *  still its json dict, the one the API hands out (gobj_find_subscriptions()
 *  and the rest): the record holds a reference to it and to its dicts. A
 *  publisher keeps one record per entry of its dl_subscriptions, at the same
 *  index (subs_recs). Removed, its publisher and subscriber are zeroed, as
 *  the dict's are, for a publication that still holds it.
 */
typedef struct subs_rec_s {
    int refs;
    json_t *subs;
    struct gobj_s *publisher;
    struct gobj_s *subscriber;
    gobj_event_t event;
    gobj_event_t renamed_event;
    json_int_t subs_flag;
    json_t *__config__;     // a dict, or NULL
    json_t *__global__;     // a dict, or NULL
    json_t *__local__;      // a dict, or NULL
    json_t *__filter__;     // any json, or NULL
} subs_rec_t;

#define SUBS_RECS_ON_STACK  32  // a publication to more takes an array of them

typedef struct gobj_s {
    DL_ITEM_FIELDS

    int __refs__;
    gclass_t *gclass;
    struct gobj_s *parent;
    dl_list_t dl_children;

    state_t *current_state;
    state_t *last_state;

    gobj_flag_t gobj_flag;
    obflag_t obflag;

    json_t *dl_subscriptions; // external subscriptions to events of this gobj.
    json_t *dl_subscribings;  // subscriptions of this gobj to events of others gobj.
    subs_rec_t **subs_recs;   // a record per entry of dl_subscriptions, same index
    size_t subs_recs_size;
    size_t subs_recs_cap;

    // Data allocated
    char *gobj_name;
    json_t *jn_attrs;
    json_t *jn_stats;
    json_t *jn_user_data;
    const char *full_name;
    const char *short_name;
    void *priv;

    char running;           // set by gobj_start/gobj_stop
    char playing;           // set by gobj_play/gobj_pause
    char disabled;          // set by gobj_enable/gobj_disable
    hgobj bottom_gobj;

    uint32_t trace_level;
    uint32_t no_trace_level;
    uint8_t priority;
} gobj_t;

/*
 *  An event posted with gobj_post_event(), waiting for the next cycle of
 *  the event loop.
 *
 *  Both pointers are kept alive by gobj_destroy(): destroying the
 *  destination drops the entry, and destroying the source clears `src` and
 *  leaves the entry, because the destination still wants its event.
 */
typedef struct posted_event_s {
    DL_ITEM_FIELDS

    gobj_t *dst;
    gobj_t *src;
    gobj_event_t event;
    json_t *kw;             // owned
} posted_event_t;

/*
 *  Code running on a gobj: an action of it (gobj_send_event), a publication
 *  of it delivering to its subscribers (gobj_publish_event), one of its
 *  framework methods (mt_start, mt_stop, mt_play, mt_pause); or a kernel
 *  call that only watches whether a gobj survives what it calls. The frames
 *  live on the C stack of those functions, chained innermost first, so they
 *  cost no allocation and have no depth limit.
 *
 *  What runs after the action, or after each subscriber, may find its gobj
 *  destroyed by then: an action that destroys itself at the end of its work
 *  is legal, and a host destroys a stopped transport in its EV_STOPPED. So
 *  gobj_destroy() marks every live frame of the gobj it destroys, and the
 *  kernel asks its FRAME. Up to 7.26.9 it asked the gobj's obflag, in
 *  memory that was freed already. The frames also say who is running when
 *  a gobj is destroyed: see check_destroy_under_running_code().
 */
typedef enum {
    FRAME_ACTION = 0,       // event: the event of the action
    FRAME_PUBLICATION,      // event: the event published
    FRAME_METHOD,           // event: the name of the framework method
    FRAME_WATCH,            // event: what is called; no gclass code of its own
    FRAME_WATCH_NEXT,       // a watch that follows its gobj's next sibling (see walk_watch_t)
    FRAME_WATCH_PREV,       // a watch that follows its gobj's previous sibling
} frame_kind_t;

typedef struct dispatch_frame_s {
    struct dispatch_frame_s *prev;
    gobj_t *gobj;
    gobj_event_t event;
    frame_kind_t kind;
    BOOL destroyed;         // gobj_destroy() of `gobj` ran while the frame was live
} dispatch_frame_t;

/*
 *  A walk of the children of a gobj, watched. The callback, or the walk
 *  under it, may destroy more than the child it was given: the next
 *  sibling (the stop of a child destroys it), any number of siblings, or
 *  the gobj whose children are walked (a host that ends itself in the
 *  EV_STOPPED of a child). Up to 7.26.9 the next child was taken before the
 *  callback, and the walk went on with it freed.
 *
 *  The `next` frame keeps the place: when the child it watches leaves the
 *  list (gobj_destroy() takes it out), the frame moves to the sibling after
 *  it in the direction of the walk (move_walk_frames_off()), at the moment
 *  it leaves, so the place is never lost and the walk only goes forward: no
 *  child is given twice, none that is left is skipped, and a step costs the
 *  same however many children were destroyed.
 *
 *  A walk gives the children that existed when it began: the children
 *  created in between are added at the end of the list (their `__id__` is
 *  above `last_id`), and a walk forward ends at the first of them. A host
 *  that renews its transport when it stops would otherwise give the walk
 *  that stops it a new child to stop for ever. gobj_destroy_children()
 *  too: no new child can come to a gobj being destroyed (gobj_create2()
 *  refuses it), and those of a live one live on.
 *
 *  gobj_destroy() is the one place a child leaves a list, so it is the one
 *  caller of move_walk_frames_off(). A change of parent, which only gobj-js
 *  has, would be a second: it must call move_walk_frames_off()
 *  before its dl_delete(), and give the child a new `__id__` in its new list
 *  (dl_add() does), or a walk of the new parent that began before the move
 *  would take it for a child it had when it began.
 */
typedef struct {
    dispatch_frame_t owner;     // the gobj whose children are walked
    dispatch_frame_t cur;       // the child given to the callback
    dispatch_frame_t next;      // the child to give after it, kept in place
    size_t last_id;             // the `__id__` of the last child when the walk began
} walk_watch_t;

/*
 *  What the kw of a (un)subscription asks a subscription to hold: read once
 *  per search of the subscriptions, not once per subscription
 */
typedef struct {
    json_t *__config__;
    json_t *__global__;
    json_t *__local__;
    json_t *__filter__;
} subs_match_kw_t;

/***************************************************************
 *              Prototypes
 ***************************************************************/
PRIVATE void purge_posted_events(gobj_t *gobj);
PRIVATE void forget_found_event_types(void);
PRIVATE void push_dispatch_frame(
    dispatch_frame_t *frame,
    gobj_t *gobj,
    gobj_event_t event,
    frame_kind_t kind
);
PRIVATE void pop_dispatch_frame(dispatch_frame_t *frame);
PRIVATE void check_destroy_under_running_code(gobj_t *gobj);
PRIVATE void mark_dispatch_frames_destroyed(gobj_t *gobj);
PRIVATE void walk_watch_begin(walk_watch_t *watch, gobj_t *owner, BOOL backwards);
PRIVATE void walk_watch_step(walk_watch_t *watch, gobj_t *child, BOOL backwards);
PRIVATE gobj_t *walk_watch_next(walk_watch_t *watch);
PRIVATE gobj_t *walk_watch_first(walk_watch_t *watch, dl_list_t *children, BOOL backwards);
PRIVATE gobj_t *walk_watch_after_leaf(walk_watch_t *watch, gobj_t *leaf, BOOL backwards);
PRIVATE void walk_watch_end(walk_watch_t *watch);
PRIVATE void move_walk_frames_off(gobj_t *gobj);
PRIVATE BOOL start_destroys_it(gobj_t *gobj);
PRIVATE BOOL stop_destroys_it(gobj_t *gobj);
PRIVATE json_t *find_authzs(hgobj gobj, const char *authz, BOOL verbose);
PRIVATE json_t *gobj_hsdata(hgobj gobj); // Return is NOT YOURS
PRIVATE json_t *gobj_hsdata2(hgobj gobj, const char *name, gobj_t **gobj_found); // Return is NOT YOURS
PRIVATE json_t *gobj_hsdata3( // Return is NOT YOURS
    hgobj gobj,
    const char *name,
    gobj_t **gobj_found,
    json_t **jn_value
);
PRIVATE state_t *_find_state(gclass_t *gclass, gobj_state_t state_name);
PRIVATE int _register_service(gobj_t *gobj);
PRIVATE int _deregister_service(gobj_t *gobj);
PRIVATE int write_json_parameters(
    gobj_t *gobj,
    json_t *kw,     // not own
    json_t *jn_global  // not own
);
PRIVATE void mask_secret_attrs_of_gclass(gclass_t *gclass, json_t *jn_attrs, json_t *jn_secret_vars);
PRIVATE void mask_secret_tree_config(json_t *jn_tree, json_t *jn_secret_vars);
PRIVATE BOOL attr_is_secret(gclass_t *gclass, const char *attr);
PRIVATE BOOL secret_is_set(json_t *value);
PRIVATE json_t *new_secret_vars(void);
PRIVATE void collect_config_variables(json_t *jn_value, json_t *jn_secret_vars);
PRIVATE void mask_config_variables(json_t *jn_vars, json_t *jn_secret_vars);
PRIVATE void collect_secrets(gclass_t *gclass, json_t *jn_config, json_t *jn_secret_vars);
PRIVATE void trace_attrs_masked(
    hgobj gobj,
    gclass_t *gclass,
    json_t *jn_attrs,
    json_t *jn_secret_vars, // not owned, what collect_secrets() found elsewhere; NULL: none
    const char *msg
);
PRIVATE void trace_tree_config_masked(hgobj gobj, json_t *jn_tree, const char *msg);
PRIVATE void trace_config_variables_masked(
    hgobj gobj,
    gclass_t *gclass,
    json_t *jn_config,
    json_t *jn_vars,
    const char *msg
);
PRIVATE json_t *extract_all_mine(
     const char *gclass_name,
     const char *gobj_name,
     json_t *kw     // not own
);
PRIVATE int rc_walk_by_tree(
    dl_list_t *iter,
    walk_type_t walk_type,
    cb_walking_t cb_walking,
    void *user_data,
    void *user_data2,
    void *user_data3
);
PRIVATE int rc_walk_by_list(
    dl_list_t *iter,
    walk_type_t walk_type,
    cb_walking_t cb_walking,
    void *user_data,
    void *user_data2,
    void *user_data3
);
PRIVATE int rc_walk_by_level(
    dl_list_t *iter,
    walk_type_t walk_type,
    cb_walking_t cb_walking,
    void *user_data,
    void *user_data2,
    void *user_data3
);
PRIVATE int walk_list_watched(
    walk_watch_t *watch,
    gobj_t *child,
    walk_type_t walk_type,
    cb_walking_t cb_walking,
    void *user_data,
    void *user_data2,
    void *user_data3
);

PRIVATE int set_default(gobj_t *gobj, json_t *sdata, const sdata_desc_t *it);
PRIVATE void subs_recs_free(gobj_t *publisher);
PUBLIC void trace_vjson(
    hgobj gobj,
    int priority,
    json_t *jn_data,    // not owned
    const char *msgset,
    const char *fmt,
    va_list ap
);
PRIVATE event_action_t *_find_event_action(state_t *state, gobj_event_t event);
PRIVATE int _add_event_type(
    dl_list_t *dl,
    gobj_event_t event_name,
    event_flag_t event_flag
);

PRIVATE json_t *bit2level(
    const trace_level_t *internal_trace_level,
    const trace_level_t *user_trace_level,
    uint32_t bit
);
PRIVATE uint32_t level2bit(
    const trace_level_t *internal_trace_level,
    const trace_level_t *user_trace_level,
    const char *level
);
PRIVATE int json2item(
    gobj_t *gobj,
    json_t *sdata,
    const sdata_desc_t *it,
    json_t *jn_value // not owned
);
PRIVATE void log_attr_value_refused(
    gobj_t *gobj,
    const sdata_desc_t *it,
    json_t *value,
    const char *refused
);

PRIVATE hgobj gobj_create_tree0(
    hgobj parent_,
    json_t *jn_tree, // owned
    BOOL top_service
);

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE int argc;
PRIVATE char **argv;

PRIVATE char __initialized__ = 0;

#ifdef __linux__
PRIVATE struct utsname sys;
#endif

PRIVATE const char *sdata_flag_names[] = {
    "SDF_NOTACCESS",
    "SDF_RD",
    "SDF_WR",
    "SDF_REQUIRED",
    "SDF_PERSIST",
    "SDF_VOLATIL",
    "SDF_RESOURCE",
    "SDF_PKEY",
    "SDF_DEPRECATED",
    "SDF_FUTURE2",
    "SDF_WILD_CMD",
    "SDF_STATS",
    "SDF_FKEY",
    "SDF_RSTATS",
    "SDF_PSTATS",
    "SDF_AUTHZ_R",
    "SDF_AUTHZ_W",
    "SDF_AUTHZ_X",
    "SDF_AUTHZ_P",
    "SDF_AUTHZ_S",
    "SDF_AUTHZ_RS",
    "SDF_SECRET",
    0
};

PUBLIC const char *event_flag_names[] = { // Strings of event_flag_t type
    "EVF_NO_WARN_SUBS",
    "EVF_OUTPUT_EVENT",
    "EVF_SYSTEM_EVENT",
    "EVF_PUBLIC_EVENT",
    "EVF_AUTHZ_INJECT",
    "EVF_AUTHZ_SUBSCRIBE",
    0
};

PRIVATE const char *gclass_flag_names[] = {
    "gcflag_manual_start",
    "gcflag_no_check_output_events",
    "gcflag_ignore_unknown_attrs",
    "gcflag_required_start_to_play",
    "gcflag_singleton",
    0
};

PRIVATE const char *gobj_flag_names[] = {
    "gobj_flag_yuno",
    "gobj_flag_default_service",
    "gobj_flag_service",
    "gobj_flag_volatil",
    "gobj_flag_pure_child",
    "gobj_flag_autostart",
    "gobj_flag_autoplay",
    "gobj_flag_top_service",
    "gobj_flag_manual_start",
    0
};

/*
 *  System (gobj) output events
 */
PRIVATE dl_list_t dl_global_event_types;

PRIVATE int  __inside__ = 0;  // it's a counter
PRIVATE volatile int  __shutdowning__ = 0;
PRIVATE int  __exit_code__ = 0;
PRIVATE json_t * (*__global_command_parser_fn__)(
    hgobj gobj,
    const char *command,
    json_t *kw,
    hgobj src
) = 0;
PRIVATE json_t * (*__global_stats_parser_fn__)(
    hgobj gobj,
    const char *stats,
    json_t *kw,
    hgobj src
) = 0;
PRIVATE authorization_checker_fn __global_authorization_checker_fn__ = 0;
PRIVATE authentication_parser_fn __global_authentication_parser_fn__ = 0;

PRIVATE json_t *__jn_global_settings__ = 0;
PRIVATE int (*__global_startup_persistent_attrs_fn__)(void) = 0;
PRIVATE void (*__global_end_persistent_attrs_fn__)(void) = 0;
PRIVATE int (*__global_load_persistent_attrs_fn__)(hgobj gobj, json_t *keys) = 0;
PRIVATE int (*__global_save_persistent_attrs_fn__)(hgobj gobj, json_t *keys) = 0;
PRIVATE int (*__global_remove_persistent_attrs_fn__)(hgobj gobj, json_t *keys) = 0;
PRIVATE json_t * (*__global_list_persistent_attrs_fn__)(hgobj gobj, json_t *keys) = 0;

PRIVATE dl_list_t dl_gclass = {0};

/*
 *  The last event types gobj_find_event_type() found, by the flag asked:
 *  msg_ievent asks it the event of every inter-event received, and it walks
 *  the events of every gclass with strcasecmp(). Forgotten whenever a gclass
 *  or an event type is added or removed (forget_found_event_types()).
 */
#define FOUND_EVENT_TYPES 8
typedef struct {
    event_type_t *event_type;
    event_flag_t event_flag;
} found_event_type_t;
PRIVATE found_event_type_t found_event_types[FOUND_EVENT_TYPES];
PRIVATE int found_event_types_next = 0;

/*
 *  Messages posted with gobj_post_event(), pending for the next cycle.
 *
 *  The limit is not a capacity to size: in a healthy yuno the queue holds
 *  none or one. It is there because this call is the natural thing to reach
 *  for when somebody wants a work queue, and a queue that grows without a
 *  ceiling turns that misuse into a yuno that swells until the node dies.
 *  Reaching the limit is a design error and says so.
 */
#define MAX_POSTED_EVENTS 10000
PRIVATE dl_list_t dl_posted_events = {0};

PRIVATE dispatch_frame_t *dispatch_top = NULL;  // innermost dispatch in progress

PRIVATE json_t *__jn_services__ = 0;        // Dict "service": (json_int_t)(uintptr_t)gobj
PRIVATE json_t *__jn_extra_global_vars__ = 0; // Extra entries merged into gobj_global_variables()
PRIVATE dl_list_t dl_trans_filter = {0};
PRIVATE int trace_machine_format = 1;       // 0 legacy, 1 simpler, 2 full
/*
 *  Global trace levels
 */
PRIVATE const trace_level_t s_global_trace_level[16] = {
    {"machine",         "Trace machine"},
    {"create_delete",   "Trace create/delete of gobjs"},
    {"create_delete2",  "Trace create/delete of gobjs level 2: with kw"},
    {"subscriptions",   "Trace subscriptions of gobjs"},
    {"start_stop",      "Trace start/stop of gobjs"},
    {"ev_kw",           "Trace event keywords"},
    {"authzs",          "Trace authorizations"},
    {"states",          "Trace change of states"},
    {"gbuffers",        "Trace gbuffers"},
    {"timer",           "Trace timers"},
    {"fs",              "Trace file system"},
    {"liburing",        "Trace liburing mixins"},
    {"timer_periodic",  "Trace periodic timers"},
    {"liburing_timer",  "Trace liburing timer"},
    {"commands",        "Trace commands"},
    {0, 0}
};

#define __trace_gobj_create_delete__(gobj)  (gobj_trace_level(gobj) & TRACE_CREATE_DELETE)
#define __trace_gobj_create_delete2__(gobj) (gobj_trace_level(gobj) & (TRACE_CREATE_DELETE2))
#define __trace_gobj_subscriptions__(gobj)  (gobj_trace_level(gobj) & TRACE_SUBSCRIPTIONS)
#define __trace_gobj_start_stop__(gobj)     (gobj_trace_level(gobj) & TRACE_START_STOP)
#define __trace_gobj_ev_kw__(gobj)          (gobj_trace_level(gobj) & TRACE_EV_KW)
#define __trace_gobj_authzs__(gobj)         (gobj_trace_level(gobj) & TRACE_AUTHZS)
#define __trace_gobj_states__(gobj)         (gobj_trace_level(gobj) & TRACE_STATES)

PRIVATE uint32_t __global_trace_level__ = 0;
PRIVATE uint32_t __global_trace_no_level__ = 0;
PRIVATE volatile uint32_t __deep_trace__ = 0;

PRIVATE gobj_t * __yuno__ = 0;
PRIVATE gobj_t * __default_service__ = 0;

PRIVATE int (*__audit_command_cb__)(
    const char *audit_command,
    json_t *kw,
    void *user_data
) = 0;
PRIVATE void *__audit_command_user_data__ = 0;

/*---------------------------------------------*
 *      Global authz levels TODO review all authz
 *---------------------------------------------*/
PRIVATE sdata_desc_t pm_read_attr[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "path",         0,              0,          "Attribute path"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_write_attr[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "path",         0,              0,          "Attribute path"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_exec_cmd[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "command",      0,              0,          "Command name"),
SDATAPM (DTP_JSON,      "kw",           0,              0,          "command's kw"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_inject_event[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "event",        0,              0,          "Event name"),
SDATAPM (DTP_JSON,      "kw",           0,              0,          "event's kw"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_subs_event[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "event",        0,              0,          "Event name"),
SDATAPM (DTP_JSON,      "kw",           0,              0,          "event's kw"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_read_stats[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "stats",        0,              0,          "Stats name"),
SDATAPM (DTP_JSON,      "kw",           0,              0,          "stats's kw"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_reset_stats[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "stats",        0,              0,          "Stats name"),
SDATAPM (DTP_JSON,      "kw",           0,              0,          "stats's kw"),
SDATA_END()
};

PRIVATE sdata_desc_t global_authz_table[] = {
/*-AUTHZ-- type---------name--------------------flag----alias---items---description--*/
SDATAAUTHZ (DTP_SCHEMA, "__read_attribute__",   0,      0,      pm_read_attr, "Authorization to read gobj's attributes"),
SDATAAUTHZ (DTP_SCHEMA, "__write_attribute__",  0,      0,      pm_write_attr, "Authorization to write gobj's attributes"),
SDATAAUTHZ (DTP_SCHEMA, "__execute_command__",  0,      0,      pm_exec_cmd, "Authorization to execute gobj's commands"),
SDATAAUTHZ (DTP_SCHEMA, "__inject_event__",     0,      0,      pm_inject_event, "Authorization to inject events to gobj"),
SDATAAUTHZ (DTP_SCHEMA, "__subscribe_event__",  0,      0,      pm_subs_event, "Authorization to subscribe events of gobj"),
SDATAAUTHZ (DTP_SCHEMA, "__read_stats__",       0,      0,      pm_read_stats, "Authorization to read gobj's stats"),
SDATAAUTHZ (DTP_SCHEMA, "__reset_stats__",      0,      0,      pm_reset_stats, "Authorization to reset gobj's stats"),
SDATA_END()
};




                    /*---------------------------------*
                     *      Start up functions
                     *---------------------------------*/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE inline BOOL is_commands_tracing(gobj_t * gobj)
{
    if(__deep_trace__ > 1) {
        return TRUE;
    }
    if(!gobj) {
        return FALSE;
    }
    uint32_t trace =
        __global_trace_level__ & TRACE_COMMANDS ||
        gobj->trace_level & TRACE_COMMANDS ||
        gobj->gclass->trace_level & TRACE_COMMANDS;

    return trace?TRUE:FALSE;
}

/***************************************************************************
 *  Must trace? TODO set FALSE in non-debug compilation
 ***************************************************************************/
PRIVATE inline BOOL is_machine_tracing(gobj_t * gobj, gobj_event_t event)
{
    if(__deep_trace__ > 1) {
        return TRUE;
    }
    if(!gobj) {
        return FALSE;
    }
    uint32_t trace =
        __global_trace_level__ & TRACE_MACHINE ||
        gobj->trace_level & TRACE_MACHINE ||
        gobj->gclass->trace_level & TRACE_MACHINE ||
        ((__global_trace_level__ & TRACE_TIMER_PERIODIC) && event == EV_TIMEOUT_PERIODIC) ||
        ((__global_trace_level__ & TRACE_TIMER) && event == EV_TIMEOUT);

    return trace?TRUE:FALSE;
}

/***************************************************************************
 *  Must no trace? TODO set FALSE in non-debug compilation
 ***************************************************************************/
PRIVATE inline BOOL is_machine_not_tracing(gobj_t * gobj, gobj_event_t event)
{
    if(__deep_trace__ > 1) {
        return FALSE;
    }
    if(!gobj) {
        return TRUE;
    }
    uint32_t no_trace =
        __global_trace_no_level__ & TRACE_MACHINE ||
        gobj->no_trace_level & TRACE_MACHINE ||
        gobj->gclass->no_trace_level & TRACE_MACHINE ||
        ((__global_trace_no_level__ & TRACE_TIMER_PERIODIC) && event == EV_TIMEOUT_PERIODIC) ||
        ((__global_trace_no_level__ & TRACE_TIMER) && event == EV_TIMEOUT);

    return no_trace?TRUE:FALSE;
}

/***************************************************************************
 *  Initialize the yuno
 ***************************************************************************/
PUBLIC int gobj_start_up(
    int                         argc_,                  /* pass main() arguments */
    char                        *argv_[],               /* pass main() arguments */
    const json_t                *jn_global_settings,    /* NOT owned */
    const persistent_attrs_t    *persistent_attrs,
    json_function_fn            global_command_parser,  /* if NULL, use internal command parser */
    json_function_fn            global_statistics_parser, /* if NULL, use internal stats parser */
    authorization_checker_fn    global_authorization_checker, /* authorization checker function */
    authentication_parser_fn    global_authentication_parser  /* authentication parser function */
) {
    if(__initialized__) {
        return -1;
    }
    argc = argc_;
    argv = argv_;

    glog_init();

    __shutdowning__ = 0;
    __jn_global_settings__ =  json_deep_copy(jn_global_settings);

    __global_startup_persistent_attrs_fn__ = persistent_attrs?persistent_attrs->startup:NULL;
    __global_end_persistent_attrs_fn__ = persistent_attrs?persistent_attrs->end:NULL;
    __global_load_persistent_attrs_fn__ = persistent_attrs?persistent_attrs->load:NULL;
    __global_save_persistent_attrs_fn__ = persistent_attrs?persistent_attrs->save:NULL;
    __global_remove_persistent_attrs_fn__ = persistent_attrs?persistent_attrs->remove:NULL;
    __global_list_persistent_attrs_fn__ = persistent_attrs?persistent_attrs->list:NULL;
    __global_command_parser_fn__ = global_command_parser;
    __global_stats_parser_fn__ = global_statistics_parser;
    __global_authorization_checker_fn__ = global_authorization_checker;
    __global_authentication_parser_fn__ = global_authentication_parser;

    if(__global_startup_persistent_attrs_fn__) {
        __global_startup_persistent_attrs_fn__();
    }

#ifdef __linux__
    if(uname(&sys)==0) {
        change_char(sys.machine, '_', '-');
    }
#endif

    /*----------------------------------------*
     *          Build Global Events
     *----------------------------------------*/
    event_type_t global_events[] = {
        {EV_STATE_CHANGED,  EVF_SYSTEM_EVENT|EVF_OUTPUT_EVENT|EVF_NO_WARN_SUBS},
        {0, 0}
    };
    dl_init(&dl_global_event_types, 0);

    event_type_t *event_types = global_events;
    while(event_types && event_types->event_name) {
        _add_event_type(&dl_global_event_types, event_types->event_name, event_types->event_flag);
        event_types++;
    }

    dl_init(&dl_gclass, 0);
    __jn_services__ = json_object();

    dl_init(&dl_trans_filter, 0);

    kw_add_binary_type(
        "gbuffer",
        "__gbuffer___",
        (serialize_fn_t)gbuffer_serialize,
        (deserialize_fn_t)gbuffer_deserialize_from_peer,    // kw_deserialize(): a kw of a peer
        (incref_fn_t)gbuffer_incref,
        (decref_fn_t)gbuffer_decref
    );

    __initialized__ = TRUE;

    return 0;
}

/***************************************************************************
 *  Mark shutdowning
 ***************************************************************************/
PUBLIC void gobj_set_shutdown(void)
{
    if(__shutdowning__) {
        return;
    }
    __shutdowning__ = 1;
}

/***************************************************************************
 *  Check if yuno is shutdowning
 ***************************************************************************/
PUBLIC BOOL gobj_is_shutdowning(void)
{
    return __shutdowning__;
}

/***************************************************************************
 *  set return code to exit when running as daemon
 ***************************************************************************/
PUBLIC void gobj_set_exit_code(int exit_code)
{
    __exit_code__ = exit_code;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int gobj_get_exit_code(void)
{
    return __exit_code__;
}

/***************************************************************************
 *  De-initialize the gobj's system, destroy yuno and free resources
 ***************************************************************************/
PUBLIC void gobj_end(void)
{
    if(!__initialized__) {
        return;
    }

    if(__yuno__) {
        gobj_log_info(0, 0,
            "msgset",           "%s", MSGSET_STARTUP,
            "msg",              "%s", "Yuno stopped, gobj end",
            "hostname",         "%s", get_hostname(),
            "node_uuid",        "%s", node_uuid(),
            "yuno",             "%s", gobj_yuno_role_plus_name(),
            NULL
        );
        gobj_destroy(__yuno__);
        __yuno__ = 0;
    }

    /*
     *  Messages still posted when the loop is over.
     *
     *  Destroying the yuno above purged the tree's own, so anything left
     *  here belongs to a gobj outside it. Say how many were dropped: they
     *  are work somebody queued and nobody will do, and silence about it
     *  hides the design error that queued them after the loop.
     */
    if(dl_size(&dl_posted_events) > 0) {
        gobj_log_warning(0, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Posted events DROPPED, never delivered",
            "pending",      "%d", (int)dl_size(&dl_posted_events),
            NULL
        );

        posted_event_t *msg;
        while((msg = dl_first(&dl_posted_events))) {
            dl_delete(&dl_posted_events, msg, 0);
            KW_DECREF(msg->kw)
            GBMEM_FREE(msg)
        }
    }

    gclass_t *gclass;
    while((gclass = dl_first(&dl_gclass))) {
        gclass_unregister(gclass);
    }

    event_type_t *event_type;
    while((event_type = dl_first(&dl_global_event_types))) {
        dl_delete(&dl_global_event_types, event_type, 0);
        GBMEM_FREE(event_type);
    }

    JSON_DECREF(__jn_services__)
    JSON_DECREF(__jn_extra_global_vars__)
    JSON_DECREF(__jn_global_settings__)

    comm_prot_free();

    __initialized__ = FALSE;
}




                    /*---------------------------------*
                     *      GClass functions
                     *---------------------------------*/




/***************************************************************************
 *  A required parameter of a command can be given without its key, in the
 *  order of the table, and the line is split by blanks. A secret written
 *  with blanks spills into what follows it: as the LAST required parameter,
 *  what spills is extra text, which the parser takes as the rest of the
 *  secret and never shows; before another required parameter, a piece of
 *  the secret becomes that parameter's value (shown in the command traces
 *  and in its errors); the rest is extra text, refused and not echoed (a
 *  command with a secret parameter never echoes its extra text). So a
 *  required secret -- SDF_SECRET or a secret's name, as the
 *  parser tells them -- must be the last required parameter. Up to 7.25.21
 *  such a table was accepted.
 ***************************************************************************/
PRIVATE int check_secret_positional_params(
    gclass_name_t gclass_name,
    const sdata_desc_t *command_table
)
{
    for(const sdata_desc_t *cmd = command_table; cmd && cmd->name; cmd++) {
        const char *secret = NULL;
        for(const sdata_desc_t *ip = cmd->schema; ip && ip->name; ip++) {
            if(ip->flag & SDF_NOTACCESS) {
                continue;
            }
            if(!(ip->flag & SDF_REQUIRED)) {
                break;  // the positional ones are the leading required ones
            }
            if(secret) {
                gobj_log_error(NULL, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_PARAMETER,
                    "msg",          "%s", "A required secret parameter must be the last required one: a secret written with blanks would spill into the next",
                    "gclass",       "%s", gclass_name,
                    "command",      "%s", cmd->name,
                    "secret",       "%s", secret,
                    "next",         "%s", ip->name,
                    NULL
                );
                return -1;
            }
            if((ip->flag & SDF_SECRET) || is_secret_name(ip->name, strlen(ip->name))) {
                secret = ip->name;
            }
        }
    }
    return 0;
}

#ifndef ESP_PLATFORM
/***************************************************************************
 *  An attribute flagged SDF_SECRET carries a secret's name
 *  (is_secret_name()). The flag masks it where its gclass is asked
 *  (view-attrs, view-config, the create_delete2 trace); everywhere else a
 *  secret is told by its name -- the machine trace with ev_kw of a kw that
 *  carries it, a dump of a peer's kw, any json_mask_secrets() with no
 *  gclass at hand -- and a secret named `vault` showed there in clear.
 *  Refused, fail closed: the gclass is not created.
 *
 *  Not on the ESP32 port (ESP_PLATFORM): its C_WIFI declares `wifi_list`
 *  SDF_SECRET, and the check would refuse that gclass.
 ***************************************************************************/
PRIVATE int check_secret_attrs_named(
    gclass_name_t gclass_name,
    const sdata_desc_t *attrs_table
)
{
    for(const sdata_desc_t *it = attrs_table; it && it->name; it++) {
        if((it->flag & SDF_SECRET) && !is_secret_name(it->name, strlen(it->name))) {
            gobj_log_error(NULL, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "A SDF_SECRET attribute must have a secret's name: elsewhere than its gclass it is masked by its name only",
                "gclass",       "%s", gclass_name,
                "attribute",    "%s", it->name,
                NULL
            );
            return -1;
        }
    }
    return 0;
}
#endif

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC hgclass gclass_create( // create and register gclass
    gclass_name_t gclass_name,
    event_type_t *event_types,
    states_t *states,
    const GMETHODS *gmt,
    const LMETHOD *lmt,
    const sdata_desc_t *attrs_table,
    size_t priv_size,
    const sdata_desc_t *authz_table,
    const sdata_desc_t *command_table,
    const trace_level_t *s_user_trace_level,
    gclass_flag_t gclass_flag
) {
    if(!__initialized__) {
        return NULL;
    }

    if(strchr(gclass_name, '`') || strchr(gclass_name, '^') || strchr(gclass_name, '.')) {
        gobj_log_error(0, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "GClass name CANNOT have '.' or '^' or '`' char",
            "gclass",       "%s", gclass_name,
            NULL
        );
        return NULL;
    }

    if(gclass_find_by_name(gclass_name)) {
        gobj_log_error(NULL, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gclass_name ALREADY exists",
            "gclass_name",  "%s", gclass_name,
            NULL
        );
        return NULL;
    }

    if(empty_string(gclass_name)) {
        gobj_log_error(NULL, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gclass_name EMPTY",
            NULL
        );
        return NULL;
    }

    /*
     *  Every reader of the table walks it to its SDATA_END() with no NULL
     *  guard. Up to 7.32.13 a NULL table was taken here, and the first
     *  gobj_create() of the gclass crashed in gobj_sdata_create().
     */
    if(!attrs_table) {
        gobj_log_error(NULL, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "GClass without a table of attributes: a gclass with no attributes still needs a table holding SDATA_END()",
            "gclass_name",  "%s", gclass_name,
            NULL
        );
        return NULL;
    }

    if(check_secret_positional_params(gclass_name, command_table) < 0) {
        return NULL;    // Error already logged
    }

#ifndef ESP_PLATFORM
    if(check_secret_attrs_named(gclass_name, attrs_table) < 0) {
        return NULL;    // Error already logged
    }
#endif

#ifdef ESP_PLATFORM
    if(strlen(gclass_name) > 15) {
        gobj_log_error(NULL, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gclass_name name TOO LONG for ESP32",
            "gclass_name",  "%s", gclass_name,
            "len",          "%d", (int)strlen(gclass_name),
            NULL
        );
        abort();
    }
#endif

    gclass_t *gclass = GBMEM_MALLOC(sizeof(*gclass));
    if(gclass == NULL) {
        gobj_log_error(NULL, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MEMORY,
            "msg",          "%s", "No memory",
            "gclass_name",  "%s", gclass_name,
            "size",         "%d", (int)sizeof(*gclass),
            NULL
        );
        return NULL;
    }

    dl_add(&dl_gclass, gclass);
    forget_found_event_types();
    gclass->gclass_name = gclass_name;  // DANGER gbmem_strdup(gclass_name); 14/11/2024
    gclass->gmt = gmt;
    gclass->lmt = lmt;
    gclass->attrs_table = attrs_table;
    gclass->priv_size = priv_size;
    gclass->authz_table = authz_table;
    gclass->command_table = command_table;
    gclass->s_user_trace_level = s_user_trace_level;
    gclass->gclass_flag = gclass_flag;

    /*----------------------------------------*
     *          Build States
     *----------------------------------------*/
    states_t *state = states;
    while(state && state->state_name) {
        if(gclass_add_state(gclass, state->state_name)<0) {
            // Error already logged
            gclass_unregister(gclass);
            return NULL;
        }

        ev_action_t *ev_action_list = state->ev_action_list;
        while(ev_action_list && ev_action_list->event) {
            gclass_add_ev_action(
                gclass,
                state->state_name,
                ev_action_list->event,
                ev_action_list->action,
                ev_action_list->next_state
            );
            ev_action_list++;
        }

        state++;
    }

    /*----------------------------------------*
     *          Build Events
     *----------------------------------------*/
    event_type_t *event_type = event_types;
    while(event_type && event_type->event_name) {
        if(gclass_event_type(gclass, event_type->event_name)) {
            gobj_log_error(0, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "SMachine: event repeated in input_events",
                "gclass",       "%s", gclass->gclass_name,
                "event",        "%s", event_type->event_name,
                NULL
            );
            gclass_unregister(gclass);
            return NULL;
        }

        gclass_add_event_type(gclass, event_type->event_name, event_type-> event_flag);
        event_type++;
    }

    /*----------------------------------------*
     *          Check FSM
     *----------------------------------------*/
    if(!gclass->fsm_checked) {
        if(gclass_check_fsm(gclass)<0) {
            gclass_unregister(gclass);
            return NULL;
        }
        gclass->fsm_checked = TRUE;
    }

    return gclass;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int gclass_add_state(
    hgclass hgclass,
    gobj_state_t state_name
) {
    if(!hgclass) {
        gobj_log_error(NULL, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "hgclass NULL",
            NULL
        );
        return -1;
    }

    gclass_t *gclass = (gclass_t *)hgclass;

    if(_find_state(gclass, state_name)) {
        gobj_log_error(NULL, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "state already exists",
            "state",        "%s", state_name,
            NULL
        );
        return -1;
    }


    state_t *state = GBMEM_MALLOC(sizeof(*state));
    if(state == NULL) {
        gobj_log_error(NULL, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MEMORY,
            "msg",          "%s", "No memory",
            "state",        "%s", state_name,
            "size",         "%d", (int)sizeof(*state),
            NULL
        );
        return -1;
    }

    state->state_name = state_name;

    dl_add(&gclass->dl_states, state);

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE state_t *_find_state(gclass_t *gclass, gobj_state_t state_name)
{
    state_t *state = dl_first(&gclass->dl_states);
    while(state) {
        if(state_name == state->state_name) {
            return state;
        }
        state = dl_next(state);
    }
    return NULL;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE event_action_t *_find_event_action(state_t *state, gobj_event_t event_name)
{
    event_action_t *event_action = dl_first(&state->dl_actions);
    while(event_action) {
        if(event_name == event_action->event_name) {
            return event_action;
        }
        event_action = dl_next(event_action);
    }
    return NULL;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int gclass_add_ev_action(
    hgclass hgclass,
    gobj_state_t state_name,
    gobj_event_t event_name,
    gobj_action_fn action,
    gobj_state_t next_state
) {
    if(!hgclass) {
        gobj_log_error(NULL, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "hgclass NULL",
            NULL
        );
        return -1;
    }
    if(empty_string(state_name)) {
        gobj_log_error(NULL, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "state_name EMPTY",
            NULL
        );
        return -1;
    }

    gclass_t *gclass = (gclass_t *)hgclass;

    state_t *state = _find_state(gclass, state_name);
    if(!state) {
        gobj_log_error(NULL, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "state not found",
            "gclass",       "%s", gclass->gclass_name,
            "state",        "%s", state_name,
            NULL
        );
        return -1;
    }

    if(_find_event_action(state, event_name)) {
        gobj_log_error(NULL, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "event already exists",
            "gclass",       "%s", gclass->gclass_name,
            "state",        "%s", state_name,
            "event",        "%s", event_name,
            NULL
        );
        return -1;
    }

    event_action_t *event_action = GBMEM_MALLOC(sizeof(*event_action));
    if(event_action == NULL) {
        gobj_log_error(NULL, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MEMORY,
            "msg",          "%s", "No memory",
            "gclass",       "%s", gclass->gclass_name,
            "state",        "%s", state_name,
            "event",        "%s", event_name,
            "size",         "%d", (int)sizeof(*state),
            NULL
        );
        return -1;
    }

    event_action->event_name = event_name;
    event_action->action = action;
    event_action->next_state = next_state;

    dl_add(&state->dl_actions, event_action);

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int gclass_add_event_type(
    hgclass gclass_,
    gobj_event_t event_name,
    event_flag_t event_flag
)
{
    gclass_t *gclass = gclass_;

    return _add_event_type(&gclass->dl_events, event_name, event_flag);
}

/***************************************************************************
 *  What gobj_find_event_type() found is no longer the first match once a
 *  gclass or an event type is added or removed.
 ***************************************************************************/
PRIVATE void forget_found_event_types(void)
{
    memset(found_event_types, 0, sizeof(found_event_types));
    found_event_types_next = 0;
}

/***************************************************************************
 *  Find a **string event** in any gclass
 ***************************************************************************/
PUBLIC event_type_t *gobj_find_event_type(const char *event, event_flag_t event_flag, BOOL verbose)
{
    /*
     *  Found before, with the same flag, for a name equal to this one but
     *  for case: the walk below would find the same one first, since
     *  nothing was added or removed since then.
     */
    for(int i=0; i<FOUND_EVENT_TYPES; i++) {
        found_event_type_t *found = &found_event_types[i];
        if(found->event_type && found->event_flag == event_flag &&
                strcasecmp(found->event_type->event_name, event)==0) {
            return found->event_type;
        }
    }

    gclass_t *gclass = dl_first(&dl_gclass);
    while(gclass) {
        event_t *event_ = dl_first(&gclass->dl_events);
        while(event_) {
            if(!event_flag || (event_->event_type.event_flag & event_flag)) {
                if(event_->event_type.event_name && strcasecmp(event_->event_type.event_name, event)==0) {
                    found_event_type_t *found = &found_event_types[found_event_types_next];
                    found->event_type = &event_->event_type;
                    found->event_flag = event_flag;
                    found_event_types_next = (found_event_types_next + 1) % FOUND_EVENT_TYPES;
                    return &event_->event_type;
                }
            }
            event_ = dl_next(event_);
        }
        gclass = dl_next(gclass);
    }
    if(verbose) {
        gobj_log_error(NULL, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "EVENT NOT FOUND",
            "event",        "%s", event,
            NULL
        );
    }
    return NULL;
}

/***************************************************************************
 *  Find a public HACK string event in any gclass
 ***************************************************************************/
PUBLIC gobj_event_t gclass_find_public_event(const char *event, BOOL verbose)
{
    event_type_t *event_type = gobj_find_event_type(event, EVF_PUBLIC_EVENT, verbose);
    if(event_type) {
        return event_type->event_name;
    }
    return NULL;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC void gclass_unregister(hgclass hgclass)
{
    gclass_t *gclass = (gclass_t *)hgclass;

    if(gclass->instances > 0) {
        gobj_log_error(NULL, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Cannot unregister gclass: instances in use",
            "gclass",       "%s", gclass->gclass_name,
            "instances",    "%d", gclass->instances,
            NULL
        );
        return;
    }

    forget_found_event_types();

    state_t *state;
    while((state = dl_first(&gclass->dl_states))) {
        dl_delete(&gclass->dl_states, state, 0);

        event_action_t *event_action;
        while((event_action = dl_first(&state->dl_actions))) {
            dl_delete(&state->dl_actions, event_action, 0);
            GBMEM_FREE(event_action);
        }

        GBMEM_FREE(state);
    }

    event_type_t *event_type;
    while((event_type = dl_first(&gclass->dl_events))) {
        dl_delete(&gclass->dl_events, event_type, 0);
        GBMEM_FREE(event_type);
    }

    dl_delete(&dl_gclass, gclass, gbmem_free);
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC gclass_name_t gclass_gclass_name(hgclass gclass_)
{
    gclass_t *gclass = gclass_;
    if(!gclass) {
        // Silence
        return NULL;
    }
    return gclass->gclass_name;
}

/***************************************************************************
 *
 ***************************************************************************/
BOOL gclass_has_attr(hgclass gclass, const char* name)
{
    if(!gclass) { // WARNING must be a silence function!
        return FALSE;
    }
    if(empty_string(name)) {
        return FALSE;
    }
    return gclass_attr_desc(gclass, name, FALSE)?TRUE:FALSE;
}

/***************************************************************************
 *
 ***************************************************************************/
BOOL gclass_with_mt_play(hgclass gclass_)
{
    gclass_t *gclass = gclass_;
    if(gclass->gmt->mt_play) {
        return TRUE;
    } else {
        return FALSE;
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *gclass_gclass_register(void)
{
    json_t *jn_register = json_array();

    gclass_t *gclass = dl_first(&dl_gclass);
    while(gclass) {
        json_t *jn_gclass = json_object();
        json_object_set_new(
            jn_gclass,
            "gclass",
            json_string(gclass->gclass_name)
        );
        json_object_set_new(
            jn_gclass,
            "instances",
            json_integer(gclass->instances)
        );

        json_array_append_new(jn_register, jn_gclass);
        gclass = dl_next(gclass);
    }

    return jn_register;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC hgclass gclass_find_by_name(gclass_name_t gclass_name) // gclass_name can be 'char *' or gclass_name_t
{
    if(!gclass_name) {
        // Silence
        return NULL;
    }

    /*
     *  Find firstly by name type
     */
    gclass_t *gclass = dl_first(&dl_gclass);
    while(gclass) {
        if(gclass_name == gclass->gclass_name) {
            return gclass;
        }
        gclass = dl_next(gclass);
    }

    /*
     *  Find firstly by name str
     */
    gclass = dl_first(&dl_gclass);
    while(gclass) {
        if(strcmp(gclass_name, gclass->gclass_name)==0) {
            return gclass;
        }
        gclass = dl_next(gclass);
    }

    return NULL;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int _add_event_type(
    dl_list_t *dl,
    gobj_event_t event_name,
    event_flag_t event_flag
) {
    if(empty_string(event_name)) {
        return -1;
    }

    event_t *event = GBMEM_MALLOC(sizeof(*event));
    if(event == NULL) {
        gobj_log_error(NULL, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MEMORY,
            "msg",          "%s", "No memory",
            "size",         "%d", (int)sizeof(*event),
            NULL
        );
        return -1;
    }

    event->event_type.event_name = event_name;
    event->event_type.event_flag = event_flag;

    forget_found_event_types();
    return dl_add(dl, event);
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC event_type_t *gclass_event_type(hgclass gclass_, gobj_event_t event)
{
    gclass_t *gclass = gclass_;
    event_t *event_ = dl_first(&gclass->dl_events);
    while(event_) {
        if(event_->event_type.event_name && event_->event_type.event_name == event) {
            return &event_->event_type;
        }
        event_ = dl_next(event_);
    }
    return 0;
}

/***************************************************************************
 *  Check smachine
 ***************************************************************************/
PUBLIC int gclass_check_fsm(hgclass gclass_)
{
    gclass_t *gclass = gclass_;
    int ret = 0;

    /*
     *  check states
     */
    if(!dl_size(&gclass->dl_states)) {
        gobj_log_error(0,0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "GClass without states",
            "gclass",       "%s", gclass->gclass_name,
            NULL
        );
        ret += -1;
    }

    /*
     *  check state's event in input_list
     */
    state_t *state = dl_first(&gclass->dl_states);
    while(state) {
        // gobj_state_t state_name;
        // dl_list_t dl_actions;

        event_action_t *event_action = dl_first(&state->dl_actions);
        while(event_action) {
            // gobj_event_t event;
            // gobj_action_fn action;
            // gobj_state_t next_state;
            event_type_t *event_type = gclass_event_type(
                gclass, event_action->event_name
            );
            if(!event_type) {
                gobj_log_error(0, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_INTERNAL,
                    "msg",          "%s", "SMachine: state's event NOT in input_events",
                    "gclass",       "%s", gclass->gclass_name,
                    "state",        "%s", state->state_name,
                    "event",        "%s", event_action->event_name,
                    NULL
                );
                ret += -1;
            }

            if(event_action->next_state) {
                state_t *next_state = _find_state(gclass, event_action->next_state);
                if(!next_state) {
                    gobj_log_error(0, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_INTERNAL,
                        "msg",          "%s", "SMachine: next state NOT in state names",
                        "gclass",       "%s", gclass->gclass_name,
                        "state",        "%s", state->state_name,
                        "next_state",   "%s", event_action->next_state,
                        NULL
                    );
                    ret += -1;
                }
            }

            /*
             *  Next: event/action/state
             */
            event_action = dl_next(event_action);
        }

        /*
         *  Next: state
         */
        state = dl_next(state);
    }

    /*
     *  check input_list's event in state
     */
    event_t *event_ = dl_first(&gclass->dl_events);
    while(event_) {
        // gobj_event_t event_type.event_name;
        // event_flag_t event_type.event_flag;

        if(!(event_->event_type.event_flag & EVF_OUTPUT_EVENT)) {
            BOOL found = FALSE;
            state = dl_first(&gclass->dl_states);
            while(state) {
                event_action_t *ev_ac = _find_event_action(state, event_->event_type.event_name);
                if(ev_ac) {
                    found = TRUE;
                }
                state = dl_next(state);
            }

            if(!found) {
                gobj_log_error(0, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_INTERNAL,
                    "msg",          "%s", "SMachine: input_list's event NOT in state",
                    "gclass",       "%s", gclass->gclass_name,
                    "event",        "%s", event_->event_type.event_name,
                    NULL
                );
                ret += -1;
            }
        }

        /*
         *  Next: event
         */
        event_ = dl_next(event_);
    }

    return ret;
}




                    /*---------------------------------*
                     *      GObj creation functions
                     *---------------------------------*/




/***************************************************************************
 *  TODO IEvent_cli=C_IEVENT_CLI remove when agent is migrated to YunetaS
 ***************************************************************************/
PRIVATE const char *old_to_new_gclass_name(const char *gclass_name)
{
    if(strcasecmp(gclass_name, "IEvent_cli")==0) {
        return "C_IEVENT_CLI";
    } else if(strcasecmp(gclass_name, "IOGate")==0) {
        return "C_IOGATE";
    } else if(strcasecmp(gclass_name, "Channel")==0) {
        return "C_CHANNEL";
    } if(strcasecmp(gclass_name, "GWebSocket")==0) {
        return "C_WEBSOCKET";
    }
    return gclass_name;
}

/***************************************************************************
 *  Return a list of services information
 ***************************************************************************/
PUBLIC json_t *gobj_services(void)
{
    json_t *jn_register = json_array();

    const char *key; json_t *jn_service;
    json_object_foreach(__jn_services__, key, jn_service) {
        gobj_t *gobj = (gobj_t *)(uintptr_t)json_integer_value(jn_service);
        json_t *jn_srv = json_object();

        json_object_set_new(
            jn_srv,
            "gclass",
            json_string(gobj_gclass_name(gobj))
        );
        json_object_set_new(
            jn_srv,
            "service",
            json_string(key)
        );

        BOOL top_service = (gobj->gobj_flag & (gobj_flag_top_service))?TRUE:FALSE;
        json_object_set_new(
            jn_srv,
            "top-service",
            json_boolean(top_service)
        );

        json_object_set_new(
            jn_srv,
            "priority",
            json_integer(gobj->priority)
        );

        BOOL with_cmds = gobj->gclass->command_table?TRUE:FALSE;
        json_object_set_new(
            jn_srv,
            "cmds",
            json_boolean(with_cmds)
        );
        json_array_append_new(jn_register, jn_srv);
    }

    return jn_register;
}

/***************************************************************************
 *  Return a list of top service's gobjs and his priorities
 ***************************************************************************/
PUBLIC json_t *gobj_top_services(void)
{
    json_t *jn_register = json_array();

    const char *key; json_t *jn_service;
    json_object_foreach(__jn_services__, key, jn_service) {
        gobj_t *gobj = (gobj_t *)(uintptr_t)json_integer_value(jn_service);
        if(gobj->gobj_flag & (gobj_flag_top_service)) {
            json_t *jn_srv = json_object();
            json_object_set_new(
                jn_srv,
                "gclass",
                json_string(gobj_gclass_name(gobj))
            );
            json_object_set_new(
                jn_srv,
                "service",
                json_string(key)
            );

            json_object_set_new(jn_srv, "gobj", json_integer((json_int_t)(uintptr_t)gobj));
            json_object_set_new(jn_srv, "priority", json_integer(gobj->priority));
            json_object_set_new(jn_srv, "gobj_flag", json_integer(gobj->gobj_flag));
            json_array_append_new(jn_register, jn_srv);
        }
    }

    return jn_register;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC hgobj gobj_create2(
    const char *gobj_name,
    gclass_name_t gclass_name,
    json_t *kw, // owned
    hgobj parent_,
    gobj_flag_t gobj_flag
) {
    gobj_t *parent = parent_;

    /*--------------------------------*
     *      Check parameters
     *--------------------------------*/
    if(strlen(gobj_name) > GOBJ_NAME_MAX) {
        gobj_log_error(NULL, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gobj_name name TOO LONG",
            "gobj_name",    "%s", gobj_name,
            "len",          "%d", (int)strlen(gobj_name),
            NULL
        );
#ifdef ESP_PLATFORM
        abort();
#else
        JSON_DECREF(kw)
        return NULL;
#endif
    }

    if(gobj_flag & (gobj_flag_yuno)) {
        if(__yuno__) {
            gobj_log_error(NULL, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "__yuno__ already created",
                NULL
            );
            JSON_DECREF(kw)
            return NULL;
        }
        gobj_flag |= gobj_flag_service;

    } else {
        if(!parent) {
            gobj_log_error(0, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "gobj NEEDS a parent!",
                "gclass",       "%s", gclass_name,
                "name",         "%s", gobj_name,
                NULL
            );
            JSON_DECREF(kw)
            return NULL;
        }
        if(parent->obflag & (obflag_destroying|obflag_destroyed)) {
            /*
             *  Its children are being destroyed, or are gone: a new one
             *  would be freed with it, or never destroyed
             */
            gobj_log_error(parent, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "Cannot create a child of a gobj that is being destroyed",
                "gclass",       "%s", gclass_name,
                "name",         "%s", gobj_name,
                NULL
            );
            JSON_DECREF(kw)
            return NULL;
        }
    }

    if(gobj_flag & (gobj_flag_service|gobj_flag_top_service)) {
        if(gobj_find_service(gobj_name, FALSE)) {
            gobj_log_error(0, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "service ALREADY registered!",
                "gclass",       "%s", gclass_name,
                "name",         "%s", gobj_name,
                NULL
            );
            JSON_DECREF(kw)
            return NULL;
        }
    }

    if(gobj_flag & (gobj_flag_default_service)) {
        if(__default_service__) {
            gobj_log_error(0, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "default service ALREADY registered!",
                "gclass",       "%s", gclass_name,
                "name",         "%s", gobj_name,
                NULL
            );
            JSON_DECREF(kw)
            return NULL;
        }
        gobj_flag |= gobj_flag_service|gobj_flag_top_service;
    }

    if(empty_string(gclass_name)) {
        gobj_log_error(NULL, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gclass_name EMPTY",
            "gobj_name",    "%s", gobj_name,
            NULL
        );
        JSON_DECREF(kw)
        return NULL;
    }

    if(strchr(gclass_name, '`') || strchr(gclass_name, '^')) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "GObj name CANNOT have '^' or '`' char",
            "gclass",       "%s", gclass_name,
            NULL
        );
        JSON_DECREF(kw)
        return NULL;
    }

    // TODO IEvent_cli=C_IEVENT_CLI remove when agent is migrated to YunetaS
    gclass_name = old_to_new_gclass_name(gclass_name);

    gclass_t *gclass = gclass_find_by_name(gclass_name);
    if(!gclass) {
        gobj_log_error(NULL, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gclass NOT FOUND",
            "gclass",       "%s", gclass_name,
            "gobj_name",    "%s", gobj_name,
            NULL
        );
        json_t *jn_gclasses = gclass_gclass_register();
        gobj_trace_json(0, jn_gclasses, "gclass NOT FOUND");
        JSON_DECREF(jn_gclasses)
        JSON_DECREF(kw)
        return NULL;
    }

    // TODO implement gcflag_singleton

    /*--------------------------------*
     *      Alloc memory
     *--------------------------------*/
    gobj_t *gobj = GBMEM_MALLOC(sizeof(*gobj));
    if(gobj == NULL) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MEMORY,
            "msg",          "%s", "No memory",
            "gclass",       "%s", gclass->gclass_name,
            "gobj_name",    "%s", gobj_name,
            "size",         "%d", (int)sizeof(*gobj),
            NULL
        );
        JSON_DECREF(kw)
        return NULL;
    }

    /*--------------------------------*
     *      Initialize variables
     *--------------------------------*/
    gobj->gclass = gclass;
    gobj->parent = parent;
    dl_init(&gobj->dl_children, gobj);
    gobj->dl_subscribings = json_array();
    gobj->dl_subscriptions = json_array();
    gobj->current_state = dl_first(&gclass->dl_states);
    gobj->last_state = 0;
    gobj->obflag = 0;
    gobj->priority = 9;
    gobj->gobj_flag = gobj_flag;

    if(__trace_gobj_create_delete__(gobj)) {
         trace_machine("💙💙⏩ creating: %s^%s (%s%s%s%s%s%s%s%s)",
            gclass->gclass_name,
            gobj_name,
            (gobj_flag & gobj_flag_default_service)? "DefaultService,":"",
            (gobj_flag & gobj_flag_top_service)? "Top Service,":"",
            (gobj_flag & gobj_flag_service)? "Service,":"",
            (gobj_flag & gobj_flag_volatil)? "Volatil,":"",
            (gobj_flag & gobj_flag_pure_child)? "PureChild,":"",
            (gobj_flag & gobj_flag_autostart)? "AutoStart,":"",
            (gobj_flag & gobj_flag_autoplay)? "AutoPlay,":"",
            (gobj_flag & gobj_flag_manual_start)? "Manual Start,":""
        );
    }

    gobj->gobj_name = gbmem_strdup(gobj_name);
    gobj->jn_attrs = gobj_sdata_create(gobj, gclass->attrs_table);
    gobj->jn_stats = json_object();
    gobj->jn_user_data = json_object();
    gobj->priv = gclass->priv_size? GBMEM_MALLOC(gclass->priv_size):NULL;

    if(!gobj->gobj_name || !gobj->jn_user_data || !gobj->jn_stats ||
            !gobj->jn_attrs || (gclass->priv_size && !gobj->priv)) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MEMORY,
            "msg",          "%s", "No memory",
            "gclass",       "%s", gclass->gclass_name,
            "gobj_name",    "%s", gobj_name,
            NULL
        );
        JSON_DECREF(kw)
        gobj_destroy(gobj);
        return NULL;
    }

    /*--------------------------*
     *  Register service
     *--------------------------*/
    if(gobj->gobj_flag & (gobj_flag_service|gobj_flag_top_service)) {
        _register_service(gobj);
    }
    if(gobj->gobj_flag & (gobj_flag_yuno)) {
        __yuno__ = gobj;
    }
    if(gobj->gobj_flag & (gobj_flag_default_service)) {
        __default_service__ = gobj;
    }

    /*--------------------------------------*
     *      Add to parent
     *--------------------------------------*/
    if(!(gobj->gobj_flag & (gobj_flag_yuno))) {
        dl_add(&parent->dl_children, gobj);
    }

    /*--------------------------------*
     *     Mark as created
     *--------------------------------*/
    gobj->obflag |= obflag_created;
    gobj->gclass->instances++;

    /*--------------------------------*
     *  Write configuration
     *  WARNING collateral damage:
     *      write_json_parameters was before "Mark as created"!
     *--------------------------------*/
    write_json_parameters(gobj, kw, __jn_global_settings__);

    /*--------------------------------------*
     *  Load writable and persistent attrs
     *  of services and __root__
     *--------------------------------------*/
    if(gobj->gobj_flag & (gobj_flag_service|gobj_flag_top_service)) {
        if(__global_load_persistent_attrs_fn__) {
            __global_load_persistent_attrs_fn__(gobj, 0);
        }
    }

    /*--------------------------------*
     *      Exec mt_create
     *--------------------------------*/
    if(gobj->gclass->gmt->mt_create2) {
        JSON_INCREF(kw)
        gobj->gclass->gmt->mt_create2(gobj, kw);
    } else if(gobj->gclass->gmt->mt_create) {
        gobj->gclass->gmt->mt_create(gobj);
    }

    /*--------------------------------------*
     *  Inform to parent now,
     *  when the child is full operative
     *-------------------------------------*/
    if(parent && parent->gclass->gmt->mt_child_added) {
        if(__trace_gobj_create_delete__(gobj)) {
            trace_machine("👦👦🔵 child_added(%s): %s",
                gobj_full_name(parent),
                gobj_short_name(gobj)
            );
        }
        parent->gclass->gmt->mt_child_added(parent, gobj);
    }

    if(__trace_gobj_create_delete__(gobj)) {
        trace_machine("💙💙⏪ created: %s",
            gobj_full_name(gobj)
        );
    }

    /*
     *  __root__ wants to know all
     */
    if(__yuno__ && __yuno__->gclass->gmt->mt_gobj_created) {
        __yuno__->gclass->gmt->mt_gobj_created(__yuno__, gobj);
    }

    JSON_DECREF(kw)
    return (hgobj)gobj;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC hgobj gobj_create_yuno(
    const char *gobj_name,
    gclass_name_t gclass_name,
    json_t *kw // owned
) {
    return gobj_create2(gobj_name, gclass_name, kw, NULL, gobj_flag_yuno);
}

PUBLIC hgobj gobj_create_service(
    const char *gobj_name,
    gclass_name_t gclass_name,
    json_t *kw, // owned
    hgobj parent
) {
    return gobj_create2(gobj_name, gclass_name, kw, parent, gobj_flag_service);
}

PUBLIC hgobj gobj_create_default_service(
    const char *gobj_name,
    gclass_name_t gclass_name,
    json_t *kw, // owned
    hgobj parent
) {
    return gobj_create2(
        gobj_name,
        gclass_name,
        kw,
        parent,
        gobj_flag_default_service|gobj_flag_autostart
    );
}

PUBLIC hgobj gobj_create_volatil(
    const char *gobj_name,
    gclass_name_t gclass_name,
    json_t *kw, // owned
    hgobj parent
) {
    return gobj_create2(
        gobj_name,
        gclass_name,
        kw,
        parent,
        gobj_flag_volatil
    );
}

PUBLIC hgobj gobj_create_pure_child(
    const char *gobj_name,
    gclass_name_t gclass_name,
    json_t *kw, // owned
    hgobj parent
) {
    return gobj_create2(
        gobj_name,
        gclass_name,
        kw,
        parent,
        gobj_flag_pure_child
    );
}

PUBLIC hgobj gobj_create(
    const char *gobj_name,
    gclass_name_t gclass_name,
    json_t *kw, // owned
    hgobj parent
) {
    return gobj_create2(
        gobj_name,
        gclass_name,
        kw,
        parent,
        0
    );
}

/***************************************************************************
 *  Expand a dict group to a list [^^children^^]
 ***************************************************************************/
PRIVATE int expand_children_list(hgobj gobj, json_t *kw)
{
    json_t * __range__ = json_object_get(kw, "__range__");
    json_t * __vars__ = json_object_get(kw, "__vars__");
    json_t * __content__ = json_object_get(kw, "__content__");
    if(!__range__ || !__vars__ || !__content__) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Expand [^^children^^] needs of __range__, __vars__ and __content__ keys",
            NULL
        );
        return -1;
    }

    json_int_t first;
    json_int_t second;
    if(json_is_integer(__range__) || json_is_string(__range__)) {
        json_int_t max_range = kw_get_int(gobj, kw, "__range__", 1, KW_WILD_NUMBER);
        for(json_int_t range=1; range<=max_range; range++) {
            char temp[64];
            snprintf(temp, sizeof(temp), "%" JSON_INTEGER_FORMAT , range);
            json_object_set_new(__vars__, "__range__", json_string(temp));
            json_t *jn_new_content = json_deep_copy(__content__);
            json_t *jn_child_tree = json_replace_var(jn_new_content, json_incref(__vars__));
            if(jn_child_tree) {
                gobj_create_tree0(
                    gobj,
                    jn_child_tree,  // owned
                    FALSE
                );
            }
        }
    } else if(json_is_range(__range__, &first, &second)) {
        for(json_int_t range = first; range<= second; range++) {
            char temp[64];
            snprintf(temp, sizeof(temp), "%" JSON_INTEGER_FORMAT , range);
            json_object_set_new(__vars__, "__range__", json_string(temp));
            json_t *jn_new_content = json_deep_copy(__content__);
            json_t *jn_child_tree = json_replace_var(jn_new_content, json_incref(__vars__));
            if(jn_child_tree) {
                gobj_create_tree0(
                    gobj,
                    jn_child_tree,  // owned
                    FALSE
                );
            }
        }
    } else {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Bad __range__",
            NULL
        );
    }

    return 0;
}

/***************************************************************************
 *  Create tree
 ***************************************************************************/
PRIVATE hgobj gobj_create_tree0(
    hgobj parent__,
    json_t *jn_tree, // owned
    BOOL top_service
)
{
    gobj_t *parent = parent__;
    gobj_flag_t gobj_flag = 0;
    const char *gclass_name = kw_get_str(parent, jn_tree, "gclass", "", KW_REQUIRED);
    const char *name = kw_get_str(parent, jn_tree, "name", "", 0);
    BOOL default_service = kw_get_bool(parent, jn_tree, "default_service", 0, 0);
    BOOL as_service = kw_get_bool(parent, jn_tree, "as_service", 0, 0) ||
        kw_get_bool(parent, jn_tree, "service", 0, 0) || top_service;
    BOOL autostart = kw_get_bool(parent, jn_tree, "autostart", 0, 0);
    BOOL autoplay = kw_get_bool(parent, jn_tree, "autoplay", 0, 0);
    BOOL disabled = kw_get_bool(parent, jn_tree, "disabled", 0, 0);
    BOOL pure_child = kw_get_bool(parent, jn_tree, "pure_child", 0, 0);
    int priority = (int)kw_get_int(parent, jn_tree, "priority", 5, 0);
    if(priority < 0 || priority > 9) {
        priority = 5;
    }

    // TODO IEvent_cli=C_IEVENT_CLI remove when agent is migrated to YunetaS V7
    gclass_name = old_to_new_gclass_name(gclass_name);

    gclass_t *gclass = gclass_find_by_name(gclass_name);
    if(!gclass) {
        gobj_log_error(parent, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gclass NOT FOUND",
            "gclass_name",  "%s", gclass_name,
            "name",         "%s", name?name:"",
            NULL
        );
        json_t *jn_gclasses = gclass_gclass_register();
        gobj_trace_json(0, jn_gclasses, "gclass NOT FOUND");
        JSON_DECREF(jn_gclasses)
        JSON_DECREF(jn_tree)
        return 0;
    }
    BOOL local_kw = FALSE;
    json_t *kw = kw_get_dict(parent, jn_tree, "kw", 0, 0);
    if(!kw) {
        local_kw = TRUE;
        kw = json_object();
    }

    if(gclass_has_attr(gclass, "subscriber")) {
        if(!kw_has_key(kw, "subscriber")) { // WARNING TOO implicit
            if(parent != gobj_yuno()) {
                json_object_set_new(kw, "subscriber", json_integer((json_int_t)(uintptr_t)parent));
            }
        } else {
            json_t *jn_subscriber = kw_get_dict_value(parent, kw, "subscriber", 0, 0);
            if(json_is_string(jn_subscriber)) {
                const char *subscriber_name = json_string_value(jn_subscriber);
                hgobj subscriber = gobj_find_service(subscriber_name, FALSE);
                if(subscriber) {
                    json_object_set_new(kw, "subscriber", json_integer((json_int_t)(uintptr_t)subscriber));
                } else {
                    gobj_log_error(parent, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_INTERNAL,
                        "msg",          "%s", "subscriber service gobj NOT FOUND",
                        "subscriber",   "%s", subscriber_name,
                        "name",         "%s", name?name:"",
                        "gclass",       "%s", gclass_name,
                        NULL
                    );
                }
            } else {
                gobj_log_error(parent, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_INTERNAL,
                    "msg",          "%s", "subscriber json INVALID",
                    "name",         "%s", name?name:"",
                    "gclass",       "%s", gclass_name,
                    NULL
                );
            }
        }
    }

    if(!local_kw) {
        json_incref(kw);
    }
    if(default_service) {
        gobj_flag |= gobj_flag_default_service;
    }
    if(as_service) {
        gobj_flag |= gobj_flag_service;
    }
    if(top_service) {
        gobj_flag |= gobj_flag_top_service;
    }
    if(autoplay) {
        if(gclass->gmt->mt_play) {
            gobj_flag |= gobj_flag_autoplay;
        }
    }
    if(autostart) {
        gobj_flag |= gobj_flag_autostart;
    }
    if(pure_child) {
        gobj_flag |= gobj_flag_pure_child;
    }

    gobj_t *gobj = gobj_create2(name, gclass_name, kw, parent, gobj_flag);
    if(!gobj) {
        gobj_log_error(parent, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "_create_gobj() FAILED",
            "name",         "%s", name?name:"",
            "gclass",       "%s", gclass_name,
            NULL
        );
        JSON_DECREF(jn_tree);
        return 0;
    }
    gobj->priority = priority;

    if(disabled) {
        gobj_disable(gobj);
    }

    /*
     *  Children
     */
    hgobj last_child = 0;
    json_t *jn_children = kw_get_list(parent, jn_tree, "children", 0, 0);
    if(!jn_children) {
        // TODO remove when agent is migrated to YunetaS
        jn_children = kw_get_list(parent, jn_tree, "zchilds", 0, 0);
        if(jn_children) {
            gobj_log_error(parent, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "DEPRECATED config with 'zchilds'",
                "name",         "%s", name?name:"",
                "gclass",       "%s", gclass_name,
                NULL
            );
        }
    }

    size_t index;
    json_t *jn_child;
    json_array_foreach(jn_children, index, jn_child) {
        if(!json_is_object(jn_child)) {
            continue;
        }
        json_incref(jn_child);
        last_child = gobj_create_tree0(
            gobj,
            jn_child,
            FALSE
        );
        if(!last_child) {
            gobj_log_error(parent, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "gobj_create_tree0() FAILED",
                "jn_child",     "%j", jn_child,
                NULL
            );
            JSON_DECREF(jn_tree)
            return 0;
        }
    }

    /*
     *  [^^children^^]
     */
    json_t *jn_expand_children = kw_get_dict(parent, jn_tree, "[^^children^^]", 0, 0);
    if(jn_expand_children) {
        expand_children_list(gobj, jn_expand_children);
    } else {
        jn_expand_children = kw_get_dict(parent, jn_tree, "[^^zchilds^^]", 0, 0);
        if(jn_expand_children) {
            gobj_log_error(parent, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "DEPRECATED config with '[^^zchilds^^]'",
                "name",         "%s", name?name:"",
                "gclass",       "%s", gclass_name,
                NULL
            );
            expand_children_list(gobj, jn_expand_children);
        }

        if(json_array_size(jn_children) == 1) {
            gobj_set_bottom_gobj(gobj, last_child);
        }
    }

    JSON_DECREF(jn_tree)
    return gobj;
}

/***************************************************************************
 *  Factory to create service gobj
 *  Used in entry_point, to run services
 *  Internally it uses gobj_create_tree0()
 *  A set of global variables returned by gobj_global_variables()
 *  are added to ``__json_config_variables__``.
 ***************************************************************************/
PUBLIC hgobj gobj_service_factory(
    const char *name,
    json_t *kw  // owned
)
{
    const char *gclass_name = kw_get_str(0, kw, "gclass", 0, 0);
    if(empty_string(gclass_name)) {
        gobj_log_error(0,0,
            "gobj",         "%s", __FILE__,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "service gclass EMPTY",
            "service",      "%s", name?name:"",
            NULL
        );
        JSON_DECREF(kw)
        return 0;
    }

    // TODO IEvent_cli=C_IEVENT_CLI remove when agent is migrated to YunetaS
    gclass_name = old_to_new_gclass_name(gclass_name);

    gclass_t *gclass = gclass_find_by_name(gclass_name);
    if(!gclass) {
        gobj_log_error(0, 0,
            "gobj",         "%s", __FILE__,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gclass NOT FOUND",
            "service",      "%s", name?name:"",
            "gclass",       "%s", gclass_name,
            NULL
        );
        json_t *jn_gclasses = gclass_gclass_register();
        gobj_trace_json(0, jn_gclasses, "gclass NOT FOUND");
        JSON_DECREF(jn_gclasses)
        gobj_trace_json_masked(0, kw, "gclass NOT FOUND");
        JSON_DECREF(kw)
        return 0;
    }

    /*
     *  Both names are read from kw, which the global settings can rewrite
     *  and json_replace_var() frees before the last trace: the gclass name
     *  is taken from the gclass, the service name keeps a reference.
     */
    gclass_name = gclass->gclass_name;
    const char *gobj_name = kw_get_str(0, kw, "name", 0, 0);
    json_t *jn_gobj_name = gobj_name? json_incref(json_object_get(kw, "name")) : NULL;

    /*
     *  Get any own config of global conf
     */
    json_t *jn_global_mine = extract_all_mine(
        gclass_name,
        gobj_name,
        __jn_global_settings__
    );

    if(__trace_gobj_create_delete2__(__yuno__)) {
        trace_machine("🌞 %s^%s => global_mine",
            gclass_name,
            gobj_name
        );
        json_t *jn_secret_vars = new_secret_vars();
        collect_secrets(NULL, kw, jn_secret_vars);  // kw is a service tree
        trace_attrs_masked(0, gclass, jn_global_mine, jn_secret_vars, "global_mine");
        JSON_DECREF(jn_secret_vars)
    }

    /*
     *  Extract special __json_config_variables__ if exits
     */
    json_t *__json_config_variables__ = kw_get_dict(0,
        jn_global_mine,
        "__json_config_variables__",
        json_object(),
        KW_EXTRACT
    );

    /*
     *  Join kw with own global
     */
    json_object_update_new(
        kw,
        jn_global_mine
    );

    /*
     *  Join __json_config_variables__ with global variables
     */
    json_object_update_new(
        __json_config_variables__,
        gobj_global_variables()
    );

    json_object_set_new(kw, "service", json_true()); // Mark as service

    if(__trace_gobj_create_delete2__(__yuno__)) {
        trace_machine("🌞🌞 %s^%s => global_mine",
            gclass_name,
            gobj_name
        );
        trace_tree_config_masked(0, kw, "kw with global_mine");
        trace_config_variables_masked(0, NULL, kw, __json_config_variables__, "__json_config_variables__");
    }

    /*
     *  Replace attribute vars
     */
    json_t *new_kw = json_replace_var(
        kw,          // owned
        __json_config_variables__   // owned
    );

    /*
     *  Final conf
     */
    if(__trace_gobj_create_delete2__(__yuno__)) {
        trace_machine("🔰🔰🔰 %s^%s => final kw",
            gclass_name,
            gobj_name
        );
        trace_tree_config_masked(0, new_kw, "final kw");
    }
    JSON_DECREF(jn_gobj_name)

    hgobj gobj = gobj_create_tree0(
        __yuno__,
        new_kw,  // owned
        TRUE
    );

    return gobj;
}

/***************************************************************************
 *  Create gobj tree
 *  Parse tree_config and call gobj_create_tree0()
 *  Used by ycommand,ybatch,ystats,ytests,ycli,...
 ***************************************************************************/
PUBLIC hgobj gobj_create_tree(
    hgobj parent_,
    const char *tree_config,        // Can have comments #^^.
    json_t *json_config_variables   // owned
)
{
    gobj_t *parent = parent_;

    if(!parent) {
        gobj_log_error(parent_, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "parent null",
            NULL);
        return (hgobj) 0;
    }

    char *config = gbmem_strdup(tree_config);
    helper_quote2doublequote(config);

    json_t *jn_tree_config = json_config(
        0,
        0,
        0,          // fixed_config
        config,     // variable_config
        0,          // config_json_file
        0,          // parameter_config
        PEF_CONTINUE
    );
    GBMEM_FREE(config)

    json_t *jn_tree_config2 = json_replace_var(
        jn_tree_config,         // owned
        json_config_variables   // owned
    );

    if(__trace_gobj_create_delete2__(parent)) {
        trace_machine("🔰 %s^%s => jn_tree_config2",
            parent->gclass->gclass_name,
            parent->gobj_name
        );
        trace_tree_config_masked(parent, jn_tree_config2, "jn_tree_config2");
    }

    return gobj_create_tree0(parent, jn_tree_config2, TRUE);
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC void gobj_destroy(hgobj hgobj)
{
    if(hgobj == NULL) {
        gobj_log_error(NULL, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "hgobj NULL",
            NULL
        );
        return;
    }

    gobj_t *gobj = (gobj_t *)hgobj;

    /*--------------------------------*
     *      Check parameters
     *--------------------------------*/
    if(gobj->__refs__ > 0) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gobj DESTROYING with references",
            "refs",         "%d", gobj->__refs__,
            NULL
        );
    }

    if(gobj->obflag & obflag_destroying) {
        if(!(gobj->obflag & obflag_destroyed)) {

        }
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gobj ALREADY DESTROYING",
            "full-name",    "%s", gobj_full_name(gobj),
            "shutdowning",  "%d", gobj_is_shutdowning(),
            NULL
        );
        return;
    }

    /*------------------------------------------------------------*
     *  The dispatches in progress of this gobj learn it now, before
     *  anything of it is dismantled. The check looks at the tree as
     *  it is, once, from the root of what is destroyed: a child that
     *  goes with its parent is part of that same destroy.
     *------------------------------------------------------------*/
    if(!(gobj->parent && (gobj->parent->obflag & obflag_destroying))) {
        check_destroy_under_running_code(gobj);
    }
    mark_dispatch_frames_destroyed(gobj);

    /*------------------------------------------------------------*
     *      Pause and Stop
     *
     *  BEFORE raising obflag_destroying, and that order is the
     *  whole point: gobj_pause() and gobj_stop() refuse a gobj
     *  that is already destroying, so doing this after the flag
     *  logged "hgobj destroying" and quietly skipped mt_pause /
     *  mt_stop -- the gobj was dismantled without ever releasing
     *  its timers, subscriptions and children.  The two errors
     *  below are still loud: destroying a live gobj remains the
     *  CALLER's bug, and the fix is gobj_stop_tree() before
     *  gobj_destroy().  What changed is that the rescue now runs
     *  instead of pretending to.
     *
     *  Quiescing first also means mt_stop() sees exactly what an
     *  orderly stop sees.  It matters: a gclass that stops its
     *  children there goes through gobj_stop_children(), which
     *  carries the same destroying guard -- with the flag already
     *  up, the whole subtree would stay running.
     *
     *  And the pause and the stop are watched: without the flag, a
     *  stop that says farewell at once (EV_STOPPED from mt_stop, a
     *  C_TCP with nothing in flight) lets its host destroy the gobj
     *  in there, the whole destroy, to the free. Then there is
     *  nothing left to do here, and nothing of the gobj to read: up
     *  to 7.26.9 this destroy went on with the freed gobj.
     *------------------------------------------------------------*/
    if(gobj->playing || gobj->running) {
        dispatch_frame_t frame;
        push_dispatch_frame(&frame, gobj, "gobj_destroy", FRAME_WATCH);
        if(gobj->playing) {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_OPERATIONAL,
                "msg",          "%s", "Destroying a PLAYING gobj",
                "full-name",    "%s", gobj_full_name(gobj),
                NULL
            );
            gobj_pause(gobj);
        }
        if(!frame.destroyed && gobj->running) {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_OPERATIONAL,
                "msg",          "%s", "Destroying a RUNNING gobj",
                "full-name",    "%s", gobj_full_name(gobj),
                NULL
            );
            gobj_stop(gobj);
        }
        pop_dispatch_frame(&frame);
        if(frame.destroyed) {
            return; // destroyed inside its own pause or stop: done
        }
    }

    gobj->obflag |= obflag_destroying;

    /*
     *  AFTER the flag, so it also takes what mt_pause()/mt_stop() may have
     *  posted above: from here on gobj_post_event() refuses this gobj, so
     *  what is dropped now cannot come back.
     */
    purge_posted_events(gobj);

    if(__trace_gobj_create_delete__(gobj)) {
        trace_machine("💔💔⏩ destroying: %s",
            gobj_full_name(gobj)
        );
    }

    /*----------------------------------------------*
     *  Inform to parent now,
     *  when the child is NOT still full operative
     *----------------------------------------------*/
    gobj_t *parent = gobj->parent;
    if(parent && parent->gclass->gmt->mt_child_removed) {
        if(__trace_gobj_create_delete__(gobj)) {
            trace_machine("👦👦🔴 child_removed(%s): %s",
                gobj_full_name(parent),
                gobj_short_name(gobj)
            );
        }
        parent->gclass->gmt->mt_child_removed(parent, gobj);
    }

    /*--------------------------------*
     *  Deregister if service
     *--------------------------------*/
    if(gobj->gobj_flag & (gobj_flag_service|gobj_flag_top_service)) {
        _deregister_service(gobj);
    }

    /*--------------------------------*
     *      Delete subscriptions
     *--------------------------------*/
    gobj_unsubscribe_list(gobj, json_incref(gobj->dl_subscriptions), TRUE);
    gobj_unsubscribe_list(gobj, json_incref(gobj->dl_subscribings), TRUE);

    /*--------------------------------*
     *      Delete from parent
     *--------------------------------*/
    if(parent) {
        move_walk_frames_off(gobj);
        dl_delete(&gobj->parent->dl_children, gobj, 0);
        if(gobj_is_volatil(gobj)) {
            if (gobj_bottom_gobj(gobj->parent) == gobj && !gobj_is_destroying(gobj->parent)) {
                gobj_set_bottom_gobj(gobj->parent, NULL);
            }
        }
    }

    /*--------------------------------*
     *      Delete children
     *--------------------------------*/
    gobj_destroy_children(gobj);

    /*-------------------------------------------------*
     *  Exec mt_destroy
     *  Call this after all children are destroyed.
     *  Then you can delete resources used by children
     *  (example: event_loop in main/threads)
     *-------------------------------------------------*/
    if(gobj->obflag & obflag_created) {
        if(gobj->gclass->gmt->mt_destroy) {
            gobj->gclass->gmt->mt_destroy(gobj);
        }
    }

    /*--------------------------------*
     *      Mark as destroyed
     *--------------------------------*/
    if(__trace_gobj_create_delete__(gobj)) {
        trace_machine("💔💔⏪ destroyed: %s",
            gobj_full_name(gobj)
        );
    }
    gobj->obflag |= obflag_destroyed;

    /*--------------------------------*
     *      Dealloc data
     *--------------------------------*/
    JSON_DECREF(gobj->jn_attrs)
    JSON_DECREF(gobj->jn_stats)
    JSON_DECREF(gobj->jn_user_data)
    JSON_DECREF(gobj->dl_subscribings)
    JSON_DECREF(gobj->dl_subscriptions)
    subs_recs_free(gobj);

    EXEC_AND_RESET(gbmem_free, gobj->gobj_name)
    EXEC_AND_RESET(gbmem_free, gobj->full_name)
    EXEC_AND_RESET(gbmem_free, gobj->short_name)
    EXEC_AND_RESET(gbmem_free, gobj->priv)

    if(gobj->obflag & obflag_created) {
        gobj->gclass->instances--;
    }
    GBMEM_FREE(gobj);
}

/***************************************************************************
 *  Destroy children
 ***************************************************************************/
PUBLIC void gobj_destroy_children(hgobj gobj_)
{
    gobj_t * gobj = gobj_;
    if(!gobj) {
        gobj_log_error(0, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gobj NULL",
            NULL
        );
        return;
    }

    /*
     *  Watched: the destroy of a running child stops it first, and its stop
     *  may destroy the next children too (see walk_watch_t). The children
     *  created meanwhile are not taken: of a live gobj they live on, and a
     *  gobj being destroyed cannot get new ones (gobj_create2()).
     */
    gobj_t *child = dl_first(&gobj->dl_children);
    if(!child) {
        return;
    }
    walk_watch_t watch;
    walk_watch_begin(&watch, gobj, FALSE);
    while(child) {
        walk_watch_step(&watch, child, FALSE);
        if(!(child->obflag & (obflag_destroyed|obflag_destroying))) {
            gobj_destroy(child);
        } else {
            gobj_log_error(0, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "Destroying a destroyed child",
                NULL
            );
        }
        child = walk_watch_next(&watch);
    }
    walk_watch_end(&watch);
}

/***************************************************************************
 *  Destroy named childs, with auto pause/stop
 ***************************************************************************/
PRIVATE int cb_destroy_named_children(
    hgobj child, void *user_data, void *user_data2, void *user_data3
)
{
    const char *name = user_data;
    const char *name_ = gobj_name(child);
    if(name_ && strcmp(name_, name)==0) {
        if(__trace_gobj_create_delete__(child)) {
            trace_machine("❎❎❌ gobj_destroy with previous pause/stop: %s",
                gobj_short_name(child)
            );
        }
        dispatch_frame_t frame;     // its pause or stop may end it (EV_STOPPED)
        push_dispatch_frame(&frame, child, "gobj_destroy_named_children", FRAME_WATCH);
        if(gobj_is_playing(child)) {
            gobj_pause(child);
        }
        if(!frame.destroyed && gobj_is_running(child)) {
            gobj_stop(child);
        }
        pop_dispatch_frame(&frame);
        if(!frame.destroyed) {
            gobj_destroy(child);
        }
    }
    return 0;
}
PUBLIC int gobj_destroy_named_children(hgobj gobj_, const char *name)
{
    gobj_t * gobj = gobj_;
    if(!gobj) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gobj NULL",
            NULL
        );
        return -1;
    }
    if(empty_string(name)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "name NULL or empty",
            NULL
        );
        return -1;
    }

    if(__trace_gobj_create_delete__(gobj)) {
        trace_machine("❎❎ gobj_destroy_named_childs: %s",
            name
        );
    }

    /*
     *  A copy: the name may be the one of a child that goes, read again for
     *  each child after it (gobj_name() of a child, from its own action)
     */
    char *name_ = gbmem_strdup(name);
    if(!name_) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MEMORY,
            "msg",          "%s", "No memory",
            NULL
        );
        return -1;
    }
    gobj_walk_gobj_children(
        gobj, WALK_FIRST2LAST, cb_destroy_named_children, name_, 0, 0
    );
    GBMEM_FREE(name_)
    return 0;
}

/***************************************************************************
 *  register service gobj
 ***************************************************************************/
PRIVATE int _register_service(gobj_t *gobj)
{
    /*
     *  gobj_name to lower, make case-insensitive
     */
    char service_name[GOBJ_NAME_MAX+1];
    snprintf(service_name, sizeof(service_name), "%s", gobj->gobj_name?gobj->gobj_name:"");
    strntolower(service_name, strlen(service_name));

    if(json_object_get(__jn_services__, service_name)) {
        gobj_t *prev_gobj = (hgobj)(size_t)json_integer_value(
            json_object_get(__jn_services__, service_name)
        );

        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "service ALREADY REGISTERED. Will be UPDATED",
            "prev gclass",  "%s", gobj_gclass_name(prev_gobj),
            "gclass",       "%s", gobj_gclass_name(gobj),
            "gobj_name",    "%s", gobj->gobj_name,
            "service",      "%s", service_name,
            NULL
        );
    }

    int ret = json_object_set_new(
        __jn_services__,
        service_name,
        json_integer((json_int_t)(uintptr_t)gobj)
    );
    if(ret == -1) {
        gobj_log_error(0, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_JSON,
            "msg",          "%s", "json_object_set_new() FAILED",
            "gclass",       "%s", gobj_gclass_name(gobj),
            "gobj_name",    "%s", gobj->gobj_name,
            "service",      "%s", service_name,
            NULL
        );
    }

    return ret;
}

/***************************************************************************
 *  deregister service
 ***************************************************************************/
PRIVATE int _deregister_service(gobj_t *gobj)
{
    /*
     *  gobj_name to lower, make case-insensitive
     */
    char service_name[GOBJ_NAME_MAX+1];
    snprintf(service_name, sizeof(service_name), "%s", gobj->gobj_name?gobj->gobj_name:"");
    strntolower(service_name, strlen(service_name));

    json_t *jn_obj = json_object_get(__jn_services__, service_name);
    if(!jn_obj) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "service NOT found in register",
            "gclass",       "%s", gobj_gclass_name(gobj),
            "gobj_name",    "%s", gobj->gobj_name,
            "service",      "%s", service_name,
            NULL
        );
        return -1;
    }
    json_object_del(__jn_services__, service_name);

    return 0;
}




                    /*---------------------------------*
                     *      Attributes functions
                     *---------------------------------*/




/***************************************************************************
 *  ATTR:
 *  Contain the key my gobj-name or my gclass-name?
 *  Return NULL if not, or the key cleaned of prefix.
 ***************************************************************************/
PRIVATE const char *is_for_me(
    const char *gclass_name,
    const char *gobj_name,
    const char *key)
{
    const char *p = strchr(key, '.');
    if(p) {
        char temp[256]; // if your names are longer than 256 bytes, you are ...
        int ln = p - key;
        if (ln >= sizeof(temp)) {
            return 0; // ... very intelligent!
        }
        strncpy(temp, key, ln); // Copy the first segment of splitting by '.'
        temp[ln]=0;

        if(gclass_name && strcmp(gclass_name, temp)==0) {
            // match the gclass name
            return p+1;
        }
        if(gobj_name && strcasecmp(gobj_name, temp)==0) {
            // match the name
            return p+1;
        }
    }
    return 0;
}

/***************************************************************************
 *  ATTR: used in write_json_parameters() / gobj_service_factory()
 ***************************************************************************/
PRIVATE json_t *extract_all_mine(
    const char *gclass_name,
    const char *gobj_name,
    json_t *kw  // not own
) {
    json_t *kw_mine = json_object();
    const char *key;
    json_t *jn_value;

    json_object_foreach(kw, key, jn_value) {
        const char *pk = is_for_me(
            gclass_name,
            gobj_name,
            key
        );
        if(!pk) {
            continue;
        }
        if(strcasecmp(pk, "kw")==0) {
            json_object_update(kw_mine, jn_value);
        } else {
            json_object_set(kw_mine, pk, jn_value);
        }
    }

    return kw_mine;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int print_attr_not_found(hgobj gobj, const char *attr)
{
    gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PARAMETER,
        "msg",          "%s", "GClass Attribute NOT FOUND",
        "gclass",       "%s", gobj_gclass_name(gobj),
        "attr",         "%s", attr,
        NULL
    );
    return 0;
}

/***************************************************************************
 *  Update sdata fields from a json dict.
 *  Constraint: if flag is -1
 *                  => all fields!
 *              else
 *                  => matched flag
 ***************************************************************************/
/*
 *  Not found callback
 */
typedef int (*not_found_cb_t)(hgobj gobj, const char *name);

PRIVATE int json2sdata(
    json_t *hsdata,
    json_t *kw,  // not owned
    sdata_flag_t flag,
    not_found_cb_t not_found_cb, // Called when the key not exist in hsdata
    gobj_t *gobj)
{
    int ret = 0;
    if(!hsdata || !kw) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "hsdata or kw NULL",
            NULL
        );
        return -1;
    }
    const char *key;
    json_t *jn_value;
    json_object_foreach(kw, key, jn_value) {
        const sdata_desc_t *it = gclass_attr_desc(gobj->gclass, key, FALSE);
        if(!it) {
            if(not_found_cb) {
                not_found_cb(gobj, key);
                ret--;
            }
            continue;
        }
        if(!(flag == -1 || (it->flag & flag))) {
            continue;
        }
        if(it->flag & SDF_DEPRECATED) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "Deprecated attribute used in gobj creation",
                "gclass",       "%s", gobj_gclass_name(gobj),
                "attr",         "%s", key,
                NULL
            );
        }
        ret += json2item(gobj, hsdata, it, jn_value);
    }

    return ret;
}

/***************************************************************************
 *  ATTR:
 *  Get data from json kw parameter, and put the data in config sdata.

    Being services:
     Filter only the parameters in settings belongs to gobj.
     The gobj is searched by his named-gobj or his gclass name.
     The parameter name in settings, must be a dot-named,
     with the first item being the named-gobj o gclass name.

    Only services can have config with attributes variables (template)
        with global attributes belong to the service pass to the template.
        (feed the template)
        The non-service gobjs must be light, they can be thousands or more.
 *
 ***************************************************************************/
PRIVATE int write_json_parameters(
    gobj_t *gobj,
    json_t *kw,     // not own
    json_t *jn_global // not own
) {
    int ret = 0;
    json_t *hs = gobj_hsdata(gobj);

    if(!kw) {
        return -1;
    }

    if(gobj->gobj_flag & (gobj_flag_service|gobj_flag_top_service)) {
        /*
         *  Services only
         */

        /*
         *  Get any own config of global conf
         */
        json_t *jn_global_mine = extract_all_mine(
            gobj->gclass->gclass_name,
            gobj->gobj_name,
            jn_global
        );

        if(__trace_gobj_create_delete2__(gobj)) {
            trace_machine("🔰 %s^%s => global_mine",
                gobj->gclass->gclass_name,
                gobj->gobj_name
            );
            json_t *jn_secret_vars = new_secret_vars();
            collect_secrets(gobj->gclass, kw, jn_secret_vars);
            trace_attrs_masked(0, gobj->gclass, jn_global_mine, jn_secret_vars, "global_mine");
            JSON_DECREF(jn_secret_vars)
        }

        /*
         *  Extract special __json_config_variables__ if exits
         */
        json_t *__json_config_variables__ = kw_get_dict(0,
            jn_global_mine,
            "__json_config_variables__",
            json_object(),
            KW_EXTRACT
        );

        /*
         *  Join kw with own global
         */
        json_object_update_new(
            kw,
            jn_global_mine
        );

        /*
         *  Join __json_config_variables__ with global variables
         */
        json_object_update_new(
            __json_config_variables__,
            gobj_global_variables()
        );

        if(__trace_gobj_create_delete2__(gobj)) {
            trace_machine("🔰🔰 %s^%s => global_mine",
                gobj->gclass->gclass_name,
                gobj->gobj_name
            );
            trace_attrs_masked(0, gobj->gclass, kw, NULL, "kw with global_mine");
            trace_config_variables_masked(
                0, gobj->gclass, kw, __json_config_variables__, "__json_config_variables__"
            );
        }

        /*
         *  Replace attribute vars
         */
        json_t * new_kw = json_replace_var(
            json_incref(kw),            // owned
            __json_config_variables__   // owned
        );

        /*
         *  Final conf
         */
        if(__trace_gobj_create_delete2__(gobj)) {
            trace_machine("🔰🔰🔰 %s^%s => final kw",
                gobj->gclass->gclass_name,
                gobj->gobj_name
            );
            trace_attrs_masked(gobj, gobj->gclass, new_kw, NULL, "final kw");
        }

        json_t *__user_data__ = kw_get_dict(gobj, new_kw, "__user_data__", 0, KW_EXTRACT);

        ret = json2sdata(
            hs,
            new_kw,
            -1,
            (gobj->gclass->gclass_flag & gcflag_ignore_unknown_attrs)?0:print_attr_not_found,
            gobj
        );

        if(__user_data__) {
            json_object_update(((gobj_t *)gobj)->jn_user_data, __user_data__);
            json_decref(__user_data__);
        }
        json_decref(new_kw);

    } else {
        /*
         *  Non Services
         */
        json_t *__user_data__ = kw_get_dict(gobj, kw, "__user_data__", 0, KW_EXTRACT);

        ret = json2sdata(
            hs,
            kw,
            -1,
            (gobj->gclass->gclass_flag & gcflag_ignore_unknown_attrs)?0:print_attr_not_found,
            gobj
        );

        if(__user_data__) {
            json_object_update(((gobj_t *)gobj)->jn_user_data, __user_data__);
            json_decref(__user_data__);
        }
    }

    if(__trace_gobj_create_delete2__(gobj)) {
        trace_machine("🔰🔰🔰🔰 %s^%s => final hs",
            gobj->gclass->gclass_name,
            gobj->gobj_name
        );
        trace_attrs_masked(gobj, gobj->gclass, hs, NULL, "final hs");
    }

    return ret;
}

/***************************************************************************
 *  load persistent and writable attrs
    attrs can be a string, a list of keys, or a dict with the keys to save/delete
    Only gobj services can load/save writable-persistent
 ***************************************************************************/
PUBLIC int gobj_load_persistent_attrs(  // str, list or dict. Only gobj services are loaded!.
    hgobj gobj_,
    json_t *jn_attrs  // owned
)
{
    gobj_t *gobj = gobj_;

    if(!(gobj->gobj_flag & (gobj_flag_service|gobj_flag_top_service))) {
        gobj_log_warning(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Only gobj services can load/save persistent attrs",
            NULL
        );
        JSON_DECREF(jn_attrs)
        return -1;
    }
    if(__global_load_persistent_attrs_fn__) {
        return __global_load_persistent_attrs_fn__(gobj, jn_attrs);
    }
    JSON_DECREF(jn_attrs)
    return -1;
}

/***************************************************************************
 *  save persistent and writable attrs
    attrs can be a string, a list of keys, or a dict with the keys to save/delete
    Only gobj services can load/save writable-persistent
 ***************************************************************************/
PUBLIC int gobj_save_persistent_attrs(
    hgobj gobj_,
    json_t *jn_attrs // owned
)
{
    gobj_t *gobj = gobj_;

    if(!(gobj->gobj_flag & (gobj_flag_service|gobj_flag_top_service))) {
        gobj_log_warning(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Only gobj services can load/save persistent attrs",
            NULL
        );
        JSON_DECREF(jn_attrs)
        return -1;
    }
    if(__global_save_persistent_attrs_fn__) {
        return __global_save_persistent_attrs_fn__(gobj, jn_attrs);
    }
    JSON_DECREF(jn_attrs)
    return -1;
}

/***************************************************************************
 *  remove file of persistent and writable attrs
 *  attrs can be a string, a list of keys, or a dict with the keys to save/delete
 *  if attrs is empty save/remove all attrs
 *  Only gobj services have persistent attrs
 ***************************************************************************/
PUBLIC int gobj_remove_persistent_attrs(hgobj gobj_, json_t *jn_attrs)
{
    gobj_t *gobj = gobj_;

    if(!(gobj->gobj_flag & (gobj_flag_service|gobj_flag_top_service))) {
        gobj_log_warning(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Only gobj services can load/save persistent attrs",
            NULL
        );
        JSON_DECREF(jn_attrs)
        return -1;
    }
    if(!__global_remove_persistent_attrs_fn__) {
        JSON_DECREF(jn_attrs)
        return -1;
    }
    return __global_remove_persistent_attrs_fn__(gobj, jn_attrs);
}

/***************************************************************************
 *  List persistent attributes
 ***************************************************************************/
PUBLIC json_t *gobj_list_persistent_attrs(hgobj gobj, json_t *jn_attrs)
{
    json_t *jn_dict = json_object();

    if(!__global_list_persistent_attrs_fn__) {
        JSON_DECREF(jn_attrs)
        return jn_dict;
    }

    if(gobj) {
        json_t *jn_item = __global_list_persistent_attrs_fn__(
            gobj,
            json_incref(jn_attrs)
        );
        if(jn_item) {
            gobj_mask_secret_attrs(gobj, jn_item);  // it is for showing
            json_object_set_new(jn_dict, gobj_short_name(gobj), jn_item);
        }
    } else {
        const char *key; json_t *jn_service;
        json_object_foreach(__jn_services__, key, jn_service) {
            gobj_t *gobj_ = (gobj_t *)(uintptr_t)json_integer_value(jn_service);

            json_t *jn_item = __global_list_persistent_attrs_fn__(
                gobj_,
                json_incref(jn_attrs)
            );
            if(jn_item) {
                gobj_mask_secret_attrs(gobj_, jn_item);  // it is for showing
                json_object_set_new(jn_dict, gobj_short_name(gobj_), jn_item);
            }
        }
    }

    JSON_DECREF(jn_attrs)
    return jn_dict;
}

/***************************************************************************
 *  WRITE - high level -
 ***************************************************************************/
PRIVATE int sdata_write_default_values(
    gobj_t *gobj,
    sdata_flag_t include_flag,
    sdata_flag_t exclude_flag
)
{
    // Avoid call to mt_writing if destroyed!
    if(gobj_is_destroying(gobj)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gobj destroyed",
            NULL
        );
        return -1;
    }

    const sdata_desc_t *it = gobj->gclass->attrs_table;
    while(it->name) {
        if(exclude_flag && (it->flag & exclude_flag)) {
            it++;
            continue;
        }
        if(include_flag == (sdata_flag_t)-1 || (it->flag & include_flag)) {
            set_default(gobj, gobj->jn_attrs, it);

            if(gobj->gclass->gmt->mt_writing) {
                gobj->gclass->gmt->mt_writing(gobj, it->name);
            }
        }
        it++;
    }

    return 0;
}

/***************************************************************************
 *  Build default values
 ***************************************************************************/
PUBLIC json_t *gobj_sdata_create(hgobj gobj, const sdata_desc_t* schema)
{
    json_t *sdata = json_object();
    const sdata_desc_t *it = schema;
    while(it->name != 0) {
        set_default(gobj, sdata, it); // Ignore the error returned, already logged
        it++;
    }

    return sdata;
}

/***************************************************************************
 *  The default value of an attribute, from the text the gclass gives it.
 *
 *  A boolean, an integer or a real is read by the grammar of the command
 *  parser (command_parameter_from_text()), the one a config and a command
 *  are read by: an empty text is 0 or false; true/false, yes/no, on/off;
 *  a JSON number, the whole text. Up to 7.26.9 a default had a grammar of
 *  its own: atoi() made "yes" and "on" false, strtoll() read "12abc" as 12
 *  and "0660" as an octal 432 (a config could not write either). A default
 *  that does not read is the gclass's bug: an ERROR, and the zero of its
 *  type.
 ***************************************************************************/
PRIVATE int set_default(gobj_t *gobj, json_t *sdata, const sdata_desc_t *it)
{
    json_t *jn_value = 0;
    const char *svalue = it->default_value;
    if(!svalue) {
        svalue = "";
    }
    switch(it->type) {
        case DTP_STRING:
            jn_value = json_string(svalue);
            break;
        case DTP_BOOLEAN:
        case DTP_INTEGER:
        case DTP_REAL:
            {
                const char *refused = NULL;
                jn_value = command_parameter_from_text(it->type, svalue, &refused);
                if(!jn_value) {
                    gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_PARAMETER,
                        "msg",          "%s", "default_value of the attribute does not read as its type, its zero used",
                        "gclass",       "%s", gobj && gobj->gclass? gobj->gclass->gclass_name : "",
                        "attr",         "%s", it->name,
                        "why",          "%s", refused? refused : "",
                        "value",        "%s", (it->flag & SDF_SECRET)? "********" : svalue,
                        NULL
                    );
                    jn_value = (it->type == DTP_BOOLEAN)? json_false() :
                        (it->type == DTP_REAL)? json_real(0) : json_integer(0);
                }
            }
            break;
        case DTP_LIST:
            jn_value = anystring2json(svalue, strlen(svalue), FALSE);
            if(!json_is_array(jn_value)) {
                JSON_DECREF(jn_value)
                jn_value = json_array();
            }
            break;
        case DTP_DICT:
            jn_value = anystring2json(svalue, strlen(svalue), FALSE);
            if(!json_is_object(jn_value)) {
                JSON_DECREF(jn_value)
                jn_value = json_object();
            }
            break;
        case DTP_JSON:
            if(!empty_string(svalue)) {
                jn_value = anystring2json(svalue, strlen(svalue), FALSE);
            } else {
                jn_value = json_null();
            }
            break;
        case DTP_POINTER:
            jn_value = json_integer((json_int_t)(uintptr_t)it->default_value);
            break;
    }

    if(!jn_value) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "default_value WRONG",
            "item",         "%s", it->name,
            "value",        "%s", svalue,
            NULL
        );
        jn_value = json_null();
    }

    if(json_object_set_new(sdata, it->name, jn_value)<0) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_JSON,
            "msg",          "%s", "json_object_set() FAILED",
            "attr",         "%s", it->name,
            NULL
        );
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  A value json2item() refuses: the attribute, its type and why, and the
 *  value as a log may show it (a SDF_SECRET one never, any other masked and
 *  capped)
 ***************************************************************************/
PRIVATE void log_attr_value_refused(
    gobj_t *gobj,
    const sdata_desc_t *it,
    json_t *value,
    const char *refused
)
{
    const char *type = "a value of its type";
    switch(it->type) {
        case DTP_BOOLEAN:
            type = "a boolean";
            break;
        case DTP_INTEGER:
            type = "an integer";
            break;
        case DTP_REAL:
            type = "a real";
            break;
        case DTP_LIST:
            type = "a json array";
            break;
        case DTP_DICT:
            type = "a json object";
            break;
        default:
            break;
    }

    char shown[65];
    if(it->flag & SDF_SECRET) {
        snprintf(shown, sizeof(shown), "%s", "********");
    } else if(json_is_string(value)) {
        mask_secrets_inline_capped(shown, sizeof(shown), json_string_value(value), json_string_length(value));
    } else {
        char *s = value? json2uglystr(value) : NULL;
        mask_secrets_inline_capped(shown, sizeof(shown), s? s : "", s? strlen(s) : 0);
        GBMEM_FREE(s)
    }

    gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PARAMETER,
        "msg",          "%s", "Attribute value of the wrong type, not written",
        "attr",         "%s", it->name,
        "type",         "%s", type,
        "got",          "%s", refused? refused : "no value (a null, or an empty text)",
        "value",        "%s", shown,
        NULL
    );
}

/***************************************************************************
 *  Set array values to sdata, from json or binary
 ***************************************************************************/
PRIVATE int json2item(
    gobj_t *gobj,
    json_t *sdata,
    const sdata_desc_t *it,
    json_t *jn_value_ // not owned
)
{
    if(!it) {
        return -1;
    }
    json_t *jn_value2 = 0;

    switch(it->type) {
        case DTP_STRING:
            if(json_is_string(jn_value_)) {
                jn_value2 = json_incref(jn_value_);
            } else if(json_is_null(jn_value_)) {
                jn_value2 = json_string("");    // as the default of a string attr: the text "null" is not empty
            } else {
                char *s = json2uglystr(jn_value_);
                if(s) {
                    jn_value2 = json_string(s);
                    GBMEM_FREE(s)
                }
            }
            break;
        case DTP_BOOLEAN:
        case DTP_INTEGER:
        case DTP_REAL:
        case DTP_LIST:
        case DTP_DICT:
            {
                // A text read by its value, a number as the exact type: the parser's grammar
                const char *refused = NULL;
                jn_value2 = command_parameter_from_json(it->type, jn_value_, &refused);
                if(!jn_value2) {
                    log_attr_value_refused(gobj, it, jn_value_, refused);
                    return -1;
                }
            }
            break;

        case DTP_JSON:
            jn_value2 = json_incref(jn_value_);
            break;
        case DTP_POINTER:
            if(!json_is_integer(jn_value_)) {
                gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_PARAMETER,
                    "msg",          "%s", "attr must be an integer",
                    "attr",         "%s", it->name,
                    NULL
                );
                return -1;
            }
            jn_value2 = json_incref(jn_value_);
            break;
    }

    if(json_object_set_new(sdata, it->name, jn_value2)<0) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_JSON,
            "msg",          "%s", "json_object_set() FAILED",
            "attr",         "%s", it->name,
            NULL
        );
        return -1;
    }

    // Avoid call to mt_writing before mt_create or destroyed!
    if((gobj->obflag & obflag_created) && !(gobj->obflag & obflag_destroyed)) {
        if(gobj->gclass->gmt->mt_writing) {
            gobj->gclass->gmt->mt_writing(gobj, it->name);
        }
    }

    // { TODO
    //     SDATA_METADATA_TYPE *p = item_metadata_pointer(sdata, it);
    //     SDATA_METADATA_TYPE m = *p;
    //     if((it->flag & (SDF_STATS|SDF_RSTATS|SDF_PSTATS))) {
    //         if(sdata->post_write_stats_cb) {
    //             sdata->post_write_stats_cb(sdata->user_data, it->name, it->type, old_value, value);
    //         }
    //     }
    // }

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *gobj_hsdata(hgobj gobj_) // Return is NOT YOURS
{
    gobj_t *gobj = gobj_;
    return gobj?gobj->jn_attrs:NULL;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC const sdata_desc_t *gclass_authz_desc(hgclass gclass_)
{
    gclass_t *gclass = gclass_;
    return gclass->authz_table;
}

/*
 *  Attribute functions WITHOUT bottom inheritance
 */

/***************************************************************************
 *  Return the data description of the attribute `attr`
 *  If `attr` is null returns full attr's table
 ***************************************************************************/
PUBLIC const sdata_desc_t *gclass_attr_desc(hgclass gclass_, const char *attr, BOOL verbose)
{
    gclass_t *gclass = gclass_;

    if(!gclass) {
        if(verbose) {
            gobj_log_error(0, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "gclass NULL",
                NULL
            );
        }
        return 0;
    }

    if(!attr) {
        return gclass->attrs_table;
    }
    const sdata_desc_t *it = gclass->attrs_table;
    while(it->name) {
        if(strcmp(it->name, attr)==0) {
            return it;
        }
        it++;
    }

    if(verbose) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "GClass Attribute NOT FOUND",
            "gclass",       "%s", gclass->gclass_name,
            "attr",         "%s", attr,
            NULL
        );
    }
    return NULL;
}

/***************************************************************************
 *  Return the data description of the attribute `attr`
 *  If `attr` is null returns full attr's table
 ***************************************************************************/
PUBLIC const sdata_desc_t *gobj_attr_desc(hgobj gobj_, const char *attr, BOOL verbose)
{
    gobj_t *gobj = gobj_;
    if(!gobj) {
        if(verbose) {
            gobj_log_error(0, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "gobj NULL",
                NULL
            );
        }
        return 0;
    }

    if(!attr) {
        return gobj->gclass->attrs_table;
    }

    return gclass_attr_desc(gobj->gclass, attr, verbose);
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC data_type_t gobj_attr_type(hgobj gobj, const char *name)
{
    const sdata_desc_t *sdata_desc = gobj_attr_desc(gobj, name, FALSE);
    if(sdata_desc) {
        return sdata_desc->type;
    } else {
        return 0;
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC BOOL gobj_has_attr(hgobj hgobj, const char *name)
{
    if(!hgobj) { // WARNING must be a silence function!
        return FALSE;
    }
    if(empty_string(name)) {
        return FALSE;
    }
    gobj_t *gobj = (gobj_t *)hgobj;
    return gclass_attr_desc(gobj->gclass, name, FALSE)?TRUE:FALSE;
}

/***************************************************************************
 *  ATTR: read
 ***************************************************************************/
PUBLIC BOOL gobj_is_readable_attr(hgobj gobj, const char *name)
{
    const sdata_desc_t *it = gobj_attr_desc(gobj, name, TRUE);
    if(it && it->flag & (ATTR_READABLE)) {
        return TRUE;
    } else {
        return FALSE;
    }
}

/***************************************************************************
 *  ATTR: write
 ***************************************************************************/
PUBLIC BOOL gobj_is_writable_attr(hgobj gobj, const char *name)
{
    const sdata_desc_t *it = gobj_attr_desc(gobj, name, TRUE);
    if(it && it->flag & (ATTR_WRITABLE)) {
        return TRUE;
    } else {
        return FALSE;
    }
}

/***************************************************************************
 *  ATTR: write
 *  Reset volatile attributes
 ***************************************************************************/
PUBLIC int gobj_reset_volatil_attrs(hgobj gobj)
{
    return sdata_write_default_values(
        gobj,
        SDF_VOLATIL,    // include_flag
        0               // exclude_flag
    );
}

/***************************************************************************
 *  ATTR: write
 *  Reset rstats attributes
 ***************************************************************************/
PUBLIC int gobj_reset_rstats_attrs(hgobj gobj)
{
    return sdata_write_default_values(
        gobj,
        SDF_RSTATS,     // include_flag
        0               // exclude_flag
    );
}

/***************************************************************************
 *  ATTR: read str
 ***************************************************************************/
PUBLIC json_t *gobj_read_attr( // Return is NOT yours!
    hgobj gobj_,
    const char *name,
    hgobj src
) {
    gobj_t *gobj = gobj_;

    json_t *jn_value = NULL;
    json_t *hs = gobj_hsdata3(gobj, name, &gobj, &jn_value);
    if(hs) {
        /*
         *  The stored value, not what mt_reading() says: the return is
         *  borrowed, and a value of mt_reading() is a new json
         */
        return jn_value;
    }

    gobj_log_warning(gobj, LOG_OPT_TRACE_STACK,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PARAMETER,
        "msg",          "%s", "GClass Attribute NOT FOUND",
        "gclass",       "%s", gobj_gclass_name(gobj),
        "attr",         "%s", name,
        NULL
    );

    return NULL;
}

/***************************************************************************
 *  Resolve an attribute value for the bulk reader.
 *  If the gclass exposes mt_reading and the gobj is still alive, the
 *  override wins; otherwise fall back to the stored value.
 *  Returns a new json_t reference (caller takes ownership).
 ***************************************************************************/
PRIVATE json_t *item2json(gobj_t *gobj, json_t *hs, const sdata_desc_t *it)
{
    if(gobj->gclass->gmt->mt_reading && !(gobj->obflag & obflag_destroyed)) {
        SData_Value_t v = gobj->gclass->gmt->mt_reading(gobj, it->name);
        if(v.found) {
            switch(it->type) {
                case DTP_STRING:
                    return json_string(v.v.s? v.v.s : "");
                case DTP_BOOLEAN:
                    return json_boolean(v.v.b);
                case DTP_INTEGER:
                    return json_integer(v.v.i);
                case DTP_REAL:
                    return json_real(v.v.f);
                case DTP_LIST:
                case DTP_DICT:
                case DTP_JSON:
                    return v.v.j? json_incref(v.v.j) : json_null();
                case DTP_POINTER:
                    return json_integer((json_int_t)(uintptr_t)v.v.p);
                default:
                    break;
            }
        }
    }
    json_t *stored = json_object_get(hs, it->name);
    return stored? json_incref(stored) : json_null();
}

/***************************************************************************
 *  ATTR: read
 ***************************************************************************/
PUBLIC json_t *gobj_read_attrs( // Return is yours!
    hgobj gobj_,
    sdata_flag_t include_flag,
    hgobj src
) {
    gobj_t *gobj = gobj_;

    json_t *jn_attrs = json_object();

    const sdata_desc_t *it = gobj->gclass->attrs_table;
    while(it->name) {
        if(include_flag == (sdata_flag_t)-1 || (it->flag & include_flag)) {
            json_object_set_new(jn_attrs, it->name, item2json(gobj, gobj->jn_attrs, it));
        }
        it++;
    }

    return jn_attrs;
}

/***************************************************************************
 *  ATTR: mask the secrets of a dict of attrs, for showing it
 ***************************************************************************/
PUBLIC int gobj_mask_secret_attrs(hgobj gobj_, json_t *jn_attrs)
{
    gobj_t *gobj = gobj_;

    if(!gobj || !json_is_object(jn_attrs)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Cannot mask the secrets: gobj NULL or attrs not a dict",
            "gobj_null",    "%d", gobj?0:1,
            "type",         "%d", jn_attrs?(int)json_typeof(jn_attrs):-1,
            NULL
        );
        return -1;
    }
    mask_secret_attrs_of_gclass(gobj->gclass, jn_attrs, NULL);
    return 0;
}

/***************************************************************************
 *  ATTR: mask the secrets of a yuno's configuration, for showing it
 ***************************************************************************/
PUBLIC int gobj_mask_secret_config(json_t *jn_config)
{
    if(!json_is_object(jn_config)) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Cannot mask the secrets: config not a dict",
            NULL
        );
        return -1;
    }

    /*
     *  The config variables that feed a secret, collected on the way
     */
    json_t *jn_secret_vars = new_secret_vars();

    json_t *jn_yuno = json_object_get(jn_config, "yuno");
    if(__yuno__ && json_is_object(jn_yuno)) {
        mask_secret_attrs_of_gclass(__yuno__->gclass, jn_yuno, jn_secret_vars);
    }

    /*
     *  'global' keys are "<gclass, service or gobj name>.<attr>" or ".kw",
     *  see is_for_me(). A prefix that is no gclass and no service (the name
     *  of a child) masks what is SDF_SECRET in any gclass.
     */
    json_t *jn_global = json_object_get(jn_config, "global");
    const char *key;
    json_t *jn_value;
    void *n;
    json_object_foreach_safe(jn_global, n, key, jn_value) {
        const char *p = strchr(key, '.');
        if(!p) {
            continue;
        }
        if(strcmp(p+1, "__json_config_variables__")==0) {
            continue;   // below, once every secret is known
        }
        char prefix[GOBJ_NAME_MAX+1];
        snprintf(prefix, sizeof(prefix), "%.*s", (int)(p - key), key);
        gclass_t *gclass = gclass_find_by_name(prefix);
        if(!gclass) {
            gobj_t *service = gobj_find_service(prefix, FALSE);
            gclass = service? service->gclass : 0;
        }
        if(strcasecmp(p+1, "kw")==0) {
            if(json_is_object(jn_value)) {
                mask_secret_attrs_of_gclass(gclass, jn_value, jn_secret_vars);
            }
            continue;
        }
        if(attr_is_secret(gclass, p+1) && secret_is_set(jn_value)) {
            collect_config_variables(jn_value, jn_secret_vars);
            json_object_set_new(jn_global, key, json_string("********"));
        }
    }

    json_t *jn_services = json_object_get(jn_config, "services");
    size_t idx;
    json_t *jn_service;
    json_array_foreach(jn_services, idx, jn_service) {
        mask_secret_tree_config(jn_service, jn_secret_vars);
    }

    json_object_foreach(jn_global, key, jn_value) {
        const char *p = strchr(key, '.');
        if(p && strcmp(p+1, "__json_config_variables__")==0 && json_is_object(jn_value)) {
            mask_config_variables(jn_value, jn_secret_vars);
        }
    }

    JSON_DECREF(jn_secret_vars)
    return 0;
}

/***************************************************************************
 *  ATTR: is `attr` a SDF_SECRET attr of `gclass`, or of any gclass when
 *  `gclass` is NULL (not known: over-masking is safe)
 ***************************************************************************/
PRIVATE BOOL attr_is_secret(gclass_t *gclass, const char *attr)
{
    if(gclass) {
        const sdata_desc_t *it = gclass_attr_desc(gclass, attr, FALSE);
        return (it && (it->flag & SDF_SECRET))? TRUE : FALSE;
    }
    gclass_t *gclass_ = dl_first(&dl_gclass);
    while(gclass_) {
        const sdata_desc_t *it = gclass_attr_desc(gclass_, attr, FALSE);
        if(it && (it->flag & SDF_SECRET)) {
            return TRUE;
        }
        gclass_ = dl_next(gclass_);
    }
    return FALSE;
}

/***************************************************************************
 *  ATTR: a secret is shown masked unless it is absent or an empty string
 *  ("not set" still shows). A number or a boolean is masked too.
 ***************************************************************************/
PRIVATE BOOL secret_is_set(json_t *value)
{
    if(!value || json_is_null(value)) {
        return FALSE;
    }
    if(json_is_string(value) && json_string_length(value) == 0) {
        return FALSE;
    }
    return TRUE;
}

/***************************************************************************
 *  ATTR: what a secret tells of the config variables that feed it:
 *  {"names": {<variable>: true}, "values": {<secret value>: true}}. A
 *  secret still to be filled names its variable, "(^^name^^)"; one that is
 *  filled already (the kw of a gobj of a service being built) is found by
 *  its value.
 ***************************************************************************/
PRIVATE json_t *new_secret_vars(void)
{
    return json_pack("{s:{}, s:{}}", "names", "values");
}

/***************************************************************************
 *  ATTR: add to `jn_secret_vars` what a secret value tells
 ***************************************************************************/
PRIVATE void collect_config_variables(json_t *jn_value, json_t *jn_secret_vars)
{
    if(!jn_secret_vars) {
        return;
    }
    if(json_is_string(jn_value)) {
        const char *s = json_string_value(jn_value);
        if(!empty_string(s)) {
            json_object_set_new(json_object_get(jn_secret_vars, "values"), s, json_true());
        }
        json_t *jn_names = json_object_get(jn_secret_vars, "names");
        const char *open;
        while((open = strstr(s, "(^^"))) {
            const char *name = open + 3;
            const char *close = strstr(name, "^^)");
            if(!close) {
                break;
            }
            if(close > name) {
                json_object_setn_new(jn_names, name, (size_t)(close - name), json_true());
            }
            s = close + 3;
        }
        return;
    }
    size_t idx;
    const char *key;
    json_t *jn_item;
    if(json_is_array(jn_value)) {
        json_array_foreach(jn_value, idx, jn_item) {
            collect_config_variables(jn_item, jn_secret_vars);
        }
    } else if(json_is_object(jn_value)) {
        json_object_foreach(jn_value, key, jn_item) {
            collect_config_variables(jn_item, jn_secret_vars);
        }
    }
}

/***************************************************************************
 *  ATTR: mask a dict of config variables (__json_config_variables__): a
 *  variable that feeds a secret (named by it, or with its value, see
 *  new_secret_vars()), or whose name is a secret's (is_secret_name()), as
 *  a "(^^smtp_password^^)" is
 ***************************************************************************/
PRIVATE void mask_config_variables(json_t *jn_vars, json_t *jn_secret_vars)
{
    json_t *jn_names = json_object_get(jn_secret_vars, "names");
    json_t *jn_values = json_object_get(jn_secret_vars, "values");
    const char *key;
    json_t *jn_value;
    void *n;
    json_object_foreach_safe(jn_vars, n, key, jn_value) {
        const char *svalue = json_string_value(jn_value);
        BOOL secret = json_object_get(jn_names, key) ||
            (svalue && json_object_get(jn_values, svalue)) ||
            is_secret_name(key, strlen(key));
        if(secret && secret_is_set(jn_value)) {
            json_object_set_new(jn_vars, key, json_string("********"));
        }
    }
}

/***************************************************************************
 *  ATTR: mask the SDF_SECRET attrs of `gclass` (of any gclass if NULL) in
 *  a dict of its attrs, collecting the config variables they take
 ***************************************************************************/
PRIVATE void mask_secret_attrs_of_gclass(gclass_t *gclass, json_t *jn_attrs, json_t *jn_secret_vars)
{
    const char *key;
    json_t *jn_value;
    void *n;
    json_object_foreach_safe(jn_attrs, n, key, jn_value) {
        if(!secret_is_set(jn_value) || !attr_is_secret(gclass, key)) {
            continue;
        }
        collect_config_variables(jn_value, jn_secret_vars);
        json_object_set_new(jn_attrs, key, json_string("********"));
    }
}

/***************************************************************************
 *  ATTR: mask the secrets of a 'service tree' config, down its children.
 *  A node's attrs are in its kw, and at its top level too once
 *  gobj_service_factory() has merged the node's global settings there. A
 *  node whose gclass is not known masks what is SDF_SECRET in any gclass.
 ***************************************************************************/
PRIVATE void mask_secret_tree_config(json_t *jn_tree, json_t *jn_secret_vars)
{
    if(!json_is_object(jn_tree)) {
        return; // Not a node: whoever builds the tree refuses it, with a log
    }
    const char *gclass_name = json_string_value(json_object_get(jn_tree, "gclass"));
    gclass_t *gclass = gclass_name? gclass_find_by_name(old_to_new_gclass_name(gclass_name)) : 0;
    mask_secret_attrs_of_gclass(gclass, jn_tree, jn_secret_vars);
    json_t *jn_kw = json_object_get(jn_tree, "kw");
    if(json_is_object(jn_kw)) {
        mask_secret_attrs_of_gclass(gclass, jn_kw, jn_secret_vars);
    }

    size_t idx;
    json_t *jn_child;
    json_array_foreach(json_object_get(jn_tree, "children"), idx, jn_child) {
        mask_secret_tree_config(jn_child, jn_secret_vars);
    }
    json_array_foreach(json_object_get(jn_tree, "zchilds"), idx, jn_child) {
        mask_secret_tree_config(jn_child, jn_secret_vars);
    }

    /*
     *  The template of children made from a range ([^^children^^]): its
     *  __content__ is a node, and its __vars__ fill it as the config
     *  variables do. Up to 7.25.20 neither was masked.
     */
    json_t *jn_expand = json_object_get(jn_tree, "[^^children^^]");
    if(json_is_object(jn_expand)) {
        json_t *jn_secret_vars_ = jn_secret_vars? json_incref(jn_secret_vars) : new_secret_vars();
        mask_secret_tree_config(json_object_get(jn_expand, "__content__"), jn_secret_vars_);
        json_t *jn_vars = json_object_get(jn_expand, "__vars__");
        if(json_is_object(jn_vars)) {
            mask_config_variables(jn_vars, jn_secret_vars_);
        }
        JSON_DECREF(jn_secret_vars_)
    }
}

/***************************************************************************
 *  ATTR: collect what the secrets of `jn_config` (the attrs of `gclass`,
 *  or a 'service tree' when `gclass` is NULL) tell of the config
 *  variables, leaving `jn_config` as it is
 ***************************************************************************/
PRIVATE void collect_secrets(gclass_t *gclass, json_t *jn_config, json_t *jn_secret_vars)
{
    json_t *jn_config_copy = json_deep_copy(jn_config);
    if(json_is_object(jn_config_copy)) {
        if(gclass) {
            mask_secret_attrs_of_gclass(gclass, jn_config_copy, jn_secret_vars);
        } else {
            mask_secret_tree_config(jn_config_copy, jn_secret_vars);
        }
    }
    JSON_DECREF(jn_config_copy)
}

/***************************************************************************
 *  ATTR: trace a dict of attrs of `gclass` with its secrets masked, and
 *  the __json_config_variables__ in it that feed a secret of it, or one
 *  that collect_secrets() found in the config it goes with
 ***************************************************************************/
PRIVATE void trace_attrs_masked(
    hgobj gobj,
    gclass_t *gclass,
    json_t *jn_attrs,
    json_t *jn_secret_vars_, // not owned
    const char *msg
)
{
    json_t *jn_secret_vars = jn_secret_vars_? json_deep_copy(jn_secret_vars_) : new_secret_vars();
    json_t *jn_shown = json_deep_copy(jn_attrs);
    if(json_is_object(jn_shown)) {
        mask_secret_attrs_of_gclass(gclass, jn_shown, jn_secret_vars);
        json_t *jn_vars = json_object_get(jn_shown, "__json_config_variables__");
        if(json_is_object(jn_vars)) {
            mask_config_variables(jn_vars, jn_secret_vars);
        }
    }
    gobj_trace_json(gobj, jn_shown, "%s", msg);
    JSON_DECREF(jn_shown)
    JSON_DECREF(jn_secret_vars)
}

/***************************************************************************
 *  ATTR: trace a 'service tree' config with its secrets masked
 ***************************************************************************/
PRIVATE void trace_tree_config_masked(hgobj gobj, json_t *jn_tree, const char *msg)
{
    json_t *jn_shown = json_deep_copy(jn_tree);
    mask_secret_tree_config(jn_shown, NULL);
    gobj_trace_json(gobj, jn_shown, "%s", msg);
    JSON_DECREF(jn_shown)
}

/***************************************************************************
 *  ATTR: trace the __json_config_variables__ that will fill `jn_config`
 *  (the attrs of `gclass`, or a 'service tree' when `gclass` is NULL):
 *  a variable that feeds a secret there, or with a secret's name, masked
 ***************************************************************************/
PRIVATE void trace_config_variables_masked(
    hgobj gobj,
    gclass_t *gclass,
    json_t *jn_config,
    json_t *jn_vars,
    const char *msg
)
{
    json_t *jn_secret_vars = new_secret_vars();
    collect_secrets(gclass, jn_config, jn_secret_vars);

    json_t *jn_shown = json_deep_copy(jn_vars);
    if(json_is_object(jn_shown)) {
        mask_config_variables(jn_shown, jn_secret_vars);
    }
    gobj_trace_json(gobj, jn_shown, "%s", msg);
    JSON_DECREF(jn_shown)
    JSON_DECREF(jn_secret_vars)
}

/***************************************************************************
 *  ATTR: read
 ***************************************************************************/
PUBLIC json_t *gobj_read_user_data( // Return is NOT yours
    hgobj gobj,
    const char *name // If empty name return all user record
) {
    if(!gobj) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gobj NULL",
            NULL
        );
        return 0;
    }
    if(empty_string(name)) {
        return ((gobj_t *)gobj)->jn_user_data;
    } else {
        return json_object_get(((gobj_t *)gobj)->jn_user_data, name);
    }
}

/***************************************************************************
 *  ATTR: write
 *  New api (May/2019), js style
 *  Inherit from js-core
 ***************************************************************************/
PUBLIC int gobj_write_attr(
    hgobj gobj,
    const char *path, // If it has ` then segments are gobj and leaf is the attribute (+bottom)
    json_t *jn_value,  // owned
    hgobj src
)
{
    // TODO use ` segments
    if(!gobj_has_attr(gobj, path)) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Attribute not found",
            "path",         "%s", path,
            NULL
        );
    }
    json_t *hs = gobj_hsdata(gobj);
    const sdata_desc_t *it = gobj_attr_desc(gobj, path, TRUE);
    int ret = json2item(gobj, hs, it, jn_value);

    JSON_DECREF(jn_value)
    return ret;
}

/***************************************************************************
 *  ATTR: write
 ***************************************************************************/
PUBLIC int gobj_write_attrs(
    hgobj gobj,
    json_t *kw,  // owned
    sdata_flag_t include_flag,
    hgobj src
) {
    json_t *hs = gobj_hsdata(gobj);

    int ret = 0;
    const char *attr;
    json_t *jn_value;
    json_object_foreach(kw, attr, jn_value) {
        const sdata_desc_t *it = gobj_attr_desc(gobj, attr, TRUE);
        if(!it) {
            continue;
        }
        if(!(include_flag == (sdata_flag_t)-1 || (it->flag & include_flag))) {
            continue;
        }
        ret += json2item(gobj, hs, it, jn_value);
    }

    JSON_DECREF(kw)
    return ret;
}

/***************************************************************************
 *  ATTR: write
 ***************************************************************************/
PUBLIC int gobj_write_user_data(
    hgobj gobj,
    const char *name,
    json_t *value // owned
)
{
    if(!gobj) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gobj NULL",
            NULL
        );
        return -1;
    }
    return json_object_set_new(((gobj_t *)gobj)->jn_user_data, name, value);
}

/*
 *  Attribute functions WITH bottom inheritance
 */

/***************************************************************************
 *  ATTR: Get hsdata of inherited attribute.
 ***************************************************************************/
PRIVATE json_t *gobj_hsdata2(hgobj gobj_, const char *name, gobj_t **gobj_found)
{
    return gobj_hsdata3(gobj_, name, gobj_found, NULL);
}

/***************************************************************************
 *  ATTR: Get hsdata of inherited attribute, and the value it holds there
 *  (NULL if it holds none).
 *
 *  The owner of an attribute is the first gobj of the chain of bottoms
 *  whose gclass declares it. Its hsdata is made from that table and is
 *  written only under the names of the table (set_default(), json2item()
 *  and the writers below, all in this file), so a name it holds is a name
 *  of the table: the hsdata is asked first, and the table is walked only
 *  for a name it does not hold. Up to 7.33.0 the table was walked always,
 *  with a strcmp() per attribute, before the hsdata was asked for the
 *  value: the 74 attributes of C_YUNO on every gobj_yuno_role().
 ***************************************************************************/
PRIVATE json_t *gobj_hsdata3(
    hgobj gobj_,
    const char *name,
    gobj_t **gobj_found,
    json_t **jn_value
) {
    gobj_t *gobj = gobj_;

    if(!gobj) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gobj NULL",
            NULL
        );
        return 0;
    }

    while(gobj) {
        json_t *value = empty_string(name)? NULL : json_object_get(gobj->jn_attrs, name);
        if(value || gobj_has_attr(gobj, name)) {
            if(gobj_found) {
                *gobj_found = gobj;
            }
            if(jn_value) {
                *jn_value = value;
            }
            return gobj_hsdata(gobj);
        }
        gobj = gobj->bottom_gobj;
    }
    return NULL;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC BOOL gobj_has_bottom_attr(hgobj gobj_, const char *name)
{
    gobj_t *gobj = gobj_;

    if(gobj_has_attr(gobj, name)) {
        return TRUE;
    } else if(gobj && gobj->bottom_gobj) {
        return gobj_has_bottom_attr(gobj->bottom_gobj, name);
    }

    return FALSE;
}

/***************************************************************************
 *  ATTR: read
 ***************************************************************************/
PUBLIC json_t *gobj_kw_get_user_data(
    hgobj gobj,
    const char *path,
    json_t *default_value,
    kw_flag_t flag
)
{
    if(gobj) {
        return kw_get_dict_value(gobj, ((gobj_t *)gobj)->jn_user_data, path, default_value, flag);
    } else {
        return 0;
    }
}

/***************************************************************************
 *  ATTR: read str
 ***************************************************************************/
PUBLIC const char *gobj_read_str_attr(hgobj gobj_, const char *name)
{
    gobj_t *gobj = gobj_;

    if(name && strcasecmp(name, "__state__")==0) {
        return gobj_current_state(gobj);
    }

    json_t *jn_attr = NULL;
    json_t *hs = gobj_hsdata3(gobj, name, &gobj, &jn_attr);
    if(hs) {
        if(gobj->gclass->gmt->mt_reading) {
            if(!(gobj->obflag & obflag_destroyed)) {
                SData_Value_t v = gobj->gclass->gmt->mt_reading(gobj, name);
                if(v.found) {
                    /*
                     *  A counter answers `v.v.i`: read as a string, it is an
                     *  address. Not a string: NULL, as a stored value is
                     */
                    const sdata_desc_t *it = gclass_attr_desc(gobj->gclass, name, FALSE);
                    return (it && DTP_IS_STRING(it->type))? v.v.s : NULL;
                }
            }
            jn_attr = json_object_get(hs, name);    // the method may have written it
        }
        const json_t *jn_value = jn_attr;
        return json_string_value(jn_value);
    }

    gobj_log_warning(gobj, LOG_OPT_TRACE_STACK,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PARAMETER,
        "msg",          "%s", "GClass Attribute NOT FOUND",
        "gclass",       "%s", gobj_gclass_name(gobj),
        "attr",         "%s", name,
        NULL
    );
    return NULL;
}

/***************************************************************************
 *  ATTR: read bool
 ***************************************************************************/
PUBLIC BOOL gobj_read_bool_attr(hgobj gobj_, const char *name)
{
    gobj_t *gobj = gobj_;

    if(name) {
        if(strcasecmp(name, "__disabled__")==0) {
            return gobj_is_disabled(gobj);
        } else if(strcasecmp(name, "__running__")==0) {
            return gobj_is_running(gobj);
        } else if(strcasecmp(name, "__playing__")==0) {
            return gobj_is_playing(gobj);
        } else if(strcasecmp(name, "__service__")==0) {
            return gobj_is_service(gobj);
        }
    }

    json_t *jn_attr = NULL;
    json_t *hs = gobj_hsdata3(gobj, name, &gobj, &jn_attr);
    if(hs) {
        if(gobj->gclass->gmt->mt_reading) {
            if(!(gobj->obflag & obflag_destroyed)) {
                SData_Value_t v = gobj->gclass->gmt->mt_reading(gobj, name);
                if(v.found) {
                    return v.v.b;
                }
            }
            jn_attr = json_object_get(hs, name);    // the method may have written it
        }
        const json_t *jn_value = jn_attr;
        return json_boolean_value(jn_value);
    }

    gobj_log_warning(gobj, LOG_OPT_TRACE_STACK,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PARAMETER,
        "msg",          "%s", "GClass Attribute NOT FOUND",
        "gclass",       "%s", gobj_gclass_name(gobj),
        "attr",         "%s", name,
        NULL
    );
    return 0;
}

/***************************************************************************
 *  ATTR: read
 ***************************************************************************/
PUBLIC json_int_t gobj_read_integer_attr(hgobj gobj_, const char *name)
{
    gobj_t *gobj = gobj_;

    if(name && strcasecmp(name, "__trace_level__")==0) {
        return gobj_trace_level(gobj);
    }

    json_t *jn_attr = NULL;
    json_t *hs = gobj_hsdata3(gobj, name, &gobj, &jn_attr);
    if(hs) {
        if(gobj->gclass->gmt->mt_reading) {
            if(!(gobj->obflag & obflag_destroyed)) {
                SData_Value_t v = gobj->gclass->gmt->mt_reading(gobj, name);
                if(v.found) {
                    return v.v.i;
                }
            }
            jn_attr = json_object_get(hs, name);    // the method may have written it
        }
        const json_t *jn_value = jn_attr;
        return json_integer_value(jn_value);
    }

    gobj_log_warning(gobj, LOG_OPT_TRACE_STACK,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PARAMETER,
        "msg",          "%s", "GClass Attribute NOT FOUND",
        "gclass",       "%s", gobj_gclass_name(gobj),
        "attr",         "%s", name,
        NULL
    );
    return 0;
}

/***************************************************************************
 *  ATTR: read
 ***************************************************************************/
PUBLIC double gobj_read_real_attr(hgobj gobj_, const char *name)
{
    gobj_t *gobj = gobj_;

    json_t *jn_attr = NULL;
    json_t *hs = gobj_hsdata3(gobj, name, &gobj, &jn_attr);
    if(hs) {
        if(gobj->gclass->gmt->mt_reading) {
            if(!(gobj->obflag & obflag_destroyed)) {
                SData_Value_t v = gobj->gclass->gmt->mt_reading(gobj, name);
                if(v.found) {
                    return v.v.f;
                }
            }
            jn_attr = json_object_get(hs, name);    // the method may have written it
        }
        const json_t *jn_value = jn_attr;
        return json_real_value(jn_value);
    }

    gobj_log_warning(gobj, LOG_OPT_TRACE_STACK,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PARAMETER,
        "msg",          "%s", "GClass Attribute NOT FOUND",
        "gclass",       "%s", gobj_gclass_name(gobj),
        "attr",         "%s", name,
        NULL
    );
    return 0;
}

/***************************************************************************
 *  ATTR: read
 ***************************************************************************/
PUBLIC json_t *gobj_read_json_attr(hgobj gobj_, const char *name) // WARNING return its NOT YOURS
{
    gobj_t *gobj = gobj_;

    json_t *jn_attr = NULL;
    json_t *hs = gobj_hsdata3(gobj, name, &gobj, &jn_attr);
    if(hs) {
        if(gobj->gclass->gmt->mt_reading) {
            if(!(gobj->obflag & obflag_destroyed)) {
                SData_Value_t v = gobj->gclass->gmt->mt_reading(gobj, name);
                if(v.found) {
                    const sdata_desc_t *it = gclass_attr_desc(gobj->gclass, name, FALSE);
                    if(it && (it->type == DTP_JSON || it->type == DTP_DICT || it->type == DTP_LIST)) {
                        return v.v.j;
                    }
                    return json_object_get(hs, name);   // not a json: the stored value, as without the method
                }
            }
            jn_attr = json_object_get(hs, name);    // the method may have written it
        }
        json_t *jn_value = jn_attr;
        return jn_value;
    }

    gobj_log_warning(gobj, LOG_OPT_TRACE_STACK,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PARAMETER,
        "msg",          "%s", "GClass Attribute NOT FOUND",
        "gclass",       "%s", gobj_gclass_name(gobj),
        "attr",         "%s", name,
        NULL
    );
    return 0;
}

/***************************************************************************
 *  ATTR: read
 ***************************************************************************/
PUBLIC void *gobj_read_pointer_attr(hgobj gobj_, const char *name)
{
    gobj_t *gobj = gobj_;

    json_t *jn_attr = NULL;
    json_t *hs = gobj_hsdata3(gobj, name, &gobj, &jn_attr);
    if(hs) {
        if(gobj->gclass->gmt->mt_reading) {
            if(!(gobj->obflag & obflag_destroyed)) {
                SData_Value_t v = gobj->gclass->gmt->mt_reading(gobj, name);
                if(v.found) {
                    return v.v.p;
                }
            }
            jn_attr = json_object_get(hs, name);    // the method may have written it
        }
        const json_t *jn_value = jn_attr;
        return (void *)(uintptr_t)json_integer_value(jn_value);
    }

    gobj_log_warning(gobj, LOG_OPT_TRACE_STACK,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PARAMETER,
        "msg",          "%s", "GClass Attribute NOT FOUND",
        "gclass",       "%s", gobj_gclass_name(gobj),
        "attr",         "%s", name,
        NULL
    );
    return 0;
}

/***************************************************************************
 *  ATTR: write
 ***************************************************************************/
PUBLIC int gobj_write_str_attr(hgobj gobj_, const char *name, const char *value)
{
    gobj_t *gobj = gobj_;

    json_t *hs = gobj_hsdata2(gobj, name, &gobj);
    if(hs) {
        // WARNING value == 0  -> json_null()
        int ret = json_object_set_new(hs, name, value?json_string(value):json_null());
        if(gobj->gclass->gmt->mt_writing) {
            if((gobj->obflag & obflag_created) && !(gobj->obflag & obflag_destroyed)) {
                // Avoid call to mt_writing before mt_create!
                gobj->gclass->gmt->mt_writing(gobj, name);
            }
        }
        return ret;
    }

    gobj_log_warning(gobj, LOG_OPT_TRACE_STACK,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PARAMETER,
        "msg",          "%s", "GClass Attribute NOT FOUND",
        "gclass",       "%s", gobj_gclass_name(gobj),
        "attr",         "%s", name,
        NULL
    );
    return -1;
}

/***************************************************************************
 *  ATTR: write
 ***************************************************************************/
PUBLIC int gobj_write_strn_attr(hgobj gobj_, const char *name, const char *value_, size_t len)
{
    gobj_t *gobj = gobj_;

    json_t *hs = gobj_hsdata2(gobj, name, &gobj);
    if(hs) {
        char *value = gbmem_strndup(value_, len);
        if(!value) {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MEMORY,
                "msg",          "%s", "gbmem_strndup() FAILED",
                "gclass",       "%s", gobj_gclass_name(gobj),
                "attr",         "%s", name?name:"",
                "length",       "%d", len,
                NULL
            );
            return -1;
        }

        int ret = json_object_set_new(hs, name, json_string(value));
        if(gobj->gclass->gmt->mt_writing) {
            if((gobj->obflag & obflag_created) && !(gobj->obflag & obflag_destroyed)) {
                // Avoid call to mt_writing before mt_create!
                gobj->gclass->gmt->mt_writing(gobj, name);
            }
        }

        GBMEM_FREE(value);

        return ret;
    }

    gobj_log_warning(gobj, LOG_OPT_TRACE_STACK,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PARAMETER,
        "msg",          "%s", "GClass Attribute NOT FOUND",
        "gclass",       "%s", gobj_gclass_name(gobj),
        "attr",         "%s", name,
        NULL
    );
    return -1;
}

/***************************************************************************
 *  ATTR: write
 ***************************************************************************/
PUBLIC int gobj_write_bool_attr(hgobj gobj_, const char *name, BOOL value)
{
    gobj_t *gobj = gobj_;

    json_t *hs = gobj_hsdata2(gobj, name, &gobj);
    if(hs) {
        int ret = json_object_set_new(hs, name, json_boolean(value));
        if(gobj->gclass->gmt->mt_writing) {
            if((gobj->obflag & obflag_created) && !(gobj->obflag & obflag_destroyed)) {
                // Avoid call to mt_writing before mt_create!
                gobj->gclass->gmt->mt_writing(gobj, name);
            }
        }
        return ret;
    }

    gobj_log_warning(gobj, LOG_OPT_TRACE_STACK,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PARAMETER,
        "msg",          "%s", "GClass Attribute NOT FOUND",
        "gclass",       "%s", gobj_gclass_name(gobj),
        "attr",         "%s", name,
        NULL
    );
    return -1;
}

/***************************************************************************
 *  ATTR: write
 ***************************************************************************/
PUBLIC int gobj_write_integer_attr(hgobj gobj_, const char *name, json_int_t value)
{
    gobj_t *gobj = gobj_;

    json_t *hs = gobj_hsdata2(gobj, name, &gobj);
    if(hs) {
        int ret = json_object_set_new(hs, name, json_integer(value));
        if(gobj->gclass->gmt->mt_writing) {
            if((gobj->obflag & obflag_created) && !(gobj->obflag & obflag_destroyed)) {
                // Avoid call to mt_writing before mt_create!
                gobj->gclass->gmt->mt_writing(gobj, name);
            }
        }
        return ret;
    }

    gobj_log_warning(gobj, LOG_OPT_TRACE_STACK,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PARAMETER,
        "msg",          "%s", "GClass Attribute NOT FOUND",
        "gclass",       "%s", gobj_gclass_name(gobj),
        "attr",         "%s", name,
        NULL
    );
    return -1;
}

/***************************************************************************
 *  ATTR: write
 ***************************************************************************/
PUBLIC int gobj_write_real_attr(hgobj gobj_, const char *name, double value)
{
    gobj_t *gobj = gobj_;

    json_t *hs = gobj_hsdata2(gobj, name, &gobj);
    if(hs) {
        int ret = json_object_set_new(hs, name, json_real(value));
        if(gobj->gclass->gmt->mt_writing) {
            if((gobj->obflag & obflag_created) && !(gobj->obflag & obflag_destroyed)) {
                // Avoid call to mt_writing before mt_create!
                gobj->gclass->gmt->mt_writing(gobj, name);
            }
        }
        return ret;
    }

    gobj_log_warning(gobj, LOG_OPT_TRACE_STACK,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PARAMETER,
        "msg",          "%s", "GClass Attribute NOT FOUND",
        "gclass",       "%s", gobj_gclass_name(gobj),
        "attr",         "%s", name,
        NULL
    );
    return -1;
}

/***************************************************************************
 *  ATTR: write.  WARNING json is incref! (new V2)
 ***************************************************************************/
PUBLIC int gobj_write_json_attr(hgobj gobj_, const char *name, json_t *jn_value)
{
    gobj_t *gobj = gobj_;

    json_t *hs = gobj_hsdata2(gobj, name, &gobj);
    if(hs) {
        int ret = json_object_set(hs, name, jn_value);
        if(gobj->gclass->gmt->mt_writing) {
            if((gobj->obflag & obflag_created) && !(gobj->obflag & obflag_destroyed)) {
                // Avoid call to mt_writing before mt_create!
                gobj->gclass->gmt->mt_writing(gobj, name);
            }
        }
        return ret;
    }

    gobj_log_warning(gobj, LOG_OPT_TRACE_STACK,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PARAMETER,
        "msg",          "%s", "GClass Attribute NOT FOUND",
        "gclass",       "%s", gobj_gclass_name(gobj),
        "attr",         "%s", name,
        NULL
    );
    JSON_INCREF(jn_value); // value is incref always, in error case too
    return -1;
}

/***************************************************************************
 *  ATTR: write.  WARNING json is NOT incref
 ***************************************************************************/
PUBLIC int gobj_write_new_json_attr(hgobj gobj_, const char *name, json_t *jn_value)
{
    gobj_t *gobj = gobj_;

    json_t *hs = gobj_hsdata2(gobj, name, &gobj);
    if(hs) {
        int ret = json_object_set_new(hs, name, jn_value);
        if(gobj->gclass->gmt->mt_writing) {
            if((gobj->obflag & obflag_created) && !(gobj->obflag & obflag_destroyed)) {
                // Avoid call to mt_writing before mt_create!
                gobj->gclass->gmt->mt_writing(gobj, name);
            }
        }
        return ret;
    }

    gobj_log_warning(gobj, LOG_OPT_TRACE_STACK,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PARAMETER,
        "msg",          "%s", "GClass Attribute NOT FOUND",
        "gclass",       "%s", gobj_gclass_name(gobj),
        "attr",         "%s", name,
        NULL
    );
    JSON_DECREF(jn_value)
    return -1;
}

/***************************************************************************
 *  ATTR: write
 ***************************************************************************/
PUBLIC int gobj_write_pointer_attr(hgobj gobj_, const char *name, void *value)
{
    gobj_t *gobj = gobj_;

    json_t *hs = gobj_hsdata2(gobj, name, &gobj);
    if(hs) {
        int ret = json_object_set_new(hs, name, json_integer((json_int_t)(uintptr_t)value));
        if(gobj->gclass->gmt->mt_writing) {
            if((gobj->obflag & obflag_created) && !(gobj->obflag & obflag_destroyed)) {
                // Avoid call to mt_writing before mt_create!
                gobj->gclass->gmt->mt_writing(gobj, name);
            }
        }
        return ret;
    }

    gobj_log_warning(gobj, LOG_OPT_TRACE_STACK,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PARAMETER,
        "msg",          "%s", "GClass Attribute NOT FOUND",
        "gclass",       "%s", gobj_gclass_name(gobj),
        "attr",         "%s", name,
        NULL
    );
    return -1;
}




                    /*---------------------------------*
                     *  Operational functions
                     *---------------------------------*/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *gobj_check_required_attrs(gobj_t *gobj)
{
    json_t *hs = gobj_hsdata(gobj);
    json_t *jn_required_attrs = NULL;   // made by the first one missing

    const sdata_desc_t *it = gobj->gclass->attrs_table;
    while(it->name) {
        if(it->flag & SDF_REQUIRED) {
            const json_t *jn_value = json_object_get(hs, it->name);
            BOOL missing = FALSE;
            switch(it->type) {
                case DTP_STRING:
                    if(empty_string(json_string_value(jn_value))) {
                        missing = TRUE;
                    }
                    break;
                case DTP_LIST:
                case DTP_DICT:
                case DTP_JSON:
                    if(empty_json(jn_value)) {
                        missing = TRUE;
                    }
                    break;
                case DTP_POINTER:
                    if(!json_integer_value(jn_value)) {
                        missing = TRUE;
                    }
                    break;
                case DTP_BOOLEAN:
                case DTP_INTEGER:
                case DTP_REAL:
                    break;
            }
            if(missing) {
                if(!jn_required_attrs) {
                    jn_required_attrs = json_array();
                }
                json_array_append_new(jn_required_attrs, json_string(it->name));
            }
        }
        it++;
    }
    return jn_required_attrs;
}

/***************************************************************************
 *  Execute internal method
 ***************************************************************************/
PUBLIC json_t *gobj_local_method(
    hgobj gobj_,
    const char *lmethod,
    json_t *kw, // must be owned
    hgobj src
)
{
    gobj_t * gobj = gobj_;
    register const LMETHOD *lmt;

    if(!gobj || gobj->obflag & obflag_destroyed) {
        gobj_log_error(0, 0,
            "gobj",         "%s", __FILE__,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "hgobj NULL or DESTROYED",
            NULL
        );
        KW_DECREF(kw)
        return 0;
    }

    lmt = gobj->gclass->lmt;
    while(lmt && lmt->lname != 0) {
        /*
         *  Exact name, NOT a prefix. With strncasecmp() over the length of
         *  the TABLE entry, a table holding "do_it" and "do_it_result"
         *  answered both lookups with the first one: the second method was
         *  unreachable and its job silently ran the first one again.
         */
        if(strcasecmp(lmt->lname, lmethod)==0) {
            if(lmt->lm) {
                return (*lmt->lm)(gobj, lmethod, kw, src);
            }
        }
        lmt++;
    }

    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INTERNAL,
        "msg",          "%s", "internal method NOT EXIST",
        "full-name",    "%s", gobj_full_name(gobj),
        "lmethod",      "%s", lmethod,
        NULL
    );

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Execute gclass method "start" of the gobj
 ***************************************************************************/
PUBLIC int gobj_start(hgobj gobj_)
{
    gobj_t * gobj = gobj_;

    if(!gobj) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gobj NULL",
            NULL
        );
        return -1;
    }
    if(gobj->running) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_OPERATIONAL,
            "msg",          "%s", "GObj ALREADY RUNNING",
            NULL
        );
        return -1;
    }
    if(gobj->disabled) {
        gobj_log_warning(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_OPERATIONAL,
            "msg",          "%s", "GObj DISABLED",
            NULL
        );
        return -1;
    }

    /*
     *  Check required attributes.
     */
    json_t *jn_required_attrs = gobj_check_required_attrs(gobj);
    if(jn_required_attrs) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_OPERATIONAL,
            "msg",          "%s", "Cannot start without all required attributes",
            "attrs",        "%j", jn_required_attrs,
            NULL
        );
        JSON_DECREF(jn_required_attrs)
        return -1;
    }

    if(__trace_gobj_start_stop__(gobj)) {
        trace_machine("⏺ ⏺ start: %s",
            gobj_full_name(gobj)
        );
    }
//    if(__trace_gobj_monitor__(gobj)) {
//        monitor_gobj(MTOR_GOBJ_START, gobj);
//    }

    gobj->running = TRUE;

    int ret = 0;
    if(gobj->gclass->gmt->mt_start) {
        dispatch_frame_t frame;
        push_dispatch_frame(&frame, gobj, "mt_start", FRAME_METHOD);
        ret = gobj->gclass->gmt->mt_start(gobj);
        pop_dispatch_frame(&frame);
    }
    return ret;
}

/***************************************************************************
 *  Start all children of the gobj.
 ***************************************************************************/
PRIVATE int cb_start_child(hgobj child_, void *user_data, void *user_data2, void *user_data3)
{
    gobj_t *child = child_;
    if(child->gclass->gclass_flag & gcflag_manual_start) {
        return 0;
    }
    if(child->gobj_flag & gobj_flag_manual_start) {
        return 0;
    }
    if(!gobj_is_destroying(child) && !gobj_is_running(child) && !gobj_is_disabled(child)) {
        gobj_start(child);
    }
    return 0;
}
PUBLIC int gobj_start_children(hgobj gobj)
{
    if(!gobj) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gobj NULL",
            NULL
        );
        return -1;
    }

    return gobj_walk_gobj_children(gobj, WALK_FIRST2LAST, cb_start_child, 0, 0, 0);
}

/***************************************************************************
 *  Start a gobj in a walk of its tree, and say whether that destroyed it.
 *
 *  A gclass may end itself in its own mt_start (a volatile C_TASK whose
 *  first job fails) or mt_stop (a volatile C_PTY), and a walk of the tree
 *  must not go down into the children of a gobj that is gone. The frame
 *  says it; the gobj's memory, freed by then, cannot.
 ***************************************************************************/
PRIVATE BOOL start_destroys_it(gobj_t *gobj)
{
    dispatch_frame_t frame;
    push_dispatch_frame(&frame, gobj, "gobj_start", FRAME_WATCH);
    gobj_start(gobj);
    pop_dispatch_frame(&frame);
    return frame.destroyed;
}

/***************************************************************************
 *  Stop a gobj in a walk of its tree, and say whether that destroyed it.
 ***************************************************************************/
PRIVATE BOOL stop_destroys_it(gobj_t *gobj)
{
    dispatch_frame_t frame;
    push_dispatch_frame(&frame, gobj, "gobj_stop", FRAME_WATCH);
    gobj_stop(gobj);
    pop_dispatch_frame(&frame);
    return frame.destroyed;
}

/***************************************************************************
 *  Start this gobj and all children tree of the gobj.
 ***************************************************************************/
PRIVATE int cb_start_child_tree(hgobj child_, void *user_data, void *user_data2, void *user_data3)
{
    gobj_t *child = child_;
    if(child->gclass->gclass_flag & gcflag_manual_start) {
        return 1;
    }
    if(child->gobj_flag & gobj_flag_manual_start) {
        return 1;
    }
    if(gobj_is_disabled(child)) {
        return 1;
    }
    if(!gobj_is_running(child)) {
        if(start_destroys_it(child)) {
            return 1;   // gone: no children of it to walk
        }
    }
    return 0;
}
PUBLIC int gobj_start_tree(hgobj gobj_)
{
    gobj_t * gobj = gobj_;
    if(!gobj) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gobj NULL",
            NULL
        );
        return -1;
    }
    if(__trace_gobj_start_stop__(gobj)) {
        trace_machine("⏺ ⏺ ⏺ ⏺ start_tree: %s",
            gobj_full_name(gobj)
        );
    }

    if((gobj->gclass->gclass_flag & gcflag_manual_start)) {
        return 0;
    } else if(gobj->gobj_flag & gobj_flag_manual_start) {
        return 0;
    } else if(gobj->disabled) {
        return 0;
    } else {
        if(!gobj->running) {
            if(start_destroys_it(gobj)) {
                return 0;   // gone: no children of it to walk
            }
        }
    }
    return gobj_walk_gobj_children_tree(gobj, WALK_TOP2BOTTOM, cb_start_child_tree, 0, 0, 0);
}

/***************************************************************************
 *  Execute gclass method "stop" of the gobj
 ***************************************************************************/
PUBLIC int gobj_stop(hgobj gobj_)
{
    gobj_t * gobj = gobj_;

    if(!gobj) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gobj NULL",
            NULL
        );
        return -1;
    }
    if(gobj->obflag & obflag_destroying) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "hgobj destroying",
            NULL
        );
        return -1;
    }
    if(!gobj->running) {
        if(!gobj_is_shutdowning()) {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_OPERATIONAL,
                "msg",          "%s", "GObj NOT RUNNING",
                NULL
            );
        }
        return -1;
    }
    if(gobj->playing) {
        // It's auto-stopping but display error (magic but warn!).
        gobj_log_warning(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_OPERATIONAL,
            "msg",          "%s", "GObj stopping without previous pause",
            "gobj_",        "%s", gobj_full_name(gobj),
            NULL
        );
        dispatch_frame_t frame;
        push_dispatch_frame(&frame, gobj, "gobj_pause", FRAME_WATCH);
        gobj_pause(gobj);
        pop_dispatch_frame(&frame);
        if(frame.destroyed) {
            return 0;   // its pause ended it: nothing left to stop
        }
    }

    if(__trace_gobj_start_stop__(gobj)) {
        trace_machine("⏹ ⏹ stop: %s",
            gobj_full_name(gobj)
        );
    }
//    if(__trace_gobj_monitor__(gobj)) {
//        monitor_gobj(MTOR_GOBJ_STOP, gobj);
//    }

    gobj->running = FALSE;

    int ret = 0;
    if(gobj->gclass->gmt->mt_stop) {
        dispatch_frame_t frame;
        push_dispatch_frame(&frame, gobj, "mt_stop", FRAME_METHOD);
        ret = gobj->gclass->gmt->mt_stop(gobj);
        pop_dispatch_frame(&frame);
    }

    return ret;
}

/***************************************************************************
 *  Stop all children of the gobj.
 ***************************************************************************/
PRIVATE int cb_stop_child(hgobj child, void *user_data, void *user_data2, void *user_data3)
{
    if(gobj_is_running(child)) {
        if(stop_destroys_it(child)) {
            return 1;   // gone: no children of it to walk
        }
    }
    return 0;
}
PUBLIC int gobj_stop_children(hgobj gobj_)
{
    gobj_t *gobj = gobj_;
    if(!gobj) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gobj NULL",
            NULL
        );
        return -1;
    }
    if(gobj->obflag & obflag_destroying) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "hgobj destroying",
            NULL
        );
        return -1;
    }
    return gobj_walk_gobj_children(gobj, WALK_FIRST2LAST, cb_stop_child, 0, 0, 0);
}

/***************************************************************************
 *  Stop this gobj and all children tree of the gobj.
 ***************************************************************************/
PUBLIC int gobj_stop_tree(hgobj gobj_)
{
    gobj_t *gobj = gobj_;
    if(!gobj) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gobj NULL",
            NULL
        );
        return -1;
    }
    if(gobj->obflag & obflag_destroying) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "hgobj destroying",
            NULL
        );
        return -1;
    }
    if(__trace_gobj_start_stop__(gobj)) {
        trace_machine("⏹ ⏹ ⏹ ⏹ stop_tree: %s",
            gobj_full_name(gobj)
        );
    }

    if(gobj_is_running(gobj)) {
        if(stop_destroys_it(gobj)) {
            return 0;   // gone: no children of it to walk
        }
    }
    return gobj_walk_gobj_children_tree(gobj, WALK_TOP2BOTTOM, cb_stop_child, 0, 0, 0);
}

/***************************************************************************
 *  Execute gclass method "play" of the gobj
 ***************************************************************************/
PUBLIC int gobj_play(hgobj gobj_)
{
    gobj_t * gobj = gobj_;

    if(!gobj) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gobj NULL",
            NULL
        );
        return -1;
    }
    if(gobj->obflag & obflag_destroying) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "hgobj destroying",
            NULL
        );
        return -1;
    }
    if(gobj->playing) {
        gobj_log_warning(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_OPERATIONAL,
            "msg",          "%s", "GObj ALREADY PLAYING",
            NULL
        );
        return -1;
    }
    if(gobj->disabled) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_OPERATIONAL,
            "msg",          "%s", "GObj DISABLED",
            NULL
        );
        return -1;
    }
    if(!gobj_is_running(gobj)) {
        if(!(gobj->gclass->gclass_flag & gcflag_required_start_to_play)) {
            // Default: It's auto-starting but display error (magic but warn!).
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_OPERATIONAL,
                "msg",          "%s", "GObj playing without previous start",
                NULL
            );
            if(start_destroys_it(gobj)) {
                return -1;  // its start ended it: nothing left to play
            }
            if(!gobj->running) {
                return -1;  // Error already logged: start refused, or stopped by its own mt_start
            }
        } else {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_OPERATIONAL,
                "msg",          "%s", "Cannot play, start not done",
                NULL
            );
            return -1;
        }
    }

    if(__trace_gobj_start_stop__(gobj)) {
        if(!is_machine_not_tracing(gobj, 0)) {
            trace_machine("⏯ ⏯ play: %s",
                gobj_full_name(gobj)
            );
        }
    }
//    if(__trace_gobj_monitor__(gobj)) {
//        monitor_gobj(MTOR_GOBJ_PLAY, gobj);
//    }
    gobj->playing = TRUE;

    if(gobj->gclass->gmt->mt_play) {
        dispatch_frame_t frame;
        push_dispatch_frame(&frame, gobj, "mt_play", FRAME_METHOD);
        int ret = gobj->gclass->gmt->mt_play(gobj);
        pop_dispatch_frame(&frame);
        if(frame.destroyed) {
            return -1;  // its play ended it: nothing is playing
        }
        if(ret < 0) {
            gobj->playing = FALSE;
        }
        return ret;
    } else {
        return 0;
    }
}

/***************************************************************************
 *  Execute gclass method "pause" of the gobj
 ***************************************************************************/
PUBLIC int gobj_pause(hgobj gobj_)
{
    gobj_t * gobj = gobj_;

    if(!gobj) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gobj NULL",
            NULL
        );
        return -1;
    }
    if(gobj->obflag & obflag_destroying) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "hgobj destroying",
            NULL
        );
        return -1;
    }
    if(!gobj->playing) {
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_OPERATIONAL,
            "msg",          "%s", "GObj NOT PLAYING",
            NULL
        );
        return -1;
    }

    if(__trace_gobj_start_stop__(gobj)) {
        if(!is_machine_not_tracing(gobj, 0)) {
            trace_machine("⏸ ⏸ pause: %s",
                gobj_full_name(gobj)
            );
        }
    }
//    if(__trace_gobj_monitor__(gobj)) {
//        monitor_gobj(MTOR_GOBJ_PAUSE, gobj);
//    }
    gobj->playing = FALSE;

    if(gobj->gclass->gmt->mt_pause) {
        dispatch_frame_t frame;
        push_dispatch_frame(&frame, gobj, "mt_pause", FRAME_METHOD);
        int ret = gobj->gclass->gmt->mt_pause(gobj);
        pop_dispatch_frame(&frame);
        return ret;
    } else {
        return 0;
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE gobj_t * _deep_bottom_gobj(gobj_t *gobj)
{
    if(gobj->bottom_gobj) {
        return _deep_bottom_gobj(gobj->bottom_gobj);
    } else {
        return gobj;
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int gobj_disable(hgobj gobj_)
{
    gobj_t * gobj = gobj_;

    if(!gobj) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gobj NULL",
            NULL
        );
        return -1;
    }
    if(gobj->disabled) {
        gobj_log_info(0, LOG_OPT_TRACE_STACK,
            "msgset",       "%s", MSGSET_OPERATIONAL,
            "msg",          "%s", "GObj ALREADY disabled",
            NULL
        );
        return -1;
    }
    gobj->disabled = TRUE;
    if(gobj->gclass->gmt->mt_disable) {
        return gobj->gclass->gmt->mt_disable(gobj);
    } else {
        return gobj_stop_tree(gobj);
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int gobj_enable(hgobj gobj_)
{
    gobj_t * gobj = gobj_;

    if(!gobj) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gobj NULL",
            NULL
        );
        return -1;
    }
    if(!gobj->disabled) {
        gobj_log_info(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_OPERATIONAL,
            "msg",          "%s", "GObj NOT disabled",
            NULL
        );
        return -1;
    }
    gobj->disabled = FALSE;
    if(gobj->gclass->gmt->mt_enable) {
        return gobj->gclass->gmt->mt_enable(gobj);
    } else {
        return gobj_start_tree(gobj);
    }
}

/***************************************************************************
 *  Execute a command of gclass command table
 ***************************************************************************/
PUBLIC json_t *gobj_command( // With AUTHZ
    hgobj gobj_,
    const char *command,
    json_t *kw,
    hgobj src
)
{
    gobj_t *gobj = gobj_;
    if(!gobj || gobj->obflag & (obflag_destroyed|obflag_destroying)) {
        gobj_log_error(NULL, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "hgobj NULL or DESTROYED",
            NULL
        );
        KW_DECREF(kw)
        return 0;
    }

    /*-----------------------------------------------*
     *  Trace
     *-----------------------------------------------*/
    BOOL tracea = is_commands_tracing(gobj) ||
        (is_machine_tracing(gobj, 0) && !is_machine_not_tracing(src, 0));
    if(tracea) {
        /*
         *  The SDF_SECRET parameters of the command are shown masked
         */
        char *command_shown = command_mask_secret_line(gobj, command);
        trace_machine("🌀🌀 mach(%s%s), cmd: %s%s%s, src: %s",
            (!gobj->running)?"!!":"",
            gobj_short_name(gobj),
            On_Yellow BIWhite,
            command_shown,
            Color_Off,
            gobj_short_name(src)
        );
        GBMEM_FREE(command_shown)
        if(gobj_trace_level(gobj) & (TRACE_EV_KW)) {
            json_t *kw_shown = command_mask_secret_kw(gobj, command, kw);
            gobj_trace_json(gobj, kw_shown, "command kw");
            JSON_DECREF(kw_shown)
        }
    }

    /*-----------------------------------------------*
     *  The local mt_command_parser has preference
     *-----------------------------------------------*/
    if(gobj->gclass->gmt->mt_command_parser) {
        if(__audit_command_cb__) {
            __audit_command_cb__(command, kw, __audit_command_user_data__);
        }
        return gobj->gclass->gmt->mt_command_parser(gobj, command, kw, src);
    }

    /*------------------------------------------*
     *      Use the global command parser
     *------------------------------------------*/
    if(__audit_command_cb__) {
        __audit_command_cb__(command, kw, __audit_command_user_data__);
    }
    if(__global_command_parser_fn__) {
        return __global_command_parser_fn__(gobj, command, kw, src);
    } else {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "global command parser function not available",
            NULL
        );
        json_t *kw_response = build_command_response(
            gobj,
            -1,     // result
            json_sprintf("%s: global command parser function not available",
                gobj_short_name(gobj)
            ),   // jn_comment
            0,      // jn_schema
            0       // jn_data
        );
        KW_DECREF(kw)
        return kw_response;
    }
}

/***************************************************************************
 *  Audit commands
 *  Only one can audit. New calls will overwrite audit_command_cb.
 ***************************************************************************/
PUBLIC int gobj_audit_commands(
    int (*audit_command_cb)(const char *command, json_t *kw, void *user_data),
    void *user_data
){
    __audit_command_cb__ = audit_command_cb;
    __audit_command_user_data__ = user_data;
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *gobj_stats(hgobj gobj_, const char *stats, json_t *kw, hgobj src)
{
     gobj_t * gobj = gobj_;

    if(!gobj || gobj->obflag & (obflag_destroyed|obflag_destroying)) {
        gobj_log_error(NULL, LOG_OPT_TRACE_STACK,
            "gobj",         "%s", __FILE__,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "hgobj NULL or DESTROYED",
            NULL
        );
        KW_DECREF(kw)
        return 0;
    }

    /*-----------------------------------------------*
     *  Trace
     *-----------------------------------------------*/
    BOOL tracea = is_machine_tracing(gobj, 0) && !is_machine_not_tracing(src, 0);
    if(tracea) {
        trace_machine("🗳🗳 mach(%s%s), stats: %s, src: %s",
            (!gobj->running)?"!!":"",
            gobj_short_name(gobj),
            stats,
            gobj_short_name(src)
        );
        if(gobj_trace_level(gobj) & (TRACE_EV_KW)) {
            gobj_trace_json_masked(gobj, kw, "stats kw");
        }
    }

    /*--------------------------------------*
     *  The local mt_stats has preference
     *--------------------------------------*/
    if(gobj->gclass->gmt->mt_stats) {
        return gobj->gclass->gmt->mt_stats(gobj, stats, kw, src);
    }

    /*-----------------------------------------------*
     *  Then use the global stats parser
     *-----------------------------------------------*/
    if(__global_stats_parser_fn__) {
        return __global_stats_parser_fn__(gobj, stats, kw, src);
    } else {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "stats parser not available",
            NULL
        );
        json_t *kw_response = build_stats_response(
            gobj,
            -1,     // result
            json_sprintf("%s, stats parser not available",
                gobj_short_name(gobj)
            ),   // jn_comment
            0,      // jn_schema
            0       // jn_data
        );
        KW_DECREF(kw)
        return kw_response;
    }
}

/***************************************************************************
 *  Set manually the bottom gobj
 *  return previous bottom_gobj MT (mt_set_bottom_gobj)
 ***************************************************************************/
PUBLIC hgobj gobj_set_bottom_gobj(hgobj gobj_, hgobj bottom_gobj)
{
    gobj_t *gobj = gobj_;
    if(!gobj) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gobj NULL",
            NULL
        );
        return 0;
    }

    if(__deep_trace__) { // too much traces, limit to deep trace
        trace_machine("🔽 set_bottom_gobj('%s') = '%s', prev '%s'",
            gobj_short_name(gobj),
            bottom_gobj?gobj_short_name(bottom_gobj):"",
            gobj->bottom_gobj?gobj_short_name(gobj->bottom_gobj):""
        );
    }

    hgobj previous_bottom_gobj = 0;

    if(gobj->bottom_gobj) {
        /*
         *  En los gobj con manual start ellos suelen poner su bottom gobj.
         *  No lo consideramos un error.
         *  Ej: emailsender -> curl
         *      y luego va e intenta poner emailsender -> IOGate
         *      porque está definido con tree, y no tiene en cuenta la creación de un bottom interno.
         *
         */
        if(bottom_gobj) {
            gobj_log_warning(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "bottom_gobj already set",
                "prev_gobj",    "%s", gobj_full_name(gobj->bottom_gobj),
                "new_gobj",     "%s", gobj_full_name(bottom_gobj),
                NULL
            );
        }
        previous_bottom_gobj = gobj->bottom_gobj;
    }

    // anyway set -> YES! -> the new set has preference. New 27-Jan-2017
    gobj->bottom_gobj = bottom_gobj;

    if(gobj->gclass->gmt->mt_set_bottom_gobj) {
        gobj->gclass->gmt->mt_set_bottom_gobj(gobj, bottom_gobj, previous_bottom_gobj);
    }

    return previous_bottom_gobj;
}

/***************************************************************************
 *  Return the last bottom gobj of gobj tree.
 *  Useful when there is a stack of gobjs acting as a unit.
 *  Filled by gobj_create_tree0() function.
 ***************************************************************************/
PUBLIC hgobj gobj_last_bottom_gobj(hgobj gobj_)
{
    gobj_t * gobj = gobj_;

    if(gobj->bottom_gobj) {
        return _deep_bottom_gobj(gobj->bottom_gobj);
    } else {
        return 0;
    }
}

/***************************************************************************
 *  Return the next bottom gobj of the gobj.
 *  See gobj_last_bottom_gobj()
 ***************************************************************************/
PUBLIC hgobj gobj_bottom_gobj(hgobj gobj_)
{
    gobj_t *gobj = gobj_;
    if (!gobj) {
        return 0;
    }
    return gobj->bottom_gobj;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC hgobj gobj_default_service(void)
{
    return __default_service__;
}

/***************************************************************************
 *  service is case-insensitive, convert to lower to compare
 ***************************************************************************/
PUBLIC hgobj gobj_find_service(const char *service, BOOL verbose)
{
    if(empty_string(service)) {
        if(verbose) {
            gobj_log_error(0, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "service EMPTY",
                NULL
            );
        }
        return NULL;
    }

    if(strcasecmp(service, "__default_service__")==0) {
        return __default_service__;
    }
    if(strcasecmp(service, "__yuno__")==0 || strcasecmp(service, "__root__")==0) {
        return gobj_yuno();
    }

    char service_name[GOBJ_NAME_MAX+1];
    snprintf(service_name, sizeof(service_name), "%s", service);
    strntolower(service_name, sizeof(service_name));

    json_t *o = json_object_get(__jn_services__, service_name);
    if(!o) {
        if(verbose) {
            gobj_log_error(0, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "service NOT FOUND",
                "service",      "%s", service,
                NULL
            );
            gobj_trace_json(0, __jn_services__, "service NOT FOUND");

            json_t *jn_services = gobj_services();
            gobj_trace_json(0, jn_services, "service NOT FOUND");
            json_decref(jn_services);
        }
        return NULL;
    }

    return (hgobj)(size_t)json_integer_value(o);
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC hgobj gobj_find_service_by_gclass(const char *gclass_name, BOOL verbose) // OLD gobj_find_gclass_service
{
    const char *key; json_t *jn_service;
    json_object_foreach(__jn_services__, key, jn_service) {
        gobj_t *gobj = (gobj_t *)(uintptr_t)json_integer_value(jn_service);
        const char *gclass_name_ = gobj_gclass_name(gobj);
        if(strcmp(gclass_name, gclass_name_)==0) {
            return gobj;
        }
    }

    if(verbose) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "service NOT FOUND",
            "gclass",       "%s", gclass_name,
            NULL
        );
        json_t *jn_services = gobj_services();
        gobj_trace_json(0, jn_services, "service NOT FOUND");
        json_decref(jn_services);
    }
    return NULL;
}

/***************************************************************************
 *  Return nearest (parent) top service (service or __yuno__) gobj
 ***************************************************************************/
PUBLIC hgobj gobj_nearest_top_service(hgobj gobj_)
{
    gobj_t *gobj = gobj_;

    if(!gobj || gobj->obflag & obflag_destroyed) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "hgobj NULL or DESTROYED",
            NULL
        );
        return 0;
    }
    gobj = gobj->parent;
    while(gobj) {
        if(gobj->gobj_flag & (gobj_flag_service|gobj_flag_top_service|gobj_flag_yuno)) {
            break;
        }
        gobj = gobj->parent;
    }
    return gobj;
}

/***************************************************************************
 *  Find a gobj by path
 ***************************************************************************/
PUBLIC hgobj gobj_find_gobj(const char *path)
{
    if(empty_string(path)) {
        return 0;
    }
    /*
     *  WARNING code repeated
     */
    if(strcasecmp(path, "__default_service__")==0) {
        return __default_service__;
    }
    if(strcasecmp(path, "__yuno__")==0 || strcasecmp(path, "__root__")==0) {
        return __yuno__;
    }

    return gobj_search_path(__yuno__, path);
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC hgobj gobj_first_child(hgobj gobj_)
{
    gobj_t * gobj = gobj_;
    if(!gobj) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gobj NULL",
            NULL
        );
        return 0;
    }

    return dl_first(&gobj->dl_children);
}

/***************************************************************************
 *  Return last child, last to `child`
 ***************************************************************************/
PUBLIC hgobj gobj_last_child(hgobj gobj_)
{
    gobj_t * gobj = gobj_;
    if(!gobj) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gobj NULL",
            NULL
        );
        return 0;
    }
    return dl_last(&gobj->dl_children);
}


/***************************************************************************
 *  Return next child, next to `child`
 ***************************************************************************/
PUBLIC hgobj gobj_next_child(hgobj child)
{
    gobj_t * gobj = child;
    if(!gobj) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gobj NULL",
            NULL
        );
        return 0;
    }
    return dl_next(gobj);
}

/***************************************************************************
 *  Return prev child, prev to `child`
 ***************************************************************************/
PUBLIC hgobj gobj_prev_child(hgobj child)
{
    gobj_t * gobj = child;
    if(!gobj) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gobj NULL",
            NULL
        );
        return 0;
    }
    return dl_prev(gobj);
}

/***************************************************************************
 *  Return the child of gobj by name.
 *  The first found is returned.
 ***************************************************************************/
PUBLIC hgobj gobj_child_by_name(hgobj gobj_, const char *name)
{
    gobj_t * gobj = gobj_;
    if(!gobj) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gobj NULL",
            NULL
        );
        return 0;
    }
    if(empty_string(name)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "name NULL",
            NULL
        );
        return 0;
    }

    gobj_t *child = dl_first(&gobj->dl_children);
    while(child) {
        if(!(child->obflag & (obflag_destroyed|obflag_destroying))) {
            const char *name_ = gobj_name(child);
            if(name_ && strcmp(name_, name)==0) {
                return child;
            }
        }
        /*
         *  Next
         */
        child = dl_next(child);
    }
    return 0;
}

/***************************************************************************
 *  Return the child of gobj in the `index` position. (relative to 1)
 ***************************************************************************/
PUBLIC hgobj gobj_child_by_index(hgobj gobj_, size_t idx) // relative to 1
{
    gobj_t * gobj = gobj_;
    if(!gobj) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gobj NULL",
            NULL
        );
        return 0;
    }

    size_t idx_ = 0;
    gobj_t *child = dl_first(&gobj->dl_children);
    while(child) {
        idx_++;    // relative to 1
        if(idx_ == idx) {
            return child;
        }

        /*
         *  Next
         */
        child = dl_next(child);
    }

    return 0; /* not found */
}

/***************************************************************************
 *  Return the size of children of gobj
 ***************************************************************************/
PUBLIC size_t gobj_child_size(hgobj gobj_)
{
    gobj_t * gobj = gobj_;

    return dl_size(&gobj->dl_children);
}

/***************************************************************************
 *  Return the size of matched children of gobj
 ***************************************************************************/
PUBLIC size_t gobj_child_size2(
    hgobj gobj_,
    json_t *jn_filter // owned
)
{
    gobj_t * gobj = gobj_;
    size_t count = 0;
    gobj_t *child = gobj_first_child(gobj);

    while(child) {
        if(gobj_match_gobj(child, json_incref(jn_filter))) {
            count++;
        }
        child = gobj_next_child(child);
    }
    JSON_DECREF(jn_filter)
    return count;
}

/***************************************************************************
 *  Whether a filter may hold `key`: a key that is not in a dict is not
 *  read (kw_get_str() answers 0 for it, with no log); a filter that is not
 *  a dict is read for every key, as kw_get_str() reads it
 ***************************************************************************/
PRIVATE BOOL filter_may_hold(json_t *jn_filter, const char *key)
{
    if(!json_is_object(jn_filter)) {
        return TRUE;
    }
    return json_object_get(jn_filter, key)? TRUE : FALSE;
}

/***************************************************************************
 *  Match child.
 ***************************************************************************/
PUBLIC BOOL gobj_match_gobj(
    hgobj gobj_,
    json_t *jn_filter // owned
)
{
    gobj_t *gobj = gobj_;

    /*
     *  The naming keys are answered here and skipped by the attribute loop
     *  (the filter is not copied): a key is skipped when a string was read
     *  for it, or it is __disabled__.
     */
    const char *__inherited_gclass_name__ =
        !filter_may_hold(jn_filter, "__inherited_gclass_name__")? 0 :
        kw_get_str(gobj, jn_filter, "__inherited_gclass_name__", 0, 0);
    const char * __gclass_name__ = !filter_may_hold(jn_filter, "__gclass_name__")? 0 :
        kw_get_str(gobj, jn_filter, "__gclass_name__", 0, 0);
    const char * __state__ = !filter_may_hold(jn_filter, "__state__")? 0 :
        kw_get_str(gobj, jn_filter, "__state__", 0, 0);
    const char *__gobj_name__ = !filter_may_hold(jn_filter, "__gobj_name__")? 0 :
        kw_get_str(gobj, jn_filter, "__gobj_name__", 0, 0);
    const char *__prefix_gobj_name__ = !filter_may_hold(jn_filter, "__prefix_gobj_name__")? 0 :
        kw_get_str(gobj, jn_filter, "__prefix_gobj_name__", 0, 0);

    if(__inherited_gclass_name__) {
        if(!gobj_typeof_inherited_gclass(gobj, __inherited_gclass_name__)) {
            JSON_DECREF(jn_filter)
            return FALSE;
        }
    }

    if(__gclass_name__) {
        if(!gobj_typeof_gclass(gobj, __gclass_name__)) {
            JSON_DECREF(jn_filter)
            return FALSE;
        }
    }
    if(__state__) {
        if(strcasecmp(__state__, gobj_current_state(gobj))!=0) {
            JSON_DECREF(jn_filter)
            return FALSE;
        }
    }

    BOOL has_disabled = filter_may_hold(jn_filter, "__disabled__") &&
        kw_has_key(jn_filter, "__disabled__");
    if(has_disabled) {
        BOOL disabled = kw_get_bool(gobj, jn_filter, "__disabled__", 0, 0);
        if(disabled && !gobj_is_disabled(gobj)) {
            JSON_DECREF(jn_filter)
            return FALSE;
        }
        if(!disabled && gobj_is_disabled(gobj)) {
            JSON_DECREF(jn_filter)
            return FALSE;
        }
    }

    if(__gobj_name__) {
        const char *child_name = gobj_name(gobj);
        if(strcmp(__gobj_name__, child_name)!=0) {
            JSON_DECREF(jn_filter)
            return FALSE;
        }
    }

    if(__prefix_gobj_name__) {
        const char *child_name = gobj_name(gobj);
        if(strncmp(__prefix_gobj_name__, child_name, strlen(__prefix_gobj_name__))!=0) {
            JSON_DECREF(jn_filter)
            return FALSE;
        }
    }

    const char *key;
    json_t *jn_value;

    BOOL matched = TRUE;
    json_object_foreach(jn_filter, key, jn_value) {
        if((__inherited_gclass_name__ && strcmp(key, "__inherited_gclass_name__")==0) ||
            (__gclass_name__ && strcmp(key, "__gclass_name__")==0) ||
            (__state__ && strcmp(key, "__state__")==0) ||
            (has_disabled && strcmp(key, "__disabled__")==0) ||
            (__gobj_name__ && strcmp(key, "__gobj_name__")==0) ||
            (__prefix_gobj_name__ && strcmp(key, "__prefix_gobj_name__")==0)
        ) {
            continue;
        }
        json_t *hs = gobj_hsdata2(gobj, key, NULL);
        if(hs) {
            json_t *jn_var1 = json_object_get(hs, key);
            int cmp = cmp_two_simple_json(jn_var1, jn_value);
            if(cmp!=0) {
                matched = FALSE;
                break;
            }
        }
    }

    JSON_DECREF(jn_filter)
    return matched;
}

/***************************************************************************
 *  Returns the first matched child.
 ***************************************************************************/
PUBLIC hgobj gobj_find_child(
    hgobj gobj,
    json_t *jn_filter  // owned
)
{
    if(!gobj) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gobj NULL",
            NULL
        );
        JSON_DECREF(jn_filter)
        return 0;
    }

    gobj_t *child = gobj_first_child(gobj);

    while(child) {
        if(gobj_match_gobj(child, json_incref(jn_filter))) {
            JSON_DECREF(jn_filter)
            return child;
        }
        child = gobj_next_child(child);
    }

    JSON_DECREF(jn_filter)
    return 0;
}

/***************************************************************************
 *  Callback building an iter
 ***************************************************************************/
PRIVATE int cb_match_children(
    hgobj child_,
    void *user_data,
    void *user_data2,
    void *user_data3
)
{
    gobj_t *child = child_;
    json_t *dl_list = user_data;
    json_t *jn_filter = user_data2;

    if(gobj_match_gobj(child, json_incref(jn_filter))) {
        child->__refs__++;
        json_array_append_new(dl_list, json_integer((json_int_t)(uintptr_t)child));
    }
    return 0;
}

/***************************************************************************
 *  Returns an iter (json list of hgobj) with all matched children.
 *  Check ONLY first level of children.
 *
 *  WARNING the returned list must be free with gobj_free_iter(json_t *iter)
 ***************************************************************************/
PUBLIC json_t *gobj_match_children(
    hgobj gobj,
    json_t *jn_filter   // owned
)
{
    if(!gobj) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gobj NULL",
            NULL
        );
        JSON_DECREF(jn_filter);
        return 0;
    }

    json_t *iter = json_array();

    gobj_walk_gobj_children(
        gobj,
        WALK_FIRST2LAST,
        cb_match_children,
        iter,
        jn_filter,
        0
    );
    JSON_DECREF(jn_filter)
    return iter;
}

/***************************************************************************
 *  Returns an iter (json list of hgobj) with all matched children.
 *  Check deep levels of children
 *  Check in the full tree of children.
 *
 *  WARNING the returned list must be free with gobj_free_iter(json_t *iter)
 ***************************************************************************/
PUBLIC json_t *gobj_match_children_tree(
    hgobj gobj,
    json_t *jn_filter   // owned
)
{
    if(!gobj) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gobj NULL",
            NULL
        );
        JSON_DECREF(jn_filter);
        return 0;
    }
    json_t *iter = json_array();

    gobj_walk_gobj_children_tree(
        gobj,
        WALK_TOP2BOTTOM,
        cb_match_children,
        iter,
        jn_filter,
        0
    );
    JSON_DECREF(jn_filter)
    return iter;
}

/***************************************************************************
 *  Free an iter (list of hgobj)
 ***************************************************************************/
PUBLIC int gobj_free_iter(json_t *iter)
{
    int idx; json_t *jn_gobj;
    json_array_foreach(iter, idx, jn_gobj) {
        gobj_t *gobj = (gobj_t *)(uintptr_t)json_integer_value(jn_gobj);
        if(!gobj) {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "gobj NULL",
                NULL
            );
            continue;
        }
        if(gobj->__refs__ <= 0) {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "iter gobj with refs <= 0",
                "refs",         "%d", gobj->__refs__,
                NULL
            );
            continue;
        }
        gobj->__refs__ --;
    }

    JSON_DECREF(iter)

    return 0;
}

/***************************************************************************
 *  Return the object searched by path.
 *  The separator of tree's gobj must be '`'
 *  The path can begin with the name of `gobj_`: it is only that, the gobj is
 *  itself (up to 7.44.5 it was not found).
 ***************************************************************************/
PUBLIC hgobj gobj_search_path(hgobj gobj_, const char *path_)
{
    gobj_t *gobj = gobj_;
    // TODO check, new function implementation
    char delimiter[2] = {'`',0};
    if(empty_string(path_) || !gobj) {
        return 0;
    }
    char *path = gbmem_strdup(path_);

    int list_size = 0;
    const char **ss = split2(path, delimiter, &list_size);

    hgobj found = 0;
    const char *key = 0;
    for(int i=0; i<list_size; i++) {
        key = *(ss + i);

        const char *gclass_name_ = 0;
        char *gobj_name_ = (char *)strchr(key, '^'); // writable: key is a split2() private copy
        if(gobj_name_) {
            gclass_name_ = key;
            *gobj_name_ = 0;
            gobj_name_++;
        } else {
            gobj_name_ = (char *)key;
        }

        if(i == 0 && strcmp(gobj_name_, gobj_name(gobj))==0 &&
                (!gclass_name_ || strcmp(gclass_name_, gobj_gclass_name(gobj))==0)) {
            found = gobj;
            continue;
        }

        json_t *jn_filter = json_pack("{s:s}",
            "__gobj_name__", gobj_name_
        );
        if(gclass_name_) {
            json_object_set_new(jn_filter, "__gclass_name__", json_string(gclass_name_));
        }

        found = gobj_find_child(
            gobj,
            jn_filter
        );
        if(!found) {
            break;
        }
        gobj = found;
    }

    split_free2(ss);
    GBMEM_FREE(path)
    return found;
}

/***************************************************************************
 *  Walk the children of a gobj: the ones it has when the walk begins. The
 *  callback may destroy the child it is given and any other (see
 *  walk_watch_t).
 ***************************************************************************/
PUBLIC int gobj_walk_gobj_children(
    hgobj gobj_,
    walk_type_t walk_type,
    cb_walking_t cb_walking,
    void *user_data,
    void *user_data2,
    void *user_data3
) {
    gobj_t *gobj = gobj_;
    if(gobj_is_destroying(gobj)) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gobj NULL or destroying",
            NULL
        );
        return 0;
    }

    return rc_walk_by_list(
        &gobj->dl_children, walk_type, cb_walking, user_data, user_data2, user_data3
    );
}

/***************************************************************************
 *  Walk the tree of the children of a gobj. Each list of children is
 *  walked as gobj_walk_gobj_children() walks it.
 ***************************************************************************/
PUBLIC int gobj_walk_gobj_children_tree(
    hgobj gobj_,
    walk_type_t walk_type,
    cb_walking_t cb_walking,
    void *user_data,
    void *user_data2,
    void *user_data3
) {
    gobj_t *gobj = gobj_;
    if(!gobj) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gobj NULL",
            NULL
        );
        return 0;
    }

    return rc_walk_by_tree(
        &gobj->dl_children, walk_type, cb_walking, user_data, user_data2, user_data3
    );
}

/***************************************************************
 *  Walk a list of children, from `child`, with a watch that the
 *  caller began.
 ***************************************************************/
PRIVATE int walk_list_watched(
    walk_watch_t *watch,
    gobj_t *child,
    walk_type_t walk_type,
    cb_walking_t cb_walking,
    void *user_data,
    void *user_data2,
    void *user_data3
) {
    BOOL backwards = (walk_type & WALK_LAST2FIRST)? TRUE : FALSE;
    while(child) {
        walk_watch_step(watch, child, backwards);

        int ret = (cb_walking)(child, user_data, user_data2, user_data3);

        child = walk_watch_next(watch);
        if(ret < 0) {
            return ret;
        }
    }
    return 0;
}

/***************************************************************
 *  Walking
 ***************************************************************/
PRIVATE int rc_walk_by_list(
    dl_list_t *iter,
    walk_type_t walk_type,
    cb_walking_t cb_walking,
    void *user_data,
    void *user_data2,
    void *user_data3
) {
    gobj_t *child;
    if(walk_type & WALK_LAST2FIRST) {
        child = dl_last(iter);
    } else {
        child = dl_first(iter);
    }
    if(!child) {
        return 0;
    }

    walk_watch_t watch;
    walk_watch_begin(&watch, child->parent, (walk_type & WALK_LAST2FIRST)? TRUE : FALSE);
    int ret = walk_list_watched(&watch, child, walk_type, cb_walking, user_data, user_data2, user_data3);
    walk_watch_end(&watch);

    return ret;
}

/***************************************************************
 *  Walking
 *  If cb_walking return negative, the iter will stop.
 *  Valid options:
 *      WALK_BYLEVEL:
 *          WALK_FIRST2LAST
 *          or
 *          WALK_LAST2FIRST
 ***************************************************************/
PRIVATE int rc_walk_by_level(
    dl_list_t *iter,
    walk_type_t walk_type,
    cb_walking_t cb_walking,
    void *user_data,
    void *user_data2,
    void *user_data3
) {
    gobj_t *child = (walk_type & WALK_LAST2FIRST)? dl_last(iter) : dl_first(iter);
    if(!child) {
        return 0;
    }
    BOOL backwards = (walk_type & WALK_LAST2FIRST)? TRUE : FALSE;

    /*
     *  First my children. The walk of them may end the gobj whose children
     *  they are, and `iter` with it: one watch for both loops.
     */
    walk_watch_t watch;
    walk_watch_begin(&watch, child->parent, backwards);
    int ret = walk_list_watched(&watch, child, walk_type, cb_walking, user_data, user_data2, user_data3);
    if(ret < 0 || watch.owner.destroyed) {
        walk_watch_end(&watch);
        return ret;
    }

    /*
     *  Now child's children
     */
    child = walk_watch_first(&watch, iter, backwards);
    while(child) {
        if(!dl_first(&child->dl_children)) {
            /*
             *  A leaf costs no call (see rc_walk_by_tree()), and no step:
             *  no code runs on it in this pass, so the list cannot change.
             */
            child = walk_watch_after_leaf(&watch, child, backwards);
            continue;
        }
        walk_watch_step(&watch, child, backwards);

        ret = rc_walk_by_level(
            &child->dl_children, walk_type, cb_walking, user_data, user_data2, user_data3
        );

        child = walk_watch_next(&watch);
        if(ret < 0) {
            walk_watch_end(&watch);
            return ret;
        }
    }
    walk_watch_end(&watch);

    return ret;
}

/***************************************************************
 *  Walking
 *  If cb_walking return negative, the iter will stop.
 *                return 0, continue
 *                return positive, step current branch (only in WALK_TOP2BOTTOM)
 *  Valid options:
 *      WALK_TOP2BOTTOM
 *      or
 *      WALK_BOTTOM2TOP
 *      or
 *      WALK_BYLEVEL:
 *          WALK_FIRST2LAST
 *          or
 *          WALK_LAST2FIRST
 ***************************************************************/
PRIVATE int rc_walk_by_tree(
    dl_list_t *iter,
    walk_type_t walk_type,
    cb_walking_t cb_walking,
    void *user_data,
    void *user_data2,
    void *user_data3
) {
    if(walk_type & WALK_BYLEVEL) {
        return rc_walk_by_level(iter, walk_type, cb_walking, user_data, user_data2, user_data3);
    }

    gobj_t *child;
    if(walk_type & WALK_BOTTOM2TOP) {
        child = dl_last(iter);
    } else {
        child = dl_first(iter);
    }
    if(!child) {
        return 0;
    }

    BOOL backwards = (walk_type & WALK_BOTTOM2TOP)? TRUE : FALSE;
    walk_watch_t watch;
    walk_watch_begin(&watch, child->parent, backwards);
    while(child) {
        walk_watch_step(&watch, child, backwards);

        /*
         *  A leaf is not descended into: the call would only find its list
         *  empty, and with the watch it carries it costs more than the visit.
         */
        int ret = 0;
        if(walk_type & WALK_BOTTOM2TOP) {
            if(dl_first(&child->dl_children)) {
                ret = rc_walk_by_tree(
                    &child->dl_children, walk_type, cb_walking, user_data, user_data2, user_data3
                );
            }
            if(ret >= 0 && !watch.cur.destroyed) {
                ret = (cb_walking)(child, user_data, user_data2, user_data3);
            }
        } else {
            ret = (cb_walking)(child, user_data, user_data2, user_data3);
            if(ret == 0 && !watch.cur.destroyed && dl_first(&child->dl_children)) {
                ret = rc_walk_by_tree(
                    &child->dl_children, walk_type, cb_walking, user_data, user_data2, user_data3
                );
            }
            // positive: the branch is skipped, continue next
        }

        child = walk_watch_next(&watch);
        if(ret < 0) {
            walk_watch_end(&watch);
            return ret;
        }
    }
    walk_watch_end(&watch);

    return 0;
}



                    /*---------------------------------*
                     *      Info functions
                     *---------------------------------*/




/***************************************************************************
 *  Return yuno, the grandfather
 ***************************************************************************/
PUBLIC hgobj gobj_yuno(void)
{
    if(!__yuno__ || __yuno__->obflag & obflag_destroyed) {
        return 0;
    }
    return __yuno__;
}

/***************************************************************************
 *  Variables set by agent
 ***************************************************************************/
PUBLIC const char *gobj_yuno_name(void) {
    hgobj yuno = gobj_yuno();
    if(!yuno) {
        return "";
    }
    return gobj_name(yuno);
}
PUBLIC const char *gobj_yuno_role(void) {
    hgobj yuno = gobj_yuno();
    if(!yuno) {
        return "";
    }
    return gobj_read_str_attr(yuno, "yuno_role");
}
PUBLIC const char *gobj_yuno_id(void) {
    hgobj yuno = gobj_yuno();
    if(!yuno) {
        return "";
    }
    return gobj_read_str_attr(yuno, "yuno_id");
}
PUBLIC const char *gobj_yuno_tag(void) {
    hgobj yuno = gobj_yuno();
    if(!yuno) {
        return "";
    }
    return gobj_read_str_attr(yuno, "yuno_tag");
}
PUBLIC const char *gobj_yuno_role_plus_name(void) {
    hgobj yuno = gobj_yuno();
    if(!yuno) {
        return "";
    }
    return gobj_read_str_attr(yuno, "yuno_role_plus_name");
}

PUBLIC const char *gobj_yuno_realm_id(void) {
    hgobj yuno = gobj_yuno();
    if(!yuno) {
        return "";
    }
    return gobj_read_str_attr(yuno, "realm_id");
}
PUBLIC const char *gobj_yuno_realm_owner(void) {
    hgobj yuno = gobj_yuno();
    if(!yuno) {
        return "";
    }
    return gobj_read_str_attr(yuno, "realm_owner");
}
PUBLIC const char *gobj_yuno_realm_role(void) {
    hgobj yuno = gobj_yuno();
    if(!yuno) {
        return "";
    }
    return gobj_read_str_attr(yuno, "realm_role");
}
PUBLIC const char *gobj_yuno_realm_name(void) {
    hgobj yuno = gobj_yuno();
    if(!yuno) {
        return "";
    }
    return gobj_read_str_attr(yuno, "realm_name");
}
PUBLIC const char *gobj_yuno_realm_env(void) {
    hgobj yuno = gobj_yuno();
    if(!yuno) {
        return "";
    }
    return gobj_read_str_attr(yuno, "realm_env");
}
PUBLIC const char *gobj_yuno_node_owner(void) {
    hgobj yuno = gobj_yuno();
    if(!yuno) {
        return "";
    }
    return gobj_read_str_attr(yuno, "node_owner");
}

/***************************************************************************
 *  Return name
 ***************************************************************************/
PUBLIC const char * gobj_name(hgobj hgobj)
{
    gobj_t *gobj = (gobj_t *)hgobj;
    return gobj? gobj->gobj_name: "???";
}

/***************************************************************************
 *  Return mach name. Same as gclass name.
 ***************************************************************************/
PUBLIC gclass_name_t gobj_gclass_name(hgobj hgobj)
{
    gobj_t *gobj = (gobj_t *)hgobj;
    return (gobj && gobj->gclass)? gobj->gclass->gclass_name: "???";
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC hgclass gobj_gclass(hgobj hgobj)
{
    gobj_t *gobj = (gobj_t *)hgobj;
    return (gobj)? gobj->gclass: NULL;
}

/***************************************************************************
 *  Return full name
 ***************************************************************************/
PUBLIC const char * gobj_full_name(hgobj gobj_)
{
    gobj_t *gobj = gobj_;

    if(!gobj || gobj->obflag & obflag_destroyed) {
        return "???";
    }

    if(!gobj->full_name) {
        #define SIZEBUFTEMP (8*1024)
        gobj_t *parent = gobj;
        char *bf = GBMEM_MALLOC(SIZEBUFTEMP);
        if(!bf) {
            return "???";   // Error already logged (gbmem)
        }
        {
            size_t ln;
            memset(bf, 0, SIZEBUFTEMP);
            while(parent) {
                char pp[256];
                const char *format;
                if(strlen(bf)) {
                    format = "%s`";
                } else {
                    format = "%s";
                }
                snprintf(pp, sizeof(pp), format, gobj_short_name(parent));
                ln = strlen(pp);
                if(ln + strlen(bf) < SIZEBUFTEMP) {
                    memmove(bf+ln, bf, strlen(bf));
                    memmove(bf, pp, ln);
                } else {
                    break;
                }
                if(parent == parent->parent) {
                    break;
                }
                parent = parent->parent;
            }
            gobj->full_name = gbmem_strdup(bf);
            GBMEM_FREE(bf);
        }

    }
    return gobj->full_name;
}

/***************************************************************************
 *  Return short name (gclass^name)
 ***************************************************************************/
PUBLIC const char * gobj_short_name(hgobj gobj_)
{
    gobj_t *gobj = gobj_;

    if(!gobj || gobj->obflag & obflag_destroyed) {
        return "???";
    }

    if(!gobj->short_name) {
        char temp[2*256];
        snprintf(temp, sizeof(temp),
            "%s^%s",
            gobj_gclass_name(gobj),
            gobj_name(gobj)
        );
        gobj->short_name = gbmem_strdup(temp);
    }
    return gobj->short_name;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *gobj_global_variables(void)
{
    json_t *jn_global_variables = json_pack("{s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s}",
        "__node_owner__", gobj_yuno_node_owner(),
        "__realm_id__", gobj_yuno_realm_id(),
        "__realm_owner__", gobj_yuno_realm_owner(),
        "__realm_role__", gobj_yuno_realm_role(),
        "__realm_name__", gobj_yuno_realm_name(),
        "__realm_env__", gobj_yuno_realm_env(),
        "__yuno_id__", gobj_yuno_id(),
        "__yuno_role__", gobj_yuno_role(),
        "__yuno_name__", gobj_yuno_name(),
        "__yuno_tag__", gobj_yuno_tag(),
        "__yuno_role_plus_name__", gobj_yuno_role_plus_name(),
        "__hostname__", get_hostname(),
#ifdef __linux__
        "__sys_system_name__", sys.sysname,
        "__sys_node_name__", sys.nodename,
        "__sys_version__", sys.version,
        "__sys_release__", sys.release,
        "__sys_machine__", sys.machine
#else
        "__sys_system_name__", "",
        "__sys_node_name__", "",
        "__sys_version__", "",
        "__sys_release__", "",
        "__sys_machine__", ""
#endif
    );

    /*
     *  Merge in any extra globals contributed by upper layers
     *  (TLS backend names, …) via gobj_add_global_variable().
     */
    if(__jn_extra_global_vars__) {
        json_object_update(jn_global_variables, __jn_extra_global_vars__);
    }

    if(gobj_yuno()) {
        json_object_update_new(
            jn_global_variables,
            json_pack("{s:s, s:b}",
                "__bind_ip__", gobj_read_str_attr(gobj_yuno(), "bind_ip"),
                "__multiple__", gobj_read_bool_attr(gobj_yuno(), "yuno_multiple")
            )
        );
    }
    return jn_global_variables;
}

/***************************************************************************
 *  Register an extra global variable, contributed by an upper layer.
 *  Used e.g. by yunetas_register_c_core() to publish the TLS backend
 *  names without forcing gobj-c to depend on ytls.
 ***************************************************************************/
PUBLIC int gobj_add_global_variable(const char *name, json_t *value)
{
    if(empty_string(name) || !value) {
        JSON_DECREF(value)
        return -1;
    }
    if(!__jn_extra_global_vars__) {
        __jn_extra_global_vars__ = json_object();
    }
    json_object_set_new(__jn_extra_global_vars__, name, value);
    return 0;
}

/***************************************************************************
 *  Return private data pointer
 ***************************************************************************/
PUBLIC void * gobj_priv_data(hgobj gobj)
{
    return ((gobj_t *)gobj)->priv;
}

/***************************************************************************
 *  Return parent
 ***************************************************************************/
PUBLIC hgobj gobj_parent(hgobj gobj)
{
    if(!gobj) {
        return NULL;
    }
    return ((gobj_t *)gobj)->parent;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC BOOL gobj_is_destroying(hgobj gobj_)
{
    gobj_t *gobj = gobj_;
    if(!gobj_ || gobj->obflag & (obflag_destroyed|obflag_destroying)) {
        return TRUE;
    }
    return FALSE;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC BOOL gobj_is_running(hgobj gobj_)
{
    gobj_t *gobj = gobj_;
    if(gobj_is_destroying(gobj)) {
        return FALSE;
    }
    return gobj->running;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC BOOL gobj_is_playing(hgobj gobj_)
{
    gobj_t *gobj = gobj_;

    if(gobj_is_destroying(gobj)) {
        return FALSE;
    }
    return gobj->playing;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC BOOL gobj_is_service(hgobj gobj_)
{
    gobj_t *gobj = gobj_;

    if(gobj && (gobj->gobj_flag & (gobj_flag_service|gobj_flag_top_service))) {
        return TRUE;
    } else {
        return FALSE;
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC BOOL gobj_is_top_service(hgobj gobj_)
{
    gobj_t *gobj = gobj_;

    if(gobj && (gobj->gobj_flag & (gobj_flag_top_service))) {
        return TRUE;
    } else {
        return FALSE;
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC BOOL gobj_is_disabled(hgobj gobj)
{
    if(gobj_is_destroying(gobj)) {
        return TRUE;
    }
    return ((gobj_t *)gobj)->disabled;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC BOOL gobj_is_volatil(hgobj gobj_)
{
    gobj_t *gobj = gobj_;
    if(gobj->gobj_flag & gobj_flag_volatil) {
        return TRUE;
    }
    return FALSE;
}

/***************************************************************************
 *  Set as volatil
 ***************************************************************************/
PUBLIC int gobj_set_volatil(hgobj gobj_, BOOL set)
{
    gobj_t *gobj = gobj_;
    if(set) {
        gobj->gobj_flag |= gobj_flag_volatil;
    } else {
        gobj->gobj_flag &= ~gobj_flag_volatil;
    }

    return 0;
}

/***************************************************************************
 *  Set as manual start
 ***************************************************************************/
PUBLIC int gobj_set_manual_start(hgobj gobj_, BOOL set)
{
    gobj_t *gobj = gobj_;
    if(set) {
        gobj->gobj_flag |= gobj_flag_manual_start;
    } else {
        gobj->gobj_flag &= ~gobj_flag_manual_start;
    }

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC BOOL gobj_is_pure_child(hgobj gobj_)
{
    gobj_t *gobj = gobj_;
    if(gobj->gobj_flag & gobj_flag_pure_child) {
        return TRUE;
    }
    return FALSE;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC BOOL gobj_is_bottom_gobj(hgobj gobj_)
{
    gobj_t *gobj = gobj_;
    if(gobj && gobj->parent && gobj->parent->bottom_gobj == gobj) {
        return TRUE;
    }
    return FALSE;
}

/***************************************************************************
 *  True if gobj is of gclass gclass_name
 ***************************************************************************/
PUBLIC BOOL gobj_typeof_gclass(hgobj gobj, const char *gclass_name)
{
    if(strcmp(((gobj_t *)gobj)->gclass->gclass_name, gclass_name)==0) {
        return TRUE;
    } else {
        return FALSE;
    }
}

/***************************************************************************
 *  Is a inherited (bottom) of this gclass?
 ***************************************************************************/
PUBLIC BOOL gobj_typeof_inherited_gclass(hgobj gobj_, const char *gclass_name)
{
    gobj_t * gobj = gobj_;

    while(gobj) {
        if(strcmp(gclass_name, gobj->gclass->gclass_name)==0) {
            return TRUE;
        }
        gobj = gobj->bottom_gobj;
    }

    return FALSE;
}

/***************************************************************************
 *  Return the data description of the command `command`
 *  If `command` is null returns full command's table
 ***************************************************************************/
PUBLIC const sdata_desc_t *gclass_command_desc(hgclass gclass_, const char *name, BOOL verbose)
{
    gclass_t *gclass = gclass_;

    if(!gclass) {
        if(verbose) {
            gobj_log_error(0, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "gclass NULL",
                NULL
            );
        }
        return 0;
    }

    if(!gclass->command_table) {
        if(verbose) {
            gobj_log_error(0, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "command table not available",
                "gclass",       "%s", gclass->gclass_name,
                "command",      "%s", name,
                NULL
            );
        }
        return 0;
    }

    if(!name) {
        return gclass->command_table;
    }

    const sdata_desc_t *it = command_get_cmd_desc(gclass->command_table, name);
    if(it) {
        return it;
    }

    if(verbose) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "GClass command NOT FOUND",
            "gclass",       "%s", gclass->gclass_name,
            "command",      "%s", name,
            NULL
        );
    }
    return NULL;
}

/***************************************************************************
 *  Return the data description of the command `command`
 *  If `command` is null returns full command's table
 ***************************************************************************/
PUBLIC const sdata_desc_t *gobj_command_desc(hgobj gobj_, const char *name, BOOL verbose)
{
    gobj_t *gobj = gobj_;
    if(!gobj) {
        if(verbose) {
            gobj_log_error(0, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "gobj NULL",
                NULL
            );
        }
        return 0;
    }

    if(!name) {
        return gobj->gclass->command_table;
    }

    return gclass_command_desc(gobj->gclass, name, verbose);
}

/***************************************************************************
 *  Get names table of sdata flag
 ***************************************************************************/
PUBLIC const char **get_sdata_flag_table(void)
{
    return sdata_flag_names;
}

/***************************************************************************
 *
 *  Return list of objects with gobj's attribute description,
 *  restricted to attributes having SDF_RD|SDF_WR|SDF_STATS|SDF_PERSIST|SDF_VOLATIL|SDF_RSTATS|SDF_PSTATS flag.
 *
 *  Esquema tabla webix:

    data:[
        {
            id: integer (index)
            name: string,
            type: string ("real" | "boolean" | "integer" | "string" | "json"),
            flag: string ("SDF_RD",...),
            description: string,
            stats: boolean
        }
    ]
 ***************************************************************************/
PUBLIC json_t *get_attrs_schema(hgobj gobj_)
{
    gobj_t *gobj = gobj_;
    json_t *jn_data = json_array();

    int id = 1;
    const sdata_desc_t *it = gobj->gclass->attrs_table;
    while(it && it->name) {
        if(it->flag & (SDF_PUBLIC_ATTR)) {
            char *type;
            if(it->type == DTP_REAL) {
                type = "real";
            } else if(it->type == DTP_BOOLEAN) {
                type = "boolean";
            } else if(it->type == DTP_INTEGER) {
                type = "integer";
            } else if(it->type == DTP_STRING) {
                type = "string";
            } else if(it->type == DTP_JSON) {
                type = "json";
            } else if(it->type == DTP_DICT) {
                type = "dict";
            } else if(it->type == DTP_LIST) {
                type = "list";
            } else {
                it++;
                continue;
            }

            gbuffer_t *gbuf = bits2gbuffer(get_sdata_flag_table(), it->flag);
            char *flag = gbuf?gbuffer_cur_rd_pointer(gbuf):"";
            json_t *attr_dict = json_pack("{s:I, s:s, s:s, s:s, s:s, s:b}",
                "id", (json_int_t)id++,
                "name", it->name,
                "type", type,
                "flag", flag,
                "description", it->description?it->description:"",
                "stats", (it->flag & (SDF_STATS|SDF_RSTATS|SDF_PSTATS))?1:0
            );
            GBUFFER_DECREF(gbuf);

           json_array_append_new(jn_data, attr_dict);
        }
        it++;
    }

    return jn_data;
}

/***************************************************************************
 *  Return a json object describing the parameter
 ***************************************************************************/
PRIVATE json_t *itdesc2json(const sdata_desc_t *it)
{
    json_t *jn_it = json_object();

    int type = it->type;

    if(DTP_IS_STRING(type)) {
        json_object_set_new(jn_it, "type", json_string("string"));
    } else if(DTP_IS_BOOLEAN(type)) {
        json_object_set_new(jn_it, "type", json_string("boolean"));
    } else if(DTP_IS_INTEGER(type)) {
        json_object_set_new(jn_it, "type", json_string("integer"));
    } else if(DTP_IS_REAL(type)) {
        json_object_set_new(jn_it, "type", json_string("real"));
    } else if(DTP_IS_LIST(type)) {
        json_object_set_new(jn_it, "type", json_string("list"));
    } else if(DTP_IS_DICT(type)) {
        json_object_set_new(jn_it, "type", json_string("dict"));
    } else if(DTP_IS_JSON(type)) {
        json_object_set_new(jn_it, "type", json_string("json"));
    } else if(DTP_IS_POINTER(type)) {
        json_object_set_new(jn_it, "type", json_string("pointer"));
    } else if(DTP_IS_SCHEMA(type)) {
        json_object_set_new(jn_it, "type", json_string("schema"));
    } else {
        json_object_set_new(jn_it, "type", json_string("???"));
    }
    json_object_set_new(
        jn_it,
        "default_value",
        json_string(it->default_value?it->default_value:"")
    );

    json_object_set_new(jn_it, "description", json_string(it->description));
    gbuffer_t *gbuf = bits2gbuffer(sdata_flag_names, it->flag);
    if(gbuf) {
        size_t l = gbuffer_leftbytes(gbuf);
        if(l) {
            char *pflag = gbuffer_get(gbuf, l);
            json_object_set_new(jn_it, "flag", json_string(pflag));
        } else {
            json_object_set_new(jn_it, "flag", json_string(""));
        }
        gbuffer_decref(gbuf);
    }
    return jn_it;
}

/***************************************************************************
 *  Return a json object describing the hsdata for commands
 ***************************************************************************/
PRIVATE json_t *cmddesc2json(const sdata_desc_t *it)
{
    int type = it->type;

    if(!DTP_IS_SCHEMA(type)) {
        return 0; // Only schemas please
    }

    json_t *jn_it = json_object();

    json_object_set_new(jn_it, "command", json_string(it->name));

    if(it->alias) {
        json_t *jn_alias = json_array();
        json_object_set_new(jn_it, "alias", jn_alias);
        const char **alias = it->alias;
        while(*alias) {
            json_array_append_new(jn_alias, json_string(*alias));
            alias++;
        }
    }

    json_object_set_new(jn_it, "description", json_string(it->description));
    gbuffer_t *gbuf = bits2gbuffer(sdata_flag_names, it->flag);
    if(gbuf) {
        size_t l = gbuffer_leftbytes(gbuf);
        if(l) {
            char *pflag = gbuffer_get(gbuf, l);
            json_object_set_new(jn_it, "flag", json_string(pflag));
        } else {
            json_object_set_new(jn_it, "flag", json_string(""));
        }
        gbuffer_decref(gbuf);
    }

    gbuf = gbuffer_create(256, 16*1024);
    gbuffer_printf(gbuf, "%s ", it->name);
    const sdata_desc_t *pparam = it->schema;
    while(pparam && pparam->name) {
        if((pparam->flag & SDF_REQUIRED)) {
            gbuffer_printf(gbuf, " <%s>", pparam->name);
        } else {
            gbuffer_printf(gbuf,
                " [%s='%s']",
                pparam->name, pparam->default_value?(char *)pparam->default_value:"?"
            );
        }
        pparam++;
    }
    json_t *jn_usage = json_string(gbuffer_cur_rd_pointer(gbuf));
    json_object_set_new(jn_it, "usage", jn_usage);
    GBUFFER_DECREF(gbuf);

    json_t *jn_parameters = json_array();
    json_object_set_new(jn_it, "parameters", jn_parameters);

    pparam = it->schema;
    while(pparam && pparam->name) {
        json_t *jn_param = json_object();
        json_object_set_new(jn_param, "parameter", json_string(pparam->name));
        json_object_update_missing_new(jn_param, itdesc2json(pparam));
        json_array_append_new(jn_parameters, jn_param);
        pparam++;
    }

    return jn_it;
}

/***************************************************************************
 *  Return a json object describing the hsdata for commands
 ***************************************************************************/
PRIVATE json_t *sdatacmd2json(
    const sdata_desc_t *items
)
{
    json_t *jn_items = json_array();
    const sdata_desc_t *it = items;
    if(!it) {
        return jn_items;
    }
    while(it->name) {
        json_t *jn_it = cmddesc2json(it);
        if(jn_it) {
            json_array_append_new(jn_items, jn_it);
        }
        it++;
    }
    return jn_items;
}

/***************************************************************************
 *  Return a json array describing the hsdata for attrs
 ***************************************************************************/
PRIVATE json_t *sdatadesc2json2(
    const sdata_desc_t *items,
    sdata_flag_t include_flag,
    sdata_flag_t exclude_flag
)
{
    json_t *jn_items = json_array();

    const sdata_desc_t *it = items;
    if(!it) {
        return jn_items;
    }
    while(it->name) {
        if(exclude_flag && (it->flag & exclude_flag)) {
            it++;
            continue;
        }
        if(include_flag == -1 || (it->flag & include_flag)) {
            json_t *jn_it = json_object();
            json_array_append_new(jn_items, jn_it);
            json_object_set_new(jn_it, "id", json_string(it->name));
            json_object_update_missing_new(jn_it, itdesc2json(it));
        }
        it++;
    }
    return jn_items;
}

/***************************************************************************
 *  Print yuneta gclass's methods in json
 ***************************************************************************/
PRIVATE json_t *yunetamethods2json(const GMETHODS *gmt)
{
    json_t *jn_methods = json_array();

    if(gmt->mt_create) {
        json_array_append_new(jn_methods, json_string("mt_create"));
    }
    if(gmt->mt_create2) {
        json_array_append_new(jn_methods, json_string("mt_create2"));
    }
    if(gmt->mt_destroy) {
        json_array_append_new(jn_methods, json_string("mt_destroy"));
    }
    if(gmt->mt_start) {
        json_array_append_new(jn_methods, json_string("mt_start"));
    }
    if(gmt->mt_stop) {
        json_array_append_new(jn_methods, json_string("mt_stop"));
    }
    if(gmt->mt_play) {
        json_array_append_new(jn_methods, json_string("mt_play"));
    }
    if(gmt->mt_pause) {
        json_array_append_new(jn_methods, json_string("mt_pause"));
    }
    if(gmt->mt_writing) {
        json_array_append_new(jn_methods, json_string("mt_writing"));
    }
    if(gmt->mt_reading) {
        json_array_append_new(jn_methods, json_string("mt_reading"));
    }
    if(gmt->mt_subscription_added) {
        json_array_append_new(jn_methods, json_string("mt_subscription_added"));
    }
    if(gmt->mt_subscription_deleted) {
        json_array_append_new(jn_methods, json_string("mt_subscription_deleted"));
    }
    if(gmt->mt_child_added) {
        json_array_append_new(jn_methods, json_string("mt_child_added"));
    }
    if(gmt->mt_child_removed) {
        json_array_append_new(jn_methods, json_string("mt_child_removed"));
    }
    if(gmt->mt_stats) {
        json_array_append_new(jn_methods, json_string("mt_stats"));
    }
    if(gmt->mt_command_parser) {
        json_array_append_new(jn_methods, json_string("mt_command_parser"));
    }
    if(gmt->mt_inject_event) {
        json_array_append_new(jn_methods, json_string("mt_inject_event"));
    }
    if(gmt->mt_create_resource) {
        json_array_append_new(jn_methods, json_string("mt_create_resource"));
    }
    if(gmt->mt_list_resource) {
        json_array_append_new(jn_methods, json_string("mt_list_resource"));
    }
    if(gmt->mt_save_resource) {
        json_array_append_new(jn_methods, json_string("mt_save_resource"));
    }
    if(gmt->mt_delete_resource) {
        json_array_append_new(jn_methods, json_string("mt_delete_resource"));
    }
    if(gmt->mt_future21) {
        json_array_append_new(jn_methods, json_string("mt_future21"));
    }
    if(gmt->mt_future22) {
        json_array_append_new(jn_methods, json_string("mt_future22"));
    }
    if(gmt->mt_get_resource) {
        json_array_append_new(jn_methods, json_string("mt_get_resource"));
    }
    if(gmt->mt_state_changed) {
        json_array_append_new(jn_methods, json_string("mt_state_changed"));
    }
    if(gmt->mt_authenticate) {
        json_array_append_new(jn_methods, json_string("mt_authenticate"));
    }
    if(gmt->mt_list_children) {
        json_array_append_new(jn_methods, json_string("mt_list_children"));
    }
    if(gmt->mt_stats_updated) {
        json_array_append_new(jn_methods, json_string("mt_stats_updated"));
    }
    if(gmt->mt_disable) {
        json_array_append_new(jn_methods, json_string("mt_disable"));
    }
    if(gmt->mt_enable) {
        json_array_append_new(jn_methods, json_string("mt_enable"));
    }
    if(gmt->mt_trace_on) {
        json_array_append_new(jn_methods, json_string("mt_trace_on"));
    }
    if(gmt->mt_trace_off) {
        json_array_append_new(jn_methods, json_string("mt_trace_off"));
    }
    if(gmt->mt_gobj_created) {
        json_array_append_new(jn_methods, json_string("mt_gobj_created"));
    }
    if(gmt->mt_set_bottom_gobj) {
        json_array_append_new(jn_methods, json_string("mt_set_bottom_gobj"));
    }
    if(gmt->mt_future34) {
        json_array_append_new(jn_methods, json_string("mt_future34"));
    }
    if(gmt->mt_publish_event) {
        json_array_append_new(jn_methods, json_string("mt_publish_event"));
    }
    if(gmt->mt_publication_pre_filter) {
        json_array_append_new(jn_methods, json_string("mt_publication_pre_filter"));
    }
    if(gmt->mt_publication_filter) {
        json_array_append_new(jn_methods, json_string("mt_publication_filter"));
    }
    if(gmt->mt_authz_checker) {
        json_array_append_new(jn_methods, json_string("mt_authz_checker"));
    }
    if(gmt->mt_future39) {
        json_array_append_new(jn_methods, json_string("mt_future39"));
    }
    if(gmt->mt_create_node) {
        json_array_append_new(jn_methods, json_string("mt_create_node"));
    }
    if(gmt->mt_update_node) {
        json_array_append_new(jn_methods, json_string("mt_update_node"));
    }
    if(gmt->mt_delete_node) {
        json_array_append_new(jn_methods, json_string("mt_delete_node"));
    }
    if(gmt->mt_link_nodes) {
        json_array_append_new(jn_methods, json_string("mt_link_nodes"));
    }
    if(gmt->mt_future44) {
        json_array_append_new(jn_methods, json_string("mt_future44"));
    }
    if(gmt->mt_unlink_nodes) {
        json_array_append_new(jn_methods, json_string("mt_unlink_nodes"));
    }
    if(gmt->mt_topic_jtree) {
        json_array_append_new(jn_methods, json_string("mt_topic_jtree"));
    }
    if(gmt->mt_get_node) {
        json_array_append_new(jn_methods, json_string("mt_get_node"));
    }
    if(gmt->mt_list_nodes) {
        json_array_append_new(jn_methods, json_string("mt_list_nodes"));
    }
    if(gmt->mt_shoot_snap) {
        json_array_append_new(jn_methods, json_string("mt_shoot_snap"));
    }
    if(gmt->mt_activate_snap) {
        json_array_append_new(jn_methods, json_string("mt_activate_snap"));
    }
    if(gmt->mt_list_snaps) {
        json_array_append_new(jn_methods, json_string("mt_list_snaps"));
    }
    if(gmt->mt_treedbs) {
        json_array_append_new(jn_methods, json_string("mt_treedbs"));
    }
    if(gmt->mt_treedb_topics) {
        json_array_append_new(jn_methods, json_string("mt_treedb_topics"));
    }
    if(gmt->mt_topic_desc) {
        json_array_append_new(jn_methods, json_string("mt_topic_desc"));
    }
    if(gmt->mt_topic_links) {
        json_array_append_new(jn_methods, json_string("mt_topic_links"));
    }
    if(gmt->mt_topic_hooks) {
        json_array_append_new(jn_methods, json_string("mt_topic_hooks"));
    }
    if(gmt->mt_node_parents) {
        json_array_append_new(jn_methods, json_string("mt_node_parents"));
    }
    if(gmt->mt_node_children) {
        json_array_append_new(jn_methods, json_string("mt_node_children"));
    }
    if(gmt->mt_list_instances) {
        json_array_append_new(jn_methods, json_string("mt_list_instances"));
    }
    if(gmt->mt_node_tree) {
        json_array_append_new(jn_methods, json_string("mt_node_tree"));
    }
    if(gmt->mt_topic_size) {
        json_array_append_new(jn_methods, json_string("mt_topic_size"));
    }
    if(gmt->mt_future62) {
        json_array_append_new(jn_methods, json_string("mt_future62"));
    }
    if(gmt->mt_future63) {
        json_array_append_new(jn_methods, json_string("mt_future63"));
    }
    if(gmt->mt_future64) {
        json_array_append_new(jn_methods, json_string("mt_future64"));
    }

    return jn_methods;
}

/***************************************************************************
 *  Print internal gclass's methods in json
 ***************************************************************************/
PRIVATE json_t *internalmethods2json(const LMETHOD *lmt)
{
    json_t *jn_methods = json_array();

    if(lmt) {
        while(lmt->lname) {
            json_array_append_new(jn_methods, json_string(lmt->lname));
            lmt++;
        }
    }

    return jn_methods;
}

/***************************************************************************
 *  Return a json object describing the hsdata for commands
 ***************************************************************************/
PRIVATE json_t *authdesc2json(const sdata_desc_t *it)
{
    int type = it->type;

    if(!DTP_IS_SCHEMA(type)) {
        return 0; // Only schemas please
    }

    json_t *jn_it = json_object();

    json_object_set_new(jn_it, "id", json_string(it->name));

    if(it->alias) {
        json_t *jn_alias = json_array();
        json_object_set_new(jn_it, "alias", jn_alias);
        const char **alias = it->alias;
        while(*alias) {
            json_array_append_new(jn_alias, json_string(*alias));
            alias++;
        }
    }

    json_object_set_new(jn_it, "description", json_string(it->description));

    gbuffer_t *gbuf = bits2gbuffer(sdata_flag_names, it->flag);
    if(gbuf) {
        size_t l = gbuffer_leftbytes(gbuf);
        if(l) {
            char *pflag = gbuffer_get(gbuf, l);
            json_object_set_new(jn_it, "flag", json_string(pflag));
        } else {
            json_object_set_new(jn_it, "flag", json_string(""));
        }
        gbuffer_decref(gbuf);
    }

    json_t *jn_parameters = json_array();
    json_object_set_new(jn_it, "parameters", jn_parameters);

    const sdata_desc_t *pparam = it->schema;
    while(pparam && pparam->name) {
        json_t *jn_param = json_object();
        json_object_set_new(jn_param, "id", json_string(pparam->name));
        json_object_update_missing_new(jn_param, itdesc2json(pparam));
        json_array_append_new(jn_parameters, jn_param);
        pparam++;
    }

    return jn_it;
}

/***************************************************************************
 *  Return a json object describing the hsdata for auths
 ***************************************************************************/
PRIVATE json_t *sdataauth2json(
    const sdata_desc_t *items
)
{
    json_t *jn_items = json_array();
    const sdata_desc_t *it = items;
    if(!it) {
        return jn_items;
    }
    while(it->name) {
        json_t *jn_it = authdesc2json(it);
        if(jn_it) {
            json_array_append_new(jn_items, jn_it);
        }
        it++;
    }
    return jn_items;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *events2json(dl_list_t *dl_events)
{
    json_t *jn_events = json_array();

    // while(events->event) {
    //     json_t *jn_ev = json_object();
    //     json_object_set_new(jn_ev, "id", json_string(events->event));
    //     json_object_set_new(jn_ev, "flag", eventflag2json(events->flag));
    //     json_object_set_new(jn_ev, "authz", eventauth2json(events->authz));
    //
    //     json_object_set_new(
    //         jn_ev,
    //         "description",
    //         events->description?json_string(events->description):json_string("")
    //     );
    //
    //     json_array_append_new(jn_events, jn_ev);
    //     events++;
    // }

    event_t *event = dl_first(dl_events);
    while(event) {
        gobj_event_t event_name = event->event_type.event_name;
        event_flag_t event_flag = event->event_type.event_flag;

        json_t *jn_ev = json_object();
        json_object_set_new(jn_ev, "event_name", json_string(event_name));

        json_object_set_new(
            jn_ev,
            "event_flag",
            bits2jn_strlist(event_flag_names, event_flag)
        );

        json_array_append_new(jn_events, jn_ev);

        /*
         *  Next: event
         */
        event = dl_next(event);
    }

    return jn_events;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *states2json(dl_list_t *dl_states)
{
    json_t *jn_states = json_object();

    state_t *state = dl_first(dl_states);
    while(state) {
        gobj_state_t state_name = state->state_name;
        dl_list_t *dl_actions = &state->dl_actions;

        json_t *jn_st = json_array();

        event_action_t *event_action = dl_first(dl_actions);
        while(event_action) {
            gobj_event_t event_name = event_action->event_name;
            gobj_action_fn action = event_action->action;
            gobj_state_t next_state = event_action->next_state;

            json_t *jn_ac = json_object();
            json_object_set_new(jn_ac, "event_name", json_string(event_name));
            json_object_set_new(jn_ac, "action", json_string(action?"action":""));
            json_object_set_new(jn_ac, "next_state", json_string(next_state?next_state:""));

            json_array_append_new(jn_st, jn_ac);

            /*
             *  Next: event/action/state
             */
            event_action = dl_next(event_action);
        }

        json_object_set_new(
            jn_states,
            state_name,
            jn_st
        );

        /*
         *  Next: state
         */
        state = dl_next(state);
    }

    return jn_states;
}

/***************************************************************************
 *  Print gclass's fsm in json
 ***************************************************************************/
PRIVATE json_t *fsm2json(gclass_t *gclass)
{
    json_t *jn_fsm = json_object();

    json_object_set_new(
        jn_fsm,
        "events",
        events2json(&gclass->dl_events)
    );
    json_object_set_new(
        jn_fsm,
        "states",
        states2json(&gclass->dl_states)
    );

    return jn_fsm;
}

/***************************************************************************
 *  Return json object with gclass's description.
 ***************************************************************************/
PUBLIC json_t *gclass2json(hgclass gclass_)
{
    gclass_t *gclass = gclass_;

    json_t *jn_dict = json_object();
    if(!gclass) {
        return jn_dict;
    }
    json_object_set_new(
        jn_dict,
        "id",
        json_string(gclass->gclass_name)
    );

    json_object_set_new(
        jn_dict,
        "gcflag",
        bits2jn_strlist(gclass_flag_names, gclass->gclass_flag)
    );

    json_object_set_new(
        jn_dict,
        "priv_size",
        json_integer((json_int_t)gclass->priv_size)
    );

    json_object_set_new(
        jn_dict,
        "attrs",
        sdatadesc2json2(gclass->attrs_table, -1, 0)
    );
    json_object_set_new(
        jn_dict,
        "commands",
        sdatacmd2json(gclass->command_table)
    );
    json_object_set_new(
        jn_dict,
        "gclass_methods",
        yunetamethods2json(gclass->gmt)
    );
    json_object_set_new(
        jn_dict,
        "internal_methods",
        internalmethods2json(gclass->lmt)
    );
    json_object_set_new(
        jn_dict,
        "FSM",
        fsm2json(gclass)
    );

    // json_object_set_new( TODO make a command to see global authz
     //     jn_dict,
     //     "Authzs global",
     //     sdataauth2json(global_authz_table)
     // );

    json_object_set_new(
         jn_dict,
         "Authzs gclass", // Access Control List
         sdataauth2json(gclass->authz_table)
    );

    json_object_set_new(
        jn_dict,
        "info_gclass_trace",
        gobj_trace_level_list(gclass)
    );

    json_object_set_new(
        jn_dict,
        "gclass_trace_level",
        gobj_get_gclass_trace_level(gclass)
    );

    json_object_set_new(
        jn_dict,
        "gclass_trace_no_level",
        gobj_get_gclass_trace_no_level(gclass)
    );

    json_object_set_new(
        jn_dict,
        "instances",
        json_integer(gclass->instances)
    );

    return jn_dict;
}

/***************************************************************************
 *  Return a dict with gobj's description.
 ***************************************************************************/
PUBLIC json_t *gobj2json( // Return a dict with gobj's description.
    hgobj gobj_,
    json_t *jn_filter // owned
) {
    gobj_t * gobj = gobj_;
    json_t *jn_dict = json_object();

    if(kw_find_str_in_list(gobj, jn_filter, "fullname")!=-1 || !json_array_size(jn_filter)) {
        json_object_set_new(
            jn_dict,
            "fullname",
            json_string(gobj_full_name(gobj))
        );
    }
    if(kw_find_str_in_list(gobj, jn_filter, "shortname")!=-1 || !json_array_size(jn_filter)) {
        json_object_set_new(
            jn_dict,
            "shortname",
            json_string(gobj_short_name(gobj))
        );
    }
    if(kw_find_str_in_list(gobj, jn_filter, "gclass")!=-1 || !json_array_size(jn_filter)) {
        json_object_set_new(
            jn_dict,
            "gclass",
            json_string(gobj_gclass_name(gobj))
        );
    }
    if(kw_find_str_in_list(gobj, jn_filter, "name")!=-1 || !json_array_size(jn_filter)) {
        json_object_set_new(
            jn_dict,
            "name",
            json_string(gobj_name(gobj))
        );
    }
    if(kw_find_str_in_list(gobj, jn_filter, "parent")!=-1 || !json_array_size(jn_filter)) {
        json_object_set_new(
            jn_dict,
            "parent",
            json_string(gobj_short_name(gobj_parent(gobj)))
        );
    }
    if(kw_find_str_in_list(gobj, jn_filter, "attrs")!=-1 || !json_array_size(jn_filter)) {
        json_t *jn_attrs = gobj_read_attrs(gobj, SDF_PUBLIC_ATTR, gobj);
        gobj_mask_secret_attrs(gobj, jn_attrs);
        json_object_set_new(
            jn_dict,
            "attrs",
            jn_attrs
        );
    }

    if(kw_find_str_in_list(gobj, jn_filter, "user_data")!=-1 || !json_array_size(jn_filter)) {
        json_object_set(
            jn_dict,
            "user_data",
            gobj_read_user_data(gobj, NULL)
        );
    }

    if(kw_find_str_in_list(gobj, jn_filter, "gobj_flags")!=-1 || !json_array_size(jn_filter)) {
        json_object_set_new(
            jn_dict,
            "gobj_flags",
            bits2jn_strlist(gobj_flag_names, ((gobj_t *) gobj)->gobj_flag)
        );
    }

    if(kw_find_str_in_list(gobj, jn_filter, "state")!=-1 || !json_array_size(jn_filter)) {
        json_object_set_new(
            jn_dict,
            "state",
            json_string(gobj_current_state(gobj))
        );
    }

    if(kw_find_str_in_list(gobj, jn_filter, "running")!=-1 || !json_array_size(jn_filter)) {
        json_object_set_new(
            jn_dict,
            "running",
            gobj_is_running(gobj) ? json_true() : json_false()
        );
    }
    if(kw_find_str_in_list(gobj, jn_filter, "playing")!=-1 || !json_array_size(jn_filter)) {
        json_object_set_new(
            jn_dict,
            "playing",
            gobj_is_playing(gobj) ? json_true() : json_false()
        );
    }
    if(kw_find_str_in_list(gobj, jn_filter, "service")!=-1 || !json_array_size(jn_filter)) {
        json_object_set_new(
            jn_dict,
            "service",
            gobj_is_service(gobj) ? json_true() : json_false()
        );
    }
    if(kw_find_str_in_list(gobj, jn_filter, "bottom_gobj")!=-1 || !json_array_size(jn_filter)) {
        json_object_set_new(
            jn_dict,
            "is_bottom_gobj",
            gobj_is_bottom_gobj(gobj)? json_true() : json_false()
        );
        hgobj bottom_gobj = gobj_bottom_gobj(gobj);
        if(bottom_gobj) {
            json_object_set_new(
                jn_dict,
                "bottom_gobj",
                json_string(gobj_short_name(bottom_gobj))
            );
        }
    }
    if(kw_find_str_in_list(gobj, jn_filter, "disabled")!=-1 || !json_array_size(jn_filter)) {
        json_object_set_new(
            jn_dict,
            "disabled",
            gobj_is_disabled(gobj) ? json_true() : json_false()
        );
    }
    if(kw_find_str_in_list(gobj, jn_filter, "volatil")!=-1 || !json_array_size(jn_filter)) {
        json_object_set_new(
            jn_dict,
            "volatil",
            gobj_is_volatil(gobj) ? json_true() : json_false()
        );
    }
    if(kw_find_str_in_list(gobj, jn_filter, "commands")!=-1 || !json_array_size(jn_filter)) {
        json_object_set_new(
            jn_dict,
            "commands",
            gobj->gclass->command_table ? json_true() : json_false()
        );
    }
    // Without them a running gobj that does not play is not paused
    if(kw_find_str_in_list(gobj, jn_filter, "play_methods")!=-1 || !json_array_size(jn_filter)) {
        json_object_set_new(
            jn_dict,
            "play_methods",
            (gobj->gclass->gmt->mt_play || gobj->gclass->gmt->mt_pause)?
                json_true() : json_false()
        );
    }
    if(kw_find_str_in_list(gobj, jn_filter, "gobj_trace_level")!=-1 || !json_array_size(jn_filter)) {
        json_object_set_new(
            jn_dict,
            "gobj_trace_level",
            gobj_get_gobj_trace_level(gobj)
        );
    }
    if(kw_find_str_in_list(gobj, jn_filter, "gobj_trace_no_level")!=-1 || !json_array_size(jn_filter)) {
        json_object_set_new(
            jn_dict,
            "gobj_trace_no_level",
            gobj_get_gobj_trace_no_level(gobj)
        );
    }

    JSON_DECREF(jn_filter)
    return jn_dict;
}

/***************************************************************************
 *  View a gobj tree, with states of running/playing and attributes
 ***************************************************************************/
PRIVATE int _add_gobj_tree(
    json_t *jn_dict,
    gobj_t * gobj,
    json_t *jn_filter // not owned
) {
    json_t *jn_gobj = gobj2json(gobj, json_incref(jn_filter));
    json_object_set_new(jn_dict, gobj_short_name(gobj), jn_gobj);

    if(gobj_child_size(gobj)>0) {
        json_t *jn_data = json_object();
        json_object_set_new(jn_gobj, "children", jn_data);

        gobj_t *child = gobj_first_child(gobj);

        while(child) {
            _add_gobj_tree(jn_data, child, jn_filter);
            child = gobj_next_child(child);
        }
    }
    return 0;
}
PUBLIC json_t *gobj_view_tree(  // Return tree with gobj's tree.
    hgobj gobj,
    json_t *jn_filter // owned
) {
    json_t *jn_tree = json_object();
    _add_gobj_tree(jn_tree, gobj, jn_filter);
    JSON_DECREF(jn_filter)
    return jn_tree;
}




                    /*---------------------------------*
                     *      Events and States
                     *---------------------------------*/





/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int gobj_send_event(
    hgobj dst_,
    gobj_event_t event,
    json_t *kw,
    hgobj src_
) {
#ifdef CONFIG_DEBUG_PRINT_YEV_LOOP_TIMES
    if(measuring_cur_type) {
        MT_PRINT_TIME(yev_time_measure, "⏩ gobj_send_event()");
    }
#endif
    if(dst_ == NULL) {
        gobj_log_error(NULL, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "hgobj dst NULL",
            "event",        "%s", event,
            NULL
        );
        KW_DECREF(kw)
        return -1;
    }

    gobj_t *src = (gobj_t *)src_;
    gobj_t *dst = (gobj_t *)dst_;
    if(dst->obflag & (obflag_destroyed|obflag_destroying)) {
        gobj_log_error(dst, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", (dst->obflag & obflag_destroyed)? "gobj DESTROYED":"gobj DESTROYING",
            "event",        "%s", event,
            NULL
        );
        KW_DECREF(kw)
        return -1;
    }

    state_t *state = dst->current_state;
    if(!state) {
        gobj_log_error(NULL, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "current_state NULL",
            "gclass_name",  "%s", dst->gclass->gclass_name,
            "event",        "%s", event,
            NULL
        );
        KW_DECREF(kw)
        return -1;
    }

    /*----------------------------------*
     *  Find the event/action in state
     *----------------------------------*/
    BOOL tracea = is_machine_tracing(dst, event) && !is_machine_not_tracing(src, event);
    __inside__ ++;

    event_action_t *event_action = _find_event_action(state, event);
    if(!event_action) {
        if(dst->gclass->gmt->mt_inject_event) {
            __inside__ --;
            if(tracea) {
                /*
                 *  Direct injection!
                 */
                if(trace_machine_format==1) {
                    trace_machine("🔜 %s%s%s %s%s %s%s%s",
                        On_Black RRed,
                        event?event:"",
                        Color_Off,
                        (!dst->running)?"!!":"",
                        gobj_short_name(dst),
                        On_Black RGreen,
                        state->state_name,
                        Color_Off
                    );
                } else {
                    trace_machine("🔜 mach(%s%s), st: %s, ev: %s, from(%s%s)",
                        (!dst->running)?"!!":"",
                        gobj_short_name(dst),
                        state->state_name,
                        event?event:"",
                        (src && !src->running)?"!!":"",
                        gobj_short_name(src)
                    );
                }
                if(kw) {
                    if(__trace_gobj_ev_kw__(dst)) {
                        if(json_object_size(kw)) {
                            gobj_trace_json_masked(dst, kw, "kw send_event");
                        }
                    }
                }
            }

            /*
             *  A frame of its own too: nothing reads dst after the injection,
             *  but a destroy it makes must know which gobj is running
             */
            dispatch_frame_t frame;
            push_dispatch_frame(&frame, dst, event, FRAME_ACTION);
            int ret = dst->gclass->gmt->mt_inject_event(dst, event, kw, src);
            pop_dispatch_frame(&frame);
            return ret;
        }

        if(tracea) {
            trace_machine(
                "📛 mach(%s%s^%s), st: %s, ev: %s, 📛📛ERROR Event NOT DEFINED in state📛📛, from(%s%s^%s)",
                (!dst->running)?"!!":"",
                gobj_gclass_name(dst), gobj_name(dst),
                state->state_name,
                event?event:"",
                (src && !src->running)?"!!":"",
                gobj_gclass_name(src), gobj_name(src)
            );
        }
        gobj_log_error(dst, LOG_OPT_TRACE_STACK,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Event NOT DEFINED in state",
            "msg2",          "%s", "📛📛 Event NOT DEFINED in state 📛📛",
            "gclass_name",  "%s", dst->gclass->gclass_name,
            "state_name",   "%s", state->state_name,
            "event",        "%s", event,
            "src",          "%s", gobj_short_name(src),
            NULL
        );

        __inside__ --;

        KW_DECREF(kw)
        return -1;
    }

    /*----------------------------------*
     *      Check AUTHZ
     *----------------------------------*/
//     if(ev_desc->authz & EV_AUTHZ_INJECT) {
//     }

    /*----------------------------------*
     *      Exec the event
     *----------------------------------*/
    if(tracea) {
        if(trace_machine_format==1) {
            trace_machine("🔄 %s%s%s %s%s %s%s%s from %s%s",
                On_Black RBlue,
                event?event:"",
                Color_Off,
                (!dst->running)?"!!":"",
                gobj_short_name(dst),
                On_Black RGreen,
                state->state_name,
                Color_Off,
                (src && !src->running)?"!!":"",
                gobj_short_name(src)
            );
        } else {
            trace_machine("🔄 mach(%s%s), st: %s, ev: %s%s%s, from(%s%s^%s)",
                (!dst->running)?"!!":"",
                gobj_short_name(dst),
                state->state_name,
                On_Black RBlue,
                event?event:"",
                Color_Off,
                (src && !src->running)?"!!":"",
                gobj_gclass_name(src), gobj_name(src)
            );
        }

        if(kw) {
            if(__trace_gobj_ev_kw__(dst)) {
                if(json_object_size(kw)) {
                    gobj_trace_json_masked(dst, kw, "kw exec event: %s", event?event:"");
                }
            }
        }
    }

    dispatch_frame_t frame;
    push_dispatch_frame(&frame, dst, event, FRAME_ACTION);

    /*
     *  IMPORTANT HACK
     *  Set new state BEFORE run 'action'
     *
     *  The next state is changed before executing the action.
     *  If you don’t like this behavior, set the next-state to NULL
     *  and use change_state() to change the state inside the actions.
     */
    BOOL destroyed_by_new_state = FALSE;
    if(event_action->next_state) {
        gobj_change_state(dst, event_action->next_state);
        destroyed_by_new_state = frame.destroyed;
    }

    int ret = -1;
    if(destroyed_by_new_state) {
        /*
         *  The change of state destroyed it (its mt_state_changed, or a
         *  subscriber of its EV_STATE_CHANGED): no gobj left to run on
         */
        gobj_log_error(NULL, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "gobj destroyed by its change of state, action not run",
            "state_name",   "%s", event_action->next_state,
            "event",        "%s", event,
            NULL
        );
        KW_DECREF(kw)
    } else if(event_action->action) {
        // Execute the action
        ret = (*event_action->action)(dst, event, kw, src);
    } else {
        // No action, there is nothing amiss!.
        KW_DECREF(kw)
    }

    pop_dispatch_frame(&frame);

    if(tracea && !frame.destroyed) {
        if(trace_machine_format==1) {
            // No trace return
        } else {
            trace_machine("<- mach(%s%s^%s), st: %s, ev: %s, ret: %d",
                (!dst->running)?"!!":"",
                gobj_gclass_name(dst), gobj_name(dst),
                dst->current_state->state_name,
                event?event:"",
                ret
            );
        }
    }

#ifdef CONFIG_DEBUG_PRINT_YEV_LOOP_TIMES
    if(measuring_cur_type) {
        MT_PRINT_TIME(yev_time_measure, "⏪ gobj_send_event()");
    }
#endif

    __inside__ --;

    return ret;
}

/***************************************************************************
 *  Send the event to all children of first level supporting the event
 ***************************************************************************/
PRIVATE int cb_send_event_if_in(hgobj child, void *user_data, void *user_data2, void *user_data3)
{
    gobj_event_t event = user_data;
    json_t *kw = user_data2;
    hgobj src = user_data3;

    if(gobj_has_event(child, event, 0)) {
        KW_INCREF(kw)
        gobj_send_event(child, event, kw, src);
    }

    return 0;
}
PUBLIC int gobj_send_event_to_children(  // Send the event to all children of first level supporting the event
    hgobj gobj,
    gobj_event_t event,
    json_t *kw,
    hgobj src)
{
    if(!gobj) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gobj NULL",
            NULL
        );
        return -1;
    }

    gobj_walk_gobj_children(gobj, WALK_FIRST2LAST, cb_send_event_if_in, (void *)event, kw, src);

    JSON_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Send the event to all children tree supporting the event
 *  same as gobj_send_event_to_children but recursive
 ***************************************************************************/
PUBLIC int gobj_send_event_to_children_tree(
    hgobj gobj,
    gobj_event_t event,
    json_t *kw,
    hgobj src)
{
    if(!gobj) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "gobj",         "%s", __FILE__,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gobj NULL",
            NULL
        );
        return -1;
    }

    gobj_walk_gobj_children_tree(gobj, WALK_FIRST2LAST, cb_send_event_if_in, (void *)event, kw, src);

    JSON_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Post an event to yourself, to be delivered on the next cycle of the loop.
 *
 *  The contract is written in gobj.h. What matters here: the message is only
 *  queued, and whoever queued it keeps running to the end of its action.
 *
 *  Not on the ESP32 port: yev_loop, which delivers this queue, is not there.
 *  The port has its own, over an esp_event loop (c_esp_yuno.c).
 ***************************************************************************/
#ifndef ESP_PLATFORM
PUBLIC int gobj_post_event(
    hgobj dst_,
    gobj_event_t event,
    json_t *kw,         // owned
    hgobj src_
) {
    if(dst_ == NULL) {
        gobj_log_error(NULL, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "hgobj dst NULL",
            "event",        "%s", event?event:"",
            NULL
        );
        KW_DECREF(kw)
        return -1;
    }

    gobj_t *gobj = (gobj_t *)dst_;

    if(gobj->obflag & (obflag_destroyed|obflag_destroying)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", (gobj->obflag & obflag_destroyed)? "gobj DESTROYED":"gobj DESTROYING",
            "event",        "%s", event?event:"",
            NULL
        );
        KW_DECREF(kw)
        return -1;
    }

    if(empty_string(event)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "event EMPTY",
            NULL
        );
        KW_DECREF(kw)
        return -1;
    }

    /*
     *  The event has to exist in the machine now, not when it is delivered.
     *  Otherwise the "Event NOT DEFINED in state" arrives a cycle later, with
     *  a stack that points at the loop instead of at whoever posted it.
     */
    if(!gobj_has_event(gobj, event, 0)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Event NOT DEFINED in gclass",
            "gclass_name",  "%s", gobj->gclass->gclass_name,
            "event",        "%s", event,
            NULL
        );
        KW_DECREF(kw)
        return -1;
    }

    if(dl_size(&dl_posted_events) >= MAX_POSTED_EVENTS) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Too many posted events, this is NOT a work queue",
            "event",        "%s", event,
            "pending",      "%d", (int)dl_size(&dl_posted_events),
            NULL
        );
        KW_DECREF(kw)
        return -1;
    }

    posted_event_t *msg = gbmem_malloc(sizeof(posted_event_t));
    if(!msg) {
        // Error already logged
        KW_DECREF(kw)
        return -1;
    }
    msg->dst = gobj;
    msg->src = (gobj_t *)src_;
    msg->event = event;
    msg->kw = kw;   // owned

    dl_add(&dl_posted_events, msg);

    if(is_machine_tracing(gobj, event) && !is_machine_not_tracing(gobj, event)) {
        trace_machine("📬 posted(%s%s), ev: %s, pending: %d",
            (!gobj->running)?"!!":"",
            gobj_short_name(gobj),
            event,
            (int)dl_size(&dl_posted_events)
        );
    }

    return 0;
}
#endif

/***************************************************************************
 *  How many messages are waiting.
 *
 *  The event loop asks before it decides to block: with messages pending
 *  there is work to do and blocking would sit on it until something else
 *  woke the loop up.
 ***************************************************************************/
PUBLIC size_t gobj_posted_events_size(void)
{
    return dl_size(&dl_posted_events);
}

/***************************************************************************
 *  Deliver the posted events. Called by the event loop, once per cycle.
 *
 *  A SNAPSHOT of the queue: the messages waiting when this begins are the
 *  ones delivered, and what an action posts while it runs waits for the next
 *  cycle. Draining until empty instead would let a message that posts the
 *  next one hold the loop for ever, and no io_uring completion would be seen
 *  again -- the yuno alive, busy, and deaf.
 *
 *  Returns the number of messages delivered.
 ***************************************************************************/
PUBLIC int gobj_deliver_posted_events(void)
{
    posted_event_t *last = dl_last(&dl_posted_events);
    if(!last) {
        return 0;
    }

    /*
     *  The snapshot is marked by the id of the last message, not by a count.
     *  A count would drift: an action that destroys a gobj takes that gobj's
     *  pending messages out of the middle of the queue, and the count would
     *  then reach as far as messages posted after this cycle began. dl_add()
     *  gives every item an id that only grows, so the mark holds whatever
     *  happens to the queue in between.
     */
    size_t last_id = last->__id__;
    int delivered = 0;

    for(;;) {
        posted_event_t *msg = dl_first(&dl_posted_events);
        if(!msg || msg->__id__ > last_id) {
            break;
        }
        dl_delete(&dl_posted_events, msg, 0);

        gobj_t *dst = msg->dst;
        gobj_t *src = msg->src;
        gobj_event_t event = msg->event;
        json_t *kw = msg->kw;
        GBMEM_FREE(msg)

        gobj_send_event(dst, event, kw, src);
        delivered++;
    }

    return delivered;
}

/***************************************************************************
 *  Take a gobj out of the queue of posted events.
 *
 *  Called from gobj_destroy(), and the two halves are not the same thing:
 *
 *  - As DESTINATION the entry is dropped. Without this the queue would hold
 *    a pointer to a gobj that no longer exists, and the next cycle would
 *    deliver an event to freed memory.
 *
 *  - As SOURCE only the pointer is cleared. The destination still wants its
 *    event; what it cannot have is a `src` that points at freed memory. It
 *    arrives with src == NULL, which every action already has to accept.
 ***************************************************************************/
PRIVATE void purge_posted_events(gobj_t *gobj)
{
    posted_event_t *msg, *next;

    DL_FOREACH_SAFE(&dl_posted_events, msg, next) {
        if(msg->src == gobj) {
            msg->src = NULL;
        }
        if(msg->dst != gobj) {
            continue;
        }
        dl_delete(&dl_posted_events, msg, 0);
        KW_DECREF(msg->kw)
        GBMEM_FREE(msg)
    }
}

/***************************************************************************
 *  A dispatch begins: its frame goes on top of the chain.
 ***************************************************************************/
PRIVATE void push_dispatch_frame(
    dispatch_frame_t *frame,
    gobj_t *gobj,
    gobj_event_t event,
    frame_kind_t kind
) {
    frame->prev = dispatch_top;
    frame->gobj = gobj;
    frame->event = event;
    frame->kind = kind;
    frame->destroyed = FALSE;
    dispatch_top = frame;
}

/***************************************************************************
 *  A dispatch ends. Frames end in the order they began: they live in the C
 *  stack of the call that pushed them.
 ***************************************************************************/
PRIVATE void pop_dispatch_frame(dispatch_frame_t *frame)
{
    dispatch_top = frame->prev;
}

/***************************************************************************
 *  A watched walk of the children of `owner` begins. Its three frames stay
 *  on the chain until the walk ends; each step only says which children
 *  the last two watch: what the callback pushes is popped when it returns.
 ***************************************************************************/
PRIVATE void walk_watch_begin(walk_watch_t *watch, gobj_t *owner, BOOL backwards)
{
    push_dispatch_frame(&watch->owner, owner, "walk", FRAME_WATCH);
    push_dispatch_frame(&watch->cur, NULL, "walk", FRAME_WATCH);
    push_dispatch_frame(
        &watch->next, NULL, "walk", backwards? FRAME_WATCH_PREV : FRAME_WATCH_NEXT
    );
    watch->last_id = owner->dl_children.__last_id__;
}

/***************************************************************************
 *  `child` is about to be given to the callback: watch it, and the one
 *  after it.
 ***************************************************************************/
PRIVATE void walk_watch_step(walk_watch_t *watch, gobj_t *child, BOOL backwards)
{
    watch->cur.gobj = child;
    watch->cur.destroyed = FALSE;
    watch->next.gobj = backwards? dl_prev(child) : dl_next(child);
}

/***************************************************************************
 *  The callback returned: the child to give next, NULL when the walk ends.
 *  It is the one the `next` frame holds, moved past every child that left
 *  meanwhile; nothing when the gobj whose children are walked is gone, or
 *  when it is a child created after the walk began: those are at the end.
 ***************************************************************************/
PRIVATE gobj_t *walk_watch_next(walk_watch_t *watch)
{
    if(watch->owner.destroyed) {
        return NULL;
    }
    gobj_t *child = watch->next.gobj;
    if(child && child->__id__ > watch->last_id) {
        return NULL;
    }
    return child;
}

/***************************************************************************
 *  The child after `leaf` in a pass that runs no code on `leaf`
 *  (rc_walk_by_level()): nothing moved since the last step, so it is read
 *  from the list, with the end of walk_watch_next(): a child created after
 *  the walk began is not given.
 ***************************************************************************/
PRIVATE gobj_t *walk_watch_after_leaf(walk_watch_t *watch, gobj_t *leaf, BOOL backwards)
{
    gobj_t *child = backwards? dl_prev(leaf) : dl_next(leaf);
    if(child && child->__id__ > watch->last_id) {
        return NULL;
    }
    return child;
}

/***************************************************************************
 *  The first child to give in a new pass over `children` with a watch that
 *  began before (rc_walk_by_level()): the first, or the last backwards,
 *  that existed when the walk began.
 ***************************************************************************/
PRIVATE gobj_t *walk_watch_first(walk_watch_t *watch, dl_list_t *children, BOOL backwards)
{
    if(!backwards) {
        gobj_t *child = dl_first(children);
        return (child && child->__id__ <= watch->last_id)? child : NULL;
    }
    gobj_t *child = dl_last(children);
    while(child && child->__id__ > watch->last_id) {
        child = dl_prev(child);
    }
    return child;
}

/***************************************************************************
 *  The watched walk ends.
 ***************************************************************************/
PRIVATE void walk_watch_end(walk_watch_t *watch)
{
    pop_dispatch_frame(&watch->next);
    pop_dispatch_frame(&watch->cur);
    pop_dispatch_frame(&watch->owner);
}

/***************************************************************************
 *  `gobj` leaves the list of children of its parent: every walk whose next
 *  child it is moves to the one after it, in the direction of that walk.
 *  Now and not when its destroy begins: until it leaves, the child after
 *  it may be the one whose destroy is in progress.
 ***************************************************************************/
PRIVATE void move_walk_frames_off(gobj_t *gobj)
{
    for(dispatch_frame_t *f = dispatch_top; f; f = f->prev) {
        if(f->gobj != gobj) {
            continue;
        }
        if(f->kind == FRAME_WATCH_NEXT) {
            f->gobj = dl_next(gobj);
        } else if(f->kind == FRAME_WATCH_PREV) {
            f->gobj = dl_prev(gobj);
        }
    }
}

/***************************************************************************
 *  Every dispatch in progress of `gobj` learns that it is destroyed.
 *
 *  Only its own frames: each child destroyed with it marks its own, in its
 *  own gobj_destroy(), so a whole subtree is covered.
 ***************************************************************************/
PRIVATE void mark_dispatch_frames_destroyed(gobj_t *gobj)
{
    for(dispatch_frame_t *f = dispatch_top; f; f = f->prev) {
        if(f->gobj == gobj) {
            f->destroyed = TRUE;
        }
    }
}

/***************************************************************************
 *  Is the frame `frame` the EV_STOPPED publication of its gobj, or the code
 *  that it runs inside of? Then the stop contract holds for it: EV_STOPPED
 *  is the last thing the gobj does with itself, and the code it returns to
 *  returns at once (C_TCP: "a caller that may have run a stop returns at
 *  once"). Code of the gobj that runs INSIDE its EV_STOPPED (an action its
 *  host sends it from there) is not excused: it began after the farewell
 *  and does not know it.
 ***************************************************************************/
PRIVATE BOOL said_farewell(dispatch_frame_t *frame)
{
    for(dispatch_frame_t *f = dispatch_top; f; f = f->prev) {
        if(f->kind == FRAME_PUBLICATION && !f->destroyed &&
                f->gobj == frame->gobj && f->event == EV_STOPPED) {
            return TRUE;
        }
        if(f == frame) {
            break;
        }
    }
    return FALSE;
}

/***************************************************************************
 *  A gobj must not be freed under code that is still running on it.
 *
 *  `gobj` is about to be destroyed, and with it its whole subtree. Every
 *  live frame of a gobj of that subtree is code that goes on when the
 *  destroy returns, on memory that is freed: the kernel no longer reads it
 *  (the frames), but the gclass code does -- C_TIMER right after its
 *  EV_TIMEOUT, an action that called something that ended its own gobj.
 *  It is an ERROR, except for:
 *
 *  - the innermost frame that is not a watch: it is the code that
 *    destroys, and knows it (a gobj that destroys itself in its action, at
 *    the end of its work), also through a kernel call that watches on
 *    top of it (a walk of the children of its parent,
 *    gobj_destroy_children()): a watch frame is not the code that destroys;
 *
 *  - the EV_STOPPED publication of a gobj, and the frames of that gobj it
 *    runs inside of (the mt_stop or the action that published it, an outer
 *    publication of it): by the stop contract EV_STOPPED is the last thing
 *    it does with itself, its host destroys it there (C_TCP, C_UDP_S,
 *    C_PTY, and their hosts), and the code it returns to returns at once.
 *    NOT the frames of that gobj that began inside its EV_STOPPED (an
 *    action its host sends it from there): they do not know it;
 *
 *  - the watch frames of the kernel, which run no gclass code of their own.
 *
 *  Two messages, after the innermost frame that breaks it: a publication in
 *  progress (a subscriber destroyed its publisher's tree) or an action or a
 *  framework method in progress (an inner dispatch destroyed a gobj that an
 *  outer one is still running on). The destroy goes on: this only says it,
 *  once. The fix is to defer the destroy with gobj_post_event().
 ***************************************************************************/
PRIVATE void check_destroy_under_running_code(gobj_t *gobj)
{
    dispatch_frame_t *top = dispatch_top;
    while(top && top->kind >= FRAME_WATCH) {
        top = top->prev;
    }
    if(!top) {
        return;
    }

    for(dispatch_frame_t *f = top->prev; f; f = f->prev) {
        if(f->destroyed || f->kind >= FRAME_WATCH) {
            continue;
        }

        BOOL in_tree = FALSE;
        for(gobj_t *p = f->gobj; p; p = p->parent) {
            if(p == gobj) {
                in_tree = TRUE;
                break;
            }
        }
        if(!in_tree) {
            continue;
        }

        if(said_farewell(f)) {
            continue;
        }

        if(f->kind == FRAME_PUBLICATION) {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "Destroying a gobj while its tree is publishing",
                "msg2",         "%s", "Defer it with gobj_post_event(): a subscriber must not destroy the tree of its publisher synchronously",
                "destroying",   "%s", gobj_full_name(gobj),
                "publisher",    "%s", gobj_full_name(f->gobj),
                "event",        "%s", f->event?f->event:"",
                "destroyer",    "%s", top->destroyed? "(destroyed)" : gobj_full_name(top->gobj),
                "inner_event",  "%s", top->event?top->event:"",
                NULL
            );
        } else {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "Destroying a gobj while one of its actions is still running",
                "msg2",         "%s", "Defer it with gobj_post_event(): an inner dispatch must not destroy a gobj that an outer one is running on",
                "destroying",   "%s", gobj_full_name(gobj),
                "running",      "%s", gobj_full_name(f->gobj),
                "event",        "%s", f->event?f->event:"",
                "destroyer",    "%s", top->destroyed? "(destroyed)" : gobj_full_name(top->gobj),
                "inner_event",  "%s", top->event?top->event:"",
                NULL
            );
        }
        return;
    }
}

/***************************************************************************
 *  Would anybody see the EV_STATE_CHANGED of a change of state? FALSE only
 *  when gobj_publish_event() would do nothing that shows: no hook of the
 *  gclass to call, no trace, no log, and no subscriber it is delivered to.
 *  Then the kw is not built and the event is not published (a protocol
 *  changes state twice a frame, and its parent does not take the system
 *  event).
 *
 *  The subscriptions are looked at as gobj_publish_event() looks at them,
 *  in its order: whatever it would have logged, or a __filter__ it would
 *  have evaluated, sends the change down the publication.
 *  A COPY of the delivery rules of gobj_publish_event(): a change of those
 *  rules is made here too.
 ***************************************************************************/
PRIVATE BOOL state_changed_has_audience(gobj_t *gobj)
{
#ifdef CONFIG_DEBUG_PRINT_YEV_LOOP_TIMES
    if(measuring_cur_type) {
        return TRUE;    // the publication is timed
    }
#endif
    const GMETHODS *gmt = gobj->gclass->gmt;
    if(gmt->mt_state_changed ||
        gmt->mt_publish_event ||
        gmt->mt_publication_pre_filter ||
        gmt->mt_publication_filter
    ) {
        return TRUE;
    }

    if((__trace_gobj_subscriptions__(gobj) || is_machine_tracing(gobj, EV_STATE_CHANGED)) &&
        !is_machine_not_tracing(gobj, EV_STATE_CHANGED)
    ) {
        return TRUE;
    }

    event_type_t *ev = gobj_event_type(gobj, EV_STATE_CHANGED, TRUE);
    if(!(ev && (ev->event_flag & EVF_SYSTEM_EVENT) && (ev->event_flag & EVF_NO_WARN_SUBS))) {
        return TRUE;    // its own declaration of the event: the publication decides
    }

    /*
     *  The records of the subscriptions (see subs_rec_t): what the
     *  publication reads, read when they were made
     */
    for(size_t idx = 0; idx < gobj->subs_recs_size; idx++) {
        const subs_rec_t *rec = gobj->subs_recs[idx];
        gobj_t *subscriber = rec->subscriber;
        if(!(subscriber && !(subscriber->obflag & (obflag_destroying|obflag_destroyed)))) {
            continue;
        }

        gobj_event_t event_ = rec->event;
        if(!(empty_string(event_) || event_ == EV_STATE_CHANGED)) {
            continue;
        }

        if(json_size(rec->__filter__)>0) {
            return TRUE;
        }

        event_type_t *ev_ = gobj_event_type(subscriber, EV_STATE_CHANGED, TRUE);
        if(!(ev_ && (ev_->event_flag & EVF_SYSTEM_EVENT) &&
            !gobj_has_event(subscriber, ev_->event_name, 0))
        ) {
            return TRUE;    // delivered
        }
    }

    return FALSE;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC BOOL gobj_change_state(
    hgobj hgobj,
    gobj_state_t state_name
) {
    if(hgobj == NULL) {
        gobj_log_error(NULL, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "hgobj NULL",
            NULL
        );
        return FALSE;
    }

    gobj_t *gobj = (gobj_t *)hgobj;

    if(gobj->obflag & obflag_destroyed) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gobj DESTROYED",
            NULL
        );
        return FALSE;
    }

    if(gobj->current_state->state_name == state_name) {
        return FALSE;
    }
    state_t *new_state = _find_state(gobj->gclass, state_name);
    if(!new_state) {
        gobj_log_error(NULL, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "state unknown",
            "gclass_name",  "%s", gobj->gclass->gclass_name,
            "state_name",   "%s", state_name,
            NULL
        );
        return FALSE;
    }
    gobj->last_state = gobj->current_state;
    gobj->current_state = new_state;

    BOOL tracea = is_machine_tracing(gobj, EV_STATE_CHANGED);
    BOOL tracea_states = __trace_gobj_states__(gobj)?TRUE:FALSE;
    if(tracea || tracea_states) {
        if(trace_machine_format==1) {
            // No trace state
        } else {
            trace_machine("🔀🔀 mach(%s%s), new st(%s%s%s), prev st(%s%s%s)",
                (!gobj->running)?"!!":"",
                gobj_short_name(gobj),
                On_Black RGreen,
                gobj_current_state(gobj),
                Color_Off,
                On_Black RGreen,
                gobj->last_state->state_name,
                Color_Off
            );
        }
    }

    if(!state_changed_has_audience(gobj)) {
        return TRUE;
    }

    json_t *kw_st = json_object();
    json_object_set_new(
        kw_st,
        "previous_state",
        json_string(gobj->last_state->state_name)
    );
    json_object_set_new(
        kw_st,
        "current_state",
        json_string(gobj->current_state->state_name)
    );

    if(gobj->gclass->gmt->mt_state_changed) {
        gobj->gclass->gmt->mt_state_changed(gobj, EV_STATE_CHANGED, kw_st);
    } else {
        gobj_publish_event(gobj, EV_STATE_CHANGED, kw_st);
    }

    return TRUE;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC gobj_state_t gobj_current_state(hgobj hgobj)
{
    if(hgobj == NULL) {
        gobj_log_error(NULL, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "hgobj NULL",
            NULL
        );
        return "";
    }
    gobj_t *gobj = (gobj_t *)hgobj;

    return gobj->current_state->state_name;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC BOOL gobj_in_this_state(hgobj hgobj, gobj_state_t state)
{
    gobj_t *gobj = (gobj_t *)hgobj;
    if(gobj->current_state->state_name == state) {
        return TRUE;
    }
    return FALSE;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC BOOL gobj_has_state(hgobj gobj_, gobj_state_t gobj_state)
{
    gobj_t *gobj = (gobj_t *)gobj_;

    state_t *state = _find_state(gobj->gclass, gobj_state);
    if(state) {
        return TRUE;
    }
    return FALSE;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC BOOL gobj_has_event(hgobj gobj, gobj_event_t event, event_flag_t event_flag)
{
    event_type_t *event_type = gobj_event_type(gobj, event, FALSE);
    if(!event_type) {
        return FALSE;
    }

    if(event_flag && !(event_type->event_flag & event_flag)) {
        return FALSE;
    }
    return TRUE;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC BOOL gobj_has_output_event(hgobj gobj, gobj_event_t event, event_flag_t event_flag)
{
    event_type_t *event_type = gobj_event_type(gobj, event, FALSE);
    if(!event_type) {
        return FALSE;
    }

    if(event_flag && !(event_type->event_flag & event_flag)) {
        return FALSE;
    }

    if(!(event_type->event_flag & EVF_OUTPUT_EVENT)) {
        return FALSE;
    }

    return TRUE;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC event_type_t *gobj_event_type( // silent function
    hgobj gobj_,
    gobj_event_t event,
    BOOL include_system_events
)
{
    if(gobj_ == NULL) {
        gobj_log_error(NULL, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "hgobj NULL",
            "event",        "%s", event,
            NULL
        );
        return NULL;
    }
    gobj_t *gobj = (gobj_t *)gobj_;

    if(!event) {
        gobj_log_error(NULL, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "event NULL",
            NULL
        );
        return NULL;
    }

    event_type_t *event_type = gclass_event_type(gobj->gclass, event);
    if(event_type) {
        return event_type;
    }

    if(include_system_events) {
        /*
         *  Check global (gobj) output events
         */
        event_t *event_ = dl_first(&dl_global_event_types);
        while(event_) {
            if(event_->event_type.event_name && event_->event_type.event_name == event) {
                return &event_->event_type;
            }
            event_ = dl_next(event_);
        }
    }

    return NULL;
}

/***************************************************************************
 *  Get event_type by HACK string event, silent function
 ***************************************************************************/
PUBLIC event_type_t *gobj_event_type_by_name(hgobj gobj_, const char *event_name)
{
    if(gobj_ == NULL) {
        gobj_log_error(NULL, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "hgobj NULL",
            "event",        "%s", event_name,
            NULL
        );
        return NULL;
    }
    gobj_t *gobj = (gobj_t *)gobj_;

    if(empty_string(event_name)) {
        gobj_log_error(NULL, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "event_name NULL",
            NULL
        );
        return NULL;
    }

    event_t *event_ = dl_first(&gobj->gclass->dl_events);
    while(event_) {
        if(event_->event_type.event_name && strcmp(event_->event_type.event_name, event_name)==0) {
            return &event_->event_type;
        }
        event_ = dl_next(event_);
    }

    return NULL;
}




                    /*------------------------------------*
                     *      Publication/Subscriptions
                     *------------------------------------*/




typedef enum {
    __rename_event_name__   = 0x00000001,
    __hard_subscription__   = 0x00000002,
    __own_event__           = 0x00000004,   // If gobj_send_event return -1 don't continue publishing
} subs_flag_t;

/*
 *  _create_subscription() builds this dict by hand, with these keys and
 *  defaults: a change of the table is made there too
 */
PRIVATE sdata_desc_t subscription_desc[] = {
/*-ATTR-type--------name----------------flag----default-----description---------- */
SDATA (DTP_POINTER, "publisher",        0,      NULL,       "publisher gobj"),
SDATA (DTP_POINTER, "subscriber",       0,      NULL,       "subscriber gobj"),
SDATA (DTP_POINTER, "event",            0,      NULL,       "event name subscribed"),
SDATA (DTP_POINTER, "renamed_event",    0,      NULL,       "rename event name"),
SDATA (DTP_INTEGER, "subs_flag",        0,      0,          "subscription flag. See subs_flag_t"),
SDATA (DTP_JSON,    "__config__",       0,      NULL,       "subscription config"),
SDATA (DTP_JSON,    "__global__",       0,      NULL,       "global kw, merge in publishing"),
SDATA (DTP_JSON,    "__local__",        0,      NULL,       "local kw, remove in publishing"),
SDATA (DTP_JSON,    "__filter__",       0,      NULL,       "filter kw, filter in publishing"),
SDATA (DTP_STRING,  "__service__",      0,      "",         "subscription service"),
SDATA_END()
};

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC const sdata_desc_t *gobj_subs_desc(void)
{
    return subscription_desc;
}

/***************************************************************************
 *  A field of a subscription, read on every publication. A subscription is
 *  a dict whose keys are the literals of subscription_desc, so
 *  json_object_get() finds what the path of kw_get_int() finds, without
 *  the path. Any other shape goes to kw_get_int(), which converts and logs
 *  as it always did.
 ***************************************************************************/
PRIVATE json_int_t subs_get_int(
    gobj_t *gobj,
    json_t *subs,
    const char *key,
    kw_flag_t flag
)
{
    json_t *jn_value = json_object_get(subs, key);
    if(json_is_integer(jn_value)) {
        return json_integer_value(jn_value);
    }
    return kw_get_int(gobj, subs, key, 0, flag);
}

/***************************************************************************
 *  The dict of a subscription field, or NULL: what kw_get_dict() with no
 *  default and no flag answers, without the path.
 ***************************************************************************/
PRIVATE json_t *subs_get_dict(json_t *subs, const char *key)
{
    json_t *jn_value = json_object_get(subs, key);
    if(json_is_object(jn_value)) {
        return jn_value;
    }
    return NULL;
}

/***************************************************************************
 *  The record of a subscription (see subs_rec_t): its fields read from the
 *  dict as a publication read them. The dict and its dicts are increfed.
 ***************************************************************************/
PRIVATE subs_rec_t *subs_rec_create(gobj_t *publisher, json_t *subs)
{
    subs_rec_t *rec = GBMEM_MALLOC(sizeof(subs_rec_t));
    if(!rec) {
        // Error already logged
        return NULL;
    }
    rec->refs = 1;
    rec->subs = json_incref(subs);
    rec->publisher = (gobj_t *)(uintptr_t)subs_get_int(publisher, subs, "publisher", KW_REQUIRED);
    rec->subscriber = (gobj_t *)(uintptr_t)subs_get_int(publisher, subs, "subscriber", KW_REQUIRED);
    rec->event = (gobj_event_t)(uintptr_t)subs_get_int(publisher, subs, "event", KW_REQUIRED);
    rec->renamed_event = (gobj_event_t)(uintptr_t)subs_get_int(publisher, subs, "renamed_event", 0);
    rec->subs_flag = subs_get_int(publisher, subs, "subs_flag", KW_REQUIRED);
    rec->__config__ = json_incref(subs_get_dict(subs, "__config__"));
    rec->__global__ = json_incref(subs_get_dict(subs, "__global__"));
    rec->__local__ = json_incref(subs_get_dict(subs, "__local__"));
    rec->__filter__ = json_incref(json_object_get(subs, "__filter__"));
    return rec;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void subs_rec_decref(subs_rec_t *rec)
{
    rec->refs--;
    if(rec->refs > 0) {
        return;
    }
    JSON_DECREF(rec->__config__)
    JSON_DECREF(rec->__global__)
    JSON_DECREF(rec->__local__)
    JSON_DECREF(rec->__filter__)
    JSON_DECREF(rec->subs)
    GBMEM_FREE(rec)
}

/***************************************************************************
 *  Room for one record more in the publisher's subs_recs
 ***************************************************************************/
PRIVATE int subs_recs_reserve(gobj_t *publisher)
{
    if(publisher->subs_recs_size < publisher->subs_recs_cap) {
        return 0;
    }
    size_t cap = publisher->subs_recs_cap? publisher->subs_recs_cap*2 : 4;
    subs_rec_t **recs = GBMEM_REALLOC(publisher->subs_recs, cap * sizeof(subs_rec_t *));
    if(!recs) {
        // Error already logged
        return -1;
    }
    publisher->subs_recs = recs;
    publisher->subs_recs_cap = cap;
    return 0;
}

/***************************************************************************
 *  The record of `subs` taken out of the publisher's subs_recs, where it is
 *  at `idx` (the index of `subs` in dl_subscriptions): the reference of the
 *  list is the caller's. NULL, logged, if it is not there.
 ***************************************************************************/
PRIVATE subs_rec_t *subs_recs_take(gobj_t *publisher, size_t idx, json_t *subs)
{
    if(idx >= publisher->subs_recs_size || publisher->subs_recs[idx]->subs != subs) {
        gobj_log_error(publisher, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "record of the subscription not at its index",
            "idx",          "%d", (int)idx,
            "records",      "%d", (int)publisher->subs_recs_size,
            NULL
        );
        return NULL;
    }
    subs_rec_t *rec = publisher->subs_recs[idx];
    memmove(
        &publisher->subs_recs[idx],
        &publisher->subs_recs[idx+1],
        (publisher->subs_recs_size - idx - 1) * sizeof(subs_rec_t *)
    );
    publisher->subs_recs_size--;
    return rec;
}

/***************************************************************************
 *  The records of a destroyed gobj's subscriptions still listed
 ***************************************************************************/
PRIVATE void subs_recs_free(gobj_t *publisher)
{
    for(size_t i = 0; i < publisher->subs_recs_size; i++) {
        subs_rec_decref(publisher->subs_recs[i]);
    }
    GBMEM_FREE(publisher->subs_recs)
    publisher->subs_recs_size = 0;
    publisher->subs_recs_cap = 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t * _create_subscription(
    gobj_t * publisher,
    gobj_event_t event,
    json_t *kw, // not owned
    gobj_t * subscriber)
{
    /*
     *  The dict of subscription_desc, built by hand with its keys in the
     *  order of the table and its defaults: a change of the table is made
     *  here too
     */
    json_t *subs = json_object();
    json_object_set_new_nocheck(subs, "publisher", json_integer((json_int_t)(uintptr_t)publisher));
    json_object_set_new_nocheck(subs, "subscriber", json_integer((json_int_t)(uintptr_t)subscriber));
    json_object_set_new_nocheck(subs, "event", json_integer((json_int_t)(uintptr_t)event));
    json_object_set_new_nocheck(subs, "renamed_event", json_integer(0));
    json_object_set_new_nocheck(subs, "subs_flag", json_integer(0));
    json_object_set_new_nocheck(subs, "__config__", json_null());
    json_object_set_new_nocheck(subs, "__global__", json_null());
    json_object_set_new_nocheck(subs, "__local__", json_null());
    json_object_set_new_nocheck(subs, "__filter__", json_null());
    json_object_set_new_nocheck(subs, "__service__", json_string(""));
    subs_flag_t subs_flag = 0;

    if(kw) {
        json_t *__config__ = kw_get_dict(publisher, kw, "__config__", 0, 0);
        json_t *__global__ = kw_get_dict(publisher, kw, "__global__", 0, 0);
        json_t *__local__ = kw_get_dict(publisher, kw, "__local__", 0, 0);
        json_t *__filter__ = kw_get_dict_value(publisher, kw, "__filter__", 0, 0);
        const char *__service__ = kw_get_str(publisher, kw, "__service__", "", 0);

        if(json_size(__global__)>0) {
            json_t *kw_clone = json_deep_copy(__global__);
            json_object_set_new(subs, "__global__", kw_clone);
        }
        if(json_size(__config__)>0) {
            json_t *kw_clone = json_deep_copy(__config__);
            json_object_set_new(subs, "__config__", kw_clone);

            const char *renamed_event = kw_get_str(
                publisher,
                kw_clone,
                "__rename_event_name__",
                0,
                0
            );
            if(!empty_string(renamed_event)) {
                event_type_t *event_type = gobj_find_event_type(renamed_event, 0, TRUE);
                if(event_type) {
                    json_object_set_new(
                        subs,
                        "renamed_event",
                        json_integer((json_int_t)(uintptr_t)(event_type->event_name))
                    );
                    json_object_del(kw_clone, "__rename_event_name__");
                    subs_flag |= __rename_event_name__;

                    // Get/Create __global__
                    json_t *kw_global = kw_get_dict(publisher, subs, "__global__", 0, 0);
                    if(!kw_global) {
                        kw_global = json_object();
                        json_object_set_new(subs, "__global__", kw_global);
                    }
                    kw_set_dict_value(
                        publisher,
                        kw_global,
                        "__original_event_name__",
                        json_string(event)
                    );
                }
            }

            if(kw_has_key(kw_clone, "__hard_subscription__")) {
                BOOL hard_subscription = kw_get_bool(
                    publisher, kw_clone, "__hard_subscription__", 0, 0
                );
                json_object_del(kw_clone, "__hard_subscription__");
                if(hard_subscription) {
                    subs_flag |= __hard_subscription__;
                }
            }

            if(kw_has_key(kw_clone, "__own_event__")) {
                BOOL own_event= kw_get_bool(publisher, kw_clone, "__own_event__", 0, 0);
                json_object_del(kw_clone, "__own_event__");
                if(own_event) {
                    subs_flag |= __own_event__;
                }
            }
        }

        if(json_size(__local__)>0) {
            json_t *kw_clone = json_deep_copy(__local__);
            json_object_set_new(subs, "__local__", kw_clone);
        }
        if(json_size(__filter__)>0) {
            json_t *kw_clone = json_deep_copy(__filter__);
            json_object_set_new(subs, "__filter__", kw_clone);
        }
        if(!empty_string(__service__)) {
            json_object_set_new(subs, "__service__", json_string(__service__));
        }
    }
    json_object_set_new(subs, "subs_flag", json_integer((json_int_t)subs_flag));

    return subs;
}

/***************************************************************************
 *  The kw to find the subscriptions a (un)subscription `kw` names: `kw` as
 *  _create_subscription() stores it. The three `__config__` keys the
 *  framework reads (__hard_subscription__, __own_event__,
 *  __rename_event_name__) become the subs_flag and are taken out of the
 *  stored `__config__`, and a renamed event adds `__original_event_name__`
 *  to the stored `__global__`: with `kw` as it came, the same kw matched no
 *  subscription, a repeat of it was made twice (the subscriber got each
 *  event twice) and its withdrawal found nothing. Up to 7.25.4 the kw was
 *  compared as it came. A known renamed event is returned in
 *  `*renamed_event`, which _match_subscription() compares: it is what the
 *  subscriber receives, so a plain and a renamed subscription, or two
 *  renames of one event, are two. 7.25.5 dropped it, and a renamed kw
 *  found the plain subscription, and any other rename, as a repeat of
 *  itself. Return a new reference.
 ***************************************************************************/
PRIVATE json_t *_subscription_match_kw(
    gobj_t *publisher,
    gobj_event_t event,
    json_t *kw, // not owned
    gobj_event_t *renamed_event_ // out, NULL when kw does not rename
)
{
    *renamed_event_ = NULL;

    const char *framework_keys[] = {
        "__hard_subscription__", "__own_event__", "__rename_event_name__", 0
    };

    json_t *__config__ = json_object_get(kw, "__config__");
    BOOL has_framework_key = FALSE;
    for(int i=0; framework_keys[i] && json_is_object(__config__); i++) {
        if(json_object_get(__config__, framework_keys[i])) {
            has_framework_key = TRUE;
            break;
        }
    }
    if(!has_framework_key) {
        return json_incref(kw);
    }

    json_t *kw_match = json_deep_copy(kw);
    json_t *config_match = json_object_get(kw_match, "__config__");

    /*
     *  A renamed event that no gclass knows stays in the stored __config__
     */
    const char *renamed_event = json_string_value(
        json_object_get(config_match, "__rename_event_name__")
    );
    event_type_t *renamed_type = empty_string(renamed_event)?
        NULL : gobj_find_event_type(renamed_event, 0, FALSE);
    if(renamed_type) {
        *renamed_event_ = renamed_type->event_name;
        json_object_del(config_match, "__rename_event_name__");
        json_t *global_match = json_object_get(kw_match, "__global__");
        if(event && json_size(global_match) > 0) {
            json_object_set_new(global_match, "__original_event_name__", json_string(event));
        }
    }

    json_object_del(config_match, "__hard_subscription__");
    json_object_del(config_match, "__own_event__");
    return kw_match;
}

/***************************************************************************
 *  What the kw of a (un)subscription asks a subscription to hold
 ***************************************************************************/
PRIVATE void read_subs_match_kw(gobj_t *publisher, json_t *kw, subs_match_kw_t *match)
{
    if(json_is_object(kw) && json_object_size(kw) == 0) {
        /*
         *  An empty kw, the one of most subscriptions (and of every armed
         *  C_TIMER), asks for nothing: the four reads below answer NULL
         */
        match->__config__ = NULL;
        match->__global__ = NULL;
        match->__local__ = NULL;
        match->__filter__ = NULL;
        return;
    }
    match->__config__ = kw_get_dict(publisher, kw, "__config__", 0, 0);
    match->__global__ = kw_get_dict(publisher, kw, "__global__", 0, 0);
    match->__local__ = kw_get_dict(publisher, kw, "__local__", 0, 0);
    match->__filter__ = kw_get_dict_value(publisher, kw, "__filter__", 0, 0);
}

/***************************************************************************
 *  Match subscription
 ***************************************************************************/
PRIVATE BOOL _match_subscription(
    json_t *subs,
    const subs_rec_t *rec,  // its record, or NULL to read the dict
    gobj_t *publisher,
    gobj_event_t event,
    gobj_event_t renamed_event, // NULL: any
    const subs_match_kw_t *match, // what the kw to match asks for
    gobj_t *subscriber
) {
    json_t *__config__ = match->__config__;
    json_t *__global__ = match->__global__;
    json_t *__local__ = match->__local__;
    json_t *__filter__ = match->__filter__;

    if(publisher) {
        gobj_t *publisher_ = rec? rec->publisher :
            (gobj_t *)(uintptr_t)subs_get_int(0, subs, "publisher", KW_REQUIRED);
        if(publisher != publisher_) {
            return FALSE;
        }
    }

    if(subscriber) {
        gobj_t *subscriber_ = rec? rec->subscriber :
            (gobj_t *)(uintptr_t)subs_get_int(0, subs, "subscriber", KW_REQUIRED);
        if(subscriber != subscriber_) {
            return FALSE;
        }
    }

    if(event) {
        gobj_event_t event_ = rec? rec->event :
            (gobj_event_t)(uintptr_t)subs_get_int(0, subs, "event", KW_REQUIRED);
        if(event != event_) {
            return FALSE;
        }
    }

    if(renamed_event) {
        gobj_event_t renamed_event_ = rec? rec->renamed_event :
            (gobj_event_t)(uintptr_t)subs_get_int(0, subs, "renamed_event", 0);
        if(renamed_event != renamed_event_) {
            return FALSE;
        }
    }

    if(json_size(__config__)>0) {
        json_t *kw_config = rec? rec->__config__ : subs_get_dict(subs, "__config__");
        if(json_size(kw_config)>0) {
            if(!json_is_identical(kw_config, __config__)) {
                return FALSE;
            }
        } else {
            return FALSE;
        }
    }
    if(json_size(__global__)>0) {
        json_t *kw_global = rec? rec->__global__ : subs_get_dict(subs, "__global__");
        if(json_size(kw_global)>0) {
            if(!json_is_identical(kw_global, __global__)) {
                return FALSE;
            }
        } else {
            return FALSE;
        }
    }
    if(json_size(__local__)>0) {
        json_t *kw_local = rec? rec->__local__ : subs_get_dict(subs, "__local__");
        if(json_size(kw_local)>0) {
            if(!json_is_identical(kw_local, __local__)) {
                return FALSE;
            }
        } else {
            return FALSE;
        }
    }
    if(json_size(__filter__)>0) {
        json_t *kw_filter = rec? rec->__filter__ : json_object_get(subs, "__filter__");
        if(json_size(kw_filter)>0) {
            if(!json_is_identical(kw_filter, __filter__)) {
                return FALSE;
            }
        } else {
            return FALSE;
        }
    }

    return TRUE;
}

/***************************************************************************
 *  Return a list of subscriptions in the list dl_subs
 *  filtering by matching:
 *      publisher
 *      event,
 *      kw (__config__, __global__, __local__, __filter__),
 *      subscriber
 ***************************************************************************/
PRIVATE json_t * _find_subscriptions(
    json_t *dl_subs,
    subs_rec_t **recs,  // the records of dl_subs, same index, or NULL
    size_t n_recs,
    gobj_t *publisher,
    gobj_event_t event,
    gobj_event_t renamed_event, // NULL: any
    json_t *kw, // owned
    gobj_t *subscriber
) {
    json_t *iter = json_array();
    if(recs && n_recs != json_array_size(dl_subs)) {
        gobj_log_error(publisher, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "the records of the subscriptions are not those of the list",
            "records",      "%d", (int)n_recs,
            "subscriptions","%d", (int)json_array_size(dl_subs),
            NULL
        );
        recs = NULL;
    }

    /*
     *  What kw asks for does not depend on the subscription: read once, not
     *  once per subscription. A kw that is not a dict or a list (each read
     *  logs) is read per subscription, as it always was.
     */
    BOOL kw_readable = json_is_object(kw) || json_is_array(kw);
    subs_match_kw_t match;
    if(kw_readable) {
        read_subs_match_kw(publisher, kw, &match);
    }

    size_t idx; json_t *subs;
    json_array_foreach(dl_subs, idx, subs) {
        if(!kw_readable) {
            read_subs_match_kw(publisher, kw, &match);
        }
        if(_match_subscription(
            subs,
            recs? recs[idx] : NULL,
            publisher,
            event,
            renamed_event,
            &match,
            subscriber
        )) {
            json_array_append(iter, subs);
        }
    }

    KW_DECREF(kw)
    return iter;
}

/***************************************************************************
 *  Find idx of the subscription `subs` itself in dl_subs, -1 not found.
 *  Up to 7.25.20 it was the first entry whose fields matched `subs`: a
 *  subscription already removed took a live one that matched it (a plain
 *  one matches every other of its event and subscriber).
 ***************************************************************************/
PRIVATE int _get_subs_idx(
    json_t *dl_subs,
    json_t *subs // NOT owned
) {
    /*
     *  Walked from its two ends at once: the subscription withdrawn is very
     *  often the last one made (a timer armed and disarmed for one frame),
     *  or one of the oldest, and the list of a yuno with thousands of armed
     *  timers is that long. A subscription is in a list once.
     */
    size_t head = 0;
    size_t tail = json_array_size(dl_subs);
    while(head < tail) {
        tail--;
        if(json_array_get(dl_subs, tail) == subs) {
            return (int)tail;
        }
        if(head < tail) {
            if(json_array_get(dl_subs, head) == subs) {
                return (int)head;
            }
            head++;
        }
    }

    return -1;
}

/***************************************************************************
 *  The subscriptions of `subscriber` to `publisher` that match, in the
 *  order they were made.
 *
 *  A subscription is in two lists: the publisher's dl_subscriptions and the
 *  subscriber's dl_subscribings. It is appended to both when it is made and
 *  removed from both when it goes, so the subscriptions of one pair are the
 *  same ones, in the same order, in the two lists: the shorter one is
 *  walked. Up to 7.33.0 it was always the publisher's, and the yuno holds
 *  one subscription per armed C_TIMER: arming a timer and disarming it
 *  walked all of them, twice.
 ***************************************************************************/
PRIVATE json_t *_find_pair_subscriptions(
    gobj_t *publisher,
    gobj_event_t event,
    gobj_event_t renamed_event, // NULL: any
    json_t *kw, // owned
    gobj_t *subscriber
) {
    if(json_array_size(subscriber->dl_subscribings) <
            json_array_size(publisher->dl_subscriptions)) {
        return _find_subscriptions(
            subscriber->dl_subscribings,
            NULL,
            0,
            publisher,
            event,
            renamed_event,
            kw, // owned
            subscriber
        );
    }
    return _find_subscriptions(
        publisher->dl_subscriptions,
        publisher->subs_recs,
        publisher->subs_recs_size,
        publisher,
        event,
        renamed_event,
        kw, // owned
        subscriber
    );
}

/***************************************************************************
 *  Delete subscription in publisher and subscriber.
 *  Return 0 removed, -1 a hard one kept (only `force` removes it), 1 it
 *  was not there any more: already removed, as a stale reference is, or by
 *  the mt_subscription_deleted() of an earlier entry of the same list. The
 *  caller says which is an error.
 ***************************************************************************/
PRIVATE int _delete_subscription(
    gobj_t * gobj,
    json_t *subs, // not owned
    BOOL force,
    BOOL not_inform
) {
    gobj_t *publisher = (gobj_t *)(uintptr_t)subs_get_int(gobj, subs, "publisher", KW_REQUIRED);
    gobj_t *subscriber = (gobj_t *)(uintptr_t)subs_get_int(gobj, subs, "subscriber", KW_REQUIRED);
    gobj_event_t event = (gobj_event_t)(uintptr_t)subs_get_int(gobj, subs, "event", KW_REQUIRED);
    subs_flag_t subs_flag = (subs_flag_t)subs_get_int(gobj, subs, "subs_flag", KW_REQUIRED);
    BOOL hard_subscription = (subs_flag & __hard_subscription__)?1:0;

    /*-------------------------------------------------*
     *  A subscription removed has its pointers zeroed (below): one from a
     *  stale list, which may outlive its publisher, is never followed.
     *  Up to 7.25.20 the publisher was read out of it, freed memory once
     *  the publisher was destroyed.
     *-------------------------------------------------*/
    if(!publisher || !subscriber) {
        return 1;
    }

    /*-------------------------------*
     *  Check if hard subscription
     *-------------------------------*/
    if(hard_subscription) {
        if(!force) {
            return -1;
        }
    }

    BOOL trace = __trace_gobj_subscriptions__(subscriber) || __trace_gobj_subscriptions__(publisher);

    /*-------------------------------------------------*
     *  A subscription already removed is not informed
     *-------------------------------------------------*/
    int idx = _get_subs_idx(publisher->dl_subscriptions, subs);
    if(idx < 0) {
        if(trace) {
            trace_machine(
                "💜💜👎 unsubscribing event '%s': publisher %s, subscriber %s, ALREADY REMOVED",
                event?event:"",
                gobj_short_name(publisher),
                gobj_short_name(subscriber)
            );
        }
        return 1;
    }

    /*-----------------------------*
     *          Trace
     *-----------------------------*/
    if(trace) {
        trace_machine(
            "💜💜👎 unsubscribing event '%s': publisher %s, subscriber %s",
            event?event:"",
            gobj_short_name(publisher),
            gobj_short_name(subscriber)
        );

        if(__trace_gobj_ev_kw__(subscriber) || __trace_gobj_ev_kw__(publisher)) {
            gobj_trace_json_masked(  // a __filter__ / __config__ may carry a credential
                gobj,
                subs,
                "💜💜👎 unsubscribing event '%s': publisher %s, subscriber %s",
                event?event:"",
                gobj_short_name(publisher),
                gobj_short_name(subscriber)
            );
        }
    }

    /*------------------------------------------------*
     *      Inform (BEFORE) of subscription removed
     *------------------------------------------------*/
    if(!(publisher->obflag & obflag_destroyed)) {
        if(!not_inform) {
            if(publisher->gclass->gmt->mt_subscription_deleted) {
                publisher->gclass->gmt->mt_subscription_deleted(
                    publisher,
                    subs
                );
                /*
                 *  The method may have withdrawn other subscriptions, or
                 *  this one: its index is looked for again
                 */
                idx = _get_subs_idx(publisher->dl_subscriptions, subs);
            }
        }
    }

    /*--------------------------------*
     *      Delete subscription
     *--------------------------------*/
    json_incref(subs);  // alive until its pointers are zeroed, below
    subs_rec_t *rec = NULL;

    if(idx >= 0) {
        if(json_array_remove(publisher->dl_subscriptions, (size_t)idx)<0) {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "json_array_remove() subscriptions FAILED",
                NULL
            );
        } else {
            rec = subs_recs_take(publisher, (size_t)idx, subs);    // NULL logged
        }
    } else {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "subscription in publisher not found",
            NULL
        );
        gobj_trace_json_masked(gobj, subs, "subscription in publisher not found");
    }

    idx = _get_subs_idx(subscriber->dl_subscribings, subs);
    if(idx >= 0) {
        if(json_array_remove(subscriber->dl_subscribings, (size_t)idx)<0) {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "json_array_remove() subscribings FAILED",
                NULL
            );
        }
    } else {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "subscription in subscriber not found",
            NULL
        );
        gobj_trace_json_masked(gobj, subs, "subscription in subscriber not found");
    }

    /*
     *  Whoever still holds it (a list of gobj_find_subscriptions(), a
     *  publication in progress) holds no pointer to a gobj that may go
     */
    json_object_set_new(subs, "publisher", json_integer(0));
    json_object_set_new(subs, "subscriber", json_integer(0));
    if(rec) {
        rec->publisher = NULL;
        rec->subscriber = NULL;
        subs_rec_decref(rec);   // the reference of the list
    }
    JSON_DECREF(subs)   // the reference taken above
    return 0;
}

/***************************************************************************
 *  Subscribe to an event
 *
 *  event is only one event (not a string list like ginsfsm).
 *
 *  See .h

 ***************************************************************************/
PUBLIC json_t *gobj_subscribe_event( // return not yours
    hgobj publisher_,
    gobj_event_t event,
    json_t *kw,
    hgobj subscriber_)
{
    gobj_t * publisher = publisher_;
    gobj_t * subscriber = subscriber_;

    if(kw == NULL) {
        kw = json_object();
    }

    /*---------------------*
     *  Check something
     *---------------------*/
    if(!publisher) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "publisher NULL",
            "event",        "%s", event,
            NULL
        );
        JSON_DECREF(kw)
        return 0;
    }
    if(!subscriber) {
        gobj_log_error(publisher, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "subscriber NULL",
            "event",        "%s", event,
            NULL
        );
        JSON_DECREF(kw)
        return 0;
    }

    const char *key; json_t *v;
    json_object_foreach(kw, key, v) {
        if(!(strcmp(key, "__config__")==0 ||
            strcmp(key, "__global__")==0 ||
            strcmp(key, "__local__")==0 ||
            strcmp(key, "__filter__")==0 ||
            strcmp(key, "__service__")==0
        )) {
            gobj_log_warning(publisher, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "key ignored in subscription",
                "key",          "%s", key,
                "event",        "%s", event,
                NULL
            );
        }
    }

    /*--------------------------------------------------------------*
     *  Event must be in output event list
     *  You can avoid this with gcflag_no_check_output_events flag
     *--------------------------------------------------------------*/
    if(!empty_string(event)) {
        if(!gobj_has_output_event(publisher, event, EVF_OUTPUT_EVENT)) {
            if(!(publisher->gclass->gclass_flag & gcflag_no_check_output_events)) {
                gobj_log_error(publisher, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_PARAMETER,
                    "msg",          "%s", "event NOT in output event list",
                    "event",        "%s", event,
                    "gclass",       "%s", gobj_gclass_name(publisher),
                    NULL
                );
                KW_DECREF(kw)
                return 0;
            }
        }
    } else {
        event = NULL;  // In C use NULL, in JS or others use ""
    }

    /*-------------------------------------------------*
     *  AUTHZ of EVF_AUTHZ_SUBSCRIBE is not checked here: an internal
     *  subscription is never gated, and the external ones all enter through
     *  C_IEVENT_SRV, which checks them before calling this (gated by the
     *  yuno's `enable_subscription_authz`, see is_subscription_authorized()).
     *-------------------------------------------------*/

    /*------------------------------*
     *  Find repeated subscription
     *------------------------------*/
    gobj_event_t renamed_event = NULL;
    json_t *kw_match = _subscription_match_kw(publisher, event, kw, &renamed_event);
    json_t *dl_subs = _find_pair_subscriptions(
        publisher,
        event,
        renamed_event,
        kw_match, // owned
        subscriber
    );

    /*
     *  A HARD subscription that matches stays, and it is the answer: only
     *  gobj_unsubscribe_list() with force removes it, so it cannot be
     *  overridden. Up to 7.25.4 the override below left it in place
     *  silently and made a second one.
     */
    size_t idx_hard; json_t *subs_hard = 0;
    json_array_foreach(dl_subs, idx_hard, subs_hard) {
        subs_flag_t subs_flag_ = (subs_flag_t)kw_get_int(
            publisher, subs_hard, "subs_flag", 0, KW_REQUIRED
        );
        if(subs_flag_ & __hard_subscription__) {
            break;
        }
        subs_hard = 0;
    }
    /*
     *  A repeat is the caller's (a documented override), not a broken
     *  invariant: no stack, and the kw capped. Up to 7.25.4 it carried the
     *  stack and the whole kw, for a subscription of a peer as big as its
     *  frame.
     */
    char kw_dump[256];
    if(subs_hard || json_array_size(dl_subs) > 0) {
        memset(kw_dump, 0, sizeof(kw_dump));
        json_dumpb(kw, kw_dump, sizeof(kw_dump)-1, JSON_COMPACT);
    }
    if(subs_hard) {
        gobj_log_warning(publisher, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Hard subscription REPEATED, the one there is kept and returned",
            "event",        "%s", event,
            "kw",           "%s", kw_dump,
            "publisher",    "%s", gobj_full_name(publisher),
            "subscriber",   "%s", gobj_full_name(subscriber),
            NULL
        );
        JSON_DECREF(dl_subs)    // subs_hard stays in publisher->dl_subscriptions
        JSON_DECREF(kw)
        return subs_hard;
    }

    if(json_array_size(dl_subs) > 0) {
        gobj_log_warning(publisher, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "subscription(s) REPEATED, will be deleted and override",
            "event",        "%s", event,
            "kw",           "%s", kw_dump,
            "publisher",    "%s", gobj_full_name(publisher),
            "subscriber",   "%s", gobj_full_name(subscriber),
            NULL
        );
        gobj_unsubscribe_list(publisher, json_incref(dl_subs), FALSE);
    }
    JSON_DECREF(dl_subs)

    /*-----------------------------*
     *  Create subscription
     *-----------------------------*/
    json_t *subs = _create_subscription(
        publisher,
        event,
        kw,  // not owned
        subscriber
    );
    if(!subs) {
        gobj_log_error(publisher, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "_create_subscription() FAILED",
            "event",        "%s", event,
            "publisher",    "%s", gobj_full_name(publisher),
            "subscriber",   "%s", gobj_full_name(subscriber),
            NULL
        );
        JSON_DECREF(kw)
        return 0;
    }

    /*
     *  Its record (see subs_rec_t), made before it is listed, so that the
     *  list and the records stay index for index
     */
    subs_rec_t *rec = subs_rec_create(publisher, subs);
    if(!rec || subs_recs_reserve(publisher) < 0) {
        gobj_log_error(publisher, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MEMORY,
            "msg",          "%s", "record of the subscription FAILED",
            "event",        "%s", event,
            "publisher",    "%s", gobj_full_name(publisher),
            "subscriber",   "%s", gobj_full_name(subscriber),
            NULL
        );
        if(rec) {
            subs_rec_decref(rec);
        }
        JSON_DECREF(subs)
        JSON_DECREF(kw)
        return 0;
    }

    if(json_array_append(publisher->dl_subscriptions, subs)<0) {
        gobj_log_error(publisher, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "json_array_append(subscriptions) FAILED",
            "event",        "%s", event,
            "publisher",    "%s", gobj_full_name(publisher),
            "subscriber",   "%s", gobj_full_name(subscriber),
            NULL
        );
        subs_rec_decref(rec);
    } else {
        publisher->subs_recs[publisher->subs_recs_size++] = rec;
    }
    if(json_array_append(subscriber->dl_subscribings, subs)<0) {
        gobj_log_error(publisher, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "json_array_append(subscribings) FAILED",
            "event",        "%s", event,
            "publisher",    "%s", gobj_full_name(publisher),
            "subscriber",   "%s", gobj_full_name(subscriber),
            NULL
        );
    }

    /*-----------------------------*
     *          Trace
     *-----------------------------*/
    BOOL trace = __trace_gobj_subscriptions__(subscriber) || __trace_gobj_subscriptions__(publisher);
    if(trace) {
        trace_machine(
            "💜💜👍 subscribing event '%s': publisher %s, subscriber %s",
            event?event:"",
            gobj_short_name(publisher),
            gobj_short_name(subscriber)
        );

        if(kw && json_object_size(kw)) {
            if(__trace_gobj_ev_kw__(subscriber) || __trace_gobj_ev_kw__(publisher)) {
                gobj_trace_json_masked(  // a __filter__ / __config__ may carry a credential
                    publisher,
                    subs,
                    "💜💜👍 subscribing event '%s': publisher %s, subscriber %s",
                    event?event:"",
                    gobj_short_name(publisher),
                    gobj_short_name(subscriber)
                );
            }
        }
    }

    /*--------------------------------*
     *      Inform new subscription
     *--------------------------------*/
    if(publisher->gclass->gmt->mt_subscription_added) {
        int result = publisher->gclass->gmt->mt_subscription_added(
            publisher,
            subs
        );
        if(result < 0) {
            /*
             *  Refused (the publisher says why). The reference of the
             *  creation goes with it: up to 7.25.20 subs was set to 0 before
             *  its decref, and every refused subscription leaked.
             */
            _delete_subscription(publisher, subs, TRUE, TRUE);
            JSON_DECREF(subs)
            JSON_DECREF(kw)
            return 0;
        }
    }

    json_decref(subs);  // it stays in the two lists: the return is not yours
    json_decref(kw);
    return subs;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int gobj_unsubscribe_event(
    hgobj publisher_,
    gobj_event_t event,
    json_t *kw,
    hgobj subscriber_)
{
    gobj_t *publisher = publisher_;
    gobj_t *subscriber = subscriber_;

    if(kw == NULL) {
        kw = json_object();
    }

    /*---------------------*
     *  Check something
     *---------------------*/
    if(!publisher) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "publisher NULL",
            "event",        "%s", event,
            NULL
        );
        KW_DECREF(kw)
        return -1;
    }
    if(!subscriber) {
        gobj_log_error(publisher, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "subscriber NULL",
            "event",        "%s", event,
            NULL
        );
        KW_DECREF(kw)
        return -1;
    }

    const char *key; json_t *v;
    json_object_foreach(kw, key, v) {
        if(!(strcmp(key, "__config__")==0 ||
            strcmp(key, "__global__")==0 ||
            strcmp(key, "__local__")==0 ||
            strcmp(key, "__filter__")==0 ||
            strcmp(key, "__service__")==0
        )) {
            gobj_log_warning(publisher, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "key ignored in subscription",
                "key",          "%s", key,
                "event",        "%s", event,
                NULL
            );
        }
    }

    /*--------------------------------------------------------------*
     *  Event must be in output event list
     *  You can avoid this with gcflag_no_check_output_events flag
     *--------------------------------------------------------------*/
    if(!empty_string(event)) {
        if(!gobj_has_output_event(publisher, event, EVF_OUTPUT_EVENT)) {
            if(!(publisher->gclass->gclass_flag & gcflag_no_check_output_events)) {
                gobj_log_error(publisher, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_PARAMETER,
                    "msg",          "%s", "event NOT in output event list",
                    "event",        "%s", event,
                    "gclass",       "%s", gobj_gclass_name(publisher),
                    NULL
                );
                KW_DECREF(kw)
                return 0;
            }
        }
    } else {
        event = NULL;  // In C use NULL, in JS or others use ""
    }

    /*-----------------------------*
     *      Find subscription
     *-----------------------------*/
    gobj_event_t renamed_event = NULL;
    json_t *kw_match = _subscription_match_kw(publisher, event, kw, &renamed_event);
    json_t *dl_subs = _find_pair_subscriptions(
        publisher,
        event,
        renamed_event,
        kw_match, // owned
        subscriber
    );
    int deleted = 0;
    int kept_hard = 0;
    int already_removed = 0;

    size_t idx; json_t *subs;
    json_array_foreach(dl_subs, idx, subs) {
        int ret = _delete_subscription(publisher, subs, FALSE, FALSE);
        if(ret == 0) {
            deleted++;
        } else if(ret < 0) {
            kept_hard++;    // a hard subscription goes only with force
        } else {
            /*
             *  Withdrawn meanwhile, by the mt_subscription_deleted() of an
             *  entry before it: gone, as asked, and no hard one kept
             */
            already_removed++;
        }
    }

    if(kept_hard) {
        /*
         *  Up to 7.25.4 it was counted as removed, and nothing said it was not
         */
        gobj_log_warning(publisher, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Hard subscription not removed, only gobj_unsubscribe_list() with force removes it",
            "event",        "%s", event,
            "hard",         "%d", kept_hard,
            "publisher",    "%s", gobj_full_name(publisher),
            "subscriber",   "%s", gobj_full_name(subscriber),
            NULL
        );
    } else if(!deleted && !already_removed) {
        gobj_log_error(publisher, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "No subscription found",
            "event",        "%s", event,
            "publisher",    "%s", gobj_full_name(publisher),
            "subscriber",   "%s", gobj_full_name(subscriber),
            NULL
        );
        gobj_trace_json_masked(publisher, kw, "No subscription found");
    }

    JSON_DECREF(dl_subs)
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Unsubscribe a list of subscription hsdata
 ***************************************************************************/
PUBLIC int gobj_unsubscribe_list(
    hgobj gobj,
    json_t *dl_subs, // owned
    BOOL force  // delete hard_subscription subs too
)
{
    json_t *dl = json_copy(dl_subs);

    int already_removed = 0;
    size_t idx; json_t *subs=0;
    json_array_foreach(dl, idx, subs) {
        if(_delete_subscription(gobj, subs, force, FALSE) > 0) {
            already_removed++;
        }
    }
    if(already_removed) {
        /*
         *  A stale reference, or one the mt_subscription_deleted() of an
         *  entry before it withdrew: nothing to remove, and no live
         *  subscription is taken in its place
         */
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Subscription(s) already removed, nothing to remove",
            "count",        "%d", already_removed,
            "gobj",         "%s", gobj_full_name(gobj),
            NULL
        );
    }
    JSON_DECREF(dl_subs)
    JSON_DECREF(dl)
    return 0;
}

/***************************************************************************
 *  The first subscriber that a publication of `event` by `publisher` would
 *  reach and that does not take the event in its current state (no action
 *  for it there, no mt_inject_event): gobj_send_event() would answer it
 *  "Event NOT DEFINED in state", an ERROR with a stack. NULL when no one
 *  refuses it, and when another subscriber takes it: that one is not to lose
 *  its event (up to 7.44.5 one that refused it was enough). NULL also when
 *  it cannot be told before publishing (a hook of the publisher that decides
 *  the publication, a subscription with a __filter__).
 *
 *  For a gclass that publishes again what a PEER sent (C_IOGATE): an
 *  event of a peer that the yuno does not take now is the peer's fault,
 *  to be refused at the frontier, while the same event sent by our own
 *  code stays the loud error it is. No allocation: pointer compares over
 *  the subscriptions and the actions of each one's state.
 *  A COPY of the delivery rules of gobj_publish_event(): a change of those
 *  rules is made here too.
 ***************************************************************************/
PUBLIC hgobj gobj_find_subscriber_refusing_event(
    hgobj publisher_,
    gobj_event_t event
)
{
    gobj_t *publisher = publisher_;
    if(!publisher || empty_string(event)) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "publisher or event NULL",
            NULL
        );
        return NULL;
    }

    const GMETHODS *gmt = publisher->gclass->gmt;
    if(gmt->mt_publish_event ||
        gmt->mt_publication_pre_filter ||
        gmt->mt_publication_filter
    ) {
        return NULL;
    }

    hgobj refusing = NULL;
    for(size_t idx = 0; idx < publisher->subs_recs_size; idx++) {
        const subs_rec_t *rec = publisher->subs_recs[idx];
        gobj_t *subscriber = rec->subscriber;
        if(!(subscriber && !(subscriber->obflag & (obflag_destroying|obflag_destroyed)))) {
            continue;
        }

        gobj_event_t event_ = rec->event;
        if(!(empty_string(event_) || event_ == event)) {
            continue;
        }

        if(json_size(rec->__filter__)>0) {
            return NULL;    // it can be for this one
        }

        event_type_t *ev_ = gobj_event_type(subscriber, event, TRUE);
        if(ev_ && (ev_->event_flag & EVF_SYSTEM_EVENT) &&
            !gobj_has_event(subscriber, ev_->event_name, 0)
        ) {
            continue;   // not sent to it
        }

        gobj_event_t event_name = rec->renamed_event;
        if(empty_string(event_name)) {
            event_name = event;
        }

        if(!subscriber->current_state) {
            continue;   // gobj_send_event() says it
        }
        if(_find_event_action(subscriber->current_state, event_name)) {
            return NULL;
        }
        if(subscriber->gclass->gmt->mt_inject_event) {
            return NULL;
        }
        if(!refusing) {
            refusing = subscriber;
        }
    }

    return refusing;
}

/***************************************************************************
 *  Return list of subscriptions in the publisher gobj,
 *  filtering by matching:
 *      event,
 *      kw (__config__, __global__, __local__, __filter__),
 *      subscriber
 ***************************************************************************/
PUBLIC json_t *gobj_find_subscriptions(
    hgobj gobj_,
    gobj_event_t event,
    json_t *kw,
    hgobj subscriber)
{
    gobj_t * publisher = gobj_;
    if(kw == NULL) {
        kw = json_object();
    }
    return _find_subscriptions(
        publisher->dl_subscriptions,
        publisher->subs_recs,
        publisher->subs_recs_size,
        gobj_,
        event,
        NULL,
        kw,
        subscriber
    );
}

/***************************************************************************
 *  Return a list of subscribings
 *  filtering by matching:
 *      event,
 *      kw (__config__, __global__, __local__, __filter__),
 *      subscriber
 ***************************************************************************/
PUBLIC json_t *gobj_find_subscribings(
    hgobj gobj_,
    gobj_event_t event,
    json_t *kw,             // kw (__config__, __global__, __local__, __filter__)
    hgobj publisher
)
{
    gobj_t * gobj = gobj_;
    if(kw == NULL) {
        kw = json_object();
    }
    return _find_subscriptions(
        gobj->dl_subscribings,
        NULL,
        0,
        publisher,
        event,
        NULL,
        kw,
        gobj
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *get_subs_info(hgobj gobj, json_t *sub)
{
    json_t *jn_sub = json_object();

    hgobj publisher = (hgobj)(uintptr_t)kw_get_int(gobj, sub, "publisher", 0, 0);
    hgobj subscriber = (hgobj)(uintptr_t)kw_get_int(gobj, sub, "subscriber", 0, 0);
    gobj_event_t event = (gobj_event_t)(uintptr_t)kw_get_int(gobj, sub, "event", 0, 0);
    gobj_event_t renamed_event = (gobj_event_t)(uintptr_t)kw_get_int(gobj, sub, "renamed_event", 0, 0);
    json_int_t subs_flag = kw_get_int(gobj, sub, "subs_flag", 0, 0);
    json_t *__config__ = kw_get_dict(gobj, sub, "__config__", 0, 0);
    json_t *__global__ = kw_get_dict(gobj, sub, "__global__", 0, 0);
    json_t *__local__ = kw_get_dict(gobj, sub, "__local__", 0, 0);
    json_t *__filter__ = kw_get_dict_value(gobj, sub, "__filter__", 0, 0);
    const char *__service__ = kw_get_str(gobj, sub, "__service__", "", 0);

    json_object_set_new(jn_sub, "event", event?json_string(event):json_null());
    json_object_set_new(jn_sub, "publisher", json_string(gobj_short_name(publisher)));
    json_object_set_new(jn_sub, "subscriber", json_string(gobj_short_name(subscriber)));
    json_object_set_new(jn_sub, "renamed_ev", renamed_event?json_string(renamed_event):json_null());
    json_object_set_new(jn_sub, "flag", json_integer(subs_flag));

    json_object_set(jn_sub, "__config__", __config__?__config__:json_null());
    json_object_set(jn_sub, "__global__", __global__?__global__:json_null());
    json_object_set(jn_sub, "__local__", __local__?__local__:json_null());
    json_object_set(jn_sub, "__filter__", __filter__?__filter__:json_null());

    json_object_set_new(jn_sub, "__service__", json_string(__service__));

    return jn_sub;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *gobj_list_subscriptions(
    hgobj gobj,
    gobj_event_t event,
    json_t *kw,             // kw (__config__, __global__, __local__)
    hgobj subscriber
) {
    json_t *jn_subscriptions = json_array();

    json_t *subscriptions = gobj_find_subscriptions( // Return is YOURS
        gobj,
        event,      // event,
        kw,         // kw (__config__, __global__, __local__)
        subscriber  // subscriber
    );
    int idx; json_t *sub;
    json_array_foreach(subscriptions, idx, sub) {
      	json_t *jn_sub = get_subs_info(gobj, sub);
        json_array_append_new(jn_subscriptions, jn_sub);
    }
    JSON_DECREF(subscriptions)

    return jn_subscriptions;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *gobj_list_subscribings(
    hgobj gobj,
    gobj_event_t event,
    json_t *kw,             // kw (__config__, __global__, __local__)
    hgobj subscriber
) {
    json_t *jn_subscribings = json_array();

    json_t *subscribings = gobj_find_subscribings( // Return is YOURS
        gobj,
        event,      // event,
        kw,         // kw (__config__, __global__, __local__)
        subscriber  // subscriber
    );
    int idx; json_t *sub;
    json_array_foreach(subscribings, idx, sub) {
      	json_t *jn_sub = get_subs_info(gobj, sub);
        json_array_append_new(jn_subscribings, jn_sub);
    }
    JSON_DECREF(subscribings)

    return jn_subscribings;
}

/***************************************************************************
 *  Return the sum of returns of gobj_send_event
 *  state_changed_has_audience() repeats the rules of who is delivered an
 *  EV_STATE_CHANGED: a change of them here is made there too.
 ***************************************************************************/
PUBLIC int gobj_publish_event(
    hgobj publisher_,
    gobj_event_t event,
    json_t *kw)
{
    gobj_t * publisher = publisher_;

#ifdef CONFIG_DEBUG_PRINT_YEV_LOOP_TIMES
    if(measuring_cur_type) {
        MT_PRINT_TIME(yev_time_measure, "⏩ gobj_publish_event()");
    }
#endif

    if(!kw) {
        kw = json_object();
    }

    /*---------------------*
     *  Check something
     *---------------------*/
    if(!publisher) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gobj NULL",
            NULL
        );
        KW_DECREF(kw)
        return -1;
    }
    if(publisher->obflag & obflag_destroyed) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gobj DESTROYED",
            NULL
        );
        KW_DECREF(kw)
        return -1;
    }
    if(empty_string(event)) {
        gobj_log_error(publisher, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "event EMPTY",
            NULL
        );
        KW_DECREF(kw)
        return -1;
    }

    /*--------------------------------------------------------------*
     *  Event must be in output event list
     *  You can avoid this with gcflag_no_check_output_events flag
     *--------------------------------------------------------------*/
    event_type_t *ev = gobj_event_type(publisher, event, TRUE);
    if(!(ev && ev->event_flag & (EVF_SYSTEM_EVENT|EVF_OUTPUT_EVENT))) {
        /*
         *  HACK ev can be null,
         *  there are gclasses like c_iogate that are intermediate of other events.
         */
        if(!(publisher->gclass->gclass_flag & gcflag_no_check_output_events)) {
            gobj_log_error(publisher, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "event NOT in output event list",
                "event",        "%s", event,
                "gclass",       "%s", gobj_gclass_name(publisher),
                NULL
            );
            KW_DECREF(kw)
            return -1;
        }
    }

    BOOL tracea = (__trace_gobj_subscriptions__(publisher) || is_machine_tracing(publisher, event)) &&
        !is_machine_not_tracing(publisher, event);
    if(tracea) {
        if(trace_machine_format==1) {
            trace_machine("🔝🔝 %s%s%s %s%s %s%s%s",
                On_Black BBlue,
                event?event:"",
                Color_Off,
                (!publisher->running)?"!!":"",
                gobj_short_name(publisher),
                On_Black RGreen,
                publisher->current_state->state_name,
                Color_Off
            );
        } else {
            trace_machine("🔝🔝 mach(%s%s), st: %s, ev: %s%s%s",
                (!publisher->running)?"!!":"",
                gobj_short_name(publisher),
                publisher->current_state->state_name,
                On_Black BBlue,
                event?event:"",
                Color_Off
            );
        }
        if(__trace_gobj_ev_kw__(publisher)) {
            if(json_object_size(kw)) {
                gobj_trace_json_masked(publisher, kw, "kw publish event %s", event?event:"");
            }
        }
    }

    /*----------------------------------------------------------*
     *  Own publication method
     *  Return:
     *     -1  broke                        -> return
     *      0  continue without publish     -> return
     *      1  publish and continue         -> continue below
     *----------------------------------------------------------*/
    if(publisher->gclass->gmt->mt_publish_event) {
        int topublish = publisher->gclass->gmt->mt_publish_event(
            publisher,
            event,
            kw  // not owned
        );
        if(topublish<=0) {
            KW_DECREF(kw)
            return topublish;
        }
    }

    /*--------------------------------------------------------------*
     *      Default publication method
     *--------------------------------------------------------------*/
    dispatch_frame_t frame;
    push_dispatch_frame(&frame, publisher, event, FRAME_PUBLICATION);

    /*
     *  The records of the subscriptions, each one held: one removed meanwhile
     *  has its subscriber zeroed and is skipped, one added meanwhile is not
     *  in this publication.
     */
    subs_rec_t *recs_on_stack[SUBS_RECS_ON_STACK];
    subs_rec_t **recs = recs_on_stack;
    size_t n_recs = publisher->subs_recs_size;
    if(n_recs > SUBS_RECS_ON_STACK) {
        recs = GBMEM_MALLOC(n_recs * sizeof(subs_rec_t *));
        if(!recs) {
            // Error already logged
            recs = recs_on_stack;
            n_recs = 0;
        }
    }
    for(size_t i = 0; i < n_recs; i++) {
        recs[i] = publisher->subs_recs[i];
        recs[i]->refs++;
    }

    int sent_count = 0;
    int ret = 0;
    for(size_t idx = 0; idx < n_recs; idx++) {
        subs_rec_t *rec = recs[idx];
        json_t *subs = rec->subs;
        /*-------------------------------------*
         *  Pre-filter
         *  kw NOT owned! you can modify the publishing kw
         *  Return:
         *     -1  broke
         *      0  continue without publish
         *      1  continue to publish
         *-------------------------------------*/
        if(publisher->gclass->gmt->mt_publication_pre_filter) {
            int topublish = publisher->gclass->gmt->mt_publication_pre_filter(
                publisher,
                subs,
                event,
                kw  // not owned
            );
            if(topublish<0) {
                break;
            } else if(topublish==0) {
                continue;
            }
        }
        gobj_t *subscriber = rec->subscriber;
        if(!(subscriber && !(subscriber->obflag & (obflag_destroying|obflag_destroyed)))) {
            continue;
        }

        /*
         *  Check if event null or event in event_list
         */
        subs_flag_t subs_flag = (subs_flag_t)rec->subs_flag;

        gobj_event_t event_ = rec->event;

        if(empty_string(event_) || event_ == event) { // WARNING old strcasecmp(event_, event)==0
            json_t *__config__ = rec->__config__;
            json_t *__global__ = rec->__global__;
            json_t *__local__ = rec->__local__;
            json_t *__filter__ = rec->__filter__;

            /*
             *  Check renamed_event
             */
            gobj_event_t event_name = rec->renamed_event;
            if(empty_string(event_name)) {
                event_name = event;
            }

            /*-------------------------------------*
             *  User filter method or filter parameter
             *  Return:
             *     -1  (broke),
             *      0  continue without publish,
             *      1  continue and publish
             *-------------------------------------*/
            int topublish = 1;
            if(publisher->gclass->gmt->mt_publication_filter) {
                topublish = publisher->gclass->gmt->mt_publication_filter(
                    publisher,
                    event,
                    kw,  // not owned
                    subscriber
                );
            } else if(json_size(__filter__)>0) {
                topublish = kw_match_simple(kw, json_incref(__filter__));
                if(tracea) {
                    trace_machine(
                        "💜💜🔄%s publishing with filter, event '%s' (%s): publisher %s, subscriber %s",
                        topublish?"👍":"👎",
                        event?event:"",
                        event_name?event_name:"",
                        gobj_short_name(publisher),
                        gobj_short_name(subscriber)
                    );
                    gobj_trace_json_masked(
                        publisher,
                        __filter__,
                        "💜💜🔄%s publishing with filter, event '%s' (%s): publisher %s, subscriber %s",
                        topublish?"👍":"👎",
                        event?event:"",
                        event_name?event_name:"",
                        gobj_short_name(publisher),
                        gobj_short_name(subscriber)
                    );
                }
            }

            if(topublish<0) {
                break;
            } else if(topublish==0) {
                /*
                 *  Must not be published
                 *  Next subs
                 */
                continue;
            }

            /*
             *  Check if System event: don't send it if subscriber has not it
             */
            event_type_t *ev_ = gobj_event_type(subscriber, event, TRUE);
            if(ev_) {
                if(ev_->event_flag & EVF_SYSTEM_EVENT) {
                    if(!gobj_has_event(subscriber, ev_->event_name, 0)) {
                        continue;
                    }
                }
            }

            /*
             *  One kw for every subscriber, unless this subscription rewrites
             *  it (__local__ removes keys, __global__ adds them): then it gets
             *  a twin of its own, as it did up to v6, so what one
             *  subscription removes or adds reaches no other subscriber, nor
             *  the publisher, nor the __filter__ of the next subscription.
             *  Up to 7.25.4 the kw was shared always, and a remote peer's
             *  subscription forged or stripped the event of everybody after
             *  it. Both touch only the TOP level, so the twin is only that
             *  (kw_twin(): the values shared, the binary fields increfed);
             *  a receiver that changes a nested value in place copies that
             *  value first (C_IEVENT_SRV its __md_iev__).
             */
            json_t *kw2publish = 0;
            if(json_size(__local__)>0 || json_size(__global__)>0) {
                kw2publish = kw_twin(publisher, kw);
                if(!kw2publish) {
                    // Error already logged
                    continue;
                }
            } else {
                kw2publish = kw_incref(kw);
            }

            /*
             *  Remove local keys
             */
            if(json_size(__local__)>0) {
                kw_pop(kw2publish,
                    __local__ // not owned
                );
            }

            /*
             *  Apply transformation filters
             *   TODO review, I think it was used only from c_agent
             */
            if(json_size(__config__)>0) {
//                json_t *jn_trans_filters = kw_get_dict_value(
//                    publisher, __config__, "__trans_filter__", 0, 0
//                );
//                if(jn_trans_filters) {
//                    kw2publish = apply_trans_filters(publisher, kw2publish, jn_trans_filters);
//                }
            }

            /*
             *  Add global keys
             */
            if(json_size(__global__)>0) {
                json_object_update(kw2publish, __global__);
            }

            /*
             *  Send event
             */
            if(tracea) {
                if(trace_machine_format==1) {
                    trace_machine("🔝🔄 %s (%s) %s%s",
                        event?event:"",
                        event_name?event_name:"",
                        (!subscriber->running)?"!!":"",
                        gobj_short_name(subscriber)
                    );
                } else {
                    trace_machine("🔝🔄 mach(%s%s), st: %s, ev: %s (%s), from(%s%s)",
                        (!subscriber->running)?"!!":"",
                        gobj_short_name(subscriber),
                        gobj_current_state(subscriber),
                        event?event:"",
                        event_name?event_name:"",
                        (publisher && !publisher->running)?"!!":"",
                        gobj_short_name(publisher)
                    );
                }
                if(__trace_gobj_ev_kw__(publisher)) {
                    if(json_object_size(kw2publish)) {
                        gobj_trace_json_masked(publisher, kw2publish, "kw publish send event");
                    }
                }
            }

            sent_count++;
            int ret_ = gobj_send_event(
                subscriber,
                event_name,
                kw2publish,
                publisher
            );
            if(ret_ < 0 && (subs_flag & __own_event__)) {
                break;
            }
            ret += ret_;

            if(frame.destroyed || (publisher->obflag & obflag_destroying)) {
                /*
                 *  The publisher is gone, or going: the rest of its
                 *  subscribers do not get the event. Its frame says so, not
                 *  its memory, which is freed when it is gone.
                 */
                break;
            }
        }
    }

    pop_dispatch_frame(&frame);

    if(!sent_count && !frame.destroyed) {
        if(!ev || !(ev->event_flag & EVF_NO_WARN_SUBS)) {
            gobj_log_warning(publisher, 0,
                "msgset",       "%s", MSGSET_INFO,
                "msg",          "%s", "Publish event WITHOUT subscribers",
                "event",        "%s", event,
                NULL
            );
            if(__trace_gobj_ev_kw__(publisher)) {
                if(json_object_size(kw)) {
                    gobj_trace_json_masked(publisher, kw, "Publish event WITHOUT subscribers");
                }
            }
        }
    }

    for(size_t i = 0; i < n_recs; i++) {
        subs_rec_decref(recs[i]);
    }
    if(recs != recs_on_stack) {
        GBMEM_FREE(recs)
    }
    KW_DECREF(kw)

#ifdef CONFIG_DEBUG_PRINT_YEV_LOOP_TIMES
    if(measuring_cur_type) {
        MT_PRINT_TIME(yev_time_measure, "⏪ gobj_publish_event()");
    }
#endif

    return ret;
}




                    /*------------------------------------*
                     *  SECTION: Authorization functions
                     *------------------------------------*/




/***************************************************************************
 *  Authenticate
 *  Return json response
 *
        {
            "result": 0,        // 0 successful authentication, -1 error
            "comment": "",
            "username": ""      // username authenticated
        }

 *  HACK if there is no authentication parser the authentication is TRUE
    and the username is the current system user
 *  WARNING Becare and use no parser only in local services!
 ***************************************************************************/
PUBLIC json_t *gobj_authenticate(hgobj gobj_, json_t *kw, hgobj src)
{
    gobj_t *gobj = gobj_;
    if(!gobj || gobj->obflag & obflag_destroyed) {
        gobj_log_error(0, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "hgobj NULL or DESTROYED",
            NULL
        );
        KW_DECREF(kw)
        return 0;
    }

    /*---------------------------------------------*
     *  The local mt_authenticate has preference
     *---------------------------------------------*/
    if(gobj->gclass->gmt->mt_authenticate) {
        return gobj->gclass->gmt->mt_authenticate(gobj, kw, src);
    }

    /*-----------------------------------------------*
     *  Then use the global authzs parser
     *-----------------------------------------------*/
    if(!__global_authentication_parser_fn__) {
#ifdef __linux__
        struct passwd *pw = yuneta_getpwuid(getuid());
        const char *username = (pw) ? pw->pw_name : "yuneta";

        KW_DECREF(kw)
        return json_pack("{s:i, s:s, s:s, s:o}",
            "result", 0,
            "comment", "Working without authentication",
            "username", username,
            "jwt_payload", json_null()
        );
#else
        KW_DECREF(kw)
        return json_pack("{s:i, s:s, s:s, s:o}",
            "result", 0,
            "comment", "Working without authentication",
            "username", "yuneta",
            "jwt_payload", json_null()
        );
#endif
    }

    return __global_authentication_parser_fn__(gobj, kw, src);
}

/***************************************************************************
 *  Return list authzs of gobj if authz is empty
 *  else return authz dict
 ***************************************************************************/
PUBLIC json_t *authzs_list(
    hgobj gobj,
    const char *authz
)
{
    return find_authzs(gobj, authz, TRUE);
}

/***************************************************************************
 *  authzs_list(), and whether an authz that is not there is logged: it is
 *  for C code, whose authz names are its own; the `authzs` command asks
 *  for the name a peer wrote, and answers it (gobj_build_authzs_doc()).
 ***************************************************************************/
PRIVATE json_t *find_authzs(
    hgobj gobj,
    const char *authz,
    BOOL verbose
)
{
    json_t *jn_list = 0;
    if(!gobj) { // Can be null
        jn_list = sdataauth2json(gobj_get_global_authz_table());
    } else {
        if(!gclass_authz_desc(gobj_gclass(gobj))) {
            if(empty_string(authz)) {
                return 0;   // listing of a gclass with no authz table (historical)
            }
            jn_list = json_array();   // specific lookup: may still resolve via the global table below
        } else {
            jn_list = sdataauth2json(gclass_authz_desc(gobj_gclass(gobj)));
        }
    }

    if(empty_string(authz)) {
        return jn_list;
    }

    int idx; json_t *jn_authz;
    json_array_foreach(jn_list, idx, jn_authz) {
        const char *id = kw_get_str(gobj, jn_authz, "id", "", KW_REQUIRED);
        if(strcmp(authz, id)==0) {
            json_incref(jn_authz);
            json_decref(jn_list);
            return jn_authz;
        }
    }
    json_decref(jn_list);

    /*
     *  Specific-authz fallback to the GLOBAL authz table.
     *  Global authzs (e.g. __execute_command__, __subscribe_event__,
     *  __inject_event__) apply to every gobj but are NOT in the per-gclass
     *  authz_table, so a lookup on a concrete gobj must also check the globals
     *  (otherwise __execute_command__ never resolves and the command authz
     *  gate denies every command). Only for a specific authz; a plain listing
     *  stays per-gclass.
     */
    if(gobj) {
        json_t *jn_global = sdataauth2json(gobj_get_global_authz_table());
        json_array_foreach(jn_global, idx, jn_authz) {
            const char *id = kw_get_str(gobj, jn_authz, "id", "", KW_REQUIRED);
            if(strcmp(authz, id)==0) {
                json_incref(jn_authz);
                json_decref(jn_global);
                return jn_authz;
            }
        }
        json_decref(jn_global);
    }

    if(verbose) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "authz not found",
            "authz",        "%s", authz,
            NULL
        );
    }

    return 0;
}

/****************************************************************************
 *  list authzs of gobj
 ****************************************************************************/
PUBLIC json_t *gobj_authzs(
    hgobj gobj  // If null return global authzs
)
{
    return authzs_list(gobj, "");
}

/****************************************************************************
 *  list authzs of gobj
 ****************************************************************************/
PUBLIC json_t *gobj_authz(
    hgobj gobj_,
    const char *authz // return all list if empty string, else return authz desc
)
{
    gobj_t *gobj = gobj_;
    if(!gobj || gobj->obflag & obflag_destroyed) {
        gobj_log_error(0, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "hgobj NULL or DESTROYED",
            NULL
        );
        return 0;
    }
    return authzs_list(gobj, authz);
}

/****************************************************************************
 *  Return if user has authz in gobj in context
 *  HACK if there is no authz checker the authz is TRUE
 ****************************************************************************/
PUBLIC BOOL gobj_user_has_authz(
    hgobj gobj_,
    const char *authz,
    json_t *kw,
    hgobj src
)
{
    gobj_t * gobj = gobj_;

    if(!gobj || gobj->obflag & obflag_destroyed) {
        gobj_log_error(0, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "hgobj NULL or DESTROYED",
            NULL
        );
        KW_DECREF(kw)
        return FALSE;
    }

    /*
     *  The checker OWNS kw and frees it: the trace, which prints it after
     *  the verdict, keeps its own reference. Up to 7.25.4 it printed the kw
     *  the checker had already freed.
     */
    BOOL trace = __trace_gobj_authzs__(gobj)?TRUE:FALSE;

    /*----------------------------------------------------*
     *  The local mt_authz_checker has preference
     *----------------------------------------------------*/
    if(gobj->gclass->gmt->mt_authz_checker) {
        if(trace) {
            KW_INCREF(kw)
        }
        BOOL has_permission = gobj->gclass->gmt->mt_authz_checker(gobj, authz, kw, src);
        if(trace) {
            gobj_trace_json_masked(gobj, kw,
                "local authzs 🔑🔑 %s => %s",
                gobj_short_name(gobj),
                has_permission?"👍":"🚫"
            );
            KW_DECREF(kw)
        }
        return has_permission;
    }

    /*-----------------------------------------------*
     *  Then use the global authz checker
     *-----------------------------------------------*/
    if(__global_authorization_checker_fn__) {
        if(trace) {
            KW_INCREF(kw)
        }
        BOOL has_permission = __global_authorization_checker_fn__(gobj, authz, kw, src);
        if(trace) {
            gobj_trace_json_masked(gobj, kw,
                "global authzs 🔑🔑 %s => %s",
                gobj_short_name(gobj),
                has_permission?"👍":"🚫"
            );
            KW_DECREF(kw)
        }
        return has_permission;
    }

    KW_DECREF(kw)
    return TRUE; // HACK if there is no authz checker the authz is TRUE
}

/****************************************************************************
 *  Return if user has authz in gobj on what `jn_scope` says
 ****************************************************************************/
PUBLIC BOOL gobj_user_has_authz_on(
    hgobj gobj,
    const char *authz,
    json_t *jn_scope,   // owned
    json_t *kw,         // NOT owned
    hgobj src
)
{
    json_t *kw_authz = json_object();

    const char *key; json_t *value;
    json_object_foreach(jn_scope, key, value) {
        if(!json_is_null(value)) {
            json_object_set(kw_authz, key, value);
        }
    }
    JSON_DECREF(jn_scope)

    const char *who[] = {"__username__", "__md_iev__", 0};
    for(int i=0; who[i]; i++) {
        json_t *jn_who = json_object_get(kw, who[i]);
        if(jn_who) {
            json_object_set(kw_authz, who[i], jn_who);
        }
    }

    return gobj_user_has_authz(gobj, authz, kw_authz, src);
}

/****************************************************************************
 *
 ****************************************************************************/
PUBLIC const sdata_desc_t *gobj_get_global_authz_table(void)
{
    return global_authz_table;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC const sdata_desc_t *authz_get_level_desc(
    const sdata_desc_t *authz_table,
    const char *auth
)
{
    const sdata_desc_t *pcmd = authz_table;
    while(pcmd->name) {
        /*
         *  Alias have precedence if there is no json_fn authz function.
         *  It's the combination to redirect the authz as `name` event,
         */
        BOOL alias_checked = FALSE;
        if(!pcmd->json_fn && pcmd->alias) {
            alias_checked = TRUE;
            const char **alias = pcmd->alias;
            while(alias && *alias) {
                if(strcmp(*alias, auth)==0) {
                    return pcmd;
                }
                alias++;
            }
        }
        if(strcmp(pcmd->name, auth)==0) {
            return pcmd;
        }
        if(!alias_checked) {
            const char **alias = pcmd->alias;
            while(alias && *alias) {
                if(strcmp(*alias, auth)==0) {
                    return pcmd;
                }
                alias++;
            }
        }

        pcmd++;
    }
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *gobj_build_authzs_doc(
    hgobj gobj,
    const char *cmd,
    json_t *kw      // owned
)
{
    /*
     *  `authz` and `service` are BORROWED from kw, so every use of them --
     *  the authzs_list() calls and the json_sprintf() messages -- has to
     *  happen before the decref. Hence one exit and not four returns.
     */
    const char *authz = kw_get_str(gobj, kw, "authz", "", 0);
    const char *service = kw_get_str(gobj, kw, "service", "", 0);
    json_t *jn_authzs;

    if(!empty_string(service)) {
        hgobj service_gobj = gobj_find_service(service, FALSE);
        if(!service_gobj) {
            jn_authzs = json_sprintf("Service not found: '%.*s'",
                utf8_prefix_len(service, 64), service
            );
        } else {
            jn_authzs = find_authzs(service_gobj, authz, FALSE);
            if(!jn_authzs) {
                if(empty_string(authz)) {
                    jn_authzs = json_sprintf(
                        "Service without authzs table: '%s'", service
                    );
                } else {
                    gobj_log_warning(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_PARAMETER,
                        "msg",          "%s", "authz not found, refused",
                        "service",      "%s", service,
                        "authz",        "%.*s", utf8_prefix_len(authz, 64), authz,
                        NULL
                    );
                    jn_authzs = json_sprintf(
                        "Authz not found: '%.*s' in service: '%s'",
                        utf8_prefix_len(authz, 64), authz, service
                    );
                }
            }
        }
    } else {
        jn_authzs = json_object();
        json_t *jn_global_list = sdataauth2json(gobj_get_global_authz_table());
        json_object_set_new(jn_authzs, "global authzs", jn_global_list);

        const char *service_; json_t *jn_service;
        json_object_foreach(__jn_services__, service_, jn_service) {
            hgobj gobj_service = gobj_find_service(service_, TRUE);
            if(gobj_service) {
                if(gclass_authz_desc(gobj_gclass(gobj_service))) {
                    json_t *l = find_authzs(gobj_service, authz, FALSE);
                    if(l) {
                        json_object_set_new(jn_authzs, service_, l);
                    }
                }
            }
        }
    }

    KW_DECREF(kw)
    return jn_authzs;
}




                    /*---------------------------------*
                     *  SECTION: Stats
                     *---------------------------------*/




/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_int_t gobj_set_stat(hgobj gobj_, const char *path, json_int_t value)
{
    gobj_t * gobj = gobj_;
    if(!gobj) {
        return 0;
    }
    json_int_t old_value = kw_get_int(gobj, gobj->jn_stats, path, 0, 0);
    kw_set_dict_value(gobj, gobj->jn_stats, path, json_integer(value));

    return old_value;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_int_t gobj_incr_stat(hgobj gobj_, const char *path, json_int_t value)
{
    gobj_t * gobj = gobj_;
    if(!gobj) {
        return 0;
    }

    json_int_t cur_value = kw_get_int(gobj, gobj->jn_stats, path, 0, 0);
    cur_value += value;
    kw_set_dict_value(gobj, gobj->jn_stats, path, json_integer(cur_value));

    return cur_value;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_int_t gobj_decr_stat(hgobj gobj_, const char *path, json_int_t value)
{
    gobj_t * gobj = gobj_;
    if(!gobj) {
        return 0;
    }
    json_int_t cur_value = kw_get_int(gobj, gobj->jn_stats, path, 0, 0);
    cur_value -= value;
    kw_set_dict_value(gobj, gobj->jn_stats, path, json_integer(cur_value));

    return cur_value;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_int_t gobj_get_stat(hgobj gobj, const char *path)
{
    if(!gobj) {
        return 0;
    }
    return kw_get_int(gobj, ((gobj_t *)gobj)->jn_stats, path, 0, 0);
}

/***************************************************************************
 *  WARNING the json return is NOT YOURS!
 ***************************************************************************/
PUBLIC json_t *gobj_jn_stats(hgobj gobj)
{
    return ((gobj_t *)gobj)->jn_stats;
}




                    /*------------------------------*
                     *      Resource functions
                     *------------------------------*/




/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *gobj_create_resource(
    hgobj gobj_,
    const char *resource,
    json_t *kw,  // owned
    json_t *jn_options // owned
)
{
    gobj_t *gobj = gobj_;
    if(!gobj || gobj->obflag & obflag_destroyed) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "gobj",         "%s", __FILE__,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "hgobj NULL or DESTROYED",
            NULL
        );
        KW_DECREF(kw)
        JSON_DECREF(jn_options)
        return 0;
    }
    if(!gobj->gclass->gmt->mt_create_resource) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "mt_create_resource not defined",
            NULL
        );
        KW_DECREF(kw)
        JSON_DECREF(jn_options)
        return 0;
    }

    return gobj->gclass->gmt->mt_create_resource(gobj, resource, kw, jn_options);
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int gobj_save_resource(
    hgobj gobj_,
    const char *resource,
    json_t *record,     // WARNING NOT owned
    json_t *jn_options // owned
)
{
    gobj_t *gobj = gobj_;
    if(!gobj || gobj->obflag & obflag_destroyed) {
        gobj_log_error(gobj, 0,
            "gobj",         "%s", __FILE__,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "hgobj NULL or DESTROYED",
            NULL
        );
        JSON_DECREF(jn_options)
        return -1;
    }
    if(!record) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gobj_save_resource(): record NULL",
            NULL
        );
        JSON_DECREF(jn_options)
        return -1;
    }
    if(!gobj->gclass->gmt->mt_save_resource) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "mt_save_resource not defined",
            NULL
        );
        JSON_DECREF(jn_options)
        return -1;
    }

    return gobj->gclass->gmt->mt_save_resource(gobj, resource, record, jn_options);
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int gobj_delete_resource(
    hgobj gobj_,
    const char *resource,
    json_t *record,  // owned
    json_t *jn_options // owned
)
{
    gobj_t *gobj = gobj_;
    if(!gobj || gobj->obflag & obflag_destroyed) {
        gobj_log_error(gobj, 0,
            "gobj",         "%s", __FILE__,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "hgobj NULL or DESTROYED",
            NULL
        );
        KW_DECREF(record)
        JSON_DECREF(jn_options)
        return -1;
    }
    if(!record) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gobj_delete_resource(): record NULL",
            NULL
        );
        JSON_DECREF(jn_options)
        return -1;
    }
    if(!gobj->gclass->gmt->mt_delete_resource) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "mt_delete_resource not defined",
            NULL
        );
        KW_DECREF(record)
        JSON_DECREF(jn_options)
        return -1;
    }

    return gobj->gclass->gmt->mt_delete_resource(gobj, resource, record, jn_options);
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *gobj_list_resource(
    hgobj gobj_,
    const char *resource,
    json_t *jn_filter,  // owned
    json_t *jn_options // owned
)
{
    gobj_t *gobj = gobj_;
    if(!gobj || gobj->obflag & obflag_destroyed) {
        gobj_log_error(gobj, 0,
            "gobj",         "%s", __FILE__,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "hgobj NULL or DESTROYED",
            NULL
        );
        KW_DECREF(jn_filter);
        JSON_DECREF(jn_options)
        return 0;
    }
    if(!gobj->gclass->gmt->mt_list_resource) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "mt_list_resource not defined",
            NULL
        );
        KW_DECREF(jn_filter);
        JSON_DECREF(jn_options)
        return 0;
    }
    return gobj->gclass->gmt->mt_list_resource(gobj, resource, jn_filter, jn_options);
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *gobj_get_resource( // WARNING return is NOT yours!
    hgobj gobj_,
    const char *resource,
    json_t *jn_filter,  // owned
    json_t *jn_options // owned
)
{
    gobj_t *gobj = gobj_;
    if(!gobj || gobj->obflag & obflag_destroyed) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "gobj",         "%s", __FILE__,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "hgobj NULL or DESTROYED",
            NULL
        );
        KW_DECREF(jn_filter);
        JSON_DECREF(jn_options)
        return 0;
    }
    if(!gobj->gclass->gmt->mt_get_resource) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "mt_get_resource not defined",
            NULL
        );
        KW_DECREF(jn_filter);
        JSON_DECREF(jn_options)
        return 0;
    }
    return gobj->gclass->gmt->mt_get_resource(gobj, resource, jn_filter, jn_options);
}




                    /*------------------------------*
                     *      Node functions
                     *------------------------------*/




#ifdef __linux__

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *gobj_treedbs( // Return a list with treedb names
    hgobj gobj_,
    json_t *kw,
    hgobj src
)
{
    gobj_t *gobj = gobj_;
    if(!gobj || gobj->obflag & obflag_destroyed) {
        gobj_log_error(gobj, 0,
            "gobj",         "%s", __FILE__,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "hgobj NULL or DESTROYED",
            NULL
        );
        KW_DECREF(kw)
        return 0;
    }
    if(!gobj->gclass->gmt->mt_treedbs) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "mt_treedbs not defined",
            NULL
        );
        KW_DECREF(kw)
        return 0;
    }
    return gobj->gclass->gmt->mt_treedbs(gobj, kw, src);
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *gobj_treedb_topics(
    hgobj gobj_,
    const char *treedb_name,
    json_t *options, // "dict" return list of dicts, otherwise return list of strings
    hgobj src
)
{
    gobj_t *gobj = gobj_;
    if(!gobj || gobj->obflag & obflag_destroyed) {
        gobj_log_error(gobj, 0,
            "gobj",         "%s", __FILE__,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "hgobj NULL or DESTROYED",
            NULL
        );
        KW_DECREF(options);
        return 0;
    }
    if(!gobj->gclass->gmt->mt_treedb_topics) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "mt_treedb_topics not defined",
            NULL
        );
        KW_DECREF(options);
        return 0;
    }
    return gobj->gclass->gmt->mt_treedb_topics(gobj, treedb_name, options, src);
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *gobj_topic_desc(
    hgobj gobj_,
    const char *topic_name
)
{
    gobj_t *gobj = gobj_;
    if(!gobj || gobj->obflag & obflag_destroyed) {
        gobj_log_error(gobj, 0,
            "gobj",         "%s", __FILE__,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "hgobj NULL or DESTROYED",
            NULL
        );
        return 0;
    }
    if(!gobj->gclass->gmt->mt_topic_desc) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "mt_topic_desc not defined",
            NULL
        );
        return 0;
    }
    return gobj->gclass->gmt->mt_topic_desc(gobj, topic_name);
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *gobj_topic_links(
    hgobj gobj_,
    const char *treedb_name,
    const char *topic_name,
    json_t *kw,
    hgobj src
)
{
    gobj_t *gobj = gobj_;
    if(!gobj || gobj->obflag & obflag_destroyed) {
        gobj_log_error(gobj, 0,
            "gobj",         "%s", __FILE__,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "hgobj NULL or DESTROYED",
            NULL
        );
        KW_DECREF(kw)
        return 0;
    }
    if(!gobj->gclass->gmt->mt_topic_links) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "mt_topic_links not defined",
            NULL
        );
        KW_DECREF(kw)
        return 0;
    }
    return gobj->gclass->gmt->mt_topic_links(gobj, treedb_name, topic_name, kw, src);
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *gobj_topic_hooks(
    hgobj gobj_,
    const char *treedb_name,
    const char *topic_name,
    json_t *kw,
    hgobj src
)
{
    gobj_t *gobj = gobj_;
    if(!gobj || gobj->obflag & obflag_destroyed) {
        gobj_log_error(gobj, 0,
            "gobj",         "%s", __FILE__,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "hgobj NULL or DESTROYED",
            NULL
        );
        KW_DECREF(kw)
        return 0;
    }
    if(!gobj->gclass->gmt->mt_topic_hooks) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "mt_topic_hooks not defined",
            NULL
        );
        KW_DECREF(kw)
        return 0;
    }
    return gobj->gclass->gmt->mt_topic_hooks(gobj, treedb_name, topic_name, kw, src);
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC size_t gobj_topic_size(
    hgobj gobj_,
    const char *topic_name,
    const char *key
)
{
    gobj_t *gobj = gobj_;
    if(!gobj || gobj->obflag & obflag_destroyed) {
        gobj_log_error(gobj, 0,
            "gobj",         "%s", __FILE__,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "hgobj NULL or DESTROYED",
            NULL
        );
        return 0;
    }
    if(!gobj->gclass->gmt->mt_topic_size) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "mt_topic_size not defined",
            NULL
        );
        return 0;
    }
    return gobj->gclass->gmt->mt_topic_size(gobj, topic_name, key);
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *gobj_create_node( // Return is YOURS
    hgobj gobj_,
    const char *topic_name,
    json_t *kw,
    json_t *jn_options, // fkey,hook options
    hgobj src
)
{
    gobj_t *gobj = gobj_;
    if(!gobj || gobj->obflag & obflag_destroyed) {
        gobj_log_error(gobj, 0,
            "gobj",         "%s", __FILE__,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "hgobj NULL or DESTROYED",
            NULL
        );
        KW_DECREF(kw)
        JSON_DECREF(jn_options)
        return 0;
    }
    if(!gobj->gclass->gmt->mt_create_node) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "mt_create_node not defined",
            NULL
        );
        KW_DECREF(kw)
        JSON_DECREF(jn_options)
        return 0;
    }
    return gobj->gclass->gmt->mt_create_node(gobj, topic_name, kw, jn_options, src);
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *gobj_update_node( // Return is YOURS
    hgobj gobj_,
    const char *topic_name,
    json_t *kw,         // 'id' and pkey2s fields are used to find the node
    json_t *jn_options, // "create" "autolink" "volatil" fkey,hook options
    hgobj src
)
{
    gobj_t *gobj = gobj_;
    if(!gobj || gobj->obflag & obflag_destroyed) {
        gobj_log_error(gobj, 0,
            "gobj",         "%s", __FILE__,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "hgobj NULL or DESTROYED",
            NULL
        );
        KW_DECREF(kw)
        JSON_DECREF(jn_options)
        return 0;
    }
    if(!gobj->gclass->gmt->mt_update_node) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "mt_update_node not defined",
            NULL
        );
        KW_DECREF(kw)
        JSON_DECREF(jn_options)
        return 0;
    }
    return gobj->gclass->gmt->mt_update_node(gobj, topic_name, kw, jn_options, src);
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int gobj_delete_node(
    hgobj gobj_,
    const char *topic_name,
    json_t *kw,         // 'id' and pkey2s fields are used to find the node
    json_t *jn_options, // "force" "no_verbose"
    hgobj src
)
{
    gobj_t *gobj = gobj_;
    if(!gobj || gobj->obflag & obflag_destroyed) {
        gobj_log_error(gobj, 0,
            "gobj",         "%s", __FILE__,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "hgobj NULL or DESTROYED",
            NULL
        );
        JSON_DECREF(kw)
        JSON_DECREF(jn_options)
        return -1;
    }
    if(!gobj->gclass->gmt->mt_delete_node) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "mt_delete_node not defined",
            NULL
        );
        JSON_DECREF(kw)
        JSON_DECREF(jn_options)
        return -1;
    }
    return gobj->gclass->gmt->mt_delete_node(gobj, topic_name, kw, jn_options, src);
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int gobj_link_nodes(
    hgobj gobj_,
    const char *hook,
    const char *parent_topic_name,
    json_t *parent_record,  // owned
    const char *child_topic_name,
    json_t *child_record,  // owned
    hgobj src
)
{
    gobj_t *gobj = gobj_;
    if(!gobj || gobj->obflag & obflag_destroyed) {
        gobj_log_error(gobj, 0,
            "gobj",         "%s", __FILE__,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "hgobj NULL or DESTROYED",
            NULL
        );
        JSON_DECREF(parent_record);
        JSON_DECREF(child_record);
        return -1;
    }
    if(!gobj->gclass->gmt->mt_link_nodes) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "mt_link_nodes not defined",
            NULL
        );
        JSON_DECREF(parent_record);
        JSON_DECREF(child_record);
        return -1;
    }
    return gobj->gclass->gmt->mt_link_nodes(
        gobj,
        hook,
        parent_topic_name,
        parent_record,
        child_topic_name,
        child_record,
        src
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int gobj_unlink_nodes(
    hgobj gobj_,
    const char *hook,
    const char *parent_topic_name,
    json_t *parent_record,  // owned
    const char *child_topic_name,
    json_t *child_record,  // owned
    hgobj src
)
{
    gobj_t *gobj = gobj_;
    if(!gobj || gobj->obflag & obflag_destroyed) {
        gobj_log_error(gobj, 0,
            "gobj",         "%s", __FILE__,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "hgobj NULL or DESTROYED",
            NULL
        );
        JSON_DECREF(parent_record);
        JSON_DECREF(child_record);
        return -1;
    }
    if(!gobj->gclass->gmt->mt_unlink_nodes) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "mt_unlink_nodes not defined",
            NULL
        );
        JSON_DECREF(parent_record);
        JSON_DECREF(child_record);
        return -1;
    }
    return gobj->gclass->gmt->mt_unlink_nodes(
        gobj,
        hook,
        parent_topic_name,
        parent_record,
        child_topic_name,
        child_record,
        src
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *gobj_get_node( // Return is YOURS
    hgobj gobj_,
    const char *topic_name,
    json_t *kw,         // 'id' and pkey2s fields are used to find the node
    json_t *jn_options, // fkey,hook,show_hidden options
    hgobj src
)
{
    gobj_t *gobj = gobj_;
    if(!gobj || gobj->obflag & obflag_destroyed) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "gobj",         "%s", __FILE__,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "hgobj NULL or DESTROYED",
            NULL
        );
        KW_DECREF(kw)
        JSON_DECREF(jn_options)
        return 0;
    }
    if(!gobj->gclass->gmt->mt_get_node) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "mt_get_node not defined",
            NULL
        );
        KW_DECREF(kw)
        JSON_DECREF(jn_options)
        return 0;
    }
    return gobj->gclass->gmt->mt_get_node(gobj, topic_name, kw, jn_options, src);
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *gobj_list_nodes( // Return MUST be decref
    hgobj gobj_,
    const char *topic_name,
    json_t *jn_filter,
    json_t *jn_options, // "include-instances" fkey,hook options
    hgobj src
)
{
    gobj_t *gobj = gobj_;
    if(!gobj || gobj->obflag & obflag_destroyed) {
        gobj_log_error(gobj, 0,
            "gobj",         "%s", __FILE__,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "hgobj NULL or DESTROYED",
            NULL
        );
        JSON_DECREF(jn_filter);
        JSON_DECREF(jn_options)
        return 0;
    }
    if(!gobj->gclass->gmt->mt_list_nodes) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "mt_list_nodes not defined",
            NULL
        );
        JSON_DECREF(jn_filter);
        JSON_DECREF(jn_options)
        return 0;
    }

    return gobj->gclass->gmt->mt_list_nodes(gobj, topic_name, jn_filter, jn_options, src);
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *gobj_list_instances(
    hgobj gobj_,
    const char *topic_name,
    const char *pkey2_field,
    json_t *jn_filter,
    json_t *jn_options, // owned, fkey,hook options
    hgobj src
)
{
    gobj_t *gobj = gobj_;
    if(!gobj || gobj->obflag & obflag_destroyed) {
        gobj_log_error(gobj, 0,
            "gobj",         "%s", __FILE__,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "hgobj NULL or DESTROYED",
            NULL
        );
        JSON_DECREF(jn_filter);
        JSON_DECREF(jn_options)
        return 0;
    }
    if(!gobj->gclass->gmt->mt_list_instances) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "mt_list_instances not defined",
            NULL
        );

        JSON_DECREF(jn_filter);
        JSON_DECREF(jn_options)
        return 0;
    }

    return gobj->gclass->gmt->mt_list_instances(
        gobj, topic_name, pkey2_field, jn_filter, jn_options, src
    );
}

/***************************************************************************
 *  Return a list of parent **references** pointed by the link (fkey)
 *  If no link return all links
 ***************************************************************************/
PUBLIC json_t *gobj_node_parents( // Return MUST be decref
    hgobj gobj_,
    const char *topic_name,
    json_t *kw,         // 'id' and pkey2s fields are used to find the node
    const char *link,
    json_t *jn_options, // fkey options
    hgobj src
)
{
    gobj_t *gobj = gobj_;
    if(!gobj || gobj->obflag & obflag_destroyed) {
        gobj_log_error(gobj, 0,
            "gobj",         "%s", __FILE__,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "hgobj NULL or DESTROYED",
            NULL
        );
        JSON_DECREF(jn_options)
        JSON_DECREF(kw)
        return 0;
    }
    if(!gobj->gclass->gmt->mt_node_parents) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "mt_node_parents not defined",
            NULL
        );
        JSON_DECREF(jn_options)
        JSON_DECREF(kw)
        return 0;
    }
    return gobj->gclass->gmt->mt_node_parents(gobj, topic_name, kw, link, jn_options, src);
}

/***************************************************************************
 *  Return a list of child nodes of the hook
 *  If no hook return all hooks
 ***************************************************************************/
PUBLIC json_t *gobj_node_children( // Return MUST be decref
    hgobj gobj_,
    const char *topic_name,
    json_t *kw,         // 'id' and pkey2s fields are used to find the node
    const char *hook,
    json_t *jn_filter,  // filter to children
    json_t *jn_options, // fkey,hook options, "recursive"
    hgobj src
)
{
    gobj_t *gobj = gobj_;
    if(!gobj || gobj->obflag & obflag_destroyed) {
        gobj_log_error(gobj, 0,
            "gobj",         "%s", __FILE__,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "hgobj NULL or DESTROYED",
            NULL
        );
        JSON_DECREF(jn_options)
        JSON_DECREF(kw)
        return 0;
    }
    if(!gobj->gclass->gmt->mt_node_children) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "mt_node_children not defined",
            NULL
        );
        JSON_DECREF(jn_options)
        JSON_DECREF(kw)
        return 0;
    }
    return gobj->gclass->gmt->mt_node_children(gobj, topic_name, kw, hook, jn_filter, jn_options, src);
}

/***************************************************************************
 *  Return a hierarchical tree of the self-link topic
 *  If "webix" option is TRUE return webix style (dict-list),
 *      else list of dict's
 *  __path__ field in all records (id`id`... style)
 *  If root node is not specified then the first with no parent is used
 ***************************************************************************/
PUBLIC json_t *gobj_topic_jtree( // Return MUST be decref
    hgobj gobj_,
    const char *topic_name,
    const char *hook,   // hook to build the hierarchical tree
    const char *rename_hook, // change the hook name in the tree response
    json_t *kw,         // 'id' and pkey2s fields are used to find the root node
    json_t *jn_filter,  // filter to match records
    json_t *jn_options, // fkey,hook options
    hgobj src
)
{
    gobj_t *gobj = gobj_;
    if(!gobj || gobj->obflag & obflag_destroyed) {
        gobj_log_error(gobj, 0,
            "gobj",         "%s", __FILE__,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "hgobj NULL or DESTROYED",
            NULL
        );
        JSON_DECREF(jn_filter);
        JSON_DECREF(jn_options)
        JSON_DECREF(kw)
        return 0;
    }
    if(!gobj->gclass->gmt->mt_topic_jtree) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "mt_topic_jtree not defined",
            NULL
        );
        JSON_DECREF(jn_filter);
        JSON_DECREF(jn_options)
        JSON_DECREF(kw)
        return 0;
    }
    return gobj->gclass->gmt->mt_topic_jtree(
        gobj,
        topic_name,
        hook,   // hook to build the hierarchical tree
        rename_hook,// change the hook name in the tree response
        kw,         // 'id' and pkey2s fields are used to find the node
        jn_filter,  // filter to match records
        jn_options, // fkey,hook options
        src
    );
}

/***************************************************************************
 *  Return the full tree of a node (duplicated)
 ***************************************************************************/
PUBLIC json_t *gobj_node_tree( // Return MUST be decref
    hgobj gobj_,
    const char *topic_name,
    json_t *kw,         // 'id' and pkey2s fields are used to find the root node
    json_t *jn_options, // "with_metatada"
    hgobj src
)
{
    gobj_t *gobj = gobj_;
    if(!gobj || gobj->obflag & obflag_destroyed) {
        gobj_log_error(gobj, 0,
            "gobj",         "%s", __FILE__,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "hgobj NULL or DESTROYED",
            NULL
        );
        JSON_DECREF(jn_options)
        JSON_DECREF(kw)
        return 0;
    }
    if(!gobj->gclass->gmt->mt_node_tree) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "mt_node_tree not defined",
            NULL
        );
        JSON_DECREF(jn_options)
        JSON_DECREF(kw)
        return 0;
    }
    return gobj->gclass->gmt->mt_node_tree(
        gobj,
        topic_name,
        kw,         // 'id' and pkey2s fields are used to find the node
        jn_options,
        src
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int gobj_shoot_snap(
    hgobj gobj_,
    const char *tag,
    json_t *kw,
    hgobj src
)
{
    gobj_t *gobj = gobj_;
    if(!gobj || gobj->obflag & obflag_destroyed) {
        gobj_log_error(gobj, 0,
            "gobj",         "%s", __FILE__,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "hgobj NULL or DESTROYED",
            NULL
        );
        KW_DECREF(kw)
        return -1;
    }
    if(!gobj->gclass->gmt->mt_shoot_snap) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "mt_shoot_snap not defined",
            NULL
        );
        KW_DECREF(kw)
        return -1;
    }
    return gobj->gclass->gmt->mt_shoot_snap(gobj, tag, kw, src);
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int gobj_activate_snap(
    hgobj gobj_,
    const char *tag,
    json_t *kw,
    hgobj src
)
{
    gobj_t *gobj = gobj_;
    if(!gobj || gobj->obflag & obflag_destroyed) {
        gobj_log_error(gobj, 0,
            "gobj",         "%s", __FILE__,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "hgobj NULL or DESTROYED",
            NULL
        );
        KW_DECREF(kw)
        return -1;
    }
    if(!gobj->gclass->gmt->mt_activate_snap) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "mt_activate_snap not defined",
            NULL
        );
        KW_DECREF(kw)
        return -1;
    }
    return gobj->gclass->gmt->mt_activate_snap(gobj, tag, kw, src);
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *gobj_list_snaps(
    hgobj gobj_,
    json_t *filter,
    hgobj src
)
{
    gobj_t *gobj = gobj_;
    if(!gobj || gobj->obflag & obflag_destroyed) {
        gobj_log_error(gobj, 0,
            "gobj",         "%s", __FILE__,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "hgobj NULL or DESTROYED",
            NULL
        );
        JSON_DECREF(filter);
        return 0;
    }
    if(!gobj->gclass->gmt->mt_list_snaps) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "mt_list_snaps not defined",
            NULL
        );
        JSON_DECREF(filter);
        return 0;
    }
    return gobj->gclass->gmt->mt_list_snaps(gobj, filter, src);
}

#endif /* node functions only in __linux__ */




                    /*---------------------------------*
                     *      Trace functions
                     *---------------------------------*/




/***************************************************************************
 *  Debug print global trace levels in json
 ***************************************************************************/
PUBLIC json_t *gobj_repr_global_trace_levels(void)
{
    json_t *jn_register = json_array();

    json_t *jn_internals = json_object();

    json_t *jn_trace_levels = json_object();
    json_object_set_new(
        jn_internals,
        "trace_levels",
        jn_trace_levels
    );

    for(int i=0; i<16; i++) {
        if(!s_global_trace_level[i].name) {
            break;
        }
        json_object_set_new(
            jn_trace_levels,
            s_global_trace_level[i].name,
            json_string(s_global_trace_level[i].description)
        );
    }
    json_array_append_new(jn_register, jn_internals);

    return jn_register;
}

/***************************************************************************
 *  Debug print gclass trace levels in json
 ***************************************************************************/
PUBLIC json_t *gobj_repr_gclass_trace_levels(const char *gclass_name)
{
    json_t *jn_register = json_array();

    if(!empty_string(gclass_name)) {
        gclass_t *gclass = gclass_find_by_name(gclass_name);
        if(gclass) {
             json_t *jn_gclass = json_object();
             json_object_set_new(
                 jn_gclass,
                 "gclass",
                 json_string(gclass->gclass_name)
             );
            json_object_set_new(
                jn_gclass,
                "trace_levels",
                gobj_trace_level_list(gclass)
            );

            json_array_append_new(jn_register, jn_gclass);
        }
        return jn_register;
    }

    gclass_t *gclass = dl_first(&dl_gclass);
    while(gclass) {
        json_t *jn_gclass = json_object();
        json_object_set_new(
            jn_gclass,
            "gclass",
            json_string(gclass->gclass_name)
        );
        json_object_set_new(
            jn_gclass,
            "trace_levels",
            gobj_trace_level_list(gclass)
        );

        json_array_append_new(jn_register, jn_gclass);
        gclass = dl_next(gclass);
    }

    return jn_register;
}

/****************************************************************************
 *  Return list of trace levels
 *  Remember decref return
 ****************************************************************************/
PUBLIC json_t *gobj_trace_level_list(hgclass gclass_)
{
    gclass_t *gclass = gclass_;

    json_t *jn_dict = json_object();
    if(gclass->s_user_trace_level) {
        for(int i=0; i<16; i++) {
            if(!gclass->s_user_trace_level[i].name) {
                break;
            }
            json_object_set_new(
                jn_dict,
                gclass->s_user_trace_level[i].name,
                json_string(gclass->s_user_trace_level[i].description)
            );
        }
    }
    return jn_dict;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *gobj_get_global_trace_level(void)
{
    json_t *jn_list;
    jn_list = bit2level(
        s_global_trace_level,
        0,
        __global_trace_level__
    );
    return jn_list;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *gobj_get_global_trace_no_level(void)
{
    json_t *jn_list;
    jn_list = bit2level(
        s_global_trace_level,
        0,
        __global_trace_no_level__
    );
    return jn_list;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *gobj_get_gclass_trace_level(hgclass gclass_)
{
    gclass_t *gclass = gclass_;

    json_t *jn_list = bit2level(
        s_global_trace_level,
        gclass->s_user_trace_level,
        gclass->trace_level | __global_trace_level__
    );
    return jn_list;
}

/***************************************************************************
 *  The gclass' own levels, without the global ones
 ***************************************************************************/
PUBLIC json_t *gobj_get_gclass_trace_level2(hgclass gclass_)
{
    gclass_t *gclass = gclass_;

    json_t *jn_list = bit2level(
        s_global_trace_level,
        gclass->s_user_trace_level,
        gclass->trace_level
    );
    return jn_list;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *gobj_get_gclass_trace_no_level(hgclass gclass_)
{
    gclass_t *gclass = gclass_;

    json_t *jn_list = bit2level(
        s_global_trace_level,
        gclass->s_user_trace_level,
        gclass->no_trace_level
    );
    return jn_list;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *gobj_get_gobj_trace_level(hgobj gobj_)
{
    gobj_t * gobj = gobj_;
    json_t *jn_list;
    if(gobj) {
        jn_list = bit2level(
            s_global_trace_level,
            gobj->gclass->s_user_trace_level,
            gobj_trace_level(gobj)
        );
    } else {
        jn_list = bit2level(
            s_global_trace_level,
            0,
            __global_trace_level__
        );
    }
    return jn_list;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *gobj_get_gobj_trace_no_level(hgobj gobj_)
{
    gobj_t *gobj = gobj_;
    json_t *jn_list = bit2level(
        s_global_trace_level,
        gobj->gclass->s_user_trace_level,
        gobj_trace_no_level(gobj)
    );
    return jn_list;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *gobj_get_gclass_trace_level_list(hgclass gclass_)
{
    gclass_t *gclass = gclass_;

    json_t *jn_list = json_array();

    if(gclass) {
        json_t *jn_levels = gobj_get_gclass_trace_level(gclass);
        if(json_array_size(jn_levels)) {
            json_t *jn_gclass = json_object();
            json_object_set_new(
                jn_gclass,
                "gclass",
                json_string(gclass->gclass_name)
            );
            json_object_set_new(
                jn_gclass,
                "trace_levels",
                jn_levels
            );
            json_array_append_new(jn_list, jn_gclass);
        } else {
            JSON_DECREF(jn_levels);
        }
        return jn_list;
    }

    gclass_t *gclass_reg = dl_first(&dl_gclass);
    while(gclass_reg) {
        json_t *jn_levels = gobj_get_gclass_trace_level(gclass_reg);
        if(json_array_size(jn_levels)) {
            json_t *jn_gclass = json_object();
            json_object_set_new(
                jn_gclass,
                "gclass",
                json_string(gclass_reg->gclass_name)
            );
            json_object_set_new(
                jn_gclass,
                "trace_levels",
                jn_levels
            );
            json_array_append_new(jn_list, jn_gclass);
        } else {
            JSON_DECREF(jn_levels);
        }
        gclass_reg = dl_next(gclass_reg);
    }

    return jn_list;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *gobj_get_gclass_trace_no_level_list(hgclass gclass_)
{
    gclass_t *gclass = gclass_;

    json_t *jn_list = json_array();

    if(gclass) {
        json_t *jn_levels = gobj_get_gclass_trace_no_level(gclass);
        if(json_array_size(jn_levels)) {
            json_t *jn_gclass = json_object();
            json_object_set_new(
                jn_gclass,
                "gclass",
                json_string(gclass->gclass_name)
            );
            json_object_set_new(
                jn_gclass,
                "trace_levels",
                jn_levels
            );
            json_array_append_new(jn_list, jn_gclass);
        } else {
            JSON_DECREF(jn_levels);
        }
        return jn_list;
    }

    gclass_t *gclass_reg = dl_first(&dl_gclass);
    while(gclass_reg) {
        json_t *jn_levels = gobj_get_gclass_trace_no_level(gclass_reg);
        if(json_array_size(jn_levels)) {
            json_t *jn_gclass = json_object();
            json_object_set_new(
                jn_gclass,
                "gclass",
                json_string(gclass_reg->gclass_name)
            );
            json_object_set_new(
                jn_gclass,
                "no_trace_levels",
                jn_levels
            );
            json_array_append_new(jn_list, jn_gclass);
        } else {
            JSON_DECREF(jn_levels);
        }
        gclass_reg = dl_next(gclass_reg);
    }

    return jn_list;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int cb_set_xxx_children(hgobj child, void *user_data, void *user_data2, void *user_data3)
{
    json_t *jn_list = user_data;
    json_t *jn_level = gobj_get_gobj_trace_level(child);
    if(json_array_size(jn_level)) {
        json_t *jn_o = json_object();

        json_object_set_new(
            jn_o,
            "gobj",
            json_string(gobj_short_name(child))
        );
        json_object_set_new(
            jn_o,
            "trace_levels",
            jn_level
        );
        json_array_append_new(jn_list, jn_o);
    } else {
        JSON_DECREF(jn_level);
    }
    return 0;
}
PUBLIC json_t *gobj_get_gobj_trace_level_tree(hgobj gobj)
{
    json_t *jn_list = json_array();
    cb_set_xxx_children(gobj, jn_list, 0, 0);
    gobj_walk_gobj_children_tree(gobj, WALK_TOP2BOTTOM, cb_set_xxx_children, jn_list, 0, 0);
    return jn_list;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int cb_set_no_xxx_children(hgobj child, void *user_data, void *user_data2, void *user_data3)
{
    json_t *jn_list = user_data;
    json_t *jn_level = gobj_get_gobj_trace_no_level(child);
    if(json_array_size(jn_level)) {
        json_t *jn_o = json_object();

        json_object_set_new(
            jn_o,
            "gobj",
            json_string(gobj_short_name(child))
        );
        json_object_set_new(
            jn_o,
            "no_trace_levels",
            jn_level
        );
        json_array_append_new(jn_list, jn_o);
    } else {
        JSON_DECREF(jn_level);
    }
    return 0;
}
PUBLIC json_t *gobj_get_gobj_trace_no_level_tree(hgobj gobj)
{
    json_t *jn_list = json_array();
    cb_set_no_xxx_children(gobj, jn_list, 0, 0);
    gobj_walk_gobj_children_tree(gobj, WALK_TOP2BOTTOM, cb_set_no_xxx_children, jn_list, 0, 0);
    return jn_list;
}

/****************************************************************************
 *  Return gobj trace level
 ****************************************************************************/
PUBLIC uint32_t gobj_global_trace_level(void)
{
    if(__deep_trace__) {
        return (uint32_t)-1;
    }
    return __global_trace_level__;
}

/****************************************************************************
 *  Return gobj trace level without considering deep trace
 ****************************************************************************/
PUBLIC uint32_t gobj_global_trace_level2(void)
{
    return __global_trace_level__;
}

/****************************************************************************
 *  Return gobj trace level
 ****************************************************************************/
PUBLIC uint32_t gobj_trace_level(hgobj gobj_)
{
    gobj_t * gobj = gobj_;

    if(__deep_trace__) {
        return (uint32_t)-1;
    }
    uint32_t bitmask = __global_trace_level__;
    if(gobj_is_shutdowning()) {
        return bitmask;
    }
    if(gobj && gobj->gclass) {
        if(!gobj->gclass->jn_trace_filter || !gobj->jn_attrs) {
            bitmask |= gobj->trace_level;
            if(gobj->gclass) {
                bitmask |= gobj->gclass->trace_level;
            }
        } else {
            const char *attr; json_t *jn_list_values;
            json_object_foreach(gobj->gclass->jn_trace_filter, attr, jn_list_values) {
                size_t idx; json_t *jn_value;
                json_array_foreach(jn_list_values, idx, jn_value) {
                    const char *value = json_string_value(jn_value);
                    // only attributes of type string: see check_trace_filter_attr()
                    const char *value_ = gobj_read_str_attr(gobj, attr);
                    if(value && value_ && strcmp(value, value_)==0) {
                        bitmask |= gobj->trace_level;
                        if(gobj->gclass) {
                            bitmask |= gobj->gclass->trace_level;
                        }
                        break;
                    }
                }
            }
        }
    }

    return bitmask;
}

/****************************************************************************
 *  Return gobj no trace level
 ****************************************************************************/
PUBLIC uint32_t gobj_trace_no_level(hgobj gobj_)
{
    gobj_t * gobj = gobj_;

    uint32_t bitmask = __global_trace_no_level__;

    if(gobj) {
        bitmask |= gobj->no_trace_level;
        if (gobj->gclass) {
            bitmask |= gobj->gclass->no_trace_level;
        }
    }
    return bitmask;
}

/****************************************************************************
 *  Convert 32 bit to string level
 ****************************************************************************/
PRIVATE json_t *bit2level(
    const trace_level_t *internal_trace_level,
    const trace_level_t *user_trace_level,
    uint32_t bit)
{
    json_t *jn_list = json_array();
    for(int i=0; i<16; i++) {
        if(!internal_trace_level[i].name) {
            break;
        }
        uint32_t bitmask = 1 << i;
        bitmask <<= 16;
        if(bit & bitmask) {
            json_array_append_new(
                jn_list,
                json_string(internal_trace_level[i].name)
            );
        }
    }
    if(user_trace_level) {
        for(int i=0; i<16; i++) {
            if(!user_trace_level[i].name) {
                break;
            }
            uint32_t bitmask = 1 << i;
            if(bit & bitmask) {
                json_array_append_new(
                    jn_list,
                    json_string(user_trace_level[i].name)
                );
            }
        }
    }
    return jn_list;
}

/****************************************************************************
 *  Convert string level to 32 bit
 ****************************************************************************/
PRIVATE uint32_t level2bit(
    const trace_level_t *internal_trace_level,
    const trace_level_t *user_trace_level,
    const char *level
)
{
    for(int i=0; i<16; i++) {
        if(!internal_trace_level[i].name) {
            break;
        }
        if(strcasecmp(level, internal_trace_level[i].name)==0) {
            uint32_t bitmask = 1 << i;
            bitmask <<= 16;
            return bitmask;
        }
    }
    if(user_trace_level) {
        for(int i=0; i<16; i++) {
            if(!user_trace_level[i].name) {
                break;
            }
            if(strcasecmp(level, user_trace_level[i].name)==0) {
                uint32_t bitmask = 1 << i;
                return bitmask;
            }
        }
    }

    // WARNING Don't log errors, this functions are called in main(), before logger is setup.
    return 0;
}

/****************************************************************************
 *  Set or Reset gobj trace level
 ****************************************************************************/
PRIVATE int _set_gobj_trace_level(gobj_t * gobj, const char *level, BOOL set)
{
    uint32_t bitmask = 0;

    if(level == NULL) {
        bitmask = (uint32_t)-1;
    } else if(empty_string(level)) {
        bitmask = TRACE_USER_LEVEL;
    } else {
        if(isdigit(*((unsigned char *)level))) {
            bitmask = (uint32_t)atoi(level);
        }
        if(!bitmask) {
            bitmask = level2bit(s_global_trace_level, gobj->gclass->s_user_trace_level, level);
            if(!bitmask) {
                if(__initialized__) {
                    gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_PARAMETER,
                        "msg",          "%s", "gclass trace level NOT FOUND",
                        "gobj_name",    "%s", gobj_short_name(gobj),
                        "level",        "%s", level,
                        NULL
                    );
                }
                return -1;
            }
        }
    }

    if(set) {
        /*
         *  Set
         */
        gobj->trace_level |= bitmask;
    } else {
        /*
         *  Reset
         */
        gobj->trace_level &= ~bitmask;
    }

    return 0;
}

/****************************************************************************
 *  Set or Reset gobj trace level
 *  Call mt_trace_on/mt_trace_off
 ****************************************************************************/
PUBLIC int gobj_set_gobj_trace(hgobj gobj_, const char *level, BOOL set, json_t *kw)
{
    gobj_t * gobj = gobj_;
    if(!gobj) {
        int ret = gobj_set_global_trace(level, set);
        JSON_DECREF(kw)
        return ret;
    }

    if(_set_gobj_trace_level(gobj, level, set)<0) {
        JSON_DECREF(kw)
        return -1;
    }
    if(set) {
        if(gobj->gclass->gmt->mt_trace_on) {
            return gobj->gclass->gmt->mt_trace_on(gobj, level, kw);
        }
    } else {
        if(gobj->gclass->gmt->mt_trace_off) {
            return gobj->gclass->gmt->mt_trace_off(gobj, level, kw);
        }
    }
    JSON_DECREF(kw)
    return 0;
}

/****************************************************************************
 *  Set or Reset gclass trace level
 ****************************************************************************/
PUBLIC int gobj_set_gclass_trace(hgclass gclass_, const char *level, BOOL set)
{
    gclass_t *gclass = gclass_;
    uint32_t bitmask = 0;

    if(!gclass) {
        return gobj_set_global_trace(level, set);
    }
    if(level == NULL) {
        bitmask = (uint32_t)-1;
    } else if(empty_string(level)) {
        bitmask = TRACE_USER_LEVEL;
    } else {
        if(isdigit(*((unsigned char *)level))) {
            bitmask = (uint32_t)atoi(level);
        }
        if(!bitmask) {
            bitmask = level2bit(s_global_trace_level, gclass->s_user_trace_level, level);
            if(!bitmask) {
                if(__initialized__) {
                    gobj_log_error(0, LOG_OPT_TRACE_STACK,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_PARAMETER,
                        "msg",          "%s", "gclass trace level NOT FOUND",
                        "gclass",       "%s", gclass->gclass_name,
                        "level",        "%s", level,
                        NULL
                    );
                }
                return -1;
            }
        }
    }

    if(set) {
        /*
         *  Set
         */
        gclass->trace_level |= bitmask;
    } else {
        /*
         *  Reset
         */
        gclass->trace_level &= ~bitmask;
    }

    return 0;
}

/***************************************************************************
 *  level 1 all but considering no_trace_level
 *  level >1 all
 ***************************************************************************/
PUBLIC int gobj_set_deep_tracing(int level)
{
    __deep_trace__ = (uint32_t)level;

    return 0;
}
PUBLIC int gobj_get_deep_tracing(void)
{
    return (int)__deep_trace__;
}

/****************************************************************************
 *  Set or Reset global trace level
 ****************************************************************************/
PUBLIC int gobj_set_global_trace(const char *level, BOOL set)
{
    uint32_t bitmask = 0;

    if(empty_string(level)) {
        bitmask = TRACE_GLOBAL_LEVEL1;
    } else {
        if(isdigit(*((unsigned char *)level))) {
            bitmask = (uint32_t)atoi(level);
        }
        if(!bitmask) {
            bitmask = level2bit(s_global_trace_level, 0, level);
            if(!bitmask) {
                if(__initialized__) {
                    gobj_log_error(0, LOG_OPT_TRACE_STACK,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_PARAMETER,
                        "msg",          "%s", "global trace level NOT FOUND",
                        "level",        "%s", level,
                        NULL
                    );
                }
                return -1;
            }
        }
    }

    if(set) {
        /*
         *  Set
         */
        __global_trace_level__ |= bitmask;
    } else {
        /*
         *  Reset
         */
        __global_trace_level__ &= ~bitmask;
    }
    return 0;
}

/****************************************************************************
 *  Set or Reset global no trace level
 ****************************************************************************/
PUBLIC int gobj_set_global_no_trace(const char *level, BOOL set)
{
    uint32_t bitmask = 0;

    if(empty_string(level)) {
        bitmask = TRACE_GLOBAL_LEVEL1;
    } else {
        if(isdigit(*((unsigned char *)level))) {
            bitmask = (uint32_t)atoi(level);
        }
        if(!bitmask) {
            bitmask = level2bit(s_global_trace_level, 0, level);
            if(!bitmask) {
                if(__initialized__) {
                    gobj_log_error(0, LOG_OPT_TRACE_STACK,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_PARAMETER,
                        "msg",          "%s", "global trace level NOT FOUND",
                        "level",        "%s", level,
                        NULL
                    );
                }
                return -1;
            }
        }
    }

    if(set) {
        /*
         *  Set
         */
        __global_trace_no_level__ |= bitmask;
    } else {
        /*
         *  Reset
         */
        __global_trace_no_level__ &= ~bitmask;
    }
    return 0;
}

/****************************************************************************
 *
 ****************************************************************************/
PUBLIC int gobj_set_global_trace2(uint32_t bitmask, BOOL set)
{
    if(set) {
        /*
         *  Set
         */
        __global_trace_level__ |= bitmask;
    } else {
        /*
         *  Reset
         */
        __global_trace_level__ &= ~bitmask;
    }

    return 0;
}

/****************************************************************************
 *
 ****************************************************************************/
PUBLIC int gobj_set_global_no_trace2(uint32_t bitmask, BOOL set)
{
    if(set) {
        /*
         *  Set
         */
        __global_trace_no_level__ |= bitmask;
    } else {
        /*
         *  Reset
         */
        __global_trace_no_level__ &= ~bitmask;
    }

    return 0;
}

/****************************************************************************
 *  Why `attr` cannot filter the traces of the gclass, NULL if it can. Its
 *  value is compared as a string in gobj_trace_level(), so it must be an
 *  attribute of type string. Up to 7.44.5 any attribute was taken: one of
 *  another type never matched, and a counter served by mt_reading() was
 *  read as an address (SIGSEGV at the next trace check of the gclass, and
 *  again at each start, since the filter is persistent).
 ****************************************************************************/
PRIVATE const char *check_trace_filter_attr(gclass_t *gclass, const char *attr)
{
    const sdata_desc_t *it = gclass_attr_desc(gclass, attr, FALSE);
    if(!it) {
        return "gclass has not this attribute";
    }
    if(!DTP_IS_STRING(it->type)) {
        return "only an attribute of type string can filter the traces";
    }
    return NULL;
}

/****************************************************************************
 *  Replace the filter of the gclass with the one given, without the
 *  attributes that cannot filter (each one logged): it comes from the
 *  persistent attributes, and it could be written by an earlier version.
 *  With nothing left, there is no filter.
 ****************************************************************************/
PUBLIC int gobj_load_trace_filter(hgclass gclass_, json_t *jn_trace_filter) // owned
{
    gclass_t *gclass = gclass_;
    int ret = 0;

    JSON_DECREF(gclass->jn_trace_filter)

    const char *attr; json_t *jn_values; void *tmp;
    json_object_foreach_safe(jn_trace_filter, tmp, attr, jn_values) {
        const char *refusal = check_trace_filter_attr(gclass, attr);
        if(!refusal && !json_is_array(jn_values)) {
            refusal = "the values of a trace filter must be a list";
        }
        if(refusal) {
            gobj_log_error(0, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", refusal,
                "gclass",       "%s", gclass->gclass_name,
                "attr",         "%s", attr,
                NULL
            );
            json_object_del(jn_trace_filter, attr);
            ret = -1;
        }
    }
    if(json_object_size(jn_trace_filter)==0) {
        JSON_DECREF(jn_trace_filter)
    }
    gclass->jn_trace_filter = jn_trace_filter;
    return ret;
}

/****************************************************************************
 *
 ****************************************************************************/
PUBLIC int gobj_add_trace_filter(hgclass gclass_, const char *attr, const char *value)
{
    gclass_t *gclass = gclass_;

    if(empty_string(attr)) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "attr NULL",
            NULL
        );
        return -1;
    }
    const char *refusal = check_trace_filter_attr(gclass, attr);
    if(refusal) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", refusal,
            "gclass",       "%s", gclass->gclass_name,
            "attr",         "%s", attr,
            NULL
        );
        return -1;
    }

    if(!gclass->jn_trace_filter) {
        gclass->jn_trace_filter = json_object();
    }

    /*  The filter is keyed by the attribute NAME: a key, not a path.  */
    json_t *jn_list = json_object_get(gclass->jn_trace_filter, attr);
    if(!jn_list) {
        jn_list = json_array();
        if(json_object_set_new(gclass->jn_trace_filter, attr, jn_list) < 0) {
            jn_list = NULL; // logged below
        }
    }
    if(!json_is_array(jn_list)) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MEMORY,
            "msg",          "%s", "cannot create list",
            "attr",         "%s", attr,
            "value",        "%s", value?value:"",
            NULL
        );
        return -1;
    }

    if(!value) {
        value = "";
    }
    int idx = kw_find_str_in_list(0, jn_list, value);
    if(idx < 0) {
        json_array_append_new(jn_list, json_string(value));
    }
    return 0;
}

/****************************************************************************
 *
 ****************************************************************************/
PUBLIC int gobj_remove_trace_filter(hgclass gclass_, const char *attr, const char *value)
{
    gclass_t *gclass = gclass_;

    if(empty_string(attr)) {
        JSON_DECREF(gclass->jn_trace_filter)
        return 0;
    }
    if(!gclass->jn_trace_filter) {
        return 0;
    }

    json_t *jn_list = json_object_get(gclass->jn_trace_filter, attr);   // a key
    if(!json_is_array(jn_list)) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "attr not found",
            "attr",         "%s", attr,
            "value",        "%s", value?value:"",
            NULL
        );
        return -1;
    }

    if(empty_string(value)) {
        json_array_clear(jn_list);
        json_object_del(gclass->jn_trace_filter, attr);
        if(json_object_size(gclass->jn_trace_filter)==0) {
            JSON_DECREF(gclass->jn_trace_filter)
        }
        return 0;
    }

    int idx = kw_find_str_in_list(0, jn_list, value);
    if(idx < 0) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "value not found",
            "attr",         "%s", attr,
            "value",        "%s", value?value:"",
            NULL
        );
        return -1;
    }

    json_array_remove(jn_list, (size_t)idx);

    if(json_array_size(jn_list) == 0) {
        json_object_del(gclass->jn_trace_filter, attr);
        if(json_object_size(gclass->jn_trace_filter)==0) {
            JSON_DECREF(gclass->jn_trace_filter)
        }
    }

    return 0;
}

/****************************************************************************
 *  Return is not YOURS
 ****************************************************************************/
PUBLIC json_t *gobj_get_trace_filter(hgclass gclass_)
{
    gclass_t *gclass = gclass_;
    return gclass->jn_trace_filter;
}

/****************************************************************************
 *  Set or Reset NO gclass trace level
 ****************************************************************************/
PUBLIC int gobj_set_gclass_no_trace(hgclass gclass_, const char *level, BOOL set)
{
    gclass_t *gclass = gclass_;
    uint32_t bitmask = 0;

    if(!gclass) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gclass NULL",
            NULL
        );
        return -1;
    }
    if(empty_string(level)) {
        bitmask = (uint32_t)-1;
    } else {
        if(isdigit(*((unsigned char *)level))) {
            bitmask = (uint32_t)atoi(level);
        }
        if(!bitmask) {
            bitmask = level2bit(s_global_trace_level, gclass->s_user_trace_level, level);
            if(!bitmask) {
                if(__initialized__) {
                    gobj_log_error(0, LOG_OPT_TRACE_STACK,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_PARAMETER,
                        "msg",          "%s", "gclass trace level NOT FOUND",
                        "gclass",       "%s", gclass->gclass_name,
                        "level",        "%s", level,
                        NULL
                    );
                }
                return -1;
            }
        }
    }

    if(set) {
        /*
         *  Set
         */
        gclass->no_trace_level |= bitmask;
    } else {
        /*
         *  Reset
         */
        gclass->no_trace_level &= ~bitmask;
    }

    return 0;
}

/****************************************************************************
 *  Set or Reset NO gobj trace level
 ****************************************************************************/
PRIVATE int _set_gobj_trace_no_level(hgobj gobj_, const char *level, BOOL set)
{
    if(!gobj_) {
        return 0;
    }
    gobj_t * gobj = gobj_;
    uint32_t bitmask = 0;

    if(empty_string(level)) {
        bitmask = (uint32_t)-1;
    } else {
        if(isdigit(*((unsigned char *)level))) {
            bitmask = (uint32_t)atoi(level);
        }
        if(!bitmask) {
            bitmask = level2bit(s_global_trace_level, gobj->gclass->s_user_trace_level, level);
            if(!bitmask) {
                if(__initialized__) {
                    gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_PARAMETER,
                        "msg",          "%s", "gclass trace level NOT FOUND",
                        "level",        "%s", level,
                        NULL
                    );
                }
                return -1;
            }
        }
    }

    if(set) {
        /*
         *  Set
         */
        gobj->no_trace_level |= bitmask;
    } else {
        /*
         *  Reset
         */
        gobj->no_trace_level &= ~bitmask;
    }

    return 0;
}

/****************************************************************************
 *  0 legacy default,
 ****************************************************************************/
PUBLIC void gobj_set_trace_machine_format(int format)
{
    trace_machine_format = format;
}

/****************************************************************************
 *  Indent, return spaces multiple of depth level gobj.
 *  With this, we can see the trace messages indenting according
 *  to depth level: four spaces per level, never less than one,
 *  never more than bflen-2.
 *
 *  One 4-byte store per level: a trace runs at depth 1-4, where a
 *  memset() costs more in the call than in the bytes (measured,
 *  2026-10-26: 2.0-2.8 ns against 5.4 for memset and 2.8-5.8 for the
 *  byte loop it replaces).
 ****************************************************************************/
PUBLIC char *tab(char *bf, int bflen)
{
    if(!bf || bflen < 2) {
        gobj_log_error(0, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "tab() needs a buffer of at least 2 bytes",
            "bflen",        "%d", bflen,
            NULL
        );
        if(bf && bflen == 1) {
            bf[0] = '\0';
        }
        return bf;
    }

    int n = __inside__ * 4;
    if(n > bflen - 2) {
        n = bflen - 2;
    }
    if(n < 1) {
        n = 1;
    }

    int i = 0;
    for(; i + 4 <= n; i += 4) {
        memcpy(bf + i, "    ", 4);
    }
    for(; i < n; i++) {
        bf[i] = ' ';
    }
    bf[n] = '\0';
    return bf;
}

/****************************************************************************
 *  Set or Reset NO gobj trace level
 ****************************************************************************/
PUBLIC int gobj_set_gobj_no_trace(hgobj gobj_, const char *level, BOOL set)
{
    if(!gobj_) {
        return 0;
    }
    gobj_t * gobj = gobj_;
    _set_gobj_trace_no_level(gobj, level, set);

    return 0;
}

/***************************************************************************
 *  Must trace?
 ***************************************************************************/
PUBLIC BOOL gobj_is_level_tracing(hgobj gobj_, uint32_t level)
{
    if(__deep_trace__) {
        return TRUE;
    }
    if(!gobj_) {
        return (__global_trace_level__ & level)? TRUE:FALSE;
    }
    gobj_t * gobj = gobj_;
    uint32_t trace = __global_trace_level__ & level ||
        gobj->trace_level & level ||
        gobj->gclass->trace_level & level;

    return trace?TRUE:FALSE;
}

/***************************************************************************
 *  Must no trace?
 ***************************************************************************/
PUBLIC BOOL gobj_is_level_not_tracing(hgobj gobj_, uint32_t level)
{
    if(__deep_trace__ > 1) {
        return FALSE;
    }
    if(!gobj_) {
        return (__global_trace_no_level__ & level)? TRUE:FALSE;
    }
    gobj_t * gobj = gobj_;
    uint32_t no_trace = gobj->no_trace_level & level ||
        gobj->gclass->no_trace_level & level;

    return no_trace?TRUE:FALSE;
}
